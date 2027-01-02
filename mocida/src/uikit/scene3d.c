#include <uikit/scene3d.h>
#include <uikit/asset.h>
#include <uikit/debug.h>
#include <uikit/input.h>
#include <uikit/gpu_mesh.h>
#include "gpu_vsm.h"
#include <uikit/gpu_gi.h>
#include <SDL3/SDL_mocida_depth.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define UI_SCENE_MAX_SPRITES   512
#include "scene_light_pool.h"
/* Area-9 ContinuousWorld can mount ~456 Mesh3D; keep headroom above that. */
#define UI_SCENE_MAX_MESHES    8192
#define UI_SCENE_MAX_COLLIDERS 192

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Soft-25D 1×1 white fallback — process-wide, freed by ClearProcessCaches
   while the owning renderer is still alive. */
static SDL_Texture*  g_softWhite  = NULL;
static SDL_Renderer* g_softWhiteR = NULL;
/* GPU material vertex scratch — heap, not BSS; freed with process caches. */
static float*  g_gpuVerts = NULL;
static size_t  g_gpuVertsCap = 0;

void UIScene3D_ClearProcessCaches(void) {
    if (g_softWhite) {
        SDL_DestroyTexture(g_softWhite);
        g_softWhite = NULL;
    }
    g_softWhiteR = NULL;
    free(g_gpuVerts);
    g_gpuVerts = NULL;
    g_gpuVertsCap = 0;
}

static void MeshPointWorld(const UIMesh3D* mesh, float lx, float ly, float lz,
                           float* x, float* y, float* z);

typedef struct {
    int mapEdge;
    int alphaCutout;
    UIMeshSurface surface;
    int groups;
    int* weld;
    float* normals;
    float* shade;
} UIMeshDetail;

typedef struct {
    float position[3];
    int vertex;
} UIMeshWeldKey;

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
    int width, height;
    float cutoff;
    bool blends;
} SceneTexture;

typedef struct {
    uint32_t* indices;
    int count;
    int resolution;
} ViewportLod;

// Public mesh pointers are retained by the host. Pages never move when the
// scene grows, and no individual mesh allocation is needed for a slot.
enum { UI_MESH_PAGE_SIZE = 128 };
typedef struct {
    UIMesh3D meshes[UI_MESH_PAGE_SIZE];
    UIMeshDetail details[UI_MESH_PAGE_SIZE];
    UIMeshPose history[UI_MESH_PAGE_SIZE];
} UISceneMeshPage;

#define SCENE_SLOT(s, i, field) ((s)->meshPages[(i) / UI_MESH_PAGE_SIZE]->field[(i) % UI_MESH_PAGE_SIZE])
#define SCENE_MESH(s, i) SCENE_SLOT(s, i, meshes)
#define SCENE_DETAIL(s, i) SCENE_SLOT(s, i, details)
#define SCENE_HISTORY(s, i) SCENE_SLOT(s, i, history)

struct UIScene3D {
    /* Keep the widget type as the first member. */
    const char* __widget_type;
    float width;
    float height;
    UIGfxMode mode;
    UIColor background;
    UICamera3D camera;
    UIShaderLibrary* shaders;
    int ownsShaders; /* 1 when shaders destroyed with the scene */
    char activeShader[64];

    UISprite3D sprites[UI_SCENE_MAX_SPRITES];
    int spriteCount;
    UILightPool lights;
    int lightCount;
    float daylightHour;
    UISceneMeshPage* meshPages[UI_SCENE_MAX_MESHES / UI_MESH_PAGE_SIZE];
    void* meshScratch;
    int meshScratchCount;
    int meshCount;

    UIMesh3D** viewportOverflow;
    size_t viewportOverflowCapacity;
    SceneTexture* textures;
    size_t textureCount;
    size_t textureCapacity;
    SDL_MocidaDepthVertex* viewportVertices;
    size_t viewportCapacity;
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
    float originX, originY;

    UICollider3D colliders[UI_SCENE_MAX_COLLIDERS];
    UICollider3D** overflowColliders;
    size_t overflowColliderCapacity;
    int colliderCount;
    UIFpsController fps;
    Uint64 fpsLastPC;
    float* depthBuf;
    uint32_t* colorBuf;   /* RGBA8888 Godot-like opaque/alpha framebuffer */
    uint32_t* colorScratch; /* edge-AA resolve target */
    SDL_Texture* colorTex;
    int depthW;
    int depthH;
    UICamera3D previousCamera;
    float previousProjectionX, previousProjectionY;
    int previousW, previousH;
    int previousMaterialFrame;
    ViewportLod* lods;
    int lodCount;
    SDL_Texture* viewportAA;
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
    s->background = (UIColor){ 0, 0, 0, 0 };
    s->camera.zoom = 1.0f;
    s->moveTarget = -1;
    s->moveAxis = -1;
    s->fps.eyeHeight = 170.0f; /* ~1.7m if 100 units = 1m */
    s->fps.radius = 28.0f;
    s->fps.moveSpeed = 260.0f;
    s->fps.sprintSpeed = 360.0f;
    s->fps.mouseSens = 0.10f;
    s->fps.gravity = 1600.0f;
    s->fps.jumpSpeed = 420.0f;
    /* Head.gd y_limit = 90° — clamp just under gimbal lock. */
    s->fps.pitchMin = -89.0f;
    s->fps.pitchMax = 89.0f;
    s->fps.floorY = 500.0f;
    s->fps.nearExitZ = 0.0f;
    s->fps.accel = 8.0f;   /* MovementController.gd acceleration */
    s->fps.decel = 10.0f;  /* MovementController.gd deceleration */
    s->fps.airControl = 0.30f;
    s->fps.stepInterval = 95.0f;
    s->fps.stepAccum = 0.0f;
    s->fps.stepPulse = 0;
    s->fps.lookSettle = 0;
    s->fps.surface = 0;
    s->fps.lookFov = 78.0f;
    s->fps.sprintFovMul = 1.05f; /* Sprint.gd fov_multiplier */
    s->fps.eyeLive = 0.0f;       /* filled on first Update */
    s->fps.crouchEye = 0.0f;     /* 0 → 0.58 * eyeHeight */
    s->fps.crouching = 0;
    s->fps.inForward = 0.0f;
    s->fps.inStrafe = 0.0f;
    s->fps.inSprint = 0;
    s->fps.inCrouch = 0;
    s->fps.inJump = 0;
    s->fps.inUncapture = 0;
    s->fps.inCapture = 0;
    snprintf(s->activeShader, sizeof(s->activeShader), "hd2d");
    return s;
}

static void ClearViewportLods(UIScene3D* scene) {
    for (int i = 0; i < scene->lodCount; ++i) free(scene->lods[i].indices);
    free(scene->lods);
    scene->lods = NULL;
    scene->lodCount = 0;
}

void UIScene3D_Destroy(UIScene3D* scene) {
    if (!scene) return;
    ClearViewportLods(scene);
    for (size_t i = 0; i < scene->textureCount; ++i) {
        SDL_DestroySurface(scene->textures[i].surface);
        SDL_DestroyTexture(scene->textures[i].texture);
        free(scene->textures[i].mask);
    }
    free(scene->textures);
    if (scene->viewportAA) SDL_DestroyTexture(scene->viewportAA);
    free(scene->viewportVertices);
    UIScene3D_ClearColliders(scene);
    free(scene->overflowColliders);
    UIScene3D_DisableFps(scene);
    UIScene3D_ClearSprites(scene);
    for (int i = UI_SCENE_MAX_MESHES; i < scene->meshCount; ++i) {
        UIMesh3D* mesh = scene->viewportOverflow[i - UI_SCENE_MAX_MESHES];
        free(mesh->positions);
        free(mesh->normals);
        free(mesh->tangents);
        free(mesh->uvs);
        free(mesh->lightmapUvs);
        free(mesh->indices);
        free(mesh->pickId);
        free(mesh->previousVertices);
        free(mesh->albedoPath);
        free(mesh->normalPath);
        free(mesh->roughPath);
        free(mesh->aoPath);
        if (mesh->albedo) SDL_DestroyTexture(mesh->albedo);
        if (mesh->albedoSurf) SDL_DestroySurface(mesh->albedoSurf);
        if (mesh->normalSurf) SDL_DestroySurface(mesh->normalSurf);
        if (mesh->roughSurf) SDL_DestroySurface(mesh->roughSurf);
        if (mesh->aoSurf) SDL_DestroySurface(mesh->aoSurf);
        free(mesh);
    }
    free(scene->viewportOverflow);
    for (int i = 0; i < scene->meshCount && i < UI_SCENE_MAX_MESHES; i++) {
        free(SCENE_MESH(scene, i).normals);
        free(SCENE_MESH(scene, i).tangents);
        free(SCENE_MESH(scene, i).pickId);
        free(SCENE_MESH(scene, i).positions);
        free(SCENE_MESH(scene, i).previousVertices);
        free(SCENE_DETAIL(scene, i).weld);
        free(SCENE_DETAIL(scene, i).normals);
        free(SCENE_DETAIL(scene, i).shade);
        free(SCENE_MESH(scene, i).uvs);
        free(SCENE_MESH(scene, i).lightmapUvs);
        free(SCENE_MESH(scene, i).indices);
        free(SCENE_MESH(scene, i).albedoPath);
        free(SCENE_MESH(scene, i).normalPath);
        free(SCENE_MESH(scene, i).roughPath);
        free(SCENE_MESH(scene, i).aoPath);
        if (SCENE_MESH(scene, i).albedo) SDL_DestroyTexture(SCENE_MESH(scene, i).albedo);
        if (SCENE_MESH(scene, i).albedoSurf) SDL_DestroySurface(SCENE_MESH(scene, i).albedoSurf);
        if (SCENE_MESH(scene, i).normalSurf) SDL_DestroySurface(SCENE_MESH(scene, i).normalSurf);
        if (SCENE_MESH(scene, i).roughSurf) SDL_DestroySurface(SCENE_MESH(scene, i).roughSurf);
        if (SCENE_MESH(scene, i).aoSurf) SDL_DestroySurface(SCENE_MESH(scene, i).aoSurf);
    }
    if (scene->ownsShaders && scene->shaders) {
        UIShader_DestroyLibrary(scene->shaders);
        scene->shaders = NULL;
    }
    free(scene->depthBuf);
    free(scene->colorBuf);
    free(scene->colorScratch);
    if (scene->colorTex) SDL_DestroyTexture(scene->colorTex);
    FreeLightPool(&scene->lights);
    for (int page = 0; page < UI_SCENE_MAX_MESHES / UI_MESH_PAGE_SIZE; ++page)
        free(scene->meshPages[page]);
    free(scene->meshScratch);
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
    if (scene && (mode == UI_GFX_MODE_ORTHOGRAPHIC || scene->meshCount <= UI_SCENE_MAX_MESHES)) {
        scene->mode = mode;
    }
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
    if (!scene) return NULL;
    UIPointLight* L = ReserveLight(&scene->lights, scene->lightCount);
    if (!L) return NULL;
    ++scene->lightCount;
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
    return LightSlot(&scene->lights, index);
}

int UIScene3D_LightCount(const UIScene3D* scene) {
    return scene ? scene->lightCount : 0;
}

void UIScene3D_ClearLights(UIScene3D* scene) {
    if (!scene) return;
    scene->lightCount = 0;
}

static const UIMesh3D* ShadowMeshAt(const UIScene3D* scene, int index) {
    return &SCENE_MESH(scene, index);
}

static UIMesh3D* NextSceneMesh(UIScene3D* scene) {
    const int i = scene->meshCount;
    const int page = i / UI_MESH_PAGE_SIZE;
    if (!scene->meshPages[page]) {
        scene->meshPages[page] = calloc(1, sizeof(UISceneMeshPage));
        if (!scene->meshPages[page]) return NULL;
    }
    return &SCENE_MESH(scene, i);
}

UIMesh3D* UIScene3D_AddMesh(UIScene3D* scene,
                            const float* positions, int vertexCount,
                            const uint32_t* indices, int indexCount) {
    if (!scene || !positions || vertexCount < 3 || scene->meshCount == INT_MAX) return NULL;
    const bool overflow = scene->meshCount >= UI_SCENE_MAX_MESHES;
    if (overflow && scene->mode != UI_GFX_MODE_ORTHOGRAPHIC) return NULL;
    if ((size_t)vertexCount > SIZE_MAX / (3 * sizeof(float))
        || (indices && indexCount > 0
            && (size_t)indexCount > SIZE_MAX / sizeof(uint32_t))) return NULL;
    UIMesh3D* m;
    if (overflow) {
        const size_t index = (size_t)(scene->meshCount - UI_SCENE_MAX_MESHES);
        if (index == scene->viewportOverflowCapacity) {
            const size_t capacity = index ? index * 2 : 32;
            if (capacity > SIZE_MAX / sizeof(*scene->viewportOverflow)) return NULL;
            UIMesh3D** resized = realloc(scene->viewportOverflow, capacity * sizeof(*resized));
            if (!resized) return NULL;
            scene->viewportOverflow = resized;
            scene->viewportOverflowCapacity = capacity;
        }
        m = calloc(1, sizeof(*m));
        if (!m) return NULL;
        scene->viewportOverflow[index] = m;
    } else {
        m = NextSceneMesh(scene);
        if (!m) return NULL;
        memset(m, 0, sizeof(*m));
    }
    size_t bytes = (size_t)vertexCount * 3 * sizeof(float);
    m->positions = (float*)malloc(bytes);
    if (!m->positions) {
        if (overflow) free(m);
        return NULL;
    }
    memcpy(m->positions, positions, bytes);
    m->vertexCount = vertexCount;
    if (indices && indexCount > 0) {
        m->indices = (uint32_t*)malloc((size_t)indexCount * sizeof(uint32_t));
        if (m->indices) {
            memcpy(m->indices, indices, (size_t)indexCount * sizeof(uint32_t));
            m->indexCount = indexCount;
        } else {
            free(m->positions);
            if (overflow) free(m);
            else memset(m, 0, sizeof(*m));
            return NULL;
        }
    }
    m->scale = 1.0f;
    m->yaw = 0.0f;
    m->pitch = 0.0f;
    m->color = (UIColor){ 220, 220, 220, 1.0f };
    m->visible = 1;
    m->castsShadow = 1;
    m->roughness = 0.5f;
    m->ao = 1.0f;
    m->normalScale = 1.0f;
    scene->meshCount++;
    return m;
}

static int CompareWeldKey(const void* a, const void* b) {
    const UIMeshWeldKey* lhs = a;
    const UIMeshWeldKey* rhs = b;
    for (int i = 0; i < 3; i++) {
        if (lhs->position[i] < rhs->position[i]) return -1;
        if (lhs->position[i] > rhs->position[i]) return 1;
    }
    return 0;
}

void UIScene3D_SetDaylightHour(UIScene3D* scene, float hour) {
    if (scene) scene->daylightHour = hour + 1.0f;
}

void UIScene3D_SetPostFx(UIScene3D* scene, const UIGpuPostFx* fx) {
    (void)scene;
    UIGpuMesh_SetPostFx(fx);
}

int UIScene3D_FillSubViewport(UIScene3D* scene, const char* id, int w, int h) {
    if (!scene || !id || !id[0] || w < 2 || h < 2 || !scene->colorBuf
        || scene->depthW < 2 || scene->depthH < 2) {
        return 0;
    }
    UIGpuRT* rt = UIGpuRT_Acquire(id, w, h);
    if (!rt || !UIGpuRT_Pixels(rt)) return 0;
    const uint32_t* src = scene->colorBuf;
    uint32_t* dst = (uint32_t*)(uintptr_t)UIGpuRT_Pixels(rt);
    const int sw = scene->depthW;
    const int sh = scene->depthH;
    for (int y = 0; y < h; ++y) {
        int sy = y * sh / h;
        if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < w; ++x) {
            int sx = x * sw / w;
            if (sx >= sw) sx = sw - 1;
            dst[y * w + x] = src[sy * sw + sx];
        }
    }
    return 1;
}

void UIScene3D_SetMeshSurface(UIScene3D* scene, int index, UIMeshSurface surface) {
    if (scene && index >= 0 && index < scene->meshCount)
        SCENE_DETAIL(scene, index).surface = surface;
}

void UIScene3D_SetMeshCutout(UIScene3D* scene, int index) {
    if (scene && index >= 0 && index < scene->meshCount)
        SCENE_DETAIL(scene, index).alphaCutout = 1;
}

void UIScene3D_SetMeshDetail(UIScene3D* scene, int index, int mapEdge, int smooth) {
    if (!scene || index < 0 || index >= scene->meshCount) return;
    UIMeshDetail* detail = &SCENE_DETAIL(scene, index);
    detail->mapEdge = mapEdge >= 2048 ? 2048 : mapEdge >= 1024 ? 1024 : mapEdge >= 512 ? 512 : 0;
    if (!smooth || detail->weld) return;
    const UIMesh3D* mesh = &SCENE_MESH(scene, index);
    const int count = mesh->vertexCount;
    UIMeshWeldKey* keys = malloc((size_t)count * sizeof(*keys));
    int* weld = malloc((size_t)count * sizeof(*weld));
    if (!keys || !weld) { free(keys); free(weld); return; }
    for (int i = 0; i < count; i++) {
        memcpy(keys[i].position, mesh->positions + i * 3, sizeof(keys[i].position));
        keys[i].vertex = i;
    }
    qsort(keys, (size_t)count, sizeof(*keys), CompareWeldKey);
    int group = 0;
    for (int i = 0; i < count; i++) {
        if (i > 0 && CompareWeldKey(&keys[i - 1], &keys[i]) != 0) group++;
        weld[keys[i].vertex] = group;
    }
    free(keys);
    detail->groups = group + 1;
    detail->normals = calloc((size_t)detail->groups * 3u, sizeof(float));
    detail->shade = malloc((size_t)detail->groups * sizeof(float));
    if (!detail->normals || !detail->shade) {
        free(weld);
        free(detail->normals);
        free(detail->shade);
        detail->normals = NULL;
        detail->shade = NULL;
        detail->groups = 0;
        return;
    }
    detail->weld = weld;
}

static void UpdateMeshShade(const UIMesh3D* mesh, UIMeshDetail* detail) {
    if (!detail->weld) return;
    memset(detail->normals, 0, (size_t)detail->groups * 3u * sizeof(float));
    const int corners = mesh->indices ? mesh->indexCount : mesh->vertexCount;
    for (int i = 0; i + 2 < corners; i += 3) {
        uint32_t ids[3];
        for (int j = 0; j < 3; j++) ids[j] = mesh->indices ? mesh->indices[i + j] : (uint32_t)(i + j);
        if (ids[0] >= (uint32_t)mesh->vertexCount || ids[1] >= (uint32_t)mesh->vertexCount
            || ids[2] >= (uint32_t)mesh->vertexCount) continue;
        const float* a = &mesh->positions[ids[0] * 3];
        const float* b = &mesh->positions[ids[1] * 3];
        const float* c = &mesh->positions[ids[2] * 3];
        const float x = b[0] - a[0], y = b[1] - a[1], z = b[2] - a[2];
        const float u = c[0] - a[0], v = c[1] - a[1], w = c[2] - a[2];
        const float n[3] = {y*w - z*v, z*u - x*w, x*v - y*u};
        for (int j = 0; j < 3; j++) {
            float* dst = &detail->normals[detail->weld[ids[j]] * 3];
            for (int k = 0; k < 3; k++) dst[k] += n[k];
        }
    }
    for (int i = 0; i < detail->groups; i++) {
        const float* n = &detail->normals[i * 3];
        const float length = sqrtf(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
        const float key = length > 1e-8f ? (-0.36f*n[0] - 0.82f*n[1] - 0.44f*n[2])/length : 0.0f;
        const float fill = length > 1e-8f ? (0.63f*n[0] - 0.32f*n[1] - 0.70f*n[2])/length : 0.0f;
        detail->shade[i] = 0.66f + 0.32f*fmaxf(key, 0.0f) + 0.15f*fmaxf(fill, 0.0f);
    }
}

void UIScene3D_MeshSetUVs(UIMesh3D* mesh, const float* uvs, int vertexCount) {
    if (!mesh || !uvs || vertexCount != mesh->vertexCount || vertexCount <= 0) return;
    if ((size_t)vertexCount > SIZE_MAX / (2 * sizeof(float))) return;
    size_t bytes = (size_t)vertexCount * 2 * sizeof(float);
    float* replacement = (float*)malloc(bytes);
    if (!replacement) return;
    memcpy(replacement, uvs, bytes);
    free(mesh->uvs);
    mesh->uvs = replacement;
}

/** Kenney / props often ship without vt — synthesize planar UVs from AABB
 *  so albedo actually tiles instead of sampling a single texel. */
static void MeshEnsureAutoUVs(UIMesh3D* mesh) {
    if (!mesh || mesh->uvs || !mesh->positions || mesh->vertexCount < 1) return;
    float minV[3] = { 1e9f, 1e9f, 1e9f };
    float maxV[3] = { -1e9f, -1e9f, -1e9f };
    for (int i = 0; i < mesh->vertexCount; i++) {
        float* p = &mesh->positions[i * 3];
        for (int a = 0; a < 3; a++) {
            if (p[a] < minV[a]) minV[a] = p[a];
            if (p[a] > maxV[a]) maxV[a] = p[a];
        }
    }
    float size[3] = {
        fmaxf(maxV[0] - minV[0], 1e-4f),
        fmaxf(maxV[1] - minV[1], 1e-4f),
        fmaxf(maxV[2] - minV[2], 1e-4f)
    };
    /* Two largest axes → UV plane (box unwrap lite). */
    int ax = 0, ay = 2;
    if (size[0] >= size[1] && size[0] >= size[2]) {
        ax = 0; ay = (size[1] >= size[2]) ? 1 : 2;
    } else if (size[1] >= size[0] && size[1] >= size[2]) {
        ax = 1; ay = (size[0] >= size[2]) ? 0 : 2;
    } else {
        ax = 2; ay = (size[0] >= size[1]) ? 0 : 1;
    }
    /* Moderate tile density — too many repeats average to flat at 0.85×. */
    float tilesU = fmaxf(1.5f, size[ax] * 1.6f);
    float tilesV = fmaxf(1.5f, size[ay] * 1.6f);
    float* uvs = (float*)malloc((size_t)mesh->vertexCount * 2 * sizeof(float));
    if (!uvs) return;
    for (int i = 0; i < mesh->vertexCount; i++) {
        float* p = &mesh->positions[i * 3];
        uvs[i * 2] = ((p[ax] - minV[ax]) / size[ax]) * tilesU;
        uvs[i * 2 + 1] = ((p[ay] - minV[ay]) / size[ay]) * tilesV;
    }
    mesh->uvs = uvs;
    mesh->uvBoosted = 1;
}

/* Boost sparse authored UVs so large shell surfaces show texture repeats. */
static void MeshBoostUVDensity(UIMesh3D* mesh) {
    if (!mesh || !mesh->uvs || !mesh->positions || mesh->vertexCount < 1) return;
    if (mesh->uvBoosted) return;
    float minV[3] = { 1e9f, 1e9f, 1e9f };
    float maxV[3] = { -1e9f, -1e9f, -1e9f };
    for (int i = 0; i < mesh->vertexCount; i++) {
        float* p = &mesh->positions[i * 3];
        for (int a = 0; a < 3; a++) {
            if (p[a] < minV[a]) minV[a] = p[a];
            if (p[a] > maxV[a]) maxV[a] = p[a];
        }
    }
    float sx = fmaxf(maxV[0] - minV[0], 1e-4f);
    float sy = fmaxf(maxV[1] - minV[1], 1e-4f);
    float sz = fmaxf(maxV[2] - minV[2], 1e-4f);
    float largest = fmaxf(sx, fmaxf(sy, sz));
    if (largest < 0.75f) {
        mesh->uvBoosted = 1; /* small props keep authored UVs */
        return;
    }
    float mul = fminf(4.0f, fmaxf(1.5f, largest * 1.8f));
    float umin = 1e9f, umax = -1e9f, vmin = 1e9f, vmax = -1e9f;
    for (int i = 0; i < mesh->vertexCount; i++) {
        float u = mesh->uvs[i * 2], v = mesh->uvs[i * 2 + 1];
        if (u < umin) umin = u; if (u > umax) umax = u;
        if (v < vmin) vmin = v; if (v > vmax) vmax = v;
    }
    float ur = umax - umin, vr = vmax - vmin;
    /* Too dense (e.g. floor UV span 9) → pull back so 1k atlas texels read as planks. */
    if (ur > 5.0f || vr > 5.0f) {
        float target = 3.2f;
        float su = (ur > 1e-4f) ? (target / ur) : 1.0f;
        float sv = (vr > 1e-4f) ? (target / vr) : 1.0f;
        float s = fminf(su, sv);
        for (int i = 0; i < mesh->vertexCount; i++) {
            mesh->uvs[i * 2] *= s;
            mesh->uvs[i * 2 + 1] *= s;
        }
        mesh->uvBoosted = 1;
        return;
    }
    if (ur > 2.5f || vr > 2.5f) {
        mesh->uvBoosted = 1;
        return;
    }
    for (int i = 0; i < mesh->vertexCount; i++) {
        mesh->uvs[i * 2] *= mul;
        mesh->uvs[i * 2 + 1] *= mul;
    }
    mesh->uvBoosted = 1;
}

void UIScene3D_MeshSetAlbedo(UIMesh3D* mesh, const char* path) {
    if (!mesh || !path || !path[0]) return;
    if (mesh->albedoPath && strcmp(mesh->albedoPath, path) == 0) return;
    char* replacement = DupStr(path);
    if (!replacement) return;
    free(mesh->albedoPath);
    mesh->albedoPath = replacement;
    if (mesh->albedo) {
        SDL_DestroyTexture(mesh->albedo);
        mesh->albedo = NULL;
    }
    if (mesh->albedoSurf) {
        SDL_DestroySurface(mesh->albedoSurf);
        mesh->albedoSurf = NULL;
    }
}

static void MeshSetMapPath(char** slot, SDL_Surface** surf, const char* path) {
    if (!slot || !path || !path[0]) return;
    if (*slot && strcmp(*slot, path) == 0) return;
    char* replacement = DupStr(path);
    if (!replacement) return;
    free(*slot);
    *slot = replacement;
    if (surf && *surf) {
        SDL_DestroySurface(*surf);
        *surf = NULL;
    }
}

void UIScene3D_MeshSetNormal(UIMesh3D* mesh, const char* path) {
    if (!mesh) return;
    MeshSetMapPath(&mesh->normalPath, &mesh->normalSurf, path);
}

void UIScene3D_MeshSetRoughness(UIMesh3D* mesh, const char* path) {
    if (!mesh) return;
    MeshSetMapPath(&mesh->roughPath, &mesh->roughSurf, path);
}

void UIScene3D_MeshSetAO(UIMesh3D* mesh, const char* path) {
    if (!mesh) return;
    MeshSetMapPath(&mesh->aoPath, &mesh->aoSurf, path);
}

void UIScene3D_MeshSetMetallic(UIMesh3D* mesh, float metallic) {
    if (!mesh) return;
    if (metallic < 0.0f) metallic = 0.0f;
    if (metallic > 1.0f) metallic = 1.0f;
    mesh->metallic = metallic;
}

/** Sample RGB 0..1 from a surface at wrapped UV (point filter). */
/** Nearest texel via direct pixels — fmt hoisted by tri loop when possible. */
static void SampleSurfRGBNearestFmt(SDL_Surface* s, const SDL_PixelFormatDetails* fmt,
                                    float u, float v,
                                    float* outR, float* outG, float* outB, float* alpha) {
    if (alpha) *alpha = 1.0f;
    *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
    if (!s || !s->pixels || s->w <= 0 || s->h <= 0) return;
    u = u - floorf(u);
    v = v - floorf(v);
    if (u < 0.0f) u += 1.0f;
    if (v < 0.0f) v += 1.0f;
    int sx = (int)(u * (float)s->w);
    int sy = (int)((alpha ? v : 1.0f - v) * (float)s->h);
    if (sx < 0) sx = 0; if (sy < 0) sy = 0;
    if (sx >= s->w) sx = s->w - 1;
    if (sy >= s->h) sy = s->h - 1;
    if (!fmt) fmt = SDL_GetPixelFormatDetails(s->format);
    if (alpha || !fmt || fmt->bytes_per_pixel < 3) {
        float a;
        if (!SDL_ReadSurfacePixelFloat(s, sx, sy, outR, outG, outB, &a)) {
            *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
        } else if (alpha) {
            *alpha = a;
        }
        return;
    }
    const Uint8* row = (const Uint8*)s->pixels + sy * s->pitch;
    if (fmt->bytes_per_pixel == 4) {
        const Uint32 px = ((const Uint32*)row)[sx];
        /* Fast ABGR/ARGB unpack without SDL_GetRGBA per pixel. */
        *outR = ((px >> fmt->Rshift) & 255u) * (1.0f / 255.0f);
        *outG = ((px >> fmt->Gshift) & 255u) * (1.0f / 255.0f);
        *outB = ((px >> fmt->Bshift) & 255u) * (1.0f / 255.0f);
    } else {
        float a;
        if (!SDL_ReadSurfacePixelFloat(s, sx, sy, outR, outG, outB, &a)) {
            *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
        }
    }
}

static void SampleSurfRGBNearest(SDL_Surface* s, float u, float v,
                                 float* outR, float* outG, float* outB) {
    SampleSurfRGBNearestFmt(s, NULL, u, v, outR, outG, outB, NULL);
}

/** Fast direct RGBA32 fetch (no SDL_ReadSurfacePixelFloat hitch). */
static void FetchSurfRGB32(SDL_Surface* s, const SDL_PixelFormatDetails* fmt,
                           int sx, int sy, float* outR, float* outG, float* outB) {
    if (sx < 0) sx = 0; if (sy < 0) sy = 0;
    if (sx >= s->w) sx = s->w - 1;
    if (sy >= s->h) sy = s->h - 1;
    const Uint8* row = (const Uint8*)s->pixels + sy * s->pitch;
    if (fmt->bytes_per_pixel == 4) {
        const Uint32 px = ((const Uint32*)row)[sx];
        Uint8 r, g, b, a;
        SDL_GetRGBA(px, fmt, NULL, &r, &g, &b, &a);
        *outR = r * (1.0f / 255.0f);
        *outG = g * (1.0f / 255.0f);
        *outB = b * (1.0f / 255.0f);
        return;
    }
    float a;
    if (!SDL_ReadSurfacePixelFloat(s, sx, sy, outR, outG, outB, &a)) {
        *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
    }
}

/** Bilinear albedo (Godot default filter) via 4 direct taps.
 *  fmt may be pre-hoisted from the tri loop to avoid per-pixel GetPixelFormat. */
static void SampleSurfRGBFmt(SDL_Surface* s, const SDL_PixelFormatDetails* fmt,
                             float u, float v,
                             float* outR, float* outG, float* outB) {
    *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
    if (!s || !s->pixels || s->w <= 0 || s->h <= 0) return;
    if (!fmt) fmt = SDL_GetPixelFormatDetails(s->format);
    if (!fmt || fmt->bytes_per_pixel < 3) {
        SampleSurfRGBNearest(s, u, v, outR, outG, outB);
        return;
    }
    u = u - floorf(u);
    v = v - floorf(v);
    if (u < 0.0f) u += 1.0f;
    if (v < 0.0f) v += 1.0f;
    float fx = u * (float)s->w - 0.5f;
    float fy = (1.0f - v) * (float)s->h - 0.5f;
    int x0 = (int)floorf(fx);
    int y0 = (int)floorf(fy);
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    int x1 = x0 + 1;
    int y1 = y0 + 1;
    x0 %= s->w; if (x0 < 0) x0 += s->w;
    x1 %= s->w; if (x1 < 0) x1 += s->w;
    y0 %= s->h; if (y0 < 0) y0 += s->h;
    y1 %= s->h; if (y1 < 0) y1 += s->h;
    float r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
    FetchSurfRGB32(s, fmt, x0, y0, &r00, &g00, &b00);
    FetchSurfRGB32(s, fmt, x1, y0, &r10, &g10, &b10);
    FetchSurfRGB32(s, fmt, x0, y1, &r01, &g01, &b01);
    FetchSurfRGB32(s, fmt, x1, y1, &r11, &g11, &b11);
    float r0 = r00 + (r10 - r00) * tx;
    float g0 = g00 + (g10 - g00) * tx;
    float b0 = b00 + (b10 - b00) * tx;
    float r1 = r01 + (r11 - r01) * tx;
    float g1 = g01 + (g11 - g01) * tx;
    float b1 = b01 + (b11 - b01) * tx;
    *outR = r0 + (r1 - r0) * ty;
    *outG = g0 + (g1 - g0) * ty;
    *outB = b0 + (b1 - b0) * ty;
}

static void SampleSurfRGB(SDL_Surface* s, float u, float v,
                          float* outR, float* outG, float* outB) {
    SampleSurfRGBFmt(s, NULL, u, v, outR, outG, outB);
}

void UIScene3D_MeshSetVertexFrame(UIMesh3D* mesh, const float* xyz, int vertexCount) {
    if (!mesh || !xyz || !mesh->positions || vertexCount != mesh->vertexCount || vertexCount < 1) return;
    size_t bytes = (size_t)vertexCount * 3 * sizeof(float);
    if (!mesh->previousVertices) mesh->previousVertices = malloc(bytes);
    if (mesh->previousVertices) memcpy(mesh->previousVertices, mesh->positions, bytes);
    memcpy(mesh->positions, xyz, bytes);
    mesh->localBoundsReady = 0;
}

UIMesh3D* UIScene3D_MeshAt(UIScene3D* scene, int index) {
    if (!scene || index < 0 || index >= scene->meshCount) return NULL;
    return index < UI_SCENE_MAX_MESHES
        ? &SCENE_MESH(scene, index) : scene->viewportOverflow[index - UI_SCENE_MAX_MESHES];
}

int UIScene3D_StreamGeometry(UIScene3D* scene, int index, const float* xyz, int count,
                             const uint32_t* indices, int n, const float* uv, int smooth) {
    if (!scene || index < 0 || index >= scene->meshCount || index >= UI_SCENE_MAX_MESHES ||
        count < 0 || n < 0 || (count && (!xyz || count < 3)) || (n && (!indices || !count)) ||
        (size_t)count > SIZE_MAX / (3 * sizeof(float)) || (size_t)n > SIZE_MAX / sizeof(uint32_t))
        return 0;
    for (int j = 0; j < n; ++j)
        if (indices[j] >= (uint32_t)count) return 0;

    size_t bytes = (size_t)count * 3 * sizeof(float);
    size_t uvBytes = (size_t)count * 2 * sizeof(float);
    size_t indexBytes = (size_t)n * sizeof(uint32_t);
    float* positions = count ? malloc(bytes) : NULL;
    float* tex = (count && uv) ? malloc(uvBytes) : NULL;
    uint32_t* ids = n ? malloc(indexBytes) : NULL;
    if ((count && !positions) || (count && uv && !tex) || (n && !ids)) {
        free(positions);
        free(tex);
        free(ids);
        return 0;
    }
    if (positions) memcpy(positions, xyz, bytes);
    if (tex) memcpy(tex, uv, uvBytes);
    if (ids) memcpy(ids, indices, indexBytes);

    UIMesh3D* m = &SCENE_MESH(scene, index);
    UIMeshDetail* d = &SCENE_DETAIL(scene, index);
    // Release derived buffers before replacing the topology.
    free(m->lightmapUvs);
    free(m->normals);
    free(m->tangents);
    m->lightmapUvs = m->normals = m->tangents = NULL;
    free(d->weld);
    free(d->normals);
    free(d->shade);
    *d = (UIMeshDetail){ .mapEdge = d->mapEdge, .alphaCutout = d->alphaCutout, .surface = d->surface };
    SCENE_HISTORY(scene, index) = (UIMeshPose){0};
    free(m->positions);
    free(m->uvs);
    free(m->indices);
    free(m->previousVertices);
    m->previousVertices = NULL;
    m->positions = positions;
    m->uvs = tex;
    m->indices = ids;
    m->vertexCount = count;
    m->indexCount = n;
    m->uvBoosted = 0;
    if (count && smooth) UIScene3D_SetMeshDetail(scene, index, d->mapEdge, smooth);
    return 1;
}

int UIScene3D_MeshCount(const UIScene3D* scene) {
    return scene ? scene->meshCount : 0;
}

UICollider3D* UIScene3D_AddCollider(UIScene3D* scene,
                                    float minX, float minY, float minZ,
                                    float maxX, float maxY, float maxZ) {
    if (!scene || scene->colliderCount == INT_MAX) return NULL;
    UICollider3D* c;
    if (scene->colliderCount < UI_SCENE_MAX_COLLIDERS) {
        c = &scene->colliders[scene->colliderCount];
    } else {
        size_t index = (size_t)(scene->colliderCount - UI_SCENE_MAX_COLLIDERS);
        if (index >= scene->overflowColliderCapacity) {
            size_t capacity = scene->overflowColliderCapacity ? scene->overflowColliderCapacity * 2 : 64;
            if (capacity < scene->overflowColliderCapacity || capacity > SIZE_MAX / sizeof(*scene->overflowColliders)) return NULL;
            UICollider3D** grown = (UICollider3D**)realloc(scene->overflowColliders, capacity * sizeof(*grown));
            if (!grown) return NULL;
            scene->overflowColliders = grown;
            scene->overflowColliderCapacity = capacity;
        }
        c = (UICollider3D*)malloc(sizeof(*c));
        if (!c) return NULL;
        scene->overflowColliders[index] = c;
    }
    scene->colliderCount++;
    c->minX = minX < maxX ? minX : maxX;
    c->maxX = maxX > minX ? maxX : minX;
    c->minY = minY < maxY ? minY : maxY;
    c->maxY = maxY > minY ? maxY : minY;
    c->minZ = minZ < maxZ ? minZ : maxZ;
    c->maxZ = maxZ > minZ ? maxZ : minZ;
    c->solid = 1;
    return c;
}

void UIScene3D_ClearColliders(UIScene3D* scene) {
    if (!scene) return;
    for (int i = UI_SCENE_MAX_COLLIDERS; i < scene->colliderCount; ++i) {
        free(scene->overflowColliders[i - UI_SCENE_MAX_COLLIDERS]);
    }
    scene->colliderCount = 0;
}

static const UICollider3D* UIScene3D_ColliderAt(const UIScene3D* scene, int i) {
    return i < UI_SCENE_MAX_COLLIDERS ? &scene->colliders[i]
        : scene->overflowColliders[i - UI_SCENE_MAX_COLLIDERS];
}

int UIScene3D_ColliderCount(const UIScene3D* scene) {
    return scene ? scene->colliderCount : 0;
}

UIFpsController* UIScene3D_Fps(UIScene3D* scene) {
    return scene ? &scene->fps : NULL;
}

void UIScene3D_FpsSetAdvanced(UIScene3D* scene,
                              float sprintSpeed,
                              float accel,
                              float decel,
                              float airControl,
                              float pitchMin,
                              float pitchMax,
                              float stepInterval) {
    if (!scene) return;
    UIFpsController* fp = &scene->fps;
    if (!isnan(sprintSpeed)) fp->sprintSpeed = sprintSpeed;
    if (!isnan(accel)) fp->accel = accel;
    if (!isnan(decel)) fp->decel = decel;
    if (!isnan(airControl)) fp->airControl = airControl;
    if (!isnan(pitchMin)) fp->pitchMin = pitchMin;
    if (!isnan(pitchMax)) fp->pitchMax = pitchMax;
    if (!isnan(stepInterval) && stepInterval > 4.0f) fp->stepInterval = stepInterval;
}

void UIScene3D_FpsSetInput(UIScene3D* scene,
                           float forward,
                           float strafe,
                           int sprint,
                           int crouch,
                           int jump,
                           int uncapture,
                           int capture) {
    if (!scene) return;
    UIFpsController* fp = &scene->fps;
    if (forward > 1.0f) forward = 1.0f;
    if (forward < -1.0f) forward = -1.0f;
    if (strafe > 1.0f) strafe = 1.0f;
    if (strafe < -1.0f) strafe = -1.0f;
    fp->inForward = forward;
    fp->inStrafe = strafe;
    fp->inSprint = sprint ? 1 : 0;
    fp->inCrouch = crouch ? 1 : 0;
    fp->inJump = jump ? 1 : 0;
    fp->inUncapture = uncapture ? 1 : 0;
    fp->inCapture = capture ? 1 : 0;
}

void UIScene3D_FpsSetSurface(UIScene3D* scene, int surface) {
    if (!scene) return;
    scene->fps.surface = surface ? 1 : 0;
}

void UIScene3D_EnableFps(UIScene3D* scene, float x, float z, float yawDeg) {
    if (!scene) return;
    scene->fps.enabled = 1;
    /* Click to capture — auto-capture yanks the pitch with leftover mouse deltas. */
    scene->fps.wantCapture = 0;
    scene->fps.captured = 0;
    scene->fps.vy = 0.0f;
    scene->fps.vx = 0.0f;
    scene->fps.vz = 0.0f;
    scene->fps.stepAccum = 0.0f;
    scene->fps.grounded = 1;
    scene->fps.escLatch = 0;
    scene->camera.x = x;
    scene->camera.z = z;
    scene->camera.y = scene->fps.floorY - scene->fps.eyeHeight;
    scene->camera.yaw = yawDeg;
    /* Start slightly downward, but keep true mouse look afterwards. */
    scene->camera.pitch = -4.0f;
    if (scene->camera.zoom < 0.5f) scene->camera.zoom = 1.18f;
    if (scene->fps.lookFov < 1.0f) scene->fps.lookFov = 78.0f;
    if (scene->fps.sprintFovMul < 1.0f) scene->fps.sprintFovMul = 1.05f;
    scene->fps.inForward = 0.0f;
    scene->fps.inStrafe = 0.0f;
    scene->fps.inSprint = 0;
    scene->fps.inCrouch = 0;
    scene->fps.inJump = 0;
    scene->fps.inUncapture = 0;
    scene->fps.inCapture = 0;
    scene->fpsLastPC = SDL_GetPerformanceCounter();
    UIInput_ConsumeMouseDelta(NULL, NULL);
}

void UIScene3D_DisableFps(UIScene3D* scene) {
    if (!scene) return;
    scene->fps.enabled = 0;
    scene->fps.wantCapture = 0;
    if (scene->fps.captured) {
        UIInput_SetRelativeMouse(0);
        scene->fps.captured = 0;
    }
}

static int CapsuleOverlapsXZ(const UICollider3D* c, float x, float z, float r) {
    float nearestX = x;
    float nearestZ = z;
    if (nearestX < c->minX) nearestX = c->minX;
    if (nearestX > c->maxX) nearestX = c->maxX;
    if (nearestZ < c->minZ) nearestZ = c->minZ;
    if (nearestZ > c->maxZ) nearestZ = c->maxZ;
    float dx = x - nearestX;
    float dz = z - nearestZ;
    return (dx * dx + dz * dz) < (r * r);
}

int UIScene3D_CapsuleBlocked(const UIScene3D* scene, float x, float y, float z,
                             float radius, float eye) {
    if (!scene) return 0;
    float headY = y;
    float feetY = y + eye;
    for (int i = 0; i < scene->colliderCount; i++) {
        const UICollider3D* c = UIScene3D_ColliderAt(scene, i);
        if (!c->solid) continue;
        /* Skip pure floor slabs (very flat on Y). */
        if ((c->maxY - c->minY) < 8.0f) continue;
        /* Vertical overlap with player capsule. */
        if (feetY < c->minY || headY > c->maxY) continue;
        if (CapsuleOverlapsXZ(c, x, z, radius)) return 1;
    }
    return 0;
}

void UIScene3D_ResolveCapsuleXZ(UIScene3D* scene,
                                float* x, float y, float* z,
                                float radius, float eye) {
    if (!scene || !x || !z) return;
    float headY = y;
    float feetY = y + eye;
    const float eps = 0.12f;
    for (int pass = 0; pass < 4; pass++) {
        int hit = 0;
        for (int i = 0; i < scene->colliderCount; i++) {
            const UICollider3D* c = UIScene3D_ColliderAt(scene, i);
            if (!c->solid) continue;
            if ((c->maxY - c->minY) < 8.0f) continue;
            if (feetY < c->minY || headY > c->maxY) continue;

            float nearestX = *x;
            float nearestZ = *z;
            if (nearestX < c->minX) nearestX = c->minX;
            if (nearestX > c->maxX) nearestX = c->maxX;
            if (nearestZ < c->minZ) nearestZ = c->minZ;
            if (nearestZ > c->maxZ) nearestZ = c->maxZ;
            float dx = *x - nearestX;
            float dz = *z - nearestZ;
            float d2 = dx * dx + dz * dz;
            if (d2 >= (radius * radius)) continue;
            hit = 1;

            if (d2 > 1e-8f) {
                float d = sqrtf(d2);
                float push = (radius - d) + eps;
                *x += (dx / d) * push;
                *z += (dz / d) * push;
            } else {
                float toMinX = fabsf(*x - c->minX);
                float toMaxX = fabsf(c->maxX - *x);
                float toMinZ = fabsf(*z - c->minZ);
                float toMaxZ = fabsf(c->maxZ - *z);
                float best = toMinX;
                int axis = 0;
                if (toMaxX < best) { best = toMaxX; axis = 1; }
                if (toMinZ < best) { best = toMinZ; axis = 2; }
                if (toMaxZ < best) { best = toMaxZ; axis = 3; }
                if (axis == 0) *x = c->minX - radius - eps;
                else if (axis == 1) *x = c->maxX + radius + eps;
                else if (axis == 2) *z = c->minZ - radius - eps;
                else *z = c->maxZ + radius + eps;
            }
        }
        if (!hit) break;
    }
}

/* First-person simulation runs in the engine (mui-runtime). */
void UIScene3D_Update(UIScene3D* scene, float dt) {
    (void)scene;
    (void)dt;
}

/* ---- lighting / sort helpers ---- */

typedef struct {
    int index;
    float depth;
    float y;
} SortKey;

typedef struct {
    int mesh;   /* mesh index in scene->meshes */
    int t;      /* triangle index within that mesh */
    float depth; /* view-space Z: more negative is farther from the camera */
    int translucent; /* transparent GPU triangles follow all opaque triangles */
} MeshTriKey;

#define UI_SCENE_MAX_GLOBAL_TRIS 131072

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
    /* Stable tie-break: draw earlier meshes first so authored order wins. */
    if (ka->mesh < kb->mesh) return -1;
    if (ka->mesh > kb->mesh) return 1;
    if (ka->t < kb->t) return -1;
    if (ka->t > kb->t) return 1;
    return 0;
}

/* Opaque geometry keeps its authored order. Transparent triangles are sorted
   far-to-near so source-alpha blending sees the actual background first. */
static int CmpGpuMeshTriKey(const void* a, const void* b) {
    const MeshTriKey* ka = (const MeshTriKey*)a;
    const MeshTriKey* kb = (const MeshTriKey*)b;
    if (ka->translucent != kb->translucent) return ka->translucent - kb->translucent;
    if (ka->translucent) return CmpMeshTriKey(a, b);
    if (ka->mesh != kb->mesh) return ka->mesh < kb->mesh ? -1 : 1;
    return (ka->t > kb->t) - (ka->t < kb->t);
}

/* Transform a local mesh vertex into camera view space (x1,y2,z2). */
static void MeshPointView(const UIMesh3D* m, const UIMeshPose* pose,
                         const UICamera3D* cam,
                         float cy, float sy, float cp, float sp,
                         const float* p, float* ox, float* oy, float* oz) {
    float lx = p[0] * m->scale;
    float ly = p[1] * m->scale;
    float lz = p[2] * m->scale;
    const float mcy = pose->cy, msy = pose->sy;
    const float mcp = pose->cp, msp = pose->sp;
    const float mcr = pose->cr, msr = pose->sr;
    float rx = lx * mcr - ly * msr, ry = lx * msr + ly * mcr;
    float py = ry * mcp - lz * msp, pz = ry * msp + lz * mcp;
    float lx1 = rx * mcy + pz * msy;
    float ly2 = py, lz2 = -rx * msy + pz * mcy;
    float dx = lx1 + m->x - cam->x;
    float dy = ly2 + m->y - cam->y;
    float dz = lz2 + m->z - cam->z;
    float x1 = dx * cy + dz * sy;
    float z1 = -dx * sy + dz * cy;
    float y2 = dy * cp - z1 * sp;
    float z2 = dy * sp + z1 * cp;
    *ox = x1; *oy = y2; *oz = z2;
}

// A sphere around a skinned actor can enclose the camera even when the
// complete pose is below the near field. Test separating planes in local
// coordinates before welding normals, queuing uploads or clipping triangles.
static bool PoseOutside(const UIMesh3D* mesh, const UIMeshPose* pose, const UICamera3D* cam,
                        float cy, float sy, float cp, float sp, float tanX, float tanY,
                        float x, float y, float z) {
    if (z <= 0 && fabsf(x) <= -z*tanX && fabsf(y) <= -z*tanY) return false;
    const float base[4][3] = {{0,0,0},{1,0,0},{0,1,0},{0,0,1}};
    float cx[4], cyy[4], dz[4];
    for (int j = 0; j < 4; ++j)
        MeshPointView(mesh,pose,cam,cy,sy,cp,sp,base[j],cx+j,cyy+j,dz+j);
    for (int plane = 0; plane < 3; ++plane) {
        float slope = plane == 0 ? tanY : plane == 1 ? tanX : 1.0f;
        float axis = plane == 0 ? y : plane == 1 ? x : 0;
        if (fabsf(axis) + z*slope <= 0) continue;
        float coeff[4];
        for (int j = 0; j < 4; ++j) {
            float component = plane == 0 ? cyy[j] : plane == 1 ? cx[j] : 0;
            coeff[j] = (axis < 0 ? -component : component) + slope*dz[j];
        }
        float a=coeff[1]-coeff[0], b=coeff[2]-coeff[0], d=coeff[3]-coeff[0];
        int i = 0;
        for (; i < mesh->vertexCount; ++i) {
            const float* p = mesh->positions + 3*i;
            if (p[0]*a + p[1]*b + p[2]*d + coeff[0] <= 2.0f) break;
        }
        if (i == mesh->vertexCount) return true;
    }
    return false;
}

static void MeshVertView(const UIMesh3D* m, const UIMeshPose* pose,
                         const UICamera3D* cam,
                         float cy, float sy, float cp, float sp,
                         uint32_t idx, float* ox, float* oy, float* oz) {
    MeshPointView(m,pose,cam,cy,sy,cp,sp,&m->positions[idx * 3],ox,oy,oz);
}

/* Godot Forward+ opaque path analogue: color + depth framebuffer, per-pixel
   depth test (LESS), depth write for opaque, no write for alpha blend. */
static void EnsureFrameBuffers(UIScene3D* scene, SDL_Renderer* renderer, int w, int h) {
    if (!scene || !renderer) return;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    /* colorScratch is only for MOCIDA_SOFT_AA — don't keep a third full buffer. */
    const char* softAa = SDL_getenv("MOCIDA_SOFT_AA");
    const int wantScratch = softAa && softAa[0] == '1';
    if (scene->depthBuf && scene->colorBuf && scene->colorTex
        && scene->depthW == w && scene->depthH == h) {
        if (wantScratch && !scene->colorScratch) {
            scene->colorScratch = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
        }
        if (!wantScratch && scene->colorScratch) {
            free(scene->colorScratch);
            scene->colorScratch = NULL;
        }
        return;
    }
    free(scene->depthBuf);
    free(scene->colorBuf);
    free(scene->colorScratch);
    scene->colorScratch = NULL;
    if (scene->colorTex) {
        SDL_DestroyTexture(scene->colorTex);
        scene->colorTex = NULL;
    }
    scene->depthBuf = (float*)malloc((size_t)w * (size_t)h * sizeof(float));
    scene->colorBuf = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (wantScratch) {
        scene->colorScratch = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    }
    scene->colorTex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_STREAMING, w, h);
    if (scene->colorTex) {
        SDL_SetTextureBlendMode(scene->colorTex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(scene->colorTex, SDL_SCALEMODE_LINEAR);
    }
    if (!scene->depthBuf || !scene->colorBuf || !scene->colorTex
        || (wantScratch && !scene->colorScratch)) {
        free(scene->depthBuf); scene->depthBuf = NULL;
        free(scene->colorBuf); scene->colorBuf = NULL;
        free(scene->colorScratch); scene->colorScratch = NULL;
        if (scene->colorTex) { SDL_DestroyTexture(scene->colorTex); scene->colorTex = NULL; }
        scene->depthW = scene->depthH = 0;
        return;
    }
    scene->depthW = w;
    scene->depthH = h;
}

static uint32_t PackRGBA8(float r, float g, float b, float a) {
    if (r < 0.0f) r = 0.0f; if (r > 1.0f) r = 1.0f;
    if (g < 0.0f) g = 0.0f; if (g > 1.0f) g = 1.0f;
    if (b < 0.0f) b = 0.0f; if (b > 1.0f) b = 1.0f;
    if (a < 0.0f) a = 0.0f; if (a > 1.0f) a = 1.0f;
    return ((uint32_t)(r * 255.0f + 0.5f))
         | ((uint32_t)(g * 255.0f + 0.5f) << 8)
         | ((uint32_t)(b * 255.0f + 0.5f) << 16)
         | ((uint32_t)(a * 255.0f + 0.5f) << 24);
}

static void ClearFrameBuffers(UIScene3D* scene, float farDepth) {
    if (!scene || !scene->depthBuf || !scene->colorBuf) return;
    int n = scene->depthW * scene->depthH;
    /* Opaque clear from scene background (Godot viewport clear). */
    float br = scene->background.r / 255.0f;
    float bg = scene->background.g / 255.0f;
    float bb = scene->background.b / 255.0f;
    if (scene->background.a <= 0.0f) { br = 0.07f; bg = 0.06f; bb = 0.09f; }
    uint32_t clearPix = PackRGBA8(br, bg, bb, 1.0f);
    for (int i = 0; i < n; i++) {
        scene->depthBuf[i] = farDepth;
        scene->colorBuf[i] = clearPix;
    }
}

/** Depth-edge AA — only blend where Z jumps (true silhouettes), not wood grain. */
static void SoftEdgeAA(uint32_t* src, uint32_t* dst, const float* zbuf, int w, int h) {
    if (!src || !dst || !zbuf || w < 3 || h < 3) return;
    memcpy(dst, src, (size_t)w * (size_t)h * sizeof(uint32_t));
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            int i = y * w + x;
            float z = zbuf[i];
            float zl = zbuf[i - 1], zr = zbuf[i + 1];
            float zu = zbuf[i - w], zd = zbuf[i + w];
            float zcon = fabsf(zl - zr) + fabsf(zu - zd);
            /* Relative depth jump — bar low enough for door silhouettes, high
               enough that floor grain / plaster mottling never AA. */
            float zref = fmaxf(z, 1.0f);
            if (zcon < zref * 0.070f) continue;
            uint32_t c = src[i];
            uint32_t cl = src[i - 1], cr = src[i + 1];
            uint32_t cu = src[i - w], cd = src[i + w];
            float r = (c & 255u) / 255.0f;
            float g = ((c >> 8) & 255u) / 255.0f;
            float b = ((c >> 16) & 255u) / 255.0f;
            float t = fminf(0.62f, (zcon / zref - 0.020f) * 10.0f);
            float nr = 0.0f, ng = 0.0f, nb = 0.0f;
            uint32_t nbs[4] = { cl, cr, cu, cd };
            for (int k = 0; k < 4; k++) {
                nr += (nbs[k] & 255u) / 255.0f;
                ng += ((nbs[k] >> 8) & 255u) / 255.0f;
                nb += ((nbs[k] >> 16) & 255u) / 255.0f;
            }
            nr *= 0.25f; ng *= 0.25f; nb *= 0.25f;
            float or_ = r * (1.0f - t) + nr * t;
            float og = g * (1.0f - t) + ng * t;
            float ob = b * (1.0f - t) + nb * t;
            dst[i] = PackRGBA8(or_, og, ob, 1.0f);
        }
    }
}

/* GPU path has no CPU depthBuf — AA on luminance edges only (silhouettes). */
static void ColorEdgeAA(uint32_t* src, uint32_t* dst, int w, int h) {
    if (!src || !dst || w < 3 || h < 3) return;
    memcpy(dst, src, (size_t)w * (size_t)h * sizeof(uint32_t));
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            int i = y * w + x;
            uint32_t c = src[i];
            uint32_t cl = src[i - 1], cr = src[i + 1];
            uint32_t cu = src[i - w], cd = src[i + w];
            float lc = ((c & 255u) + ((c >> 8) & 255u) + ((c >> 16) & 255u)) * (1.0f / 3.0f);
            float ll = ((cl & 255u) + ((cl >> 8) & 255u) + ((cl >> 16) & 255u)) * (1.0f / 3.0f);
            float lr = ((cr & 255u) + ((cr >> 8) & 255u) + ((cr >> 16) & 255u)) * (1.0f / 3.0f);
            float lu = ((cu & 255u) + ((cu >> 8) & 255u) + ((cu >> 16) & 255u)) * (1.0f / 3.0f);
            float ld = ((cd & 255u) + ((cd >> 8) & 255u) + ((cd >> 16) & 255u)) * (1.0f / 3.0f);
            float edge = fabsf(ll - lr) + fabsf(lu - ld);
            /* High bar — preserve wood grain; only soften hard silhouettes. */
            if (edge < 48.0f) continue;
            float t = fminf(0.55f, (edge - 48.0f) / 120.0f);
            float r = (c & 255u) / 255.0f;
            float g = ((c >> 8) & 255u) / 255.0f;
            float b = ((c >> 16) & 255u) / 255.0f;
            float nr = ((cl & 255u) + (cr & 255u) + (cu & 255u) + (cd & 255u)) * (0.25f / 255.0f);
            float ng = (((cl >> 8) & 255u) + ((cr >> 8) & 255u)
                        + ((cu >> 8) & 255u) + ((cd >> 8) & 255u)) * (0.25f / 255.0f);
            float nb = (((cl >> 16) & 255u) + ((cr >> 16) & 255u)
                        + ((cu >> 16) & 255u) + ((cd >> 16) & 255u)) * (0.25f / 255.0f);
            dst[i] = PackRGBA8(r * (1.0f - t) + nr * t,
                               g * (1.0f - t) + ng * t,
                               b * (1.0f - t) + nb * t, 1.0f);
        }
    }
}

static float Edge2(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

/* View-space vertex for near-plane clip (Godot clips in clip-space; we clip
   against z_view = nearClip before perspective divide). */
typedef struct {
    float x, y, z; /* view x1, y2, z2 */
    float u, v;
    float world[3], prevClip[3];
    float smoothLight;
    float shadeWeights[3];
    float smoothNormal[3];
} NearClipV;

static NearClipV NearClipLerp(NearClipV a, NearClipV b, float t) {
    NearClipV o;
    o.x = a.x + (b.x - a.x) * t;
    o.y = a.y + (b.y - a.y) * t;
    o.z = a.z + (b.z - a.z) * t;
    o.u = a.u + (b.u - a.u) * t;
    o.v = a.v + (b.v - a.v) * t;
    o.smoothLight = a.smoothLight + (b.smoothLight - a.smoothLight) * t;
    for (int i = 0; i < 3; ++i)
        o.shadeWeights[i] = a.shadeWeights[i] + (b.shadeWeights[i] - a.shadeWeights[i]) * t;
    for (int i = 0; i < 3; ++i) {
        o.world[i] = a.world[i] + (b.world[i] - a.world[i]) * t;
        o.smoothNormal[i] = a.smoothNormal[i] + (b.smoothNormal[i] - a.smoothNormal[i]) * t;
        o.prevClip[i] = a.prevClip[i] + (b.prevClip[i] - a.prevClip[i]) * t;
    }
    return o;
}

/** Generic Sutherland–Hodgman: keep verts with side(v) <= 0. */
typedef float (*NearClipSideFn)(NearClipV v, float a);
static int ClipPolyHalfSpace(const NearClipV* in, int nIn, NearClipV* out,
                             NearClipSideFn side, float a) {
    if (nIn < 3 || !in || !out || !side) return 0;
    NearClipV tmp[12];
    int n = nIn < 12 ? nIn : 12;
    for (int i = 0; i < n; i++) tmp[i] = in[i];
    int nOut = 0;
    for (int i = 0; i < n; i++) {
        NearClipV cur = tmp[i];
        NearClipV prev = tmp[(i + n - 1) % n];
        float sc = side(cur, a);
        float sp = side(prev, a);
        int curIn = (sc <= 0.0f) ? 1 : 0;
        int prevIn = (sp <= 0.0f) ? 1 : 0;
        if (curIn) {
            if (!prevIn) {
                float den = sp - sc;
                float t = (fabsf(den) > 1e-8f) ? (sp / den) : 0.0f;
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
                if (nOut < 12) out[nOut++] = NearClipLerp(prev, cur, t);
            }
            if (nOut < 12) out[nOut++] = cur;
        } else if (prevIn) {
            float den = sp - sc;
            float t = (fabsf(den) > 1e-8f) ? (sp / den) : 0.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            if (nOut < 12) out[nOut++] = NearClipLerp(prev, cur, t);
        }
    }
    return nOut;
}

static float SideNear(NearClipV v, float planeZ) { return v.z - planeZ; }
static float SideLeft(NearClipV v, float tanX) { return v.z * tanX - v.x; }
static float SideRight(NearClipV v, float tanX) { return v.x + v.z * tanX; }
static float SideTop(NearClipV v, float tanY) { return v.z * tanY - v.y; }
static float SideBottom(NearClipV v, float tanY) { return v.y + v.z * tanY; }

/** Near + side frustum clip (Godot clip-space analogue). View looks down −Z. */
static int ClipPolyAgainstFrustum(const NearClipV* in, int nIn, float nearDist,
                                  float tanX, float tanY, NearClipV* out) {
    if (nIn < 3 || !in || !out || nearDist < 1e-4f) return 0;
    NearClipV bufA[12], bufB[12];
    int n = ClipPolyHalfSpace(in, nIn, bufA, SideNear, -nearDist);
    if (n < 3) return 0;
    n = ClipPolyHalfSpace(bufA, n, bufB, SideLeft, tanX);
    if (n < 3) return 0;
    n = ClipPolyHalfSpace(bufB, n, bufA, SideRight, tanX);
    if (n < 3) return 0;
    n = ClipPolyHalfSpace(bufA, n, bufB, SideTop, tanY);
    if (n < 3) return 0;
    return ClipPolyHalfSpace(bufB, n, out, SideBottom, tanY);
}

static void UnpackRGBA8(uint32_t p, float* r, float* g, float* b, float* a) {
    *r = ((p) & 255u) / 255.0f;
    *g = ((p >> 8) & 255u) / 255.0f;
    *b = ((p >> 16) & 255u) / 255.0f;
    *a = ((p >> 24) & 255u) / 255.0f;
}

/** Per-pixel depth-tested triangle (Godot opaque / alpha modes).
 *  Optional normalSurf applies a cheap per-pixel bump (Godot StandardMaterial
 *  normal map) so plaster detail survives flat-skin hemisphere lighting. */
static void RasterZTestTri(float* zbuf, uint32_t* cbuf, int w, int h,
                           float x0, float y0, float z0,
                           float x1, float y1, float z1,
                           float x2, float y2, float z2,
                           float u0, float v0, float u1, float v1, float u2, float v2,
                           float cr, float cg, float cb, float ca,
                           SDL_Surface* albedo, SDL_Surface* normalSurf, float bumpScale,
                           int writeDepth, int alphaBlend, float depthBias, int alphaCutout) {
    if (!zbuf || !cbuf || w <= 0 || h <= 0) return;
    float minx = fminf(x0, fminf(x1, x2));
    float miny = fminf(y0, fminf(y1, y2));
    float maxx = fmaxf(x0, fmaxf(x1, x2));
    float maxy = fmaxf(y0, fmaxf(y1, y2));
    int ix0 = (int)floorf(minx);
    int iy0 = (int)floorf(miny);
    int ix1 = (int)ceilf(maxx);
    int iy1 = (int)ceilf(maxy);
    if (ix1 < 0 || iy1 < 0 || ix0 >= w || iy0 >= h) return;
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 >= w) ix1 = w - 1;
    if (iy1 >= h) iy1 = h - 1;

    float area = Edge2(x0, y0, x1, y1, x2, y2);
    if (fabsf(area) < 1e-6f) return;
    float invA = 1.0f / area;
    /* Hoist 1/z — was recomputed every pixel inside the hot loop. */
    const float iz0 = 1.0f / z0, iz1 = 1.0f / z1, iz2 = 1.0f / z2;
    const float biasMul = (depthBias != 0.0f) ? (1.0f + depthBias) : 1.0f;
    const int doBump = (normalSurf && bumpScale > 1e-4f) ? 1 : 0;
    /* Scanline edge increments (Godot/GPU half-space style) — kills 3 Edge2/px. */
    const float A0 = (y2 - y1), B0 = (x1 - x2); /* dw0/dx, dw0/dy */
    const float A1 = (y0 - y2), B1 = (x2 - x0);
    const float A2 = (y1 - y0), B2 = (x0 - x1);
    const float px0 = (float)ix0 + 0.5f;
    const float py0 = (float)iy0 + 0.5f;
    float rowW0 = Edge2(x1, y1, x2, y2, px0, py0);
    float rowW1 = Edge2(x2, y2, x0, y0, px0, py0);
    float rowW2 = Edge2(x0, y0, x1, y1, px0, py0);
    const SDL_PixelFormatDetails* albFmt = (albedo && albedo->pixels)
        ? SDL_GetPixelFormatDetails(albedo->format) : NULL;
    for (int y = iy0; y <= iy1; y++) {
        float w0 = rowW0, w1 = rowW1, w2 = rowW2;
        for (int x = ix0; x <= ix1; x++) {
            const int inside = (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f)
                            || (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f);
            if (inside) {
                float bw0 = w0 * invA, bw1 = w1 * invA, bw2 = w2 * invA;
                /* Perspective-correct interpolation (Godot/GPU attribute lerp). */
                float invZ = bw0 * iz0 + bw1 * iz1 + bw2 * iz2;
                if (invZ > 1e-12f) {
                    float z = (1.0f / invZ) * biasMul;
                    int idx = y * w + x;
                    if (z > 0.0f && z <= zbuf[idx]) {
                        float u = (bw0 * u0 * iz0 + bw1 * u1 * iz1 + bw2 * u2 * iz2) * z;
                        float v = (bw0 * v0 * iz0 + bw1 * v1 * iz1 + bw2 * v2 * iz2) * z;
                        float tr = 1.0f, tg = 1.0f, tb = 1.0f, ta = 1.0f;
                        if (albedo) {
                            /* Nearest — bilinear was ~4× sample cost on soft hitch. */
                            SampleSurfRGBNearestFmt(albedo, albFmt, u, v, &tr, &tg, &tb,
                                                    alphaCutout ? &ta : NULL);
                            if (alphaCutout) ta = ta >= 0.45f ? 1.0f : 0.0f;
                        }
                        float outR = cr * tr;
                        float outG = cg * tg;
                        float outB = cb * tb;
                        float outA = ca * ta;
                        if (doBump) {
                            float nr, ng, nb;
                            SampleSurfRGBNearest(normalSurf, u, v, &nr, &ng, &nb);
                            float nz = nb * 2.0f - 1.0f;
                            float ny = ng * 2.0f - 1.0f;
                            float bump = 1.0f + (nz * 0.55f + ny * 0.22f) * bumpScale;
                            if (bump < 0.78f) bump = 0.78f;
                            if (bump > 1.22f) bump = 1.22f;
                            outR *= bump; outG *= bump; outB *= bump;
                        }
                        if (outA >= 0.004f) {
                            if (alphaBlend) {
                                float dr, dg, db, da;
                                UnpackRGBA8(cbuf[idx], &dr, &dg, &db, &da);
                                float inv = 1.0f - outA;
                                outR = outR * outA + dr * inv;
                                outG = outG * outA + dg * inv;
                                outB = outB * outA + db * inv;
                                outA = outA + da * inv;
                            }
                            if (writeDepth) zbuf[idx] = z;
                            cbuf[idx] = PackRGBA8(outR, outG, outB, outA);
                        }
                    }
                }
            }
            w0 += A0; w1 += A1; w2 += A2;
        }
        rowW0 += B0; rowW1 += B1; rowW2 += B2;
    }
}


/* Depth-only prepass (Godot opaque depth). Perspective-correct Z. */
static void RasterDepthTri(float* zbuf, int w, int h,
                           float x0, float y0, float z0,
                           float x1, float y1, float z1,
                           float x2, float y2, float z2) {
    if (!zbuf || w <= 0 || h <= 0) return;
    if (z0 <= 0.05f || z1 <= 0.05f || z2 <= 0.05f) return;
    float minx = fminf(x0, fminf(x1, x2));
    float miny = fminf(y0, fminf(y1, y2));
    float maxx = fmaxf(x0, fmaxf(x1, x2));
    float maxy = fmaxf(y0, fmaxf(y1, y2));
    int ix0 = (int)floorf(minx);
    int iy0 = (int)floorf(miny);
    int ix1 = (int)ceilf(maxx);
    int iy1 = (int)ceilf(maxy);
    if (ix1 < 0 || iy1 < 0 || ix0 >= w || iy0 >= h) return;
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 >= w) ix1 = w - 1;
    if (iy1 >= h) iy1 = h - 1;
    float area = Edge2(x0, y0, x1, y1, x2, y2);
    if (fabsf(area) < 1e-6f) return;
    float invA = 1.0f / area;
    float iz0 = 1.0f / z0, iz1 = 1.0f / z1, iz2 = 1.0f / z2;
    for (int y = iy0; y <= iy1; y++) {
        float py = (float)y + 0.5f;
        for (int x = ix0; x <= ix1; x++) {
            float px = (float)x + 0.5f;
            float w0 = Edge2(x1, y1, x2, y2, px, py);
            float w1 = Edge2(x2, y2, x0, y0, px, py);
            float w2 = Edge2(x0, y0, x1, y1, px, py);
            if (!((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f)
                  || (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f))) continue;
            w0 *= invA; w1 *= invA; w2 *= invA;
            float invZ = w0 * iz0 + w1 * iz1 + w2 * iz2;
            if (invZ <= 1e-12f) continue;
            float z = 1.0f / invZ;
            if (z <= 0.0f) continue;
            int idx = y * w + x;
            if (z < zbuf[idx]) zbuf[idx] = z;
        }
    }
}

static int TriOccludedAgainstDepth(const float* zbuf, int w, int h,
                                   float x0, float y0, float z0,
                                   float x1, float y1, float z1,
                                   float x2, float y2, float z2,
                                   float epsilon) {
    if (!zbuf || w <= 0 || h <= 0) return 0;
    if (z0 <= 0.05f || z1 <= 0.05f || z2 <= 0.05f) return 0;
    const float b[5][3] = {
        { 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f },
        { 0.70f, 0.15f, 0.15f },
        { 0.15f, 0.70f, 0.15f },
        { 0.15f, 0.15f, 0.70f },
        { 0.50f, 0.25f, 0.25f }
    };
    float iz0 = 1.0f / z0, iz1 = 1.0f / z1, iz2 = 1.0f / z2;
    int valid = 0, hidden = 0;
    for (int i = 0; i < 5; i++) {
        float u = b[i][0], v = b[i][1], w3 = b[i][2];
        float sx = x0 * u + x1 * v + x2 * w3;
        float sy = y0 * u + y1 * v + y2 * w3;
        float invZ = u * iz0 + v * iz1 + w3 * iz2;
        if (invZ <= 1e-12f) continue;
        float sz = 1.0f / invZ;
        int ix = (int)floorf(sx), iy = (int)floorf(sy);
        if (ix < 0 || iy < 0 || ix >= w || iy >= h) continue;
        valid++;
        if (sz > zbuf[iy * w + ix] + epsilon) hidden++;
    }
    if (valid < 3) return 0;
    return hidden == valid;
}

static void AccumLight(const UIScene3D* scene, float x, float y, float z,
                       float* outR, float* outG, float* outB) {
    float r = 0.28f, g = 0.27f, b = 0.29f; /* ambient — Godot-like indoor fill */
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
    size_t lightCursor = 0;
    int i;
    while ((i = NextLight(&scene->lights, scene->lightCount, &lightCursor,
                           x, y, z, 0.0f)) >= 0) {
        const UIPointLight* L = ReadLight(&scene->lights, i);
        if (!L->enabled) continue;
        float inten = 0.0f;
        if (L->kind == UI_LIGHT_DIRECTIONAL) {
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
    /* Cap softer — high omni intensity was burning furniture into facet stripes. */
    if (r > 1.15f) r = 1.15f;
    if (g > 1.15f) g = 1.15f;
    if (b > 1.15f) b = 1.15f;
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
    for (int y = 0; y < surface->h; ++y) {
        Uint8* pixel = (Uint8*)surface->pixels + (size_t)y * surface->pitch;
        for (int x = 0; x < surface->w; ++x, pixel += 4) {
            if (forceOpaque) pixel[3] = 255;
            if (mask) mask[(size_t)y * surface->w + x] = pixel[3];
            if (pixel[3] < 255) blends = true;
        }
    }
    SDL_UnlockSurface(surface);
    if (scene->textureCount == scene->textureCapacity) {
        const size_t capacity = scene->textureCapacity ? scene->textureCapacity * 2 : 8;
        if (capacity > SIZE_MAX / sizeof(*scene->textures)) {
            free(mask);
            SDL_DestroySurface(surface);
            return -1;
        }
        SceneTexture* textures = realloc(scene->textures, capacity * sizeof(*textures));
        if (!textures) {
            free(mask);
            SDL_DestroySurface(surface);
            return -1;
        }
        scene->textures = textures;
        scene->textureCapacity = capacity;
    }
    const int index = (int)scene->textureCount++;
    scene->textures[index] = (SceneTexture){ surface, NULL, mask, surface->w, surface->h, cutoff, blends };
    return index;
}

bool UIScene3D_SetMeshTexture(UIScene3D* scene, int index, int texture, const float* uv) {
    UIMesh3D* mesh = UIScene3D_MeshAt(scene, index);
    if (!mesh || !uv || texture < 0 || (size_t)texture >= scene->textureCount) return false;
    const size_t bytes = (size_t)mesh->vertexCount * 2 * sizeof(float);
    float* copy = malloc(bytes);
    if (!copy) return false;
    memcpy(copy, uv, bytes);
    free(mesh->uvs);
    mesh->uvs = copy;
    mesh->textureSlot = texture + 1;
    return true;
}

bool UIScene3D_SetViewportMeshNormals(UIScene3D* scene, int index, const float* normals, bool cullBackFaces) {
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

void UIScene3D_ClearMeshes(UIScene3D* scene) {
    if (!scene) return;
    ClearViewportLods(scene);
    for (int i = UI_SCENE_MAX_MESHES; i < scene->meshCount; ++i) {
        UIMesh3D* mesh = scene->viewportOverflow[i - UI_SCENE_MAX_MESHES];
        if (!mesh) continue;
        free(mesh->positions);
        free(mesh->normals);
        free(mesh->tangents);
        free(mesh->uvs);
        free(mesh->lightmapUvs);
        free(mesh->indices);
        free(mesh->pickId);
        free(mesh->previousVertices);
        free(mesh->albedoPath);
        free(mesh->normalPath);
        free(mesh->roughPath);
        free(mesh->aoPath);
        if (mesh->albedo) SDL_DestroyTexture(mesh->albedo);
        if (mesh->albedoSurf) SDL_DestroySurface(mesh->albedoSurf);
        if (mesh->normalSurf) SDL_DestroySurface(mesh->normalSurf);
        if (mesh->roughSurf) SDL_DestroySurface(mesh->roughSurf);
        if (mesh->aoSurf) SDL_DestroySurface(mesh->aoSurf);
        free(mesh);
    }
    free(scene->viewportOverflow);
    scene->viewportOverflow = NULL;
    scene->viewportOverflowCapacity = 0;
    for (int i = 0; i < scene->meshCount && i < UI_SCENE_MAX_MESHES; i++) {
        free(SCENE_MESH(scene, i).normals);
        free(SCENE_MESH(scene, i).tangents);
        free(SCENE_MESH(scene, i).pickId);
        free(SCENE_MESH(scene, i).positions);
        free(SCENE_MESH(scene, i).previousVertices);
        free(SCENE_DETAIL(scene, i).weld);
        free(SCENE_DETAIL(scene, i).normals);
        free(SCENE_DETAIL(scene, i).shade);
        free(SCENE_MESH(scene, i).uvs);
        free(SCENE_MESH(scene, i).lightmapUvs);
        free(SCENE_MESH(scene, i).indices);
        free(SCENE_MESH(scene, i).albedoPath);
        free(SCENE_MESH(scene, i).normalPath);
        free(SCENE_MESH(scene, i).roughPath);
        free(SCENE_MESH(scene, i).aoPath);
        if (SCENE_MESH(scene, i).albedo) SDL_DestroyTexture(SCENE_MESH(scene, i).albedo);
        if (SCENE_MESH(scene, i).albedoSurf) SDL_DestroySurface(SCENE_MESH(scene, i).albedoSurf);
        if (SCENE_MESH(scene, i).normalSurf) SDL_DestroySurface(SCENE_MESH(scene, i).normalSurf);
        if (SCENE_MESH(scene, i).roughSurf) SDL_DestroySurface(SCENE_MESH(scene, i).roughSurf);
        if (SCENE_MESH(scene, i).aoSurf) SDL_DestroySurface(SCENE_MESH(scene, i).aoSurf);
        memset(&SCENE_MESH(scene, i), 0, sizeof(SCENE_MESH(scene, i)));
        memset(&SCENE_DETAIL(scene, i), 0, sizeof(SCENE_DETAIL(scene, i)));
        SCENE_HISTORY(scene, i) = (UIMeshPose){0};
    }
    scene->meshCount = 0;
    scene->moveTarget = -1;
}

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
    const float scaleDelta = 1.0f / view.zoom - 1.0f / fmaxf(zoom, 0.02f);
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
                                  const float* lightDirection, float sinYaw, float cosYaw,
                                  OrthoPoint projected[4], bool* backFacing) {
    (void)sinYaw;
    (void)cosYaw;
    ViewPoint input[3];
    for (int i = 0; i < 3; ++i) {
        const float* pos = &mesh->positions[(size_t)indices[i] * 3];
        float wx, wy, wz;
        MeshPointWorld(mesh, pos[0] * mesh->scale, pos[1] * mesh->scale, pos[2] * mesh->scale,
                       &wx, &wy, &wz);
        input[i] = ToViewPoint(view, cam, wx, wy, wz);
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
        UIMesh3D* child = UIScene3D_MeshAt(scene, i);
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

static void MeshEnsureLocalBounds(UIMesh3D* mesh) {
    if (!mesh || mesh->localBoundsReady || !mesh->positions || mesh->vertexCount < 1) return;
    const float* p = mesh->positions;
    float minX = p[0], minY = p[1], minZ = p[2];
    float maxX = minX, maxY = minY, maxZ = minZ;
    for (int i = 1; i < mesh->vertexCount; ++i) {
        const float x = p[i * 3], y = p[i * 3 + 1], z = p[i * 3 + 2];
        if (x < minX) minX = x; else if (x > maxX) maxX = x;
        if (y < minY) minY = y; else if (y > maxY) maxY = y;
        if (z < minZ) minZ = z; else if (z > maxZ) maxZ = z;
    }
    mesh->localMin[0] = minX; mesh->localMin[1] = minY; mesh->localMin[2] = minZ;
    mesh->localMax[0] = maxX; mesh->localMax[1] = maxY; mesh->localMax[2] = maxZ;
    mesh->localBoundsReady = 1;
}

/** Local → world using live yaw (`previewYaw` rad) + pitch/roll (deg), same order as MeshVertView. */
static void MeshPointWorld(const UIMesh3D* mesh, float lx, float ly, float lz,
                           float* x, float* y, float* z) {
    const float ry = mesh->previewYaw;
    const float rp = mesh->pitch * 0.01745329252f;
    const float rr = mesh->roll * 0.01745329252f;
    const float mcy = cosf(ry), msy = sinf(ry);
    const float mcp = cosf(rp), msp = sinf(rp);
    const float mcr = cosf(rr), msr = sinf(rr);
    const float rx = lx * mcr - ly * msr;
    const float ryy = lx * msr + ly * mcr;
    const float py = ryy * mcp - lz * msp;
    const float pz = ryy * msp + lz * mcp;
    const float wx = rx * mcy + pz * msy;
    const float wz = -rx * msy + pz * mcy;
    *x = mesh->x + wx;
    *y = mesh->y + py;
    *z = mesh->z + wz;
}

static void MeshCornerWorld(const UIMesh3D* mesh, float sinYaw, float cosYaw, int corner,
                            float* x, float* y, float* z) {
    (void)sinYaw;
    (void)cosYaw;
    const float lx = ((corner & 1) ? mesh->localMax[0] : mesh->localMin[0]) * mesh->scale;
    const float ly = ((corner & 2) ? mesh->localMax[1] : mesh->localMin[1]) * mesh->scale;
    const float lz = ((corner & 4) ? mesh->localMax[2] : mesh->localMin[2]) * mesh->scale;
    MeshPointWorld(mesh, lx, ly, lz, x, y, z);
}

/** Wrapped key light. Up-facing faces catch a little sky so floors separate from walls. */
static float ShadeNormal(float nx, float ny, float nz) {
    const float length = sqrtf(nx * nx + ny * ny + nz * nz);
    if (length <= 0.0001f) return 0.55f;
    nx /= length; ny /= length; nz /= length;
    const float ndot = nx * 0.42f + ny * 0.86f + nz * 0.30f;
    float wrap = ndot * 0.62f + 0.38f;
    if (wrap < 0.0f) wrap = 0.0f;
    else if (wrap > 1.0f) wrap = 1.0f;
    const float sky = ny > 0.0f ? ny * 0.12f : 0.0f;
    float shade = 0.58f + 0.42f * wrap + sky;
    if (shade > 1.0f) shade = 1.0f;
    return shade;
}

/* 0 = culled, 1 = full mesh, 2 = clustered mesh.
   Screen extent (longest side, px) is written to *extent when non-NULL. */
static int ViewportMeshLod(const UIScene3D* scene, const OrthoView* view, UIMesh3D* mesh,
                           float sinYaw, float cosYaw, float* extent) {
    MeshEnsureLocalBounds(mesh);
    if (!mesh->localBoundsReady) return 1;
    float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
    int inFront = 0;
    const int perspective = view->distance > 0.0f;
    const float nearPlane = perspective ? view->distance * 0.92f : 0.0f;
    for (int c = 0; c < 8; ++c) {
        float x, y, z;
        MeshCornerWorld(mesh, sinYaw, cosYaw, c, &x, &y, &z);
        const ViewPoint point = ToViewPoint(view, &scene->camera, x, y, z);
        if (perspective && point.z > nearPlane) continue;
        inFront++;
        const OrthoPoint projected = ProjectViewPoint(view, point);
        if (projected.screen.x < minX) minX = projected.screen.x;
        if (projected.screen.y < minY) minY = projected.screen.y;
        if (projected.screen.x > maxX) maxX = projected.screen.x;
        if (projected.screen.y > maxY) maxY = projected.screen.y;
    }
    if (!inFront) return 0;
    const int tris = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
    /* Keep the real surface when the camera intersects a map shell. */
    if (perspective && inFront < 8) {
        if (extent) *extent = scene->width;
        return 1;
    }
    const float left = scene->originX - 48.0f;
    const float top = scene->originY - 48.0f;
    const float right = scene->originX + scene->width + 48.0f;
    const float bottom = scene->originY + scene->height + 48.0f;
    if (maxX < left || minX > right || maxY < top || minY > bottom) return 0;
    const float w = maxX - minX, h = maxY - minY;
    const float span = w > h ? w : h;
    if (extent) *extent = span;
    if (span < 0.75f) return 0;
    return tris > 600 && span < 210.0f ? 2 : 1;
}

/* Cluster distant meshes in local space. Reuse original vertex indices so
   texture coordinates, normals, and the material follow the proxy. Picking
   still uses the source geometry. No public UIMesh3D ABI changes. */
static const ViewportLod* ViewportCluster(UIScene3D* scene, int index, const UIMesh3D* mesh,
                                          int triangles, int resolution) {
    if (mesh->previousVertices || !mesh->localBoundsReady) return NULL;
    if (scene->lodCount < scene->meshCount) {
        ViewportLod* grown = realloc(scene->lods, (size_t)scene->meshCount * sizeof(*grown));
        if (!grown) return NULL;
        memset(grown + scene->lodCount, 0, (scene->meshCount - scene->lodCount) * sizeof(*grown));
        scene->lods = grown;
        scene->lodCount = scene->meshCount;
    }
    ViewportLod* lod = &scene->lods[index];
    if (lod->resolution == resolution) return lod;
    int* cells = calloc((size_t)resolution * resolution * resolution, sizeof(*cells));
    uint32_t* remap = malloc((size_t)mesh->vertexCount * sizeof(*remap));
    uint32_t* indices = malloc((size_t)triangles * 3 * sizeof(*indices));
    if (!cells || !remap || !indices) {
        free(cells);
        free(remap);
        free(indices);
        return NULL;
    }
    float span = 0.00001f;
    for (int axis = 0; axis < 3; ++axis)
        span = fmaxf(span, mesh->localMax[axis] - mesh->localMin[axis]);
    const float scale = (resolution - 1) / span;
    for (int i = 0; i < mesh->vertexCount; ++i) {
        int cell = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const float coord = (mesh->positions[3 * (size_t)i + axis] - mesh->localMin[axis]) * scale;
            cell = cell * resolution + (int)fminf(resolution - 1, fmaxf(0.0f, coord + 0.5f));
        }
        if (!cells[cell]) cells[cell] = i + 1;
        remap[i] = (uint32_t)(cells[cell] - 1);
    }
    int count = 0;
    for (int t = 0; t < triangles; ++t) {
        uint32_t src[3];
        if (!MeshTriangle(mesh, t, src)) continue;
        const uint32_t a = remap[src[0]], b = remap[src[1]], c = remap[src[2]];
        if (a == b || b == c || a == c) continue;
        indices[count++] = a;
        indices[count++] = b;
        indices[count++] = c;
    }
    free(cells);
    free(remap);
    free(lod->indices);
    if (!count) {
        free(indices);
        indices = NULL;
    } else {
        uint32_t* compact = realloc(indices, (size_t)count * sizeof(*indices));
        if (compact) indices = compact;
    }
    *lod = (ViewportLod){indices, count, resolution};
    return lod;
}

typedef struct {
    int index;
    int lod;
    float extent;
    int tris;
    float sinYaw, cosYaw;
} ViewportDrawItem;

static int CompareViewportDrawItem(const void* a, const void* b) {
    const ViewportDrawItem* left = a;
    const ViewportDrawItem* right = b;
    /* Largest on-screen first so the triangle budget keeps hero geometry. */
    if (left->extent < right->extent) return 1;
    if (left->extent > right->extent) return -1;
    return left->index - right->index;
}

/** 1 = draw, 0 = off the viewport, -1 = smaller than a pixel. */
static int ProjectedPolyVisible(const OrthoPoint* p, int count,
                                float left, float top, float right, float bottom) {
    float minX = p[0].screen.x, maxX = minX, minY = p[0].screen.y, maxY = minY;
    for (int i = 1; i < count; ++i) {
        if (!isfinite(p[i].screen.x) || !isfinite(p[i].screen.y) || !isfinite(p[i].depth)) return 0;
        if (p[i].screen.x < minX) minX = p[i].screen.x;
        if (p[i].screen.x > maxX) maxX = p[i].screen.x;
        if (p[i].screen.y < minY) minY = p[i].screen.y;
        if (p[i].screen.y > maxY) maxY = p[i].screen.y;
    }
    if (!isfinite(p[0].screen.x) || !isfinite(p[0].depth)) return 0;
    if (maxX < left || minX > right || maxY < top || minY > bottom) return 0;
    if ((maxX - minX) < 0.85f && (maxY - minY) < 0.85f) return -1;
    return 1;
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
        UIMesh3D* mesh = UIScene3D_MeshAt((UIScene3D*)scene, i);
        if (!mesh->visible || !mesh->positions || mesh->color.a <= 0.0f) continue;
        const float sinYaw = sinf(mesh->previewYaw), cosYaw = cosf(mesh->previewYaw);
        float extent = 0.0f;
        if (!ViewportMeshLod(scene, &view, mesh, sinYaw, cosYaw, &extent)) continue;
        const SceneTexture* texture = mesh->textureSlot ? &scene->textures[mesh->textureSlot - 1] : NULL;
        const int triangles = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        /* Overview pick: the AABB is enough for props that render as boxes. */
        if (triangles > 64 && extent < 48.0f) {
            float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f, depth = -INFINITY;
            int hits = 0;
            for (int c = 0; c < 8; ++c) {
                float wx, wy, wz;
                MeshCornerWorld(mesh, sinYaw, cosYaw, c, &wx, &wy, &wz);
                const OrthoPoint p = ProjectOrtho(&view, &scene->camera, wx, wy, wz);
                if (!isfinite(p.screen.x) || !isfinite(p.depth)) continue;
                hits++;
                if (p.screen.x < minX) minX = p.screen.x;
                if (p.screen.y < minY) minY = p.screen.y;
                if (p.screen.x > maxX) maxX = p.screen.x;
                if (p.screen.y > maxY) maxY = p.screen.y;
                if (p.depth > depth) depth = p.depth;
            }
            if (hits && cursor.x >= minX && cursor.x <= maxX && cursor.y >= minY && cursor.y <= maxY
                && depth > closest) {
                closest = depth;
                id = mesh->pickId;
            }
            continue;
        }
        for (int t = 0; t < triangles; ++t) {
            uint32_t idx[3];
            if (!MeshTriangle(mesh, t, idx)) continue;
            OrthoPoint projected[4];
            const int count = ProjectViewportTriangle(&view, &scene->camera, mesh, idx, NULL,
                                                     sinYaw, cosYaw, projected, NULL);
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
    float ground = INFINITY;
    const float span = fmaxf(scene->width, scene->height) / view->zoom;
    const float cell = exp2f(floorf(log2f(fmaxf(8.0f, span / 19.0f))));
    const int lines = (int)fminf(48.0f, ceilf(span / cell));
    const float reach = view->distance > 0.0f ? fminf(lines * cell, view->distance * 0.58f) : lines * cell;
    const float baseX = floorf(cam->x / cell) * cell;
    const float baseZ = floorf(cam->z / cell) * cell;
    for (int i = 0; i < scene->meshCount; ++i) {
        UIMesh3D* mesh = UIScene3D_MeshAt((UIScene3D*)scene, i);
        if (!mesh->visible || !mesh->positions) continue;
        MeshEnsureLocalBounds(mesh);
        const float y = mesh->localBoundsReady
            ? mesh->y + mesh->localMin[1] * mesh->scale
            : mesh->y - mesh->scale * 0.5f;
        ground = fminf(ground, y);
    }
    if (!isfinite(ground)) ground = 0.0f;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (int i = -lines; i <= lines; ++i) {
        const float offset = i * cell;
        if (fabsf(offset) > reach) continue;
        const float fade = 1.0f - (fabsf(offset) / fmaxf(reach, 1.0f));
        const float fadeSq = fade * fade;
        if (fadeSq < 0.05f) continue;
        const float row = baseZ + offset;
        const float column = baseX + offset;
        const OrthoPoint xa = ProjectOrtho(view, cam, baseX - reach, ground, row);
        const OrthoPoint xb = ProjectOrtho(view, cam, baseX + reach, ground, row);
        const OrthoPoint za = ProjectOrtho(view, cam, column, ground, baseZ - reach);
        const OrthoPoint zb = ProjectOrtho(view, cam, column, ground, baseZ + reach);
        const Uint8 alpha = (Uint8)((i % 4 == 0 ? 58 : 28) * opacity * fadeSq);
        SDL_SetRenderDrawColor(renderer, row ? 115 : 205, row ? 132 : 106, row ? 153 : 104,
                               row ? alpha : (Uint8)(120 * opacity * fadeSq));
        SDL_RenderLine(renderer, xa.screen.x, xa.screen.y, xb.screen.x, xb.screen.y);
        SDL_SetRenderDrawColor(renderer, column ? 115 : 96, column ? 132 : 147, column ? 153 : 220,
                               column ? alpha : (Uint8)(120 * opacity * fadeSq));
        SDL_RenderLine(renderer, za.screen.x, za.screen.y, zb.screen.x, zb.screen.y);
    }
}

static float ViewportTriangleShade(const UIMesh3D* mesh, const uint32_t vertices[3],
                                   float sinYaw, float cosYaw) {
    (void)sinYaw;
    (void)cosYaw;
    const float* a = &mesh->positions[(size_t)vertices[0] * 3];
    const float* b = &mesh->positions[(size_t)vertices[1] * 3];
    const float* c = &mesh->positions[(size_t)vertices[2] * 3];
    const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
    const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
    float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
    const float length = sqrtf(nx * nx + ny * ny + nz * nz);
    if (length <= 0.0001f) return 0.53f;
    nx /= length; ny /= length; nz /= length;
    /* Rotate normal with the same Euler as MeshPointWorld (roll → pitch → yaw). */
    const float ry = mesh->previewYaw;
    const float rp = mesh->pitch * 0.01745329252f;
    const float rr = mesh->roll * 0.01745329252f;
    const float mcy = cosf(ry), msy = sinf(ry);
    const float mcp = cosf(rp), msp = sinf(rp);
    const float mcr = cosf(rr), msr = sinf(rr);
    const float rx = nx * mcr - ny * msr;
    const float ryy = nx * msr + ny * mcr;
    const float py = ryy * mcp - nz * msp;
    const float pz = ryy * msp + nz * mcp;
    const float wx = rx * mcy + pz * msy;
    const float wz = -rx * msy + pz * mcy;
    return ShadeNormal(wx, py, wz);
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

static void EnsureMeshTexture(UIScene3D* scene, UIMesh3D* mesh, SDL_MocidaDepthDraw depthDraw,
                              SDL_Renderer* renderer, SDL_Texture** texture,
                              float* alphaCutoff, bool* blends) {
    *texture = NULL;
    *alphaCutoff = -1.0f;
    *blends = false;
    if (mesh->textureSlot <= 0) return;
    SceneTexture* image = &scene->textures[mesh->textureSlot - 1];
    if (image->surface) {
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
    *texture = image->texture;
    if (*texture && depthDraw && image->mask) *alphaCutoff = image->cutoff;
    *blends = *texture && image->blends && *alphaCutoff < 0.0f;
}

static SDL_FColor ViewportMeshBaseColor(const UIScene3D* scene, const UIMesh3D* mesh, float opacity) {
    float r, g, b;
    AccumLight(scene, mesh->x, mesh->y, mesh->z, &r, &g, &b);
    /* Editor point lights fall off across large maps — keep a key fill. */
    if (r < 0.98f) r = 0.98f;
    if (g < 0.98f) g = 0.98f;
    if (b < 1.0f) b = 1.0f;
    return (SDL_FColor){
        fminf(1.0f, mesh->color.r / 255.0f * r),
        fminf(1.0f, mesh->color.g / 255.0f * g),
        fminf(1.0f, mesh->color.b / 255.0f * b),
        mesh->color.a * opacity
    };
}

static void RenderViewportMeshes(UIScene3D* scene, SDL_Renderer* renderer,
                                 const OrthoView* view, float opacity) {
    size_t vertexCount = 0;
    float farDepth = INFINITY;
    float nearDepth = -INFINITY;
    SDL_MocidaDepthDraw depthDraw = (SDL_MocidaDepthDraw)SDL_GetPointerProperty(
        SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_MOCIDA_DEPTH_DRAW_POINTER, NULL);
    const float clipL = scene->originX;
    const float clipT = scene->originY;
    const float clipR = scene->originX + scene->width;
    const float clipB = scene->originY + scene->height;

    /* Spend detail on the selected object and largest visible surfaces. */
    static ViewportDrawItem drawList[8192];
    int drawCount = 0;
    for (int i = 0; i < scene->meshCount && drawCount < 8192; ++i) {
        UIMesh3D* mesh = UIScene3D_MeshAt(scene, i);
        if (!mesh->visible || !mesh->positions || mesh->color.a <= 0.0f) continue;
        const float sinYaw = sinf(mesh->previewYaw), cosYaw = cosf(mesh->previewYaw);
        float extent = 0.0f;
        const int lod = ViewportMeshLod(scene, view, mesh, sinYaw, cosYaw, &extent);
        if (!lod) continue;
        const int tris = (mesh->indices ? mesh->indexCount : mesh->vertexCount) / 3;
        drawList[drawCount++] = (ViewportDrawItem){ i, lod, extent, tris, sinYaw, cosYaw };
    }
    qsort(drawList, (size_t)drawCount, sizeof(drawList[0]), CompareViewportDrawItem);

    const int triBudget = 90000;
    int trisSpent = 0;

    for (int d = 0; d < drawCount; ++d) {
        ViewportDrawItem item = drawList[d];
        UIMesh3D* mesh = UIScene3D_MeshAt(scene, item.index);
        if (!mesh) continue;
        const bool simplify = item.index != scene->moveTarget && (item.lod == 2 ||
            (trisSpent >= triBudget && item.tris > 600 && item.extent < 480.0f));
        const ViewportLod* lod = simplify
            ? ViewportCluster(scene, item.index, mesh, item.tris, item.extent < 70.0f ? 10 : 24)
            : NULL;
        const int triangles = lod && lod->count ? lod->count / 3 : item.tris;
        trisSpent += triangles;
        SDL_Texture* texture = NULL;
        bool blends = false;
        float alphaCutoff = -1.0f;
        EnsureMeshTexture(scene, mesh, depthDraw, renderer, &texture, &alphaCutoff, &blends);
        const SDL_FColor base = ViewportMeshBaseColor(scene, mesh, opacity);
        const float lightDirection[3] = {
            0.32f * item.cosYaw - 0.41f * item.sinYaw, 0.85f,
            0.32f * item.sinYaw + 0.41f * item.cosYaw
        };
        for (int t = 0; t < triangles; ++t) {
            uint32_t indices[3];
            if (lod && lod->count) {
                memcpy(indices, lod->indices + t * 3, sizeof(indices));
            } else if (!MeshTriangle(mesh, t, indices)) continue;
            OrthoPoint projected[4];
            bool backFacing = false;
            const int count = ProjectViewportTriangle(view, &scene->camera, mesh, indices,
                mesh->normals ? lightDirection : NULL, item.sinYaw, item.cosYaw, projected,
                mesh->normals ? &backFacing : NULL);
            if (count < 3) continue;
            const int visible = ProjectedPolyVisible(projected, count, clipL, clipT, clipR, clipB);
            if (visible == 0) continue;
            if (visible < 0 && triangles > 24 && !lod) continue;
            if (!ReserveViewportVertices(scene, vertexCount + (size_t)(count - 2) * 3)) {
                UI_WARN(UI_CAT_RENDER, "Scene3D: could not allocate viewport geometry");
                return;
            }
            const float flatShade = mesh->normals
                ? 1.0f : ViewportTriangleShade(mesh, indices, item.sinYaw, item.cosYaw);
            const float lightSign = backFacing ? -1.0f : 1.0f;
            for (int face = 1; face + 1 < count; ++face) {
                const int corners[3] = { 0, face, face + 1 };
                int finite = 1;
                for (int v = 0; v < 3; ++v) {
                    const OrthoPoint point = projected[corners[v]];
                    if (!isfinite(point.depth) || !isfinite(point.screen.x) || !isfinite(point.screen.y))
                        finite = 0;
                }
                if (!finite) continue;
                for (int v = 0; v < 3; ++v) {
                    const OrthoPoint point = projected[corners[v]];
                    float ndot = point.lightDot * lightSign;
                    float wrap = ndot * 0.55f + 0.45f;
                    if (wrap < 0.0f) wrap = 0.0f;
                    else if (wrap > 1.0f) wrap = 1.0f;
                    const float shade = mesh->normals ? 0.58f + 0.42f * wrap : flatShade;
                    const SDL_FColor color = { base.r * shade, base.g * shade, base.b * shade, base.a };
                    farDepth = fminf(farDepth, point.depth);
                    nearDepth = fmaxf(nearDepth, point.depth);
                    scene->viewportVertices[vertexCount++] = (SDL_MocidaDepthVertex){
                        { point.screen, color, point.uv }, texture, point.depth, alphaCutoff,
                        !blends && color.a >= 1.0f
                    };
                }
            }
        }
    }
    if (!vertexCount || !isfinite(farDepth) || !isfinite(nearDepth)) return;

    const bool perspective = view->distance > 0.0f;
    const float range = nearDepth - farDepth;
    const float depthScale = range > 0.0f ? 0.998f / range : 0.0f;
    const float depthBias = range > 0.0f ? 0.001f : 0.5f;
    const SDL_MocidaDepthProjection projection = { depthBias + nearDepth * depthScale, -depthScale };
    for (size_t i = 0; i < vertexCount; ++i) {
        const float depth = scene->viewportVertices[i].depth;
        scene->viewportVertices[i].depth = perspective
            ? 1.0f / depth
            : depthBias + (nearDepth - depth) * depthScale;
    }
    if (depthDraw) {
        SDL_MocidaDepthVertex* vertices = scene->viewportVertices;
        /* Partition opaque/alpha without per-triangle memcpy swaps. */
        static SDL_MocidaDepthVertex* partition = NULL;
        static size_t partitionCap = 0;
        if (partitionCap < vertexCount) {
            SDL_MocidaDepthVertex* grown = realloc(partition, vertexCount * sizeof(*grown));
            if (!grown) {
                RenderViewportFallback(renderer, scene->viewportVertices, vertexCount);
                return;
            }
            partition = grown;
            partitionCap = vertexCount;
        }
        size_t opaqueCount = 0, alphaCount = 0;
        for (size_t i = 0; i < vertexCount; i += 3) {
            if (vertices[i].opaque) {
                memcpy(partition + opaqueCount, vertices + i, 3 * sizeof(*vertices));
                opaqueCount += 3;
            } else {
                memcpy(partition + vertexCount - 3 - alphaCount, vertices + i, 3 * sizeof(*vertices));
                alphaCount += 3;
            }
        }
        if (alphaCount) {
            memmove(partition + opaqueCount, partition + vertexCount - alphaCount,
                    alphaCount * sizeof(*vertices));
            qsort(partition + opaqueCount, alphaCount / 3, 3 * sizeof(*vertices), CompareViewportDepth);
        }
        memcpy(vertices, partition, vertexCount * sizeof(*vertices));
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
    PrepareLights(&scene->lights, scene->lightCount);
    scene->originX = originX;
    scene->originY = originY;
    if (scene->mode == UI_GFX_MODE_ORTHOGRAPHIC) {
        /* Resolve the geometry at 2x per axis. Keep UI and hit testing in logical units. */
        SDL_Texture* previous = SDL_GetRenderTarget(renderer);
        int w = (int)ceilf(scene->width * 2), h = (int)ceilf(scene->height * 2);
        if (scene->viewportAA && (scene->viewportAA->w != w || scene->viewportAA->h != h)) {
            SDL_DestroyTexture(scene->viewportAA);
            scene->viewportAA = NULL;
        }
        if (!scene->viewportAA && w > 0 && h > 0 && (int64_t)w * h <= 10000000) {
            scene->viewportAA = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
            if (scene->viewportAA) {
                SDL_SetTextureScaleMode(scene->viewportAA, SDL_SCALEMODE_LINEAR);
                SDL_SetTextureBlendMode(scene->viewportAA, SDL_BLENDMODE_NONE);
            }
        }
        const bool resolve = scene->viewportAA && SDL_SetRenderTarget(renderer, scene->viewportAA);
        if (resolve) {
            SDL_SetRenderScale(renderer, 2, 2);
            scene->originX = scene->originY = 0;
        }
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        const UIColor bg = scene->background;
        SDL_SetRenderDrawColor(renderer, (Uint8)bg.r, (Uint8)bg.g, (Uint8)bg.b, (Uint8)(bg.a * opacity * 255.0f));
        const SDL_FRect bounds = { originX, originY, scene->width, scene->height };
        if (resolve) SDL_RenderClear(renderer);
        else SDL_RenderFillRect(renderer, &bounds);
        OrthoView view = BuildOrthoView(scene);
        RenderOrthoGrid(scene, renderer, &view, opacity);
        RenderViewportMeshes(scene, renderer, &view, opacity);
        if (resolve) {
            SDL_SetRenderTarget(renderer, previous);
            SDL_RenderTexture(renderer, scene->viewportAA, NULL, &bounds);
            scene->originX = originX;
            scene->originY = originY;
            view = BuildOrthoView(scene);
        }
        RenderTransformGizmo(scene, renderer, &view, opacity);
        return;
    }
    const Uint64 softT0 = SDL_GetPerformanceCounter();

    /* Walk simulation is engine-owned; mocida only renders the camera pose. */

    if (scene->background.a > 0.0f) {
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer,
                               (Uint8)scene->background.r,
                               (Uint8)scene->background.g,
                               (Uint8)scene->background.b,
                               (Uint8)(scene->background.a * opacity * 255.0f));
        SDL_FRect bg = { originX, originY, scene->width, scene->height };
        SDL_RenderFillRect(renderer, &bg);
    } else {
        /* Opaque fill when author omitted alpha — otherwise meshes draw on a
           transparent hole and the layer looks "missing". */
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 18, 16, 24, (Uint8)(opacity * 255.0f));
        SDL_FRect bg = { originX, originY, scene->width, scene->height };
        SDL_RenderFillRect(renderer, &bg);
    }

    const UICamera3D* cam = &scene->camera;
    float zoom = cam->zoom > 0.01f ? cam->zoom : 1.0f;
    float parallax = (scene->mode == UI_GFX_MODE_2D) ? 0.0f : 0.35f;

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

        /* Look-at stays on its pixel; zoom and orbit scale around it. */
        float sx = (sp->x - cam->x) * zoom + cam->x;
        float sy = (sp->y - cam->y) * zoom + cam->y;
        sy += sp->z * parallax * zoom;

        float lr, lg, lb;
        AccumLight(scene, sp->x, sp->y, sp->z, &lr, &lg, &lb);

        Uint8 cr = (Uint8)fminf(255.0f, (float)sp->tint.r * lr);
        Uint8 cg = (Uint8)fminf(255.0f, (float)sp->tint.g * lg);
        Uint8 cb = (Uint8)fminf(255.0f, (float)sp->tint.b * lb);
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

        if (sp->castsShadow && scene->mode != UI_GFX_MODE_2D) {
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)(40 * opacity));
            SDL_FRect shadow = {
                dst.x + dst.w * 0.15f,
                originY + sy + 2.0f,
                dst.w * 0.7f,
                fmaxf(4.0f, dst.h * 0.12f)
            };
            SDL_RenderFillRect(renderer, &shadow);
        }
    }

    /* ---- meshes: Godot-like opaque depth + alpha (3d_aux) / painter fallback ----
     * GPU material path is default when SPIR-V is ready; MOCIDA_SOFT_3D=1 forces CPU soft. */
    const float yawR = cam->yaw * 0.01745329252f;
    const float pitchR = cam->pitch * 0.01745329252f;
    const float cy = cosf(yawR), sy = sinf(yawR);
    const float cp = cosf(pitchR), sp = sinf(pitchR);
    const int fpsMode = scene->fps.enabled;
    /* Godot-like depth assist. Set 0 to fall back to pure painter while tuning. */
    const int depthMode = (scene->mode == UI_GFX_MODE_3D_AUX) ? 1 : 0;
    /* GPU default when SPIR-V ready; MOCIDA_SOFT_3D=1 forces CPU soft. */
    const char* forceSoft = SDL_getenv("MOCIDA_SOFT_3D");
    const char* gpuEnv = SDL_getenv("MOCIDA_GPU_MESH");
    UIGpuMeshPass* gpuPassEarly = NULL;
    int wantGpu = 0;
    if (depthMode && !(forceSoft && forceSoft[0] == '1')
        && !(gpuEnv && gpuEnv[0] == '0')) {
        gpuPassEarly = UIGpuMesh_Ensure();
        wantGpu = UIGpuMesh_IsReady(gpuPassEarly) ? 1 : 0;
    }
    /* Apply diagnostics before choosing texture ownership and buffer size. */
    if (gpuEnv && (gpuEnv[0] == '2' || gpuEnv[0] == '3') && depthMode) {
        if (!gpuPassEarly) gpuPassEarly = UIGpuMesh_Ensure();
        wantGpu = UIGpuMesh_IsReady(gpuPassEarly) ? 1 : 0;
    }
    if (gpuEnv && gpuEnv[0] == '0') wantGpu = 0;
    /* GPU 0.85×; soft fallback 0.58× (readable materials, still under soft hitch). */
    /* Native GPU buffer for per-pixel albedo; AA opt-in (MOCIDA_SOFT_AA=1). */
    const float resScale = depthMode ? (wantGpu ? 1.0f : 0.65f) : 1.0f;
    int dbW = (int)(scene->width * resScale);
    int dbH = (int)(scene->height * resScale);
    if (dbW < 2) dbW = 2;
    if (dbH < 2) dbH = 2;
    if (depthMode) {
        EnsureFrameBuffers(scene, renderer, dbW, dbH);
        /* GPU clears its own RT — skip soft memset when GPU will fill. */
        if (!wantGpu) ClearFrameBuffers(scene, 1e9f);
    }
    const float screenCX = (depthMode ? (float)scene->depthW : scene->width) * 0.5f;
    const float screenCY = (depthMode ? (float)scene->depthH : scene->height) * 0.5f;
    const float bufW = depthMode ? (float)scene->depthW : scene->width;
    const float bufH = depthMode ? (float)scene->depthH : scene->height;
    const int materialPipeline = wantGpu && UIGpuMesh_UsesMaterialPipeline(gpuPassEarly);
    const int stride = materialPipeline ? UI_GPU_MATERIAL_VERTEX_FLOATS : UI_GPU_LEGACY_VERTEX_FLOATS;
    const int history = materialPipeline && scene->previousMaterialFrame &&
        scene->previousW == scene->depthW && scene->previousH == scene->depthH;
    const UICamera3D* prevCam = &scene->previousCamera;
    const float pcy = cosf(prevCam->yaw * 0.01745329252f), psy = sinf(prevCam->yaw * 0.01745329252f);
    const float pcp = cosf(prevCam->pitch * 0.01745329252f), psp = sinf(prevCam->pitch * 0.01745329252f);
    const float fovDeg = fpsMode && scene->fps.lookFov > 1.0f ? scene->fps.lookFov : (fpsMode ? 78.0f : 66.0f);
    const float focal = (bufH * 0.5f) / tanf((fovDeg * 0.5f) * 0.01745329252f);


    /* Mesh maps author at 2K+; keep at most one atlas tile in RAM (512).
       Full-res decode of every albedo+normal+rough+ao was multi-GB. */
    enum { MESH_MAP_MAX_EDGE = 512 };
    // Reuse one slab per scene. Each slice has an offset divisible by
    // 128 bytes. Only the active elements are initialized below.
    if (scene->meshScratchCount < scene->meshCount || !scene->meshScratch) {
        const int count = ((scene->meshCount > 0 ? scene->meshCount : 1) + UI_MESH_PAGE_SIZE - 1) / UI_MESH_PAGE_SIZE * UI_MESH_PAGE_SIZE;
        const size_t strideBytes = sizeof(UIMeshPose) + sizeof(int) + sizeof(int);
        void* next = realloc(scene->meshScratch, (size_t)count * strideBytes);
        if (!next) {
            UI_WARN(UI_CAT_RENDER, "Cannot allocate render scratch for %d mesh slots", count);
            return;
        }
        scene->meshScratch = next;
        scene->meshScratchCount = count;
    }
    const int slots = scene->meshScratchCount;
    UIMeshPose* currentPose = scene->meshScratch;
    int* textureSlots = (void*)(currentPose + slots);
    int* normalSlots = (void*)(textureSlots + slots);
    for (int i = 0; i < scene->meshCount; i++) {
        UIMesh3D* m = &SCENE_MESH(scene, i);
        const float ry = m->yaw * 0.01745329252f;
        const float rp = m->pitch * 0.01745329252f;
        const float rr = m->roll * 0.01745329252f;
        currentPose[i] = (UIMeshPose){m->visible ? m->positions : NULL,
            m->x, m->y, m->z, m->scale, cosf(ry), sinf(ry), cosf(rp), sinf(rp),
            cosf(rr), sinf(rr)};
        if (!m->visible || !m->positions) continue;
        UIMeshDetail* detail = &SCENE_DETAIL(scene, i);
        const int colorEdge = detail->mapEdge ? detail->mapEdge : MESH_MAP_MAX_EDGE;
        const int normalEdge = SDL_min(colorEdge, 1024);
        UpdateMeshShade(m, detail);
        /* GPU path: once a map is in the atlas, drop/skip the CPU surface. */
        const int albedoCached = wantGpu && m->albedoPath
            && UIGpuMesh_AtlasFind(gpuPassEarly, m->albedoPath) >= 0;
        const int normalCached = wantGpu && m->normalPath
            && UIGpuMesh_AtlasFind(gpuPassEarly, m->normalPath) >= 0;
        if (m->albedoPath && !m->albedoSurf && !albedoCached) {
            m->albedoSurf = UIAsset_LoadSurfaceSized(m->albedoPath, colorEdge);
            if (m->albedoSurf) {
                SDL_SetStringProperty(SDL_GetSurfaceProperties(m->albedoSurf),
                                      "mocida.mesh.albedo_asset", m->albedoPath);
                SDL_SetNumberProperty(SDL_GetSurfaceProperties(m->albedoSurf), "mocida.mesh.atlas_edge", detail->mapEdge);
            }
        }
        /* Soft RenderGeometry path needs an SDL_Texture; GPU atlas path does not.
           Never keep a second full-res GPU copy of the same map. */
        if (!wantGpu && m->albedoPath && !m->albedo) {
            m->albedo = UIAsset_LoadTextureSized(renderer, m->albedoPath, colorEdge);
        }
        if (m->albedoSurf && !m->uvs) MeshEnsureAutoUVs(m);
        else if (!materialPipeline && m->albedoSurf && m->uvs) MeshBoostUVDensity(m);
        if (m->normalPath && !m->normalSurf && !normalCached) {
            m->normalSurf = UIAsset_LoadSurfaceSized(m->normalPath, normalEdge);
            if (m->normalSurf) {
                SDL_SetStringProperty(SDL_GetSurfaceProperties(m->normalSurf),
                                      "mocida.mesh.albedo_asset", m->normalPath);
                SDL_SetNumberProperty(SDL_GetSurfaceProperties(m->normalSurf), "mocida.mesh.atlas_edge",
                                      detail->mapEdge ? normalEdge : 0);
            }
        }
        /* Rough/AO only feed the soft CPU shade path — skip when GPU owns shading. */
        if (!wantGpu) {
            if (m->roughPath && !m->roughSurf) {
                m->roughSurf = UIAsset_LoadSurfaceSized(m->roughPath, MESH_MAP_MAX_EDGE);
            }
            if (m->aoPath && !m->aoSurf) {
                m->aoSurf = UIAsset_LoadSurfaceSized(m->aoPath, MESH_MAP_MAX_EDGE);
            }
        }
    }

    // Like the GPU vertex scratch below, this is used only on the render thread.
    static MeshTriKey order[UI_SCENE_MAX_GLOBAL_TRIS];
    UIGpuMeshPass* gpuPass = gpuPassEarly;
    /* Non-const: realloc failure below falls back to the soft path. */
    int tryGpuFill = wantGpu;
    int nTri = 0;
    int triCapHit = 0;
    int hasTranslucent = 0;
    for (int mi = 0; mi < scene->meshCount; mi++) {
        UIMesh3D* m = &SCENE_MESH(scene, mi);
        if (!m->visible || !m->positions) continue;
        /* Frustum cull using a cached local AABB. Scanning vertices every
           frame made large maps hitch, and a stride sample could cull a
           floor whose pivot sat behind the camera. */
        {
            MeshEnsureLocalBounds(m);
            float ext = 0.0f;
            if (m->localBoundsReady) {
                for (int a = 0; a < 3; a++) {
                    float e = (m->localMax[a] - m->localMin[a]) * m->scale;
                    if (e > ext) ext = e;
                }
            }
            float pad = ext * 0.65f + m->scale * 2.5f + 220.0f;
            float dx = m->x - cam->x;
            float dy = m->y - cam->y;
            float dz = m->z - cam->z;
            float x1 = dx * cy + dz * sy;
            float z1 = -dx * sy + dz * cy;
            float y2 = dy * cp - z1 * sp;
            float z2 = dy * sp + z1 * cp;
            if (fpsMode && m->previousVertices && m->vertexCount > 512 &&
                PoseOutside(m, &currentPose[mi], cam, cy, sy, cp, sp,
                    bufW * .5f / (focal * zoom), bufH * .5f / (focal * zoom), x1, y2, z2))
                continue;
            if (z2 > pad) continue; /* whole AABB behind camera */
            float ahead = -z2;
            /* Previously daylightHour==0 (before SetDaylightHour, or indoor
               scopes) clamped draw distance to 900. ContinuousWorld terrain,
               sky and far props then popped in/out or never appeared while
               nearby house meshes still drew. Keep a long horizon always;
               frustum pad + behind-camera tests still cull. */
            const float drawDistance = 8500.0f;
            if (ahead > drawDistance + pad) continue;
            if (ahead > 1.0f && fabsf(x1) > ahead * 2.8f + pad) continue;
            (void)y2;
        }
        int triCount = m->indexCount > 0 ? m->indexCount / 3
                                         : m->vertexCount / 3;
        if (triCount <= 0) continue;
        for (int t = 0; t < triCount; t++) {
            if (nTri >= UI_SCENE_MAX_GLOBAL_TRIS) {
                triCapHit = 1;
                break;
            }
            uint32_t i0, i1, i2;
            if (m->indices && m->indexCount >= (t + 1) * 3) {
                i0 = m->indices[t * 3 + 0];
                i1 = m->indices[t * 3 + 1];
                i2 = m->indices[t * 3 + 2];
            } else {
                i0 = (uint32_t)(t * 3 + 0);
                i1 = (uint32_t)(t * 3 + 1);
                i2 = (uint32_t)(t * 3 + 2);
            }
            if ((int)i0 >= m->vertexCount || (int)i1 >= m->vertexCount
                || (int)i2 >= m->vertexCount) continue;
            float zmin = 0.0f;
            const int translucent = m->color.a * opacity < 0.99f;
            if (!tryGpuFill || translucent) {
                uint32_t idxs[3] = { i0, i1, i2 };
                zmin = 1e9f;
                for (int v = 0; v < 3; v++) {
                    float x1, y2, z2;
                    MeshVertView(m, &currentPose[mi], cam, cy, sy, cp, sp,
                                 idxs[v], &x1, &y2, &z2);
                    if (z2 < zmin) zmin = z2; /* view-space: smaller = farther */
                    (void)x1; (void)y2;
                }
            }
            order[nTri].mesh = mi;
            order[nTri].t = t;
            order[nTri].depth = zmin;
            order[nTri].translucent = translucent;
            hasTranslucent |= translucent;
            nTri++;
        }
        if (triCapHit) break;
    }
    if (triCapHit) {
        static int triCapLogged = 0;
        if (!triCapLogged) {
            UI_WARN(UI_CAT_RENDER,
                    "Scene3D: global triangle batch capped at %d; distant geometry may not draw",
                    UI_SCENE_MAX_GLOBAL_TRIS);
            triCapLogged = 1;
        }
    }

    /* Soft needs F2B sort; GPU has D16 depth — skip qsort (CPU hitch). */
    if (!tryGpuFill)
        qsort(order, (size_t)nTri, sizeof(MeshTriKey), CmpMeshTriKey);
    else if (hasTranslucent)
        qsort(order, (size_t)nTri, sizeof(MeshTriKey), CmpGpuMeshTriKey);
    {
        static int softMeshLogged = 0;
        if (!softMeshLogged && scene->meshCount > 0) {
            UI_INFO(UI_CAT_RENDER,
                    "Scene3D soft: meshes=%d tris=%d mode=%d depth=%d gpu=%d cam=(%.0f,%.0f,%.0f) size=%.0fx%.0f",
                    scene->meshCount, nTri, (int)scene->mode, depthMode, wantGpu,
                    cam->x, cam->y, cam->z, scene->width, scene->height);
            softMeshLogged = 1;
        }
    }
    static int gpuFillLogged = 0;
    if (tryGpuFill && !gpuFillLogged) {
        UI_INFO(UI_CAT_RENDER, "GPU mesh DEFAULT on (%s) — soft if MOCIDA_SOFT_3D=1",
                UIGpuMesh_Status(gpuPass));
        gpuFillLogged = 1;
    }
    enum { GPU_VERT_MAX = UI_SCENE_MAX_GLOBAL_TRIS * 3 };
    /* A clipped input triangle is fanned from at most 12 polygon vertices.
       Reserve only what this visible batch can need, rounded geometrically
       to avoid repeated allocations when the camera crosses culling bounds. */
    const size_t maxFloats = (size_t)GPU_VERT_MAX * (size_t)stride;
    const size_t gpuVertsNeed = SDL_min((size_t)nTri * 30u * (size_t)stride, maxFloats);
    if (tryGpuFill && g_gpuVertsCap < gpuVertsNeed) {
        size_t capacity = SDL_max(g_gpuVertsCap, (size_t)1024);
        while (capacity < gpuVertsNeed) capacity *= 2;
        capacity = SDL_min(capacity, maxFloats);
        float* grown = (float*)realloc(g_gpuVerts, capacity * sizeof(float));
        if (!grown) {
            tryGpuFill = 0;
        } else {
            g_gpuVerts = grown;
            g_gpuVertsCap = capacity;
        }
    }
    float* gpuVerts = g_gpuVerts;
    int gpuVertCount = 0;
    int gpuOpaqueCount = 0;
    for (int i = 0; i < scene->meshCount; ++i) {
        textureSlots[i] = -1;
        normalSlots[i] = -1;
    }
    if (tryGpuFill) UIGpuMesh_AtlasBegin(gpuPass);
    /* Progressive GI stamps + shadow bake are opt-in for a short window.
       Stamping every triangle every frame kept lightmap/voxel/shadow dirty
       forever; paired with recreate-on-upload that leaked under D3D12. */
    static int giStampFrames;
    static int giPackReady;
    static int lastGiMeshCount = -1;
    const int wantGiStamp = tryGpuFill && materialPipeline;
    const bool virtualShadows = wantGiStamp && UIGpuMesh_VsmEnabled(gpuPass);
    if (wantGiStamp && scene->meshCount != lastGiMeshCount) {
        lastGiMeshCount = scene->meshCount;
        giStampFrames = 0;
        giPackReady = 0;
    }
    if (wantGiStamp && !giPackReady) {
        UIGpuGI_LightmapPackBegin();
        giPackReady = 1;
    }
    const int doGiStamp = wantGiStamp && giStampFrames < 45;
    if (doGiStamp) {
        giStampFrames++;
        /* GPU light-space depth — every 8th frame during the bake window. */
        if (!virtualShadows && (giStampFrames % 8) == 0) {
            UIScene3D_BakeShadows(scene);
        }
    }

    for (int kk = 0; kk < nTri; kk++) {
            /* Soft Z F2B near→far. GPU has a real depth buffer — keep mesh
               declaration order (shell first) so floor/walls fill before dense
               props. Old reverse-order starved the floor when Bookcase ate the
               vert budget looking left. */
            int ki = (!tryGpuFill && depthMode) ? (nTri - 1 - kk) : kk;
            UIMesh3D* m = &SCENE_MESH(scene, order[ki].mesh);
            int t = order[ki].t;
            float faceA = m->color.a * opacity;
            int isAlpha = (faceA < 0.99f);
            (void)isAlpha;

            uint32_t i0, i1, i2;
            if (m->indices && m->indexCount >= (t + 1) * 3) {
                i0 = m->indices[t * 3 + 0];
                i1 = m->indices[t * 3 + 1];
                i2 = m->indices[t * 3 + 2];
            } else {
                i0 = (uint32_t)(t * 3 + 0);
                i1 = (uint32_t)(t * 3 + 1);
                i2 = (uint32_t)(t * 3 + 2);
            }

            float fa = faceA;

            const UIMeshPose* pose = &currentPose[order[ki].mesh];
            const float mcy = pose->cy, msy = pose->sy;
            const float mcp = pose->cp, msp = pose->sp;
            const float mcr = pose->cr, msr = pose->sr;
            NearClipV rawV[3];
            float wx[3], wy[3], wz[3];
            SDL_FPoint uv[3];
            for (int v = 0; v < 3; v++) {
                uint32_t idx = (v == 0) ? i0 : (v == 1) ? i1 : i2;
                uv[v].x = (m->uvs && (int)idx < m->vertexCount) ? m->uvs[idx * 2] : 0.0f;
                uv[v].y = (m->uvs && (int)idx < m->vertexCount) ? m->uvs[idx * 2 + 1] : 0.0f;
                MeshPoseWorld(pose, idx, &wx[v], &wy[v], &wz[v]);
                float dx = wx[v] - cam->x;
                float dy = wy[v] - cam->y;
                float dz = wz[v] - cam->z;
                float x1 = dx * cy + dz * sy;
                float z1 = -dx * sy + dz * cy;
                float y2 = dy * cp - z1 * sp;
                float z2 = dy * sp + z1 * cp;
                rawV[v].x = x1;
                rawV[v].y = y2;
                rawV[v].z = z2;
                rawV[v].u = uv[v].x;
                rawV[v].v = uv[v].y;
                for (int i = 0; i < 3; ++i) rawV[v].shadeWeights[i] = i == v ? 1.0f : 0.0f;
                const UIMeshDetail* detail = &SCENE_DETAIL(scene, order[ki].mesh);
                rawV[v].smoothLight = detail->shade ? detail->shade[detail->weld[idx]] : 0.0f;
                memset(rawV[v].smoothNormal, 0, sizeof(rawV[v].smoothNormal));
                if (detail->surface == UI_MESH_SURFACE_VEHICLE && detail->normals) {
                    const float* n = detail->normals + 3 * detail->weld[idx];
                    const float sx = n[0] * mcr - n[1] * msr;
                    const float sy = n[0] * msr + n[1] * mcr;
                    const float sz = sy * msp + n[2] * mcp;
                    rawV[v].smoothNormal[0] = sx * mcy + sz * msy;
                    rawV[v].smoothNormal[1] = sy * mcp - n[2] * msp;
                    rawV[v].smoothNormal[2] = -sx * msy + sz * mcy;
                }
                rawV[v].world[0] = wx[v];
                rawV[v].world[1] = wy[v];
                rawV[v].world[2] = wz[v];
                rawV[v].prevClip[0] = rawV[v].prevClip[1] = rawV[v].prevClip[2] = 0.0f;
                const UIMeshPose* prev = &SCENE_HISTORY(scene, order[ki].mesh);
                if (history && prev->geometry == m->positions) {
                    const float* prior = m->previousVertices ? &m->previousVertices[idx * 3] : pose->geometry + (size_t)idx * 3;
                    const float px = prior[0] * prev->scale, py = prior[1] * prev->scale, pz = prior[2] * prev->scale;
                    const float rx = px * prev->cr - py * prev->sr, ry = px * prev->sr + py * prev->cr;
                    const float y1 = ry * prev->cp - pz * prev->sp, z1 = ry * prev->sp + pz * prev->cp;
                    const float pdx = rx * prev->cy + z1 * prev->sy + prev->x - prevCam->x;
                    const float pdy = y1 + prev->y - prevCam->y;
                    const float pdz = -rx * prev->sy + z1 * prev->cy + prev->z - prevCam->z;
                    const float pz1 = -pdx * psy + pdz * pcy;
                    rawV[v].prevClip[0] = (pdx * pcy + pdz * psy) * scene->previousProjectionX;
                    rawV[v].prevClip[1] = -(pdy * pcp - pz1 * psp) * scene->previousProjectionY;
                    rawV[v].prevClip[2] = -(pdy * psp + pz1 * pcp);
                }
            }

            /* FPS near was 2.5 — too close to walls made shell near-clip fans
               explode into full-screen shards. Slightly larger reduces straddles. */
            const float nearClip = fpsMode ? 4.0f : 52.0f;
            /* Match projection: screen = view * (focal*zoom)/depth — frustum
               half-angles shrink when zoom > 1. */
            float zmul = zoom > 0.01f ? zoom : 1.0f;
            /* Leave a margin for viewport rasterization and antialiasing. */
            const float tanY = ((bufH * 0.5f) / (focal * zmul)) * 1.45f;
            const float tanX = ((bufW * 0.5f) / (focal * zmul)) * 1.45f;
            /* Reject tris fully behind the near plane (no clip fan → no shards). */
            if (scene->mode == UI_GFX_MODE_3D_AUX) {
                if (rawV[0].z > -nearClip && rawV[1].z > -nearClip
                    && rawV[2].z > -nearClip) continue;
            }
            NearClipV clipped[12];
            int nClip = 3;
            if (scene->mode == UI_GFX_MODE_3D_AUX) {
                // Clip before projection. Discarding a whole large triangle because
                // one corner is outside the view can remove a wall that covers the frame.
                nClip = ClipPolyAgainstFrustum(rawV, 3, nearClip, tanX, tanY, clipped);
                if (nClip < 3) continue;
            } else {
                clipped[0] = rawV[0]; clipped[1] = rawV[1]; clipped[2] = rawV[2];
            }
            /* Fan triangulation of clipped poly (1–2 tris typically). */
            int nFan = nClip - 2;
            if (nFan < 1) continue;
            float e1x = wx[1] - wx[0], e1y = wy[1] - wy[0], e1z = wz[1] - wz[0];
            float e2x = wx[2] - wx[0], e2y = wy[2] - wy[0], e2z = wz[2] - wz[0];
            float nx = e1y * e2z - e1z * e2y;
            float ny = e1z * e2x - e1x * e2z;
            float nz = e1x * e2y - e1y * e2x;
            float nlen = sqrtf(nx * nx + ny * ny + nz * nz);
            float cu = (uv[0].x + uv[1].x + uv[2].x) * (1.0f / 3.0f);
            float cv = (uv[0].y + uv[1].y + uv[2].y) * (1.0f / 3.0f);
            float rough = 0.55f;
            float aoMap = 1.0f;
            /* Detect flat skins before lighting — skip TBN + N lights (CPU hitch). */
            int isFlatWall = 0, isFlatCeil = 0;
            {
                float minx = fminf(wx[0], fminf(wx[1], wx[2]));
                float maxx = fmaxf(wx[0], fmaxf(wx[1], wx[2]));
                float minz = fminf(wz[0], fminf(wz[1], wz[2]));
                float maxz = fmaxf(wz[0], fmaxf(wz[1], wz[2]));
                float miny = fminf(wy[0], fminf(wy[1], wy[2]));
                float maxy = fmaxf(wy[0], fmaxf(wy[1], wy[2]));
                float ex = maxx - minx, ey = maxy - miny, ez = maxz - minz;
                float span = fmaxf(ex, fmaxf(ey, ez));
                float thin = span * 0.02f + 0.5f;
                /* Axis-thin upright skins = wall lighting (baseboards ~0.10m local /
                   10wu after scale; was 45 and blew short trim to atlas-white). */
                isFlatWall = (ex < thin || ez < thin) && ey > 8.0f;
                /* Horizontal skins: permissive so subdivided ceil never hits point lights. */
                float hThin = fmaxf(thin, 6.0f);
                isFlatCeil = (ey < hThin) && ex > 18.0f && ez > 18.0f;
            }
            /* Mesh tint: flat plaster skips AccumLight (shade path owns daylight). */
            float fr, fg, fb;
            {
                float cr = (float)m->color.r / 255.0f;
                float cg = (float)m->color.g / 255.0f;
                float cb = (float)m->color.b / 255.0f;
                if (isFlatWall || isFlatCeil) {
                    fr = cr; fg = cg; fb = cb;
                } else {
                    float lr, lg, lb;
                    AccumLight(scene, m->x, m->y, m->z, &lr, &lg, &lb);
                    fr = fminf(1.0f, cr * lr);
                    fg = fminf(1.0f, cg * lg);
                    fb = fminf(1.0f, cb * lb);
                }
            }
            if (nlen > 1e-4f) {
                nx /= nlen; ny /= nlen; nz /= nlen;
            }
            if (!isFlatWall && !isFlatCeil) {
                if (m->roughSurf) {
                    float rr, rg, rb;
                    SampleSurfRGBNearest(m->roughSurf, cu, cv, &rr, &rg, &rb);
                    rough = rr;
                }
                if (m->aoSurf) {
                    float ar, ag, ab;
                    SampleSurfRGBNearest(m->aoSurf, cu, cv, &ar, &ag, &ab);
                    aoMap = ar;
                }
                if (nlen > 1e-4f && m->normalSurf && m->uvs) {
                    float nr, ng, nb;
                    SampleSurfRGBNearest(m->normalSurf, cu, cv, &nr, &ng, &nb);
                    float tnx = nr * 2.0f - 1.0f;
                    float tny = ng * 2.0f - 1.0f;
                    float tnz = nb * 2.0f - 1.0f;
                    float du1 = uv[1].x - uv[0].x, dv1 = uv[1].y - uv[0].y;
                    float du2 = uv[2].x - uv[0].x, dv2 = uv[2].y - uv[0].y;
                    float det = du1 * dv2 - du2 * dv1;
                    float tx = e1x, ty = e1y, tz = e1z;
                    if (fabsf(det) > 1e-8f) {
                        float inv = 1.0f / det;
                        tx = (e1x * dv2 - e2x * dv1) * inv;
                        ty = (e1y * dv2 - e2y * dv1) * inv;
                        tz = (e1z * dv2 - e2z * dv1) * inv;
                    }
                    float tlen = sqrtf(tx * tx + ty * ty + tz * tz);
                    if (tlen > 1e-4f) { tx /= tlen; ty /= tlen; tz /= tlen; }
                    float bx = ny * tz - nz * ty;
                    float by = nz * tx - nx * tz;
                    float bz = nx * ty - ny * tx;
                    float wnx = tx * tnx + bx * tny + nx * tnz;
                    float wny = ty * tnx + by * tny + ny * tnz;
                    float wnz = tz * tnx + bz * tny + nz * tnz;
                    float wnlen = sqrtf(wnx * wnx + wny * wny + wnz * wnz);
                    if (wnlen > 1e-4f) {
                        wnx /= wnlen; wny /= wnlen; wnz /= wnlen;
                        nx = nx * 0.35f + wnx * 0.65f;
                        ny = ny * 0.35f + wny * 0.65f;
                        nz = nz * 0.35f + wnz * 0.65f;
                        float n2 = sqrtf(nx * nx + ny * ny + nz * nz);
                        if (n2 > 1e-4f) { nx /= n2; ny /= n2; nz /= n2; }
                    }
                }
            }
            float shadeR = 0.55f, shadeG = 0.55f, shadeB = 0.55f;
            float vShadeR[3] = { 0.55f, 0.55f, 0.55f };
            float vShadeG[3] = { 0.55f, 0.55f, 0.55f };
            float vShadeB[3] = { 0.55f, 0.55f, 0.55f };
            int useVertShade = 0;
            if (isFlatWall || isFlatCeil) {
                /* Power-out house: dim fill + window daylight only (no lamps). */
                float hem;
                float cyw = (wy[0] + wy[1] + wy[2]) * (1.0f / 3.0f);
                float cxw = (wx[0] + wx[1] + wx[2]) * (1.0f / 3.0f);
                float czw = (wz[0] + wz[1] + wz[2]) * (1.0f / 3.0f);
                int isFloor = isFlatCeil && scene->fps.enabled
                    && fabsf(cyw - scene->fps.floorY) < 40.0f;
                if (isFloor) {
                    /* Readable fill — window gradient carries Lebombo contrast. */
                    hem = 0.085f + 0.020f * fmaxf(0.0f, ny);
                    float wallProx = 1.0f;
                    if (cxw < 230.0f) wallProx = fminf(wallProx, (cxw - 150.0f) / 80.0f);
                    if (cxw > 1170.0f) wallProx = fminf(wallProx, (1250.0f - cxw) / 80.0f);
                    if (czw < -320.0f) wallProx = fminf(wallProx, (czw + 400.0f) / 80.0f);
                    if (czw > 320.0f) wallProx = fminf(wallProx, (400.0f - czw) / 80.0f);
                    if (wallProx < 0.0f) wallProx = 0.0f;
                    if (wallProx > 1.0f) wallProx = 1.0f;
                    hem *= 0.55f + 0.45f * wallProx;
                } else if (isFlatCeil) {
                    /* Bright cream plaster ceil — match real dawn interiors. */
                    hem = 0.72f + 0.04f * fmaxf(0.0f, -ny);
                    float wp = 1.0f;
                    if (cxw < 220.0f) wp = fminf(wp, (cxw - 140.0f) / 80.0f);
                    if (cxw > 1180.0f) wp = fminf(wp, (1260.0f - cxw) / 80.0f);
                    if (czw < -320.0f) wp = fminf(wp, (czw + 400.0f) / 80.0f);
                    if (czw > 320.0f) wp = fminf(wp, (400.0f - czw) / 80.0f);
                    if (wp < 0.55f) wp = 0.55f;
                    hem *= 0.86f + 0.14f * wp;
                } else {
                    /* Cream plaster — bright near windows, softer far side. */
                    hem = 0.62f + 0.04f * fmaxf(0.0f, ny)
                        + 0.02f * fabsf(nx) + 0.015f * fabsf(nz);
                    if (cxw > 1050.0f) hem += 0.14f;
                    if (cxw < 400.0f) hem *= 0.88f;
                    float edge = 1.0f;
                    if (cyw > 460.0f) edge = fminf(edge, (520.0f - cyw) / 60.0f);
                    if (edge < 0.62f) edge = 0.62f;
                    hem *= edge;
                    /* Match ceil hem exactly near top — kill hairline step. */
                    if (cyw < 280.0f) {
                        float t = (280.0f - cyw) / 160.0f;
                        if (t > 1.0f) t = 1.0f;
                        if (t < 0.0f) t = 0.0f;
                        hem = hem + (0.72f - hem) * (t * 1.00f);
                    }
                }
                /* Cool dawn shafts — wide bays centered z≈±145 (1.6..3.5 / 4.5..6.4). */
                float winFace = fmaxf(0.0f, -nx);
                float winDist = fmaxf(0.0f, 1.0f - fabsf(cxw - 1220.0f) / 980.0f);
                float tA = fmaxf(0.0f, 1.0f - fabsf(czw - 145.0f) / 320.0f);
                float tB = fmaxf(0.0f, 1.0f - fabsf(czw + 145.0f) / 320.0f);
                float bayA = tA * tA * (3.0f - 2.0f * tA);
                float bayB = tB * tB * (3.0f - 2.0f * tB);
                float winZ = fmaxf(bayA, bayB);
                /* Very soft bay blend — hard diagonals looked like broken walls. */
                winZ = 0.55f + 0.45f * winZ;
                float shaft = winFace * winDist * winZ;
                if (isFloor) {
                    /* Pools carry floor lighting — shaft only as gentle warm bias. */
                    float reach = fmaxf(0.0f, (cxw - 480.0f) / 720.0f);
                    reach = fminf(1.0f, reach);
                    reach = reach * reach * (3.0f - 2.0f * reach);
                    float baySoft = 0.55f + 0.45f * fmaxf(bayA, bayB);
                    shaft = reach * baySoft * 0.35f;
                }
                float poolR = 0.0f, poolG = 0.0f, poolB = 0.0f;
                /* Floor: average light at centroid + 3 verts → softer pools across tris. */
                int nSamp = isFloor ? 4 : 1;
                float sx[4] = { cxw, wx[0], wx[1], wx[2] };
                float sy[4] = { cyw, wy[0], wy[1], wy[2] };
                float sz[4] = { czw, wz[0], wz[1], wz[2] };
                for (int si = 0; si < nSamp; si++) {
                    size_t lightCursor = 0;
                    int li;
                    while ((li = NextLight(&scene->lights, scene->lightCount, &lightCursor,
                                           sx[si], sy[si], sz[si], 0.0f)) >= 0) {
                        const UIPointLight* L = ReadLight(&scene->lights, li);
                        if (!L->enabled) continue;
                        float ldx = L->x - sx[si], ldy = L->y - sy[si], ldz = L->z - sz[si];
                        float distanceSq = ldx * ldx + ldy * ldy + ldz * ldz;
                        if (distanceSq < 1e-8f || L->radius <= 0.0f || distanceSq >= L->radius * L->radius) continue;
                        float llen = sqrtf(distanceSq);
                        float t = 1.0f - llen / L->radius;
                        /* Double smoothstep → wide soft pools (Lebombo-like). */
                        float s1 = t * t * (3.0f - 2.0f * t);
                        float atten = s1 * s1;
                        float nd = 0.55f;
                        if (nlen > 1e-4f) {
                            ldx /= llen; ldy /= llen; ldz /= llen;
                            nd = fmaxf(0.22f, nx * ldx + ny * ldy + nz * ldz);
                        }
                        float contrib = atten * L->intensity * nd * 0.36f;
                        poolR += contrib * (L->color.r / 255.0f);
                        poolG += contrib * (L->color.g / 255.0f);
                        poolB += contrib * (L->color.b / 255.0f);
                    }
                }
                float invS = 1.0f / (float)nSamp;
                poolR *= invS; poolG *= invS; poolB *= invS;
                /* Cool window shaft + dim warm bounce (no electric practicals). */
                if (isFlatCeil && !isFloor) {
                    /* Flat plaster ceiling — ignore pools (kills fan tris). */
                    shadeR = fminf(0.92f, hem * 1.04f);
                    shadeG = fminf(0.90f, hem * 1.01f);
                    shadeB = fminf(0.86f, hem * 0.96f);
                } else if (!isFloor) {
                    /* Walls: tiny pool wash — large pools + AccumLight blew plaster white. */
                    float poolScale = 0.12f;
                    if (cxw > 1050.0f) poolScale = 0.08f;
                    float faceLift = shaft * 0.22f;
                    shadeR = fminf(0.94f, hem * 1.03f + poolR * poolScale + faceLift * 0.55f);
                    shadeG = fminf(0.92f, hem * 1.01f + poolG * poolScale + faceLift * 0.70f);
                    shadeB = fminf(0.96f, hem * 0.97f + poolB * (poolScale + 0.03f) + faceLift * 0.95f);
                } else {
                    float poolScale = 1.05f;
                    float shaftScale = 0.70f;
                    shadeR = fminf(1.28f, hem * 0.95f + poolR * poolScale + shaft * shaftScale * 0.72f);
                    shadeG = fminf(1.24f, hem * 0.92f + poolG * poolScale + shaft * shaftScale * 0.90f);
                    shadeB = fminf(1.30f, hem * 0.88f + poolB * (poolScale + 0.05f) + shaft * shaftScale * 1.15f);
                }
                vShadeR[0] = vShadeR[1] = vShadeR[2] = shadeR;
                vShadeG[0] = vShadeG[1] = vShadeG[2] = shadeG;
                vShadeB[0] = vShadeB[1] = vShadeB[2] = shadeB;
                /* Per-vertex wall shade — large wall quads need Y-blend at ceil seam. */
                if (isFlatWall && !isFloor) {
                    useVertShade = 1;
                    for (int vi = 0; vi < 3; vi++) {
                        float py = wy[vi];
                        float px = wx[vi];
                        float hemV = 0.62f + 0.02f * fabsf(nx) + 0.015f * fabsf(nz);
                        if (px > 1050.0f) hemV += 0.14f;
                        if (px < 400.0f) hemV *= 0.88f;
                        float edge = 1.0f;
                        if (py > 450.0f) edge = fminf(edge, (520.0f - py) / 70.0f);
                        if (edge < 0.55f) edge = 0.55f;
                        hemV *= edge;
                        if (py < 240.0f) {
                            float t = (240.0f - py) / 120.0f;
                            if (t > 1.0f) t = 1.0f;
                            if (t < 0.0f) t = 0.0f;
                            hemV = hemV + (0.72f - hemV) * (t * 0.95f);
                        }
                        /* Cool lift near +X windows — soft dawn wall wash. */
                        float winLift = 0.0f;
                        if (px > 850.0f) {
                            winLift = fminf(0.18f, (px - 850.0f) / 2200.0f);
                        }
                        float sr = fminf(0.96f, hemV * 1.03f + winLift * 0.75f);
                        float sg = fminf(0.94f, hemV * 1.01f + winLift * 0.90f);
                        float sb = fminf(0.98f, hemV * 0.97f + winLift * 1.15f);
                        vShadeR[vi] = sr; vShadeG[vi] = sg; vShadeB[vi] = sb;
                    }
                    shadeR = (vShadeR[0] + vShadeR[1] + vShadeR[2]) * (1.0f / 3.0f);
                    shadeG = (vShadeG[0] + vShadeG[1] + vShadeG[2]) * (1.0f / 3.0f);
                    shadeB = (vShadeB[0] + vShadeB[1] + vShadeB[2]) * (1.0f / 3.0f);
                }
                /* Analytic per-vertex floor shade — continuous soft dawn pools, no light facets. */
                if (isFloor) {
                    useVertShade = 1;
                    for (int vi = 0; vi < 3; vi++) {
                        float px = wx[vi], pz = wz[vi];
                        /* Wide analytic dawn — keep spatial freq << floor texel size. */
                        /* Smooth X-gradient dawn only — no localized pools (those
                           painted triangle edges onto the wood). */
                        /* Far side darker, window side hotter — Lebombo contrast. */
                        float hemV = 0.10f;
                        float wp = 1.0f;
                        if (px < 320.0f) wp = fminf(wp, (px - 140.0f) / 180.0f);
                        if (px > 1100.0f) wp = fminf(wp, (1260.0f - px) / 160.0f);
                        if (pz < -260.0f) wp = fminf(wp, (pz + 410.0f) / 150.0f);
                        if (pz > 260.0f) wp = fminf(wp, (410.0f - pz) / 150.0f);
                        if (wp < 0.0f) wp = 0.0f;
                        if (wp > 1.0f) wp = 1.0f;
                        hemV *= 0.40f + 0.60f * wp;
                        float reach = fmaxf(0.0f, fminf(1.0f, (px - 100.0f) / 1050.0f));
                        reach = reach * reach * (3.0f - 2.0f * reach);
                        float bay = 0.30f + 0.70f * fmaxf(
                            fmaxf(0.0f, 1.0f - fabsf(pz - 145.0f) / 340.0f),
                            fmaxf(0.0f, 1.0f - fabsf(pz + 145.0f) / 340.0f));
                        float lit = hemV + reach * 1.70f * bay;
                        vShadeR[vi] = fminf(1.50f, lit * 1.16f);
                        vShadeG[vi] = fminf(1.42f, lit * 1.09f);
                        vShadeB[vi] = fminf(1.30f, lit * 1.00f);
                    }
                    shadeR = (vShadeR[0] + vShadeR[1] + vShadeR[2]) * (1.0f / 3.0f);
                    shadeG = (vShadeG[0] + vShadeG[1] + vShadeG[2]) * (1.0f / 3.0f);
                    shadeB = (vShadeB[0] + vShadeB[1] + vShadeB[2]) * (1.0f / 3.0f);
                }
            } else if (nlen > 1e-4f && scene->lightCount > 0) {
                float cxw = (wx[0] + wx[1] + wx[2]) * (1.0f / 3.0f);
                float cyw = (wy[0] + wy[1] + wy[2]) * (1.0f / 3.0f);
                float cz = (wz[0] + wz[1] + wz[2]) * (1.0f / 3.0f);
                float vdx = cam->x - cxw, vdy = cam->y - cyw, vdz = cam->z - cz;
                float vlen = sqrtf(vdx * vdx + vdy * vdy + vdz * vdz);
                if (vlen > 1e-4f) { vdx /= vlen; vdy /= vlen; vdz /= vlen; }
                float shininess = 8.0f + (1.0f - rough) * (1.0f - rough) * 180.0f;
                /* Specular off in FPS — view-dependent shine made albedo swim on turn
                   (Godot albedo stays fixed while looking; we match that). */
                float specStrength = 0.0f;
                if (!scene->fps.enabled) {
                    specStrength = (1.0f - rough) * (0.04f + 0.35f * m->metallic);
                }
                /* Power-out fill: enough bounce so Kenney furniture reads in shadow. */
                float ambient = (scene->fps.enabled ? 0.34f : 0.08f) * aoMap;
                float diffAcc = 0.0f, specAcc = 0.0f;
                float lrAcc = 0.0f, lgAcc = 0.0f, lbAcc = 0.0f;
                /* One pass over the spatial candidates. No ranking or second distance test. */
                size_t lightCursor = 0;
                int li;
                while ((li = NextLight(&scene->lights, scene->lightCount, &lightCursor,
                                       cxw, cyw, cz, 0.0f)) >= 0) {
                    const UIPointLight* L = ReadLight(&scene->lights, li);
                    if (!L->enabled) continue;
                    float ldx = L->x - cxw, ldy = L->y - cyw, ldz = L->z - cz;
                    float distanceSq = ldx * ldx + ldy * ldy + ldz * ldz;
                    if (distanceSq < 1e-8f || L->radius <= 0.0f || distanceSq >= L->radius * L->radius) continue;
                    float llen = sqrtf(distanceSq);
                    float invLen = 1.0f / llen;
                    ldx *= invLen; ldy *= invLen; ldz *= invLen;
                    float ndotl = nx * ldx + ny * ldy + nz * ldz;
                    if (ndotl < 0.0f) ndotl = -ndotl;
                    float atten = 1.0f - llen / L->radius;
                    atten *= atten;
                    float inten = atten * L->intensity;
                    diffAcc += ndotl * inten;
                    if (specStrength > 0.0f && inten != 0.0f) {
                        float hx = ldx + vdx, hy = ldy + vdy, hz = ldz + vdz;
                        float hlen = sqrtf(hx * hx + hy * hy + hz * hz);
                        if (hlen > 1e-4f) {
                            hx /= hlen; hy /= hlen; hz /= hlen;
                            float ndoth = nx * hx + ny * hy + nz * hz;
                            if (ndoth < 0.0f) ndoth = 0.0f;
                            specAcc += powf(ndoth, shininess) * inten * specStrength;
                        }
                    }
                    float lcr = L->color.r / 255.0f;
                    float lcg = L->color.g / 255.0f;
                    float lcb = L->color.b / 255.0f;
                    lrAcc += lcr * inten;
                    lgAcc += lcg * inten;
                    lbAcc += lcb * inten;
                }
                if (diffAcc > 1.8f) diffAcc = 1.8f;
                if (specAcc > 1.2f) specAcc = 1.2f;
                float lightTint = (lrAcc + lgAcc + lbAcc) * (1.0f / 3.0f);
                if (lightTint < 0.15f) lightTint = 0.15f;
                /* Extra window shaft on furniture facing the openings (+X). */
                float propShaft = fmaxf(0.0f, -nx) * fmaxf(0.0f, (cxw - 650.0f) / 600.0f);
                /* Soft positional wash near window wall even on backfaces. */
                float nearWin = fmaxf(0.0f, fminf(1.0f, (cxw - 780.0f) / 420.0f));
                float winWash = nearWin * 0.22f;
                shadeR = ambient + diffAcc * 0.62f * (lrAcc / lightTint) + specAcc
                    + propShaft * 0.38f + winWash * 0.85f;
                shadeG = ambient + diffAcc * 0.62f * (lgAcc / lightTint) + specAcc
                    + propShaft * 0.46f + winWash * 0.95f;
                shadeB = ambient + diffAcc * 0.62f * (lbAcc / lightTint) + specAcc
                    + propShaft * 0.55f + winWash * 1.10f;
                /* No view-depth shading — Godot albedo stays fixed while looking around. */
                if (scene->fps.enabled) {
                    float fy = (wy[0] + wy[1] + wy[2]) * (1.0f / 3.0f);
                    float floorProx = scene->fps.floorY - fy;
                    if (floorProx > -8.0f && floorProx < 70.0f) {
                        float ao = floorProx / 70.0f;
                        if (ao < 0.0f) ao = 0.0f;
                        if (ao > 1.0f) ao = 1.0f;
                        float contact = 0.72f + 0.28f * ao;
                        shadeR *= contact; shadeG *= contact; shadeB *= contact;
                    }
                }
                shadeR *= aoMap; shadeG *= aoMap; shadeB *= aoMap;
            }
            float outR = fminf(1.0f, fr * shadeR);
            float outG = fminf(1.0f, fg * shadeG);
            float outB = fminf(1.0f, fb * shadeB);
            /* Bump constant (not distance-gated) — gating made materials pop on turn. */
            float bumpScale = 0.0f;
            if (!isFlatWall && !isFlatCeil && m->normalSurf) {
                bumpScale = 0.10f;
            }
            float depthBias = 0.0f;
            if (!materialPipeline && isFlatCeil && scene->fps.enabled) {
                float cyw = (wy[0] + wy[1] + wy[2]) * (1.0f / 3.0f);
                if (fabsf(cyw - scene->fps.floorY) < 40.0f)
                    depthBias = 0.015f; /* floors lose edge vs wall bottoms */
            }

            for (int fi = 0; fi < nFan; fi++) {
                NearClipV fv[3] = { clipped[0], clipped[fi + 1], clipped[fi + 2] };
                SDL_FPoint pts[3];
                float vzDepth[3];
                int skip = 0;
                for (int v = 0; v < 3; v++) {
                    if (scene->mode == UI_GFX_MODE_3D_AUX) {
                        /* True view distance (−viewZ). Near clip already enforced. */
                        float z = -fv[v].z;
                        if (z < nearClip * 0.99f) { skip = 1; break; }
                        vzDepth[v] = z;
                        float persp = (focal * zoom) / z;
                        pts[v].x = originX + fv[v].x * persp + screenCX;
                        /* Screen Y grows down; view Y grows up — match OrthoView
                           (`cyScreen - point.y * scale`) or the whole 3D_AUX /
                           SubViewport path draws upside-down. */
                        pts[v].y = originY + screenCY - fv[v].y * persp;
                    } else {
                        vzDepth[v] = 1e6f;
                        pts[v].x = originX + fv[v].x * zoom + screenCX;
                        pts[v].y = originY + fv[v].y * zoom
                            + fv[v].z * parallax * zoom + screenCY;
                    }
                }
                if (skip) continue;
                float ax2 = pts[1].x - pts[0].x;
                float ay2 = pts[1].y - pts[0].y;
                float bx2 = pts[2].x - pts[0].x;
                float by2 = pts[2].y - pts[0].y;
                float area2 = ax2 * by2 - ay2 * bx2;
                if (!isfinite(area2) || fabsf(area2) < 0.01f) continue;
                if (depthMode && scene->depthBuf && scene->colorBuf) {
                    if (tryGpuFill && gpuVertCount + 3 <= GPU_VERT_MAX) {
                        float zbias0 = vzDepth[0], zbias1 = vzDepth[1], zbias2 = vzDepth[2];
                        if (depthBias != 0.0f) {
                            float bm = 1.0f + depthBias;
                            zbias0 *= bm; zbias1 *= bm; zbias2 *= bm;
                        }
                        int* atlasSlot = &textureSlots[order[ki].mesh];
                        if (*atlasSlot < 0) {
                            if (m->albedoSurf) {
                                *atlasSlot = UIGpuMesh_AtlasAcquire(gpuPass, m->albedoSurf);
                                /* AtlasCpu holds the pixels — free decoded surface. */
                                if (*atlasSlot > 0 && m->albedoPath) {
                                    SDL_DestroySurface(m->albedoSurf);
                                    m->albedoSurf = NULL;
                                }
                            } else if (m->albedoPath) {
                                *atlasSlot = UIGpuMesh_AtlasFind(gpuPass, m->albedoPath);
                                if (*atlasSlot < 0) *atlasSlot = 0;
                            } else {
                                *atlasSlot = 0;
                            }
                        }
                        int* normalSlot = &normalSlots[order[ki].mesh];
                        if (materialPipeline && *normalSlot < 0) {
                            if (m->normalSurf) {
                                *normalSlot = UIGpuMesh_AtlasAcquire(gpuPass, m->normalSurf);
                                if (*normalSlot > 0 && m->normalPath) {
                                    SDL_DestroySurface(m->normalSurf);
                                    m->normalSurf = NULL;
                                }
                            } else if (m->normalPath) {
                                *normalSlot = UIGpuMesh_AtlasFind(gpuPass, m->normalPath);
                                if (*normalSlot < 0) *normalSlot = 0;
                            } else {
                                *normalSlot = 0;
                            }
                        }
                        /* With albedo, keep vertex tint near-white so photo grain
                           reads (mesh color was double-painting over the atlas). */
                        float tr = fr, tg = fg, tb = fb;
                        if (*atlasSlot > 0 || m->albedoPath) {
                            /* Atlas carries albedo; mesh color grades warmth lightly. */
                            tr = 0.44f + fr * 0.56f;
                            tg = 0.44f + fg * 0.56f;
                            tb = 0.44f + fb * 0.56f;
                        }
                        const UIMeshDetail* meshDetail = &SCENE_DETAIL(scene, order[ki].mesh);
                        const int vehicle = materialPipeline && meshDetail->surface == UI_MESH_SURFACE_VEHICLE;
                        const bool flatReceiver = virtualShadows && !(vehicle && meshDetail->normals);
                        /* Orient two-sided flat receivers toward the viewer. */
                        const float faceSide = flatReceiver && nx * (cam->x - wx[0]) + ny * (cam->y - wy[0])
                                             + nz * (cam->z - wz[0]) < 0.f ? -1.f : 1.f;
                        if (vehicle) {
                            // A curved car panel can alternate between the CPU wall
                            // and prop heuristics. The full material lights it per pixel.
                            tr = m->color.r / 255.0f;
                            tg = m->color.g / 255.0f;
                            tb = m->color.b / 255.0f;
                        }
                        for (int v = 0; v < 3; v++) {
                            float* d = gpuVerts + (gpuVertCount + v) * stride;
                            d[0] = pts[v].x - originX;
                            d[1] = pts[v].y - originY;
                            d[2] = (v == 0) ? zbias0 : (v == 1) ? zbias1 : zbias2;
                            float sr = shadeR, sg = shadeG, sb = shadeB;
                            // A clipped fan vertex can be an intersection or a different original corner.
                            if (useVertShade) {
                                const float* weights = fv[v].shadeWeights;
                                sr = weights[0] * vShadeR[0] + weights[1] * vShadeR[1] + weights[2] * vShadeR[2];
                                sg = weights[0] * vShadeG[0] + weights[1] * vShadeG[1] + weights[2] * vShadeG[2];
                                sb = weights[0] * vShadeB[0] + weights[1] * vShadeB[1] + weights[2] * vShadeB[2];
                            }
                            if (vehicle) {
                                sr = sg = sb = 0.88f;
                            } else if (materialPipeline && meshDetail->surface == UI_MESH_SURFACE_TURF) {
                                sr = sg = sb = 0.89f;
                            } else if (fv[v].smoothLight > 0.0f) {
                                // Smooth character normals preserve folds without
                                // inheriting the per-triangle lighting of room props.
                                sr = sg = sb = fv[v].smoothLight;
                            }
                            d[3] = fminf(1.0f, tr * sr * 0.95f);
                            d[4] = fminf(1.0f, tg * sg * 0.95f);
                            d[5] = fminf(1.0f, tb * sb * 0.95f);
                            if (materialPipeline) {
                                d[6] = fv[v].u;
                                d[7] = fv[v].v;
                                UIGpuMesh_AtlasTile(gpuPass, *atlasSlot, d + 8);
                                if (meshDetail->alphaCutout) d[10] = -d[10];
                                if (meshDetail->surface == UI_MESH_SURFACE_VEHICLE) d[11] = -d[11];
                                if (*normalSlot) UIGpuMesh_AtlasTile(gpuPass, *normalSlot, d + 12);
                                else memset(d + 12, 0, 4 * sizeof(float));
                                if (meshDetail->surface == UI_MESH_SURFACE_TURF) d[15] = -d[15];
                                memcpy(d + 16, fv[v].world, sizeof(fv[v].world));
                                memcpy(d + 19, fv[v].prevClip, sizeof(fv[v].prevClip));
                                if (flatReceiver) {
                                    d[22] = nx * faceSide;
                                    d[23] = ny * faceSide;
                                    d[24] = nz * faceSide;
                                } else {
                                    memcpy(d + 22, fv[v].smoothNormal, sizeof(fv[v].smoothNormal));
                                }
                                /* UV2: prefer offline unwrap; else packed chart. */
                                {
                                    int useLm = 0;
                                    if (m->lightmapUvs && m->vertexCount > 0) {
                                        int best = 0;
                                        float bestW = fv[v].shadeWeights[0];
                                        for (int wi = 1; wi < 3; ++wi) {
                                            if (fv[v].shadeWeights[wi] > bestW) {
                                                bestW = fv[v].shadeWeights[wi];
                                                best = wi;
                                            }
                                        }
                                        uint32_t srcIdx = (best == 0) ? i0 : (best == 1) ? i1 : i2;
                                        if (srcIdx < (uint32_t)m->vertexCount) {
                                            d[25] = m->lightmapUvs[srcIdx * 2];
                                            d[26] = m->lightmapUvs[srcIdx * 2 + 1];
                                            useLm = 1;
                                        }
                                    }
                                    if (!useLm) {
                                        float u0, v0, u1, v1;
                                        UIGpuGI_LightmapAllocChart(order[ki].mesh, &u0, &v0, &u1, &v1);
                                        const float uLoc = fv[v].u - floorf(fv[v].u);
                                        const float vLoc = fv[v].v - floorf(fv[v].v);
                                        d[25] = u0 + (u1 - u0) * uLoc;
                                        d[26] = v0 + (v1 - v0) * vLoc;
                                    }
                                    d[27] = m->metallic;
                                    d[28] = m->roughness > 0.01f ? m->roughness : rough;
                                    /* Negative material roughness stores alpha in
                                       its integer part; normal values remain ABI
                                       compatible with existing mesh shaders. */
                                    if (isAlpha) d[28] = -(1.0f + roundf(SDL_clamp(faceA, 0.f, 1.f) * 255.f) + SDL_clamp(d[28], 0.f, 1.f) * 0.5f);
                                }
                            } else {
                                UIGpuMesh_AtlasMapUV(gpuPass, *atlasSlot, fv[v].u, fv[v].v, &d[6], &d[7]);
                                if (isAlpha) d[7] = -(1.0f + roundf(SDL_clamp(faceA, 0.f, 1.f) * 255.f) + d[7] * 0.5f);
                            }
                        }
                        gpuVertCount += 3;
                        if (!isAlpha) gpuOpaqueCount = gpuVertCount;
                        if (materialPipeline) {
                            float u2[3], v2[3];
                            uint32_t corners[3] = { i0, i1, i2 };
                            int haveLm = m->lightmapUvs != NULL;
                            if (haveLm) {
                                for (int v = 0; v < 3; ++v) {
                                    uint32_t si = corners[v];
                                    if (si >= (uint32_t)m->vertexCount) { haveLm = 0; break; }
                                    u2[v] = m->lightmapUvs[si * 2];
                                    v2[v] = m->lightmapUvs[si * 2 + 1];
                                }
                            }
                            if (!haveLm) {
                                float u0, v0, u1, v1;
                                UIGpuGI_LightmapAllocChart(order[ki].mesh, &u0, &v0, &u1, &v1);
                                for (int v = 0; v < 3; ++v) {
                                    float uLoc = fv[v].u - floorf(fv[v].u);
                                    float vLoc = fv[v].v - floorf(fv[v].v);
                                    u2[v] = u0 + (u1 - u0) * uLoc;
                                    v2[v] = v0 + (v1 - v0) * vLoc;
                                }
                            }
                            if (doGiStamp) {
                                UIGpuGI_LightmapStampTri(
                                    u2[0], v2[0], u2[1], v2[1], u2[2], v2[2],
                                    fminf(1.f, tr * shadeR), fminf(1.f, tg * shadeG), fminf(1.f, tb * shadeB));
                                float cxw = (fv[0].world[0] + fv[1].world[0] + fv[2].world[0]) * (1.f / 3.f);
                                float cyw = (fv[0].world[1] + fv[1].world[1] + fv[2].world[1]) * (1.f / 3.f);
                                float czw = (fv[0].world[2] + fv[1].world[2] + fv[2].world[2]) * (1.f / 3.f);
                                UIGpuGI_VoxelStamp(cxw, cyw, czw,
                                    fminf(1.f, tr * shadeR * 0.5f),
                                    fminf(1.f, tg * shadeG * 0.5f),
                                    fminf(1.f, tb * shadeB * 0.5f), 12.f);
                                (void)cxw; (void)cyw; (void)czw;
                            }
                            /* Shadows: GPU depth pass via BakeShadows — no CPU stamp. */
                        }
                    } else {
                        /* Soft keeps albedo (GPU path already vertex-samples). */
                        SDL_Surface* softAlb = m->albedoSurf;
                        RasterZTestTri(scene->depthBuf, scene->colorBuf,
                                       scene->depthW, scene->depthH,
                                       pts[0].x - originX, pts[0].y - originY, vzDepth[0],
                                       pts[1].x - originX, pts[1].y - originY, vzDepth[1],
                                       pts[2].x - originX, pts[2].y - originY, vzDepth[2],
                                       fv[0].u, fv[0].v, fv[1].u, fv[1].v, fv[2].u, fv[2].v,
                                       outR, outG, outB, fa,
                                       softAlb, m->normalSurf, bumpScale,
                                       !isAlpha, isAlpha, depthBias,
                                       SCENE_DETAIL(scene, order[ki].mesh).alphaCutout);
                    }
                } else {
                    /* Soft 25D path: D3D11/12 often drops NULL-texture
                       RenderGeometry — bind a 1×1 white tex so vertex color shows.
                       Never DestroyTexture after the renderer dies (UAF); just
                       drop the stale pointer and recreate for the new renderer.
                       TrimCaches calls UIScene3D_ClearProcessCaches first. */
                    if (!g_softWhite || g_softWhiteR != renderer) {
                        /* Old renderer already gone — null only (no Destroy). */
                        g_softWhite = NULL;
                        g_softWhiteR = NULL;
                        g_softWhite = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                                      SDL_TEXTUREACCESS_STATIC, 1, 1);
                        if (g_softWhite) {
                            const Uint32 px = 0xFFFFFFFFu;
                            SDL_UpdateTexture(g_softWhite, NULL, &px, 4);
                            SDL_SetTextureBlendMode(g_softWhite, SDL_BLENDMODE_BLEND);
                            g_softWhiteR = renderer;
                        }
                    }
                    SDL_Texture* tex = m->albedo ? m->albedo : g_softWhite;
                    SDL_FColor face = { outR, outG, outB, fa };
                    SDL_Vertex gv[3];
                    for (int v = 0; v < 3; v++) {
                        gv[v].position = pts[v];
                        gv[v].color = face;
                        gv[v].tex_coord.x = fv[v].u;
                        gv[v].tex_coord.y = fv[v].v;
                    }
                    if (tex) {
                        SDL_SetTextureColorMod(tex, 255, 255, 255);
                        SDL_SetTextureAlphaMod(tex, 255);
                        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                        SDL_RenderGeometry(renderer, tex, gv, 3, NULL, 0);
                    }
                }
            }
    }
    int gpuFilled = 0;
    scene->previousMaterialFrame = 0;
    if (tryGpuFill && gpuVertCount >= 3 && scene->colorBuf) {
        if (materialPipeline) {
            UIGpuGI* giState = UIGpuGI_State();
            if (giState && giState->lightmapDirty) {
                static int lmSaveCooldown;
                UIGpuGI_LightmapDenoise();
                if (++lmSaveCooldown >= 120) {
                    UIGpuGI_LightmapSave("mocida_lightmap.mclm");
                    lmSaveCooldown = 0;
                }
            }
            UIGpuGI_LightmapUpload(gpuPass);
            UIGpuGI_VoxelUpload(gpuPass);
            UIGpuGI_ProbeUpload(gpuPass);
            UIGpuGI_ShadowUpload(gpuPass);
        }
        const char* motionDebug = SDL_getenv("MOCIDA_MOTION_DEBUG");
        const float frame[12] = {cam->x, cam->y, cam->z,
            scene->lightCount > 0 ? scene->lights.first[0].intensity : 0.0f,
            (float)fpsMode, motionDebug && motionDebug[0] == '1' ? 1.0f : 0.0f,
            scene->daylightHour, scene->lightCount > 1 ? scene->lights.first[1].intensity : 0.0f,
            scene->lightCount > 5 && scene->lights.first[5].enabled ? scene->lights.first[5].intensity : 0.0f,
            scene->lightCount > 6 && scene->lights.first[6].enabled ? scene->lights.first[6].intensity : 0.0f,
            0.0f, 0.0f};
        UIGpuMesh_WaterStep(fpsMode ? scene : NULL, scene->fps.stepPulse, scene->fps.grounded,
            cam->x, cam->z, scene->fps.floorY, (float)SDL_GetTicks() * .001f);
        const UIGpuShadowScene shadows = {
            scene, ShadowMeshAt, currentPose, scene->meshCount,
            { cy, sy, cp, sp, focal * zoom * 2.f / bufW, focal * zoom * 2.f / bufH }
        };
        int gpuOk = UIGpuMesh_RasterScene(
            gpuPass, scene->colorBuf, scene->depthW, scene->depthH,
            gpuVerts, gpuVertCount, gpuOpaqueCount, 2000.0f, frame, &shadows);
        gpuFilled = gpuOk ? 1 : 0;
        if (gpuOk && materialPipeline) {
            scene->previousMaterialFrame = 1;
            scene->previousCamera = *cam;
            scene->previousProjectionX = focal * zoom * 2.0f / bufW;
            scene->previousProjectionY = focal * zoom * 2.0f / bufH;
            scene->previousW = scene->depthW;
            scene->previousH = scene->depthH;
            for (int i = 0; i < scene->meshCount; ++i) {
                SCENE_HISTORY(scene, i) = currentPose[i];
            }
        }
        static int gpuResultLogged = 0;
        if (!gpuResultLogged) {
            UI_INFO(UI_CAT_RENDER, "GPU fill verts=%d ok=%d %dx%d",
                    gpuVertCount, gpuOk, scene->depthW, scene->depthH);
            gpuResultLogged = 1;
        }
    }
    if (depthMode && scene->colorTex && scene->colorBuf) {
        if (tryGpuFill && !gpuFilled) {
            /* GPU miss this frame — solid clear (soft already skipped). */
            const uint32_t clearPx = PackRGBA8(0.604f, 0.584f, 0.549f, 1.0f);
            const int n = scene->depthW * scene->depthH;
            for (int i = 0; i < n; i++) scene->colorBuf[i] = clearPx;
        }
        const uint32_t* upload = scene->colorBuf;
        /* Opt-in edge AA — full-frame ColorEdgeAA costs ~2ms at 1280². */
        const char* softAa = SDL_getenv("MOCIDA_SOFT_AA");
        if ((!tryGpuFill || (softAa && softAa[0] == '1')) && scene->colorScratch) {
            if (tryGpuFill) {
                ColorEdgeAA(scene->colorBuf, scene->colorScratch,
                            scene->depthW, scene->depthH);
            } else if (scene->depthBuf) {
                SoftEdgeAA(scene->colorBuf, scene->colorScratch,
                           scene->depthBuf, scene->depthW, scene->depthH);
            }
            upload = scene->colorScratch;
        }
        SDL_UpdateTexture(scene->colorTex, NULL, upload,
                          scene->depthW * (int)sizeof(uint32_t));
        SDL_FRect dst = { originX, originY, scene->width, scene->height };
        SDL_RenderTexture(renderer, scene->colorTex, NULL, &dst);
    }
    if (depthMode) {
        static int softFrames = 0;
        static double softMsAcc = 0.0, softMsMax = 0.0;
        Uint64 softT1 = SDL_GetPerformanceCounter();
        Uint64 freq = SDL_GetPerformanceFrequency();
        double ms = (freq > 0)
            ? ((double)(softT1 - softT0) * 1000.0 / (double)freq) : 0.0;
        softMsAcc += ms;
        if (ms > softMsMax) softMsMax = ms;
        softFrames++;
        if (softFrames >= 90) {
            UI_INFO(UI_CAT_RENDER, "%s avg=%.1fms max=%.1fms (%dx%d) budget165=%.1f",
                    tryGpuFill ? "gpu3d" : "soft3d",
                    softMsAcc / (double)softFrames, softMsMax,
                    scene->depthW, scene->depthH, 1000.0 / 165.0);
            softFrames = 0; softMsAcc = 0.0; softMsMax = 0.0;
        }
    }
}

/**
 * Full-scene mesh triangle batch from the active Scene3D camera into `verts`.
 * Same projection as Play — not AABB quads. Returns vertex count.
 */
static int UIScene3D_CollectFullMeshVerts(UIScene3D* scene, float* verts, int maxVerts,
                                          int stride, int materialPipeline) {
    if (!scene || !verts || maxVerts < 3 || stride < UI_GPU_LEGACY_VERTEX_FLOATS) return 0;
    const OrthoView view = BuildOrthoView(scene);
    const UICamera3D* cam = &scene->camera;
    int vertCount = 0;
    const float yawR = cam->yaw * 0.01745329252f;
    const float cy = cosf(yawR), sy = sinf(yawR);
    const float lightDirection[3] = {
        0.32f * cy - 0.41f * sy, 0.85f, 0.32f * sy + 0.41f * cy
    };
    for (int mi = 0; mi < scene->meshCount; ++mi) {
        UIMesh3D* m = &SCENE_MESH(scene, mi);
        if (!m->positions || m->vertexCount < 3) continue;
        const int triCount = m->indices ? (m->indexCount / 3) : (m->vertexCount / 3);
        if (triCount < 1) continue;
        /* Godot-level: every triangle — no LOD/step on dense meshes. */
        float cr = m->color.r / 255.f, cg = m->color.g / 255.f, cb = m->color.b / 255.f;
        float chartU0, chartV0, chartU1, chartV1;
        UIGpuGI_LightmapAllocChart(mi, &chartU0, &chartV0, &chartU1, &chartV1);
        const float chartScaleU = chartU1 - chartU0;
        const float chartScaleV = chartV1 - chartV0;
        for (int t = 0; t < triCount; ++t) {
            if (vertCount + 3 > maxVerts) goto done;
            uint32_t idx[3];
            if (!MeshTriangle(m, t, idx)) continue;
            float wx[3], wy[3], wz[3], uu[3], vv[3], nx[3], ny[3], nz[3];
            OrthoPoint proj[3];
            int culled = 0;
            for (int v = 0; v < 3; ++v) {
                const float* p = &m->positions[(size_t)idx[v] * 3];
                MeshPointWorld(m, p[0] * m->scale, p[1] * m->scale, p[2] * m->scale,
                               &wx[v], &wy[v], &wz[v]);
                proj[v] = ProjectOrtho(&view, cam, wx[v], wy[v], wz[v]);
                if (proj[v].depth <= 0.01f) culled = 1;
                if (m->uvs) {
                    uu[v] = m->uvs[(size_t)idx[v] * 2];
                    vv[v] = m->uvs[(size_t)idx[v] * 2 + 1];
                } else {
                    uu[v] = (v == 1) ? 1.f : 0.f;
                    vv[v] = (v == 2) ? 1.f : 0.f;
                }
                if (m->normals) {
                    const float* n = &m->normals[(size_t)idx[v] * 3];
                    nx[v] = n[0]; ny[v] = n[1]; nz[v] = n[2];
                } else {
                    nx[v] = 0.f; ny[v] = 1.f; nz[v] = 0.f;
                }
            }
            if (culled) continue;
            /* Backface vs camera forward (cheap). */
            float e1x = wx[1] - wx[0], e1y = wy[1] - wy[0], e1z = wz[1] - wz[0];
            float e2x = wx[2] - wx[0], e2y = wy[2] - wy[0], e2z = wz[2] - wz[0];
            float fnx = e1y * e2z - e1z * e2y;
            float fny = e1z * e2x - e1x * e2z;
            float fnz = e1x * e2y - e1y * e2x;
            float toCamX = cam->x - wx[0], toCamY = cam->y - wy[0], toCamZ = cam->z - wz[0];
            if (fnx * toCamX + fny * toCamY + fnz * toCamZ < 0.f) continue;
            float ndot = fnx * lightDirection[0] + fny * lightDirection[1] + fnz * lightDirection[2];
            float shade = 0.45f + 0.55f * fmaxf(0.f, ndot / (sqrtf(fnx * fnx + fny * fny + fnz * fnz) + 1e-4f));
            for (int v = 0; v < 3; ++v) {
                float* d = verts + (vertCount + v) * stride;
                memset(d, 0, (size_t)stride * sizeof(float));
                /* Pixel coords — RasterScreenTris converts to NDC. */
                d[0] = proj[v].screen.x;
                d[1] = proj[v].screen.y;
                d[2] = proj[v].depth;
                d[3] = fminf(1.f, cr * shade); d[4] = fminf(1.f, cg * shade); d[5] = fminf(1.f, cb * shade);
                d[6] = uu[v]; d[7] = vv[v];
                if (materialPipeline && stride >= UI_GPU_MATERIAL_VERTEX_FLOATS) {
                    d[8] = 0.f; d[9] = 0.f; d[10] = 1.f; d[11] = 1.f; /* full-atlas albedo tile */
                    d[16] = wx[v]; d[17] = wy[v]; d[18] = wz[v];
                    d[19] = d[0]; d[20] = d[1]; d[21] = 1.f; /* prev ≈ current (static probe) */
                    d[22] = nx[v]; d[23] = ny[v]; d[24] = nz[v];
                    if (m->lightmapUvs && idx[v] < (uint32_t)m->vertexCount) {
                        d[25] = m->lightmapUvs[idx[v] * 2];
                        d[26] = m->lightmapUvs[idx[v] * 2 + 1];
                    } else {
                        float uLoc = uu[v] - floorf(uu[v]);
                        float vLoc = vv[v] - floorf(vv[v]);
                        d[25] = chartU0 + uLoc * chartScaleU;
                        d[26] = chartV0 + vLoc * chartScaleV;
                    }
                    d[27] = m->metallic;
                    d[28] = m->roughness > 0.01f ? m->roughness : 0.55f;
                }
            }
            vertCount += 3;
        }
    }
done:
    return vertCount;
}

int UIScene3D_FillSubViewportCamera(UIScene3D* scene, const char* id, int w, int h,
                                    float camX, float camY, float camZ,
                                    float yawDeg, float pitchDeg, float zoom) {
    if (!scene || !id || !id[0] || w < 2 || h < 2) return 0;
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    if (!UIGpuMesh_IsReady(pass)) return 0;
    UIGpuRT* rt = UIGpuRT_Acquire(id, w, h);
    if (!rt || !UIGpuRT_Pixels(rt)) return 0;

    UICamera3D savedCam = scene->camera;
    float savedW = scene->width, savedH = scene->height;
    float savedOX = scene->originX, savedOY = scene->originY;
    scene->camera.x = camX;
    scene->camera.y = camY;
    scene->camera.z = camZ;
    scene->camera.yaw = yawDeg;
    scene->camera.pitch = pitchDeg;
    if (zoom > 0.01f) scene->camera.zoom = zoom;
    scene->width = (float)w;
    scene->height = (float)h;
    scene->originX = 0.f;
    scene->originY = 0.f;

    enum { SUB_MAX_VERTS = 1500000 }; /* full meshes, no LOD step */
    static float* verts = NULL;
    static int vertsCap = 0;
    const int materialPipeline = UIGpuMesh_UsesMaterialPipeline(pass);
    const int stride = materialPipeline ? UI_GPU_MATERIAL_VERTEX_FLOATS : UI_GPU_LEGACY_VERTEX_FLOATS;
    if (!verts || vertsCap < SUB_MAX_VERTS * stride) {
        free(verts);
        vertsCap = SUB_MAX_VERTS * stride;
        verts = (float*)malloc((size_t)vertsCap * sizeof(float));
        if (!verts) { vertsCap = 0; scene->camera = savedCam; return 0; }
    }
    int vertCount = UIScene3D_CollectFullMeshVerts(scene, verts, SUB_MAX_VERTS, stride, materialPipeline);
    scene->camera = savedCam;
    scene->width = savedW; scene->height = savedH;
    scene->originX = savedOX; scene->originY = savedOY;
    if (vertCount < 3) return 0;
    float frame[12] = {camX, camY, camZ, 1.f, 0, 0, 12.f, 0, 0, 0, 0, 0};
    int ok = UIGpuMesh_RasterToRT(pass, rt, verts, vertCount, 2000.f, frame);
    if (ok) {
        static int logged;
        if (!logged) {
            UI_INFO(UI_CAT_RENDER, "SubViewport FULL mesh raster id=%s %dx%d verts=%d",
                    id, w, h, vertCount);
            logged = 1;
        }
    }
    return ok;
}

int UIScene3D_CaptureReflectionProbe(UIScene3D* scene,
                                     float px, float py, float pz,
                                     float radius, float intensity,
                                     float tintR, float tintG, float tintB) {
    if (!scene || intensity < 0.001f || radius < 0.5f) return 0;
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    if (!UIGpuMesh_IsReady(pass)) return 0;
    /* Throttle: re-capture when probe moves or every ~2s of calls. */
    static float lastPx, lastPy, lastPz, lastR;
    static int framesSince;
    framesSince++;
    float moved = fabsf(px - lastPx) + fabsf(py - lastPy) + fabsf(pz - lastPz) + fabsf(radius - lastR);
    if (framesSince < 90 && moved < 8.f && lastR > 0.5f) return 1;
    framesSince = 0;
    lastPx = px; lastPy = py; lastPz = pz; lastR = radius;
    /* ±X ±Y ±Z face orientations (yaw, pitch) for Scene3D camera. */
    static const float faces[6][2] = {
        { -90.f, 0.f }, { 90.f, 0.f },
        { 0.f, 89.f }, { 0.f, -89.f },
        { 0.f, 0.f }, { 180.f, 0.f }
    };
    const int faceW = UI_GPU_PROBE_SIZE;
    const int faceH = UI_GPU_PROBE_SIZE;
    int captured = 0;
    UIGpuGI_ProbeBegin(px, py, pz, radius, intensity, tintR, tintG, tintB);
    for (int f = 0; f < 6; ++f) {
        char id[48];
        snprintf(id, sizeof(id), "probe-face-%d", f);
        if (!UIScene3D_FillSubViewportCamera(scene, id, faceW, faceH,
                px, py, pz, faces[f][0], faces[f][1], 1.0f)) {
            continue;
        }
        UIGpuRT* rt = UIGpuRT_Acquire(id, faceW, faceH);
        const uint32_t* pxels = UIGpuRT_Pixels(rt);
        if (!pxels) continue;
        UIGpuGI_ProbeCaptureFacePixels(f, pxels, faceW, faceH);
        captured++;
    }
    if (captured > 0) {
        UIGpuGI_ProbeUpload(pass);
        static int logged;
        if (!logged) {
            UI_INFO(UI_CAT_RENDER, "ReflectionProbe FULL-mesh cubemap %d/6 faces @%dx%d",
                    captured, faceW, faceH);
            logged = 1;
        }
    }
    return captured > 0 ? 1 : 0;
}

int UIScene3D_BakeLightmap(UIScene3D* scene, const char* path) {
    if (!scene) return 0;
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    if (!UIGpuMesh_IsReady(pass) || !UIGpuMesh_UsesMaterialPipeline(pass)) return 0;
    UIGpuGI_LightmapClear(0.42f, 0.43f, 0.46f);
    UIGpuGI_LightmapPackBegin();
    const float yawR = scene->camera.yaw * 0.01745329252f;
    const float cy = cosf(yawR), sy = sinf(yawR);
    const float Ldir[3] = { 0.32f * cy - 0.41f * sy, 0.85f, 0.32f * sy + 0.41f * cy };
    int stamped = 0;
    for (int mi = 0; mi < scene->meshCount; ++mi) {
        UIMesh3D* m = &SCENE_MESH(scene, mi);
        if (!m->positions || m->vertexCount < 3) continue;
        float* uv2 = (float*)calloc((size_t)m->vertexCount * 2u, sizeof(float));
        if (!uv2) continue;
        /* Build world-space positions for unwrap. */
        float* wpos = (float*)malloc((size_t)m->vertexCount * 3u * sizeof(float));
        if (!wpos) { free(uv2); continue; }
        for (int vi = 0; vi < m->vertexCount; ++vi) {
            const float* p = &m->positions[(size_t)vi * 3];
            MeshPointWorld(m, p[0] * m->scale, p[1] * m->scale, p[2] * m->scale,
                           &wpos[vi * 3], &wpos[vi * 3 + 1], &wpos[vi * 3 + 2]);
        }
        UIGpuGI_LightmapUnwrapPackMesh(mi, wpos, m->normals, m->uvs, m->vertexCount,
                                       m->indices, m->indexCount, uv2);
        /* Persist UV2 on the mesh so runtime sampling matches the bake atlas. */
        free(m->lightmapUvs);
        m->lightmapUvs = uv2;
        uv2 = NULL;
        const int triCount = m->indices ? (m->indexCount / 3) : (m->vertexCount / 3);
        float cr = m->color.r / 255.f, cg = m->color.g / 255.f, cb = m->color.b / 255.f;
        for (int t = 0; t < triCount; ++t) {
            uint32_t idx[3];
            if (!MeshTriangle(m, t, idx)) continue;
            float wx[3], wy[3], wz[3];
            for (int v = 0; v < 3; ++v) {
                wx[v] = wpos[idx[v] * 3];
                wy[v] = wpos[idx[v] * 3 + 1];
                wz[v] = wpos[idx[v] * 3 + 2];
            }
            float e1x = wx[1] - wx[0], e1y = wy[1] - wy[0], e1z = wz[1] - wz[0];
            float e2x = wx[2] - wx[0], e2y = wy[2] - wy[0], e2z = wz[2] - wz[0];
            float nx = e1y * e2z - e1z * e2y;
            float ny = e1z * e2x - e1x * e2z;
            float nz = e1x * e2y - e1y * e2x;
            float nlen = sqrtf(nx * nx + ny * ny + nz * nz) + 1e-5f;
            float ndot = (nx * Ldir[0] + ny * Ldir[1] + nz * Ldir[2]) / nlen;
            float shade = 0.35f + 0.65f * fmaxf(0.f, ndot);
            const float* lm = m->lightmapUvs;
            UIGpuGI_LightmapStampTri(
                lm[idx[0] * 2], lm[idx[0] * 2 + 1],
                lm[idx[1] * 2], lm[idx[1] * 2 + 1],
                lm[idx[2] * 2], lm[idx[2] * 2 + 1],
                fminf(1.f, cr * shade), fminf(1.f, cg * shade), fminf(1.f, cb * shade));
            stamped++;
        }
        free(wpos);
        free(uv2);
    }
    UIGpuGI_LightmapDenoise();
    const char* out = (path && path[0]) ? path : "mocida_lightmap.mclm";
    UIGpuGI_LightmapSave(out);
    UIGpuGI_LightmapUpload(pass);
    UI_INFO(UI_CAT_RENDER, "Lightmap bake (unwrap+pack): %d tris → %s", stamped, out);
    return stamped > 0 ? 1 : 0;
}

/** Collect casting meshes in light NDC pixel space for GPU shadow depth pass. */
static int UIScene3D_CollectLightSpaceShadowVerts(UIScene3D* scene, float* verts, int maxVerts) {
    if (!scene || !verts || maxVerts < 3) return 0;
    UIGpuGI* gi = UIGpuGI_State();
    float dx = gi->shadowLightDir[0], dy = gi->shadowLightDir[1], dz = gi->shadowLightDir[2];
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    if (len < 1e-4f) { dx = 0.32f; dy = -0.85f; dz = 0.41f; len = 1.f; }
    dx /= len; dy /= len; dz /= len;
    float upx = 0.f, upy = 1.f, upz = 0.f;
    if (fabsf(dy) > 0.9f) { upx = 1.f; upy = 0.f; }
    float rx = upy * dz - upz * dy, ry = upz * dx - upx * dz, rz = upx * dy - upy * dx;
    float rl = sqrtf(rx * rx + ry * ry + rz * rz) + 1e-5f;
    rx /= rl; ry /= rl; rz /= rl;
    float ux = dy * rz - dz * ry, uy = dz * rx - dx * rz, uz = dx * ry - dy * rx;
    float ox = gi->shadowOrigin[0], oy = gi->shadowOrigin[1], oz = gi->shadowOrigin[2];
    float ext = gi->shadowExtent > 1.f ? gi->shadowExtent : 480.f;
    const int size = UI_GPU_SHADOW_SIZE;
    const int stride = UI_GPU_LEGACY_VERTEX_FLOATS;
    int vertCount = 0;
    for (int mi = 0; mi < scene->meshCount; ++mi) {
        UIMesh3D* m = &SCENE_MESH(scene, mi);
        if (!m->positions || !m->castsShadow || m->vertexCount < 3) continue;
        const int triCount = m->indices ? (m->indexCount / 3) : (m->vertexCount / 3);
        for (int t = 0; t < triCount; ++t) {
            if (vertCount + 3 > maxVerts) return vertCount;
            uint32_t idx[3];
            if (!MeshTriangle(m, t, idx)) continue;
            for (int v = 0; v < 3; ++v) {
                const float* p = &m->positions[(size_t)idx[v] * 3];
                float wx, wy, wz;
                MeshPointWorld(m, p[0] * m->scale, p[1] * m->scale, p[2] * m->scale, &wx, &wy, &wz);
                float relx = wx - ox, rely = wy - oy, relz = wz - oz;
                float su = (relx * rx + rely * ry + relz * rz) / ext * 0.5f + 0.5f;
                float sv = (relx * ux + rely * uy + relz * uz) / ext * 0.5f + 0.5f;
                float sd = (relx * (-dx) + rely * (-dy) + relz * (-dz)) / (ext * 2.f) * 0.5f + 0.5f;
                float* d = verts + (vertCount + v) * stride;
                memset(d, 0, (size_t)stride * sizeof(float));
                d[0] = su * (float)size;
                d[1] = sv * (float)size;
                d[2] = fminf(fmaxf(sd, 0.001f), 0.999f);
                /* Encode depth as grayscale so GPU raster → shadow R channel. */
                d[3] = d[2]; d[4] = d[2]; d[5] = d[2];
                d[6] = 0.f; d[7] = 0.f;
            }
            vertCount += 3;
        }
    }
    return vertCount;
}

int UIScene3D_BakeShadows(UIScene3D* scene) {
    if (!scene) return 0;
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    if (!UIGpuMesh_IsReady(pass)) return 0;
    UIGpuGI_ShadowBegin(0.32f, -0.85f, 0.41f,
                        scene->camera.x, scene->camera.y + 40.f, scene->camera.z, 480.f, 1.f);
    enum { SH_MAX = 1500000 };
    static float* shVerts = NULL;
    static int shCap = 0;
    const int stride = UI_GPU_LEGACY_VERTEX_FLOATS;
    if (!shVerts || shCap < SH_MAX * stride) {
        free(shVerts);
        shCap = SH_MAX * stride;
        shVerts = (float*)malloc((size_t)shCap * sizeof(float));
        if (!shVerts) { shCap = 0; return 0; }
    }
    int n = UIScene3D_CollectLightSpaceShadowVerts(scene, shVerts, SH_MAX);
    if (n < 3) return 0;
    /* Temporarily use legacy-sized verts: RasterShadowDepth goes through RasterScreenTris
       which uses material stride if material pipeline is on — pad to material stride. */
    if (UIGpuMesh_UsesMaterialPipeline(pass)) {
        static float* padded = NULL;
        static int padCap = 0;
        const int mstride = UI_GPU_MATERIAL_VERTEX_FLOATS;
        if (!padded || padCap < n * mstride) {
            free(padded);
            padCap = n * mstride;
            padded = (float*)calloc((size_t)padCap, sizeof(float));
            if (!padded) return 0;
        }
        for (int i = 0; i < n; ++i) {
            memcpy(padded + i * mstride, shVerts + i * stride, sizeof(float) * stride);
        }
        int ok = UIGpuMesh_RasterShadowDepth(pass, UI_GPU_SHADOW_SIZE, padded, n, 1.f);
        UI_INFO(UI_CAT_RENDER, "GPU shadow depth bake: %d verts ok=%d", n, ok);
        return ok;
    }
    int ok = UIGpuMesh_RasterShadowDepth(pass, UI_GPU_SHADOW_SIZE, shVerts, n, 1.f);
    UI_INFO(UI_CAT_RENDER, "GPU shadow depth bake: %d verts ok=%d", n, ok);
    return ok;
}
