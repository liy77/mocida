#include <uikit/scene3d.h>
#include <uikit/asset.h>
#include <uikit/debug.h>
#include <uikit/input.h>
#include <uikit/gpu_mesh.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define UI_SCENE_MAX_SPRITES   512
#define UI_SCENE_MAX_LIGHTS    32
#define UI_SCENE_MAX_MESHES    384
#define UI_SCENE_MAX_COLLIDERS 192

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct UIScene3D {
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
    UIPointLight lights[UI_SCENE_MAX_LIGHTS];
    int lightCount;
    UIMesh3D meshes[UI_SCENE_MAX_MESHES];
    int meshCount;

    UICollider3D colliders[UI_SCENE_MAX_COLLIDERS];
    int colliderCount;
    UIFpsController fps;
    Uint64 fpsLastPC;
    float* depthBuf;
    uint32_t* colorBuf;   /* RGBA8888 Godot-like opaque/alpha framebuffer */
    uint32_t* colorScratch; /* edge-AA resolve target */
    SDL_Texture* colorTex;
    int depthW;
    int depthH;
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
    snprintf(s->activeShader, sizeof(s->activeShader), "hd2d");
    return s;
}

void UIScene3D_Destroy(UIScene3D* scene) {
    if (!scene) return;
    UIScene3D_DisableFps(scene);
    UIScene3D_ClearSprites(scene);
    for (int i = 0; i < scene->meshCount; i++) {
        free(scene->meshes[i].positions);
        free(scene->meshes[i].uvs);
        free(scene->meshes[i].indices);
        free(scene->meshes[i].albedoPath);
        free(scene->meshes[i].normalPath);
        free(scene->meshes[i].roughPath);
        free(scene->meshes[i].aoPath);
        if (scene->meshes[i].albedo) SDL_DestroyTexture(scene->meshes[i].albedo);
        if (scene->meshes[i].albedoSurf) SDL_DestroySurface(scene->meshes[i].albedoSurf);
        if (scene->meshes[i].normalSurf) SDL_DestroySurface(scene->meshes[i].normalSurf);
        if (scene->meshes[i].roughSurf) SDL_DestroySurface(scene->meshes[i].roughSurf);
        if (scene->meshes[i].aoSurf) SDL_DestroySurface(scene->meshes[i].aoSurf);
    }
    if (scene->ownsShaders && scene->shaders) {
        UIShader_DestroyLibrary(scene->shaders);
        scene->shaders = NULL;
    }
    free(scene->depthBuf);
    free(scene->colorBuf);
    free(scene->colorScratch);
    if (scene->colorTex) SDL_DestroyTexture(scene->colorTex);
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
    return L;
}

UIPointLight* UIScene3D_LightAt(UIScene3D* scene, int index) {
    if (!scene || index < 0 || index >= scene->lightCount) return NULL;
    return &scene->lights[index];
}

int UIScene3D_LightCount(const UIScene3D* scene) {
    return scene ? scene->lightCount : 0;
}

UIMesh3D* UIScene3D_AddMesh(UIScene3D* scene,
                            const float* positions, int vertexCount,
                            const uint32_t* indices, int indexCount) {
    if (!scene || !positions || vertexCount < 3
        || scene->meshCount >= UI_SCENE_MAX_MESHES) return NULL;
    UIMesh3D* m = &scene->meshes[scene->meshCount++];
    memset(m, 0, sizeof(*m));
    size_t bytes = (size_t)vertexCount * 3 * sizeof(float);
    m->positions = (float*)malloc(bytes);
    if (!m->positions) {
        scene->meshCount--;
        return NULL;
    }
    memcpy(m->positions, positions, bytes);
    m->vertexCount = vertexCount;
    if (indices && indexCount > 0) {
        m->indices = (uint32_t*)malloc((size_t)indexCount * sizeof(uint32_t));
        if (m->indices) {
            memcpy(m->indices, indices, (size_t)indexCount * sizeof(uint32_t));
            m->indexCount = indexCount;
        }
    }
    m->scale = 1.0f;
    m->yaw = 0.0f;
    m->pitch = 0.0f;
    m->color = (UIColor){ 220, 220, 220, 1.0f };
    m->visible = 1;
    return m;
}

void UIScene3D_MeshSetUVs(UIMesh3D* mesh, const float* uvs, int vertexCount) {
    if (!mesh || !uvs || vertexCount != mesh->vertexCount || vertexCount <= 0) return;
    free(mesh->uvs);
    size_t bytes = (size_t)vertexCount * 2 * sizeof(float);
    mesh->uvs = (float*)malloc(bytes);
    if (mesh->uvs) memcpy(mesh->uvs, uvs, bytes);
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
    free(mesh->albedoPath);
    size_t n = strlen(path) + 1;
    mesh->albedoPath = (char*)malloc(n);
    if (mesh->albedoPath) memcpy(mesh->albedoPath, path, n);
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
    free(*slot);
    size_t n = strlen(path) + 1;
    *slot = (char*)malloc(n);
    if (*slot) memcpy(*slot, path, n);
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
                                    float* outR, float* outG, float* outB) {
    *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
    if (!s || !s->pixels || s->w <= 0 || s->h <= 0) return;
    u = u - floorf(u);
    v = v - floorf(v);
    if (u < 0.0f) u += 1.0f;
    if (v < 0.0f) v += 1.0f;
    int sx = (int)(u * (float)s->w);
    int sy = (int)((1.0f - v) * (float)s->h);
    if (sx < 0) sx = 0; if (sy < 0) sy = 0;
    if (sx >= s->w) sx = s->w - 1;
    if (sy >= s->h) sy = s->h - 1;
    if (!fmt) fmt = SDL_GetPixelFormatDetails(s->format);
    if (!fmt || fmt->bytes_per_pixel < 3) {
        float a;
        if (!SDL_ReadSurfacePixelFloat(s, sx, sy, outR, outG, outB, &a)) {
            *outR = 0.5f; *outG = 0.5f; *outB = 1.0f;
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
    SampleSurfRGBNearestFmt(s, NULL, u, v, outR, outG, outB);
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

UIMesh3D* UIScene3D_MeshAt(UIScene3D* scene, int index) {
    if (!scene || index < 0 || index >= scene->meshCount) return NULL;
    return &scene->meshes[index];
}

int UIScene3D_MeshCount(const UIScene3D* scene) {
    return scene ? scene->meshCount : 0;
}

UICollider3D* UIScene3D_AddCollider(UIScene3D* scene,
                                    float minX, float minY, float minZ,
                                    float maxX, float maxY, float maxZ) {
    if (!scene || scene->colliderCount >= UI_SCENE_MAX_COLLIDERS) return NULL;
    UICollider3D* c = &scene->colliders[scene->colliderCount++];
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
    if (scene) scene->colliderCount = 0;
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

static int FpsOverlapsXZ(const UICollider3D* c, float x, float z, float r) {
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

static int FpsBlocked(const UIScene3D* scene, float x, float y, float z, float r, float eye) {
    float headY = y;
    float feetY = y + eye;
    for (int i = 0; i < scene->colliderCount; i++) {
        const UICollider3D* c = &scene->colliders[i];
        if (!c->solid) continue;
        /* Skip pure floor slabs (very flat on Y). */
        if ((c->maxY - c->minY) < 8.0f) continue;
        /* Vertical overlap with player capsule. */
        if (feetY < c->minY || headY > c->maxY) continue;
        if (FpsOverlapsXZ(c, x, z, r)) return 1;
    }
    return 0;
}

/* Resolve capsule-vs-AABB penetration in XZ by pushing camera out of solids.
 * Runs several passes so corner/multi-box stacks don't leave residual clip. */
static void FpsResolvePenetrationXZ(const UIScene3D* scene,
                                    float* x, float y, float* z,
                                    float r, float eye) {
    if (!scene || !x || !z) return;
    float headY = y;
    float feetY = y + eye;
    const float eps = 0.12f;
    for (int pass = 0; pass < 4; pass++) {
        int hit = 0;
        for (int i = 0; i < scene->colliderCount; i++) {
            const UICollider3D* c = &scene->colliders[i];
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
            if (d2 >= (r * r)) continue;
            hit = 1;

            if (d2 > 1e-8f) {
                float d = sqrtf(d2);
                float push = (r - d) + eps;
                *x += (dx / d) * push;
                *z += (dz / d) * push;
            } else {
                /* Center inside: push toward nearest face normal. */
                float toMinX = fabsf(*x - c->minX);
                float toMaxX = fabsf(c->maxX - *x);
                float toMinZ = fabsf(*z - c->minZ);
                float toMaxZ = fabsf(c->maxZ - *z);
                float best = toMinX;
                int axis = 0;
                if (toMaxX < best) { best = toMaxX; axis = 1; }
                if (toMinZ < best) { best = toMinZ; axis = 2; }
                if (toMaxZ < best) { best = toMaxZ; axis = 3; }
                if (axis == 0) *x = c->minX - r - eps;
                else if (axis == 1) *x = c->maxX + r + eps;
                else if (axis == 2) *z = c->minZ - r - eps;
                else *z = c->maxZ + r + eps;
            }
        }
        if (!hit) break;
    }
}

void UIScene3D_Update(UIScene3D* scene, float dt) {
    if (!scene || !scene->fps.enabled) return;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;

    UIFpsController* fp = &scene->fps;
    UICamera3D* cam = &scene->camera;

    if (fp->paused) {
        if (fp->captured) {
            UIInput_SetRelativeMouse(0);
            fp->captured = 0;
        }
        fp->wantCapture = 0;
        UIInput_ConsumeMouseDelta(NULL, NULL);
        if (fp->nearExitZ != 0.0f)
            fp->nearExit = (cam->z <= fp->nearExitZ) ? 1 : 0;
        return;
    }

    if (fp->wantCapture && !fp->captured) {
        /* Discard any queued deltas so the first frame doesn't snap the look. */
        UIInput_ConsumeMouseDelta(NULL, NULL);
        if (UIInput_SetRelativeMouse(1)) {
            fp->captured = 1;
            fp->wantCapture = 0;
            UIInput_ConsumeMouseDelta(NULL, NULL);
            fp->lookSettle = 20; /* ~1/3s at 60fps — drop click/yank deltas */
        }
    }

    /* ESC releases mouse only; left click re-captures. */
    int esc = UIInput_KeyDown("Escape");
    if (esc && !fp->escLatch && fp->captured) {
        UIInput_SetRelativeMouse(0);
        fp->captured = 0;
    }
    fp->escLatch = esc;
    if (!fp->captured && UIInput_MouseDown(1)) {
        fp->wantCapture = 1;
    }

    float mdx = 0.0f, mdy = 0.0f;
    UIInput_ConsumeMouseDelta(&mdx, &mdy);
    if (fp->lookSettle > 0) {
        fp->lookSettle -= 1;
        mdx = 0.0f;
        mdy = 0.0f;
        /* keep current pitch while settling capture click deltas */
    }
    if (fp->captured) {
        /* Positive pitch looks down. Mouse-up (negative mdy) must look up —
           invert Y so vertical look matches Godot / standard FPS. */
        cam->yaw += mdx * fp->mouseSens;
        cam->pitch -= mdy * fp->mouseSens;
        if (cam->pitch < fp->pitchMin) cam->pitch = fp->pitchMin;
        if (cam->pitch > fp->pitchMax) cam->pitch = fp->pitchMax;
        while (cam->yaw >= 360.0f) cam->yaw -= 360.0f;
        while (cam->yaw < 0.0f) cam->yaw += 360.0f;
    }
    /* yaw 0 looks toward -Z (door ahead in LivingRoom). Move on XZ only. */
    float yawR = cam->yaw * (float)(M_PI / 180.0);
    float fx = sinf(yawR);
    float fz = -cosf(yawR);
    float rx = cosf(yawR);
    float rz = sinf(yawR);

    float tx = 0.0f, tz = 0.0f;
    if (UIInput_KeyDown("W") || UIInput_KeyDown("Up")) { tx += fx; tz += fz; }
    if (UIInput_KeyDown("S") || UIInput_KeyDown("Down")) { tx -= fx; tz -= fz; }
    if (UIInput_KeyDown("D") || UIInput_KeyDown("Right")) { tx += rx; tz += rz; }
    if (UIInput_KeyDown("A") || UIInput_KeyDown("Left")) { tx -= rx; tz -= rz; }
    float targetSpeed = fp->moveSpeed;
    /* Sprint.gd: on floor + sprint held + mostly forward. */
    int isSprint = 0;
    if (fp->sprintSpeed > 0.0f && fp->grounded
        && (UIInput_KeyDown("LShift") || UIInput_KeyDown("RShift") || UIInput_KeyDown("Shift"))
        && (tx * fx + tz * fz) > 0.2f) {
        targetSpeed = fp->sprintSpeed;
        isSprint = 1;
    }
    float tlen = sqrtf(tx * tx + tz * tz);
    if (tlen > 0.0001f) {
        tx = (tx / tlen) * targetSpeed;
        tz = (tz / tlen) * targetSpeed;
    } else {
        tx = tz = 0.0f;
    }
    /* MovementController.gd: separate accel/decel + air_control lerp. */
    float hvx = fp->vx;
    float hvz = fp->vz;
    float dot = tx * hvx + tz * hvz;
    float a = (dot > 0.0f)
        ? (fp->accel > 0.1f ? fp->accel : 8.0f)
        : (fp->decel > 0.1f ? fp->decel : 10.0f);
    if (!fp->grounded) {
        float air = fp->airControl;
        if (air < 0.0f) air = 0.0f;
        if (air > 1.0f) air = 1.0f;
        a *= air;
    }
    float w = a * dt;
    if (w < 0.0f) w = 0.0f;
    if (w > 1.0f) w = 1.0f;
    fp->vx = hvx + (tx - hvx) * w;
    fp->vz = hvz + (tz - hvz) * w;
    float mx = fp->vx * dt;
    float mz = fp->vz * dt;

    float nx = cam->x + mx;
    float nz = cam->z + mz;
    if (!FpsBlocked(scene, nx, cam->y, cam->z, fp->radius, fp->eyeHeight)) cam->x = nx;
    else fp->vx = 0.0f;
    if (!FpsBlocked(scene, cam->x, cam->y, nz, fp->radius, fp->eyeHeight)) cam->z = nz;
    else fp->vz = 0.0f;
    FpsResolvePenetrationXZ(scene, &cam->x, cam->y, &cam->z, fp->radius, fp->eyeHeight);

    if (fp->grounded && UIInput_KeyDown("Space")) {
        fp->vy = -fp->jumpSpeed; /* negative = up (Y grows down) */
        fp->grounded = 0;
    }
    fp->vy += fp->gravity * dt;
    cam->y += fp->vy * dt;
    float standY = fp->floorY - fp->eyeHeight;
    if (cam->y > standY) {
        cam->y = standY;
        fp->vy = 0.0f;
        fp->grounded = 1;
    } else if (cam->y < standY - 400.0f) {
        /* Safety: never float into god-cam above the room. */
        cam->y = standY;
        fp->vy = 0.0f;
    }

    /* Footsteps while grounded and moving.
       Surface 1 = carpet zones (living rug + bedroom rug), else wood. */
    const int onLivingRug = (cam->x > 520.0f && cam->x < 860.0f && cam->z > -140.0f && cam->z < 60.0f);
    const int onBedroomRug = (cam->x > 500.0f && cam->x < 730.0f && cam->z > -690.0f && cam->z < -470.0f);
    if (onLivingRug || onBedroomRug)
        fp->surface = 1; /* carpet */
    else
        fp->surface = 0; /* wood */
    float speed = sqrtf(fp->vx * fp->vx + fp->vz * fp->vz);
    if (fp->grounded && speed > 0.5f) {
        fp->stepAccum += speed * dt;
        float interval = fp->stepInterval > 4.0f ? fp->stepInterval : 24.0f;
        if (fp->stepAccum >= interval) {
            fp->stepAccum = 0.0f;
            fp->stepPulse += 1;
        }
    } else {
        fp->stepAccum = 0.0f;
    }

    if (fp->nearExitZ != 0.0f)
        fp->nearExit = (cam->z <= fp->nearExitZ) ? 1 : 0;
    else
        fp->nearExit = 0;

    /* Sprint.gd: lerp FOV toward base * fov_multiplier while sprinting. */
    {
        const float baseFov = 78.0f;
        float mul = fp->sprintFovMul;
        if (mul < 1.0f) mul = 1.05f;
        float want = isSprint ? (baseFov * mul) : baseFov;
        if (fp->lookFov < 1.0f) fp->lookFov = baseFov;
        float fw = 8.0f * dt;
        if (fw < 0.0f) fw = 0.0f;
        if (fw > 1.0f) fw = 1.0f;
        fp->lookFov += (want - fp->lookFov) * fw;
    }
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
    float depth; /* projected depth — smaller = closer (Godot opaque F2B) */
} MeshTriKey;

#define UI_SCENE_MAX_GLOBAL_TRIS 32768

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

/* Transform a local mesh vertex into camera view space (x1,y2,z2). */
static void MeshVertView(const UIMesh3D* m, const UICamera3D* cam,
                         float cy, float sy, float cp, float sp,
                         uint32_t idx, float* ox, float* oy, float* oz) {
    float* p = &m->positions[idx * 3];
    float lx = p[0] * m->scale;
    float ly = p[1] * m->scale;
    float lz = p[2] * m->scale;
    const float my = m->yaw * 0.01745329252f;
    const float mp = m->pitch * 0.01745329252f;
    const float mcy = cosf(my), msy = sinf(my);
    const float mcp = cosf(mp), msp = sinf(mp);
    float lx1 = lx * mcy + lz * msy;
    float lz1 = -lx * msy + lz * mcy;
    float ly2 = ly * mcp - lz1 * msp;
    float lz2 = ly * msp + lz1 * mcp;
    float dx = lx1 + m->x - cam->x;
    float dy = ly2 + m->y - cam->y;
    float dz = lz2 + m->z - cam->z;
    float x1 = dx * cy + dz * sy;
    float z1 = -dx * sy + dz * cy;
    float y2 = dy * cp - z1 * sp;
    float z2 = dy * sp + z1 * cp;
    *ox = x1; *oy = y2; *oz = z2;
}

/* Godot Forward+ opaque path analogue: color + depth framebuffer, per-pixel
   depth test (LESS), depth write for opaque, no write for alpha blend. */
static void EnsureFrameBuffers(UIScene3D* scene, SDL_Renderer* renderer, int w, int h) {
    if (!scene || !renderer) return;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (scene->depthBuf && scene->colorBuf && scene->colorScratch && scene->colorTex
        && scene->depthW == w && scene->depthH == h) return;
    free(scene->depthBuf);
    free(scene->colorBuf);
    free(scene->colorScratch);
    if (scene->colorTex) {
        SDL_DestroyTexture(scene->colorTex);
        scene->colorTex = NULL;
    }
    scene->depthBuf = (float*)malloc((size_t)w * (size_t)h * sizeof(float));
    scene->colorBuf = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    scene->colorScratch = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    scene->colorTex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_STREAMING, w, h);
    if (scene->colorTex) {
        SDL_SetTextureBlendMode(scene->colorTex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(scene->colorTex, SDL_SCALEMODE_LINEAR);
    }
    if (!scene->depthBuf || !scene->colorBuf || !scene->colorScratch || !scene->colorTex) {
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
} NearClipV;

static NearClipV NearClipLerp(NearClipV a, NearClipV b, float t) {
    NearClipV o;
    o.x = a.x + (b.x - a.x) * t;
    o.y = a.y + (b.y - a.y) * t;
    o.z = a.z + (b.z - a.z) * t;
    o.u = a.u + (b.u - a.u) * t;
    o.v = a.v + (b.v - a.v) * t;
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
                           int writeDepth, int alphaBlend, float depthBias) {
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
                            SampleSurfRGBNearestFmt(albedo, albFmt, u, v, &tr, &tg, &tb);
                            ta = 1.0f;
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
    for (int i = 0; i < scene->lightCount; i++) {
        const UIPointLight* L = &scene->lights[i];
        if (!L->enabled) continue;
        float dx = x - L->x, dy = y - L->y, dz = z - L->z;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist >= L->radius) continue;
        float t = 1.0f - dist / L->radius;
        t = t * t;
        float inten = t * L->intensity;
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

void UIScene3D_Render(UIScene3D* scene, SDL_Renderer* renderer,
                      float originX, float originY, float opacity) {
    if (!scene || !renderer || opacity <= 0.0f) return;
    const Uint64 softT0 = SDL_GetPerformanceCounter();

    if (scene->fps.enabled) {
        Uint64 now = SDL_GetPerformanceCounter();
        Uint64 freq = SDL_GetPerformanceFrequency();
        float dt = 1.0f / 60.0f;
        if (scene->fpsLastPC != 0 && freq != 0) {
            dt = (float)((double)(now - scene->fpsLastPC) / (double)freq);
        }
        scene->fpsLastPC = now;
        UIScene3D_Update(scene, dt);
    }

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
     * GPU mesh is opt-in (MOCIDA_GPU_MESH); soft present is the hitch-safe default. */
    const float yawR = cam->yaw * 0.01745329252f;
    const float pitchR = cam->pitch * 0.01745329252f;
    const float cy = cosf(yawR), sy = sinf(yawR);
    const float cp = cosf(pitchR), sp = sinf(pitchR);
    const int fpsMode = scene->fps.enabled;
    /* Godot-like depth assist. Set 0 to fall back to pure painter while tuning. */
    const int depthMode = (scene->mode == UI_GFX_MODE_3D_AUX) ? 1 : 0;
    /* GPU default when SPIR-V ready; MOCIDA_SOFT_3D=1 forces CPU soft. */
    const char* forceSoft = SDL_getenv("MOCIDA_SOFT_3D");
    UIGpuMeshPass* gpuPassEarly = NULL;
    int wantGpu = 0;
    if (depthMode && !(forceSoft && forceSoft[0] == '1')) {
        gpuPassEarly = UIGpuMesh_Ensure();
        wantGpu = UIGpuMesh_IsReady(gpuPassEarly) ? 1 : 0;
    }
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

    for (int i = 0; i < scene->meshCount; i++) {
        UIMesh3D* m = &scene->meshes[i];
        if (!m->visible || !m->positions) continue;
        if (m->albedoPath && !m->albedo) {
            m->albedo = UIAsset_LoadTexture(renderer, m->albedoPath);
        }
        if (m->albedoPath && !m->albedoSurf) {
            m->albedoSurf = UIAsset_LoadSurface(m->albedoPath);
        }
        if (m->albedoSurf && !m->uvs) MeshEnsureAutoUVs(m);
        else if (m->albedoSurf && m->uvs) MeshBoostUVDensity(m);
        if (m->normalPath && !m->normalSurf) {
            m->normalSurf = UIAsset_LoadSurface(m->normalPath);
        }
        if (m->roughPath && !m->roughSurf) {
            m->roughSurf = UIAsset_LoadSurface(m->roughPath);
        }
        if (m->aoPath && !m->aoSurf) {
            m->aoSurf = UIAsset_LoadSurface(m->aoPath);
        }
    }

    MeshTriKey order[UI_SCENE_MAX_GLOBAL_TRIS];
    int nTri = 0;
    for (int mi = 0; mi < scene->meshCount; mi++) {
        UIMesh3D* m = &scene->meshes[mi];
        if (!m->visible || !m->positions) continue;
        /* Frustum cull using mesh AABB radius (Godot-like) — origin-only cull
           made the living floor vanish when the pivot sat behind the camera.
           Stride-sample all verts (dense GLBs / floor grids) so extent is real. */
        {
            float minV[3] = { 1e9f, 1e9f, 1e9f };
            float maxV[3] = { -1e9f, -1e9f, -1e9f };
            int vc = m->vertexCount;
            int stride = 1;
            if (vc > 256) stride = (vc + 255) / 256;
            for (int vi = 0; vi < vc; vi += stride) {
                float* p = &m->positions[vi * 3];
                for (int a = 0; a < 3; a++) {
                    if (p[a] < minV[a]) minV[a] = p[a];
                    if (p[a] > maxV[a]) maxV[a] = p[a];
                }
            }
            /* Always include last vert so thin extents aren't truncated. */
            if (vc > 0) {
                float* p = &m->positions[(vc - 1) * 3];
                for (int a = 0; a < 3; a++) {
                    if (p[a] < minV[a]) minV[a] = p[a];
                    if (p[a] > maxV[a]) maxV[a] = p[a];
                }
            }
            float ext = 0.0f;
            for (int a = 0; a < 3; a++) {
                float e = (maxV[a] - minV[a]) * m->scale;
                if (e > ext) ext = e;
            }
            float pad = ext * 0.65f + m->scale * 2.5f + 220.0f;
            float dx = m->x - cam->x;
            float dy = m->y - cam->y;
            float dz = m->z - cam->z;
            float x1 = dx * cy + dz * sy;
            float z1 = -dx * sy + dz * cy;
            float y2 = dy * cp - z1 * sp;
            float z2 = dy * sp + z1 * cp;
            if (z2 > pad) continue; /* whole AABB behind camera */
            float ahead = -z2;
            if (ahead > 900.0f + pad) continue;
            if (ahead > 1.0f && fabsf(x1) > ahead * 2.4f + pad) continue;
            (void)y2;
        }
        int triCount = m->indexCount > 0 ? m->indexCount / 3
                                         : m->vertexCount / 3;
        if (triCount <= 0) continue;
        if (triCount > 4096) triCount = 4096;
        for (int t = 0; t < triCount; t++) {
            if (nTri >= UI_SCENE_MAX_GLOBAL_TRIS) break;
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
            float zmin = 1e9f;
            uint32_t idxs[3] = { i0, i1, i2 };
            for (int v = 0; v < 3; v++) {
                float x1, y2, z2;
                MeshVertView(m, cam, cy, sy, cp, sp, idxs[v], &x1, &y2, &z2);
                if (z2 < zmin) zmin = z2; /* view-space: smaller = farther */
                (void)x1; (void)y2;
            }
            order[nTri].mesh = mi;
            order[nTri].t = t;
            order[nTri].depth = zmin;
            nTri++;
        }
    }

    /* Soft needs F2B sort; GPU has D16 depth — skip qsort (CPU hitch). */
    UIGpuMeshPass* gpuPass = gpuPassEarly;
    int tryGpuFill = wantGpu;
    /* Debug overrides: MOCIDA_GPU_MESH=2|3 keep diagnostic modes. */
    {
        const char* gpuEnv = SDL_getenv("MOCIDA_GPU_MESH");
        if (gpuEnv && (gpuEnv[0] == '2' || gpuEnv[0] == '3')) {
            if (!gpuPass) gpuPass = UIGpuMesh_Ensure();
            tryGpuFill = UIGpuMesh_IsReady(gpuPass) ? 1 : 0;
        }
        if (gpuEnv && gpuEnv[0] == '0') tryGpuFill = 0;
    }
    if (!tryGpuFill)
        qsort(order, (size_t)nTri, sizeof(MeshTriKey), CmpMeshTriKey);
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
    enum { GPU_VERT_MAX = 120000 };
    static float gpuVerts[GPU_VERT_MAX * 8];
    int gpuVertCount = 0;
    if (tryGpuFill) UIGpuMesh_AtlasBegin(gpuPass);

    for (int kk = 0; kk < nTri; kk++) {
            /* Soft Z F2B near→far. GPU has a real depth buffer — keep mesh
               declaration order (shell first) so floor/walls fill before dense
               props. Old reverse-order starved the floor when Bookcase ate the
               vert budget looking left. */
            int ki = (!tryGpuFill && depthMode) ? (nTri - 1 - kk) : kk;
            UIMesh3D* m = &scene->meshes[order[ki].mesh];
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

            const float my = m->yaw * 0.01745329252f;
            const float mp = m->pitch * 0.01745329252f;
            const float mcy = cosf(my), msy = sinf(my);
            const float mcp = cosf(mp), msp = sinf(mp);
            NearClipV rawV[3];
            float wx[3], wy[3], wz[3];
            SDL_FPoint uv[3];
            for (int v = 0; v < 3; v++) {
                uint32_t idx = (v == 0) ? i0 : (v == 1) ? i1 : i2;
                uv[v].x = (m->uvs && (int)idx < m->vertexCount) ? m->uvs[idx * 2] : 0.0f;
                uv[v].y = (m->uvs && (int)idx < m->vertexCount) ? m->uvs[idx * 2 + 1] : 0.0f;
                float* p = &m->positions[idx * 3];
                float lx = p[0] * m->scale;
                float ly = p[1] * m->scale;
                float lz = p[2] * m->scale;
                float lx1 = lx * mcy + lz * msy;
                float lz1 = -lx * msy + lz * mcy;
                float ly2 = ly * mcp - lz1 * msp;
                float lz2 = ly * msp + lz1 * mcp;
                wx[v] = lx1 + m->x;
                wy[v] = ly2 + m->y;
                wz[v] = lz2 + m->z;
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
            }

            const float nearClip = fpsMode ? 2.5f : 52.0f;
            float fovDeg = 66.0f;
            if (fpsMode) {
                fovDeg = scene->fps.lookFov > 1.0f ? scene->fps.lookFov : 78.0f;
            }
            const float focal = (bufH * 0.5f)
                / tanf((fovDeg * 0.5f) * 0.01745329252f);
            /* Match projection: screen = view * (focal*zoom)/depth — frustum
               half-angles shrink when zoom > 1. */
            float zmul = zoom > 0.01f ? zoom : 1.0f;
            /* Wide frustum margin — tight side-clip punched holes in shell floors. */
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
                /* Large room shells: near-plane only. Full frustum clip of big
                   floor/wall tris left diagonal voids when turning (Godot keeps
                   them and lets the rasterizer scissor). */
                float triExt = 0.0f;
                {
                    float tminx = fminf(wx[0], fminf(wx[1], wx[2]));
                    float tmaxx = fmaxf(wx[0], fmaxf(wx[1], wx[2]));
                    float tminy = fminf(wy[0], fminf(wy[1], wy[2]));
                    float tmaxy = fmaxf(wy[0], fmaxf(wy[1], wy[2]));
                    float tminz = fminf(wz[0], fminf(wz[1], wz[2]));
                    float tmaxz = fmaxf(wz[0], fmaxf(wz[1], wz[2]));
                    triExt = fmaxf(tmaxx - tminx, fmaxf(tmaxy - tminy, tmaxz - tminz));
                }
                if (triExt > 120.0f) {
                    nClip = ClipPolyHalfSpace(rawV, 3, clipped, SideNear, -nearClip);
                } else {
                    nClip = ClipPolyAgainstFrustum(rawV, 3, nearClip, tanX, tanY, clipped);
                }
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
                    for (int li = 0; li < scene->lightCount; li++) {
                        const UIPointLight* L = &scene->lights[li];
                        if (!L->enabled) continue;
                        float ldx = L->x - sx[si], ldy = L->y - sy[si], ldz = L->z - sz[si];
                        float llen = sqrtf(ldx * ldx + ldy * ldy + ldz * ldz);
                        if (llen < 1e-4f || llen >= L->radius) continue;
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
                /* Pick up to 6 strongest lights by atten*intensity (not list order). */
                int bestIdx[6] = { -1, -1, -1, -1, -1, -1 };
                float bestScore[6] = { -1.f, -1.f, -1.f, -1.f, -1.f, -1.f };
                for (int li = 0; li < scene->lightCount; li++) {
                    const UIPointLight* L = &scene->lights[li];
                    if (!L->enabled) continue;
                    float ldx = L->x - cxw, ldy = L->y - cyw, ldz = L->z - cz;
                    float llen = sqrtf(ldx * ldx + ldy * ldy + ldz * ldz);
                    if (llen < 1e-4f || llen >= L->radius) continue;
                    float atten = 1.0f - llen / L->radius;
                    atten *= atten;
                    float score = atten * L->intensity;
                    for (int s = 0; s < 6; s++) {
                        if (score > bestScore[s]) {
                            for (int k = 5; k > s; k--) {
                                bestScore[k] = bestScore[k - 1];
                                bestIdx[k] = bestIdx[k - 1];
                            }
                            bestScore[s] = score;
                            bestIdx[s] = li;
                            break;
                        }
                    }
                }
                for (int s = 0; s < 6; s++) {
                    if (bestIdx[s] < 0) break;
                    const UIPointLight* L = &scene->lights[bestIdx[s]];
                    float ldx = L->x - cxw, ldy = L->y - cyw, ldz = L->z - cz;
                    float llen = sqrtf(ldx * ldx + ldy * ldy + ldz * ldz);
                    if (llen < 1e-4f) continue;
                    ldx /= llen; ldy /= llen; ldz /= llen;
                    float ndotl = nx * ldx + ny * ldy + nz * ldz;
                    if (ndotl < 0.0f) ndotl = -ndotl;
                    float atten = 1.0f - llen / L->radius;
                    atten *= atten;
                    float inten = atten * L->intensity;
                    diffAcc += ndotl * inten;
                    float hx = ldx + vdx, hy = ldy + vdy, hz = ldz + vdz;
                    float hlen = sqrtf(hx * hx + hy * hy + hz * hz);
                    if (hlen > 1e-4f) {
                        hx /= hlen; hy /= hlen; hz /= hlen;
                        float ndoth = nx * hx + ny * hy + nz * hz;
                        if (ndoth < 0.0f) ndoth = 0.0f;
                        specAcc += powf(ndoth, shininess) * inten * specStrength;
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
            if (isFlatCeil && scene->fps.enabled) {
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
                        pts[v].y = originY + fv[v].y * persp + screenCY;
                    } else {
                        vzDepth[v] = 1e6f;
                        pts[v].x = originX + fv[v].x * zoom + screenCX;
                        pts[v].y = originY + fv[v].y * zoom
                            + fv[v].z * parallax * zoom + screenCY;
                    }
                }
                if (skip) continue;
                /* Drop needle shards from near-degenerate projections.
                   Room shells: do NOT reject just because one off-screen vert —
                   a floor tri can cover the viewport while a corner sits far
                   outside (Godot/GPU clip edges; rejecting the tri punched voids). */
                {
                    float limX = bufW * 1.5f;
                    float limY = bufH * 1.5f;
                    if (isFlatWall || isFlatCeil) {
                        limX = bufW * 20.0f;
                        limY = bufH * 20.0f;
                    }
                    int bad = 0;
                    int outside = 0;
                    float minD = vzDepth[0], maxD = vzDepth[0];
                    for (int v = 0; v < 3; v++) {
                        float lx = pts[v].x - originX;
                        float ly = pts[v].y - originY;
                        if (lx < -limX || lx > limX + bufW
                            || ly < -limY || ly > limY + bufH) {
                            if (isFlatWall || isFlatCeil) outside++;
                            else { bad = 1; break; }
                        }
                        if (vzDepth[v] > 50000.0f) { bad = 1; break; }
                        if (vzDepth[v] < minD) minD = vzDepth[v];
                        if (vzDepth[v] > maxD) maxD = vzDepth[v];
                    }
                    /* Shell: only drop if every vert is wildly off-screen. */
                    if (isFlatWall || isFlatCeil) {
                        if (outside >= 3) bad = 1;
                    }
                    if (bad) continue;
                    /* Shell floors/walls/ceils span the whole room — never
                       depth-ratio cull them (killed half the ceiling → void). */
                    if (!isFlatWall && !isFlatCeil) {
                        if (minD > 1e-3f && maxD / minD > 80.0f) continue;
                    }
                }
                float ax2 = pts[1].x - pts[0].x;
                float ay2 = pts[1].y - pts[0].y;
                float bx2 = pts[2].x - pts[0].x;
                float by2 = pts[2].y - pts[0].y;
                float area2 = ax2 * by2 - ay2 * bx2;
                if (fabsf(area2) < 0.01f) continue;
                /* Needle reject soft-only; skip entirely for room shell surfaces. */
                if (!tryGpuFill && !isFlatWall && !isFlatCeil) {
                    float e01 = sqrtf(ax2 * ax2 + ay2 * ay2);
                    float e02 = sqrtf(bx2 * bx2 + by2 * by2);
                    float cx2 = pts[2].x - pts[1].x;
                    float cy2 = pts[2].y - pts[1].y;
                    float e12 = sqrtf(cx2 * cx2 + cy2 * cy2);
                    float longest = fmaxf(e01, fmaxf(e02, e12));
                    float peri = e01 + e02 + e12;
                    if (longest > bufW * 1.25f && fabsf(area2) < longest * 8.0f)
                        continue;
                    if (peri > 1e-3f && fabsf(area2) / peri < 0.35f
                        && longest > bufH * 0.55f)
                        continue;
                }
                if (depthMode && scene->depthBuf && scene->colorBuf) {
                    if (tryGpuFill && !isAlpha && gpuVertCount + 3 <= GPU_VERT_MAX) {
                        float zbias0 = vzDepth[0], zbias1 = vzDepth[1], zbias2 = vzDepth[2];
                        if (depthBias != 0.0f) {
                            float bm = 1.0f + depthBias;
                            zbias0 *= bm; zbias1 *= bm; zbias2 *= bm;
                        }
                        int atlasSlot = UIGpuMesh_AtlasAcquire(gpuPass, m->albedoSurf);
                        /* With albedo, keep vertex tint near-white so photo grain
                           reads (mesh color was double-painting over the atlas). */
                        float tr = fr, tg = fg, tb = fb;
                        if (m->albedoSurf) {
                            /* Atlas carries albedo; mesh color grades warmth lightly. */
                            tr = 0.78f + fr * 0.22f;
                            tg = 0.78f + fg * 0.22f;
                            tb = 0.78f + fb * 0.22f;
                        }
                        for (int v = 0; v < 3; v++) {
                            float* d = gpuVerts + (gpuVertCount + v) * 8;
                            d[0] = pts[v].x - originX;
                            d[1] = pts[v].y - originY;
                            d[2] = (v == 0) ? zbias0 : (v == 1) ? zbias1 : zbias2;
                            float sr = useVertShade ? vShadeR[v] : shadeR;
                            float sg = useVertShade ? vShadeG[v] : shadeG;
                            float sb = useVertShade ? vShadeB[v] : shadeB;
                            d[3] = fminf(1.0f, tr * sr * 0.95f);
                            d[4] = fminf(1.0f, tg * sg * 0.95f);
                            d[5] = fminf(1.0f, tb * sb * 0.95f);
                            UIGpuMesh_AtlasMapUV(gpuPass, atlasSlot,
                                                 fv[v].u, fv[v].v, &d[6], &d[7]);
                        }
                        gpuVertCount += 3;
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
                                       !isAlpha, isAlpha, depthBias);
                    }
                } else {
                    /* Soft 25D path: D3D11/12 often drops NULL-texture
                       RenderGeometry — bind a 1×1 white tex so vertex color shows. */
                    static SDL_Texture* softWhite = NULL;
                    static SDL_Renderer* softWhiteR = NULL;
                    if (!softWhite || softWhiteR != renderer) {
                        if (softWhite) { SDL_DestroyTexture(softWhite); softWhite = NULL; }
                        softWhite = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                                      SDL_TEXTUREACCESS_STATIC, 1, 1);
                        if (softWhite) {
                            const Uint32 px = 0xFFFFFFFFu;
                            SDL_UpdateTexture(softWhite, NULL, &px, 4);
                            SDL_SetTextureBlendMode(softWhite, SDL_BLENDMODE_BLEND);
                            softWhiteR = renderer;
                        }
                    }
                    SDL_Texture* tex = m->albedo ? m->albedo : softWhite;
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
    if (tryGpuFill && gpuVertCount >= 3 && scene->colorBuf) {
        int gpuOk = UIGpuMesh_RasterScreenTris(
            gpuPass, scene->colorBuf, scene->depthW, scene->depthH,
            gpuVerts, gpuVertCount, 2000.0f);
        gpuFilled = gpuOk ? 1 : 0;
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
        if (softAa && softAa[0] == '1' && scene->colorScratch) {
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
