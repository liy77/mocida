/* Private bridge from Scene3D's camera-space renderer to world-space shadows. */
#ifndef UI_GPU_VSM_H
#define UI_GPU_VSM_H

#include <uikit/gpu_mesh.h>
#include <uikit/scene3d.h>

typedef struct {
    const float* geometry;
    float x, y, z, scale;
    float cy, sy, cp, sp, cr, sr;
} UIMeshPose;

static inline void MeshPoseWorld(const UIMeshPose* pose, uint32_t idx, float* x, float* y, float* z) {
    const float* p = pose->geometry + (size_t)idx * 3;
    float lx = p[0] * pose->scale, ly = p[1] * pose->scale, lz = p[2] * pose->scale;
    float rx = lx * pose->cr - ly * pose->sr, ry = lx * pose->sr + ly * pose->cr;
    float py = ry * pose->cp - lz * pose->sp, pz = ry * pose->sp + lz * pose->cp;
    *x = rx * pose->cy + pz * pose->sy + pose->x;
    *y = py + pose->y;
    *z = -rx * pose->sy + pz * pose->cy + pose->z;
}

typedef struct {
    const UIScene3D* source;
    const UIMesh3D* (*meshAt)(const UIScene3D*, int);
    const UIMeshPose* poses;
    int count;
    float projection[6];
} UIGpuShadowScene;

bool UIGpuMesh_VsmEnabled(const UIGpuMeshPass* pass);
int UIGpuMesh_RasterScene(UIGpuMeshPass* pass, uint32_t* outRgba, int w, int h,
                          const float* verts, int vertCount, int opaqueVerts, float farZ,
                          const float frame[12], const UIGpuShadowScene* scene);
#endif
