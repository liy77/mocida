#include <uikit/scene3d.h>
#include <uikit/asset.h>
#include <uikit/debug.h>
#include <SDL3/SDL_mocida_depth.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define UI_SCENE_MAX_SPRITES 512
#define UI_SCENE_MAX_LIGHTS  32

typedef enum {
    GIZMO_MOVE = 0,
    GIZMO_ROTATE_Y,
    GIZMO_SCALE
} GizmoTool;

#define GIZMO_RING_RADIUS 60.0f
#define GIZMO_SCALE_HANDLE 44.0f

typedef struct {
    SDL_Surface* surface;
    SDL_Texture* texture;
    Uint8* mask;
    Uint8* rgba;        /**< CPU RGBA8 for map sampling (w*h*4) */
    int width, height;
    float cutoff;
    bool blends;
} SceneTexture;

#define SHADOW_MAP_RES 768
#define PI_F 3.14159265358979323846f

typedef struct {
    float* depth;
    int res;
    float right[3];
    float up[3];
    float forward[3];   /**< light look direction (away from light) */
    float center[3];
    float halfExtent;
    int kind;           /**< UILightKind of the casting light */
    float spotCos;      /**< cos(half-angle) for spot cone tests; else -1 */
    float eye[3];       /**< shadow-camera origin (point/spot); unused for dir */
    int hasEye;
} ShadowMap;

typedef struct {
    float dir[3];
    float eye[3];
    int kind;
    float spotCos;
    int hasEye;
} ShadowLightInfo;

struct UIScene3D {
    const char* __widget_type;
    float width;
    float height;
    float originX;
    float originY;
    UIGfxMode mode;
    UIColor background;
    UICamera3D camera;
    UIShaderLibrary* shaders;
    int ownsShaders; /* 1 when shaders destroyed with the scene */
    char activeShader[64];

    UISprite3D sprites[UI_SCENE_MAX_SPRITES];
    int spriteCount;
    UIPointLight lights[UI_SCENE_MAX_LIGHTS];
    int lightCount;
    UIMesh3D** meshes;
    int meshCount;
    size_t meshCapacity;
    SceneTexture* textures;
    size_t textureCount;
    size_t textureCapacity;
    SDL_MocidaDepthVertex* viewportVertices;
    size_t viewportCapacity;
    SDL_MocidaPbrVertex* viewportPbr;
    size_t viewportPbrCapacity;
    int moveTarget;
    int moveAxis;
    GizmoTool gizmoTool;
    GizmoTool dragTool;
    bool gizmoDragging;
    SDL_FPoint movePress;
    SDL_FPoint moveDirection;
    SDL_FPoint gizmoPivot;
    float moveUnits;
    float moveDelta;
    float lastAngle;
};

static char* DupStr(const char* s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char* o = (char*)malloc(n);
    if (o) memcpy(o, s, n);
    return o;
}

UIScene3D* UIScene3D_Create(float width, float height) {
    UIScene3D* s = (UIScene3D*)calloc(1, sizeof(UIScene3D));
    if (!s) return NULL;
    s->__widget_type = UI_WIDGET_SCENE3D;
    s->width = width > 0 ? width : 1.0f;
    s->height = height > 0 ? height : 1.0f;
    s->mode = UI_GFX_MODE_25D;
    s->moveTarget = -1;
    s->moveAxis = -1;
    s->background = (UIColor){ 0, 0, 0, 0 };
    s->camera.zoom = 1.0f;
    snprintf(s->activeShader, sizeof(s->activeShader), "hd2d");
    return s;
}

void UIScene3D_ClearMeshes(UIScene3D* scene) {
    if (!scene) return;
    for (int i = 0; i < scene->meshCount; i++) {
        UIMesh3D* mesh = scene->meshes[i];
        free(mesh->positions);
        free(mesh->normals);
        free(mesh->uvs);
        free(mesh->tangents);
        free(mesh->indices);
        free(mesh->pickId);
        free(mesh);
    }
    free(scene->meshes);
    scene->meshes = NULL;
    scene->meshCount = 0;
    scene->meshCapacity = 0;
    scene->moveTarget = -1;
}

void UIScene3D_Destroy(UIScene3D* scene) {
    if (!scene) return;
    UIScene3D_ClearSprites(scene);
    UIScene3D_ClearMeshes(scene);
    for (size_t i = 0; i < scene->textureCount; ++i) {
        SDL_DestroySurface(scene->textures[i].surface);
        SDL_DestroyTexture(scene->textures[i].texture);
        free(scene->textures[i].mask);
        free(scene->textures[i].rgba);
    }
    free(scene->textures);
    free(scene->viewportVertices);
    free(scene->viewportPbr);
    if (scene->ownsShaders && scene->shaders) {
        UIShader_DestroyLibrary(scene->shaders);
        scene->shaders = NULL;
    }
    free(scene);
}

UIWidget* UIScene3D_AsWidget(UIScene3D* scene) {
    return widgc((UIWidgetData)scene);
}

UIWidget* UIScene3D_ToWidget(UIScene3D* scene) {
    if (!scene) return NULL;
    return widgcs((UIWidgetData)scene, scene->width, scene->height);
}

UIScene3D* UIScene3D_FromWidget(UIWidget* widget) {
    if (!widget || !widget->data) return NULL;
    UIWidgetBase* base = (UIWidgetBase*)widget->data;
    if (!UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCENE3D)) return NULL;
    return (UIScene3D*)widget->data;
}

UIScene3D* UIScene3D_SetSize(UIScene3D* scene, float width, float height) {
    if (!scene) return NULL;
    if (width > 0.0f) scene->width = width;
    if (height > 0.0f) scene->height = height;
    return scene;
}

UIScene3D* UIScene3D_SetMode(UIScene3D* scene, UIGfxMode mode) {
    if (scene) scene->mode = mode;
    return scene;
}

UIGfxMode UIScene3D_GetMode(const UIScene3D* scene) {
    return scene ? scene->mode : UI_GFX_MODE_2D;
}

UIScene3D* UIScene3D_SetBackground(UIScene3D* scene, UIColor color) {
    if (scene) scene->background = color;
    return scene;
}

UIScene3D* UIScene3D_SetShaderLibrary(UIScene3D* scene, UIShaderLibrary* lib) {
    if (!scene) return NULL;
    if (scene->ownsShaders && scene->shaders && scene->shaders != lib) {
        UIShader_DestroyLibrary(scene->shaders);
    }
    scene->shaders = lib;
    scene->ownsShaders = 0;
    return scene;
}

UIScene3D* UIScene3D_OwnShaderLibrary(UIScene3D* scene, UIShaderLibrary* lib) {
    if (!scene) return NULL;
    if (scene->ownsShaders && scene->shaders && scene->shaders != lib) {
        UIShader_DestroyLibrary(scene->shaders);
    }
    scene->shaders = lib;
    scene->ownsShaders = lib ? 1 : 0;
    return scene;
}

UIScene3D* UIScene3D_UseShader(UIScene3D* scene, const char* name) {
    if (!scene || !name) return scene;
    if (scene->shaders) UIShader_Use(scene->shaders, name);
    snprintf(scene->activeShader, sizeof(scene->activeShader), "%s", name);
    return scene;
}

UICamera3D* UIScene3D_Camera(UIScene3D* scene) {
    return scene ? &scene->camera : NULL;
}

UISprite3D* UIScene3D_AddSprite(UIScene3D* scene, const char* source,
                                float x, float y, float z,
                                float w, float h) {
    if (!scene || scene->spriteCount >= UI_SCENE_MAX_SPRITES) return NULL;
    UISprite3D* sp = &scene->sprites[scene->spriteCount++];
    memset(sp, 0, sizeof(*sp));
    sp->source = DupStr(source);
    sp->x = x; sp->y = y; sp->z = z;
    sp->w = w > 0 ? w : 32.0f;
    sp->h = h > 0 ? h : 32.0f;
    sp->opacity = 1.0f;
    sp->tint = (UIColor){ 255, 255, 255, 1.0f };
    sp->billboard = UI_BILLBOARD_Y_AXIS;
    sp->visible = 1;
    return sp;
}

UISprite3D* UIScene3D_SpriteAt(UIScene3D* scene, int index) {
    if (!scene || index < 0 || index >= scene->spriteCount) return NULL;
    return &scene->sprites[index];
}

int UIScene3D_SpriteCount(const UIScene3D* scene) {
    return scene ? scene->spriteCount : 0;
}

void UIScene3D_ClearSprites(UIScene3D* scene) {
    if (!scene) return;
    for (int i = 0; i < scene->spriteCount; i++) {
        free(scene->sprites[i].source);
        if (scene->sprites[i].texture) {
            SDL_DestroyTexture(scene->sprites[i].texture);
        }
    }
    scene->spriteCount = 0;
}

UIPointLight* UIScene3D_AddPointLight(UIScene3D* scene,
                                      float x, float y, float z,
                                      float radius, float intensity,
                                      UIColor color) {
    if (!scene || scene->lightCount >= UI_SCENE_MAX_LIGHTS) return NULL;
    UIPointLight* L = &scene->lights[scene->lightCount++];
    memset(L, 0, sizeof(*L));
    L->x = x; L->y = y; L->z = z;
    L->radius = radius > 0 ? radius : 128.0f;
    L->intensity = intensity > 0 ? intensity : 1.0f;
    L->color = color;
    L->enabled = 1;
    L->shadows = 1;
    L->kind = UI_LIGHT_POINT;
    L->dx = 0.0f; L->dy = -1.0f; L->dz = 0.0f;
    L->spot_angle = 35.0f;
    return L;
}

UIPointLight* UIScene3D_AddSpotLight(UIScene3D* scene,
                                     float x, float y, float z,
                                     float dx, float dy, float dz,
                                     float radius, float intensity,
                                     float angle_deg, UIColor color) {
    UIPointLight* L = UIScene3D_AddPointLight(scene, x, y, z, radius, intensity, color);
    if (!L) return NULL;
    L->kind = UI_LIGHT_SPOT;
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    if (len < 1e-5f) { dx = 0.0f; dy = -1.0f; dz = 0.0f; len = 1.0f; }
    L->dx = dx / len; L->dy = dy / len; L->dz = dz / len;
    L->spot_angle = angle_deg > 1.0f ? angle_deg : 35.0f;
    return L;
}

UIPointLight* UIScene3D_AddDirectionalLight(UIScene3D* scene,
                                            float dx, float dy, float dz,
                                            float intensity, UIColor color) {
    UIPointLight* L = UIScene3D_AddPointLight(scene, 0.0f, 0.0f, 0.0f, 1e9f, intensity, color);
    if (!L) return NULL;
    L->kind = UI_LIGHT_DIRECTIONAL;
    L->shadows = 1;
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    if (len < 1e-5f) { dx = 0.35f; dy = -1.0f; dz = 0.25f; len = sqrtf(dx*dx+dy*dy+dz*dz); }
    L->dx = dx / len; L->dy = dy / len; L->dz = dz / len;
    return L;
}

UIPointLight* UIScene3D_LightAt(UIScene3D* scene, int index) {
    if (!scene || index < 0 || index >= scene->lightCount) return NULL;
    return &scene->lights[index];
}

int UIScene3D_LightCount(const UIScene3D* scene) {
    return scene ? scene->lightCount : 0;
}

void UIScene3D_ClearLights(UIScene3D* scene) {
    if (!scene) return;
    scene->lightCount = 0;
}

UIMesh3D* UIScene3D_AddMesh(UIScene3D* scene,
                            const float* positions, int vertexCount,
                            const uint32_t* indices, int indexCount) {
    if (!scene || !positions || vertexCount < 3 || scene->meshCount == INT_MAX ||
        (size_t)vertexCount > SIZE_MAX / (3 * sizeof(float)) ||
        (indexCount > 0 && (size_t)indexCount > SIZE_MAX / sizeof(uint32_t))) return NULL;
    if ((size_t)scene->meshCount == scene->meshCapacity) {
        const size_t capacity = scene->meshCapacity ? scene->meshCapacity * 2 : 16;
        if (capacity > SIZE_MAX / sizeof(*scene->meshes)) return NULL;
        UIMesh3D** meshes = (UIMesh3D**)realloc(scene->meshes, capacity * sizeof(*scene->meshes));
        if (!meshes) return NULL;
        scene->meshes = meshes;
        scene->meshCapacity = capacity;
    }
    UIMesh3D* m = (UIMesh3D*)calloc(1, sizeof(*m));
    if (!m) return NULL;
    size_t bytes = (size_t)vertexCount * 3 * sizeof(float);
    m->positions = (float*)malloc(bytes);
    if (!m->positions) {
        free(m);
        return NULL;
    }
    memcpy(m->positions, positions, bytes);
    m->vertexCount = vertexCount;
    if (indices && indexCount > 0) {
        m->indices = (uint32_t*)malloc((size_t)indexCount * sizeof(uint32_t));
        if (!m->indices) {
            free(m->positions);
            free(m);
            return NULL;
        }
        memcpy(m->indices, indices, (size_t)indexCount * sizeof(uint32_t));
        m->indexCount = indexCount;
    }
    m->scale = 1.0f;
    m->color = (UIColor){ 220, 220, 220, 1.0f };
    m->visible = 1;
    m->castsShadow = 1;
    m->metallic = 0.0f;
    m->roughness = 0.5f;
    m->ao = 1.0f;
    m->normalScale = 1.0f;
    scene->meshes[scene->meshCount++] = m;
    return m;
}

UIMesh3D* UIScene3D_MeshAt(UIScene3D* scene, int index) {
    if (!scene || index < 0 || index >= scene->meshCount) return NULL;
    return scene->meshes[index];
}

int UIScene3D_MeshCount(const UIScene3D* scene) {
    return scene ? scene->meshCount : 0;
}

void UIScene3D_SetMeshPickId(UIScene3D* scene, int index, const char* id) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh) return;
    char* owned = DupStr(id);
    free(mesh->pickId);
    mesh->pickId = owned;
}

int UIScene3D_AddTexture(UIScene3D* scene, const void* bytes, size_t len,
                         bool forceOpaque, float cutoff) {
    if (!scene || !bytes || !len || scene->textureCount >= INT_MAX) return -1;
    SDL_Surface* decoded = UIAsset_LoadSurfaceFromMemory(bytes, len);
    if (!decoded) return -1;
    // glTF defines base-color texels as sRGB independently of image metadata.
    SDL_SetSurfaceColorspace(decoded, SDL_COLORSPACE_SRGB);
    SDL_Surface* surface = SDL_ConvertSurface(decoded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(decoded);
    if (!surface) return -1;
    if (!SDL_LockSurface(surface)) {
        SDL_DestroySurface(surface);
        return -1;
    }
    Uint8* mask = NULL;
    if (!forceOpaque && cutoff >= 0.0f) {
        mask = malloc((size_t)surface->w * surface->h);
        if (!mask) {
            SDL_UnlockSurface(surface);
            SDL_DestroySurface(surface);
            return -1;
        }
    }
    bool blends = false;
    const size_t rgbaBytes = (size_t)surface->w * (size_t)surface->h * 4u;
    Uint8* rgba = (Uint8*)malloc(rgbaBytes);
    if (!rgba) {
        free(mask);
        SDL_UnlockSurface(surface);
        SDL_DestroySurface(surface);
        return -1;
    }
    for (int y = 0; y < surface->h; ++y) {
        Uint8* pixel = (Uint8*)surface->pixels + (size_t)y * surface->pitch;
        Uint8* dst = rgba + (size_t)y * (size_t)surface->w * 4u;
        for (int x = 0; x < surface->w; ++x, pixel += 4, dst += 4) {
            if (forceOpaque) pixel[3] = 255;
            if (mask) mask[(size_t)y * surface->w + x] = pixel[3];
            if (pixel[3] < 255) blends = true;
            dst[0] = pixel[0];
            dst[1] = pixel[1];
            dst[2] = pixel[2];
            dst[3] = pixel[3];
        }
    }
    SDL_UnlockSurface(surface);
    if (scene->textureCount == scene->textureCapacity) {
        const size_t capacity = scene->textureCapacity ? scene->textureCapacity * 2 : 8;
        if (capacity > SIZE_MAX / sizeof(*scene->textures)) {
            free(mask);
            free(rgba);
            SDL_DestroySurface(surface);
            return -1;
        }
        SceneTexture* textures = realloc(scene->textures, capacity * sizeof(*textures));
        if (!textures) {
            free(mask);
            free(rgba);
            SDL_DestroySurface(surface);
            return -1;
        }
        scene->textures = textures;
        scene->textureCapacity = capacity;
    }
    const int index = (int)scene->textureCount++;
    scene->textures[index] = (SceneTexture){
        surface, NULL, mask, rgba, surface->w, surface->h, cutoff, blends
    };
    return index;
}

bool UIScene3D_SetMeshTexture(UIScene3D* scene, int index, int texture, const float* uv) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh || !uv) return false;
    /* texture < 0 → UV-only (keeps albedo slot); used when only MR/normal/AO maps exist. */
    if (texture >= 0 && (size_t)texture >= scene->textureCount) return false;
    const size_t bytes = (size_t)mesh->vertexCount * 2 * sizeof(float);
    float* copy = malloc(bytes);
    if (!copy) return false;
    memcpy(copy, uv, bytes);
    free(mesh->uvs);
    mesh->uvs = copy;
    if (texture >= 0) mesh->textureSlot = texture + 1;
    return true;
}

bool UIScene3D_SetMeshSurface(UIScene3D* scene, int index, const float* normals, bool cullBackFaces) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh) return false;
    float* copy = NULL;
    if (normals) {
        const size_t bytes = (size_t)mesh->vertexCount * 3 * sizeof(float);
        copy = malloc(bytes);
        if (!copy) return false;
        memcpy(copy, normals, bytes);
    }
    free(mesh->normals);
    mesh->normals = copy;
    mesh->cullBackFaces = cullBackFaces;
    return true;
}

bool UIScene3D_SetMeshMaterial(UIScene3D* scene, int index,
                               float metallic, float roughness, int castsShadow) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh) return false;
    mesh->metallic = metallic < 0.0f ? 0.0f : (metallic > 1.0f ? 1.0f : metallic);
    mesh->roughness = roughness < 0.0f ? 0.0f : (roughness > 1.0f ? 1.0f : roughness);
    mesh->castsShadow = castsShadow ? 1 : 0;
    return true;
}

bool UIScene3D_SetMeshMaps(UIScene3D* scene, int index,
                           int metallicRoughness, int normal, int occlusion) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh) return false;
    if (metallicRoughness >= (int)scene->textureCount) return false;
    if (normal >= (int)scene->textureCount) return false;
    if (occlusion >= (int)scene->textureCount) return false;
    mesh->mrSlot = metallicRoughness >= 0 ? metallicRoughness + 1 : 0;
    mesh->normalSlot = normal >= 0 ? normal + 1 : 0;
    mesh->aoSlot = occlusion >= 0 ? occlusion + 1 : 0;
    return true;
}

bool UIScene3D_SetMeshTangents(UIScene3D* scene, int index, const float* tangents) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh) return false;
    float* copy = NULL;
    if (tangents) {
        const size_t bytes = (size_t)mesh->vertexCount * 4 * sizeof(float);
        copy = malloc(bytes);
        if (!copy) return false;
        memcpy(copy, tangents, bytes);
    }
    free(mesh->tangents);
    mesh->tangents = copy;
    return true;
}

/** Prefer the first enabled directional, else spot, else a fixed key light. */
static void PrimaryLightDir(const UIScene3D* scene, float out[3]) {
    out[0] = 0.35f; out[1] = 0.85f; out[2] = 0.25f;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < scene->lightCount; ++i) {
            const UIPointLight* L = &scene->lights[i];
            if (!L->enabled) continue;
            if (pass == 0 && L->kind != UI_LIGHT_DIRECTIONAL) continue;
            if (pass == 1 && L->kind != UI_LIGHT_SPOT) continue;
            /* Light travels along (dx,dy,dz); shading uses opposite for N·L. */
            out[0] = -L->dx;
            out[1] = -L->dy;
            out[2] = -L->dz;
            float len = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
            if (len > 1e-5f) {
                out[0] /= len; out[1] /= len; out[2] /= len;
            }
            return;
        }
    }
}

static int AnyShadowLight(const UIScene3D* scene) {
    for (int i = 0; i < scene->lightCount; ++i) {
        if (scene->lights[i].enabled && scene->lights[i].shadows) return 1;
    }
    /* Directional always casts a soft contact shadow when present. */
    for (int i = 0; i < scene->lightCount; ++i) {
        if (scene->lights[i].enabled && scene->lights[i].kind == UI_LIGHT_DIRECTIONAL) return 1;
    }
    return scene->lightCount == 0; /* default key lights → shadows on */
}

/* ---- lighting / sort helpers ---- */

typedef struct {
    int index;
    float depth;
    float y;
} SortKey;

typedef struct {
    float depth;
    SDL_FPoint projected[3];
    float shade;
} MeshTriKey;

typedef struct {
    float cy, sy, cp, sp;
    float cx, cyScreen, zoom;
    float distance;
} OrthoView;

typedef struct {
    SDL_FPoint screen;
    float depth;
    SDL_FPoint uv;
    float lightDot;
} OrthoPoint;

typedef struct {
    float x, y, z;
    SDL_FPoint uv;
    float lightDot;
} ViewPoint;

static OrthoView BuildOrthoView(const UIScene3D* scene) {
    const float rad = 0.01745329252f;
    const UICamera3D* cam = &scene->camera;
    const float yaw = cam->yaw * rad;
    const float pitch = cam->pitch * rad;
    const float zoom = cam->zoom > 0.01f ? cam->zoom : 1.0f;
    return (OrthoView){
        cosf(yaw), sinf(yaw), cosf(pitch), sinf(pitch),
        scene->originX + scene->width * 0.5f,
        scene->originY + scene->height * 0.5f,
        zoom,
        cam->perspective > 0.5f ? 520.0f / zoom : 0.0f
    };
}

void UIScene3D_CameraTargetForGesture(const UIScene3D* scene, float x, float y,
                                     float dx, float dy, float zoom, float target[3]) {
    const OrthoView view = BuildOrthoView(scene);
    /* Keep the point under the cursor on the plane through the camera target. */
    const float scaleDelta = 1.0f / view.zoom - 1.0f / fmaxf(zoom, 0.05f);
    const float right = -dx / view.zoom + (x - view.cx) * scaleDelta;
    const float up = dy / view.zoom + (view.cyScreen - y) * scaleDelta;
    target[0] = scene->camera.x + right * view.cy + up * view.sy * view.sp;
    target[1] = scene->camera.y + up * view.cp;
    target[2] = scene->camera.z + right * view.sy - up * view.cy * view.sp;
}

static ViewPoint ToViewPoint(const OrthoView* view, const UICamera3D* cam,
                            float x, float y, float z) {
    x -= cam->x;
    y -= cam->y;
    z -= cam->z;
    const float rear = -x * view->sy + z * view->cy;
    return (ViewPoint){ x * view->cy + z * view->sy, y * view->cp - rear * view->sp,
                        y * view->sp + rear * view->cp, { 0.0f, 0.0f }, 0.0f };
}

static OrthoPoint ProjectViewPoint(const OrthoView* view, ViewPoint point) {
    const bool perspective = view->distance > 0.0f;
    const float inverseW = perspective
        ? 1.0f / fmaxf(view->distance * 0.08f, view->distance - point.z) : 1.0f;
    const float scale = perspective ? view->zoom * view->distance * inverseW : view->zoom;
    return (OrthoPoint){
        { view->cx + point.x * scale, view->cyScreen - point.y * scale },
        perspective ? inverseW : point.z,
        point.uv,
        point.lightDot
    };
}

static OrthoPoint ProjectOrtho(const OrthoView* view, const UICamera3D* cam,
                               float x, float y, float z) {
    return ProjectViewPoint(view, ToViewPoint(view, cam, x, y, z));
}

static bool MeshTriangle(const UIMesh3D* mesh, int triangle, uint32_t vertices[3]) {
    for (int i = 0; i < 3; ++i) {
        const int offset = triangle * 3 + i;
        vertices[i] = mesh->indices ? mesh->indices[offset] : (uint32_t)offset;
        if (vertices[i] >= (uint32_t)mesh->vertexCount) return false;
    }
    return true;
}

static float EdgeAt(SDL_FPoint a, SDL_FPoint b, SDL_FPoint cursor) {
    return (b.x - a.x) * (cursor.y - a.y) - (b.y - a.y) * (cursor.x - a.x);
}

static int ProjectViewportTriangle(const OrthoView* view, const UICamera3D* cam,
                                  const UIMesh3D* mesh, const uint32_t indices[3],
                                  const float* lightDirection, OrthoPoint projected[4],
                                  bool* backFacing) {
    ViewPoint input[3];
    const float sinYaw = sinf(mesh->previewYaw);
    const float cosYaw = cosf(mesh->previewYaw);
    for (int i = 0; i < 3; ++i) {
        const float* pos = &mesh->positions[(size_t)indices[i] * 3];
        input[i] = ToViewPoint(view, cam, mesh->x + (pos[0] * cosYaw + pos[2] * sinYaw) * mesh->scale,
                               mesh->y + pos[1] * mesh->scale,
                               mesh->z + (-pos[0] * sinYaw + pos[2] * cosYaw) * mesh->scale);
        if (mesh->uvs) {
            const float* uv = &mesh->uvs[(size_t)indices[i] * 2];
            input[i].uv = (SDL_FPoint){ uv[0], uv[1] };
        }
        if (lightDirection) {
            const float* normal = &mesh->normals[(size_t)indices[i] * 3];
            input[i].lightDot = normal[0] * lightDirection[0] +
                                normal[1] * lightDirection[1] +
                                normal[2] * lightDirection[2];
        }
    }
    int count = 0;
    if (view->distance <= 0.0f) {
        for (int i = 0; i < 3; ++i) projected[count++] = ProjectViewPoint(view, input[i]);
    } else {
        // Clip in view space before dividing by W. Rendering and picking use
        // the same polygon, and vertex attributes follow its clipped edges.
        const float nearPlane = view->distance * 0.92f;
        ViewPoint previous = input[2];
        bool wasInside = previous.z <= nearPlane;
        for (int i = 0; i < 3; ++i) {
            const ViewPoint current = input[i];
            const bool inside = current.z <= nearPlane;
            if (wasInside != inside) {
                const float t = (nearPlane - previous.z) / (current.z - previous.z);
                const ViewPoint intersection = {
                    previous.x + (current.x - previous.x) * t,
                    previous.y + (current.y - previous.y) * t, nearPlane,
                    { previous.uv.x + (current.uv.x - previous.uv.x) * t,
                      previous.uv.y + (current.uv.y - previous.uv.y) * t },
                    previous.lightDot + (current.lightDot - previous.lightDot) * t,
                };
                projected[count++] = ProjectViewPoint(view, intersection);
            }
            if (inside) projected[count++] = ProjectViewPoint(view, current);
            previous = current;
            wasInside = inside;
        }
    }
    if (count >= 3 && (mesh->cullBackFaces || backFacing)) {
        float area = 0.0f;
        for (int i = 1; i + 1 < count; ++i) {
            area += EdgeAt(projected[0].screen, projected[i].screen, projected[i + 1].screen);
        }
        // Screen Y points down, reversing the usual CCW front-face sign.
        const bool back = area > 0.0f;
        if (mesh->cullBackFaces && back) return 0;
        if (backFacing) *backFacing = back;
    }
    return count;
}

void UIScene3D_SetTransformTarget(UIScene3D* scene, int index) {
    if (scene) scene->moveTarget = index;
}

void UIScene3D_SetGizmoTool(UIScene3D* scene, int tool) {
    if (scene && tool >= GIZMO_MOVE && tool <= GIZMO_SCALE) scene->gizmoTool = (GizmoTool)tool;
}

static OrthoPoint ProjectMoveAxis(const UIScene3D* scene, const OrthoView* view,
                                  const UIMesh3D* mesh, int axis, float distance) {
    return ProjectOrtho(view, &scene->camera,
                        mesh->x + (axis == 0 ? distance : 0.0f),
                        mesh->y + (axis == 1 ? distance : 0.0f),
                        mesh->z + (axis == 2 ? distance : 0.0f));
}

bool UIScene3D_BeginTransform(UIScene3D* scene, float x, float y) {
    if (!scene || scene->mode != UI_GFX_MODE_ORTHOGRAPHIC) return false;
    const UIMesh3D* mesh = UIScene3D_MeshAt(scene, scene->moveTarget);
    if (!mesh || !mesh->visible || !mesh->pickId) return false;
    const OrthoView view = BuildOrthoView(scene);
    const float units = 78.0f / view.zoom;
    const OrthoPoint origin = ProjectMoveAxis(scene, &view, mesh, 0, 0.0f);
    const float px = x - origin.screen.x;
    const float py = y - origin.screen.y;
    if (hypotf(px, py) < 12.0f) return false;

    scene->movePress = (SDL_FPoint){ x, y };
    scene->gizmoPivot = origin.screen;
    scene->dragTool = scene->gizmoTool;
    scene->moveDelta = 0.0f;
    scene->moveAxis = -1;
    if (scene->dragTool == GIZMO_ROTATE_Y) {
        scene->lastAngle = atan2f(py, px);
        scene->gizmoDragging = fabsf(hypotf(px, py) - GIZMO_RING_RADIUS) <= 9.0f;
        return scene->gizmoDragging;
    }
    if (scene->dragTool == GIZMO_SCALE) {
        scene->gizmoDragging = hypotf(px - GIZMO_SCALE_HANDLE, py - GIZMO_SCALE_HANDLE) <= 12.0f;
        return scene->gizmoDragging;
    }

    float best = 9.0f;
    for (int axis = 0; axis < 3; ++axis) {
        const OrthoPoint end = ProjectMoveAxis(scene, &view, mesh, axis, units);
        const float dx = end.screen.x - origin.screen.x;
        const float dy = end.screen.y - origin.screen.y;
        const float length = hypotf(dx, dy);
        if (length < 14.0f) continue;
        const float along = fminf(length, fmaxf(8.0f, (px * dx + py * dy) / length));
        const float distance = hypotf(px - dx * along / length, py - dy * along / length);
        if (distance >= best) continue;
        best = distance;
        scene->moveAxis = axis;
        scene->moveDirection = (SDL_FPoint){ dx / length, dy / length };
        scene->moveUnits = units / length;
    }
    scene->gizmoDragging = scene->moveAxis >= 0;
    return scene->gizmoDragging;
}

void UIScene3D_UpdateTransform(UIScene3D* scene, float x, float y) {
    if (!scene || !scene->gizmoDragging) return;
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, scene->moveTarget);
    if (!mesh) return;
    const float dx = x - scene->movePress.x;
    const float dy = y - scene->movePress.y;
    float total;
    switch (scene->dragTool) {
    case GIZMO_ROTATE_Y: {
        const float px = x - scene->gizmoPivot.x;
        const float py = y - scene->gizmoPivot.y;
        if (hypotf(px, py) < 12.0f) return;
        const float angle = atan2f(py, px);
        const float step = angle - scene->lastAngle;
        scene->lastAngle = angle;
        total = scene->moveDelta + atan2f(sinf(step), cosf(step));
        break;
    }
    case GIZMO_SCALE:
        total = expf(fminf(3.0f, fmaxf(-3.0f, (dx + dy) / 180.0f))) - 1.0f;
        break;
    default:
        total = (dx * scene->moveDirection.x + dy * scene->moveDirection.y) * scene->moveUnits;
        break;
    }
    const float delta = total - scene->moveDelta;
    const float factor = scene->dragTool == GIZMO_SCALE
        ? (total + 1.0f) / (scene->moveDelta + 1.0f) : 1.0f;
    const float sinYaw = sinf(delta);
    const float cosYaw = cosf(delta);
    const float pivotX = mesh->x, pivotY = mesh->y, pivotZ = mesh->z;
    const size_t parentLen = strlen(mesh->pickId);
    for (int i = 0; i < scene->meshCount; ++i) {
        UIMesh3D* child = scene->meshes[i];
        if (!child->pickId || strncmp(child->pickId, mesh->pickId, parentLen)) continue;
        const char suffix = child->pickId[parentLen];
        if (suffix != '\0' && suffix != '/') continue;
        if (scene->dragTool == GIZMO_ROTATE_Y) {
            const float px = child->x - pivotX;
            const float pz = child->z - pivotZ;
            child->x = pivotX + px * cosYaw + pz * sinYaw;
            child->z = pivotZ - px * sinYaw + pz * cosYaw;
            child->previewYaw += delta;
        } else if (scene->dragTool == GIZMO_SCALE) {
            child->x = pivotX + (child->x - pivotX) * factor;
            child->y = pivotY + (child->y - pivotY) * factor;
            child->z = pivotZ + (child->z - pivotZ) * factor;
            child->scale *= factor;
        } else {
            if (scene->moveAxis == 0) child->x += delta;
            if (scene->moveAxis == 1) child->y += delta;
            if (scene->moveAxis == 2) child->z += delta;
        }
    }
    scene->moveDelta = total;
}

const char* UIScene3D_EndTransform(UIScene3D* scene, int* tool, float delta[3]) {
    if (!scene || !scene->gizmoDragging || !tool || !delta) return NULL;
    const UIMesh3D* mesh = UIScene3D_MeshAt(scene, scene->moveTarget);
    delta[0] = delta[1] = delta[2] = 0.0f;
    *tool = scene->dragTool;
    if (scene->dragTool == GIZMO_MOVE) delta[scene->moveAxis] = scene->moveDelta;
    if (scene->dragTool == GIZMO_ROTATE_Y) delta[0] = scene->moveDelta * 57.29577951f;
    if (scene->dragTool == GIZMO_SCALE) delta[0] = scene->moveDelta;
    scene->gizmoDragging = false;
    scene->moveAxis = -1;
    return mesh ? mesh->pickId : NULL;
}

static void RenderTransformGizmo(UIScene3D* scene, SDL_Renderer* renderer,
                           const OrthoView* view, float opacity) {
    const UIMesh3D* mesh = UIScene3D_MeshAt(scene, scene->moveTarget);
    if (!mesh || !mesh->visible) return;
    static const Uint8 colors[3][3] = { {238, 93, 88}, {82, 207, 124}, {87, 155, 252} };
    const OrthoPoint origin = ProjectMoveAxis(scene, view, mesh, 0, 0.0f);
    const float units = 78.0f / view->zoom;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    const GizmoTool tool = scene->gizmoDragging ? scene->dragTool : scene->gizmoTool;
    if (tool == GIZMO_ROTATE_Y) {
        SDL_FPoint ring[49];
        for (int i = 0; i <= 48; ++i) {
            const float angle = 6.28318531f * i / 48.0f;
            ring[i] = (SDL_FPoint){ origin.screen.x + cosf(angle) * GIZMO_RING_RADIUS,
                                   origin.screen.y + sinf(angle) * GIZMO_RING_RADIUS };
        }
        SDL_SetRenderDrawColor(renderer, 96, 222, 148, (Uint8)(opacity * 255.0f));
        SDL_RenderLines(renderer, ring, 49);
        return;
    }
    if (tool == GIZMO_SCALE) {
        const float endX = origin.screen.x + GIZMO_SCALE_HANDLE;
        const float endY = origin.screen.y + GIZMO_SCALE_HANDLE;
        const SDL_FRect handle = { endX - 5.0f, endY - 5.0f, 10.0f, 10.0f };
        SDL_SetRenderDrawColor(renderer, 239, 224, 155, (Uint8)(opacity * 255.0f));
        SDL_RenderLine(renderer, origin.screen.x, origin.screen.y, endX, endY);
        SDL_RenderFillRect(renderer, &handle);
        return;
    }
    for (int axis = 0; axis < 3; ++axis) {
        const OrthoPoint end = ProjectMoveAxis(scene, view, mesh, axis, units);
        const float dx = end.screen.x - origin.screen.x;
        const float dy = end.screen.y - origin.screen.y;
        const float length = hypotf(dx, dy);
        if (length < 14.0f) continue;
        const float ux = dx / length;
        const float uy = dy / length;
        const SDL_FPoint head = { end.screen.x - ux * 11.0f, end.screen.y - uy * 11.0f };
        const Uint8* rgb = colors[axis];
        const bool active = scene->moveAxis == axis;
        const float alpha = opacity * (scene->moveAxis < 0 || active ? 1.0f : 0.45f);
        SDL_SetRenderDrawColor(renderer, rgb[0], rgb[1], rgb[2], (Uint8)(alpha * 255.0f));
        SDL_RenderLine(renderer, origin.screen.x, origin.screen.y, head.x, head.y);
        SDL_RenderLine(renderer, origin.screen.x - uy, origin.screen.y + ux, head.x - uy, head.y + ux);
        const SDL_FColor color = { rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, alpha };
        const SDL_Vertex arrow[3] = {
            { end.screen, color, {0.0f, 0.0f} },
            { {head.x - uy * 5.0f, head.y + ux * 5.0f}, color, {0.0f, 0.0f} },
            { {head.x + uy * 5.0f, head.y - ux * 5.0f}, color, {0.0f, 0.0f} }
        };
        SDL_RenderGeometry(renderer, NULL, arrow, 3, NULL, 0);
    }
    const SDL_FRect pivot = { origin.screen.x - 2.0f, origin.screen.y - 2.0f, 4.0f, 4.0f };
    SDL_SetRenderDrawColor(renderer, 227, 232, 239, (Uint8)(opacity * 255.0f));
    SDL_RenderFillRect(renderer, &pivot);
}

static bool MaskCovers(const SceneTexture* texture, float u, float v) {
    if (!isfinite(u) || !isfinite(v)) return false;
    // Match the repeating, bilinear sampler used by the D3D12 viewport.
    const float sx = (u - floorf(u)) * texture->width - 0.5f;
    const float sy = (v - floorf(v)) * texture->height - 0.5f;
    const int x = (int)floorf(sx);
    const int y = (int)floorf(sy);
    const int x0 = x < 0 ? texture->width - 1 : x;
    const int y0 = y < 0 ? texture->height - 1 : y;
    const int x1 = (x + 1) % texture->width;
    const int y1 = (y + 1) % texture->height;
    const float fx = sx - x, fy = sy - y;
    const Uint8* top = texture->mask + (size_t)y0 * texture->width;
    const Uint8* bottom = texture->mask + (size_t)y1 * texture->width;
    const float a = top[x0] * (1.0f - fx) + top[x1] * fx;
    const float b = bottom[x0] * (1.0f - fx) + bottom[x1] * fx;
    return a * (1.0f - fy) + b * fy >= texture->cutoff * 255.0f;
}

const char* UIScene3D_PickMesh(const UIScene3D* scene, float x, float y) {
    if (!scene || scene->mode != UI_GFX_MODE_ORTHOGRAPHIC ||
        x < scene->originX || y < scene->originY ||
        x >= scene->originX + scene->width || y >= scene->originY + scene->height) return NULL;
    const OrthoView view = BuildOrthoView(scene);
    const SDL_FPoint cursor = { x, y };
    const char* id = NULL;
    float closest = -INFINITY;
    for (int i = 0; i < scene->meshCount; ++i) {
        const UIMesh3D* mesh = scene->meshes[i];
        if (!mesh->visible || !mesh->positions || mesh->color.a <= 0.0f) continue;
        const SceneTexture* texture = mesh->textureSlot ? &scene->textures[mesh->textureSlot - 1] : NULL;
        const int triangles = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        for (int t = 0; t < triangles; ++t) {
            uint32_t idx[3];
            if (!MeshTriangle(mesh, t, idx)) continue;
            OrthoPoint projected[4];
            const int count = ProjectViewportTriangle(&view, &scene->camera, mesh, idx, NULL, projected, NULL);
            if (count < 3) continue;
            const OrthoPoint a = projected[0];
            for (int p = 1; p + 1 < count; ++p) {
                const OrthoPoint b = projected[p];
                const OrthoPoint c = projected[p + 1];
                const float area = EdgeAt(a.screen, b.screen, c.screen);
                if (fabsf(area) < 0.001f) continue;
                const float weightA = EdgeAt(b.screen, c.screen, cursor) / area;
                const float weightB = EdgeAt(c.screen, a.screen, cursor) / area;
                const float weightC = 1.0f - weightA - weightB;
                if (weightA < 0.0f || weightB < 0.0f || weightC < 0.0f) continue;
                const float depth = weightA * a.depth + weightB * b.depth + weightC * c.depth;
                if (depth > closest) {
                    if (texture && texture->mask) {
                        const bool perspective = view.distance > 0.0f;
                        const float wa = weightA * (perspective ? a.depth : 1.0f);
                        const float wb = weightB * (perspective ? b.depth : 1.0f);
                        const float wc = weightC * (perspective ? c.depth : 1.0f);
                        const float total = wa + wb + wc;
                        const float u = (wa * a.uv.x + wb * b.uv.x + wc * c.uv.x) / total;
                        const float v = (wa * a.uv.y + wb * b.uv.y + wc * c.uv.y) / total;
                        if (!MaskCovers(texture, u, v)) continue;
                    }
                    closest = depth;
                    id = mesh->pickId;
                }
            }
        }
    }
    return id;
}

static void RenderOrthoGrid(const UIScene3D* scene, SDL_Renderer* renderer,
                            const OrthoView* view, float opacity) {
    const UICamera3D* cam = &scene->camera;
    float ground = 0.0f;
    const float span = fmaxf(scene->width, scene->height) / view->zoom;
    const float cell = exp2f(floorf(log2f(fmaxf(8.0f, span / 19.0f))));
    const int lines = (int)fminf(48.0f, ceilf(span / cell));
    const float reach = view->distance > 0.0f ? fminf(lines * cell, view->distance * 0.58f) : lines * cell;
    const float baseX = floorf(cam->x / cell) * cell;
    const float baseZ = floorf(cam->z / cell) * cell;
    for (int i = 0; i < scene->meshCount; ++i) {
        const UIMesh3D* mesh = scene->meshes[i];
        if (mesh->visible) ground = fminf(ground, mesh->y - mesh->scale * 0.5f);
    }
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (int i = -lines; i <= lines; ++i) {
        const float offset = i * cell;
        if (fabsf(offset) > reach) continue;
        const float row = baseZ + offset;
        const float column = baseX + offset;
        const OrthoPoint xa = ProjectOrtho(view, cam, baseX - reach, ground, row);
        const OrthoPoint xb = ProjectOrtho(view, cam, baseX + reach, ground, row);
        const OrthoPoint za = ProjectOrtho(view, cam, column, ground, baseZ - reach);
        const OrthoPoint zb = ProjectOrtho(view, cam, column, ground, baseZ + reach);
        const Uint8 alpha = (Uint8)((i % 4 == 0 ? 58 : 28) * opacity);
        SDL_SetRenderDrawColor(renderer, row ? 115 : 205, row ? 132 : 106, row ? 153 : 104,
                               row ? alpha : (Uint8)(120 * opacity));
        SDL_RenderLine(renderer, xa.screen.x, xa.screen.y, xb.screen.x, xb.screen.y);
        SDL_SetRenderDrawColor(renderer, column ? 115 : 96, column ? 132 : 147, column ? 153 : 220,
                               column ? alpha : (Uint8)(120 * opacity));
        SDL_RenderLine(renderer, za.screen.x, za.screen.y, zb.screen.x, zb.screen.y);
    }
}

static int CmpSortKey(const void* a, const void* b) {
    const SortKey* ka = (const SortKey*)a;
    const SortKey* kb = (const SortKey*)b;
    if (ka->depth < kb->depth) return -1;
    if (ka->depth > kb->depth) return 1;
    if (ka->y < kb->y) return -1;
    if (ka->y > kb->y) return 1;
    return 0;
}

static int CmpMeshTriKey(const void* a, const void* b) {
    const MeshTriKey* ka = (const MeshTriKey*)a;
    const MeshTriKey* kb = (const MeshTriKey*)b;
    if (ka->depth < kb->depth) return -1;
    if (ka->depth > kb->depth) return 1;
    return 0;
}

static void Vec3Norm(float v[3]) {
    float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 1e-8f) {
        v[0] /= len; v[1] /= len; v[2] /= len;
    } else {
        v[0] = 0.0f; v[1] = 1.0f; v[2] = 0.0f;
    }
}

static float Vec3Dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void Vec3Cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static void MeshWorldVertex(const UIMesh3D* mesh, uint32_t index, float out[3]) {
    const float* p = &mesh->positions[(size_t)index * 3];
    const float cy = cosf(mesh->previewYaw), sy = sinf(mesh->previewYaw);
    const float lx = p[0] * mesh->scale;
    const float ly = p[1] * mesh->scale;
    const float lz = p[2] * mesh->scale;
    out[0] = mesh->x + (lx * cy + lz * sy);
    out[1] = mesh->y + ly;
    out[2] = mesh->z + (-lx * sy + lz * cy);
}

static void MeshWorldNormal(const UIMesh3D* mesh, uint32_t index, float out[3]) {
    if (!mesh->normals) {
        out[0] = 0.0f; out[1] = 1.0f; out[2] = 0.0f;
        return;
    }
    const float* n = &mesh->normals[(size_t)index * 3];
    const float cy = cosf(mesh->previewYaw), sy = sinf(mesh->previewYaw);
    out[0] = n[0] * cy + n[2] * sy;
    out[1] = n[1];
    out[2] = -n[0] * sy + n[2] * cy;
    Vec3Norm(out);
}

static void SampleTextureRGBA(const SceneTexture* tex, float u, float v, float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 1.0f;
    if (!tex || !tex->rgba || tex->width <= 0 || tex->height <= 0) return;
    u = u - floorf(u);
    v = v - floorf(v);
    if (u < 0.0f) u += 1.0f;
    if (v < 0.0f) v += 1.0f;
    float fx = u * (float)(tex->width - 1);
    float fy = v * (float)(tex->height - 1);
    int x0 = (int)fx;
    int y0 = (int)fy;
    int x1 = x0 + 1 < tex->width ? x0 + 1 : x0;
    int y1 = y0 + 1 < tex->height ? y0 + 1 : y0;
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    const Uint8* p00 = tex->rgba + ((size_t)y0 * (size_t)tex->width + (size_t)x0) * 4u;
    const Uint8* p10 = tex->rgba + ((size_t)y0 * (size_t)tex->width + (size_t)x1) * 4u;
    const Uint8* p01 = tex->rgba + ((size_t)y1 * (size_t)tex->width + (size_t)x0) * 4u;
    const Uint8* p11 = tex->rgba + ((size_t)y1 * (size_t)tex->width + (size_t)x1) * 4u;
    for (int c = 0; c < 4; ++c) {
        float a = (float)p00[c] + ((float)p10[c] - (float)p00[c]) * tx;
        float b = (float)p01[c] + ((float)p11[c] - (float)p01[c]) * tx;
        out[c] = (a + (b - a) * ty) / 255.0f;
    }
}

static void ApplyNormalMap(const UIMesh3D* mesh, uint32_t index, float uv[2],
                           const SceneTexture* normalTex, float N[3]) {
    if (!normalTex || !mesh->tangents) return;
    float sample[4];
    SampleTextureRGBA(normalTex, uv[0], uv[1], sample);
    float tx = sample[0] * 2.0f - 1.0f;
    float ty = sample[1] * 2.0f - 1.0f;
    float tz = sample[2] * 2.0f - 1.0f;
    float scale = mesh->normalScale > 0.0f ? mesh->normalScale : 1.0f;
    tx *= scale;
    ty *= scale;
    const float* Tsrc = &mesh->tangents[(size_t)index * 4];
    float T[3] = { Tsrc[0], Tsrc[1], Tsrc[2] };
    const float cy = cosf(mesh->previewYaw), sy = sinf(mesh->previewYaw);
    float Tw[3] = { T[0] * cy + T[2] * sy, T[1], -T[0] * sy + T[2] * cy };
    /* Re-orthogonalize tangent against world normal. */
    float ndt = Vec3Dot(N, Tw);
    Tw[0] -= N[0] * ndt; Tw[1] -= N[1] * ndt; Tw[2] -= N[2] * ndt;
    Vec3Norm(Tw);
    float B[3];
    Vec3Cross(N, Tw, B);
    if (Tsrc[3] < 0.0f) {
        B[0] = -B[0]; B[1] = -B[1]; B[2] = -B[2];
    }
    float mapped[3] = {
        Tw[0] * tx + B[0] * ty + N[0] * tz,
        Tw[1] * tx + B[1] * ty + N[1] * tz,
        Tw[2] * tx + B[2] * ty + N[2] * tz
    };
    Vec3Norm(mapped);
    N[0] = mapped[0]; N[1] = mapped[1]; N[2] = mapped[2];
}

static void ShadePBR(const float N[3], const float V[3], const float L[3],
                     const float albedo[3], float metallic, float roughness, float ao,
                     const float lightRGB[3], float shadow, float out[3]) {
    float NdL = fmaxf(0.0f, Vec3Dot(N, L));
    float H[3] = { V[0] + L[0], V[1] + L[1], V[2] + L[2] };
    Vec3Norm(H);
    float NdV = fmaxf(0.001f, Vec3Dot(N, V));
    float NdH = fmaxf(0.0f, Vec3Dot(N, H));
    float VdH = fmaxf(0.0f, Vec3Dot(V, H));
    float a = fmaxf(0.04f, roughness);
    a *= a;
    float a2 = a * a;
    float denom = NdH * NdH * (a2 - 1.0f) + 1.0f;
    float D = a2 / fmaxf(1e-6f, PI_F * denom * denom);
    float F0r = 0.04f + (albedo[0] - 0.04f) * metallic;
    float F0g = 0.04f + (albedo[1] - 0.04f) * metallic;
    float F0b = 0.04f + (albedo[2] - 0.04f) * metallic;
    float fres = powf(1.0f - VdH, 5.0f);
    float Fr = F0r + (1.0f - F0r) * fres;
    float Fg = F0g + (1.0f - F0g) * fres;
    float Fb = F0b + (1.0f - F0b) * fres;
    float k = (roughness + 1.0f);
    k = (k * k) * 0.125f;
    float G = (NdV / (NdV * (1.0f - k) + k)) * (NdL / (NdL * (1.0f - k) + k));
    float specScale = (D * G) / fmaxf(1e-4f, 4.0f * NdV * NdL);
    float kd = 1.0f - metallic;
    float diff = kd / PI_F;
    float lit = NdL * shadow;
    out[0] = (albedo[0] * diff * (1.0f - Fr) + Fr * specScale) * lightRGB[0] * lit;
    out[1] = (albedo[1] * diff * (1.0f - Fg) + Fg * specScale) * lightRGB[1] * lit;
    out[2] = (albedo[2] * diff * (1.0f - Fb) + Fb * specScale) * lightRGB[2] * lit;
    float amb = 0.22f * ao;
    out[0] += albedo[0] * amb;
    out[1] += albedo[1] * amb;
    out[2] += albedo[2] * amb;
}

static void WorldToShadow(const ShadowMap* sm, const float world[3], float out[3]) {
    float dx = world[0] - sm->center[0];
    float dy = world[1] - sm->center[1];
    float dz = world[2] - sm->center[2];
    out[0] = dx * sm->right[0] + dy * sm->right[1] + dz * sm->right[2];
    out[1] = dx * sm->up[0] + dy * sm->up[1] + dz * sm->up[2];
    out[2] = dx * sm->forward[0] + dy * sm->forward[1] + dz * sm->forward[2];
}

static void RasterShadowTri(ShadowMap* sm, float a[3], float b[3], float c[3]) {
    const float inv = 0.5f / sm->halfExtent;
    float ax = (a[0] * inv + 0.5f) * (float)sm->res;
    float ay = (a[1] * inv + 0.5f) * (float)sm->res;
    float bx = (b[0] * inv + 0.5f) * (float)sm->res;
    float by = (b[1] * inv + 0.5f) * (float)sm->res;
    float cx = (c[0] * inv + 0.5f) * (float)sm->res;
    float cy = (c[1] * inv + 0.5f) * (float)sm->res;
    int minX = (int)floorf(fminf(ax, fminf(bx, cx)));
    int maxX = (int)ceilf(fmaxf(ax, fmaxf(bx, cx)));
    int minY = (int)floorf(fminf(ay, fminf(by, cy)));
    int maxY = (int)ceilf(fmaxf(ay, fmaxf(by, cy)));
    if (minX < 0) minX = 0;
    if (minY < 0) minY = 0;
    if (maxX >= sm->res) maxX = sm->res - 1;
    if (maxY >= sm->res) maxY = sm->res - 1;
    float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (fabsf(area) < 1e-5f) return;
    float invArea = 1.0f / area;
    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            float px = (float)x + 0.5f;
            float py = (float)y + 0.5f;
            /* Barycentric weights for A,B,C. */
            float w0 = ((bx - px) * (cy - py) - (by - py) * (cx - px)) * invArea;
            float w1 = ((cx - px) * (ay - py) - (cy - py) * (ax - px)) * invArea;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
            float z = a[2] * w0 + b[2] * w1 + c[2] * w2;
            float* cell = &sm->depth[(size_t)y * (size_t)sm->res + (size_t)x];
            if (z < *cell) *cell = z;
        }
    }
}

/** Pick the light that owns the shadow map (dir → spot → point → default key). */
static void ResolveShadowLight(const UIScene3D* scene, ShadowLightInfo* out) {
    out->dir[0] = 0.35f; out->dir[1] = 0.85f; out->dir[2] = 0.25f;
    out->eye[0] = out->eye[1] = out->eye[2] = 0.0f;
    out->kind = UI_LIGHT_DIRECTIONAL;
    out->spotCos = -1.0f;
    out->hasEye = 0;
    Vec3Norm(out->dir);
    for (int pass = 0; pass < 3; ++pass) {
        UILightKind want = pass == 0 ? UI_LIGHT_DIRECTIONAL
                          : (pass == 1 ? UI_LIGHT_SPOT : UI_LIGHT_POINT);
        for (int i = 0; i < scene->lightCount; ++i) {
            const UIPointLight* L = &scene->lights[i];
            if (!L->enabled || L->kind != want) continue;
            if (!L->shadows && want != UI_LIGHT_DIRECTIONAL) continue;
            if (want == UI_LIGHT_DIRECTIONAL) {
                out->dir[0] = -L->dx; out->dir[1] = -L->dy; out->dir[2] = -L->dz;
                Vec3Norm(out->dir);
                out->kind = UI_LIGHT_DIRECTIONAL;
                out->hasEye = 0;
                out->spotCos = -1.0f;
                return;
            }
            if (want == UI_LIGHT_SPOT) {
                out->dir[0] = -L->dx; out->dir[1] = -L->dy; out->dir[2] = -L->dz;
                Vec3Norm(out->dir);
                out->eye[0] = L->x; out->eye[1] = L->y; out->eye[2] = L->z;
                out->kind = UI_LIGHT_SPOT;
                out->hasEye = 1;
                out->spotCos = cosf(L->spot_angle * (PI_F / 180.0f));
                return;
            }
            /* Point: shadow camera at the light, looking at the scene later. */
            out->eye[0] = L->x; out->eye[1] = L->y; out->eye[2] = L->z;
            out->kind = UI_LIGHT_POINT;
            out->hasEye = 1;
            out->spotCos = -1.0f;
            out->dir[0] = 0.35f; out->dir[1] = 0.85f; out->dir[2] = 0.25f;
            return;
        }
    }
    PrimaryLightDir(scene, out->dir);
}

static void ExpandBounds(float minB[3], float maxB[3], const float w[3]) {
    for (int a = 0; a < 3; ++a) {
        if (w[a] < minB[a]) minB[a] = w[a];
        if (w[a] > maxB[a]) maxB[a] = w[a];
    }
}

static void RasterShadowSpriteCard(ShadowMap* sm, const UISprite3D* sp) {
    if (!sp || !sp->visible || !sp->castsShadow) return;
    /* Axis-aligned card on XZ facing the light (cheap caster proxy). */
    float hx = sp->w * 0.5f;
    float hy = sp->h;
    float c[3] = { sp->x, sp->y, sp->z };
    float corners[4][3] = {
        { c[0] - hx * sm->right[0], c[1], c[2] - hx * sm->right[2] },
        { c[0] + hx * sm->right[0], c[1], c[2] + hx * sm->right[2] },
        { c[0] + hx * sm->right[0], c[1] + hy, c[2] + hx * sm->right[2] },
        { c[0] - hx * sm->right[0], c[1] + hy, c[2] - hx * sm->right[2] }
    };
    float ls[4][3];
    for (int i = 0; i < 4; ++i) WorldToShadow(sm, corners[i], ls[i]);
    RasterShadowTri(sm, ls[0], ls[1], ls[2]);
    RasterShadowTri(sm, ls[0], ls[2], ls[3]);
}

static int BuildShadowMap(UIScene3D* scene, ShadowMap* sm, const ShadowLightInfo* light) {
    sm->res = SHADOW_MAP_RES;
    sm->depth = (float*)malloc((size_t)sm->res * (size_t)sm->res * sizeof(float));
    if (!sm->depth) return 0;
    for (int i = 0; i < sm->res * sm->res; ++i) sm->depth[i] = 1.0e9f;
    sm->kind = light->kind;
    sm->spotCos = light->spotCos;
    sm->hasEye = light->hasEye;
    sm->eye[0] = light->eye[0];
    sm->eye[1] = light->eye[1];
    sm->eye[2] = light->eye[2];

    float minB[3] = { 1e9f, 1e9f, 1e9f };
    float maxB[3] = { -1e9f, -1e9f, -1e9f };
    int casters = 0;
    for (int i = 0; i < scene->meshCount; ++i) {
        const UIMesh3D* mesh = scene->meshes[i];
        if (!mesh || !mesh->visible || !mesh->castsShadow || !mesh->positions) continue;
        const int triangles = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        for (int t = 0; t < triangles; ++t) {
            uint32_t idx[3];
            if (!MeshTriangle(mesh, t, idx)) continue;
            for (int v = 0; v < 3; ++v) {
                float w[3];
                MeshWorldVertex(mesh, idx[v], w);
                ExpandBounds(minB, maxB, w);
            }
            casters++;
        }
    }
    for (int i = 0; i < scene->spriteCount; ++i) {
        const UISprite3D* sp = &scene->sprites[i];
        if (!sp->visible || !sp->castsShadow) continue;
        float w0[3] = { sp->x - sp->w * 0.5f, sp->y, sp->z };
        float w1[3] = { sp->x + sp->w * 0.5f, sp->y + sp->h, sp->z };
        ExpandBounds(minB, maxB, w0);
        ExpandBounds(minB, maxB, w1);
        casters++;
    }
    if (!casters) {
        free(sm->depth);
        sm->depth = NULL;
        return 0;
    }
    sm->center[0] = (minB[0] + maxB[0]) * 0.5f;
    sm->center[1] = (minB[1] + maxB[1]) * 0.5f;
    sm->center[2] = (minB[2] + maxB[2]) * 0.5f;

    if (light->hasEye) {
        sm->forward[0] = sm->center[0] - light->eye[0];
        sm->forward[1] = sm->center[1] - light->eye[1];
        sm->forward[2] = sm->center[2] - light->eye[2];
        if (light->kind == UI_LIGHT_SPOT) {
            /* Prefer authored aim; fall back to center look. */
            sm->forward[0] = -light->dir[0];
            sm->forward[1] = -light->dir[1];
            sm->forward[2] = -light->dir[2];
        }
        Vec3Norm(sm->forward);
        sm->center[0] = light->eye[0];
        sm->center[1] = light->eye[1];
        sm->center[2] = light->eye[2];
    } else {
        sm->forward[0] = -light->dir[0];
        sm->forward[1] = -light->dir[1];
        sm->forward[2] = -light->dir[2];
        Vec3Norm(sm->forward);
    }

    float upHint[3] = { 0.0f, 1.0f, 0.0f };
    if (fabsf(Vec3Dot(sm->forward, upHint)) > 0.92f) {
        upHint[0] = 1.0f; upHint[1] = 0.0f; upHint[2] = 0.0f;
    }
    Vec3Cross(upHint, sm->forward, sm->right);
    Vec3Norm(sm->right);
    Vec3Cross(sm->forward, sm->right, sm->up);
    Vec3Norm(sm->up);

    float extent = 1.0f;
    for (int i = 0; i < scene->meshCount; ++i) {
        const UIMesh3D* mesh = scene->meshes[i];
        if (!mesh || !mesh->visible || !mesh->castsShadow || !mesh->positions) continue;
        const int triangles = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        for (int t = 0; t < triangles; ++t) {
            uint32_t idx[3];
            if (!MeshTriangle(mesh, t, idx)) continue;
            for (int v = 0; v < 3; ++v) {
                float w[3], ls[3];
                MeshWorldVertex(mesh, idx[v], w);
                WorldToShadow(sm, w, ls);
                extent = fmaxf(extent, fabsf(ls[0]));
                extent = fmaxf(extent, fabsf(ls[1]));
            }
        }
    }
    for (int i = 0; i < scene->spriteCount; ++i) {
        const UISprite3D* sp = &scene->sprites[i];
        if (!sp->visible || !sp->castsShadow) continue;
        float corners[2][3] = {
            { sp->x - sp->w * 0.5f, sp->y, sp->z },
            { sp->x + sp->w * 0.5f, sp->y + sp->h, sp->z }
        };
        for (int v = 0; v < 2; ++v) {
            float ls[3];
            WorldToShadow(sm, corners[v], ls);
            extent = fmaxf(extent, fabsf(ls[0]));
            extent = fmaxf(extent, fabsf(ls[1]));
        }
    }
    if (light->kind == UI_LIGHT_SPOT && light->spotCos > 0.0f) {
        /* Tighten map to the cone footprint at scene depth. */
        float depth = 0.0f;
        float mid[3] = {
            (minB[0] + maxB[0]) * 0.5f,
            (minB[1] + maxB[1]) * 0.5f,
            (minB[2] + maxB[2]) * 0.5f
        };
        float to[3] = { mid[0] - light->eye[0], mid[1] - light->eye[1], mid[2] - light->eye[2] };
        depth = fmaxf(40.0f, Vec3Dot(to, sm->forward));
        float sinA = sqrtf(fmaxf(0.0f, 1.0f - light->spotCos * light->spotCos));
        float coneR = depth * (sinA / fmaxf(1e-3f, light->spotCos));
        extent = fminf(extent, coneR * 1.15f);
    }
    sm->halfExtent = extent * 1.08f;

    for (int i = 0; i < scene->meshCount; ++i) {
        const UIMesh3D* mesh = scene->meshes[i];
        if (!mesh || !mesh->visible || !mesh->castsShadow || !mesh->positions) continue;
        const int triangles = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        for (int t = 0; t < triangles; ++t) {
            uint32_t idx[3];
            if (!MeshTriangle(mesh, t, idx)) continue;
            float ls[3][3];
            for (int v = 0; v < 3; ++v) {
                float w[3];
                MeshWorldVertex(mesh, idx[v], w);
                WorldToShadow(sm, w, ls[v]);
            }
            RasterShadowTri(sm, ls[0], ls[1], ls[2]);
        }
    }
    for (int i = 0; i < scene->spriteCount; ++i) {
        RasterShadowSpriteCard(sm, &scene->sprites[i]);
    }
    return 1;
}

static float SampleShadowPCF(const ShadowMap* sm, const float world[3]) {
    if (!sm || !sm->depth) return 1.0f;
    if (sm->kind == UI_LIGHT_SPOT && sm->hasEye && sm->spotCos > -0.999f) {
        float to[3] = {
            world[0] - sm->eye[0],
            world[1] - sm->eye[1],
            world[2] - sm->eye[2]
        };
        float len = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        if (len < 1e-5f) return 1.0f;
        float cosA = (to[0] * sm->forward[0] + to[1] * sm->forward[1] + to[2] * sm->forward[2]) / len;
        if (cosA < sm->spotCos) return 1.0f; /* outside cone = unshadowed by this light */
    }
    float ls[3];
    WorldToShadow(sm, world, ls);
    if (sm->hasEye && ls[2] < 0.0f) return 1.0f; /* behind the light */
    float u = (ls[0] / sm->halfExtent) * 0.5f + 0.5f;
    float v = (ls[1] / sm->halfExtent) * 0.5f + 0.5f;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return 1.0f;
    float bias = fmaxf(0.35f, sm->halfExtent * 0.0025f);
    float fx = u * (float)(sm->res - 1);
    float fy = v * (float)(sm->res - 1);
    int lit = 0, total = 0;
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            int x = (int)(fx + (float)ox);
            int y = (int)(fy + (float)oy);
            if (x < 0 || y < 0 || x >= sm->res || y >= sm->res) {
                lit++;
                total++;
                continue;
            }
            float mapZ = sm->depth[(size_t)y * (size_t)sm->res + (size_t)x];
            if (ls[2] <= mapZ + bias) lit++;
            total++;
        }
    }
    return total > 0 ? (float)lit / (float)total : 1.0f;
}

static void AccumLight(const UIScene3D* scene, float x, float y, float z,
                       float* outR, float* outG, float* outB) {
    float r = 0.35f, g = 0.35f, b = 0.40f; /* ambient */
    const char* prog = scene->activeShader;
    if (scene->shaders) {
        const char* a = UIShader_Active(scene->shaders);
        if (a) prog = a;
    }
    int lit = (strcmp(prog, "unlit") != 0);
    if (!lit || scene->mode == UI_GFX_MODE_2D) {
        *outR = 1.0f; *outG = 1.0f; *outB = 1.0f;
        return;
    }
    for (int i = 0; i < scene->lightCount; i++) {
        const UIPointLight* L = &scene->lights[i];
        if (!L->enabled) continue;
        float inten = 0.0f;
        if (L->kind == UI_LIGHT_DIRECTIONAL) {
            /* Flat directional fill — slight N·L via world +Y bias for floors. */
            float ndot = (-L->dy);
            if (ndot < 0.15f) ndot = 0.15f;
            if (ndot > 1.0f) ndot = 1.0f;
            inten = L->intensity * ndot;
        } else {
            float dx = x - L->x, dy = y - L->y, dz = z - L->z;
            float dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dist >= L->radius || dist < 1e-5f) continue;
            float t = 1.0f - dist / L->radius;
            t = t * t;
            inten = t * L->intensity;
            if (L->kind == UI_LIGHT_SPOT) {
                float inv = 1.0f / dist;
                float vx = dx * inv, vy = dy * inv, vz = dz * inv;
                float cos_a = vx * L->dx + vy * L->dy + vz * L->dz;
                float cos_cut = cosf(L->spot_angle * (3.14159265f / 180.0f));
                if (cos_a < cos_cut) continue;
                float rim = (cos_a - cos_cut) / fmaxf(1e-4f, 1.0f - cos_cut);
                inten *= rim * rim;
            }
        }
        r += (L->color.r / 255.0f) * inten;
        g += (L->color.g / 255.0f) * inten;
        b += (L->color.b / 255.0f) * inten;
    }
    /* hd2d rim — slight lift so sprites read against dark floors */
    if (strcmp(prog, "hd2d") == 0) {
        r += 0.08f; g += 0.07f; b += 0.10f;
    }
    if (r > 1.5f) r = 1.5f;
    if (g > 1.5f) g = 1.5f;
    if (b > 1.5f) b = 1.5f;
    *outR = r; *outG = g; *outB = b;
}

static void EnsureSpriteTexture(UISprite3D* sp, SDL_Renderer* r) {
    if (!sp || sp->texture || !sp->source || !r) return;
#if defined(MOCIDA_WEB)
    /* Same lazy/downscale path as ZoomImage — full-res sprite PNGs on web
       spiked heap + hitch on first Scene3D paint. */
    int edge = (int)ceilf(fmaxf(sp->w, sp->h));
    if (edge < 64) edge = 64;
    if (edge > 720) edge = 720;
    sp->texture = UIAsset_TryLoadTextureSized(r, sp->source, edge);
    if (!sp->texture)
        sp->texture = UIAsset_LoadTextureSized(r, sp->source, edge);
#else
    sp->texture = UIAsset_LoadTexture(r, sp->source);
#endif
    if (!sp->texture) {
        UI_WARN(UI_CAT_RENDER, "UIScene3D: failed to load '%s'", sp->source);
    }
}

static float ViewportTriangleShade(const UIMesh3D* mesh, const uint32_t vertices[3]) {
    const float* a = &mesh->positions[(size_t)vertices[0] * 3];
    const float* b = &mesh->positions[(size_t)vertices[1] * 3];
    const float* c = &mesh->positions[(size_t)vertices[2] * 3];
    const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
    const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
    const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
    const float length = sqrtf(nx * nx + ny * ny + nz * nz);
    if (length <= 0.0001f) return 0.53f;
    const float cosYaw = cosf(mesh->previewYaw), sinYaw = sinf(mesh->previewYaw);
    const float wx = nx * cosYaw + nz * sinYaw;
    const float wz = -nx * sinYaw + nz * cosYaw;
    return 0.53f + 0.47f * fabsf((wx * 0.32f + ny * 0.85f + wz * 0.41f) / length);
}

static SDL_Texture* EnsureGpuTexture(SceneTexture* image, SDL_Renderer* renderer) {
    if (!image || !renderer) return NULL;
    if (image->texture) return image->texture;
    if (image->surface) {
        image->texture = SDL_CreateTextureFromSurface(renderer, image->surface);
        SDL_DestroySurface(image->surface);
        image->surface = NULL;
    } else if (image->rgba && image->width > 0 && image->height > 0) {
        image->texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STATIC, image->width, image->height);
        if (image->texture) {
            SDL_UpdateTexture(image->texture, NULL, image->rgba, image->width * 4);
        }
    }
    if (image->texture) {
        SDL_SetTextureScaleMode(image->texture, SDL_SCALEMODE_LINEAR);
        SDL_SetTextureBlendMode(image->texture, SDL_BLENDMODE_BLEND);
    }
    return image->texture;
}

static bool ReserveViewportVertices(UIScene3D* scene, size_t needed) {
    if (needed <= scene->viewportCapacity) return true;
    if (needed > INT_MAX || needed > SIZE_MAX / sizeof(*scene->viewportVertices)) return false;
    size_t capacity = scene->viewportCapacity ? scene->viewportCapacity * 2 : 256;
    capacity = capacity < needed ? needed : capacity;
    if (capacity > SIZE_MAX / sizeof(*scene->viewportVertices)) capacity = needed;
    SDL_MocidaDepthVertex* vertices = realloc(scene->viewportVertices, capacity * sizeof(*vertices));
    if (!vertices) return false;
    scene->viewportVertices = vertices;
    scene->viewportCapacity = capacity;
    return true;
}

static bool ReserveViewportPbr(UIScene3D* scene, size_t needed) {
    if (needed <= scene->viewportPbrCapacity) return true;
    if (needed > INT_MAX || needed > SIZE_MAX / sizeof(*scene->viewportPbr)) return false;
    size_t capacity = scene->viewportPbrCapacity ? scene->viewportPbrCapacity * 2 : 256;
    capacity = capacity < needed ? needed : capacity;
    if (capacity > SIZE_MAX / sizeof(*scene->viewportPbr)) capacity = needed;
    SDL_MocidaPbrVertex* vertices = realloc(scene->viewportPbr, capacity * sizeof(*vertices));
    if (!vertices) return false;
    scene->viewportPbr = vertices;
    scene->viewportPbrCapacity = capacity;
    return true;
}

static int CompareViewportDepth(const void* a, const void* b) {
    const SDL_MocidaDepthVertex* left = a;
    const SDL_MocidaDepthVertex* right = b;
    const float dl = left[0].depth + left[1].depth + left[2].depth;
    const float dr = right[0].depth + right[1].depth + right[2].depth;
    return (dl < dr) - (dl > dr);
}

static void RenderViewportFallback(SDL_Renderer* renderer, SDL_MocidaDepthVertex* vertices, size_t count) {
    qsort(vertices, count / 3, 3 * sizeof(*vertices), CompareViewportDepth);
    SDL_Vertex* buffer = malloc(count * sizeof(*buffer));
    if (!buffer) return;
    for (size_t i = 0; i < count; ++i) buffer[i] = vertices[i].vertex;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (size_t i = 0; i < count;) {
        SDL_Texture* texture = vertices[i].texture;
        size_t end = i + 3;
        while (end < count && vertices[end].texture == texture) end += 3;
        SDL_RenderGeometry(renderer, texture, buffer + i, (int)(end - i), NULL, 0);
        i = end;
    }
    free(buffer);
}

static void RenderViewportMeshes(UIScene3D* scene, SDL_Renderer* renderer,
                                 const OrthoView* view, float opacity,
                                 ShadowMap* sharedShadow, const ShadowLightInfo* sharedLight) {
    size_t vertexCount = 0;
    float farDepth = INFINITY;
    float nearDepth = -INFINITY;
    SDL_MocidaDepthDraw depthDraw = (SDL_MocidaDepthDraw)SDL_GetPointerProperty(
        SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_MOCIDA_DEPTH_DRAW_POINTER, NULL);
    SDL_MocidaPbrDraw pbrDraw = (SDL_MocidaPbrDraw)SDL_GetPointerProperty(
        SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_MOCIDA_PBR_DRAW_POINTER, NULL);
    const int usePbr = pbrDraw != NULL;

    ShadowLightInfo slightLocal;
    ShadowMap shadowLocal = {0};
    ShadowMap* shadowMap = sharedShadow;
    ShadowLightInfo slight;
    int freeShadow = 0;
    if (sharedLight) {
        slight = *sharedLight;
    } else {
        ResolveShadowLight(scene, &slightLocal);
        slight = slightLocal;
    }
    if (!shadowMap) {
        shadowMap = &shadowLocal;
        if (AnyShadowLight(scene)) {
            BuildShadowMap(scene, shadowMap, &slight);
            freeShadow = 1;
        }
    }
    const int haveShadows = shadowMap && shadowMap->depth != NULL;
    float lightDirection[3] = { slight.dir[0], slight.dir[1], slight.dir[2] };
    if (haveShadows && slight.kind == UI_LIGHT_POINT) {
        /* Shading L points toward the point light (opposite of shadow look). */
        lightDirection[0] = -shadowMap->forward[0];
        lightDirection[1] = -shadowMap->forward[1];
        lightDirection[2] = -shadowMap->forward[2];
    }

    /* Camera eye for view vector (orbit target + view +Z * distance). */
    const float eyeDist = view->distance > 0.0f ? view->distance : 800.0f;
    float eye[3] = {
        scene->camera.x + (-view->sy * view->cp) * eyeDist,
        scene->camera.y + (view->sp) * eyeDist,
        scene->camera.z + (view->cy * view->cp) * eyeDist
    };

    for (int i = 0; i < scene->meshCount; ++i) {
        const UIMesh3D* mesh = scene->meshes[i];
        if (!mesh->visible || !mesh->positions || mesh->color.a <= 0.0f) continue;
        SDL_Texture* texture = NULL;
        bool blends = false;
        float alphaCutoff = -1.0f;
        if (mesh->textureSlot > 0) {
            SceneTexture* image = &scene->textures[mesh->textureSlot - 1];
            if (image->surface) {
                // Keep the mask sharp on renderers without a fragment alpha test.
                if (!depthDraw && image->mask && SDL_LockSurface(image->surface)) {
                    for (int y = 0; y < image->height; ++y) {
                        Uint8* line = (Uint8*)image->surface->pixels + (size_t)y * image->surface->pitch;
                        for (int x = 0; x < image->width; ++x) {
                            line[(size_t)x * 4 + 3] = image->mask[(size_t)y * image->width + x] >=
                                image->cutoff * 255.0f ? 255 : 0;
                        }
                    }
                    SDL_UnlockSurface(image->surface);
                }
                image->texture = SDL_CreateTextureFromSurface(renderer, image->surface);
                SDL_DestroySurface(image->surface);
                image->surface = NULL;
                if (image->texture) {
                    SDL_SetTextureScaleMode(image->texture, SDL_SCALEMODE_LINEAR);
                    SDL_SetTextureBlendMode(image->texture, SDL_BLENDMODE_BLEND);
                }
            }
            texture = image->texture;
            if (texture && depthDraw && image->mask) alphaCutoff = image->cutoff;
            blends = texture && image->blends && alphaCutoff < 0.0f;
        }
        SceneTexture* mrImage = mesh->mrSlot > 0 ? &scene->textures[mesh->mrSlot - 1] : NULL;
        SceneTexture* nrmImage = mesh->normalSlot > 0 ? &scene->textures[mesh->normalSlot - 1] : NULL;
        const SceneTexture* mrTex = mrImage;
        const SceneTexture* nrmTex = nrmImage;
        const SceneTexture* aoTex = mesh->aoSlot > 0 ? &scene->textures[mesh->aoSlot - 1] : NULL;
        SDL_Texture* mrGpu = usePbr && mrImage ? EnsureGpuTexture(mrImage, renderer) : NULL;
        SDL_Texture* nrmGpu = usePbr && nrmImage ? EnsureGpuTexture(nrmImage, renderer) : NULL;

        float fillR, fillG, fillB;
        AccumLight(scene, mesh->x, mesh->y, mesh->z, &fillR, &fillG, &fillB);
        const float lightRGB[3] = {
            fmaxf(0.35f, fillR),
            fmaxf(0.35f, fillG),
            fmaxf(0.35f, fillB)
        };
        const float albedoFactor[3] = {
            mesh->color.r / 255.0f,
            mesh->color.g / 255.0f,
            mesh->color.b / 255.0f
        };
        const float alpha = mesh->color.a * opacity;
        /* Local-space light for ProjectViewportTriangle's lightDot (mesh yaw). */
        float localLight[3] = { lightDirection[0], lightDirection[1], lightDirection[2] };
        {
            const float cy = cosf(mesh->previewYaw), sy = sinf(mesh->previewYaw);
            float lx = localLight[0], lz = localLight[2];
            localLight[0] = lx * cy - lz * sy;
            localLight[2] = lx * sy + lz * cy;
        }
        const int triangles = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        for (int t = 0; t < triangles; ++t) {
            uint32_t indices[3];
            if (!MeshTriangle(mesh, t, indices)) continue;
            OrthoPoint projected[4];
            bool backFacing = false;
            const int count = ProjectViewportTriangle(view, &scene->camera, mesh, indices,
                mesh->normals ? localLight : NULL, projected, mesh->normals ? &backFacing : NULL);
            if (count < 3) continue;
            const size_t grow = (size_t)(count - 2) * 3;
            if (!ReserveViewportVertices(scene, vertexCount + grow) ||
                (usePbr && !ReserveViewportPbr(scene, vertexCount + grow))) {
                UI_WARN(UI_CAT_RENDER, "Scene3D: could not allocate viewport geometry");
                if (freeShadow) free(shadowMap->depth);
                return;
            }
            const float flatShade = mesh->normals ? 1.0f : ViewportTriangleShade(mesh, indices);
            const float lightSign = backFacing ? -1.0f : 1.0f;
            for (int face = 1; face + 1 < count; ++face) {
                const int corners[3] = { 0, face, face + 1 };
                for (int v = 0; v < 3; ++v) {
                    const OrthoPoint point = projected[corners[v]];
                    /* Approximate source vertex for attributes (fan corner). */
                    const uint32_t src = indices[corners[v] == 0 ? 0 : (corners[v] == face ? 1 : 2)];
                    float uv[2] = { point.uv.x, point.uv.y };
                    float metal = mesh->metallic;
                    float rough = mesh->roughness <= 0.04f ? 0.04f : mesh->roughness;
                    float ao = mesh->ao > 0.0f ? mesh->ao : 1.0f;
                    if (mrTex) {
                        float mr[4];
                        SampleTextureRGBA(mrTex, uv[0], uv[1], mr);
                        /* glTF MR map: G = roughness, B = metalness. */
                        rough = fminf(1.0f, fmaxf(0.04f, mr[1] * mesh->roughness));
                        metal = fminf(1.0f, fmaxf(0.0f, mr[2] * mesh->metallic));
                    }
                    if (aoTex) {
                        float occ[4];
                        SampleTextureRGBA(aoTex, uv[0], uv[1], occ);
                        ao *= occ[0];
                    }
                    float world[3];
                    MeshWorldVertex(mesh, src, world);
                    float N[3];
                    if (mesh->normals) {
                        MeshWorldNormal(mesh, src, N);
                        if (lightSign < 0.0f) {
                            N[0] = -N[0]; N[1] = -N[1]; N[2] = -N[2];
                        }
                        ApplyNormalMap(mesh, src, uv, nrmTex, N);
                    } else {
                        N[0] = 0.0f; N[1] = 1.0f; N[2] = 0.0f;
                    }
                    float V[3] = { eye[0] - world[0], eye[1] - world[1], eye[2] - world[2] };
                    Vec3Norm(V);
                    float Ldir[3] = { lightDirection[0], lightDirection[1], lightDirection[2] };
                    if (haveShadows && slight.kind == UI_LIGHT_POINT && slight.hasEye) {
                        Ldir[0] = slight.eye[0] - world[0];
                        Ldir[1] = slight.eye[1] - world[1];
                        Ldir[2] = slight.eye[2] - world[2];
                        Vec3Norm(Ldir);
                    }
                    float shadow = 1.0f;
                    if (haveShadows) shadow = SampleShadowPCF(shadowMap, world);
                    float lit[3];
                    if (mesh->normals) {
                        ShadePBR(N, V, Ldir, albedoFactor, metal, rough, ao,
                                 lightRGB, shadow, lit);
                    } else {
                        float shade = flatShade * (0.75f + 0.25f * (1.0f - metal)) * (0.35f + 0.65f * shadow);
                        lit[0] = albedoFactor[0] * lightRGB[0] * shade;
                        lit[1] = albedoFactor[1] * lightRGB[1] * shade;
                        lit[2] = albedoFactor[2] * lightRGB[2] * shade;
                    }
                    const SDL_FColor color = {
                        fminf(1.8f, lit[0]),
                        fminf(1.8f, lit[1]),
                        fminf(1.8f, lit[2]),
                        alpha
                    };
                    farDepth = fminf(farDepth, point.depth);
                    nearDepth = fmaxf(nearDepth, point.depth);
                    const bool opaqueVert = !blends && alpha >= 1.0f;
                    scene->viewportVertices[vertexCount] = (SDL_MocidaDepthVertex){
                        { point.screen, color, point.uv }, texture, point.depth, alphaCutoff, opaqueVert
                    };
                    if (usePbr) {
                        float tw = 1.0f;
                        float tx = 1.0f, ty = 0.0f, tz = 0.0f;
                        if (mesh->tangents) {
                            const float* T = &mesh->tangents[(size_t)src * 4];
                            const float cy = cosf(mesh->previewYaw), sy = sinf(mesh->previewYaw);
                            tx = T[0] * cy + T[2] * sy;
                            ty = T[1];
                            tz = -T[0] * sy + T[2] * cy;
                            tw = T[3];
                        }
                        /* Pixel PBR: albedo factor in color; maps sampled in shader. */
                        const SDL_FColor factor = {
                            albedoFactor[0], albedoFactor[1], albedoFactor[2], alpha
                        };
                        scene->viewportPbr[vertexCount] = (SDL_MocidaPbrVertex){
                            { point.screen, factor, point.uv },
                            texture,
                            mrGpu,
                            nrmGpu,
                            point.depth,
                            alphaCutoff,
                            opaqueVert,
                            N[0], N[1], N[2],
                            tx, ty, tz, tw,
                            metal, rough, ao, shadow
                        };
                    }
                    vertexCount++;
                }
            }
        }
    }
    if (freeShadow) free(shadowMap->depth);
    if (!vertexCount) return;

    const bool perspective = view->distance > 0.0f;
    const float range = nearDepth - farDepth;
    const float depthScale = range > 0.0f ? 0.998f / range : 0.0f;
    const float depthBias = range > 0.0f ? 0.001f : 0.5f;
    const SDL_MocidaDepthProjection projection = { depthBias + nearDepth * depthScale, -depthScale };
    for (size_t i = 0; i < vertexCount; ++i) {
        const float depth = scene->viewportVertices[i].depth;
        const float mapped = perspective ? 1.0f / depth : depthBias + (nearDepth - depth) * depthScale;
        scene->viewportVertices[i].depth = mapped;
        if (usePbr) scene->viewportPbr[i].depth = mapped;
    }
    if (usePbr) {
        SDL_MocidaPbrVertex* vertices = scene->viewportPbr;
        size_t opaqueCount = 0;
        for (size_t i = 0; i < vertexCount; i += 3) {
            if (!vertices[i].opaque) continue;
            if (opaqueCount != i) {
                SDL_MocidaPbrVertex triangle[3];
                memcpy(triangle, vertices + opaqueCount, sizeof(triangle));
                memcpy(vertices + opaqueCount, vertices + i, sizeof(triangle));
                memcpy(vertices + i, triangle, sizeof(triangle));
            }
            opaqueCount += 3;
        }
        float fillR, fillG, fillB;
        AccumLight(scene, scene->camera.x, scene->camera.y, scene->camera.z, &fillR, &fillG, &fillB);
        SDL_MocidaPbrLight pbrLight = {
            lightDirection[0], lightDirection[1], lightDirection[2],
            fmaxf(0.35f, fillR), fmaxf(0.35f, fillG), fmaxf(0.35f, fillB),
            0.0f, 0.0f, 1.0f,
            perspective ? projection.clip_z_scale : 0.0f,
            perspective ? projection.clip_z_bias : 0.0f
        };
        {
            float vx = eye[0] - scene->camera.x;
            float vy = eye[1] - scene->camera.y;
            float vz = eye[2] - scene->camera.z;
            float len = sqrtf(vx * vx + vy * vy + vz * vz);
            if (len > 1e-5f) {
                pbrLight.vx = vx / len;
                pbrLight.vy = vy / len;
                pbrLight.vz = vz / len;
            }
        }
        if (pbrDraw(renderer, vertices, (int)vertexCount, (int)opaqueCount, &pbrLight)) {
            static bool loggedPbr = false;
            if (!loggedPbr) {
                UI_INFO(UI_CAT_RENDER, "Scene3D: Direct3D 12 pixel PBR active");
                loggedPbr = true;
            }
            return;
        }
    }
    if (depthDraw) {
        SDL_MocidaDepthVertex* vertices = scene->viewportVertices;
        size_t opaqueCount = 0;
        for (size_t i = 0; i < vertexCount; i += 3) {
            if (!vertices[i].opaque) continue;
            if (opaqueCount != i) {
                SDL_MocidaDepthVertex triangle[3];
                memcpy(triangle, vertices + opaqueCount, sizeof(triangle));
                memcpy(vertices + opaqueCount, vertices + i, sizeof(triangle));
                memcpy(vertices + i, triangle, sizeof(triangle));
            }
            opaqueCount += 3;
        }
        if (vertexCount > opaqueCount) {
            qsort(vertices + opaqueCount, (vertexCount - opaqueCount) / 3,
                  3 * sizeof(*vertices), CompareViewportDepth);
        }
        if (depthDraw(renderer, vertices, (int)vertexCount, (int)opaqueCount, perspective ? &projection : NULL)) {
            static bool loggedDepth = false;
            if (!loggedDepth) {
                UI_INFO(UI_CAT_RENDER, "Scene3D: Direct3D 12 depth buffer active");
                loggedDepth = true;
            }
            return;
        }
        static bool warnedDepth = false;
        if (!warnedDepth) {
            UI_WARN(UI_CAT_RENDER, "Scene3D: Direct3D 12 depth pass failed: %s", SDL_GetError());
            warnedDepth = true;
        }
    }
    RenderViewportFallback(renderer, scene->viewportVertices, vertexCount);
}

void UIScene3D_Render(UIScene3D* scene, SDL_Renderer* renderer,
                      float originX, float originY, float opacity) {
    if (!scene || !renderer || opacity <= 0.0f) return;
    scene->originX = originX;
    scene->originY = originY;

    if (scene->background.a > 0.0f) {
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer,
                               (Uint8)scene->background.r,
                               (Uint8)scene->background.g,
                               (Uint8)scene->background.b,
                               (Uint8)(scene->background.a * opacity * 255.0f));
        SDL_FRect bg = { originX, originY, scene->width, scene->height };
        SDL_RenderFillRect(renderer, &bg);
    }

    const UICamera3D* cam = &scene->camera;
    float zoom = cam->zoom > 0.01f ? cam->zoom : 1.0f;
    float parallax = (scene->mode == UI_GFX_MODE_2D) ? 0.0f : 0.35f;

    ShadowLightInfo slight;
    ShadowMap sharedShadow = {0};
    int haveSharedShadow = 0;
    if (scene->mode == UI_GFX_MODE_ORTHOGRAPHIC && AnyShadowLight(scene)) {
        ResolveShadowLight(scene, &slight);
        haveSharedShadow = BuildShadowMap(scene, &sharedShadow, &slight);
    }

    /* ---- sprites ---- */
    SortKey keys[UI_SCENE_MAX_SPRITES];
    int n = 0;
    for (int i = 0; i < scene->spriteCount; i++) {
        if (!scene->sprites[i].visible) continue;
        keys[n].index = i;
        keys[n].depth = scene->sprites[i].z;
        keys[n].y = scene->sprites[i].y;
        n++;
    }
    qsort(keys, (size_t)n, sizeof(SortKey), CmpSortKey);

    for (int k = 0; k < n; k++) {
        UISprite3D* sp = &scene->sprites[keys[k].index];
        EnsureSpriteTexture(sp, renderer);
        if (!sp->texture) continue;

        float sx = (sp->x - cam->x) * zoom;
        float sy = (sp->y - cam->y) * zoom;
        sy += sp->z * parallax * zoom;

        float lr, lg, lb;
        AccumLight(scene, sp->x, sp->y, sp->z, &lr, &lg, &lb);
        float shadow = 1.0f;
        if (haveSharedShadow) {
            float world[3] = { sp->x, sp->y + sp->h * 0.35f, sp->z };
            shadow = SampleShadowPCF(&sharedShadow, world);
            shadow = 0.40f + 0.60f * shadow;
        }

        Uint8 cr = (Uint8)fminf(255.0f, (float)sp->tint.r * lr * shadow);
        Uint8 cg = (Uint8)fminf(255.0f, (float)sp->tint.g * lg * shadow);
        Uint8 cb = (Uint8)fminf(255.0f, (float)sp->tint.b * lb * shadow);
        Uint8 ca = (Uint8)fminf(255.0f, sp->opacity * opacity * sp->tint.a * 255.0f);

        SDL_SetTextureColorMod(sp->texture, cr, cg, cb);
        SDL_SetTextureAlphaMod(sp->texture, ca);
        SDL_SetTextureBlendMode(sp->texture, SDL_BLENDMODE_BLEND);

        float angle = sp->rotation;
        if (sp->billboard == UI_BILLBOARD_Y_AXIS) {
            angle -= cam->yaw; /* keep upright relative to yaw */
        } else if (sp->billboard == UI_BILLBOARD_SPHERICAL) {
            angle -= cam->yaw;
            /* pitch foreshorten */
            sy -= sinf(cam->pitch * 0.0174532925f) * sp->h * 0.15f;
        }

        SDL_FRect dst = {
            originX + sx - sp->w * 0.5f * zoom,
            originY + sy - sp->h * zoom,
            sp->w * zoom,
            sp->h * zoom
        };
        SDL_FPoint center = { dst.w * 0.5f, dst.h };
        SDL_RenderTextureRotated(renderer, sp->texture, NULL, &dst,
                                 angle, &center, SDL_FLIP_NONE);

        /* Soft blob only outside the orthographic depth-map path. */
        if (sp->castsShadow && scene->mode != UI_GFX_MODE_2D && AnyShadowLight(scene) &&
            scene->mode != UI_GFX_MODE_ORTHOGRAPHIC) {
            float ldir[3];
            PrimaryLightDir(scene, ldir);
            float ox = (-ldir[0]) * dst.w * 0.18f;
            float oy = (ldir[2]) * dst.h * 0.06f;
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)(44 * opacity));
            SDL_FRect shadowRect = {
                dst.x + dst.w * 0.15f + ox,
                originY + sy + 2.0f + oy,
                dst.w * 0.7f,
                fmaxf(4.0f, dst.h * 0.12f)
            };
            SDL_RenderFillRect(renderer, &shadowRect);
        }
    }

    if (scene->mode == UI_GFX_MODE_ORTHOGRAPHIC) {
        const OrthoView view = BuildOrthoView(scene);
        RenderOrthoGrid(scene, renderer, &view, opacity);
        RenderViewportMeshes(scene, renderer, &view, opacity,
                             haveSharedShadow ? &sharedShadow : NULL,
                             haveSharedShadow ? &slight : NULL);
        free(sharedShadow.depth);
        RenderTransformGizmo(scene, renderer, &view, opacity);
        return;
    }
    free(sharedShadow.depth);

    /* ---- meshes (painter-sorted flat fill + edge outline) ---- */
    const float yawR = cam->yaw * 0.0174532925643f;
    const float pitchR = cam->pitch * 0.0174532925643f;
    const float cy = cosf(yawR), sy = sinf(yawR);
    const float cp = cosf(pitchR), sp = sinf(pitchR);
    for (int i = 0; i < scene->meshCount; i++) {
        const UIMesh3D* m = scene->meshes[i];
        if (!m->visible || !m->positions) continue;
        float lr, lg, lb;
        AccumLight(scene, m->x, m->y, m->z, &lr, &lg, &lb);
        float fr = fminf(1.0f, ((float)m->color.r / 255.0f) * lr);
        float fg = fminf(1.0f, ((float)m->color.g / 255.0f) * lg);
        float fb = fminf(1.0f, ((float)m->color.b / 255.0f) * lb);
        float fa = m->color.a * opacity;
        Uint8 er = (Uint8)fminf(255.0f, fr * 0.55f * 255.0f);
        Uint8 eg = (Uint8)fminf(255.0f, fg * 0.55f * 255.0f);
        Uint8 eb = (Uint8)fminf(255.0f, fb * 0.55f * 255.0f);
        Uint8 ea = (Uint8)(fa * 255.0f);
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

        int triCount = m->indexCount > 0 ? m->indexCount / 3
                                         : m->vertexCount / 3;
        if (triCount <= 0) continue;
        if (triCount > 256) triCount = 256;

        MeshTriKey order[256];
        int nTri = 0;
        for (int t = 0; t < triCount; t++) {
            uint32_t vertices[3];
            if (!MeshTriangle(m, t, vertices)) continue;
            const float* p0 = &m->positions[(size_t)vertices[0] * 3];
            const float* p1 = &m->positions[(size_t)vertices[1] * 3];
            const float* p2 = &m->positions[(size_t)vertices[2] * 3];
            float az = 0.0f;
            MeshTriKey* key = &order[nTri++];
            const float* verts[3] = { p0, p1, p2 };
            for (int v = 0; v < 3; v++) {
                const float lx = verts[v][0] * m->scale;
                const float ly = verts[v][1] * m->scale;
                const float lz = verts[v][2] * m->scale;
                const float x1 = lx * cy + lz * sy;
                const float z1 = -lx * sy + lz * cy;
                const float y2 = ly * cp - z1 * sp;
                const float z2 = ly * sp + z1 * cp;
                az += z2;
                key->projected[v].x = originX + (x1 + m->x - cam->x) * zoom;
                key->projected[v].y = originY + (y2 + m->y - cam->y) * zoom
                                     + (z2 + m->z) * parallax * zoom;
            }
            key->depth = az * (1.0f / 3.0f) + m->z;
            key->shade = 0.70f + 0.30f * (0.5f + 0.5f * tanhf(key->depth * 0.025f));
        }
        qsort(order, (size_t)nTri, sizeof(MeshTriKey), CmpMeshTriKey);

        for (int k = 0; k < nTri; k++) {
            const SDL_FPoint* pts = order[k].projected;
            const float shade = order[k].shade;
            SDL_FColor face = {
                fminf(1.0f, fr * shade),
                fminf(1.0f, fg * shade),
                fminf(1.0f, fb * shade),
                fa
            };
            SDL_Vertex gv[3];
            for (int v = 0; v < 3; v++) {
                gv[v].position = pts[v];
                gv[v].color = face;
                gv[v].tex_coord = (SDL_FPoint){ 0.0f, 0.0f };
            }
            SDL_RenderGeometry(renderer, NULL, gv, 3, NULL, 0);

            SDL_SetRenderDrawColor(renderer, er, eg, eb, ea);
            const SDL_FPoint outline[4] = { pts[0], pts[1], pts[2], pts[0] };
            SDL_RenderLines(renderer, outline, 4);
        }
    }
}
