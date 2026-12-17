#ifndef UIKIT_NATIVE_SCENE3D_H
#define UIKIT_NATIVE_SCENE3D_H

#include <stddef.h>
#include <stdint.h>

/* Experimental, synchronous, SDL-free opaque mesh target. Not a replacement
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
int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh);
int UINative3D_Render(UINative3D* scene, const UINative3DCamera* camera,
                      uint32_t width, uint32_t height, const uint8_t clear[4],
                      uint8_t* rgba, size_t outputBytes);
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
