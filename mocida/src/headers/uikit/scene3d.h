#ifndef UIKIT_SCENE3D_H
#define UIKIT_SCENE3D_H

#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdbool.h>
#include <uikit/widget.h>
#include <uikit/color.h>
#include <uikit/shader.h>
#include <uikit/gpu_mesh.h>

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
    UI_GFX_MODE_3D_AUX,
    UI_GFX_MODE_ORTHOGRAPHIC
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
    float perspective; /**< perspective projection for the editor viewport */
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

typedef enum {
    UI_LIGHT_POINT = 0,
    UI_LIGHT_SPOT = 1,
    UI_LIGHT_DIRECTIONAL = 2
} UILightKind;

typedef struct UIPointLight {
    float x, y, z;
    float radius;
    float intensity;
    UIColor color;
    int shadows;
    int enabled;
    UILightKind kind;   /**< point (default), spot cone, or directional */
    float dx, dy, dz;   /**< direction (spot aim / light travel); unit preferred */
    float spot_angle;   /**< spot half-angle in degrees (default 35) */
} UIPointLight;

typedef struct UIMesh3D {
    float* positions;   /**< xyz xyz …, length = vertexCount * 3 */
    float* uvs;         /**< uv uv … or NULL */
    float* lightmapUvs; /**< UV2 from offline unwrap+pack (vertexCount*2), or NULL */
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
    int uvBoosted;           /**< 1 after density pass */
    float roll;             /**< degrees — local Z rotation */
    float* previousVertices; /**< per-frame local position history for deforming meshes */
    char* pickId;       /**< owned by the scene */
    float previewYaw;   /**< temporary editor rotation, radians */
    int textureSlot;    /**< 0 when untextured, otherwise texture index + 1 */
    int mrSlot;         /**< metallicRoughness map (G=rough, B=metal) + 1 */
    int normalSlot;     /**< tangent-space normal map + 1 */
    int aoSlot;         /**< occlusion map (R channel) + 1 */
    bool cullBackFaces; /**< hide clockwise faces as seen by the camera */
    float* normals; /**< authored per-vertex normals for the editor viewport */
    float* tangents;    /**< xyzw tangents (w = bitangent sign) or NULL */
    int castsShadow;    /**< receives / casts light-space shadow maps */
    float roughness;    /**< 0..1 PBR roughness factor */
    float ao;           /**< 0..1 occlusion strength (default 1) */
    float normalScale;  /**< normal-map strength (default 1) */
    /** Local-space AABB. Filled once; editor viewport culling reads it every frame. */
    float localMin[3];
    float localMax[3];
    int localBoundsReady;
} UIMesh3D;

typedef struct UIScene3D UIScene3D;

UIScene3D* UIScene3D_Create(float width, float height);
void       UIScene3D_Destroy(UIScene3D* scene);

/** Drop process-wide Scene3D GPU helpers (soft-white tex). Call from TrimCaches
 *  while the window renderer is still alive. */
void UIScene3D_ClearProcessCaches(void);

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

void UIScene3D_CameraTargetForGesture(const UIScene3D* scene, float x, float y,
                                     float dx, float dy, float zoom, float target[3]);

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
/** Spot light aimed along (dx,dy,dz); angle_deg is the cone half-angle. */
UIPointLight* UIScene3D_AddSpotLight(UIScene3D* scene,
                                     float x, float y, float z,
                                     float dx, float dy, float dz,
                                     float radius, float intensity,
                                     float angle_deg, UIColor color);
/** Directional light; position is ignored for shading (direction only). */
UIPointLight* UIScene3D_AddDirectionalLight(UIScene3D* scene,
                                            float dx, float dy, float dz,
                                            float intensity, UIColor color);
UIPointLight* UIScene3D_LightAt(UIScene3D* scene, int index);
int           UIScene3D_LightCount(const UIScene3D* scene);
void          UIScene3D_ClearLights(UIScene3D* scene);

UIMesh3D* UIScene3D_AddMesh(UIScene3D* scene,
                            const float* positions, int vertexCount,
                            const uint32_t* indices, int indexCount);
/** Free every mesh (keeps lights / sprites / textures). */
void      UIScene3D_ClearMeshes(UIScene3D* scene);
void      UIScene3D_SetMeshPickId(UIScene3D* scene, int index, const char* id);
/** Decode an embedded image, returning a scene-owned texture index or -1. */
int UIScene3D_AddTexture(UIScene3D* scene, const void* bytes, size_t len,
                         bool forceOpaque, float cutoff);
/** Assign a texture and copy one UV pair per existing mesh vertex. */
bool UIScene3D_SetMeshTexture(UIScene3D* scene, int index, int texture, const float* uv);
/** Copy one optional xyz normal per mesh vertex and configure face culling. */
bool UIScene3D_SetViewportMeshNormals(UIScene3D* scene, int index, const float* normals, bool cullBackFaces);
/** Set PBR metalness/roughness (clamped 0..1) and shadow-cast flag. */
bool UIScene3D_SetMeshMaterial(UIScene3D* scene, int index,
                               float metallic, float roughness, int castsShadow);
/**
 * Bind optional PBR maps (indices from AddTexture, or -1 to clear).
 * Metallic-roughness uses glTF channels (G=roughness, B=metalness).
 */
bool UIScene3D_SetMeshMaps(UIScene3D* scene, int index,
                           int metallicRoughness, int normal, int occlusion);
/** Copy one optional xyzw tangent per mesh vertex (w = handedness). */
bool UIScene3D_SetMeshTangents(UIScene3D* scene, int index, const float* tangents);
/** Returns a borrowed ID for the frontmost pickable mesh at a renderer position. */
const char* UIScene3D_PickMesh(const UIScene3D* scene, float x, float y);
void        UIScene3D_SetTransformTarget(UIScene3D* scene, int index);
void        UIScene3D_SetGizmoTool(UIScene3D* scene, int tool);
bool        UIScene3D_BeginTransform(UIScene3D* scene, float x, float y);
void        UIScene3D_UpdateTransform(UIScene3D* scene, float x, float y);
const char* UIScene3D_EndTransform(UIScene3D* scene, int* tool, float delta[3]);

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
/** Opt-in texture resolution and smooth vertex lighting for a detailed mesh. */
void UIScene3D_SetDaylightHour(UIScene3D* scene, float hour);

/** Forward Mode3DAux post/GI/probe/fog/decal params into the GPU mesh post stack. */
void UIScene3D_SetPostFx(UIScene3D* scene, const UIGpuPostFx* fx);

/**
 * Copy the latest Scene3D GPU/soft color buffer into a named UIGpuRT
 * (SubViewport3D real render target). Returns 1 on success.
 */
int UIScene3D_FillSubViewport(UIScene3D* scene, const char* id, int w, int h);

/**
 * Raster the scene from a secondary camera into a named UIGpuRT
 * (own projection + GPU mesh pass — not a blit of the main framebuffer).
 */
int UIScene3D_FillSubViewportCamera(UIScene3D* scene, const char* id, int w, int h,
                                    float camX, float camY, float camZ,
                                    float yawDeg, float pitchDeg, float zoom);

/**
 * Capture ReflectionProbe cubemap from real scene geometry (6 views → GPU cube).
 * Returns 1 if at least one face rasterized.
 */
int UIScene3D_CaptureReflectionProbe(UIScene3D* scene,
                                     float px, float py, float pz,
                                     float radius, float intensity,
                                     float tintR, float tintG, float tintB);

/**
 * Offline-quality lightmap bake: clear, pack UV2 charts, stamp all mesh tris,
 * denoise, save to path (NULL → "mocida_lightmap.mclm"), upload.
 */
int UIScene3D_BakeLightmap(UIScene3D* scene, const char* path);

/** Rebuild directional shadow map from casting meshes + upload. */
int UIScene3D_BakeShadows(UIScene3D* scene);
typedef enum {
    UI_MESH_SURFACE_DEFAULT,
    UI_MESH_SURFACE_TURF,
    UI_MESH_SURFACE_VEHICLE
} UIMeshSurface;

void UIScene3D_SetMeshSurface(UIScene3D* scene, int index, UIMeshSurface surface);
void UIScene3D_SetMeshCutout(UIScene3D* scene, int index);
void UIScene3D_SetMeshDetail(UIScene3D* scene, int index, int mapEdge, int smooth);
UIMesh3D* UIScene3D_MeshAt(UIScene3D* scene, int index);
/** Set a deforming mesh's vertex positions, keeping its previous local pose. */
void UIScene3D_MeshSetVertexFrame(UIMesh3D* mesh, const float* xyz, int vertexCount);
/** Replace a static mesh in place, preserving material, transform and index.
 *  Pass NULL and zero counts to evict it. Failure leaves the old mesh intact. */
int UIScene3D_StreamGeometry(UIScene3D* scene, int index, const float* xyz, int count,
                             const uint32_t* indices, int n, const float* uv, int smooth);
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

/** Stable until ClearColliders or Destroy; returns NULL on allocation failure. */
UICollider3D* UIScene3D_AddCollider(UIScene3D* scene,
                                    float minX, float minY, float minZ,
                                    float maxX, float maxY, float maxZ);
void UIScene3D_ClearColliders(UIScene3D* scene);
int  UIScene3D_ColliderCount(const UIScene3D* scene);

/**
 * Walk-mode / first-person *render hint* + shared state mirror for the engine.
 * Simulation (move/look/jump) lives in the engine (mui-runtime FirstPersonController).
 * `enabled` turns on interior walk lighting; the engine writes camera + these fields.
 */
typedef struct UIFpsController {
    int enabled;        /**< 1 = walkable-interior render hint */
    int paused;         /**< 1 = freeze (menus); engine releases mouse */
    int captured;       /**< relative mouse active (engine-owned) */
    int wantCapture;    /**< request capture (legacy; engine drives capture) */
    float eyeHeight;    /**< cam.y = feetY - eyeHeight (Y grows downward) */
    float radius;       /**< horizontal collision radius */
    float moveSpeed;    /**< units / second (max walk speed) */
    float sprintSpeed;  /**< sprint top speed; <=0 disables */
    float mouseSens;    /**< degrees per pixel */
    float gravity;      /**< +Y accel when airborne */
    float jumpSpeed;    /**< initial -Y velocity on jump */
    float pitchMin;     /**< degrees, typically -89 */
    float pitchMax;     /**< degrees, typically 89 */
    float floorY;       /**< standing feet Y (world) */
    float nearExitZ;    /**< cam.z <= this → nearExit = 1 (0 disables) */
    float vy;           /**< vertical velocity (engine mirror) */
    int grounded;
    int nearExit;       /**< 1 when standing in the exit probe zone */
    int escLatch;       /**< edge detect for uncapture (engine may use) */
    /* --- extended (appended — keep ABI for older bindgen prefixes) --- */
    float vx;           /**< smoothed horizontal velocity X */
    float vz;           /**< smoothed horizontal velocity Z */
    float accel;        /**< acceleration while input aligns with velocity */
    float decel;        /**< deceleration / braking when reversing or stopping */
    float airControl;   /**< airborne accel multiplier [0..1] */
    float stepAccum;    /**< distance walked since last footstep */
    float stepInterval; /**< units between footsteps */
    int stepPulse;      /**< increments on each footstep (Mikasa binds) */
    int surface;        /**< 0=wood 1=carpet (engine zones) */
    int lookSettle;     /**< frames to ignore mouse-look after capture */
    float lookFov;      /**< live FPS vertical FOV degrees (engine writes) */
    float sprintFovMul; /**< sprint FOV multiplier */
    float eyeLive;      /**< smoothed eye height */
    float crouchEye;    /**< crouch eye height; <=0 → 0.58 * eyeHeight */
    int crouching;      /**< 1 while crouch held */
    /* --- legacy intent slots (engine may ignore; kept for ABI) --- */
    float inForward;
    float inStrafe;
    int inSprint;
    int inCrouch;
    int inJump;
    int inUncapture;
    int inCapture;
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
/**
 * Legacy intent feed (ABI). Engine FirstPersonController does not require this.
 */
void UIScene3D_FpsSetInput(UIScene3D* scene,
                           float forward,
                           float strafe,
                           int sprint,
                           int crouch,
                           int jump,
                           int uncapture,
                           int capture);
/** Host-authored footstep surface (0=wood, 1=carpet). Engine sets from scene zones. */
void UIScene3D_FpsSetSurface(UIScene3D* scene, int surface);
/**
 * Enable walk render hint and seed camera eye at (x, floorY-eyeHeight, z).
 * Does not start a C-side controller — the engine owns simulation.
 */
void UIScene3D_EnableFps(UIScene3D* scene, float x, float z, float yawDeg);
void UIScene3D_DisableFps(UIScene3D* scene);
/**
 * Capsule vs solid AABB query (eye-height capsule on XZ).
 * `y` is camera/eye Y; `eye` is eye-to-feet length (Y grows down).
 */
int UIScene3D_CapsuleBlocked(const UIScene3D* scene,
                             float x, float y, float z,
                             float radius, float eye);
/** Push capsule out of overlapping solid AABBs on XZ (several passes). */
void UIScene3D_ResolveCapsuleXZ(UIScene3D* scene,
                                float* x, float y, float* z,
                                float radius, float eye);
/** Legacy no-op — first-person simulation runs in the engine. */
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
