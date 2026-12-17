#ifndef UIKIT_NATIVE_SCENE3D_MESH_H
#define UIKIT_NATIVE_SCENE3D_MESH_H

/* Optional adapter for an existing, SDL-linked host. Do NOT include in the
 * standalone native library. This packs selected, opaque UIMesh3D geometry,
 * not a UIScene3D: there is no implicit shader, lighting or scene fallback. */
#include <uikit/native_scene3d.h>
#include <uikit/scene3d.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Caller-owned staging buffers. Set both counts to zero to start a new batch.
 * The arrays must not overlap the input mesh or each other. */
typedef struct UINative3DFlatBatch {
    UINative3DVertex* vertices;
    uint32_t vertexCapacity;
    uint32_t* indices;
    uint32_t indexCapacity;
    uint32_t vertexCount, indexCount;
} UINative3DFlatBatch;

/* Color is used as prelit RGB. Reject non-flat mesh state rather than silently
 * losing effects. On failure, committed counts and data remain unchanged; the
 * unused suffix may contain scratch data. No allocation or ownership change. */
static inline int UINative3D_AppendFlatMesh(UINative3DFlatBatch* batch, const UIMesh3D* m) {
    if (!batch || !batch->vertices || !batch->indices || !m || !m->positions ||
        !m->visible || m->vertexCount < 3 || m->indexCount < 0 ||
        (m->indices != NULL) != (m->indexCount > 0)) return 0;
    const uint32_t nv = (uint32_t)m->vertexCount;
    const uint32_t ni = m->indices ? (uint32_t)m->indexCount : nv;
    if (ni % 3 || nv > UI_NATIVE_3D_MAX_VERTICES || ni > UI_NATIVE_3D_MAX_INDICES ||
        batch->vertexCount > UI_NATIVE_3D_MAX_VERTICES - nv ||
        batch->indexCount > UI_NATIVE_3D_MAX_INDICES - ni ||
        batch->vertexCount + nv > batch->vertexCapacity ||
        batch->indexCount + ni > batch->indexCapacity) return 0;
    if (m->castsShadow || m->cullBackFaces || m->color.a != 1 || m->metallic != 0 ||
        m->roughness != .5f || m->ao != 1 || m->normalScale != 1 ||
        m->color.r < 0 || m->color.r > 255 || m->color.g < 0 || m->color.g > 255 ||
        m->color.b < 0 || m->color.b > 255 || m->albedoPath || m->albedo || m->albedoSurf ||
        m->normalPath || m->normalSurf || m->roughPath || m->roughSurf || m->aoPath ||
        m->aoSurf || m->lightmapUvs || m->normals || m->tangents || m->previousVertices ||
        m->previewYaw != 0 || m->textureSlot || m->mrSlot || m->normalSlot || m->aoSlot) return 0;
    for (uint32_t i = 0; i < ni; ++i) {
        const uint32_t local = m->indices ? m->indices[i] : i;
        if (local >= nv) return 0;
        batch->indices[batch->indexCount + i] = batch->vertexCount + local;
    }

    /* Same scale -> roll -> pitch -> yaw -> translate as MeshVertView in
     * scene3d.c (game path; editor preview transforms are not accepted). */
    const float rad = 0.01745329252f;
    const float cr = cosf(m->roll * rad), sr = sinf(m->roll * rad);
    const float cp = cosf(m->pitch * rad), sp = sinf(m->pitch * rad);
    const float cy = cosf(m->yaw * rad), sy = sinf(m->yaw * rad);
    for (uint32_t i = 0; i < nv; ++i) {
        const float* p = m->positions + 3 * i;
        const float x = p[0] * m->scale, y = p[1] * m->scale, z = p[2] * m->scale;
        const float rx = x * cr - y * sr, ry = x * sr + y * cr;
        const float py = ry * cp - z * sp, pz = ry * sp + z * cp;
        UINative3DVertex* v = batch->vertices + batch->vertexCount + i;
        v->x = rx * cy + pz * sy + m->x;
        v->y = py + m->y;
        v->z = -rx * sy + pz * cy + m->z;
        v->r = m->color.r / 255.f;
        v->g = m->color.g / 255.f;
        v->b = m->color.b / 255.f;
        v->u = m->uvs ? m->uvs[2 * i] : 0;
        v->v = m->uvs ? m->uvs[2 * i + 1] : 0;
        if (!isfinite(v->x) || !isfinite(v->y) || !isfinite(v->z) ||
            !isfinite(v->u) || !isfinite(v->v)) return 0;
    }
    batch->vertexCount += nv;
    batch->indexCount += ni;
    return 1;
}

static inline int UINative3D_UploadFlatBatch(UINative3D* target, const UINative3DFlatBatch* batch) {
    if (!batch || batch->vertexCount > batch->vertexCapacity ||
        batch->indexCount > batch->indexCapacity) return 0;
    const UINative3DMesh mesh = {batch->vertices, batch->vertexCount, batch->indices,
                                 batch->indexCount, NULL, 0, 0, 0};
    return UINative3D_Upload(target, &mesh);
}

#ifdef __cplusplus
}
#endif
#endif
