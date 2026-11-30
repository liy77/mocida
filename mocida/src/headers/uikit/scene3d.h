#ifndef UIKIT_SCENE3D_H
#define UIKIT_SCENE3D_H

#include <SDL3/SDL.h>
#include <stdint.h>
#include <uikit/widget.h>
#include <uikit/color.h>
#include <uikit/shader.h>

/**
 * Native 2.5D / 3D-aux scene widget.
 *
 * Depth-sorted textured sprites, point lights, a simple camera, and an
 * optional Mesh3D triangle list share one API used by Mocidad games and
 * MUI. Mesh3D supports photographic albedo plus CPU-sampled PBR maps
 * (normal / roughness / AO) with Blinn-Phong specular for the soft
 * painter path. Mode 3d_aux uses a Godot-like opaque pipeline: per-pixel
 * depth test/write into a CPU color+depth buffer so meshes occlude
 * correctly instead of painter-sort alone.
 * When a GPU shader library is attached the active program
 * (`hd2d`, `lit_sprite`, `unlit`, or a custom pass) drives lighting;
 * otherwise the CPU PBR-lite path keeps the scene readable on software
 * backends — same API on every platform mocida ships.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define UI_WIDGET_SCENE3D "@uikit/scene3d"

typedef enum {
    UI_GFX_MODE_2D = 0,
    UI_GFX_MODE_25D,
    UI_GFX_MODE_3D_AUX
} UIGfxMode;

typedef enum {
    UI_BILLBOARD_NONE = 0,
    UI_BILLBOARD_Y_AXIS,
    UI_BILLBOARD_SPHERICAL
} UIBillboardMode;

typedef struct {
    float x, y, z;
    float yaw, pitch;   /**< degrees */
    float zoom;         /**< ortho scale; 1 = identity */
} UICamera3D;

typedef struct UISprite3D {
    char* source;
    SDL_Texture* texture;   /**< owned when loaded from source */
    float x, y, z;
    float w, h;
    float rotation;         /**< degrees, around Z */
    float opacity;
    UIColor tint;
    UIBillboardMode billboard;
    int castsShadow;
    int visible;
} UISprite3D;

typedef struct UIPointLight {
    float x, y, z;
    float radius;
    float intensity;
    UIColor color;
    int shadows;
    int enabled;
} UIPointLight;

typedef struct UIMesh3D {
    float* positions;   /**< xyz xyz …, length = vertexCount * 3 */
    float* uvs;         /**< uv uv … or NULL */
    uint32_t* indices;  /**< optional; NULL → triangle list */
    int vertexCount;
    int indexCount;
    float x, y, z;
    float scale;
    float yaw;          /**< degrees — local Y rotation (door hinge, props) */
    float pitch;        /**< degrees — local X rotation */
    UIColor color;
    int visible;
    char* albedoPath;       /**< borrowed file path; loaded on first draw */
    SDL_Texture* albedo;    /**< photographic albedo, or NULL */
    SDL_Surface* albedoSurf;/**< CPU albedo for Godot-like depth-tested raster */
    /* --- PBR maps (CPU-sampled into face lighting; albedo still textured) --- */
    char* normalPath;
    char* roughPath;
    char* aoPath;
    SDL_Surface* normalSurf; /**< tangent-space normal (OpenGL +Y) */
    SDL_Surface* roughSurf;  /**< grayscale roughness */
    SDL_Surface* aoSurf;     /**< grayscale ambient occlusion */
    float metallic;          /**< 0..1 — boosts specular on metals */
    int uvBoosted;           /**< 1 after density pass — keep at end (ABI) */
} UIMesh3D;

typedef struct UIScene3D UIScene3D;

UIScene3D* UIScene3D_Create(float width, float height);
void       UIScene3D_Destroy(UIScene3D* scene);

UIWidget*  UIScene3D_AsWidget(UIScene3D* scene);
UIWidget*  UIScene3D_ToWidget(UIScene3D* scene);
UIScene3D* UIScene3D_FromWidget(UIWidget* widget);

UIScene3D* UIScene3D_SetSize(UIScene3D* scene, float width, float height);
UIScene3D* UIScene3D_SetMode(UIScene3D* scene, UIGfxMode mode);
UIGfxMode  UIScene3D_GetMode(const UIScene3D* scene);

UIScene3D* UIScene3D_SetBackground(UIScene3D* scene, UIColor color);
/** Borrow `lib` (caller keeps ownership). */
UIScene3D* UIScene3D_SetShaderLibrary(UIScene3D* scene, UIShaderLibrary* lib);
/**
 * Transfer ownership of `lib` to the scene. Destroyed with the scene.
 * Pass NULL to clear.
 */
UIScene3D* UIScene3D_OwnShaderLibrary(UIScene3D* scene, UIShaderLibrary* lib);
UIScene3D* UIScene3D_UseShader(UIScene3D* scene, const char* name);

UICamera3D* UIScene3D_Camera(UIScene3D* scene);

UISprite3D* UIScene3D_AddSprite(UIScene3D* scene, const char* source,
                                float x, float y, float z,
                                float w, float h);
UISprite3D* UIScene3D_SpriteAt(UIScene3D* scene, int index);
int         UIScene3D_SpriteCount(const UIScene3D* scene);
void        UIScene3D_ClearSprites(UIScene3D* scene);

UIPointLight* UIScene3D_AddPointLight(UIScene3D* scene,
                                      float x, float y, float z,
                                      float radius, float intensity,
                                      UIColor color);
UIPointLight* UIScene3D_LightAt(UIScene3D* scene, int index);
int           UIScene3D_LightCount(const UIScene3D* scene);

UIMesh3D* UIScene3D_AddMesh(UIScene3D* scene,
                            const float* positions, int vertexCount,
                            const uint32_t* indices, int indexCount);
/** `uvs` is `vertexCount` pairs. Replaces any UVs already stored. */
void UIScene3D_MeshSetUVs(UIMesh3D* mesh, const float* uvs, int vertexCount);
/** Path is copied. The texture is loaded on the next render. */
void UIScene3D_MeshSetAlbedo(UIMesh3D* mesh, const char* path);
/** OpenGL-style normal map (RGB = tangent-space). Path copied; surface cached. */
void UIScene3D_MeshSetNormal(UIMesh3D* mesh, const char* path);
/** Roughness map (R channel). Path copied; surface cached. */
void UIScene3D_MeshSetRoughness(UIMesh3D* mesh, const char* path);
/** Ambient occlusion map (R channel). Path copied; surface cached. */
void UIScene3D_MeshSetAO(UIMesh3D* mesh, const char* path);
/** Metallic factor 0..1 (default 0). */
void UIScene3D_MeshSetMetallic(UIMesh3D* mesh, float metallic);
UIMesh3D* UIScene3D_MeshAt(UIScene3D* scene, int index);
int       UIScene3D_MeshCount(const UIScene3D* scene);

/**
 * Axis-aligned collider in scene space (inclusive min / exclusive-ish max).
 * Used by the first-person controller for walls / props / floor.
 */
typedef struct UICollider3D {
    float minX, minY, minZ;
    float maxX, maxY, maxZ;
    int solid;   /**< 1 = blocks movement */
} UICollider3D;

UICollider3D* UIScene3D_AddCollider(UIScene3D* scene,
                                    float minX, float minY, float minZ,
                                    float maxX, float maxY, float maxZ);
void UIScene3D_ClearColliders(UIScene3D* scene);
int  UIScene3D_ColliderCount(const UIScene3D* scene);

/**
 * First-person controller attached to this scene's camera.
 * When enabled, `UIScene3D_Update` (called from render) drives WASD + mouse
 * look + gravity/jump against registered colliders.
 */
typedef struct UIFpsController {
    int enabled;
    int paused;         /**< 1 = freeze move/look and release mouse (menus) */
    int captured;       /**< relative mouse active */
    int wantCapture;    /**< request capture next update */
    float eyeHeight;    /**< cam.y = feetY - eyeHeight (Y grows downward) */
    float radius;       /**< horizontal collision radius */
    float moveSpeed;    /**< units / second (max walk speed) */
    float sprintSpeed;  /**< sprint top speed (Shift); <=0 disables */
    float mouseSens;    /**< degrees per pixel */
    float gravity;      /**< +Y accel when airborne */
    float jumpSpeed;    /**< initial -Y velocity on jump */
    float pitchMin;     /**< degrees, typically -89 */
    float pitchMax;     /**< degrees, typically 89 */
    float floorY;       /**< standing feet Y (world) */
    float nearExitZ;    /**< cam.z <= this → nearExit = 1 (0 disables) */
    float vy;           /**< vertical velocity */
    int grounded;
    int nearExit;       /**< 1 when standing in the exit probe zone */
    int escLatch;       /**< edge detect for Escape */
    /* --- extended (appended — keep ABI for older bindgen prefixes) --- */
    float vx;           /**< smoothed horizontal velocity X */
    float vz;           /**< smoothed horizontal velocity Z */
    float accel;        /**< acceleration while input aligns with velocity */
    float decel;        /**< deceleration / braking when reversing or stopping */
    float airControl;   /**< airborne accel multiplier [0..1] */
    float stepAccum;    /**< distance walked since last footstep */
    float stepInterval; /**< units between footsteps */
    int stepPulse;      /**< increments on each footstep (Mikasa binds) */
    int surface;        /**< 0=wood 1=carpet */
    int lookSettle;     /**< frames to ignore mouse-look after capture */
    /* --- Whimfoome/godot-FirstPersonStarter Sprint.gd FOV feel --- */
    float lookFov;      /**< live FPS vertical FOV degrees (base 78) */
    float sprintFovMul; /**< sprint FOV multiplier (Godot default 1.05) */
} UIFpsController;

UIFpsController* UIScene3D_Fps(UIScene3D* scene);
/**
 * Configure advanced FPS movement/look knobs in a stable C ABI.
 * Pass NAN for any field you want to leave unchanged.
 */
void UIScene3D_FpsSetAdvanced(UIScene3D* scene,
                              float sprintSpeed,
                              float accel,
                              float decel,
                              float airControl,
                              float pitchMin,
                              float pitchMax,
                              float stepInterval);
/** Enable FPS and seed defaults. Camera eye is placed at (x, floorY-eyeHeight, z). */
void UIScene3D_EnableFps(UIScene3D* scene, float x, float z, float yawDeg);
void UIScene3D_DisableFps(UIScene3D* scene);
/** Per-frame update (dt seconds). Safe to call when FPS is disabled (no-op). */
void UIScene3D_Update(UIScene3D* scene, float dt);

/**
 * Depth-sorts and paints into `renderer` at the widget origin. Called
 * from the window render path; advanced hosts may call it directly.
 */
void UIScene3D_Render(UIScene3D* scene, SDL_Renderer* renderer,
                      float originX, float originY, float opacity);

#ifdef __cplusplus
}
#endif

#endif /* UIKIT_SCENE3D_H */
