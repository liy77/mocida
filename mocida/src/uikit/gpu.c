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

    const char* required = SDL_getenv("MOCIDA_REQUIRE_RENDERER");
    gpu->device = SDL_CreateGPUDevice(formats, false, required && *required ? required : NULL);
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

/* Keep room textures in small cells and reserve contiguous space for
   close-up material maps. Texture resolution is opt-in per mesh. */
enum {
    GPU_ATLAS_SIZE = 4096, GPU_ATLAS_TILE = 256, GPU_ATLAS_SLOTS = 128,
    GPU_ATLAS_COLS = GPU_ATLAS_SIZE / GPU_ATLAS_TILE,
    GPU_ATLAS_CELLS = GPU_ATLAS_COLS * GPU_ATLAS_COLS
};

struct UIGpuMeshPass {
    UIGpu* gpu;
    SDL_GPUShader* vert;
    SDL_GPUShader* frag;
    SDL_GPUGraphicsPipeline* pipeline;
    SDL_GPUTexture* colorTex;
    SDL_GPUTexture* msaaTex;
    SDL_GPUTexture* motionTex;
    SDL_GPUTexture* motionMsaaTex;
    SDL_GPUTextureFormat depthFmt;
    int materialPipeline;
    int reverseDepth;
    int motionReady;
    SDL_GPUTexture* fsrIntermediate;
    SDL_GPUTexture* fsrOutput;
    SDL_GPUGraphicsPipeline* fsrEasu;
    SDL_GPUGraphicsPipeline* fsrRcas;
    SDL_GPUSampleCount samples;
    int renderW, renderH;
    SDL_GPUTexture* depthTex;
    SDL_GPUTexture* atlasTex;
    SDL_GPUSampler* sampler;
    SDL_GPUBuffer* vbo;
    SDL_GPUTransferBuffer* upload;
    SDL_GPUTransferBuffer* download;
    SDL_GPUTransferBuffer* atlasUpload;
    uint8_t* atlasCpu; /* RGBA8 GPU_ATLAS_SIZE^2 */
    SDL_Surface* atlasSlots[GPU_ATLAS_SLOTS];
    char* atlasAssetNames[GPU_ATLAS_SLOTS];
    SDL_Rect atlasRegions[GPU_ATLAS_SLOTS];
    bool atlasCells[GPU_ATLAS_CELLS];
    int atlasCount;
    int atlasLargeCount;
    int atlasDirty;
    int texW, texH;
    int vboCapacity;
    SDL_GPUTextureFormat colorFmt;
    char status[96];
    int ready;
};

static UIGpuMeshPass* g_meshPass = NULL;
static int g_sceneFsrMode;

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

static SDL_GPUGraphicsPipeline* UIGpuMesh_CreatePostPipeline(
        SDL_GPUDevice* dev, SDL_GPUShader* vertex, const char* shader, SDL_GPUTextureFormat format) {
    const char* file = UIGpuMesh_FindShader(shader);
    if (!file) return NULL;
    SDL_GPUShader* fragment = UIGpuMesh_LoadSpirv(dev, file, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    if (!fragment) return NULL;
    SDL_GPUColorTargetDescription target = {0};
    target.format = format;
    SDL_GPUGraphicsPipelineCreateInfo info = {0};
    info.vertex_shader = vertex;
    info.fragment_shader = fragment;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    info.target_info.color_target_descriptions = &target;
    info.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline* pipeline = SDL_CreateGPUGraphicsPipeline(dev, &info);
    SDL_ReleaseGPUShader(dev, fragment);
    return pipeline;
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

    const bool motionSupported = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT,
        SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    const bool materialShaders = UIGpuMesh_FindShader("mesh_material.vert.spv") &&
                                 UIGpuMesh_FindShader("mesh_material.frag.spv");
    p->materialPipeline = motionSupported && materialShaders;
    p->depthFmt = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
        SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
        ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT : SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    p->reverseDepth = p->materialPipeline && p->depthFmt == SDL_GPU_TEXTUREFORMAT_D32_FLOAT
        && UIGpuMesh_FindShader("mesh_material_revz.vert.spv")
        && UIGpuMesh_FindShader("mesh_material_revz.frag.spv");
    const char* vertPath = UIGpuMesh_FindShader(p->reverseDepth ? "mesh_material_revz.vert.spv"
        : p->materialPipeline ? "mesh_material.vert.spv" : "mesh.vert.spv");
    if (!vertPath) {
        snprintf(p->status, sizeof(p->status), "SPIR-V files missing");
        return p;
    }
    char vCopy[512], fCopy[512];
    snprintf(vCopy, sizeof(vCopy), "%s", vertPath);
    const char* fragPath = UIGpuMesh_FindShader(p->reverseDepth ? "mesh_material_revz.frag.spv"
        : p->materialPipeline ? "mesh_material.frag.spv" : "mesh.frag.spv");
    if (!fragPath) {
        snprintf(p->status, sizeof(p->status), "SPIR-V files missing");
        return p;
    }
    snprintf(fCopy, sizeof(fCopy), "%s", fragPath);

    /* Clip-space verts already — no UBO. Frag samples albedo atlas. */
    p->vert = UIGpuMesh_LoadSpirv(dev, vCopy, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    p->frag = UIGpuMesh_LoadSpirv(dev, fCopy, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, p->materialPipeline);
    if (!p->vert || !p->frag) {
        snprintf(p->status, sizeof(p->status), "shader create failed");
        return p;
    }

    SDL_GPUSamplerCreateInfo sci;
    SDL_zero(sci);
    sci.min_filter = SDL_GPU_FILTER_LINEAR;
    sci.mag_filter = SDL_GPU_FILTER_LINEAR;
    sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    /* Clamp — atlas UVs are already wrapped into the tile; repeat bleeds neighbors. */
    sci.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sci.min_lod = 0.0f;
    sci.max_lod = 4.0f;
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
        ati.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        ati.width = GPU_ATLAS_SIZE;
        ati.height = GPU_ATLAS_SIZE;
        ati.layer_count_or_depth = 1;
        /* The 16-texel gutters isolate tiles through mip level four. */
        ati.num_levels = 5;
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
    vbd.pitch = sizeof(float) * (p->materialPipeline ? UI_GPU_MATERIAL_VERTEX_FLOATS : UI_GPU_LEGACY_VERTEX_FLOATS);
    vbd.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

    SDL_GPUVertexAttribute attrs[8];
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

    if (p->materialPipeline) {
        const Uint32 offsets[] = { 8, 12, 16, 19, 22 };
        for (Uint32 i = 0; i < SDL_arraysize(offsets); ++i) {
            attrs[i + 3].location = i + 3;
            attrs[i + 3].format = i < 2 ? SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4 : SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
            attrs[i + 3].offset = offsets[i] * sizeof(float);
        }
    }

    SDL_GPUColorTargetDescription ctd[2];
    SDL_zero(ctd);
    ctd[0].format = p->colorFmt;
    ctd[1].format = SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;

    SDL_GPUGraphicsPipelineCreateInfo pci;
    SDL_zero(pci);
    pci.vertex_shader = p->vert;
    pci.fragment_shader = p->frag;
    pci.vertex_input_state.vertex_buffer_descriptions = &vbd;
    pci.vertex_input_state.num_vertex_buffers = 1;
    pci.vertex_input_state.vertex_attributes = attrs;
    pci.vertex_input_state.num_vertex_attributes = p->materialPipeline ? 8 : 3;
    pci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    const char* postVertex = UIGpuMesh_FindShader("fsr1_fullscreen.vert.spv");
    p->samples = SDL_GPU_SAMPLECOUNT_1;
    {
        const char* wantMsaa = SDL_getenv("MOCIDA_MSAA");
        SDL_GPUSampleCount requested = wantMsaa && wantMsaa[0] == '1' ? SDL_GPU_SAMPLECOUNT_4
            : !wantMsaa && p->reverseDepth ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
        if (requested != SDL_GPU_SAMPLECOUNT_1 && postVertex
            && SDL_GPUTextureSupportsSampleCount(dev, p->colorFmt, requested)
            && SDL_GPUTextureSupportsSampleCount(dev, p->depthFmt, requested)
            && (!p->materialPipeline || SDL_GPUTextureSupportsSampleCount(dev, ctd[1].format, requested))) {
            p->samples = requested;
        }
    }
    pci.multisample_state.sample_count = p->samples;
    pci.depth_stencil_state.enable_depth_test = true;
    pci.depth_stencil_state.enable_depth_write = true;
    pci.depth_stencil_state.compare_op = p->reverseDepth ? SDL_GPU_COMPAREOP_GREATER_OR_EQUAL
        : SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    pci.depth_stencil_state.enable_stencil_test = false;
    pci.target_info.color_target_descriptions = ctd;
    pci.target_info.num_color_targets = p->materialPipeline ? 2 : 1;
    pci.target_info.has_depth_stencil_target = true;
    pci.target_info.depth_stencil_format = p->depthFmt;

    p->pipeline = SDL_CreateGPUGraphicsPipeline(dev, &pci);
    if (!p->pipeline && p->samples != SDL_GPU_SAMPLECOUNT_1) {
        p->samples = SDL_GPU_SAMPLECOUNT_1;
        pci.multisample_state.sample_count = p->samples;
        p->pipeline = SDL_CreateGPUGraphicsPipeline(dev, &pci);
    }
    if (postVertex && p->pipeline) {
        SDL_GPUShader* vertex = UIGpuMesh_LoadSpirv(dev, postVertex, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
        if (vertex) {
            p->fsrEasu = UIGpuMesh_CreatePostPipeline(dev, vertex, "fsr1_easu.frag.spv", p->colorFmt);
            p->fsrRcas = UIGpuMesh_CreatePostPipeline(dev, vertex, "fsr1_rcas.frag.spv", p->colorFmt);
            SDL_ReleaseGPUShader(dev, vertex);
        }
        UI_INFO(UI_CAT_RENDER, "Scene AA: %s; FSR 1: %s",
                p->samples == SDL_GPU_SAMPLECOUNT_4 ? "MSAA 4x"
                    : p->samples == SDL_GPU_SAMPLECOUNT_2 ? "MSAA 2x" : "single sample",
                p->fsrEasu && p->fsrRcas ? "ready" : "unavailable");
    }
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

int UIGpuMesh_FsrAvailable(void) {
    const char* soft = SDL_getenv("MOCIDA_SOFT_3D");
    if (soft && soft[0] == '1') return 0;
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    return pass && pass->ready && pass->fsrEasu && pass->fsrRcas;
}

void UIGpuMesh_SetFsrMode(int mode) {
    g_sceneFsrMode = (mode == 1 || mode == 2) && UIGpuMesh_FsrAvailable() ? mode : 0;
}

int UIGpuMesh_UsesMaterialPipeline(const UIGpuMeshPass* pass) {
    return pass && pass->materialPipeline && pass->ready;
}

SDL_GPUTexture* UIGpuMesh_MotionTexture(const UIGpuMeshPass* pass) {
    return pass && pass->motionReady ? pass->motionTex : NULL;
}

void UIGpuMesh_AtlasBegin(UIGpuMeshPass* pass) {
    /* Persistent tile cache — only blit on first sight of a surface. */
    (void)pass;
}

int UIGpuMesh_AtlasFind(UIGpuMeshPass* pass, const char* assetPath) {
    if (!pass || !assetPath || !assetPath[0]) return -1;
    for (int i = 1; i < pass->atlasCount; i++) {
        if (pass->atlasAssetNames[i] && SDL_strcmp(assetPath, pass->atlasAssetNames[i]) == 0)
            return i;
    }
    return -1;
}

int UIGpuMesh_AtlasAcquire(UIGpuMeshPass* pass, SDL_Surface* surf) {
    if (!pass || !pass->atlasCpu) return 0;
    if (!surf) return 0; /* reserved white tile — never overwritten */
    pass->atlasCells[(GPU_ATLAS_COLS - 1) * GPU_ATLAS_COLS] = true;
    /* Slot 0 stays white forever; textured albedos start at 1. */
    if (pass->atlasCount < 1) pass->atlasCount = 1;
    const char* asset = SDL_GetStringProperty(SDL_GetSurfaceProperties(surf),
                                               "mocida.mesh.albedo_asset", NULL);
    for (int i = 1; i < pass->atlasCount; i++) {
        if (asset && pass->atlasAssetNames[i] && SDL_strcmp(asset, pass->atlasAssetNames[i]) == 0) return i;
        if (!asset && pass->atlasSlots[i] == surf) return i;
    }
    if (pass->atlasCount >= GPU_ATLAS_SLOTS) return 0; /* overflow → white */
    const int slot = pass->atlasCount;
    const int cols = GPU_ATLAS_COLS;
    const Sint64 edge = SDL_GetNumberProperty(SDL_GetSurfaceProperties(surf), "mocida.mesh.atlas_edge", 0);
    const int requested = edge >= 2048 ? 8 : edge >= 1024 ? 4 : edge >= 512 ? 2 : 1;
    int gx = -1, gy = -1, span = requested;
    for (; span > 0 && gx < 0; span /= 2) {
        for (int row = 0; row + span <= cols && gx < 0; ++row) {
            // Small maps fill the lower rows first so a character loaded after
            // the room can still obtain its large contiguous tiles.
            const int y = span == 8 ? row : cols - span - row;
            for (int x = 0; x + span <= cols && gx < 0; ++x) {
                bool available = true;
                for (int j = 0; j < span; ++j)
                    for (int i = 0; i < span; ++i)
                        if (pass->atlasCells[(y + j) * cols + x + i]) available = false;
                if (available) { gx = x; gy = y; }
            }
        }
        if (gx >= 0) break;
    }
    if (gx < 0) return 0;
    const int size = span * GPU_ATLAS_TILE;
    const int tx = gx * GPU_ATLAS_TILE, ty = gy * GPU_ATLAS_TILE;
    const int margin = 16;
    SDL_Surface* rgba = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
    if (!rgba) return 0;
    SDL_Surface* tile = SDL_CreateSurface(size - 2 * margin, size - 2 * margin, SDL_PIXELFORMAT_RGBA32);
    if (!tile) { SDL_DestroySurface(rgba); return 0; }
    SDL_SetSurfaceBlendMode(rgba, SDL_BLENDMODE_NONE);
    const bool copied = SDL_BlitSurfaceScaled(rgba, NULL, tile, NULL, SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(rgba);
    if (!copied) { SDL_DestroySurface(tile); return 0; }
    for (int y = 0; y < size; ++y) {
        const int row = SDL_clamp(y - margin, 0, tile->h - 1);
        const uint8_t* src = (const uint8_t*)tile->pixels + row * tile->pitch;
        uint32_t* dst = (uint32_t*)pass->atlasCpu + (size_t)(ty + y) * GPU_ATLAS_SIZE + tx;
        memcpy(dst + margin, src, (size_t)tile->w * 4u);
        for (int x = 0; x < margin; ++x) {
            dst[x] = dst[margin];
            dst[size - x - 1] = dst[size - margin - 1];
        }
    }
    SDL_DestroySurface(tile);
    for (int j = 0; j < span; ++j)
        for (int i = 0; i < span; ++i)
            pass->atlasCells[(gy + j) * cols + gx + i] = true;
    pass->atlasRegions[slot] = (SDL_Rect){tx + margin, ty + margin, size - 2 * margin, size - 2 * margin};
    pass->atlasAssetNames[slot] = asset ? SDL_strdup(asset) : NULL;
    pass->atlasSlots[slot] = asset ? NULL : surf;
    pass->atlasCount++;
    if (span > 1) {
        ++pass->atlasLargeCount;
        UI_INFO(UI_CAT_RENDER, "mesh atlas %dx%d: %s", size - 2 * margin, size - 2 * margin, asset ? asset : "(surface)");
    }
    pass->atlasDirty = 1;
    return slot;
}

void UIGpuMesh_AtlasTile(UIGpuMeshPass* pass, int slot, float out[4]) {
    const SDL_Rect region = slot > 0 ? pass->atlasRegions[slot] : (SDL_Rect){16, GPU_ATLAS_SIZE - GPU_ATLAS_TILE + 16, GPU_ATLAS_TILE - 32, GPU_ATLAS_TILE - 32};
    out[0] = (region.x + 0.5f) / GPU_ATLAS_SIZE;
    out[1] = (region.y + 0.5f) / GPU_ATLAS_SIZE;
    out[2] = (region.w - 1.0f) / GPU_ATLAS_SIZE;
    out[3] = (region.h - 1.0f) / GPU_ATLAS_SIZE;
}

void UIGpuMesh_AtlasMapUV(UIGpuMeshPass* pass, int slot,
                          float u, float v, float* outU, float* outV) {
    if (!pass || !outU || !outV) return;
    u = u - floorf(u); if (u < 0.0f) u += 1.0f;
    v = v - floorf(v); if (v < 0.0f) v += 1.0f;
    const SDL_Rect region = slot > 0 ? pass->atlasRegions[slot] : (SDL_Rect){16, GPU_ATLAS_SIZE - GPU_ATLAS_TILE + 16, GPU_ATLAS_TILE - 32, GPU_ATLAS_TILE - 32};
    *outU = (region.x + u * region.w) / GPU_ATLAS_SIZE;
    *outV = (region.y + v * region.h) / GPU_ATLAS_SIZE;
}

static int UIGpuMesh_EnsureTargets(UIGpuMeshPass* p, int w, int h, int rw, int rh) {
    if (!p || !p->ready || w < 2 || h < 2) return 0;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(p->gpu);
    if (!dev) return 0;
    if (p->colorTex && p->depthTex && p->download && p->texW == w && p->texH == h &&
        p->renderW == rw && p->renderH == rh) return 1;
    if (p->msaaTex) { SDL_ReleaseGPUTexture(dev, p->msaaTex); p->msaaTex = NULL; }
    if (p->motionTex) { SDL_ReleaseGPUTexture(dev, p->motionTex); p->motionTex = NULL; }
    if (p->motionMsaaTex) { SDL_ReleaseGPUTexture(dev, p->motionMsaaTex); p->motionMsaaTex = NULL; }
    if (p->fsrIntermediate) { SDL_ReleaseGPUTexture(dev, p->fsrIntermediate); p->fsrIntermediate = NULL; }
    if (p->fsrOutput) { SDL_ReleaseGPUTexture(dev, p->fsrOutput); p->fsrOutput = NULL; }
    if (p->colorTex) { SDL_ReleaseGPUTexture(dev, p->colorTex); p->colorTex = NULL; }
    if (p->depthTex) { SDL_ReleaseGPUTexture(dev, p->depthTex); p->depthTex = NULL; }
    if (p->download) { SDL_ReleaseGPUTransferBuffer(dev, p->download); p->download = NULL; }
    p->texW = 0; p->texH = 0;

    SDL_GPUTextureCreateInfo cti;
    SDL_zero(cti);
    cti.type = SDL_GPU_TEXTURETYPE_2D;
    cti.format = p->colorFmt;
    cti.width = (Uint32)rw;
    cti.height = (Uint32)rh;
    cti.layer_count_or_depth = 1;
    cti.num_levels = 1;
    cti.sample_count = SDL_GPU_SAMPLECOUNT_1;
    cti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    p->colorTex = SDL_CreateGPUTexture(dev, &cti);
    if (!p->colorTex) return 0;

    if (p->samples != SDL_GPU_SAMPLECOUNT_1) {
        SDL_GPUTextureCreateInfo msaa = cti;
        msaa.sample_count = p->samples;
        msaa.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        p->msaaTex = SDL_CreateGPUTexture(dev, &msaa);
        if (!p->msaaTex) return 0;
    }
    if (p->materialPipeline) {
        SDL_GPUTextureCreateInfo motion = cti;
        motion.format = SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;
        p->motionTex = SDL_CreateGPUTexture(dev, &motion);
        if (!p->motionTex) return 0;
        if (p->samples != SDL_GPU_SAMPLECOUNT_1) {
            motion.sample_count = p->samples;
            motion.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            p->motionMsaaTex = SDL_CreateGPUTexture(dev, &motion);
            if (!p->motionMsaaTex) return 0;
        }
    }
    if (rw != w || rh != h) {
        SDL_GPUTextureCreateInfo post = cti;
        post.width = (Uint32)w;
        post.height = (Uint32)h;
        p->fsrIntermediate = SDL_CreateGPUTexture(dev, &post);
        p->fsrOutput = SDL_CreateGPUTexture(dev, &post);
        if (!p->fsrIntermediate || !p->fsrOutput) return 0;
    }
    SDL_GPUTextureCreateInfo dti = cti;
    dti.sample_count = p->samples;
    dti.format = p->depthFmt;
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
    p->renderW = rw;
    p->renderH = rh;
    return 1;
}

static int UIGpuMesh_EnsureVbo(UIGpuMeshPass* p, int vertCount) {
    if (!p || vertCount <= 0) return 0;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(p->gpu);
    if (!dev) return 0;
    int bytes = vertCount * sizeof(float) * (p->materialPipeline ? UI_GPU_MATERIAL_VERTEX_FLOATS : UI_GPU_LEGACY_VERTEX_FLOATS);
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

static int UIGpuMesh_PostPass(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* source,
        SDL_GPUTexture* dest, SDL_GPUGraphicsPipeline* pipeline, SDL_GPUSampler* sampler,
        const float uniforms[4]) {
    SDL_GPUColorTargetInfo info = {0};
    info.texture = dest;
    info.load_op = SDL_GPU_LOADOP_DONT_CARE;
    info.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* render = SDL_BeginGPURenderPass(cmd, &info, 1, NULL);
    if (!render) return 0;
    SDL_BindGPUGraphicsPipeline(render, pipeline);
    SDL_GPUTextureSamplerBinding binding = {0};
    binding.texture = source;
    binding.sampler = sampler;
    SDL_BindGPUFragmentSamplers(render, 0, &binding, 1);
    SDL_PushGPUFragmentUniformData(cmd, 0, uniforms, 4 * sizeof(float));
    SDL_DrawGPUPrimitives(render, 3, 1, 0, 0);
    SDL_EndGPURenderPass(render);
    return 1;
}

int UIGpuMesh_RasterScreenTris(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount,
                               float farZ, const float frame[12]) {
    if (!pass || !pass->ready || !outRgba || w < 2 || h < 2)
        return 0;
    /* MOCIDA_GPU_MESH=2 — one diagnostic triangle to validate download path. */
    pass->motionReady = 0;
    const int stride = pass->materialPipeline ? UI_GPU_MATERIAL_VERTEX_FLOATS : UI_GPU_LEGACY_VERTEX_FLOATS;
    float diag[3 * UI_GPU_MATERIAL_VERTEX_FLOATS] = {0};
    const char* mode = SDL_getenv("MOCIDA_GPU_MESH");
    if (mode && mode[0] == '2') {
        /* Screen-space corners → will be converted to NDC below. */
        float tmp[24] = {
            80,80,10, 1,0,0, 0,0,
            (float)w-80,80,10, 0,1,0, 0,0,
            (float)w*0.5f,(float)h-80,10, 0,0,1, 0,0
        };
        for (int i = 0; i < 3; ++i) memcpy(diag + i * stride, tmp + i * 8, sizeof(float) * 8);
        verts = diag;
        vertCount = 3;
        farZ = 100.0f;
    }
    if (!verts || vertCount < 3) return 0;
    if (vertCount % 3 != 0) return 0;
    float zMax = 1.0f;
    for (int i = 0; i < vertCount; i++) {
        float z = verts[i * stride + 2];
        if (z > zMax) zMax = z;
    }
    if (farZ < zMax * 1.05f) farZ = zMax * 1.05f;
    if (farZ < 1.0f) farZ = 1.0f;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(pass->gpu);
    if (!dev) return 0;
    const float scale = g_sceneFsrMode == 1 ? 0.667f : g_sceneFsrMode == 2 ? 0.588f : 1.0f;
    int rw = SDL_max(2, (int)(w * scale));
    int rh = SDL_max(2, (int)(h * scale));
    if (!UIGpuMesh_EnsureTargets(pass, w, h, rw, rh)) {
        if (rw == w && rh == h) return 0;
        rw = w;
        rh = h;
        if (!UIGpuMesh_EnsureTargets(pass, w, h, rw, rh)) return 0;
    }
    const int useFsr = rw != w || rh != h;
    if (!UIGpuMesh_EnsureVbo(pass, vertCount)) return 0;

    /* Pack clip-space: NDC xy from pixels, depth z/far in 0..1. */
    size_t nbytes = (size_t)vertCount * sizeof(float) * stride;
    void* map = SDL_MapGPUTransferBuffer(dev, pass->upload, false);
    if (!map) return 0;
    float* dst = (float*)map;
    for (int i = 0; i < vertCount; i++) {
        const float* s = verts + i * stride;
        float ndcX = (s[0] / (float)w) * 2.0f - 1.0f;
        /* Vulkan clip Y-up; soft pixels are Y-down. */
        float ndcY = 1.0f - (s[1] / (float)h) * 2.0f;
        float ndcZ = pass->reverseDepth ? s[2] : SDL_clamp(s[2] / farZ, 0.000001f, 0.999f);
        float* d = dst + i * stride;
        d[0] = ndcX;
        d[1] = ndcY;
        d[2] = ndcZ;
        memcpy(d + 3, s + 3, sizeof(float) * (stride - 3));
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
    if (uploadAtlas) SDL_GenerateMipmapsForGPUTexture(cmd, pass->atlasTex);

    SDL_GPUColorTargetInfo targets[2];
    SDL_zero(targets);
    SDL_GPUColorTargetInfo cti = {0};
    cti.texture = pass->msaaTex ? pass->msaaTex : pass->colorTex;
    cti.resolve_texture = pass->msaaTex ? pass->colorTex : NULL;
    cti.clear_color.r = 0.290f; /* #4a453c warm neutral clear (host Scene3D sets its own bg) */
    cti.clear_color.g = 0.271f;
    cti.clear_color.b = 0.235f;
    cti.clear_color.a = 1.0f;
    cti.load_op = SDL_GPU_LOADOP_CLEAR;
    cti.store_op = pass->msaaTex ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE;
    targets[0] = cti;
    if (pass->materialPipeline) {
        targets[1].texture = pass->motionMsaaTex ? pass->motionMsaaTex : pass->motionTex;
        targets[1].resolve_texture = pass->motionMsaaTex ? pass->motionTex : NULL;
        targets[1].load_op = SDL_GPU_LOADOP_CLEAR;
        targets[1].store_op = pass->motionMsaaTex ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE;
        SDL_PushGPUFragmentUniformData(cmd, 0, frame, 12 * sizeof(float));
    }

    SDL_GPUDepthStencilTargetInfo dti;
    SDL_zero(dti);
    dti.texture = pass->depthTex;
    dti.clear_depth = pass->reverseDepth ? 0.0f : 1.0f;
    dti.load_op = SDL_GPU_LOADOP_CLEAR;
    dti.store_op = SDL_GPU_STOREOP_DONT_CARE;
    dti.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    dti.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, targets, pass->materialPipeline ? 2 : 1, &dti);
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
    vp.w = (float)rw; vp.h = (float)rh;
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

    SDL_GPUTexture* finished = pass->colorTex;
    if (useFsr) {
        const float easu[4] = { (float)rw, (float)rh, (float)w, (float)h };
        const float rcas[4] = { 1.18f, (float)w, (float)h, 0.0f };
        if (!UIGpuMesh_PostPass(cmd, pass->colorTex, pass->fsrIntermediate,
                                pass->fsrEasu, pass->sampler, easu) ||
            !UIGpuMesh_PostPass(cmd, pass->fsrIntermediate, pass->fsrOutput,
                                pass->fsrRcas, pass->sampler, rcas)) {
            SDL_CancelGPUCommandBuffer(cmd);
            return 0;
        }
        finished = pass->fsrOutput;
        static int reportedMode;
        if (reportedMode != g_sceneFsrMode) {
            UI_INFO(UI_CAT_RENDER, "FSR 1 EASU + RCAS: %dx%d -> %dx%d", rw, rh, w, h);
            reportedMode = g_sceneFsrMode;
        }
    }
    SDL_GPUCopyPass* dl = SDL_BeginGPUCopyPass(cmd);
    if (!dl) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    SDL_GPUTextureRegion texReg;
    SDL_zero(texReg);
    texReg.texture = finished;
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
    pass->motionReady = pass->materialPipeline;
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
        if (p->msaaTex) SDL_ReleaseGPUTexture(dev, p->msaaTex);
        if (p->motionTex) SDL_ReleaseGPUTexture(dev, p->motionTex);
        if (p->motionMsaaTex) SDL_ReleaseGPUTexture(dev, p->motionMsaaTex);
        if (p->fsrIntermediate) SDL_ReleaseGPUTexture(dev, p->fsrIntermediate);
        if (p->fsrOutput) SDL_ReleaseGPUTexture(dev, p->fsrOutput);
        if (p->fsrEasu) SDL_ReleaseGPUGraphicsPipeline(dev, p->fsrEasu);
        if (p->fsrRcas) SDL_ReleaseGPUGraphicsPipeline(dev, p->fsrRcas);
        if (p->atlasTex) SDL_ReleaseGPUTexture(dev, p->atlasTex);
        if (p->sampler) SDL_ReleaseGPUSampler(dev, p->sampler);
        if (p->vbo) SDL_ReleaseGPUBuffer(dev, p->vbo);
        if (p->upload) SDL_ReleaseGPUTransferBuffer(dev, p->upload);
        if (p->download) SDL_ReleaseGPUTransferBuffer(dev, p->download);
        if (p->atlasUpload) SDL_ReleaseGPUTransferBuffer(dev, p->atlasUpload);
    }
    for (int i = 1; i < p->atlasCount; i++) SDL_free(p->atlasAssetNames[i]);
    free(p->atlasCpu);
    free(p);
}
