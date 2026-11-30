#include <uikit/gpu.h>
#include <uikit/gpu_mesh.h>
#include <uikit/debug.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>

struct UIGpu {
    SDL_GPUDevice* device;
    char driver[64];
    int available;
    int supportsShaders;
    int supportsCompute;
};

static UIGpu* g_defaultGpu = NULL;

static void ProbeFormats(UIGpu* gpu) {
    if (!gpu || !gpu->device) return;
    SDL_GPUShaderFormat fmt = SDL_GetGPUShaderFormats(gpu->device);
    gpu->supportsShaders = (fmt != SDL_GPU_SHADERFORMAT_INVALID) ? 1 : 0;
    /* Compute is available whenever we have a real device; finer
     * feature bits land when SDL exposes them per-driver. */
    gpu->supportsCompute = gpu->supportsShaders;
}

UIGpu* UIGpu_Create(SDL_Window* window) {
    (void)window;
    UIGpu* gpu = (UIGpu*)calloc(1, sizeof(UIGpu));
    if (!gpu) return NULL;
    snprintf(gpu->driver, sizeof(gpu->driver), "software");

    /* Prefer any shader format the platform can compile. Soft-fail. */
    SDL_GPUShaderFormat formats =
        SDL_GPU_SHADERFORMAT_SPIRV |
        SDL_GPU_SHADERFORMAT_DXIL |
        SDL_GPU_SHADERFORMAT_MSL |
        SDL_GPU_SHADERFORMAT_METALLIB |
        SDL_GPU_SHADERFORMAT_DXBC;

    gpu->device = SDL_CreateGPUDevice(formats, false, NULL);
    if (!gpu->device) {
        UI_INFO(UI_CAT_RENDER,
                "UIGpu: no SDL_GPU device (%s) — software / renderer path",
                SDL_GetError());
        return gpu;
    }

    const char* name = SDL_GetGPUDeviceDriver(gpu->device);
    if (name && name[0]) {
        snprintf(gpu->driver, sizeof(gpu->driver), "%s", name);
    }
    gpu->available = 1;
    ProbeFormats(gpu);
    UI_INFO(UI_CAT_RENDER, "UIGpu: opened driver='%s' shaders=%d",
            gpu->driver, gpu->supportsShaders);
    return gpu;
}

void UIGpu_Destroy(UIGpu* gpu) {
    if (!gpu) return;
    if (gpu == g_defaultGpu) g_defaultGpu = NULL;
    if (gpu->device) {
        SDL_DestroyGPUDevice(gpu->device);
        gpu->device = NULL;
    }
    free(gpu);
}

int UIGpu_IsAvailable(const UIGpu* gpu) {
    return gpu && gpu->available && gpu->device;
}

const char* UIGpu_DriverName(const UIGpu* gpu) {
    return gpu ? gpu->driver : "software";
}

int UIGpu_SupportsShaders(const UIGpu* gpu) {
    return gpu && gpu->supportsShaders;
}

int UIGpu_SupportsCompute(const UIGpu* gpu) {
    return gpu && gpu->supportsCompute;
}

void* UIGpu_Device(UIGpu* gpu) {
    return gpu ? (void*)gpu->device : NULL;
}

UIGpu* UIGpu_Default(void) {
    if (!g_defaultGpu) {
        g_defaultGpu = UIGpu_Create(NULL);
    }
    return g_defaultGpu;
}

void UIGpu_ShutdownDefault(void) {
    if (g_defaultGpu) {
        UIGpu* g = g_defaultGpu;
        g_defaultGpu = NULL;
        UIGpu_Destroy(g);
    }
}

/* ---- GPU mesh pass (SPIR-V depth pipeline; soft present until composite) ---- */

/* 4k atlas / 1k tiles ≈ full PBR albedos (wood/plaster/fabric) per-pixel. */
/* 8×8 tiles @ 512px — slot 0 reserved white; 63 textured albedos. */
enum { GPU_ATLAS_SIZE = 4096, GPU_ATLAS_TILE = 512, GPU_ATLAS_SLOTS = 64 };

struct UIGpuMeshPass {
    UIGpu* gpu;
    SDL_GPUShader* vert;
    SDL_GPUShader* frag;
    SDL_GPUGraphicsPipeline* pipeline;
    SDL_GPUTexture* colorTex;
    SDL_GPUTexture* depthTex;
    SDL_GPUTexture* atlasTex;
    SDL_GPUSampler* sampler;
    SDL_GPUBuffer* vbo;
    SDL_GPUTransferBuffer* upload;
    SDL_GPUTransferBuffer* download;
    SDL_GPUTransferBuffer* atlasUpload;
    uint8_t* atlasCpu; /* RGBA8 GPU_ATLAS_SIZE^2 */
    SDL_Surface* atlasSlots[GPU_ATLAS_SLOTS];
    int atlasCount;
    int atlasDirty;
    int texW, texH;
    int vboCapacity;
    SDL_GPUTextureFormat colorFmt;
    char status[96];
    int ready;
};

static UIGpuMeshPass* g_meshPass = NULL;

static void* UIGpuMesh_LoadFile(const char* path, size_t* outSize) {
    if (outSize) *outSize = 0;
    if (!path || !path[0]) return NULL;
    SDL_IOStream* io = SDL_IOFromFile(path, "rb");
    if (!io) return NULL;
    Sint64 sz = SDL_GetIOSize(io);
    if (sz <= 0) { SDL_CloseIO(io); return NULL; }
    void* buf = SDL_malloc((size_t)sz);
    if (!buf) { SDL_CloseIO(io); return NULL; }
    if (SDL_ReadIO(io, buf, (size_t)sz) != (size_t)sz) {
        SDL_free(buf);
        SDL_CloseIO(io);
        return NULL;
    }
    SDL_CloseIO(io);
    if (outSize) *outSize = (size_t)sz;
    return buf;
}

static SDL_GPUShader* UIGpuMesh_LoadSpirv(SDL_GPUDevice* dev, const char* path,
                                          SDL_GPUShaderStage stage,
                                          Uint32 numSamplers, Uint32 numUbo) {
    size_t codeSize = 0;
    void* code = UIGpuMesh_LoadFile(path, &codeSize);
    if (!code) {
        UI_WARN(UI_CAT_RENDER, "UIGpuMesh: missing shader %s", path);
        return NULL;
    }
    SDL_GPUShaderCreateInfo info;
    SDL_zero(info);
    info.code = (const Uint8*)code;
    info.code_size = codeSize;
    info.entrypoint = "main";
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.stage = stage;
    info.num_samplers = numSamplers;
    info.num_uniform_buffers = numUbo;
    SDL_GPUShader* sh = SDL_CreateGPUShader(dev, &info);
    SDL_free(code);
    if (!sh) {
        UI_WARN(UI_CAT_RENDER, "UIGpuMesh: CreateGPUShader failed (%s): %s",
                path, SDL_GetError());
    }
    return sh;
}

static const char* UIGpuMesh_FindShader(const char* name) {
    static char path[512];
    const char* roots[] = {
        "assets/shaders",
        "../assets/shaders",
        "../../assets/shaders",
        "C:/Users/hcsbr/Documents/mocida/mocida/assets/shaders",
        NULL
    };
    for (int i = 0; roots[i]; i++) {
        snprintf(path, sizeof(path), "%s/%s", roots[i], name);
        SDL_IOStream* io = SDL_IOFromFile(path, "rb");
        if (io) { SDL_CloseIO(io); return path; }
    }
    return NULL;
}

UIGpuMeshPass* UIGpuMesh_Ensure(void) {
    if (g_meshPass) return g_meshPass;
    UIGpuMeshPass* p = (UIGpuMeshPass*)calloc(1, sizeof(UIGpuMeshPass));
    if (!p) return NULL;
    snprintf(p->status, sizeof(p->status), "soft only");
    g_meshPass = p;

    p->gpu = UIGpu_Default();
    if (!UIGpu_IsAvailable(p->gpu) || !UIGpu_SupportsShaders(p->gpu)) {
        snprintf(p->status, sizeof(p->status), "no SDL_GPU shaders");
        return p;
    }
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(p->gpu);
    if (!dev) {
        snprintf(p->status, sizeof(p->status), "null device");
        return p;
    }
    if (!(SDL_GetGPUShaderFormats(dev) & SDL_GPU_SHADERFORMAT_SPIRV)) {
        snprintf(p->status, sizeof(p->status), "%s (no SPIR-V)",
                 UIGpu_DriverName(p->gpu));
        return p;
    }

    const char* vertPath = UIGpuMesh_FindShader("mesh.vert.spv");
    if (!vertPath) {
        snprintf(p->status, sizeof(p->status), "SPIR-V files missing");
        return p;
    }
    char vCopy[512], fCopy[512];
    snprintf(vCopy, sizeof(vCopy), "%s", vertPath);
    const char* fragPath = UIGpuMesh_FindShader("mesh.frag.spv");
    if (!fragPath) {
        snprintf(p->status, sizeof(p->status), "SPIR-V files missing");
        return p;
    }
    snprintf(fCopy, sizeof(fCopy), "%s", fragPath);

    /* Clip-space verts already — no UBO. Frag samples albedo atlas. */
    p->vert = UIGpuMesh_LoadSpirv(dev, vCopy, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    p->frag = UIGpuMesh_LoadSpirv(dev, fCopy, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
    if (!p->vert || !p->frag) {
        snprintf(p->status, sizeof(p->status), "shader create failed");
        return p;
    }

    SDL_GPUSamplerCreateInfo sci;
    SDL_zero(sci);
    sci.min_filter = SDL_GPU_FILTER_LINEAR;
    sci.mag_filter = SDL_GPU_FILTER_LINEAR;
    sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    /* Clamp — atlas UVs are already wrapped into the tile; repeat bleeds neighbors. */
    sci.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.min_lod = 0.0f;
    sci.max_lod = 0.25f;
    p->sampler = SDL_CreateGPUSampler(dev, &sci);
    if (!p->sampler) {
        snprintf(p->status, sizeof(p->status), "sampler failed: %s", SDL_GetError());
        return p;
    }

    {
        SDL_GPUTextureCreateInfo ati;
        SDL_zero(ati);
        ati.type = SDL_GPU_TEXTURETYPE_2D;
        ati.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ati.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ati.width = GPU_ATLAS_SIZE;
        ati.height = GPU_ATLAS_SIZE;
        ati.layer_count_or_depth = 1;
        ati.num_levels = 1;
        ati.sample_count = SDL_GPU_SAMPLECOUNT_1;
        p->atlasTex = SDL_CreateGPUTexture(dev, &ati);
        if (!p->atlasTex) {
            snprintf(p->status, sizeof(p->status), "atlas tex failed: %s", SDL_GetError());
            return p;
        }
        SDL_GPUTransferBufferCreateInfo tbi;
        SDL_zero(tbi);
        tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tbi.size = (Uint32)(GPU_ATLAS_SIZE * GPU_ATLAS_SIZE * 4);
        p->atlasUpload = SDL_CreateGPUTransferBuffer(dev, &tbi);
        p->atlasCpu = (uint8_t*)calloc((size_t)GPU_ATLAS_SIZE * GPU_ATLAS_SIZE * 4u, 1);
        if (!p->atlasUpload || !p->atlasCpu) {
            snprintf(p->status, sizeof(p->status), "atlas upload alloc failed");
            return p;
        }
        /* Fill white so missing albedo stays lit; force first-frame upload.
           Slot 0 is permanently reserved as the white/untextured tile. */
        memset(p->atlasCpu, 255, (size_t)GPU_ATLAS_SIZE * GPU_ATLAS_SIZE * 4u);
        p->atlasDirty = 1;
        p->atlasCount = 1;
        for (int i = 0; i < GPU_ATLAS_SLOTS; i++) p->atlasSlots[i] = NULL;
    }

    p->colorFmt = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

    SDL_GPUVertexBufferDescription vbd;
    SDL_zero(vbd);
    vbd.slot = 0;
    vbd.pitch = (Uint32)(sizeof(float) * 8);
    vbd.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

    SDL_GPUVertexAttribute attrs[3];
    SDL_zero(attrs);
    attrs[0].location = 0;
    attrs[0].buffer_slot = 0;
    attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    attrs[0].offset = 0;
    attrs[1].location = 1;
    attrs[1].buffer_slot = 0;
    attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    attrs[1].offset = sizeof(float) * 3;
    attrs[2].location = 2;
    attrs[2].buffer_slot = 0;
    attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    attrs[2].offset = sizeof(float) * 6;

    SDL_GPUColorTargetDescription ctd;
    SDL_zero(ctd);
    ctd.format = p->colorFmt;

    SDL_GPUGraphicsPipelineCreateInfo pci;
    SDL_zero(pci);
    pci.vertex_shader = p->vert;
    pci.fragment_shader = p->frag;
    pci.vertex_input_state.vertex_buffer_descriptions = &vbd;
    pci.vertex_input_state.num_vertex_buffers = 1;
    pci.vertex_input_state.vertex_attributes = attrs;
    pci.vertex_input_state.num_vertex_attributes = 3;
    pci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    pci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    pci.depth_stencil_state.enable_depth_test = true;
    pci.depth_stencil_state.enable_depth_write = true;
    pci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    pci.depth_stencil_state.enable_stencil_test = false;
    pci.target_info.color_target_descriptions = &ctd;
    pci.target_info.num_color_targets = 1;
    pci.target_info.has_depth_stencil_target = true;
    pci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;

    p->pipeline = SDL_CreateGPUGraphicsPipeline(dev, &pci);
    if (!p->pipeline) {
        snprintf(p->status, sizeof(p->status), "pipeline failed: %s",
                 SDL_GetError());
        UI_WARN(UI_CAT_RENDER, "UIGpuMesh: %s", p->status);
        return p;
    }

    p->ready = 1;
    snprintf(p->status, sizeof(p->status), "%s SPIR-V albedo atlas",
             UIGpu_DriverName(p->gpu));
    UI_INFO(UI_CAT_RENDER, "UIGpuMesh: %s", p->status);
    return p;
}

int UIGpuMesh_IsReady(const UIGpuMeshPass* pass) {
    return pass && pass->ready && pass->pipeline && pass->atlasTex && pass->sampler;
}

const char* UIGpuMesh_Status(const UIGpuMeshPass* pass) {
    return pass ? pass->status : "uninitialized";
}

void UIGpuMesh_AtlasBegin(UIGpuMeshPass* pass) {
    /* Persistent tile cache — only blit on first sight of a surface. */
    (void)pass;
}

int UIGpuMesh_AtlasAcquire(UIGpuMeshPass* pass, SDL_Surface* surf) {
    if (!pass || !pass->atlasCpu) return 0;
    if (!surf) return 0; /* reserved white tile — never overwritten */
    /* Slot 0 stays white forever; textured albedos start at 1. */
    if (pass->atlasCount < 1) pass->atlasCount = 1;
    for (int i = 1; i < pass->atlasCount; i++) {
        if (pass->atlasSlots[i] == surf) return i;
    }
    if (pass->atlasCount >= GPU_ATLAS_SLOTS) return 0; /* overflow → white */
    int slot = pass->atlasCount++;
    pass->atlasSlots[slot] = surf;
    int cols = GPU_ATLAS_SIZE / GPU_ATLAS_TILE;
    int tx = (slot % cols) * GPU_ATLAS_TILE;
    int ty = (slot / cols) * GPU_ATLAS_TILE;
    SDL_Surface* rgba = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
    if (!rgba) return 0;
    SDL_Surface* tile = SDL_CreateSurface(GPU_ATLAS_TILE, GPU_ATLAS_TILE,
                                          SDL_PIXELFORMAT_RGBA32);
    if (!tile) { SDL_DestroySurface(rgba); return 0; }
    SDL_BlitSurfaceScaled(rgba, NULL, tile, NULL, SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(rgba);
    for (int y = 0; y < GPU_ATLAS_TILE; y++) {
        const uint8_t* src = (const uint8_t*)tile->pixels + y * tile->pitch;
        uint8_t* dst = pass->atlasCpu
            + ((size_t)(ty + y) * GPU_ATLAS_SIZE + (size_t)tx) * 4u;
        memcpy(dst, src, (size_t)GPU_ATLAS_TILE * 4u);
    }
    SDL_DestroySurface(tile);
    pass->atlasDirty = 1;
    return slot;
}

void UIGpuMesh_AtlasMapUV(UIGpuMeshPass* pass, int slot,
                          float u, float v, float* outU, float* outV) {
    (void)pass;
    if (!outU || !outV) return;
    u = u - floorf(u); if (u < 0.0f) u += 1.0f;
    v = v - floorf(v); if (v < 0.0f) v += 1.0f;
    int cols = GPU_ATLAS_SIZE / GPU_ATLAS_TILE;
    if (slot < 0) slot = 0;
    float tileN = (float)GPU_ATLAS_TILE / (float)GPU_ATLAS_SIZE;
    float ox = (float)(slot % cols) * tileN;
    float oy = (float)(slot / cols) * tileN;
    /* Inset 2px — linear filter must not bleed into neighbor tiles. */
    float inset = 2.0f / (float)GPU_ATLAS_SIZE;
    *outU = ox + inset + u * (tileN - 2.0f * inset);
    *outV = oy + inset + v * (tileN - 2.0f * inset);
}

static int UIGpuMesh_EnsureTargets(UIGpuMeshPass* p, int w, int h) {
    if (!p || !p->ready || w < 2 || h < 2) return 0;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(p->gpu);
    if (!dev) return 0;
    if (p->colorTex && p->depthTex && p->texW == w && p->texH == h) return 1;
    if (p->colorTex) { SDL_ReleaseGPUTexture(dev, p->colorTex); p->colorTex = NULL; }
    if (p->depthTex) { SDL_ReleaseGPUTexture(dev, p->depthTex); p->depthTex = NULL; }
    if (p->download) { SDL_ReleaseGPUTransferBuffer(dev, p->download); p->download = NULL; }
    p->texW = 0; p->texH = 0;

    SDL_GPUTextureCreateInfo cti;
    SDL_zero(cti);
    cti.type = SDL_GPU_TEXTURETYPE_2D;
    cti.format = p->colorFmt;
    cti.width = (Uint32)w;
    cti.height = (Uint32)h;
    cti.layer_count_or_depth = 1;
    cti.num_levels = 1;
    cti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    cti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    p->colorTex = SDL_CreateGPUTexture(dev, &cti);
    if (!p->colorTex) return 0;

    SDL_GPUTextureCreateInfo dti = cti;
    dti.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    dti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    p->depthTex = SDL_CreateGPUTexture(dev, &dti);
    if (!p->depthTex) return 0;

    SDL_GPUTransferBufferCreateInfo tbi;
    SDL_zero(tbi);
    tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    tbi.size = (Uint32)w * (Uint32)h * 4u;
    p->download = SDL_CreateGPUTransferBuffer(dev, &tbi);
    if (!p->download) return 0;

    p->texW = w;
    p->texH = h;
    return 1;
}

static int UIGpuMesh_EnsureVbo(UIGpuMeshPass* p, int vertCount) {
    if (!p || vertCount <= 0) return 0;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(p->gpu);
    if (!dev) return 0;
    int bytes = vertCount * (int)(sizeof(float) * 8);
    if (p->vbo && p->upload && p->vboCapacity >= bytes) return 1;
    if (p->vbo) { SDL_ReleaseGPUBuffer(dev, p->vbo); p->vbo = NULL; }
    if (p->upload) { SDL_ReleaseGPUTransferBuffer(dev, p->upload); p->upload = NULL; }
    p->vboCapacity = 0;

    SDL_GPUBufferCreateInfo bci;
    SDL_zero(bci);
    bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    bci.size = (Uint32)bytes;
    p->vbo = SDL_CreateGPUBuffer(dev, &bci);
    if (!p->vbo) return 0;

    SDL_GPUTransferBufferCreateInfo tbi;
    SDL_zero(tbi);
    tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tbi.size = (Uint32)bytes;
    p->upload = SDL_CreateGPUTransferBuffer(dev, &tbi);
    if (!p->upload) return 0;

    p->vboCapacity = bytes;
    return 1;
}

int UIGpuMesh_RasterScreenTris(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount,
                               float farZ) {
    if (!pass || !pass->ready || !outRgba || w < 2 || h < 2)
        return 0;
    /* MOCIDA_GPU_MESH=2 — one diagnostic triangle to validate download path. */
    float diag[24];
    const char* mode = SDL_getenv("MOCIDA_GPU_MESH");
    if (mode && mode[0] == '2') {
        /* Screen-space corners → will be converted to NDC below. */
        float tmp[24] = {
            80,80,10, 1,0,0, 0,0,
            (float)w-80,80,10, 0,1,0, 0,0,
            (float)w*0.5f,(float)h-80,10, 0,0,1, 0,0
        };
        memcpy(diag, tmp, sizeof(tmp));
        verts = diag;
        vertCount = 3;
        farZ = 100.0f;
    }
    if (!verts || vertCount < 3) return 0;
    if (vertCount % 3 != 0) return 0;
    float zMax = 1.0f;
    for (int i = 0; i < vertCount; i++) {
        float z = verts[i * 8 + 2];
        if (z > zMax) zMax = z;
    }
    if (farZ < zMax * 1.05f) farZ = zMax * 1.05f;
    if (farZ < 1.0f) farZ = 1.0f;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(pass->gpu);
    if (!dev) return 0;
    if (!UIGpuMesh_EnsureTargets(pass, w, h)) return 0;
    if (!UIGpuMesh_EnsureVbo(pass, vertCount)) return 0;

    /* Pack clip-space: NDC xy from pixels, depth z/far in 0..1. */
    size_t nbytes = (size_t)vertCount * sizeof(float) * 8u;
    void* map = SDL_MapGPUTransferBuffer(dev, pass->upload, false);
    if (!map) return 0;
    float* dst = (float*)map;
    for (int i = 0; i < vertCount; i++) {
        const float* s = verts + i * 8;
        float ndcX = (s[0] / (float)w) * 2.0f - 1.0f;
        /* Vulkan clip Y-up; soft pixels are Y-down. */
        float ndcY = 1.0f - (s[1] / (float)h) * 2.0f;
        float ndcZ = s[2] / farZ;
        if (ndcZ < 0.001f) ndcZ = 0.001f;
        if (ndcZ > 0.999f) ndcZ = 0.999f;
        dst[i * 8 + 0] = ndcX;
        dst[i * 8 + 1] = ndcY;
        dst[i * 8 + 2] = ndcZ;
        dst[i * 8 + 3] = s[3];
        dst[i * 8 + 4] = s[4];
        dst[i * 8 + 5] = s[5];
        dst[i * 8 + 6] = s[6];
        dst[i * 8 + 7] = s[7];
    }
    SDL_UnmapGPUTransferBuffer(dev, pass->upload);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) return 0;

    /* Upload mesh VBO; atlas only when a new tile was blitted. */
    const int uploadAtlas = pass->atlasDirty ? 1 : 0;
    if (uploadAtlas && pass->atlasCpu) {
        void* amap = SDL_MapGPUTransferBuffer(dev, pass->atlasUpload, false);
        if (amap) {
            memcpy(amap, pass->atlasCpu,
                   (size_t)GPU_ATLAS_SIZE * GPU_ATLAS_SIZE * 4u);
            SDL_UnmapGPUTransferBuffer(dev, pass->atlasUpload);
        }
        pass->atlasDirty = 0;
    }
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    if (!copy) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    SDL_GPUTransferBufferLocation srcLoc;
    SDL_zero(srcLoc);
    srcLoc.transfer_buffer = pass->upload;
    srcLoc.offset = 0;
    SDL_GPUBufferRegion dstReg;
    SDL_zero(dstReg);
    dstReg.buffer = pass->vbo;
    dstReg.offset = 0;
    dstReg.size = (Uint32)nbytes;
    SDL_UploadToGPUBuffer(copy, &srcLoc, &dstReg, false);
    if (uploadAtlas) {
        SDL_GPUTextureTransferInfo xfer;
        SDL_zero(xfer);
        xfer.transfer_buffer = pass->atlasUpload;
        xfer.offset = 0;
        xfer.pixels_per_row = GPU_ATLAS_SIZE;
        xfer.rows_per_layer = GPU_ATLAS_SIZE;
        SDL_GPUTextureRegion reg;
        SDL_zero(reg);
        reg.texture = pass->atlasTex;
        reg.w = GPU_ATLAS_SIZE;
        reg.h = GPU_ATLAS_SIZE;
        reg.d = 1;
        SDL_UploadToGPUTexture(copy, &xfer, &reg, false);
    }
    SDL_EndGPUCopyPass(copy);

    SDL_GPUColorTargetInfo cti;
    SDL_zero(cti);
    cti.texture = pass->colorTex;
    cti.clear_color.r = 0.290f; /* #4a453c match LivingRoom Scene3D background */
    cti.clear_color.g = 0.271f;
    cti.clear_color.b = 0.235f;
    cti.clear_color.a = 1.0f;
    cti.load_op = SDL_GPU_LOADOP_CLEAR;
    cti.store_op = SDL_GPU_STOREOP_STORE;

    SDL_GPUDepthStencilTargetInfo dti;
    SDL_zero(dti);
    dti.texture = pass->depthTex;
    dti.clear_depth = 1.0f;
    dti.load_op = SDL_GPU_LOADOP_CLEAR;
    dti.store_op = SDL_GPU_STOREOP_DONT_CARE;
    dti.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    dti.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, &cti, 1, &dti);
    if (!rp) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    SDL_BindGPUGraphicsPipeline(rp, pass->pipeline);
    {
        SDL_GPUTextureSamplerBinding bind;
        SDL_zero(bind);
        bind.texture = pass->atlasTex;
        bind.sampler = pass->sampler;
        SDL_BindGPUFragmentSamplers(rp, 0, &bind, 1);
    }
    SDL_GPUViewport vp;
    vp.x = 0; vp.y = 0;
    vp.w = (float)w; vp.h = (float)h;
    vp.min_depth = 0.0f; vp.max_depth = 1.0f;
    SDL_SetGPUViewport(rp, &vp);
    SDL_GPUBufferBinding vb;
    SDL_zero(vb);
    vb.buffer = pass->vbo;
    vb.offset = 0;
    SDL_BindGPUVertexBuffers(rp, 0, &vb, 1);
    /* Cap debug: MOCIDA_GPU_MESH=3 draws only first triangle from the batch. */
    Uint32 drawN = (Uint32)vertCount;
    {
        const char* m3 = SDL_getenv("MOCIDA_GPU_MESH");
        if (m3 && m3[0] == '3' && drawN > 3) drawN = 3;
    }
    SDL_DrawGPUPrimitives(rp, drawN, 1, 0, 0);
    SDL_EndGPURenderPass(rp);

    SDL_GPUCopyPass* dl = SDL_BeginGPUCopyPass(cmd);
    if (!dl) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    SDL_GPUTextureRegion texReg;
    SDL_zero(texReg);
    texReg.texture = pass->colorTex;
    texReg.w = (Uint32)w;
    texReg.h = (Uint32)h;
    texReg.d = 1;
    SDL_GPUTextureTransferInfo xfer;
    SDL_zero(xfer);
    xfer.transfer_buffer = pass->download;
    xfer.offset = 0;
    xfer.pixels_per_row = (Uint32)w;
    xfer.rows_per_layer = (Uint32)h;
    SDL_DownloadFromGPUTexture(dl, &texReg, &xfer);
    SDL_EndGPUCopyPass(dl);

    /* Fence wait (not WaitForGPUIdle) — idle stalls the whole device ~ms. */
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence) return 0;
    SDL_GPUFence* fences[1] = { fence };
    if (!SDL_WaitForGPUFences(dev, true, fences, 1)) {
        SDL_ReleaseGPUFence(dev, fence);
        return 0;
    }
    SDL_ReleaseGPUFence(dev, fence);

    void* pixels = SDL_MapGPUTransferBuffer(dev, pass->download, true);
    if (!pixels) return 0;
    /* Soft PackRGBA8 is R in low byte; GPU R8G8B8A8 download matches on LE.
       If a driver returns BGRA, swap here — detected via MOCIDA_GPU_BGRA=1. */
    const char* bgra = SDL_getenv("MOCIDA_GPU_BGRA");
    if (bgra && bgra[0] == '1') {
        const uint8_t* src = (const uint8_t*)pixels;
        uint8_t* dst = (uint8_t*)outRgba;
        const int n = w * h;
        for (int i = 0; i < n; i++) {
            dst[i * 4 + 0] = src[i * 4 + 2];
            dst[i * 4 + 1] = src[i * 4 + 1];
            dst[i * 4 + 2] = src[i * 4 + 0];
            dst[i * 4 + 3] = src[i * 4 + 3];
        }
    } else {
        memcpy(outRgba, pixels, (size_t)w * (size_t)h * 4u);
    }
    SDL_UnmapGPUTransferBuffer(dev, pass->download);
    return 1;
}

void UIGpuMesh_Shutdown(void) {
    if (!g_meshPass) return;
    UIGpuMeshPass* p = g_meshPass;
    g_meshPass = NULL;
    SDL_GPUDevice* dev = p->gpu ? (SDL_GPUDevice*)UIGpu_Device(p->gpu) : NULL;
    if (dev) {
        if (p->pipeline) SDL_ReleaseGPUGraphicsPipeline(dev, p->pipeline);
        if (p->vert) SDL_ReleaseGPUShader(dev, p->vert);
        if (p->frag) SDL_ReleaseGPUShader(dev, p->frag);
        if (p->colorTex) SDL_ReleaseGPUTexture(dev, p->colorTex);
        if (p->depthTex) SDL_ReleaseGPUTexture(dev, p->depthTex);
        if (p->atlasTex) SDL_ReleaseGPUTexture(dev, p->atlasTex);
        if (p->sampler) SDL_ReleaseGPUSampler(dev, p->sampler);
        if (p->vbo) SDL_ReleaseGPUBuffer(dev, p->vbo);
        if (p->upload) SDL_ReleaseGPUTransferBuffer(dev, p->upload);
        if (p->download) SDL_ReleaseGPUTransferBuffer(dev, p->download);
        if (p->atlasUpload) SDL_ReleaseGPUTransferBuffer(dev, p->atlasUpload);
    }
    free(p->atlasCpu);
    free(p);
}
