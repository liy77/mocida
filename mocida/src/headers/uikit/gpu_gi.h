#ifndef UIKIT_GPU_GI_H
#define UIKIT_GPU_GI_H

/**
 * Mode3DAux GI resources: lightmap atlas (UV2), VoxelGI 3D grid,
 * ReflectionProbe cubemap capture, projective decal texture.
 */

#include <stdint.h>
#include <uikit/gpu_mesh.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    UI_GPU_VOXEL_RES = 32,
    UI_GPU_LIGHTMAP_SIZE = 1024,
    UI_GPU_PROBE_SIZE = 64,
    UI_GPU_SHADOW_SIZE = 768
};

typedef struct UIGpuGI {
    int lightmapDirty;
    int voxelDirty;
    int probeDirty;
    int shadowDirty;
    float voxelOrigin[3];
    float voxelSize; /* world units per voxel */
    float giEnergy;
    float lightmapEnergy;
    float probePos[3];
    float probeIntensity;
    float probeRadius;
    float probeTint[3];
    /* Directional shadow map (light-space). */
    float shadowLightDir[3];
    float shadowOrigin[3];
    float shadowExtent; /* world half-extent mapped to shadow UV */
    float shadowStrength;
    /* Decal projector */
    float decalPos[3];
    float decalSize;
    float decalAxisX[3];
    float decalAxisY[3];
    float decalAxisZ[3];
    float decalColor[4];
    int decalEnabled;
} UIGpuGI;

UIGpuGI* UIGpuGI_State(void);

/** CPU bake: stamp a lit triangle into the lightmap atlas using UV2 (u,v in 0..1). */
void UIGpuGI_LightmapClear(float r, float g, float b);
void UIGpuGI_LightmapStampTri(float u0, float v0, float u1, float v1, float u2, float v2,
                              float r, float g, float b);
void UIGpuGI_LightmapUpload(UIGpuMeshPass* pass);

/** Fill 32³ voxel irradiance from world samples (CPU stamp). */
void UIGpuGI_VoxelClear(float ox, float oy, float oz, float voxelSize);
void UIGpuGI_VoxelStamp(float wx, float wy, float wz, float r, float g, float b, float radius);
void UIGpuGI_VoxelUpload(UIGpuMeshPass* pass);

/**
 * Capture a ReflectionProbe cubemap: 6 faces from probe center.
 * faceRGB[6][3] are sky/ambient per ±X ±Y ±Z; scene samples optional via stamps.
 */
void UIGpuGI_ProbeBegin(float px, float py, float pz, float radius, float intensity,
                        float tintR, float tintG, float tintB);
void UIGpuGI_ProbeStampFace(int face, float r, float g, float b);
void UIGpuGI_ProbeUpload(UIGpuMeshPass* pass);

/** Projective decal albedo (RGBA8). NULL → white 1×1. */
void UIGpuGI_DecalSetTexture(UIGpuMeshPass* pass, const uint8_t* rgba, int w, int h);
void UIGpuGI_DecalSetProjector(float px, float py, float pz, float size,
                               float ax, float ay, float az,
                               float bx, float by, float bz,
                               float cx, float cy, float cz,
                               float r, float g, float b, float a);

/** Sync VoxelGI / lightmap / probe / decal GPU resources from Play post-FX. */
void UIGpuGI_ApplyFromPostFx(const UIGpuPostFx* fx);

/** Persist UV2 lightmap atlas (raw RGBA8). Returns 1 on success. */
int UIGpuGI_LightmapSave(const char* path);
int UIGpuGI_LightmapLoad(const char* path);
/** Bilateral-ish denoise on the CPU lightmap before upload. */
void UIGpuGI_LightmapDenoise(void);

/** Multi-bounce irradiance gather, then rebuild SDF in alpha. */
void UIGpuGI_VoxelBounce(int passes);
/** Rebuild voxel alpha as normalized SDF (0 solid … 1 empty far). */
void UIGpuGI_VoxelRebuildSDF(void);

/** Directional light-space shadow map (768²). */
void UIGpuGI_ShadowBegin(float dirX, float dirY, float dirZ,
                         float ox, float oy, float oz, float extent, float strength);
void UIGpuGI_ShadowStampDepth(float wx, float wy, float wz); /* fallback only */
/** Upload a GPU-rasterized light-space depth buffer (R channel = depth 0..1). */
void UIGpuGI_ShadowUploadFromPixels(const uint32_t* rgba, int w, int h);
void UIGpuGI_ShadowUpload(UIGpuMeshPass* pass);

/** Write a captured cubemap face (RGBA8 w×h, typically 64). */
void UIGpuGI_ProbeCaptureFacePixels(int face, const uint32_t* rgba, int w, int h);

/** Reset offline UV2 packer (call before baking all meshes). */
void UIGpuGI_LightmapPackBegin(void);
/**
 * Unwrap mesh into normal-based UV islands, pack into lightmap atlas.
 * Writes per-vertex UV2 into outUv2 (vertexCount*2). Returns chart count.
 */
int UIGpuGI_LightmapUnwrapPackMesh(int meshIndex,
                                   const float* positions, const float* normals,
                                   const float* uvs, int vertexCount,
                                   const uint32_t* indices, int indexCount,
                                   float* outUv2);
/** Legacy grid chart (prefer UnwrapPackMesh). */
void UIGpuGI_LightmapAllocChart(int meshIndex, float* u0, float* v0, float* u1, float* v1);

#ifdef __cplusplus
}
#endif

#endif /* UIKIT_GPU_GI_H */
