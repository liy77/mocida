#ifndef UIKIT_NATIVE_SCENE3D_H
#define UIKIT_NATIVE_SCENE3D_H

#include <stddef.h>
#include <stdint.h>

/* Experimental, SDL-free opaque mesh target. Not a replacement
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

typedef struct UINative3DCamera {
    float x, y, z;             /* Mode3DAux FPS: +Y down, looking down -Z */
    float yaw, pitch;          /* degrees */
    float verticalFov;         /* degrees, (1, 179) */
    float nearZ, farZ;         /* positive distances, near < far */
} UINative3DCamera;

/* Use one thread per context. A successful upload owns a GPU copy of its
 * inputs. Change the camera or dimensions without re-uploading the mesh.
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
/* Before the first upload, replace either graphics stage. NULL keeps the
 * built-in stage. D3D12 accepts SM5.1 HLSL vertMain and fragMain. */
int UINative3D_SetShaderPass(UINative3D* scene, const char* vertex, const char* fragment);
/* D3D12. After upload and SetEffects, optionally override individual draw
 * ranges in one shared depth pass. Ranges are sorted, disjoint triangle lists,
 * cannot span the opaque boundary, and expire on the next geometry upload.
 * Missing ranges use the scene shader. Sources are borrowed for the call. */
typedef struct UINative3DMaterialPass {
    uint32_t first, count;
    const char *vertex, *fragment;
} UINative3DMaterialPass;
int UINative3D_SetMaterialPasses(UINative3D* scene, uint32_t count,
                                  const UINative3DMaterialPass* passes);
/* Each stage has 12 floats and an optional fragment source. */
int UINative3D_SetPostChain(UINative3D*, uint32_t count, const float* params, const char* const* sources);
/* After upload: 30 float4 camera/post/light rows (see effects.hlsl) and one
 * float4 per vertex: alpha, cutout threshold, roughness and metallic.
 * Submit opaque indices first, then sorted translucent triangle indices. */
/* Extended stream adds four UV pairs for normal, metallic/roughness,
 * occlusion and emissive charts. Zero UV means absent. */
void UINative3D_SetMediaFrame(UINative3D*, uint32_t frame);
/* D3D12 sequential lists. Build the next directional shadow map on device.
 * All opaque vertices are included, plus up to 500000 untextured caster
 * triangles (nine floats per triangle). Pass NULL,0 for no extras.
 * On success the NEXT SetMappedEffects expects only the four projection
 * and filter rows followed immediately by optional reflection records.
 * On failure submit the normal CPU depth map packet. */
int UINative3D_SetGpuShadow(UINative3D*, const float* xyz, uint32_t casterTriangleCount);
/* D3D12 built-in materials. World plane N.xyz, d with the camera on the positive side.
 * Pass NULL to disable. Material surface codes -901 and -902 denote water and glass. */
int UINative3D_SetReflectionPlane(UINative3D*, const float* plane);
/* D3D12. Options: HDR exposure, noise, mist, shutter, rain, warmth, sky
   rotation (turns), film grain. Map: 512x256 linear RGBA32F equirectangular
   radiance, or NULL with zero pixels to retain the current panorama. */
int UINative3D_SetAtmosphere(UINative3D*, const float* options8, const float* map, uint32_t pixels);
/* D3D12. Optional hint for the NEXT SetMappedEffects on the same scene.
 * Pass sorted, disjoint (first, count) pairs in float4 rows, with the first
 * depth sample at row 4. Include all changes since the previous successful
 * shadow submission. NULL/0 retains the depth plane. Basis, filtering and
 * reflection records are always updated. The full tree must still be valid:
 * when the light projection changes the hint is ignored. */
int UINative3D_SetShadowRanges(UINative3D*, const uint32_t* pairs, uint32_t numRanges);
/* D3D12, after SetMappedEffects on an identity triangle list. Submit
 * opaque triangles in this order independent of their resident offsets.
 * Pairs (first vertex, vertex count) must partition [0, opaque) exactly.
 * No custom shaders. Translucent order is unchanged. The next geometry
 * upload/update or change of opacity boundary restores physical order. */
int UINative3D_SetOpaqueOrder(UINative3D*, const uint32_t* pairs, uint32_t numRanges);
/* D3D12, after SetMappedEffects. Sorted, disjoint opaque triangle spans in
 * vertex units. Each pose is translation XYZ, 1, then (sin,cos) for yaw,
 * pitch and roll. Positions are pre-scaled. Empty clears all transforms.
 * Reapply after each geometry or mapped effects update. */
typedef struct UINative3DRigidRange {
    uint32_t first, count;
    float pose[10];
} UINative3DRigidRange;
int UINative3D_SetRigidRanges(UINative3D*, const UINative3DRigidRange*, uint32_t numRanges);
// After mapped effects and rigid ranges, optionally overlay one disjoint opaque
// triangle span. Packet: count uint32 indices, then points records of six
// float32 values (world XYZ, encoded smooth normal XYZ). Copied synchronously.
// Replaced by the next geometry, effects or rigid range submission.
int UINative3D_SetIndexedPose(UINative3D* scene,uint32_t first,uint32_t count,const uint32_t* data,uint32_t points);
int UINative3D_SetMappedEffects(UINative3D*, const float data[120], const float* material,
    uint32_t vertexCount, uint32_t opaqueIndexCount, const float* tree, uint32_t rows);
int UINative3D_SetEffects(UINative3D*, const float data[120], const float* material,
                          uint32_t vertexCount, uint32_t opaqueIndexCount, const float* tree, uint32_t rows);
/* Refresh a triangle list without re-uploading the atlas. */
int UINative3D_UpdateGeometry(UINative3D* scene, const UINative3DMesh* mesh);
/* D3D12 identity triangle lists, after a full upload and SetMappedEffects.
 * Each sorted disjoint pair is (first vertex, vertex count), aligned to
 * triangles. Include every newly appended vertex. NULL/0 keeps the existing
 * prefix. The atlas stays resident; index values are implicitly 0..count-1.
 * Next call SetMappedEffects to refresh the same ranges of the material
 * stream and the entire light/shadow packet before rendering. Only bytes
 * inside the ranges are read from vertices and material. */
int UINative3D_UpdateRanges(UINative3D*, const UINative3DMesh*, const uint32_t* pairs, uint32_t numRanges);
/* Replace rectangular regions of the resident RGBA atlas. Rectangles are
 * x, y, width, height texels in a complete source atlas of identical size. */
int UINative3D_UpdateTexture(UINative3D*, const UINative3DMesh*, const uint32_t* boxes, uint32_t numBoxes);
int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh);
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
/* D3D12 only. Call on the rendering thread before/after an offscreen frame.
 * Intermediate pixels are optional packed ARGB, consumed at most once. */
#ifdef _WIN32
void UINative3D_BeginTemporalFrame(int reset);
int UINative3D_TakeIntermediate(uint32_t* argb, size_t count);
#endif
void UINative3D_Destroy(UINative3D* scene);

#ifdef __cplusplus
}
#endif
#endif
