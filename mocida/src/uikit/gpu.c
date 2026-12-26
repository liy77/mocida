#include <uikit/gpu.h>
#include <uikit/gpu_mesh.h>
#include "gpu_vsm.h"
#include <uikit/gpu_gi.h>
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

/* ---- GPU mesh pass (SPIR-V / DXIL depth pipeline; soft present until composite) ---- */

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
    SDL_GPUGraphicsPipeline* opaqueDepth;
    SDL_GPUGraphicsPipeline* alphaPipeline;
    SDL_GPUTexture* colorTex;
    SDL_GPUTexture* msaaTex;
    SDL_GPUTexture* motionTex;
    SDL_GPUTexture* motionMsaaTex;
    SDL_GPUTexture* depthLinTex; /* R16F linear/hw depth for post SSAO/DOF */
    SDL_GPUTexture* depthLinMsaaTex; /* multisample depth-color attachment */
    SDL_GPUTexture* gbufNormalTex; /* RGBA8 packed world normal + metallic */
    SDL_GPUTexture* gbufNormalMsaaTex;
    SDL_GPUTextureFormat depthFmt;
    int materialPipeline;
    int reverseDepth;
    int motionReady;
    int depthLinReady;
    int gbufReady;
    int postReady;
    SDL_GPUTexture* fsrIntermediate;
    SDL_GPUTexture* fsrOutput;
    SDL_GPUTexture* postA;
    SDL_GPUTexture* postB;
    SDL_GPUTexture* bloomTex;
    SDL_GPUTexture* lightmapTex;
    SDL_GPUTexture* voxelTex;
    SDL_GPUTexture* probeTex;
    SDL_GPUTexture* decalTex;
    SDL_GPUTexture* shadowTex;
    struct UIGpuVsm* vsm;
    SDL_GPUGraphicsPipeline* fsrEasu;
    SDL_GPUGraphicsPipeline* fsrRcas;
    SDL_GPUGraphicsPipeline* sceneFxaa;
    SDL_GPUGraphicsPipeline* postFx;
    SDL_GPUGraphicsPipeline* bloomExtract;
    SDL_GPUGraphicsPipeline* bloomBlur;
    SDL_GPUGraphicsPipeline* bloomCombine;
    SDL_GPUGraphicsPipeline* decalPipe;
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

enum { UI_GPU_RT_MAX = 8 };

struct UIGpuRT {
    char id[64];
    int w, h;
    uint32_t* pixels;
};

static UIGpuMeshPass* g_meshPass = NULL;

/* Keep the opaque G-buffer and depth intact while blending the color target. */
static SDL_GPUGraphicsPipeline* UIGpuMesh_CreateAlphaPipeline(
        SDL_GPUDevice* dev, SDL_GPUGraphicsPipelineCreateInfo* info,
        SDL_GPUColorTargetDescription* targets) {
    SDL_GPUColorTargetDescription copy[4];
    SDL_memcpy(copy, targets, sizeof(copy));
    SDL_GPUColorTargetBlendState* blend = &copy[0].blend_state;
    blend->enable_blend = true;
    blend->src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    blend->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    blend->color_blend_op = SDL_GPU_BLENDOP_ADD;
    blend->src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    blend->dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    blend->alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    for (Uint32 i = 1; i < info->target_info.num_color_targets; ++i) {
        copy[i].blend_state.enable_color_write_mask = true;
        copy[i].blend_state.color_write_mask = 0;
    }
    SDL_GPUGraphicsPipelineCreateInfo alpha = *info;
    alpha.target_info.color_target_descriptions = copy;
    alpha.depth_stencil_state.enable_depth_write = false;
    return SDL_CreateGPUGraphicsPipeline(dev, &alpha);
}
static int g_sceneFsrMode;
static UIGpuPostFx g_postFx;
static UIGpuRT g_gpuRTs[UI_GPU_RT_MAX];
static int g_gpuRTCount;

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

static bool UIGpuMesh_UsesDxil(SDL_GPUDevice* dev) {
    return (SDL_GetGPUShaderFormats(dev) & SDL_GPU_SHADERFORMAT_DXIL) != 0;
}

static SDL_GPUShader* UIGpuMesh_LoadShader(SDL_GPUDevice* dev, const char* path,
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
    info.format = UIGpuMesh_UsesDxil(dev) ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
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

static const char* UIGpuMesh_FindShader(SDL_GPUDevice* dev, const char* name) {
    static char path[512];
    const char* roots[] = {SDL_getenv("MOCIDA_SHADER_DIR"), "assets/shaders",
                           "../assets/shaders", "../../assets/shaders"};
    const char* ext = UIGpuMesh_UsesDxil(dev) ? ".dxil" : ".spv";
    const char* dot = SDL_strrchr(name, '.');
    int stem = dot ? (int)(dot - name) : (int)SDL_strlen(name);
    for (size_t i = 0; i < SDL_arraysize(roots); i++) {
        if (!roots[i] || !*roots[i]) continue;
        int n = snprintf(path, sizeof(path), "%s/%.*s%s", roots[i], stem, name, ext);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;
        SDL_IOStream* io = SDL_IOFromFile(path, "rb");
        if (io) { SDL_CloseIO(io); return path; }
    }
    return NULL;
}

#include "gpu_vsm.inc"

static SDL_GPUGraphicsPipeline* UIGpuMesh_CreatePostPipeline(
        SDL_GPUDevice* dev, SDL_GPUShader* vertex, const char* shader,
        SDL_GPUTextureFormat format, int numSamplers) {
    const char* file = UIGpuMesh_FindShader(dev, shader);
    if (!file) return NULL;
    SDL_GPUShader* fragment = UIGpuMesh_LoadShader(dev, file, SDL_GPU_SHADERSTAGE_FRAGMENT,
                                                 numSamplers > 0 ? numSamplers : 1, 1);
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

static SDL_GPUSampleCount UIGpuMesh_RequestedSamples(const char* mode, int reverseDepth) {
    if (!mode) return reverseDepth ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
    if (!SDL_strcasecmp(mode, "auto")) {
        const char* quality = SDL_getenv("MOCIDA_RENDER_QUALITY");
        const int tier = quality ? SDL_atoi(quality) : 2;
        return tier >= 3 ? SDL_GPU_SAMPLECOUNT_4 :
               tier == 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
    }
    if (!SDL_strcmp(mode, "1") || !SDL_strcmp(mode, "4")) return SDL_GPU_SAMPLECOUNT_4;
    return !SDL_strcmp(mode, "2") ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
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
    if (!(SDL_GetGPUShaderFormats(dev) & (SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL))) {
        snprintf(p->status, sizeof(p->status), "%s (no SPIR-V/DXIL)",
                 UIGpu_DriverName(p->gpu));
        return p;
    }

    const bool motionSupported = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT,
        SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    const bool materialShaders = UIGpuMesh_FindShader(dev, "mesh_material.vert.spv") &&
                                 UIGpuMesh_FindShader(dev, "mesh_material.frag.spv");
    p->materialPipeline = motionSupported && materialShaders;
    p->depthFmt = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
        SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
        ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT : SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    p->reverseDepth = p->materialPipeline && p->depthFmt == SDL_GPU_TEXTUREFORMAT_D32_FLOAT
        && UIGpuMesh_FindShader(dev, "mesh_material_revz.vert.spv")
        && UIGpuMesh_FindShader(dev, "mesh_material_revz.frag.spv");
    const char* vertPath = UIGpuMesh_FindShader(dev, p->reverseDepth ? "mesh_material_revz.vert.spv"
        : p->materialPipeline ? "mesh_material.vert.spv" : "mesh.vert.spv");
    if (!vertPath) {
        snprintf(p->status, sizeof(p->status), "shader files missing");
        return p;
    }
    char vCopy[512], fCopy[512];
    snprintf(vCopy, sizeof(vCopy), "%s", vertPath);
    const char* fragPath = UIGpuMesh_FindShader(dev, p->reverseDepth ? "mesh_material_revz.frag.spv"
        : p->materialPipeline ? "mesh_material.frag.spv" : "mesh.frag.spv");
    if (!fragPath) {
        snprintf(p->status, sizeof(p->status), "shader files missing");
        return p;
    }
    snprintf(fCopy, sizeof(fCopy), "%s", fragPath);

    /* Clip-space verts already — no UBO. Frag samples albedo atlas. */
    p->vert = UIGpuMesh_LoadShader(dev, vCopy, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    p->frag = UIGpuMesh_LoadShader(dev, fCopy, SDL_GPU_SHADERSTAGE_FRAGMENT,
                                  p->materialPipeline ? 5 : 1, p->materialPipeline ? 1 : 0);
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

    SDL_GPUVertexAttribute attrs[10];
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
        /* albedoTile, normalTile, world, prevClip, smoothN, uv2, metalRough */
        const Uint32 offsets[] = { 8, 12, 16, 19, 22, 25, 27 };
        const SDL_GPUVertexElementFormat formats[] = {
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
        };
        for (Uint32 i = 0; i < SDL_arraysize(offsets); ++i) {
            attrs[i + 3].location = i + 3;
            attrs[i + 3].format = formats[i];
            attrs[i + 3].offset = offsets[i] * sizeof(float);
        }
    }

    SDL_GPUColorTargetDescription ctd[4];
    SDL_zero(ctd);
    ctd[0].format = p->colorFmt;
    /* DepthLin always (post SSAO/DOF). Material G-buffer: normalMR + roughMotion. */
    p->depthLinReady = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R16_FLOAT,
            SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    p->gbufReady = 0;
    if (p->materialPipeline) {
        p->gbufReady = SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
        ctd[1].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; /* normal + metallic */
        ctd[2].format = SDL_GPU_TEXTUREFORMAT_R16_FLOAT; /* depth lin */
        /* rough + motion: prefer RGBA16F, fall back to RGBA8 */
        if (SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT,
                SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
            ctd[3].format = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        } else {
            ctd[3].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        }
    } else {
        ctd[1].format = SDL_GPU_TEXTUREFORMAT_R16_FLOAT;
    }

    SDL_GPUGraphicsPipelineCreateInfo pci;
    SDL_zero(pci);
    pci.vertex_shader = p->vert;
    pci.fragment_shader = p->frag;
    pci.vertex_input_state.vertex_buffer_descriptions = &vbd;
    pci.vertex_input_state.num_vertex_buffers = 1;
    pci.vertex_input_state.vertex_attributes = attrs;
    pci.vertex_input_state.num_vertex_attributes = p->materialPipeline ? 10 : 3;
    pci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    const char* postVertex = UIGpuMesh_FindShader(dev, "fullscreen.vert.spv");
    if (!postVertex) postVertex = UIGpuMesh_FindShader(dev, "fsr1_fullscreen.vert.spv");
    const char* wantMsaa = SDL_getenv("MOCIDA_MSAA");
    pci.depth_stencil_state.enable_depth_test = true;
    pci.depth_stencil_state.enable_depth_write = true;
    pci.depth_stencil_state.compare_op = p->reverseDepth ? SDL_GPU_COMPAREOP_GREATER_OR_EQUAL
        : SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    pci.depth_stencil_state.enable_stencil_test = false;
    pci.target_info.color_target_descriptions = ctd;
    if (p->materialPipeline) {
        /* mesh_material.frag always writes 4 MRTs when depth+gbuf are ready. */
        if (!p->gbufReady || !p->depthLinReady) {
            UI_WARN(UI_CAT_RENDER, "UIGpuMesh: G-buffer formats unavailable — material MRT reduced");
        }
        pci.target_info.num_color_targets = (p->depthLinReady && p->gbufReady) ? 4 : 2;
    } else {
        pci.target_info.num_color_targets = p->depthLinReady ? 2 : 1;
    }
    pci.target_info.has_depth_stencil_target = true;
    pci.target_info.depth_stencil_format = p->depthFmt;

    // Every attachment must support the same sample count, including linear depth.
    p->samples = p->materialPipeline && (!p->gbufReady || !p->depthLinReady) ? SDL_GPU_SAMPLECOUNT_1 : UIGpuMesh_RequestedSamples(wantMsaa, p->reverseDepth);
    for (;;) {
        bool supported = SDL_GPUTextureSupportsSampleCount(dev, p->depthFmt, p->samples);
        for (Uint32 i = 0; supported && i < pci.target_info.num_color_targets; ++i) {
            supported = SDL_GPUTextureSupportsSampleCount(dev, ctd[i].format, p->samples);
        }
        if (supported || p->samples == SDL_GPU_SAMPLECOUNT_1) {
            pci.multisample_state.sample_count = p->samples;
            p->pipeline = SDL_CreateGPUGraphicsPipeline(dev, &pci);
        }
        if (p->pipeline || p->samples == SDL_GPU_SAMPLECOUNT_1) break;
        p->samples = p->samples == SDL_GPU_SAMPLECOUNT_4 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
    }
    if (p->pipeline) {
        p->alphaPipeline = UIGpuMesh_CreateAlphaPipeline(dev, &pci, ctd);
        if (!p->alphaPipeline) UI_WARN(UI_CAT_RENDER, "UIGpuMesh: alpha pipeline unavailable: %s", SDL_GetError());
    }
    if (postVertex && p->pipeline) {
        SDL_GPUShader* vertex = UIGpuMesh_LoadShader(dev, postVertex, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
        if (vertex) {
            if (wantMsaa && SDL_strcmp(wantMsaa, "0")) {
                p->sceneFxaa = UIGpuMesh_CreatePostPipeline(dev, vertex, "scene_fxaa.frag.spv", p->colorFmt, 1);
            }
            p->fsrEasu = UIGpuMesh_CreatePostPipeline(dev, vertex, "fsr1_easu.frag.spv", p->colorFmt, 1);
            p->fsrRcas = UIGpuMesh_CreatePostPipeline(dev, vertex, "fsr1_rcas.frag.spv", p->colorFmt, 1);
            p->postFx = UIGpuMesh_CreatePostPipeline(dev, vertex, "post_fx.frag.spv", p->colorFmt, 5);
            p->bloomExtract = UIGpuMesh_CreatePostPipeline(dev, vertex, "post_bloom_extract.frag.spv", p->colorFmt, 1);
            p->bloomBlur = UIGpuMesh_CreatePostPipeline(dev, vertex, "post_blur.frag.spv", p->colorFmt, 1);
            p->bloomCombine = UIGpuMesh_CreatePostPipeline(dev, vertex, "post_bloom_combine.frag.spv", p->colorFmt, 2);
            p->decalPipe = UIGpuMesh_CreatePostPipeline(dev, vertex, "decal_project.frag.spv", p->colorFmt, 4);
            p->postReady = p->postFx && p->depthLinReady ? 1 : 0;
            SDL_ReleaseGPUShader(dev, vertex);
        }
        UI_INFO(UI_CAT_RENDER, "Scene AA: %s; FSR 1: %s; post-FX: %s",
                p->samples == SDL_GPU_SAMPLECOUNT_4 ? "MSAA 4x"
                    : p->samples == SDL_GPU_SAMPLECOUNT_2 ? "MSAA 2x" : p->sceneFxaa ? "FXAA" : "single sample",
                p->fsrEasu && p->fsrRcas ? "ready" : "unavailable",
                p->postReady ? "SSAO/SSR/bloom/DOF/tonemap" : "unavailable");
    }
    // Opt in for the built-in opaque material. Coverage must match the
    // fragment program, so custom shaders must supply their own depth variant.
    const char* prepass = SDL_getenv("MOCIDA_DEPTH_PREPASS");
    if (p->pipeline && p->materialPipeline && prepass && !SDL_strcmp(prepass, "1")) {
        const char* file = UIGpuMesh_FindShader(dev, "mesh_opaque_depth.frag.spv");
        SDL_GPUShader* depth = file ? UIGpuMesh_LoadShader(dev, file, SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0) : NULL;
        if (depth) {
            SDL_GPUGraphicsPipelineCreateInfo z = pci;
            SDL_GPUColorTargetDescription masked[SDL_arraysize(ctd)];
            for (Uint32 i = 0; i < z.target_info.num_color_targets; ++i) {
                masked[i] = ctd[i];
                masked[i].blend_state.enable_color_write_mask = true;
                masked[i].blend_state.color_write_mask = 0;
            }
            z.target_info.color_target_descriptions = masked;
            z.fragment_shader = depth;
            p->opaqueDepth = SDL_CreateGPUGraphicsPipeline(dev, &z);
            if (p->opaqueDepth) {
                SDL_GPUGraphicsPipelineCreateInfo shaded = pci;
                shaded.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_EQUAL;
                shaded.depth_stencil_state.enable_depth_write = false;
                SDL_GPUGraphicsPipeline* equal = SDL_CreateGPUGraphicsPipeline(dev, &shaded);
                if (equal) {
                    SDL_ReleaseGPUGraphicsPipeline(dev, p->pipeline);
                    p->pipeline = equal;
                } else {
                    SDL_ReleaseGPUGraphicsPipeline(dev, p->opaqueDepth);
                    p->opaqueDepth = NULL;
                }
            }
            SDL_ReleaseGPUShader(dev, depth);
        }
        if (p->opaqueDepth) UI_INFO(UI_CAT_RENDER, "Depth prepass: opaque material");
        else UI_WARN(UI_CAT_RENDER, "No compatible depth pipeline, using single pass");
    }
    if (!p->pipeline) {
        snprintf(p->status, sizeof(p->status), "pipeline failed: %s",
                 SDL_GetError());
        UI_WARN(UI_CAT_RENDER, "UIGpuMesh: %s", p->status);
        return p;
    }

    p->ready = 1;
    if (p->materialPipeline) {
        p->vsm = VsmCreate(dev, p->depthFmt);
        UIGpuGI_LightmapClear(0.55f, 0.55f, 0.58f);
        UIGpuGI_LightmapUpload(p);
        UIGpuGI_VoxelClear(-256.f, -64.f, -256.f, 16.f);
        UIGpuGI_VoxelUpload(p);
        UIGpuGI_ProbeBegin(0.f, 40.f, 0.f, 200.f, 0.35f, 1.f, 1.f, 1.f);
        UIGpuGI_ProbeUpload(p);
        UIGpuGI_DecalSetTexture(p, NULL, 0, 0);
    }
    snprintf(p->status, sizeof(p->status), "%s %s %s%s",
             UIGpu_DriverName(p->gpu), UIGpuMesh_UsesDxil(dev) ? "DXIL" : "SPIR-V",
             p->materialPipeline ? "material" : "albedo",
             p->postReady ? "+post" : "");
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

#include "ray_scene.inc"



static float waterImpacts[16];
void UIGpuMesh_WaterStep(const void *scene, int pulse, int grounded,
                         float x, float z, float floorY, float time) {
    static const void *previous;
    static int last, onFloor;
    static unsigned cursor;
    if (previous != scene || !scene || fabsf(floorY - rayData[2]) > 14.f) {
        memset(waterImpacts, 0, sizeof(waterImpacts));
        previous = scene;
    } else if (grounded && (!onFloor || last != pulse)) {
        float *p = waterImpacts + (cursor++ & 3)*4;
        p[0] = x; p[1] = z; p[2] = time; p[3] = onFloor ? 1.f : 1.55f;
    }
    rayData[1] = time;
    rayData[2] = floorY;
    last = pulse;
    onFloor = grounded;
}

void UIGpuMesh_SetFsrMode(int mode) {
    g_sceneFsrMode = (mode == 1 || mode == 2) && UIGpuMesh_FsrAvailable() ? mode : 0;
}

void UIGpuMesh_SetPostFx(const UIGpuPostFx* fx) {
    if (!fx) {
        SDL_zero(g_postFx);
        return;
    }
    g_postFx = *fx;
}

int UIGpuMesh_PostFxReady(void) {
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    return pass && pass->postReady && pass->postFx ? 1 : 0;
}

int UIGpuMesh_UsesMaterialPipeline(const UIGpuMeshPass* pass) {
    return pass && pass->materialPipeline && pass->ready;
}

SDL_GPUTexture* UIGpuMesh_MotionTexture(const UIGpuMeshPass* pass) {
    return pass && pass->motionReady ? pass->motionTex : NULL;
}

static int g_meshScope = 0;

static void UIGpuMesh_AtlasReset(UIGpuMeshPass* pass) {
    if (!pass || !pass->atlasCpu) return;
    for (int i = 1; i < pass->atlasCount; i++) SDL_free(pass->atlasAssetNames[i]);
    memset(pass->atlasAssetNames, 0, sizeof(pass->atlasAssetNames));
    memset(pass->atlasSlots, 0, sizeof(pass->atlasSlots));
    memset(pass->atlasCells, 0, sizeof(pass->atlasCells));
    memset(pass->atlasRegions, 0, sizeof(pass->atlasRegions));
    memset(pass->atlasCpu, 255, (size_t)GPU_ATLAS_SIZE * GPU_ATLAS_SIZE * 4u);
    /* Slot 0 stays the reserved white tile in the last cell. */
    pass->atlasCells[(GPU_ATLAS_COLS - 1) * GPU_ATLAS_COLS] = true;
    pass->atlasCount = 1;
    pass->atlasLargeCount = 0;
    pass->atlasDirty = 1;
}

void UIGpuMesh_AtlasBegin(UIGpuMeshPass* pass) {
    /* Default: keep tiles across frames. MOCIDA_ATLAS_CLEAR=1 resets each draw.
       District/house remounts should call UIGpuMesh_SelectScope instead. */
    const char* clear = SDL_getenv("MOCIDA_ATLAS_CLEAR");
    if (clear && clear[0] == '1') UIGpuMesh_AtlasReset(pass);
}

int UIGpuMesh_CurrentScope(void) {
    return g_meshScope;
}

void UIGpuMesh_SelectScope(int scope) {
    if (scope < 0) scope = 0;
    if (scope == g_meshScope) return;
    /* Only record the active scope id. Clearing the live atlas here blanked
       ContinuousWorld whenever scenes/overlays flipped scopes each frame.
       Opt-in wipe: MOCIDA_ATLAS_CLEAR=1 via AtlasBegin; full teardown still
       happens in UIGpuMesh_Shutdown. Game builds that park per-scope passes
       (mocida-qhd) free older parks separately. */
    g_meshScope = scope;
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
    if (p->gbufNormalTex) { SDL_ReleaseGPUTexture(dev, p->gbufNormalTex); p->gbufNormalTex = NULL; }
    if (p->gbufNormalMsaaTex) { SDL_ReleaseGPUTexture(dev, p->gbufNormalMsaaTex); p->gbufNormalMsaaTex = NULL; }
    if (p->depthLinTex) { SDL_ReleaseGPUTexture(dev, p->depthLinTex); p->depthLinTex = NULL; }
    if (p->depthLinMsaaTex) { SDL_ReleaseGPUTexture(dev, p->depthLinMsaaTex); p->depthLinMsaaTex = NULL; }
    if (p->fsrIntermediate) { SDL_ReleaseGPUTexture(dev, p->fsrIntermediate); p->fsrIntermediate = NULL; }
    if (p->fsrOutput) { SDL_ReleaseGPUTexture(dev, p->fsrOutput); p->fsrOutput = NULL; }
    if (p->postA) { SDL_ReleaseGPUTexture(dev, p->postA); p->postA = NULL; }
    if (p->postB) { SDL_ReleaseGPUTexture(dev, p->postB); p->postB = NULL; }
    if (p->bloomTex) { SDL_ReleaseGPUTexture(dev, p->bloomTex); p->bloomTex = NULL; }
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
        if (p->gbufReady) {
            SDL_GPUTextureCreateInfo nrm = cti;
            nrm.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            p->gbufNormalTex = SDL_CreateGPUTexture(dev, &nrm);
            if (!p->gbufNormalTex) return 0;
            if (p->samples != SDL_GPU_SAMPLECOUNT_1) {
                nrm.sample_count = p->samples;
                nrm.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
                p->gbufNormalMsaaTex = SDL_CreateGPUTexture(dev, &nrm);
                if (!p->gbufNormalMsaaTex) return 0;
            }
        }
        /* Target 3: roughness + motion (RGBA16F preferred). */
        SDL_GPUTextureCreateInfo motion = cti;
        if (SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT,
                SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
            motion.format = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        } else {
            motion.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        }
        p->motionTex = SDL_CreateGPUTexture(dev, &motion);
        if (!p->motionTex) return 0;
        p->motionReady = 1;
        if (p->samples != SDL_GPU_SAMPLECOUNT_1) {
            motion.sample_count = p->samples;
            motion.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            p->motionMsaaTex = SDL_CreateGPUTexture(dev, &motion);
            if (!p->motionMsaaTex) return 0;
        }
    }
    if (p->depthLinReady) {
        SDL_GPUTextureCreateInfo depthLin = cti;
        depthLin.format = SDL_GPU_TEXTUREFORMAT_R16_FLOAT;
        p->depthLinTex = SDL_CreateGPUTexture(dev, &depthLin);
        if (!p->depthLinTex) return 0;
        if (p->samples != SDL_GPU_SAMPLECOUNT_1) {
            depthLin.sample_count = p->samples;
            depthLin.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            p->depthLinMsaaTex = SDL_CreateGPUTexture(dev, &depthLin);
            if (!p->depthLinMsaaTex) return 0;
        }
    }
    if (p->postReady) {
        p->postA = SDL_CreateGPUTexture(dev, &cti);
        p->postB = SDL_CreateGPUTexture(dev, &cti);
        p->bloomTex = SDL_CreateGPUTexture(dev, &cti);
        if (!p->postA || !p->postB || !p->bloomTex) return 0;
        if (!p->lightmapTex) {
            SDL_GPUTextureCreateInfo lm = cti;
            lm.width = 1;
            lm.height = 1;
            p->lightmapTex = SDL_CreateGPUTexture(dev, &lm);
            if (p->lightmapTex) {
                /* 1×1 white so GI energy still lifts when no bake is bound. */
                SDL_GPUTransferBufferCreateInfo tbiLm;
                SDL_zero(tbiLm);
                tbiLm.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
                tbiLm.size = 4;
                SDL_GPUTransferBuffer* up = SDL_CreateGPUTransferBuffer(dev, &tbiLm);
                if (up) {
                    void* map = SDL_MapGPUTransferBuffer(dev, up, false);
                    if (map) {
                        uint8_t white[4] = {255, 255, 255, 255};
                        memcpy(map, white, 4);
                        SDL_UnmapGPUTransferBuffer(dev, up);
                        SDL_GPUCommandBuffer* cmdLm = SDL_AcquireGPUCommandBuffer(dev);
                        if (cmdLm) {
                            SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmdLm);
                            if (cp) {
                                SDL_GPUTextureTransferInfo xfer;
                                SDL_zero(xfer);
                                xfer.transfer_buffer = up;
                                SDL_GPUTextureRegion reg;
                                SDL_zero(reg);
                                reg.texture = p->lightmapTex;
                                reg.w = 1; reg.h = 1; reg.d = 1;
                                SDL_UploadToGPUTexture(cp, &xfer, &reg, false);
                                SDL_EndGPUCopyPass(cp);
                                SDL_SubmitGPUCommandBuffer(cmdLm);
                            } else {
                                SDL_CancelGPUCommandBuffer(cmdLm);
                            }
                        }
                    }
                    SDL_ReleaseGPUTransferBuffer(dev, up);
                }
            }
        }
    }
    if (rw == w && rh == h && p->sceneFxaa && p->samples == SDL_GPU_SAMPLECOUNT_1) {
        p->fsrIntermediate = SDL_CreateGPUTexture(dev, &cti);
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

static int UIGpuMesh_PostPassN(SDL_GPUCommandBuffer* cmd,
        SDL_GPUTexture* const* sources, int sourceCount,
        SDL_GPUTexture* dest, SDL_GPUGraphicsPipeline* pipeline, SDL_GPUSampler* sampler,
        const float* uniforms, Uint32 uniformBytes) {
    if (!pipeline || !dest || sourceCount < 1 || sourceCount > 4) return 0;
    SDL_GPUColorTargetInfo info = {0};
    info.texture = dest;
    info.load_op = SDL_GPU_LOADOP_DONT_CARE;
    info.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass* render = SDL_BeginGPURenderPass(cmd, &info, 1, NULL);
    if (!render) return 0;
    SDL_BindGPUGraphicsPipeline(render, pipeline);
    SDL_GPUTextureSamplerBinding bindings[4];
    SDL_zero(bindings);
    for (int i = 0; i < sourceCount; ++i) {
        bindings[i].texture = sources[i];
        bindings[i].sampler = sampler;
    }
    SDL_BindGPUFragmentSamplers(render, 0, bindings, (Uint32)sourceCount);
    if (uniforms && uniformBytes > 0) {
        SDL_PushGPUFragmentUniformData(cmd, 0, uniforms, uniformBytes);
    }
    SDL_DrawGPUPrimitives(render, 3, 1, 0, 0);
    SDL_EndGPURenderPass(render);
    return 1;
}

static int UIGpuMesh_PostPass(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* source,
        SDL_GPUTexture* dest, SDL_GPUGraphicsPipeline* pipeline, SDL_GPUSampler* sampler,
        const float uniforms[4]) {
    SDL_GPUTexture* srcs[1] = { source };
    return UIGpuMesh_PostPassN(cmd, srcs, 1, dest, pipeline, sampler, uniforms, 4 * sizeof(float));
}

static int UIGpuMesh_RunPostStack(UIGpuMeshPass* pass, SDL_GPUCommandBuffer* cmd,
                                  SDL_GPUTexture** finishedInOut, int rw, int rh, float farZ) {
    if (!pass || !pass->postReady || !g_postFx.enabled || !finishedInOut || !*finishedInOut)
        return 1;
    if (!pass->depthLinTex || !pass->postA || !pass->postB) return 1;

    float params[36];
    SDL_zero(params);
    /* uTone */ params[0] = g_postFx.exposure > 0.0f ? g_postFx.exposure : 1.0f;
    params[1] = (float)g_postFx.tonemap_mode;
    params[2] = g_postFx.bloom;
    params[3] = g_postFx.ssao;
    /* uFx */ params[4] = g_postFx.ssr;
    params[5] = g_postFx.dof_near;
    params[6] = g_postFx.dof_far;
    params[7] = g_postFx.gi_boost;
    /* uFog */ params[8] = g_postFx.fog_r;
    params[9] = g_postFx.fog_g;
    params[10] = g_postFx.fog_b;
    params[11] = g_postFx.fog_density;
    /* uProbe0 */ params[12] = g_postFx.probe_x;
    params[13] = g_postFx.probe_y;
    params[14] = g_postFx.probe_z;
    params[15] = g_postFx.probe_radius;
    /* uProbe1 */ params[16] = g_postFx.probe_r;
    params[17] = g_postFx.probe_g;
    params[18] = g_postFx.probe_b;
    params[19] = g_postFx.probe_intensity;
    /* uDecal0 */ params[20] = g_postFx.decal_x;
    params[21] = g_postFx.decal_y;
    params[22] = g_postFx.decal_z;
    params[23] = g_postFx.decal_size;
    /* uDecal1 */ params[24] = g_postFx.decal_r;
    params[25] = g_postFx.decal_g;
    params[26] = g_postFx.decal_b;
    params[27] = g_postFx.decal_a;
    /* uCam */ params[28] = g_postFx.cam_x;
    params[29] = g_postFx.cam_y;
    params[30] = g_postFx.cam_z;
    params[31] = g_postFx.cam_far > 0.0f ? g_postFx.cam_far : farZ;
    /* uSize */ params[32] = (float)rw;
    params[33] = (float)rh;
    params[34] = 1.0f / (float)rw;
    params[35] = 1.0f / (float)rh;

    SDL_GPUTexture* lm = pass->lightmapTex ? pass->lightmapTex : pass->atlasTex;
    SDL_GPUTexture* nrm = pass->gbufNormalTex ? pass->gbufNormalTex : pass->atlasTex;
    SDL_GPUTexture* rm = pass->motionTex ? pass->motionTex : pass->atlasTex;
    SDL_GPUTexture* srcs[5] = { *finishedInOut, pass->depthLinTex, lm, nrm, rm };
    if (!UIGpuMesh_PostPassN(cmd, srcs, 5, pass->postA, pass->postFx, pass->sampler,
                             params, sizeof(params))) {
        return 0;
    }
    SDL_GPUTexture* cur = pass->postA;

    if (g_postFx.bloom > 0.001f && pass->bloomExtract && pass->bloomBlur && pass->bloomCombine
        && pass->bloomTex) {
        float extract[4] = { 0.65f, g_postFx.bloom, 1.0f / (float)rw, 1.0f / (float)rh };
        SDL_GPUTexture* one[1] = { cur };
        if (!UIGpuMesh_PostPassN(cmd, one, 1, pass->bloomTex, pass->bloomExtract, pass->sampler,
                                 extract, sizeof(extract))) {
            return 0;
        }
        float blurH[4] = { 1.0f, 0.0f, 1.0f / (float)rw, 1.0f / (float)rh };
        one[0] = pass->bloomTex;
        if (!UIGpuMesh_PostPassN(cmd, one, 1, pass->postB, pass->bloomBlur, pass->sampler,
                                 blurH, sizeof(blurH))) {
            return 0;
        }
        float blurV[4] = { 0.0f, 1.0f, 1.0f / (float)rw, 1.0f / (float)rh };
        one[0] = pass->postB;
        if (!UIGpuMesh_PostPassN(cmd, one, 1, pass->bloomTex, pass->bloomBlur, pass->sampler,
                                 blurV, sizeof(blurV))) {
            return 0;
        }
        float combine[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        SDL_GPUTexture* pair[2] = { cur, pass->bloomTex };
        if (!UIGpuMesh_PostPassN(cmd, pair, 2, pass->postB, pass->bloomCombine, pass->sampler,
                                 combine, sizeof(combine))) {
            return 0;
        }
        cur = pass->postB;
    }

    /* Projective decal on G-buffer depth. */
    UIGpuGI* gi = UIGpuGI_State();
    if (gi->decalEnabled && pass->decalPipe && pass->decalTex && pass->depthLinTex) {
        float decalU[28];
        SDL_zero(decalU);
        decalU[0] = gi->decalPos[0]; decalU[1] = gi->decalPos[1]; decalU[2] = gi->decalPos[2];
        decalU[3] = gi->decalSize;
        decalU[4] = gi->decalAxisX[0]; decalU[5] = gi->decalAxisX[1]; decalU[6] = gi->decalAxisX[2];
        decalU[8] = gi->decalAxisY[0]; decalU[9] = gi->decalAxisY[1]; decalU[10] = gi->decalAxisY[2];
        decalU[12] = gi->decalAxisZ[0]; decalU[13] = gi->decalAxisZ[1]; decalU[14] = gi->decalAxisZ[2];
        decalU[16] = gi->decalColor[0]; decalU[17] = gi->decalColor[1];
        decalU[18] = gi->decalColor[2]; decalU[19] = gi->decalColor[3];
        decalU[20] = g_postFx.cam_x; decalU[21] = g_postFx.cam_y;
        decalU[22] = g_postFx.cam_z; decalU[23] = g_postFx.cam_far > 0.f ? g_postFx.cam_far : farZ;
        decalU[24] = (float)rw; decalU[25] = (float)rh;
        decalU[26] = 1.f / (float)rw; decalU[27] = 1.f / (float)rh;
        SDL_GPUTexture* dest = (cur == pass->postA) ? pass->postB : pass->postA;
        SDL_GPUTexture* dsrc[4] = { cur, pass->depthLinTex, pass->decalTex, nrm };
        if (UIGpuMesh_PostPassN(cmd, dsrc, 4, dest, pass->decalPipe, pass->sampler,
                                decalU, sizeof(decalU))) {
            cur = dest;
        }
    }

    *finishedInOut = cur;
    static int postLogged;
    if (!postLogged) {
        UI_INFO(UI_CAT_RENDER, "GPU post-FX: tonemap=%d bloom=%.2f ssao=%.2f ssr=%.2f gi=%.2f",
                g_postFx.tonemap_mode, g_postFx.bloom, g_postFx.ssao, g_postFx.ssr, g_postFx.gi_boost);
        postLogged = 1;
    }
    return 1;
}

/* Accessors for gpu_gi.c uploads. */
SDL_GPUDevice* UIGpuMesh_Device(UIGpuMeshPass* pass) {
    return pass && pass->gpu ? (SDL_GPUDevice*)UIGpu_Device(pass->gpu) : NULL;
}
SDL_GPUTexture** UIGpuMesh_LightmapTexPtr(UIGpuMeshPass* pass) {
    return pass ? &pass->lightmapTex : NULL;
}
SDL_GPUTexture** UIGpuMesh_VoxelTexPtr(UIGpuMeshPass* pass) {
    return pass ? &pass->voxelTex : NULL;
}
SDL_GPUTexture** UIGpuMesh_ProbeTexPtr(UIGpuMeshPass* pass) {
    return pass ? &pass->probeTex : NULL;
}
SDL_GPUTexture** UIGpuMesh_DecalTexPtr(UIGpuMeshPass* pass) {
    return pass ? &pass->decalTex : NULL;
}
SDL_GPUTexture** UIGpuMesh_ShadowTexPtr(UIGpuMeshPass* pass) {
    return pass ? &pass->shadowTex : NULL;
}
SDL_GPUSampler* UIGpuMesh_Sampler(UIGpuMeshPass* pass) {
    return pass ? pass->sampler : NULL;
}

int UIGpuMesh_RasterScene(UIGpuMeshPass* pass, uint32_t* outRgba, int w, int h,
                          const float* verts, int vertCount, int opaqueVerts, float farZ,
                          const float frame[12], const UIGpuShadowScene* scene) {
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
        opaqueVerts = 3;
        farZ = 100.0f;
    }
    if (!verts || vertCount < 3) return 0;
    if (vertCount % 3 != 0) return 0;
    if (opaqueVerts < 0 || opaqueVerts > vertCount || opaqueVerts % 3) return 0;
    if (opaqueVerts < vertCount && !pass->alphaPipeline) return 0;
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
        /* Negative Z marks a positive view distance for the VSM material
           vertex shader. Restore clip W for perspective-correct receivers. */
        if (scene && pass->vsm) ndcZ = -fmaxf(1.f, s[2]);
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

    VsmUniforms vsm = {0};
    if (pass->vsm && scene && !VsmRender(dev, cmd, pass->vsm, scene, frame, rh, &vsm)) {
        UI_WARN(UI_CAT_RENDER, "VSM stream failed, reverting to baked shadows: %s", SDL_GetError());
        VsmRelease(dev, pass->vsm);
        pass->vsm = NULL;
    }

    SDL_GPUColorTargetInfo targets[4];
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
    /* Vulkan requires all active MRT attachments to match the sample count. */
    SDL_GPUColorTargetInfo linearDepth = {
        .texture = pass->depthLinMsaaTex ? pass->depthLinMsaaTex : pass->depthLinTex,
        .resolve_texture = pass->depthLinMsaaTex ? pass->depthLinTex : NULL,
        .load_op = SDL_GPU_LOADOP_CLEAR,
        .store_op = pass->depthLinMsaaTex ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE,
        .clear_color = {1.f, 0.f, 0.f, 0.f}
    };
    int colorTargets = 1;
    if (pass->materialPipeline) {
        /* MRT: color, normalMR, depthLin, roughMotion */
        if (pass->gbufReady && pass->gbufNormalTex) {
            targets[1].texture = pass->gbufNormalMsaaTex ? pass->gbufNormalMsaaTex : pass->gbufNormalTex;
            targets[1].resolve_texture = pass->gbufNormalMsaaTex ? pass->gbufNormalTex : NULL;
            targets[1].load_op = SDL_GPU_LOADOP_CLEAR;
            targets[1].store_op = pass->gbufNormalMsaaTex ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE;
            targets[1].clear_color.r = 0.5f;
            targets[1].clear_color.g = 0.5f;
            targets[1].clear_color.b = 1.0f;
            targets[1].clear_color.a = 0.0f;
            colorTargets = 2;
        }
        if (pass->depthLinReady && pass->depthLinTex) {
            targets[colorTargets++] = linearDepth;
        }
        if (pass->motionTex) {
            targets[colorTargets].texture = pass->motionMsaaTex ? pass->motionMsaaTex : pass->motionTex;
            targets[colorTargets].resolve_texture = pass->motionMsaaTex ? pass->motionTex : NULL;
            targets[colorTargets].load_op = SDL_GPU_LOADOP_CLEAR;
            targets[colorTargets].store_op = pass->motionMsaaTex ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE;
            colorTargets++;
        }
        _Static_assert(sizeof(VsmUniforms) == 22 * 16, "VSM std140 layout");
        enum { rayOffset = 36 + sizeof(VsmUniforms) / sizeof(float) };
        float ubo[rayOffset + RAY_FLOATS + 16];
        SDL_zero(ubo);
        memcpy(ubo, frame, 12 * sizeof(float));
        UIGpuGI* gi = UIGpuGI_State();
        ubo[10] = gi->giEnergy;
        ubo[11] = gi->lightmapEnergy;
        ubo[12] = gi->voxelOrigin[0]; ubo[13] = gi->voxelOrigin[1]; ubo[14] = gi->voxelOrigin[2];
        ubo[15] = gi->voxelSize;
        ubo[16] = gi->probePos[0]; ubo[17] = gi->probePos[1]; ubo[18] = gi->probePos[2];
        ubo[19] = gi->probeIntensity;
        ubo[20] = gi->probeTint[0]; ubo[21] = gi->probeTint[1]; ubo[22] = gi->probeTint[2];
        ubo[23] = gi->probeRadius;
        /* Light dir + shadow strength (w). */
        ubo[24] = gi->shadowLightDir[0] != 0.f || gi->shadowLightDir[1] != 0.f
            ? gi->shadowLightDir[0] : 0.32f;
        ubo[25] = gi->shadowLightDir[0] != 0.f || gi->shadowLightDir[1] != 0.f
            ? gi->shadowLightDir[1] : -0.85f;
        ubo[26] = gi->shadowLightDir[0] != 0.f || gi->shadowLightDir[1] != 0.f
            ? gi->shadowLightDir[2] : 0.41f;
        ubo[27] = gi->shadowStrength > 0.f ? gi->shadowStrength : 1.0f;
        ubo[28] = gi->shadowOrigin[0]; ubo[29] = gi->shadowOrigin[1]; ubo[30] = gi->shadowOrigin[2];
        ubo[31] = gi->shadowExtent > 1.f ? gi->shadowExtent : 400.f;
        if (vsm.volume[3] > 0.f) {
            /* Shader normalizes -uLightDir. The sun lies above the caster. */
            ubo[24] = -vsm.light[2];
            ubo[25] = 1.f;
            ubo[26] = -vsm.light[3];
            memcpy(ubo + 36, &vsm, sizeof(vsm));
        }
        RayWrite(ubo + rayOffset);
        memcpy(ubo + rayOffset + RAY_FLOATS, waterImpacts, sizeof(waterImpacts));
        SDL_PushGPUFragmentUniformData(cmd, 0, ubo, sizeof(ubo));
    } else if (pass->depthLinReady && pass->depthLinTex) {
        targets[1] = linearDepth;
        colorTargets = 2;
    }

    SDL_GPUDepthStencilTargetInfo dti;
    SDL_zero(dti);
    dti.texture = pass->depthTex;
    dti.clear_depth = pass->reverseDepth ? 0.0f : 1.0f;
    dti.load_op = SDL_GPU_LOADOP_CLEAR;
    dti.store_op = SDL_GPU_STOREOP_DONT_CARE;
    dti.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    dti.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, targets, colorTargets, &dti);
    if (!rp) { SDL_CancelGPUCommandBuffer(cmd); return 0; }
    SDL_BindGPUGraphicsPipeline(rp, pass->pipeline);
    {
        SDL_GPUTextureSamplerBinding binds[5];
        SDL_zero(binds);
        binds[0].texture = pass->atlasTex;
        binds[0].sampler = pass->sampler;
        int nBind = 1;
        if (pass->materialPipeline) {
            binds[1].texture = pass->lightmapTex ? pass->lightmapTex : pass->atlasTex;
            binds[1].sampler = pass->sampler;
            binds[2].texture = pass->voxelTex ? pass->voxelTex : pass->atlasTex;
            binds[2].sampler = pass->sampler;
            binds[3].texture = pass->probeTex ? pass->probeTex : pass->atlasTex;
            binds[3].sampler = pass->sampler;
            binds[4].texture = vsm.volume[3] > 0.f ? pass->vsm->sunMap
                : pass->shadowTex ? pass->shadowTex : pass->atlasTex;
            binds[4].sampler = pass->sampler;
            nBind = 5;
        }
        SDL_BindGPUFragmentSamplers(rp, 0, binds, (Uint32)nBind);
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
    Uint32 opaqueN = SDL_min(drawN, (Uint32)opaqueVerts);
    if (pass->opaqueDepth && opaqueN) {
        SDL_BindGPUGraphicsPipeline(rp, pass->opaqueDepth);
        SDL_DrawGPUPrimitives(rp, opaqueN, 1, 0, 0);
        SDL_BindGPUGraphicsPipeline(rp, pass->pipeline);
    }
    if (opaqueN) SDL_DrawGPUPrimitives(rp, opaqueN, 1, 0, 0);
    if (drawN > opaqueN) {
        SDL_BindGPUGraphicsPipeline(rp, pass->alphaPipeline);
        SDL_DrawGPUPrimitives(rp, drawN - opaqueN, 1, opaqueN, 0);
    }
    SDL_EndGPURenderPass(rp);

    SDL_GPUTexture* finished = pass->colorTex;
    if (!UIGpuMesh_RunPostStack(pass, cmd, &finished, rw, rh, farZ)) {
        SDL_CancelGPUCommandBuffer(cmd);
        return 0;
    }
    if (useFsr) {
        const float easu[4] = { (float)rw, (float)rh, (float)w, (float)h };
        const float rcas[4] = { 1.18f, (float)w, (float)h, 0.0f };
        if (!UIGpuMesh_PostPass(cmd, finished, pass->fsrIntermediate,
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
    // After RCAS its intermediate is free for the display-resolution FXAA pass.
    if (pass->sceneFxaa && pass->fsrIntermediate && (useFsr || pass->samples == SDL_GPU_SAMPLECOUNT_1)) {
        const float screen[4] = { 1.0f / w, 1.0f / h, 0.0f, 0.0f };
        if (UIGpuMesh_PostPass(cmd, finished, pass->fsrIntermediate, pass->sceneFxaa, pass->sampler, screen))
            finished = pass->fsrIntermediate;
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

int UIGpuMesh_RasterScreenTrisAlpha(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount, int opaqueVerts,
                               float farZ, const float frame[12]) {
    return UIGpuMesh_RasterScene(pass, outRgba, w, h, verts, vertCount, opaqueVerts, farZ, frame, NULL);
}

int UIGpuMesh_RasterScreenTris(UIGpuMeshPass* pass,
                               uint32_t* outRgba, int w, int h,
                               const float* verts, int vertCount,
                               float farZ, const float frame[12]) {
    return UIGpuMesh_RasterScreenTrisAlpha(pass, outRgba, w, h, verts, vertCount,
                                          vertCount, farZ, frame);
}

UIGpuRT* UIGpuRT_Acquire(const char* id, int w, int h) {
    if (!id || !id[0] || w < 2 || h < 2) return NULL;
    for (int i = 0; i < g_gpuRTCount; ++i) {
        if (SDL_strcmp(g_gpuRTs[i].id, id) == 0) {
            UIGpuRT* rt = &g_gpuRTs[i];
            if (rt->w != w || rt->h != h || !rt->pixels) {
                free(rt->pixels);
                rt->pixels = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
                rt->w = w;
                rt->h = h;
                if (!rt->pixels) return NULL;
            }
            return rt;
        }
    }
    if (g_gpuRTCount >= UI_GPU_RT_MAX) return NULL;
    UIGpuRT* rt = &g_gpuRTs[g_gpuRTCount++];
    SDL_zero(*rt);
    SDL_strlcpy(rt->id, id, sizeof(rt->id));
    rt->w = w;
    rt->h = h;
    rt->pixels = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    return rt->pixels ? rt : NULL;
}

const uint32_t* UIGpuRT_Pixels(const UIGpuRT* rt) {
    return rt ? rt->pixels : NULL;
}

int UIGpuRT_Width(const UIGpuRT* rt) { return rt ? rt->w : 0; }
int UIGpuRT_Height(const UIGpuRT* rt) { return rt ? rt->h : 0; }

int UIGpuMesh_RasterToRT(UIGpuMeshPass* pass, UIGpuRT* rt,
                         const float* verts, int vertCount,
                         float farZ, const float frame[12]) {
    if (!pass || !rt || !rt->pixels) return 0;
    return UIGpuMesh_RasterScreenTris(pass, rt->pixels, rt->w, rt->h, verts, vertCount, farZ, frame);
}

int UIGpuMesh_RasterShadowDepth(UIGpuMeshPass* pass, int size,
                                const float* verts, int vertCount, float farZ) {
    if (!pass || !pass->ready || size < 16 || !verts || vertCount < 3) return 0;
    UIGpuRT* rt = UIGpuRT_Acquire("__shadow_depth_gpu", size, size);
    if (!rt || !UIGpuRT_Pixels(rt)) return 0;
    /* Disable post stack for the light-space depth raster; restore after. */
    UIGpuPostFx savedFx = g_postFx;
    g_postFx.enabled = 0;
    float frame[12] = {0};
    frame[3] = 1.f;
    int ok = UIGpuMesh_RasterScreenTris(pass, (uint32_t*)(uintptr_t)UIGpuRT_Pixels(rt),
                                    size, size, verts, vertCount, farZ > 0.f ? farZ : 1.f, frame);
    g_postFx = savedFx;
    if (!ok) return 0;
    /* Encode fragment depth into R and upload as the sampleable shadow map. */
    UIGpuGI_ShadowUploadFromPixels(UIGpuRT_Pixels(rt), size, size);
    UIGpuGI_ShadowUpload(pass);
    static int logged;
    if (!logged) {
        UI_INFO(UI_CAT_RENDER, "GPU shadow depth pass %dx%d verts=%d", size, size, vertCount);
        logged = 1;
    }
    return 1;
}

int UIGpuMesh_ReloadMaterialFrag(const char* fragSpvPath) {
    if (!fragSpvPath || !fragSpvPath[0] || !g_meshPass || !g_meshPass->ready) return 0;
    UIGpuMeshPass* p = g_meshPass;
    if (!p->materialPipeline || !p->gbufReady || !p->depthLinReady) return 0;
    SDL_GPUDevice* dev = (SDL_GPUDevice*)UIGpu_Device(p->gpu);
    if (!dev) return 0;
    char dxilPath[1024];
    const char* ext = SDL_strrchr(fragSpvPath, '.');
    if (UIGpuMesh_UsesDxil(dev) && ext && !SDL_strcasecmp(ext, ".spv")) {
        int len = snprintf(dxilPath, sizeof(dxilPath), "%.*s.dxil", (int)(ext - fragSpvPath), fragSpvPath);
        if (len < 0 || (size_t)len >= sizeof(dxilPath)) return 0;
        fragSpvPath = dxilPath;
    }
    SDL_GPUShader* frag = UIGpuMesh_LoadShader(dev, fragSpvPath, SDL_GPU_SHADERSTAGE_FRAGMENT, 5, 1);
    if (!frag) return 0;
    /* Rebuild graphics pipeline with the new fragment shader. */
    SDL_GPUGraphicsPipeline* oldPipe = p->pipeline;
    SDL_GPUShader* oldFrag = p->frag;
    p->frag = frag;
    /* Recreate via Ensure by cloning create path: release old pipeline after new succeeds. */
    SDL_GPUColorTargetDescription ctd[4];
    SDL_zero(ctd);
    ctd[0].format = p->colorFmt;
    ctd[1].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    ctd[2].format = SDL_GPU_TEXTUREFORMAT_R16_FLOAT;
    ctd[3].format = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    if (!SDL_GPUTextureSupportsFormat(dev, ctd[3].format, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
        ctd[3].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    }
    SDL_GPUVertexBufferDescription vbd;
    SDL_zero(vbd);
    vbd.slot = 0;
    vbd.pitch = sizeof(float) * UI_GPU_MATERIAL_VERTEX_FLOATS;
    vbd.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attrs[10];
    SDL_zero(attrs);
    attrs[0].location = 0; attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3; attrs[0].offset = 0;
    attrs[1].location = 1; attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3; attrs[1].offset = sizeof(float) * 3;
    attrs[2].location = 2; attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2; attrs[2].offset = sizeof(float) * 6;
    {
        const Uint32 offsets[] = { 8, 12, 16, 19, 22, 25, 27 };
        const SDL_GPUVertexElementFormat formats[] = {
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
            SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
        };
        for (Uint32 i = 0; i < 7; ++i) {
            attrs[i + 3].location = i + 3;
            attrs[i + 3].format = formats[i];
            attrs[i + 3].offset = offsets[i] * sizeof(float);
        }
    }
    SDL_GPUGraphicsPipelineCreateInfo pci;
    SDL_zero(pci);
    pci.vertex_shader = p->vert;
    pci.fragment_shader = p->frag;
    pci.vertex_input_state.vertex_buffer_descriptions = &vbd;
    pci.vertex_input_state.num_vertex_buffers = 1;
    pci.vertex_input_state.vertex_attributes = attrs;
    pci.vertex_input_state.num_vertex_attributes = 10;
    pci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    pci.multisample_state.sample_count = p->samples;
    pci.depth_stencil_state.enable_depth_test = true;
    pci.depth_stencil_state.enable_depth_write = true;
    pci.depth_stencil_state.compare_op = p->reverseDepth ? SDL_GPU_COMPAREOP_GREATER_OR_EQUAL
        : SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    pci.target_info.color_target_descriptions = ctd;
    pci.target_info.num_color_targets = 4;
    pci.target_info.has_depth_stencil_target = true;
    pci.target_info.depth_stencil_format = p->depthFmt;
    SDL_GPUGraphicsPipeline* pipe = SDL_CreateGPUGraphicsPipeline(dev, &pci);
    if (!pipe) {
        UI_WARN(UI_CAT_RENDER, "ReloadMaterialFrag pipeline failed: %s", SDL_GetError());
        SDL_ReleaseGPUShader(dev, frag);
        p->frag = oldFrag;
        return 0;
    }
    SDL_GPUGraphicsPipeline* alphaPipe = UIGpuMesh_CreateAlphaPipeline(dev, &pci, ctd);
    if (!alphaPipe) {
        SDL_ReleaseGPUGraphicsPipeline(dev, pipe);
        SDL_ReleaseGPUShader(dev, frag);
        p->frag = oldFrag;
        return 0;
    }
    if (p->opaqueDepth) {
        // A replacement fragment shader can discard or modify depth.
        SDL_ReleaseGPUGraphicsPipeline(dev, p->opaqueDepth);
        p->opaqueDepth = NULL;
    }
    p->pipeline = pipe;
    if (p->alphaPipeline) SDL_ReleaseGPUGraphicsPipeline(dev, p->alphaPipeline);
    p->alphaPipeline = alphaPipe;
    if (oldPipe) SDL_ReleaseGPUGraphicsPipeline(dev, oldPipe);
    if (oldFrag) SDL_ReleaseGPUShader(dev, oldFrag);
    UI_INFO(UI_CAT_RENDER, "Material frag hot-reload: %s", fragSpvPath);
    return 1;
}

void UIGpuMesh_Shutdown(void) {
    g_meshScope = 0;
    if (!g_meshPass) return;
    UIGpuMeshPass* p = g_meshPass;
    g_meshPass = NULL;
    SDL_GPUDevice* dev = p->gpu ? (SDL_GPUDevice*)UIGpu_Device(p->gpu) : NULL;
    if (dev) {
        if (p->opaqueDepth) SDL_ReleaseGPUGraphicsPipeline(dev, p->opaqueDepth);
        if (p->pipeline) SDL_ReleaseGPUGraphicsPipeline(dev, p->pipeline);
        if (p->alphaPipeline) SDL_ReleaseGPUGraphicsPipeline(dev, p->alphaPipeline);
        if (p->vert) SDL_ReleaseGPUShader(dev, p->vert);
        if (p->frag) SDL_ReleaseGPUShader(dev, p->frag);
        if (p->colorTex) SDL_ReleaseGPUTexture(dev, p->colorTex);
        if (p->depthTex) SDL_ReleaseGPUTexture(dev, p->depthTex);
        if (p->depthLinTex) SDL_ReleaseGPUTexture(dev, p->depthLinTex);
        if (p->depthLinMsaaTex) SDL_ReleaseGPUTexture(dev, p->depthLinMsaaTex);
        if (p->gbufNormalTex) SDL_ReleaseGPUTexture(dev, p->gbufNormalTex);
        if (p->gbufNormalMsaaTex) SDL_ReleaseGPUTexture(dev, p->gbufNormalMsaaTex);
        if (p->msaaTex) SDL_ReleaseGPUTexture(dev, p->msaaTex);
        if (p->motionTex) SDL_ReleaseGPUTexture(dev, p->motionTex);
        if (p->motionMsaaTex) SDL_ReleaseGPUTexture(dev, p->motionMsaaTex);
        if (p->fsrIntermediate) SDL_ReleaseGPUTexture(dev, p->fsrIntermediate);
        if (p->fsrOutput) SDL_ReleaseGPUTexture(dev, p->fsrOutput);
        if (p->postA) SDL_ReleaseGPUTexture(dev, p->postA);
        if (p->postB) SDL_ReleaseGPUTexture(dev, p->postB);
        if (p->bloomTex) SDL_ReleaseGPUTexture(dev, p->bloomTex);
        if (p->lightmapTex) SDL_ReleaseGPUTexture(dev, p->lightmapTex);
        if (p->voxelTex) SDL_ReleaseGPUTexture(dev, p->voxelTex);
        if (p->probeTex) SDL_ReleaseGPUTexture(dev, p->probeTex);
        if (p->decalTex) SDL_ReleaseGPUTexture(dev, p->decalTex);
        VsmRelease(dev, p->vsm);
        if (p->shadowTex) SDL_ReleaseGPUTexture(dev, p->shadowTex);
        if (p->fsrEasu) SDL_ReleaseGPUGraphicsPipeline(dev, p->fsrEasu);
        if (p->fsrRcas) SDL_ReleaseGPUGraphicsPipeline(dev, p->fsrRcas);
        if (p->sceneFxaa) SDL_ReleaseGPUGraphicsPipeline(dev, p->sceneFxaa);
        if (p->postFx) SDL_ReleaseGPUGraphicsPipeline(dev, p->postFx);
        if (p->bloomExtract) SDL_ReleaseGPUGraphicsPipeline(dev, p->bloomExtract);
        if (p->bloomBlur) SDL_ReleaseGPUGraphicsPipeline(dev, p->bloomBlur);
        if (p->bloomCombine) SDL_ReleaseGPUGraphicsPipeline(dev, p->bloomCombine);
        if (p->decalPipe) SDL_ReleaseGPUGraphicsPipeline(dev, p->decalPipe);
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
    for (int i = 0; i < g_gpuRTCount; ++i) {
        free(g_gpuRTs[i].pixels);
        SDL_zero(g_gpuRTs[i]);
    }
    g_gpuRTCount = 0;
    SDL_zero(g_postFx);
}
