#include <uikit/gpu_gi.h>
#include <uikit/gpu_mesh.h>
#include <uikit/debug.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Internal handles live on the mesh pass via accessors implemented in gpu.c. */
extern SDL_GPUDevice* UIGpuMesh_Device(UIGpuMeshPass* pass);
extern SDL_GPUTexture** UIGpuMesh_LightmapTexPtr(UIGpuMeshPass* pass);
extern SDL_GPUTexture** UIGpuMesh_VoxelTexPtr(UIGpuMeshPass* pass);
extern SDL_GPUTexture** UIGpuMesh_ProbeTexPtr(UIGpuMeshPass* pass);
extern SDL_GPUTexture** UIGpuMesh_DecalTexPtr(UIGpuMeshPass* pass);
extern SDL_GPUTexture** UIGpuMesh_ShadowTexPtr(UIGpuMeshPass* pass);
extern SDL_GPUSampler* UIGpuMesh_Sampler(UIGpuMeshPass* pass);

static UIGpuGI g_gi;
static uint8_t g_lightmapCpu[UI_GPU_LIGHTMAP_SIZE * UI_GPU_LIGHTMAP_SIZE * 4];
static uint8_t g_voxelCpu[UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES * 4];
static uint8_t g_probeCpu[6 * UI_GPU_PROBE_SIZE * UI_GPU_PROBE_SIZE * 4];
static uint8_t g_shadowCpu[UI_GPU_SHADOW_SIZE * UI_GPU_SHADOW_SIZE * 4];
static int g_lightmapPersistOk;
static int g_probeCaptured;
static int g_chartCursor;

UIGpuGI* UIGpuGI_State(void) { return &g_gi; }

void UIGpuGI_LightmapClear(float r, float g, float b) {
    uint8_t R = (uint8_t)(fminf(fmaxf(r, 0.f), 1.f) * 255.f);
    uint8_t G = (uint8_t)(fminf(fmaxf(g, 0.f), 1.f) * 255.f);
    uint8_t B = (uint8_t)(fminf(fmaxf(b, 0.f), 1.f) * 255.f);
    for (int i = 0; i < UI_GPU_LIGHTMAP_SIZE * UI_GPU_LIGHTMAP_SIZE; ++i) {
        g_lightmapCpu[i * 4 + 0] = R;
        g_lightmapCpu[i * 4 + 1] = G;
        g_lightmapCpu[i * 4 + 2] = B;
        g_lightmapCpu[i * 4 + 3] = 255;
    }
    g_gi.lightmapDirty = 1;
}

static void lightmap_plot(int x, int y, float r, float g, float b) {
    if (x < 0 || y < 0 || x >= UI_GPU_LIGHTMAP_SIZE || y >= UI_GPU_LIGHTMAP_SIZE) return;
    int i = (y * UI_GPU_LIGHTMAP_SIZE + x) * 4;
    g_lightmapCpu[i + 0] = (uint8_t)fminf(255.f, g_lightmapCpu[i + 0] * 0.35f + r * 255.f * 0.65f);
    g_lightmapCpu[i + 1] = (uint8_t)fminf(255.f, g_lightmapCpu[i + 1] * 0.35f + g * 255.f * 0.65f);
    g_lightmapCpu[i + 2] = (uint8_t)fminf(255.f, g_lightmapCpu[i + 2] * 0.35f + b * 255.f * 0.65f);
    g_lightmapCpu[i + 3] = 255;
}

void UIGpuGI_LightmapStampTri(float u0, float v0, float u1, float v1, float u2, float v2,
                              float r, float g, float b) {
    int x0 = (int)(u0 * (UI_GPU_LIGHTMAP_SIZE - 1));
    int y0 = (int)(v0 * (UI_GPU_LIGHTMAP_SIZE - 1));
    int x1 = (int)(u1 * (UI_GPU_LIGHTMAP_SIZE - 1));
    int y1 = (int)(v1 * (UI_GPU_LIGHTMAP_SIZE - 1));
    int x2 = (int)(u2 * (UI_GPU_LIGHTMAP_SIZE - 1));
    int y2 = (int)(v2 * (UI_GPU_LIGHTMAP_SIZE - 1));
    int minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    minx = minx < 0 ? 0 : minx;
    miny = miny < 0 ? 0 : miny;
    maxx = maxx >= UI_GPU_LIGHTMAP_SIZE ? UI_GPU_LIGHTMAP_SIZE - 1 : maxx;
    maxy = maxy >= UI_GPU_LIGHTMAP_SIZE ? UI_GPU_LIGHTMAP_SIZE - 1 : maxy;
    float area = (float)(x0 * (y1 - y2) + x1 * (y2 - y0) + x2 * (y0 - y1));
    if (fabsf(area) < 1e-3f) return;
    for (int y = miny; y <= maxy; ++y) {
        for (int x = minx; x <= maxx; ++x) {
            float w0 = (float)(x * (y1 - y2) + x1 * (y2 - y) + x2 * (y - y1)) / area;
            float w1 = (float)(x0 * (y - y2) + x * (y2 - y0) + x2 * (y0 - y)) / area;
            float w2 = 1.f - w0 - w1;
            if (w0 >= 0.f && w1 >= 0.f && w2 >= 0.f) lightmap_plot(x, y, r, g, b);
        }
    }
    g_gi.lightmapDirty = 1;
}

/* Reuse GI GPU textures + one staging transfer across dirty uploads.
 * The old path Release+Create'd a texture (and a transfer buffer) on every
 * Lightmap/Voxel/Shadow upload. Play stamps those every frame, and under
 * D3D12 deferred destroys that piled up to ~16GB in seconds. */
typedef struct {
    SDL_GPUTexture* tex;
    int w, h, layers;
    SDL_GPUTextureType type;
} GiTexSlot;

static GiTexSlot g_texSlots[8];
static SDL_GPUTransferBuffer* g_giUpload;
static SDL_GPUDevice* g_giUploadDev;
static Uint32 g_giUploadBytes;

static GiTexSlot* gi_slot_for(SDL_GPUTexture* tex) {
    if (!tex) return NULL;
    for (int i = 0; i < 8; i++) {
        if (g_texSlots[i].tex == tex) return &g_texSlots[i];
    }
    return NULL;
}

static GiTexSlot* gi_slot_claim(SDL_GPUTexture* tex) {
    GiTexSlot* s = gi_slot_for(tex);
    if (s) return s;
    for (int i = 0; i < 8; i++) {
        if (!g_texSlots[i].tex) {
            g_texSlots[i].tex = tex;
            return &g_texSlots[i];
        }
    }
    g_texSlots[0].tex = tex;
    return &g_texSlots[0];
}

static void gi_slot_clear(SDL_GPUTexture* tex) {
    GiTexSlot* s = gi_slot_for(tex);
    if (s) SDL_zero(*s);
}

static SDL_GPUTransferBuffer* gi_staging(SDL_GPUDevice* dev, Uint32 bytes) {
    if (!dev || bytes < 1) return NULL;
    if (g_giUpload && g_giUploadDev == dev && g_giUploadBytes >= bytes)
        return g_giUpload;
    if (g_giUpload && g_giUploadDev) {
        SDL_ReleaseGPUTransferBuffer(g_giUploadDev, g_giUpload);
        g_giUpload = NULL;
        g_giUploadBytes = 0;
        g_giUploadDev = NULL;
    }
    SDL_GPUTransferBufferCreateInfo tbi;
    SDL_zero(tbi);
    tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tbi.size = bytes;
    g_giUpload = SDL_CreateGPUTransferBuffer(dev, &tbi);
    if (!g_giUpload) return NULL;
    g_giUploadDev = dev;
    g_giUploadBytes = bytes;
    return g_giUpload;
}

static int upload_rgba2d(SDL_GPUDevice* dev, SDL_GPUTexture** texPtr, int w, int h,
                         const uint8_t* rgba, SDL_GPUTextureType type, int layers) {
    if (!dev || !texPtr || !rgba || w < 1 || h < 1) return 0;
    if (type == SDL_GPU_TEXTURETYPE_CUBE) layers = 6;
    const int depthOrLayers = type == SDL_GPU_TEXTURETYPE_3D ? layers
        : type == SDL_GPU_TEXTURETYPE_CUBE ? 6 : 1;

    if (*texPtr) {
        GiTexSlot* s = gi_slot_for(*texPtr);
        const int same = s
            && s->w == w && s->h == h
            && s->layers == depthOrLayers
            && s->type == type;
        if (!same) {
            gi_slot_clear(*texPtr);
            SDL_ReleaseGPUTexture(dev, *texPtr);
            *texPtr = NULL;
        }
    }
    if (!*texPtr) {
        SDL_GPUTextureCreateInfo info;
        SDL_zero(info);
        info.type = type;
        info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        if (type == SDL_GPU_TEXTURETYPE_2D) {
            info.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        }
        info.width = (Uint32)w;
        info.height = (Uint32)h;
        info.layer_count_or_depth = (Uint32)depthOrLayers;
        info.num_levels = 1;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        *texPtr = SDL_CreateGPUTexture(dev, &info);
        if (!*texPtr) return 0;
        GiTexSlot* s = gi_slot_claim(*texPtr);
        s->w = w;
        s->h = h;
        s->layers = depthOrLayers;
        s->type = type;
    }

    const Uint32 bytes = (Uint32)w * (Uint32)h * (Uint32)depthOrLayers * 4u;
    SDL_GPUTransferBuffer* up = gi_staging(dev, bytes);
    if (!up) return 0;
    void* map = SDL_MapGPUTransferBuffer(dev, up, false);
    if (!map) return 0;
    memcpy(map, rgba, bytes);
    SDL_UnmapGPUTransferBuffer(dev, up);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) return 0;
    SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
    if (!cp) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    if (type == SDL_GPU_TEXTURETYPE_3D) {
        SDL_GPUTextureTransferInfo xfer; SDL_zero(xfer);
        xfer.transfer_buffer = up;
        xfer.pixels_per_row = (Uint32)w;
        xfer.rows_per_layer = (Uint32)h;
        SDL_GPUTextureRegion reg; SDL_zero(reg);
        reg.texture = *texPtr;
        reg.w = (Uint32)w; reg.h = (Uint32)h; reg.d = (Uint32)depthOrLayers;
        SDL_UploadToGPUTexture(cp, &xfer, &reg, false);
    } else if (type == SDL_GPU_TEXTURETYPE_CUBE) {
        for (int face = 0; face < 6; ++face) {
            SDL_GPUTextureTransferInfo xfer; SDL_zero(xfer);
            xfer.transfer_buffer = up;
            xfer.offset = (Uint32)face * (Uint32)w * (Uint32)h * 4u;
            xfer.pixels_per_row = (Uint32)w;
            xfer.rows_per_layer = (Uint32)h;
            SDL_GPUTextureRegion reg; SDL_zero(reg);
            reg.texture = *texPtr;
            reg.layer = (Uint32)face;
            reg.w = (Uint32)w; reg.h = (Uint32)h; reg.d = 1;
            SDL_UploadToGPUTexture(cp, &xfer, &reg, false);
        }
    } else {
        SDL_GPUTextureTransferInfo xfer; SDL_zero(xfer);
        xfer.transfer_buffer = up;
        xfer.pixels_per_row = (Uint32)w;
        xfer.rows_per_layer = (Uint32)h;
        SDL_GPUTextureRegion reg; SDL_zero(reg);
        reg.texture = *texPtr;
        reg.w = (Uint32)w; reg.h = (Uint32)h; reg.d = 1;
        SDL_UploadToGPUTexture(cp, &xfer, &reg, false);
    }
    SDL_EndGPUCopyPass(cp);
    SDL_SubmitGPUCommandBuffer(cmd);
    return 1;
}

void UIGpuGI_LightmapUpload(UIGpuMeshPass* pass) {
    if (!pass || !g_gi.lightmapDirty) return;
    SDL_GPUDevice* dev = UIGpuMesh_Device(pass);
    if (!dev) return;
    if (upload_rgba2d(dev, UIGpuMesh_LightmapTexPtr(pass), UI_GPU_LIGHTMAP_SIZE, UI_GPU_LIGHTMAP_SIZE,
                      g_lightmapCpu, SDL_GPU_TEXTURETYPE_2D, 1)) {
        g_gi.lightmapDirty = 0;
        UI_INFO(UI_CAT_RENDER, "Lightmap UV2 atlas uploaded %dx%d", UI_GPU_LIGHTMAP_SIZE, UI_GPU_LIGHTMAP_SIZE);
    }
}

void UIGpuGI_VoxelClear(float ox, float oy, float oz, float voxelSize) {
    g_gi.voxelOrigin[0] = ox; g_gi.voxelOrigin[1] = oy; g_gi.voxelOrigin[2] = oz;
    g_gi.voxelSize = voxelSize > 0.1f ? voxelSize : 8.f;
    memset(g_voxelCpu, 0, sizeof(g_voxelCpu));
    /* Dim ambient; alpha 0 = empty (SDF far), solid stamps set alpha=255. */
    for (int i = 0; i < UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES; ++i) {
        g_voxelCpu[i * 4 + 0] = 18;
        g_voxelCpu[i * 4 + 1] = 20;
        g_voxelCpu[i * 4 + 2] = 24;
        g_voxelCpu[i * 4 + 3] = 0;
    }
    g_gi.voxelDirty = 1;
}

void UIGpuGI_VoxelStamp(float wx, float wy, float wz, float r, float g, float b, float radius) {
    float vs = g_gi.voxelSize > 0.1f ? g_gi.voxelSize : 8.f;
    int cr = (int)fmaxf(1.f, radius / vs);
    int cx = (int)((wx - g_gi.voxelOrigin[0]) / vs);
    int cy = (int)((wy - g_gi.voxelOrigin[1]) / vs);
    int cz = (int)((wz - g_gi.voxelOrigin[2]) / vs);
    for (int z = cz - cr; z <= cz + cr; ++z) {
        for (int y = cy - cr; y <= cy + cr; ++y) {
            for (int x = cx - cr; x <= cx + cr; ++x) {
                if (x < 0 || y < 0 || z < 0 || x >= UI_GPU_VOXEL_RES || y >= UI_GPU_VOXEL_RES || z >= UI_GPU_VOXEL_RES)
                    continue;
                float dx = (float)(x - cx), dy = (float)(y - cy), dz = (float)(z - cz);
                float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > (float)(cr * cr)) continue;
                float fall = 1.f - sqrtf(d2) / (float)(cr + 1);
                int i = ((z * UI_GPU_VOXEL_RES + y) * UI_GPU_VOXEL_RES + x) * 4;
                g_voxelCpu[i + 0] = (uint8_t)fminf(255.f, g_voxelCpu[i + 0] + r * 255.f * fall);
                g_voxelCpu[i + 1] = (uint8_t)fminf(255.f, g_voxelCpu[i + 1] + g * 255.f * fall);
                g_voxelCpu[i + 2] = (uint8_t)fminf(255.f, g_voxelCpu[i + 2] + b * 255.f * fall);
                if (fall > 0.55f) g_voxelCpu[i + 3] = 255; /* solid occupancy */
            }
        }
    }
    g_gi.voxelDirty = 1;
}

void UIGpuGI_VoxelUpload(UIGpuMeshPass* pass) {
    if (!pass || !g_gi.voxelDirty) return;
    SDL_GPUDevice* dev = UIGpuMesh_Device(pass);
    if (!dev) return;
    if (upload_rgba2d(dev, UIGpuMesh_VoxelTexPtr(pass), UI_GPU_VOXEL_RES, UI_GPU_VOXEL_RES,
                      g_voxelCpu, SDL_GPU_TEXTURETYPE_3D, UI_GPU_VOXEL_RES)) {
        g_gi.voxelDirty = 0;
        UI_INFO(UI_CAT_RENDER, "VoxelGI grid uploaded %d^3", UI_GPU_VOXEL_RES);
    }
}

void UIGpuGI_ProbeBegin(float px, float py, float pz, float radius, float intensity,
                        float tintR, float tintG, float tintB) {
    g_gi.probePos[0] = px; g_gi.probePos[1] = py; g_gi.probePos[2] = pz;
    g_gi.probeRadius = radius > 1.f ? radius : 120.f;
    g_gi.probeIntensity = intensity;
    g_gi.probeTint[0] = tintR; g_gi.probeTint[1] = tintG; g_gi.probeTint[2] = tintB;
    /* Default sky gradient per face: +X warm, -X cool, +Y sky, -Y ground, ±Z mid. */
    float faces[6][3] = {
        {0.75f, 0.70f, 0.65f}, {0.45f, 0.50f, 0.60f},
        {0.55f, 0.65f, 0.90f}, {0.25f, 0.22f, 0.18f},
        {0.60f, 0.62f, 0.68f}, {0.58f, 0.60f, 0.66f}
    };
    for (int f = 0; f < 6; ++f) {
        UIGpuGI_ProbeStampFace(f, faces[f][0] * tintR, faces[f][1] * tintG, faces[f][2] * tintB);
    }
    g_gi.probeDirty = 1;
}

void UIGpuGI_ProbeStampFace(int face, float r, float g, float b) {
    if (face < 0 || face > 5) return;
    uint8_t R = (uint8_t)(fminf(fmaxf(r, 0.f), 1.f) * 255.f);
    uint8_t G = (uint8_t)(fminf(fmaxf(g, 0.f), 1.f) * 255.f);
    uint8_t B = (uint8_t)(fminf(fmaxf(b, 0.f), 1.f) * 255.f);
    uint8_t* base = g_probeCpu + face * UI_GPU_PROBE_SIZE * UI_GPU_PROBE_SIZE * 4;
    for (int y = 0; y < UI_GPU_PROBE_SIZE; ++y) {
        for (int x = 0; x < UI_GPU_PROBE_SIZE; ++x) {
            /* Mild vignette so captured faces read as a real cube, not flat tint. */
            float u = (x + 0.5f) / UI_GPU_PROBE_SIZE * 2.f - 1.f;
            float v = (y + 0.5f) / UI_GPU_PROBE_SIZE * 2.f - 1.f;
            float vig = 1.f - 0.15f * (u * u + v * v);
            int i = (y * UI_GPU_PROBE_SIZE + x) * 4;
            base[i + 0] = (uint8_t)(R * vig);
            base[i + 1] = (uint8_t)(G * vig);
            base[i + 2] = (uint8_t)(B * vig);
            base[i + 3] = 255;
        }
    }
    g_gi.probeDirty = 1;
}

void UIGpuGI_ProbeUpload(UIGpuMeshPass* pass) {
    if (!pass || !g_gi.probeDirty) return;
    SDL_GPUDevice* dev = UIGpuMesh_Device(pass);
    if (!dev) return;
    if (upload_rgba2d(dev, UIGpuMesh_ProbeTexPtr(pass), UI_GPU_PROBE_SIZE, UI_GPU_PROBE_SIZE,
                      g_probeCpu, SDL_GPU_TEXTURETYPE_CUBE, 6)) {
        g_gi.probeDirty = 0;
        UI_INFO(UI_CAT_RENDER, "ReflectionProbe cubemap uploaded %d^2 x6", UI_GPU_PROBE_SIZE);
    }
}

void UIGpuGI_DecalSetTexture(UIGpuMeshPass* pass, const uint8_t* rgba, int w, int h) {
    if (!pass) return;
    SDL_GPUDevice* dev = UIGpuMesh_Device(pass);
    if (!dev) return;
    uint8_t white[4] = {255, 255, 255, 255};
    if (!rgba || w < 1 || h < 1) {
        upload_rgba2d(dev, UIGpuMesh_DecalTexPtr(pass), 1, 1, white, SDL_GPU_TEXTURETYPE_2D, 1);
        return;
    }
    upload_rgba2d(dev, UIGpuMesh_DecalTexPtr(pass), w, h, rgba, SDL_GPU_TEXTURETYPE_2D, 1);
}

void UIGpuGI_DecalSetProjector(float px, float py, float pz, float size,
                               float ax, float ay, float az,
                               float bx, float by, float bz,
                               float cx, float cy, float cz,
                               float r, float g, float b, float a) {
    g_gi.decalPos[0] = px; g_gi.decalPos[1] = py; g_gi.decalPos[2] = pz;
    g_gi.decalSize = size;
    g_gi.decalAxisX[0] = ax; g_gi.decalAxisX[1] = ay; g_gi.decalAxisX[2] = az;
    g_gi.decalAxisY[0] = bx; g_gi.decalAxisY[1] = by; g_gi.decalAxisY[2] = bz;
    g_gi.decalAxisZ[0] = cx; g_gi.decalAxisZ[1] = cy; g_gi.decalAxisZ[2] = cz;
    g_gi.decalColor[0] = r; g_gi.decalColor[1] = g; g_gi.decalColor[2] = b; g_gi.decalColor[3] = a;
    g_gi.decalEnabled = size > 0.5f && a > 0.001f;
}

/** Push probe/decal/GI energies from Play's UIGpuPostFx and refresh GPU resources. */
void UIGpuGI_ApplyFromPostFx(const UIGpuPostFx* fx) {
    if (!fx) return;
    g_gi.giEnergy = fx->gi_boost;
    g_gi.lightmapEnergy = fx->gi_boost > 0.f ? fmaxf(fx->gi_boost, 0.35f) : 0.f;
    UIGpuGI_VoxelClear(fx->cam_x - 256.f, fx->cam_y - 64.f, fx->cam_z - 256.f, 16.f);
    if (fx->gi_boost > 0.001f) {
        UIGpuGI_VoxelStamp(fx->cam_x, fx->cam_y, fx->cam_z, 0.35f, 0.38f, 0.42f, 48.f);
        if (fx->probe_intensity > 0.001f) {
            UIGpuGI_VoxelStamp(fx->probe_x, fx->probe_y, fx->probe_z,
                               fx->probe_r, fx->probe_g, fx->probe_b, fx->probe_radius * 0.25f);
        }
    }
    /* Update probe params without wiping a real 6-view capture. */
    if (fx->probe_intensity > 0.001f && fx->probe_radius > 0.5f) {
        g_gi.probePos[0] = fx->probe_x; g_gi.probePos[1] = fx->probe_y; g_gi.probePos[2] = fx->probe_z;
        g_gi.probeRadius = fx->probe_radius;
        g_gi.probeIntensity = fx->probe_intensity;
        g_gi.probeTint[0] = fx->probe_r; g_gi.probeTint[1] = fx->probe_g; g_gi.probeTint[2] = fx->probe_b;
        if (!g_probeCaptured) {
            UIGpuGI_ProbeBegin(fx->probe_x, fx->probe_y, fx->probe_z, fx->probe_radius,
                               fx->probe_intensity, fx->probe_r, fx->probe_g, fx->probe_b);
        }
    }
    if (fx->decal_size > 0.5f && fx->decal_a > 0.001f) {
        UIGpuGI_DecalSetProjector(fx->decal_x, fx->decal_y, fx->decal_z, fx->decal_size * 0.5f,
                                  1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f,
                                  fx->decal_r, fx->decal_g, fx->decal_b, fx->decal_a);
    } else {
        g_gi.decalEnabled = 0;
    }
    if (g_gi.lightmapEnergy > 0.001f && !g_lightmapPersistOk) {
        if (UIGpuGI_LightmapLoad("mocida_lightmap.mclm")) {
            g_lightmapPersistOk = 1;
        } else {
            UIGpuGI_LightmapClear(0.45f, 0.46f, 0.48f);
            UIGpuGI_LightmapStampTri(0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 0.7f, 0.68f, 0.62f);
            UIGpuGI_LightmapStampTri(0.f, 0.f, 1.f, 1.f, 0.f, 1.f, 0.55f, 0.58f, 0.65f);
            g_lightmapPersistOk = 1;
        }
    }
    if (fx->gi_boost > 0.001f) {
        UIGpuGI_VoxelBounce(2);
    }
    if (g_gi.shadowExtent < 1.f) {
        UIGpuGI_ShadowBegin(0.32f, -0.85f, 0.41f, fx->cam_x, fx->cam_y, fx->cam_z, 420.f, 1.f);
    }
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    if (pass) {
        if (g_gi.lightmapDirty) UIGpuGI_LightmapDenoise();
        UIGpuGI_LightmapUpload(pass);
        UIGpuGI_VoxelUpload(pass);
        UIGpuGI_ProbeUpload(pass);
        UIGpuGI_ShadowUpload(pass);
        SDL_GPUTexture** decalPtr = UIGpuMesh_DecalTexPtr(pass);
        if (decalPtr && !*decalPtr) UIGpuGI_DecalSetTexture(pass, NULL, 0, 0);
    }
}

int UIGpuGI_LightmapSave(const char* path) {
    if (!path || !path[0]) return 0;
    SDL_IOStream* io = SDL_IOFromFile(path, "wb");
    if (!io) return 0;
    const char magic[8] = { 'M','C','L','M','0','0','0','1' };
    int wh[2] = { UI_GPU_LIGHTMAP_SIZE, UI_GPU_LIGHTMAP_SIZE };
    int ok = SDL_WriteIO(io, magic, 8) == 8
        && SDL_WriteIO(io, wh, sizeof(wh)) == sizeof(wh)
        && SDL_WriteIO(io, g_lightmapCpu, sizeof(g_lightmapCpu)) == sizeof(g_lightmapCpu);
    SDL_CloseIO(io);
    if (ok) UI_INFO(UI_CAT_RENDER, "Lightmap saved %s (%dx%d)", path, wh[0], wh[1]);
    return ok ? 1 : 0;
}

int UIGpuGI_LightmapLoad(const char* path) {
    if (!path || !path[0]) return 0;
    SDL_IOStream* io = SDL_IOFromFile(path, "rb");
    if (!io) return 0;
    char magic[8];
    int wh[2];
    int ok = SDL_ReadIO(io, magic, 8) == 8
        && memcmp(magic, "MCLM0001", 8) == 0
        && SDL_ReadIO(io, wh, sizeof(wh)) == sizeof(wh)
        && wh[0] == UI_GPU_LIGHTMAP_SIZE && wh[1] == UI_GPU_LIGHTMAP_SIZE
        && SDL_ReadIO(io, g_lightmapCpu, sizeof(g_lightmapCpu)) == sizeof(g_lightmapCpu);
    SDL_CloseIO(io);
    if (ok) {
        g_gi.lightmapDirty = 1;
        UI_INFO(UI_CAT_RENDER, "Lightmap loaded %s", path);
    }
    return ok ? 1 : 0;
}

void UIGpuGI_LightmapDenoise(void) {
    static uint8_t tmp[sizeof(g_lightmapCpu)];
    const int W = UI_GPU_LIGHTMAP_SIZE;
    /* 3 passes: spatial bilateral → variance clamp → light bilateral. */
    for (int pass = 0; pass < 3; ++pass) {
        memcpy(tmp, g_lightmapCpu, sizeof(tmp));
        float sigma = pass == 0 ? 0.0025f : (pass == 1 ? 0.0012f : 0.0006f);
        int rad = pass == 2 ? 2 : 1;
        for (int y = rad; y < W - rad; ++y) {
            for (int x = rad; x < W - rad; ++x) {
                int i = (y * W + x) * 4;
                float cr = tmp[i], cg = tmp[i + 1], cb = tmp[i + 2];
                float ar = 0, ag = 0, ab = 0, wsum = 0;
                for (int dy = -rad; dy <= rad; ++dy) {
                    for (int dx = -rad; dx <= rad; ++dx) {
                        int j = ((y + dy) * W + (x + dx)) * 4;
                        float dr = tmp[j] - cr, dg = tmp[j + 1] - cg, db = tmp[j + 2] - cb;
                        float dist2 = (float)(dx * dx + dy * dy);
                        float w = expf(-(dr * dr + dg * dg + db * db) * sigma - dist2 * 0.15f);
                        ar += tmp[j] * w; ag += tmp[j + 1] * w; ab += tmp[j + 2] * w;
                        wsum += w;
                    }
                }
                g_lightmapCpu[i] = (uint8_t)(ar / wsum);
                g_lightmapCpu[i + 1] = (uint8_t)(ag / wsum);
                g_lightmapCpu[i + 2] = (uint8_t)(ab / wsum);
            }
        }
    }
    g_gi.lightmapDirty = 1;
}

void UIGpuGI_VoxelRebuildSDF(void) {
    const int R = UI_GPU_VOXEL_RES;
    static float dist[UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES];
    const float INF = 1e6f;
    for (int i = 0; i < R * R * R; ++i) {
        dist[i] = g_voxelCpu[i * 4 + 3] >= 200 ? 0.f : INF;
    }
    /* Separable chamfer distance (approx Euclidean SDF). */
    const float d1 = 1.f, d2 = 1.414f, d3 = 1.732f;
    for (int z = 0; z < R; ++z)
    for (int y = 0; y < R; ++y)
    for (int x = 0; x < R; ++x) {
        int i = (z * R + y) * R + x;
        if (x > 0) dist[i] = fminf(dist[i], dist[i - 1] + d1);
        if (y > 0) dist[i] = fminf(dist[i], dist[((z * R + (y - 1)) * R + x)] + d1);
        if (z > 0) dist[i] = fminf(dist[i], dist[(((z - 1) * R + y) * R + x)] + d1);
        if (x > 0 && y > 0) dist[i] = fminf(dist[i], dist[((z * R + (y - 1)) * R + (x - 1))] + d2);
        if (x > 0 && z > 0) dist[i] = fminf(dist[i], dist[(((z - 1) * R + y) * R + (x - 1))] + d2);
        if (y > 0 && z > 0) dist[i] = fminf(dist[i], dist[(((z - 1) * R + (y - 1)) * R + x)] + d2);
        if (x > 0 && y > 0 && z > 0)
            dist[i] = fminf(dist[i], dist[(((z - 1) * R + (y - 1)) * R + (x - 1))] + d3);
    }
    for (int z = R - 1; z >= 0; --z)
    for (int y = R - 1; y >= 0; --y)
    for (int x = R - 1; x >= 0; --x) {
        int i = (z * R + y) * R + x;
        if (x + 1 < R) dist[i] = fminf(dist[i], dist[i + 1] + d1);
        if (y + 1 < R) dist[i] = fminf(dist[i], dist[((z * R + (y + 1)) * R + x)] + d1);
        if (z + 1 < R) dist[i] = fminf(dist[i], dist[(((z + 1) * R + y) * R + x)] + d1);
    }
    float maxD = 1.f;
    for (int i = 0; i < R * R * R; ++i) if (dist[i] < INF && dist[i] > maxD) maxD = dist[i];
    for (int i = 0; i < R * R * R; ++i) {
        float n = dist[i] >= INF ? 1.f : fminf(1.f, dist[i] / maxD);
        g_voxelCpu[i * 4 + 3] = (uint8_t)(n * 255.f); /* 0 solid … 255 far empty */
    }
    g_gi.voxelDirty = 1;
}

void UIGpuGI_VoxelBounce(int passes) {
    if (passes < 1) return;
    static uint8_t tmp[sizeof(g_voxelCpu)];
    static uint8_t occ[UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES * UI_GPU_VOXEL_RES];
    const int R = UI_GPU_VOXEL_RES;
    for (int i = 0; i < R * R * R; ++i) occ[i] = g_voxelCpu[i * 4 + 3];
    for (int pass = 0; pass < passes; ++pass) {
        memcpy(tmp, g_voxelCpu, sizeof(tmp));
        for (int z = 1; z < R - 1; ++z) {
            for (int y = 1; y < R - 1; ++y) {
                for (int x = 1; x < R - 1; ++x) {
                    int i = ((z * R + y) * R + x) * 4;
                    float ar = 0, ag = 0, ab = 0, wsum = 0;
                    for (int dz = -1; dz <= 1; ++dz)
                    for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int j = (((z + dz) * R + (y + dy)) * R + (x + dx)) * 4;
                        float w = (dx == 0 && dy == 0 && dz == 0) ? 2.f : 1.f;
                        /* Prefer empty cells for bounce light transport. */
                        if (tmp[j + 3] < 200) w *= 0.35f;
                        ar += tmp[j] * w; ag += tmp[j + 1] * w; ab += tmp[j + 2] * w;
                        wsum += w;
                    }
                    g_voxelCpu[i] = (uint8_t)fminf(255.f, ar / wsum * 1.08f);
                    g_voxelCpu[i + 1] = (uint8_t)fminf(255.f, ag / wsum * 1.08f);
                    g_voxelCpu[i + 2] = (uint8_t)fminf(255.f, ab / wsum * 1.08f);
                    g_voxelCpu[i + 3] = occ[((z * R + y) * R + x)]; /* keep occupancy */
                }
            }
        }
    }
    UIGpuGI_VoxelRebuildSDF();
    UI_INFO(UI_CAT_RENDER, "VoxelGI multi-bounce x%d + SDF rebuild", passes);
}

void UIGpuGI_ShadowBegin(float dirX, float dirY, float dirZ,
                         float ox, float oy, float oz, float extent, float strength) {
    float len = sqrtf(dirX * dirX + dirY * dirY + dirZ * dirZ);
    if (len < 1e-4f) { dirX = 0.32f; dirY = -0.85f; dirZ = 0.41f; len = 1.f; }
    g_gi.shadowLightDir[0] = dirX / len;
    g_gi.shadowLightDir[1] = dirY / len;
    g_gi.shadowLightDir[2] = dirZ / len;
    g_gi.shadowOrigin[0] = ox; g_gi.shadowOrigin[1] = oy; g_gi.shadowOrigin[2] = oz;
    g_gi.shadowExtent = extent > 1.f ? extent : 400.f;
    g_gi.shadowStrength = strength > 0.f ? strength : 1.f;
    /* Far depth = 255 (lit). Stamp closer casters with smaller values. */
    for (int i = 0; i < UI_GPU_SHADOW_SIZE * UI_GPU_SHADOW_SIZE; ++i) {
        g_shadowCpu[i * 4 + 0] = 255;
        g_shadowCpu[i * 4 + 1] = 255;
        g_shadowCpu[i * 4 + 2] = 255;
        g_shadowCpu[i * 4 + 3] = 255;
    }
    g_gi.shadowDirty = 1;
}

void UIGpuGI_ShadowStampDepth(float wx, float wy, float wz) {
    float dx = g_gi.shadowLightDir[0], dy = g_gi.shadowLightDir[1], dz = g_gi.shadowLightDir[2];
    /* Orthonormal basis around light dir. */
    float upx = 0.f, upy = 1.f, upz = 0.f;
    if (fabsf(dy) > 0.9f) { upx = 1.f; upy = 0.f; }
    float rx = upy * dz - upz * dy, ry = upz * dx - upx * dz, rz = upx * dy - upy * dx;
    float rl = sqrtf(rx * rx + ry * ry + rz * rz) + 1e-5f;
    rx /= rl; ry /= rl; rz /= rl;
    float ux = dy * rz - dz * ry, uy = dz * rx - dx * rz, uz = dx * ry - dy * rx;
    float relx = wx - g_gi.shadowOrigin[0];
    float rely = wy - g_gi.shadowOrigin[1];
    float relz = wz - g_gi.shadowOrigin[2];
    float ext = g_gi.shadowExtent > 1.f ? g_gi.shadowExtent : 400.f;
    float su = (relx * rx + rely * ry + relz * rz) / ext * 0.5f + 0.5f;
    float sv = (relx * ux + rely * uy + relz * uz) / ext * 0.5f + 0.5f;
    float sd = (relx * (-dx) + rely * (-dy) + relz * (-dz)) / (ext * 2.f) * 0.5f + 0.5f;
    if (su < 0.f || su > 1.f || sv < 0.f || sv > 1.f) return;
    int x = (int)(su * (UI_GPU_SHADOW_SIZE - 1));
    int y = (int)(sv * (UI_GPU_SHADOW_SIZE - 1));
    uint8_t depth = (uint8_t)(fminf(fmaxf(sd, 0.f), 1.f) * 255.f);
    /* 2×2 soft stamp so thin casters register. */
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            int xx = x + ox, yy = y + oy;
            if (xx < 0 || yy < 0 || xx >= UI_GPU_SHADOW_SIZE || yy >= UI_GPU_SHADOW_SIZE) continue;
            int i = (yy * UI_GPU_SHADOW_SIZE + xx) * 4;
            if (depth < g_shadowCpu[i]) {
                g_shadowCpu[i] = depth;
                g_shadowCpu[i + 1] = depth;
                g_shadowCpu[i + 2] = depth;
            }
        }
    }
    g_gi.shadowDirty = 1;
}

void UIGpuGI_ShadowUploadFromPixels(const uint32_t* rgba, int w, int h) {
    if (!rgba || w < 2 || h < 2) return;
    for (int y = 0; y < UI_GPU_SHADOW_SIZE; ++y) {
        int sy = y * h / UI_GPU_SHADOW_SIZE;
        if (sy >= h) sy = h - 1;
        for (int x = 0; x < UI_GPU_SHADOW_SIZE; ++x) {
            int sx = x * w / UI_GPU_SHADOW_SIZE;
            if (sx >= w) sx = w - 1;
            uint32_t px = rgba[sy * w + sx];
            /* Prefer encoded depth in R; fall back to luma of lit raster. */
            uint8_t r = (uint8_t)(px & 255);
            uint8_t g = (uint8_t)((px >> 8) & 255);
            uint8_t b = (uint8_t)((px >> 16) & 255);
            uint8_t depth = r;
            if (r > 240 && g > 240 && b > 240) depth = 255; /* clear / far */
            else if (r < 8 && g < 8 && b < 8) depth = 20; /* dark = close occluder */
            else depth = (uint8_t)((r + g + b) / 3);
            int i = (y * UI_GPU_SHADOW_SIZE + x) * 4;
            g_shadowCpu[i] = depth;
            g_shadowCpu[i + 1] = depth;
            g_shadowCpu[i + 2] = depth;
            g_shadowCpu[i + 3] = 255;
        }
    }
    g_gi.shadowDirty = 1;
}

void UIGpuGI_ShadowUpload(UIGpuMeshPass* pass) {
    if (!pass || !g_gi.shadowDirty) return;
    SDL_GPUDevice* dev = UIGpuMesh_Device(pass);
    if (!dev) return;
    if (upload_rgba2d(dev, UIGpuMesh_ShadowTexPtr(pass), UI_GPU_SHADOW_SIZE, UI_GPU_SHADOW_SIZE,
                      g_shadowCpu, SDL_GPU_TEXTURETYPE_2D, 1)) {
        g_gi.shadowDirty = 0;
        UI_INFO(UI_CAT_RENDER, "Shadow map uploaded %dx%d (GPU depth pass)", UI_GPU_SHADOW_SIZE, UI_GPU_SHADOW_SIZE);
    }
}

/* --- Offline UV2 unwrap + guillotine atlas packer --- */
typedef struct {
    float u0, v0, u1, v1;
    int used;
} UvPackRect;

static UvPackRect g_packFree[512];
static int g_packFreeN;
static float g_packCursorY;
static float g_packRowH;
static float g_packX;

enum { LM_CHART_CACHE = 512 };
static float g_meshChartCache[LM_CHART_CACHE][4];
static uint8_t g_meshChartValid[LM_CHART_CACHE];

void UIGpuGI_LightmapPackBegin(void) {
    g_packFreeN = 1;
    g_packFree[0].u0 = 0.01f; g_packFree[0].v0 = 0.01f;
    g_packFree[0].u1 = 0.99f; g_packFree[0].v1 = 0.99f;
    g_packFree[0].used = 0;
    g_packCursorY = 0.01f;
    g_packRowH = 0.f;
    g_packX = 0.01f;
    g_chartCursor = 0;
    memset(g_meshChartValid, 0, sizeof(g_meshChartValid));
}

static int pack_rect(float w, float h, float* ou0, float* ov0, float* ou1, float* ov1) {
    if (w < 0.001f) w = 0.001f;
    if (h < 0.001f) h = 0.001f;
    if (w > 0.96f) w = 0.96f;
    if (h > 0.96f) h = 0.96f;
    /* Shelf packer with padding. */
    const float pad = 0.004f;
    if (g_packX + w + pad > 0.99f) {
        g_packCursorY += g_packRowH + pad;
        g_packX = 0.01f;
        g_packRowH = 0.f;
    }
    if (g_packCursorY + h + pad > 0.99f) {
        /* wrap — overlap last resort into next cell (still better than grid). */
        g_packCursorY = 0.01f;
        g_packX = 0.01f;
        g_packRowH = 0.f;
    }
    float u0 = g_packX, v0 = g_packCursorY;
    float u1 = u0 + w, v1 = v0 + h;
    g_packX = u1 + pad;
    if (h > g_packRowH) g_packRowH = h;
    if (ou0) *ou0 = u0;
    if (ov0) *ov0 = v0;
    if (ou1) *ou1 = u1;
    if (ov1) *ov1 = v1;
    return 1;
}

int UIGpuGI_LightmapUnwrapPackMesh(int meshIndex,
                                   const float* positions, const float* normals,
                                   const float* uvs, int vertexCount,
                                   const uint32_t* indices, int indexCount,
                                   float* outUv2) {
    if (!positions || vertexCount < 3 || !outUv2) return 0;
    (void)meshIndex;
    const int triCount = indices ? (indexCount / 3) : (vertexCount / 3);
    if (triCount < 1) return 0;
    /* Assign each triangle to a chart by dominant normal axis (Godot-like box/planar unwrap). */
    enum { MAX_CHARTS = 48 };
    float chartMinU[MAX_CHARTS], chartMinV[MAX_CHARTS], chartMaxU[MAX_CHARTS], chartMaxV[MAX_CHARTS];
    int chartCount = 0;
    int* triChart = (int*)malloc((size_t)triCount * sizeof(int));
    float* triU = (float*)malloc((size_t)triCount * 3 * sizeof(float));
    float* triV = (float*)malloc((size_t)triCount * 3 * sizeof(float));
    if (!triChart || !triU || !triV) {
        free(triChart); free(triU); free(triV);
        return 0;
    }
    for (int c = 0; c < MAX_CHARTS; ++c) {
        chartMinU[c] = 1e9f; chartMinV[c] = 1e9f;
        chartMaxU[c] = -1e9f; chartMaxV[c] = -1e9f;
    }
    for (int t = 0; t < triCount; ++t) {
        uint32_t idx[3];
        for (int v = 0; v < 3; ++v) {
            idx[v] = indices ? indices[t * 3 + v] : (uint32_t)(t * 3 + v);
            if (idx[v] >= (uint32_t)vertexCount) { triChart[t] = -1; goto next_tri; }
        }
        float wx[3], wy[3], wz[3];
        for (int v = 0; v < 3; ++v) {
            wx[v] = positions[idx[v] * 3];
            wy[v] = positions[idx[v] * 3 + 1];
            wz[v] = positions[idx[v] * 3 + 2];
        }
        float e1x = wx[1] - wx[0], e1y = wy[1] - wy[0], e1z = wz[1] - wz[0];
        float e2x = wx[2] - wx[0], e2y = wy[2] - wy[0], e2z = wz[2] - wz[0];
        float nx = e1y * e2z - e1z * e2y;
        float ny = e1z * e2x - e1x * e2z;
        float nz = e1x * e2y - e1y * e2x;
        if (normals) {
            nx = normals[idx[0] * 3] + normals[idx[1] * 3] + normals[idx[2] * 3];
            ny = normals[idx[0] * 3 + 1] + normals[idx[1] * 3 + 1] + normals[idx[2] * 3 + 1];
            nz = normals[idx[0] * 3 + 2] + normals[idx[1] * 3 + 2] + normals[idx[2] * 3 + 2];
        }
        float ax = fabsf(nx), ay = fabsf(ny), az = fabsf(nz);
        int axis = (ax >= ay && ax >= az) ? 0 : (ay >= az ? 1 : 2);
        /* 6 oriented charts: ±X ±Y ±Z */
        int chart = axis * 2 + ((axis == 0 ? nx : axis == 1 ? ny : nz) < 0.f ? 1 : 0);
        if (chart < 0) chart = 0;
        if (chart >= MAX_CHARTS) chart = MAX_CHARTS - 1;
        if (chart + 1 > chartCount) chartCount = chart + 1;
        triChart[t] = chart;
        for (int v = 0; v < 3; ++v) {
            float pu, pv;
            if (axis == 0) { pu = wy[v]; pv = wz[v]; }
            else if (axis == 1) { pu = wx[v]; pv = wz[v]; }
            else { pu = wx[v]; pv = wy[v]; }
            /* Prefer authored UVs when present for continuity. */
            if (uvs) {
                pu = uvs[idx[v] * 2];
                pv = uvs[idx[v] * 2 + 1];
            }
            triU[t * 3 + v] = pu;
            triV[t * 3 + v] = pv;
            if (pu < chartMinU[chart]) chartMinU[chart] = pu;
            if (pv < chartMinV[chart]) chartMinV[chart] = pv;
            if (pu > chartMaxU[chart]) chartMaxU[chart] = pu;
            if (pv > chartMaxV[chart]) chartMaxV[chart] = pv;
        }
    next_tri:;
    }
    float chartU0[MAX_CHARTS], chartV0[MAX_CHARTS], chartU1[MAX_CHARTS], chartV1[MAX_CHARTS];
    int packed = 0;
    for (int c = 0; c < chartCount; ++c) {
        if (chartMaxU[c] < chartMinU[c]) continue;
        float bw = chartMaxU[c] - chartMinU[c];
        float bh = chartMaxV[c] - chartMinV[c];
        if (bw < 1e-5f) bw = 1.f;
        if (bh < 1e-5f) bh = 1.f;
        /* Normalize island size into atlas by relative area. */
        float aspect = bw / bh;
        float area = sqrtf(bw * bh);
        float packW = fminf(0.45f, fmaxf(0.04f, area * 0.002f * (aspect >= 1.f ? aspect : 1.f)));
        float packH = fminf(0.45f, fmaxf(0.04f, area * 0.002f * (aspect < 1.f ? 1.f / aspect : 1.f)));
        pack_rect(packW, packH, &chartU0[c], &chartV0[c], &chartU1[c], &chartV1[c]);
        packed++;
    }
    /* Write per-vertex UV2 (last triangle wins on shared verts — OK for lightmap). */
    memset(outUv2, 0, (size_t)vertexCount * 2 * sizeof(float));
    for (int t = 0; t < triCount; ++t) {
        int c = triChart[t];
        if (c < 0 || chartMaxU[c] < chartMinU[c]) continue;
        float bw = chartMaxU[c] - chartMinU[c]; if (bw < 1e-5f) bw = 1.f;
        float bh = chartMaxV[c] - chartMinV[c]; if (bh < 1e-5f) bh = 1.f;
        uint32_t idx[3];
        for (int v = 0; v < 3; ++v)
            idx[v] = indices ? indices[t * 3 + v] : (uint32_t)(t * 3 + v);
        for (int v = 0; v < 3; ++v) {
            float nu = (triU[t * 3 + v] - chartMinU[c]) / bw;
            float nv = (triV[t * 3 + v] - chartMinV[c]) / bh;
            outUv2[idx[v] * 2] = chartU0[c] + (chartU1[c] - chartU0[c]) * nu;
            outUv2[idx[v] * 2 + 1] = chartV0[c] + (chartV1[c] - chartV0[c]) * nv;
        }
    }
    free(triChart); free(triU); free(triV);
    return packed;
}

void UIGpuGI_LightmapAllocChart(int meshIndex, float* u0, float* v0, float* u1, float* v1) {
    /* One shelf rect per meshIndex (memoized) — never re-pack every triangle. */
    if (meshIndex >= 0 && meshIndex < LM_CHART_CACHE && g_meshChartValid[meshIndex]) {
        if (u0) *u0 = g_meshChartCache[meshIndex][0];
        if (v0) *v0 = g_meshChartCache[meshIndex][1];
        if (u1) *u1 = g_meshChartCache[meshIndex][2];
        if (v1) *v1 = g_meshChartCache[meshIndex][3];
        return;
    }
    float lu0 = 0.f, lv0 = 0.f, lu1 = 1.f, lv1 = 1.f;
    if (g_packFreeN > 0) {
        float w = 0.12f, h = 0.12f;
        pack_rect(w, h, &lu0, &lv0, &lu1, &lv1);
        g_chartCursor++;
    } else {
        const int charts = 32;
        int id = meshIndex >= 0 ? meshIndex : g_chartCursor++;
        int cx = id % charts;
        int cy = (id / charts) % charts;
        const float pad = 0.02f;
        float cell = 1.f / (float)charts;
        lu0 = (cx + pad) * cell;
        lv0 = (cy + pad) * cell;
        lu1 = (cx + 1.f - pad) * cell;
        lv1 = (cy + 1.f - pad) * cell;
    }
    if (meshIndex >= 0 && meshIndex < LM_CHART_CACHE) {
        g_meshChartCache[meshIndex][0] = lu0;
        g_meshChartCache[meshIndex][1] = lv0;
        g_meshChartCache[meshIndex][2] = lu1;
        g_meshChartCache[meshIndex][3] = lv1;
        g_meshChartValid[meshIndex] = 1;
    }
    if (u0) *u0 = lu0;
    if (v0) *v0 = lv0;
    if (u1) *u1 = lu1;
    if (v1) *v1 = lv1;
}

void UIGpuGI_ProbeCaptureFacePixels(int face, const uint32_t* rgba, int w, int h) {
    if (face < 0 || face > 5 || !rgba || w < 2 || h < 2) return;
    uint8_t* base = g_probeCpu + face * UI_GPU_PROBE_SIZE * UI_GPU_PROBE_SIZE * 4;
    for (int y = 0; y < UI_GPU_PROBE_SIZE; ++y) {
        int sy = y * h / UI_GPU_PROBE_SIZE;
        if (sy >= h) sy = h - 1;
        for (int x = 0; x < UI_GPU_PROBE_SIZE; ++x) {
            int sx = x * w / UI_GPU_PROBE_SIZE;
            if (sx >= w) sx = w - 1;
            uint32_t px = rgba[sy * w + sx];
            int i = (y * UI_GPU_PROBE_SIZE + x) * 4;
            base[i + 0] = (uint8_t)(px & 255);
            base[i + 1] = (uint8_t)((px >> 8) & 255);
            base[i + 2] = (uint8_t)((px >> 16) & 255);
            base[i + 3] = 255;
        }
    }
    g_gi.probeDirty = 1;
    g_probeCaptured = 1;
}
