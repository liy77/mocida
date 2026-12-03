#ifndef UIKIT_SCENE3D_H
#define UIKIT_SCENE3D_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <uikit/widget.h>
#include <uikit/color.h>
#include <uikit/shader.h>

/**
 * Native 2.5D / 3D-aux scene widget.
 *
 * Depth-sorted textured sprites, point lights, a simple camera, and an
 * optional Mesh3D triangle list share one API used by Mocidad games and
 * MUI. When a GPU shader library is attached the active program
 * (`hd2d`, `lit_sprite`, `unlit`, or a custom pass) drives lighting;
 * otherwise a CPU approximation keeps the scene readable on software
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
    float perspective;  /**< nonzero enables perspective on the centered viewport */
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
    float* normals;     /**< unit xyz normals or NULL for flat shading */
    float* uvs;         /**< uv uv … or NULL */
    uint32_t* indices;  /**< optional; NULL → triangle list */
    int vertexCount;
    int indexCount;
    float x, y, z;
    float scale;
    UIColor color;
    int visible;
    char* pickId;       /**< owned by the scene */
    float previewYaw;   /**< temporary editor rotation, radians */
    int textureSlot;    /**< 0 when untextured, otherwise texture index + 1 */
    bool cullBackFaces; /**< hide clockwise faces as seen by the camera */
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
/** Computes the target after a pixel pan and a zoom anchored at renderer coordinates x/y. */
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
UIPointLight* UIScene3D_LightAt(UIScene3D* scene, int index);
int           UIScene3D_LightCount(const UIScene3D* scene);

UIMesh3D* UIScene3D_AddMesh(UIScene3D* scene,
                            const float* positions, int vertexCount,
                            const uint32_t* indices, int indexCount);
UIMesh3D* UIScene3D_MeshAt(UIScene3D* scene, int index);
int       UIScene3D_MeshCount(const UIScene3D* scene);
void      UIScene3D_SetMeshPickId(UIScene3D* scene, int index, const char* id);
/** Decode an embedded image, returning a scene-owned texture index or -1. */
int UIScene3D_AddTexture(UIScene3D* scene, const void* bytes, size_t len,
                         bool forceOpaque, float cutoff);
/** Assign a texture and copy one UV pair per existing mesh vertex. */
bool UIScene3D_SetMeshTexture(UIScene3D* scene, int index, int texture, const float* uv);
/** Copy one optional xyz normal per mesh vertex and configure face culling. */
bool UIScene3D_SetMeshSurface(UIScene3D* scene, int index, const float* normals, bool cullBackFaces);
/** Returns a borrowed ID for the frontmost pickable mesh at a renderer position. */
const char* UIScene3D_PickMesh(const UIScene3D* scene, float x, float y);
void        UIScene3D_SetTransformTarget(UIScene3D* scene, int index);
void        UIScene3D_SetGizmoTool(UIScene3D* scene, int tool);
bool        UIScene3D_BeginTransform(UIScene3D* scene, float x, float y);
void        UIScene3D_UpdateTransform(UIScene3D* scene, float x, float y);
const char* UIScene3D_EndTransform(UIScene3D* scene, int* tool, float delta[3]);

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
