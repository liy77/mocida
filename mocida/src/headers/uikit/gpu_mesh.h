#ifndef UIKIT_GPU_MESH_H
#define UIKIT_GPU_MESH_H

/**
 * Offscreen GPU mesh pass — depth + albedo atlas sample (Godot-like),
 * plus framebuffer post-FX (SSAO/SSR/bloom/DOF/tonemap) and named RTs.
 */

#include <uikit/gpu.h>
#include <SDL3/SDL.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UIGpuMeshPass UIGpuMeshPass;
typedef struct SDL_GPUTexture SDL_GPUTexture;
typedef struct UIGpuRT UIGpuRT;

/** GPU framebuffer post / env params (Mode3DAux WorldEnvironment + volumes). */
typedef struct UIGpuPostFx {
    float exposure;
    int tonemap_mode; /* 0 linear, 1 reinhard, 2 aces, 3 filmic */
    float bloom;
    float ssao;
    float ssr;
    float dof_near;
    float dof_far;
    float fog_density;
    float fog_r, fog_g, fog_b;
    float gi_boost;
    float probe_x, probe_y, probe_z, probe_radius;
    float probe_r, probe_g, probe_b, probe_intensity;
    float decal_x, decal_y, decal_z, decal_size;
    float decal_r, decal_g, decal_b, decal_a;
    float cam_x, cam_y, cam_z, cam_far;
    int enabled;
} UIGpuPostFx;

UIGpuMeshPass* UIGpuMesh_Ensure(void);
int UIGpuMesh_IsReady(const UIGpuMeshPass* pass);
int UIGpuMesh_UsesMaterialPipeline(const UIGpuMeshPass* pass);
/* Material: xyz rgb uv albedoTile normalTile world prevClip smoothN uv2 metalRough = 29. */
enum { UI_GPU_LEGACY_VERTEX_FLOATS = 8, UI_GPU_MATERIAL_VERTEX_FLOATS = 29 };
/* The most recent material pass's single-sample RG16F velocity texture, in NDC.
   Borrowed until the next render, resize, or shutdown. */
SDL_GPUTexture* UIGpuMesh_MotionTexture(const UIGpuMeshPass* pass);
/* Scene-only spatial upscaler: 0 native, 1 FSR 1 Quality, 2 FSR 1 Balanced. */
int UIGpuMesh_FsrAvailable(void);
void UIGpuMesh_SetFsrMode(int mode);
/* On the render thread, supply up to 240 world primitives, each eight floats:
 * min XYZ, max XYZ, positive material tag, shape (0 box, 1 ellipsoid).
 * Zero count clears. Invalid input returns zero and retains the previous scene. */
int UIGpuMesh_SetRayScene(const float *items, int count);
void UIGpuMesh_SetRayTracing(int enabled);
/* Frame time in seconds, positions and walking plane in centimetres. */
void UIGpuMesh_WaterStep(const void *scene, int pulse, int grounded, float x, float z, float floorY, float time);
const char* UIGpuMesh_Status(const UIGpuMeshPass* pass);

/** Push WorldEnvironment / probe / fog / decal / GI into the GPU post stack. */
void UIGpuMesh_SetPostFx(const UIGpuPostFx* fx);
int UIGpuMesh_PostFxReady(void);

/** Reset albedo atlas slot table when MOCIDA_ATLAS_CLEAR=1 (else persistent). */
void UIGpuMesh_AtlasBegin(UIGpuMeshPass* pass);

/** Active texture-atlas scope (house vs ContinuousWorld districts). */
int UIGpuMesh_CurrentScope(void);

/**
 * Switch atlas scope. Clears the CPU/GPU atlas tile table so district/house
 * remounts do not keep a 4096² residency forever across worlds.
 */
void UIGpuMesh_SelectScope(int scope);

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
 * When post-FX is enabled and ready, runs GPU SSAO/SSR/bloom/DOF/tonemap/fog.
 */
int UIGpuMesh_RasterScreenTris(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount,
                               float farZ, const float frame[12]);

/** Like RasterScreenTris, with a sorted translucent suffix after opaqueVerts.
 *  Translucent vertices carry opacity in the reserved negative roughness/UV
 *  encoding used by Scene3D. The old entry point remains opaque-only. */
int UIGpuMesh_RasterScreenTrisAlpha(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount, int opaqueVerts,
                               float farZ, const float frame[12]);

/**
 * Named offscreen render target for SubViewport3D (real RGBA buffer).
 * RasterToRT fills pixels; caller composites / samples as needed.
 */
UIGpuRT* UIGpuRT_Acquire(const char* id, int w, int h);
const uint32_t* UIGpuRT_Pixels(const UIGpuRT* rt);
int UIGpuRT_Width(const UIGpuRT* rt);
int UIGpuRT_Height(const UIGpuRT* rt);
int UIGpuMesh_RasterToRT(UIGpuMeshPass* pass, UIGpuRT* rt,
                         const float* verts, int vertCount,
                         float farZ, const float frame[12]);

/**
 * GPU light-space depth pass: raster `verts` (legacy xyz rgb uv already in
 * light NDC pixel space) into the pass shadow map (size×size). No CPU stamp.
 * Returns 1 on success; shadowTex is bound for the next material frame.
 */
int UIGpuMesh_RasterShadowDepth(UIGpuMeshPass* pass, int size,
                                const float* verts, int vertCount, float farZ);

/** Hot-reload material fragment SPIR-V (ShaderGraph3D compile). Recreates pipeline. */
int UIGpuMesh_ReloadMaterialFrag(const char* fragSpvPath);

void UIGpuMesh_Shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* UIKIT_GPU_MESH_H */
