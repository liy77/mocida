#ifndef UIKIT_NATIVE_SCENE3D_H
#define UIKIT_NATIVE_SCENE3D_H

#include <stddef.h>
#include <stdint.h>

/* Experimental, SDL-free native mesh target. Not a replacement
 * for UIScene3D or its material/shadow passes. No implicit driver fallback. */
#ifdef __cplusplus
extern "C" {
#endif

typedef struct UINative3D UINative3D;
enum { UI_NATIVE_3D_MAX_VERTICES = 4194304, UI_NATIVE_3D_MAX_INDICES = 12582912 };
typedef enum UINative3DBackend {
    UI_NATIVE_3D_D3D12 = 1,
    UI_NATIVE_3D_VULKAN = 2,
    UI_NATIVE_3D_METAL = 3
} UINative3DBackend;

typedef enum UINative3DWindowKind {
    UI_NATIVE_3D_WINDOW_WIN32 = 1,        /* borrowed HWND in this process */
    UI_NATIVE_3D_WINDOW_METAL_LAYER = 2,  /* attached CAMetalLayer*, not NSView */
    UI_NATIVE_3D_WINDOW_XLIB = 3,         /* UINative3DXlibWindow* */
    UI_NATIVE_3D_WINDOW_WAYLAND = 4       /* UINative3DWaylandWindow* */
} UINative3DWindowKind;

/* Optional Vulkan/Xlib host. Descriptor is borrowed during creation; the
 * actual X11 connection and window must outlive the presenter. Call
 * XInitThreads before the first Xlib call, even in a single-threaded host:
 * a Vulkan implementation is permitted to use Xlib from internal threads. */
typedef struct UINative3DXlibWindow {
    void* display;
    uintptr_t window;
} UINative3DXlibWindow;

/* Optional direct Vulkan/Wayland host. Keep the connection and surface
 * alive until after renderer destruction. The host assigns/configures the
 * surface role and handles the Wayland event loop and buffer scale. While
 * this renderer is attached, no other code may attach buffers to this
 * surface. A configured xdg_toplevel or a wl_subsurface may be used. */
struct wl_display;
struct wl_surface;
typedef struct UINative3DWaylandWindow {
    struct wl_display* display;
    struct wl_surface* surface;
} UINative3DWaylandWindow;

typedef enum UINative3DPresentResult {
    UI_NATIVE_3D_PRESENT_ERROR = 0,
    UI_NATIVE_3D_PRESENT_SUBMITTED = 1,
    UI_NATIVE_3D_PRESENT_SKIPPED = 2
} UINative3DPresentResult;

/* Same attribute order as UI_GPU_LEGACY_VERTEX_FLOATS; positions here are
 * WORLD space, not the legacy preprojected screen positions. */
typedef struct UINative3DVertex {
    float x, y, z;
    float r, g, b;             /* prelit, linear factors */
    float u, v;                /* normalized, bilinear clamp */
} UINative3DVertex;

typedef struct UINative3DMesh {
    const UINative3DVertex* vertices;
    uint32_t vertexCount;
    const uint32_t* indices;    /* triangle list, no primitive restart */
    uint32_t indexCount;
    const uint8_t* rgba;        /* optional tightly packed albedo; NULL = white */
    uint32_t texWidth, texHeight;
    size_t texBytes;
} UINative3DMesh;

typedef enum UINative3DAlphaMode {
    UI_NATIVE_3D_ALPHA_OPAQUE = 0,
    UI_NATIVE_3D_ALPHA_MASK = 1,
    UI_NATIVE_3D_ALPHA_BLEND = 2
} UINative3DAlphaMode;

typedef enum UINative3DBillboard {
    UI_NATIVE_3D_BILLBOARD_NONE = 0,
    UI_NATIVE_3D_BILLBOARD_SCREEN = 1,
    UI_NATIVE_3D_BILLBOARD_Y_AXIS = 2
} UINative3DBillboard;

/* For fixed meshes, center is the world-space sort anchor. For billboards,
 * xyz in the mesh are local XY offsets and center is the world-space anchor.
 * Transparent batches are sorted back-to-front by anchor, not per triangle. */
typedef struct UINative3DDraw {
    uint32_t firstIndex, indexCount, alphaMode, billboard;
    float opacity, alphaCutoff, center[3];
    uint32_t flags;
    float metallic, roughness; /* used only with UI_NATIVE_3D_MATERIAL_PBR */
    float normalScale, occlusionStrength; /* used only with the corresponding map bit */
    uint32_t atlasOrigin, atlasExtent; /* repeat tile: low16 x/W, high16 y/H */
} UINative3DDraw;
enum {
    UI_NATIVE_3D_IGNORE_TEXTURE_ALPHA = 1,
    UI_NATIVE_3D_MATERIAL_PBR = 2,
    /* The atlas then has five equal, vertically stacked planes: base color,
     * metallic/roughness, normal, occlusion, emissive. Same UV in each plane. */
    UI_NATIVE_3D_MAP_METAL_ROUGHNESS = 4,
    UI_NATIVE_3D_MAP_NORMAL = 8,
    UI_NATIVE_3D_MAP_OCCLUSION = 16,
    UI_NATIVE_3D_MAP_EMISSIVE = 32,
    UI_NATIVE_3D_REPEAT_UV = 64
};

typedef struct UINative3DCamera {
    float x, y, z;             /* Mode3DAux FPS: +Y down, looking down -Z */
    float yaw, pitch;          /* degrees */
    float verticalFov;         /* degrees, (1, 179) */
    float nearZ, farZ;         /* positive distances, near < far */
} UINative3DCamera;

/* Use one thread per context. A successful upload copies the caller's
 * inputs before returning; the device transfer can still be queued. Draws
 * observe the latest successful upload. Change camera or dimensions without
 * re-uploading the mesh.
 * Calls return 1 on success, 0 on failure; recreate after GPU failures.
 * Optional error strings are per-thread, valid until the next API call.
 * Readback starts at the top left; RGBA8, stride width * 4, no padding. */
UINative3D* UINative3D_Create(UINative3DBackend backend);
/* Opt in to GPU presentation on a separate context. The host owns the
 * native window, its event loop and resize/lifetime; destroy this context
 * first. All calls on a single thread (the main thread for Apple). A Metal
 * context configures the attached layer; no simultaneous presentation to
 * the same target by other renderers. Xlib hosts must satisfy the
 * UINative3DXlibWindow initialization contract before calling this API.
 * Wayland hosts must satisfy the UINative3DWaylandWindow contract.
 * No implicit backend or SDL fallback. */
UINative3D* UINative3D_CreateForWindow(UINative3DBackend backend, UINative3DWindowKind kind,
                                     void* nativeWindow);
int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh);
/* Extended upload: nonempty draw ranges must partition the index buffer in
 * ascending order. The renderer copies ranges and material data. Opaque and
 * cutout batches write depth; blended batches test it without writing. */
int UINative3D_UploadMaterials(UINative3D* scene, const UINative3DMesh* mesh,
                              const UINative3DDraw* draws, uint32_t drawCount);
/* Optional Direct3D 12 RGB expression, not a full shader program. It can read
 * color, uv and alpha, but cannot override coverage or blending. Null/zero
 * resets to the built-in shader. Other backends reject custom expressions. */
int UINative3D_SetPixelExpression(UINative3D* scene, const char* expression, size_t bytes);
/* Trusted local Direct3D 12 HLSL functions. Stage 0 replaces the clip-space
 * vertex hook; stage 1 replaces the RGB pixel hook. Reset either with
 * null/zero. The stock raster/depth and alpha contracts still apply. */
enum { UI_NATIVE_3D_SHADER_VERTEX = 0, UI_NATIVE_3D_SHADER_PIXEL = 1 };
int UINative3D_SetShaderProgram(UINative3D* scene, uint32_t stage,
                               const char* source, size_t bytes);
/* Choose object anchors (default) or triangle centroids for fixed blended
 * draws. Configure before the first successful upload. This does not solve
 * intersecting triangles or transparency on an individual pixel. */
int UINative3D_SetTriangleSort(UINative3D* scene, int enabled);
/* Select the affine Mode25D mesh projection. Scale is physical pixels per
 * world unit. Zero restores perspective. Uses the same camera pose and a
 * symmetric depth interval [-farZ, farZ] with 0.35 vertical parallax. */
int UINative3D_Set25DScale(UINative3D* scene, float scale);
/* Offscreen contexts only. Synchronous RGBA8 CPU readback. */
int UINative3D_Render(UINative3D* scene, const UINative3DCamera* camera,
                      uint32_t width, uint32_t height, const uint8_t clear[4],
                      uint8_t* rgba, size_t outputBytes);
/* Window contexts only, no CPU readback. Dimensions are physical drawable
 * pixels. Zero extent, stale resize or unavailable drawable may be skipped
 * without losing the context. SUBMITTED is not proof of visible scanout.
 * May wait for frame throttling or resource reuse; not a nonblocking API. */
UINative3DPresentResult UINative3D_Present(UINative3D* scene, const UINative3DCamera* camera,
                                         uint32_t width, uint32_t height, const uint8_t clear[4]);
const char* UINative3D_Error(void);
const char* UINative3D_Adapter(const UINative3D* scene);
/* Query/request hardware MSAA. Default is 1; supported counts may include 2
 * and 4. Changing the count keeps uploaded geometry; resolved output still
 * contains one RGBA8 pixel per output pixel. Unsupported requests leave the
 * active mode unchanged and return 0. */
int UINative3D_SupportsSampleCount(const UINative3D* scene, uint32_t count);
int UINative3D_SetSampleCount(UINative3D* scene, uint32_t count);
void UINative3D_Destroy(UINative3D* scene);

#ifdef __cplusplus
}
#endif
#endif
