#ifndef UIKIT_GPU_MESH_H
#define UIKIT_GPU_MESH_H

/**
 * Offscreen GPU mesh pass — depth + albedo atlas sample (Godot-like).
 */

#include <uikit/gpu.h>
#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UIGpuMeshPass UIGpuMeshPass;

UIGpuMeshPass* UIGpuMesh_Ensure(void);
int UIGpuMesh_IsReady(const UIGpuMeshPass* pass);
const char* UIGpuMesh_Status(const UIGpuMeshPass* pass);

/** Reset per-frame albedo atlas slot table (call before collecting verts). */
void UIGpuMesh_AtlasBegin(UIGpuMeshPass* pass);

/**
 * Reserve an atlas tile for this surface (or white if NULL).
 * Returns slot index >= 0.
 */
int UIGpuMesh_AtlasAcquire(UIGpuMeshPass* pass, SDL_Surface* surf);

/** Map local UV into atlas tile UV for a slot. */
void UIGpuMesh_AtlasMapUV(UIGpuMeshPass* pass, int slot,
                          float u, float v, float* outU, float* outV);

/**
 * Raster screen-space tris into outRgba.
 * verts: x,y,z, r,g,b, u,v  (u,v already atlas-mapped).
 * Uploads albedo atlas, samples in fragment shader.
 */
int UIGpuMesh_RasterScreenTris(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount,
                               float farZ);

void UIGpuMesh_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* UIKIT_GPU_MESH_H */
