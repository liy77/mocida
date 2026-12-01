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
typedef struct SDL_GPUTexture SDL_GPUTexture;

UIGpuMeshPass* UIGpuMesh_Ensure(void);
int UIGpuMesh_IsReady(const UIGpuMeshPass* pass);
int UIGpuMesh_UsesMaterialPipeline(const UIGpuMeshPass* pass);
enum { UI_GPU_LEGACY_VERTEX_FLOATS = 8, UI_GPU_MATERIAL_VERTEX_FLOATS = 25 };
/* The most recent material pass's single-sample RG16F velocity texture, in NDC.
   Borrowed until the next render, resize, or shutdown. */
SDL_GPUTexture* UIGpuMesh_MotionTexture(const UIGpuMeshPass* pass);
/* Scene-only spatial upscaler: 0 native, 1 FSR 1 Quality, 2 FSR 1 Balanced. */
int UIGpuMesh_FsrAvailable(void);
void UIGpuMesh_SetFsrMode(int mode);
const char* UIGpuMesh_Status(const UIGpuMeshPass* pass);

/** Reset per-frame albedo atlas slot table (call before collecting verts). */
void UIGpuMesh_AtlasBegin(UIGpuMeshPass* pass);

/**
 * Reserve an atlas tile for this surface (or white if NULL).
 * Returns slot index >= 0.
 */
int UIGpuMesh_AtlasAcquire(UIGpuMeshPass* pass, SDL_Surface* surf);

/** Existing atlas slot for an asset path, or -1 if not uploaded yet. */
int UIGpuMesh_AtlasFind(UIGpuMeshPass* pass, const char* assetPath);

/* Material shader receives UVs unwrapped plus per-material atlas bounds. */
void UIGpuMesh_AtlasTile(UIGpuMeshPass* pass, int slot, float out[4]);
/** Map local UV into atlas tile UV for a legacy slot. */
void UIGpuMesh_AtlasMapUV(UIGpuMeshPass* pass, int slot,
                          float u, float v, float* outU, float* outV);

/**
 * Raster screen-space tris into outRgba.
 * Legacy vertex: xyz, rgb, atlas uv. Material vertex: xyz, rgb, local uv,
 * albedo tile, normal tile, world xyz, previous homogeneous xyw.
 * Frame parameters: camera xyz, first light intensity, render mode, diagnostics.
 */
int UIGpuMesh_RasterScreenTris(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount,
                               float farZ, const float frame[12]);

void UIGpuMesh_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* UIKIT_GPU_MESH_H */
