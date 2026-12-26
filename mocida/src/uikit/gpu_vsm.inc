/* SDL GPU adapter. Page selection, addresses and sampling are shared with
   NeverSent. Scene3D clips its main vertex stream on the CPU, so the sun
   needs a separate stream that also contains off-camera casters. */
#include "mocida_vsm.h"

typedef struct {
    Uint32 first, count;
    float bounds[6];
} VsmDraw;

typedef struct UIGpuVsm {
    int tile;
    SDL_GPUGraphicsPipeline* pipeline;
    SDL_GPUTexture *sunMap, *sunZ;
    SDL_GPUBuffer* vertices;
    SDL_GPUTransferBuffer* upload;
    Uint32 capacity;
    VsmDraw* draws;
    int drawCapacity;
} UIGpuVsm;

static void VsmRelease(SDL_GPUDevice* dev, UIGpuVsm* v) {
    if (!v) return;
    if (v->pipeline) SDL_ReleaseGPUGraphicsPipeline(dev, v->pipeline);
    if (v->sunMap) SDL_ReleaseGPUTexture(dev, v->sunMap);
    if (v->sunZ) SDL_ReleaseGPUTexture(dev, v->sunZ);
    if (v->vertices) SDL_ReleaseGPUBuffer(dev, v->vertices);
    if (v->upload) SDL_ReleaseGPUTransferBuffer(dev, v->upload);
    free(v->draws);
    free(v);
}

static UIGpuVsm* VsmCreate(SDL_GPUDevice* dev, SDL_GPUTextureFormat depthFmt) {
    const char* mode = SDL_getenv("MOCIDA_VSM");
    if (!mode || (strcmp(mode, "1") && strcmp(mode, "2"))) return NULL;
    UIGpuVsm* v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->tile = mode[0] == '2' ? 768 : 512;
    const char* path = UIGpuMesh_FindShader(dev, "sun_vsm.vert.spv");
    SDL_GPUShader* vs = path ? UIGpuMesh_LoadShader(dev, path, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1) : NULL;
    path = UIGpuMesh_FindShader(dev, "sun_vsm.frag.spv");
    SDL_GPUShader* fs = path ? UIGpuMesh_LoadShader(dev, path, SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0) : NULL;
    if (vs && fs) {
        SDL_GPUVertexBufferDescription vb = { .pitch = 3 * sizeof(float) };
        SDL_GPUVertexAttribute attr = { .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3 };
        SDL_GPUColorTargetDescription color = { .format = SDL_GPU_TEXTUREFORMAT_R16_FLOAT };
        SDL_GPUGraphicsPipelineCreateInfo info = {
            .vertex_shader = vs, .fragment_shader = fs,
            .vertex_input_state = { .vertex_buffer_descriptions = &vb, .num_vertex_buffers = 1,
                .vertex_attributes = &attr, .num_vertex_attributes = 1 },
            .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
            .rasterizer_state = { .enable_depth_clip = true },
            .depth_stencil_state = { .enable_depth_test = true, .enable_depth_write = true,
                .compare_op = SDL_GPU_COMPAREOP_LESS },
            .target_info = { .color_target_descriptions = &color, .num_color_targets = 1,
                .has_depth_stencil_target = true, .depth_stencil_format = depthFmt }
        };
        v->pipeline = SDL_CreateGPUGraphicsPipeline(dev, &info);
    }
    if (vs) SDL_ReleaseGPUShader(dev, vs);
    if (fs) SDL_ReleaseGPUShader(dev, fs);
    if (v->pipeline) {
        const Uint32 edge = (Uint32)(5 * v->tile);
        SDL_GPUTextureCreateInfo tex = { .type = SDL_GPU_TEXTURETYPE_2D,
            .format = SDL_GPU_TEXTUREFORMAT_R16_FLOAT, .width = edge, .height = edge,
            .layer_count_or_depth = 1, .num_levels = 1, .sample_count = SDL_GPU_SAMPLECOUNT_1,
            .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER };
        v->sunMap = SDL_CreateGPUTexture(dev, &tex);
        tex.format = depthFmt;
        tex.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        v->sunZ = SDL_CreateGPUTexture(dev, &tex);
        if (v->sunMap && v->sunZ) {
            UI_INFO(UI_CAT_RENDER, "Dynamic shadows: %u, VSM tile %d", edge, v->tile);
            return v;
        }
    }
    UI_WARN(UI_CAT_RENDER, "VSM unavailable, using baked shadows: %s", SDL_GetError());
    VsmRelease(dev, v);
    return NULL;
}

bool UIGpuMesh_VsmEnabled(const UIGpuMeshPass* pass) {
    return pass && pass->vsm;
}

static float VsmSmooth(float t) {
    t = fminf(1.f, fmaxf(0.f,t));
    return t*t*(3.f-2.f*t);
}

/* The toolkit uses the game's sun without map-specific room overrides. */
static void PlanSceneSun(VsmFrame* plan, const float* frame, const float* projection, int tile, int height) {
    const float y = frame[1], hour = frame[6] - 1.f;
    const float day = VsmSmooth((hour-5.5f)/2.5f)*(1.f-VsmSmooth((hour-17.5f)/2.5f));
    const float sx = .48f+day*(-.96f*cosf((hour-6.f)*.2617994f)-.58f), sz = -.36f-.25f*day;
    const bool indoor = frame[4] < .5f;
    const float width = indoor ? 1664.f : 2960.f;
    const float ceiling = indoor ? floorf(y/30.f)*30.f-70.f : y-1450.f;
    VsmPlan(plan, frame, projection, tile, height, sx, sz, width, ceiling, indoor ? 750.f : 2500.f);
}

static int VsmCasterCount(const UIMesh3D* m) {
    if (!m->visible || !m->castsShadow || !m->positions || m->vertexCount < 3) return 0;
    int count = m->indices ? m->indexCount : m->vertexCount;
    return count > 0 ? (count / 3) * 3 : 0;
}

static bool VsmUpload(SDL_GPUDevice* dev, SDL_GPUCommandBuffer* cmd, UIGpuVsm* v,
                      const UIGpuShadowScene* scene, int* drawCount) {
    *drawCount = 0;
    uint64_t bytes = 0;
    for (int i = 0; i < scene->count; ++i) {
        bytes += (uint64_t)VsmCasterCount(scene->meshAt(scene->source, i)) * 3 * sizeof(float);
    }
    if (!bytes) return true;
    if (bytes > UINT32_MAX) return false;
    if (scene->count > v->drawCapacity) {
        VsmDraw* draws = realloc(v->draws, (size_t)scene->count * sizeof(*draws));
        if (!draws) return false;
        v->draws = draws;
        v->drawCapacity = scene->count;
    }
    if (bytes > v->capacity) {
        if (v->vertices) SDL_ReleaseGPUBuffer(dev, v->vertices);
        if (v->upload) SDL_ReleaseGPUTransferBuffer(dev, v->upload);
        SDL_GPUBufferCreateInfo vb = { .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = (Uint32)bytes };
        SDL_GPUTransferBufferCreateInfo tb = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = vb.size };
        v->vertices = SDL_CreateGPUBuffer(dev, &vb);
        v->upload = SDL_CreateGPUTransferBuffer(dev, &tb);
        if (!v->vertices || !v->upload) return false;
        v->capacity = vb.size;
    }
    float* dst = SDL_MapGPUTransferBuffer(dev, v->upload, true);
    if (!dst) return false;
    Uint32 n = 0;
    for (int i = 0; i < scene->count; ++i) {
        const UIMesh3D* m = scene->meshAt(scene->source, i);
        const int count = VsmCasterCount(m);
        if (!count) continue;
        VsmDraw* draw = &v->draws[*drawCount];
        draw->first = n;
        float* b = draw->bounds;
        for (int j = 0; j < count; j += 3) {
            uint32_t idx[3] = { (Uint32)j, (Uint32)j + 1, (Uint32)j + 2 };
            if (m->indices) memcpy(idx, m->indices + j, sizeof(idx));
            const Uint32 limit = (Uint32)m->vertexCount;
            if (idx[0] >= limit || idx[1] >= limit || idx[2] >= limit) continue;
            for (int k = 0; k < 3; ++k) {
                MeshPoseWorld(&scene->poses[i], idx[k], dst, dst+1, dst+2);
                for (int axis = 0; axis < 3; ++axis) {
                    if (n == draw->first || dst[axis] < b[axis]) b[axis] = dst[axis];
                    if (n == draw->first || dst[axis] > b[axis+3]) b[axis+3] = dst[axis];
                }
                dst += 3;
                ++n;
            }
        }
        draw->count = n - draw->first;
        if (draw->count) ++*drawCount;
    }
    SDL_UnmapGPUTransferBuffer(dev, v->upload);
    if (!n) return true;
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    if (!copy) return false;
    SDL_GPUTransferBufferLocation src = { .transfer_buffer = v->upload };
    SDL_GPUBufferRegion dest = { .buffer = v->vertices, .size = n * 3u * (Uint32)sizeof(float) };
    SDL_UploadToGPUBuffer(copy, &src, &dest, true);
    SDL_EndGPUCopyPass(copy);
    return true;
}

static bool VsmRender(SDL_GPUDevice* dev, SDL_GPUCommandBuffer* cmd, UIGpuVsm* v,
                      const UIGpuShadowScene* scene, const float* frame, int height, VsmUniforms* gpu) {
    int count;
    if (!VsmUpload(dev, cmd, v, scene, &count)) return false;
    SDL_GPUColorTargetInfo color = { .texture = v->sunMap, .clear_color = {1.f, 0.f, 0.f, 1.f},
        .load_op = SDL_GPU_LOADOP_CLEAR, .store_op = SDL_GPU_STOREOP_STORE };
    SDL_GPUDepthStencilTargetInfo z = { .texture = v->sunZ, .clear_depth = 1.f,
        .load_op = SDL_GPU_LOADOP_CLEAR, .store_op = SDL_GPU_STOREOP_DONT_CARE,
        .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE, .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE };
    SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cmd, &color, 1, &z);
    if (!rp) return false;
    VsmFrame plan;
    PlanSceneSun(&plan, frame, scene->projection, v->tile, height);
    *gpu = plan.gpu;
    if (count) {
        SDL_BindGPUGraphicsPipeline(rp, v->pipeline);
        const SDL_GPUBufferBinding vb = { .buffer = v->vertices };
        SDL_BindGPUVertexBuffers(rp, 0, &vb, 1);
        for (int pageIndex = 0; pageIndex < plan.count; ++pageIndex) {
            const VsmPage* page = &plan.pages[pageIndex];
            SDL_GPUViewport viewport = { (float)page->left, (float)page->top,
                (float)page->size, (float)page->size, 0.f, 1.f };
            SDL_Rect clip = { page->left, page->top, page->size, page->size };
            SDL_SetGPUViewport(rp, &viewport);
            SDL_SetGPUScissor(rp, &clip);
            const float params[8] = { page->x, page->z, gpu->light[2], gpu->light[3],
                page->span, gpu->volume[1], gpu->volume[2], gpu->volume[3] };
            SDL_PushGPUVertexUniformData(cmd, 0, params, sizeof(params));
            for (int i = 0; i < count; ++i) {
                if (pageIndex && !VsmOverlap(&plan, page, v->draws[i].bounds)) continue;
                const Uint32 first = v->draws[i].first;
                Uint32 n = v->draws[i].count;
                while (i+1 < count && (!pageIndex || VsmOverlap(&plan, page, v->draws[i+1].bounds))) {
                    n += v->draws[++i].count;
                }
                SDL_DrawGPUPrimitives(rp, n, 1, first, 0);
            }
        }
    }
    SDL_EndGPURenderPass(rp);
    return true;
}
