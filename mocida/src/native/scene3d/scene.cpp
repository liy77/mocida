#include "backend.hpp"
#include <cmath>
#include <vector>
#include <cstdio>

using namespace mocida3d;
struct UINative3D {
    std::unique_ptr<Backend> driver;
    UINative3DBackend backend{};
    uint32_t mediaFrame = 0;
    float scale25D = 0;
    bool uploaded = false;
    uint32_t vertexCount = 0, indexCount = 0;
    bool window = false;
};

static_assert(sizeof(UINative3DVertex) == sizeof(float) * 8, "packed xyz/rgb/uv required");
static thread_local char lastError[384]{};
static int fail(const char* detail) {
    std::snprintf(lastError, sizeof lastError, "%s", detail);
    return 0;
}
const char* UINative3D_Error() { return lastError; }
const char* UINative3D_Adapter(const UINative3D* scene) {
    return scene && scene->driver ? scene->driver->adapter.c_str() : "";
}
void UINative3D_Destroy(UINative3D* scene) { delete scene; }

int UINative3D_SupportsSampleCount(const UINative3D* scene, uint32_t count) {
    return scene && scene->driver && (count == 1 || count == 2 || count == 4) &&
        scene->driver->supportsSampleCount(count);
}

int UINative3D_SetSampleCount(UINative3D* scene, uint32_t count) {
    lastError[0] = 0;
    if (!UINative3D_SupportsSampleCount(scene, count)) return fail("Unsupported MSAA sample count");
    try {
        scene->driver->setSampleCount(count);
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

UINative3D* UINative3D_Create(UINative3DBackend backend) {
    lastError[0] = 0;
    try {
        auto scene = std::make_unique<UINative3D>();
        scene->backend = backend;
        switch (backend) {
#ifdef MOCIDA_HAS_D3D12
        case UI_NATIVE_3D_D3D12: scene->driver = createD3D12(); break;
#endif
#ifdef MOCIDA_HAS_VULKAN
        case UI_NATIVE_3D_VULKAN: scene->driver = createVulkan(); break;
#endif
#ifdef MOCIDA_HAS_METAL
        case UI_NATIVE_3D_METAL: scene->driver = createMetal(); break;
#endif
        default: fail("Requested experimental backend not compiled in"); return nullptr;
        }
        return scene.release();
    } catch (const std::exception& e) {
        fail(e.what());
        return nullptr;
    }
}

UINative3D* UINative3D_CreateForWindow(UINative3DBackend backend, UINative3DWindowKind kind,
                                     void* nativeWindow) {
    lastError[0] = 0;
    if (!nativeWindow) { fail("Missing native window"); return nullptr; }
    try {
        std::unique_ptr<UINative3D> scene;
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
        if (backend == UI_NATIVE_3D_VULKAN) {
            scene = std::make_unique<UINative3D>();
            scene->driver = createVulkanForWindow(kind, nativeWindow);
        } else
#endif
        {
            scene.reset(UINative3D_Create(backend));
            if (!scene) return nullptr;
            scene->driver->attachWindow(kind, nativeWindow);
        }
        scene->backend = backend;
        scene->window = true;
        return scene.release();
    } catch (const std::exception& e) {
        fail(e.what());
        return nullptr;
    }
}

static bool validExtent(uint32_t w, uint32_t h) {
    return w && h && w <= 8192 && h <= 8192 && uint64_t(w) * h <= 16777216;
}

static bool validArea(uint32_t w, uint32_t h, size_t bytes) {
    return validExtent(w, h) && size_t(w) * h * 4 <= bytes;
}

int UINative3D_SetShaderPass(UINative3D* scene, const char* vertex, const char* fragment) {
    lastError[0] = 0;
    if (!scene || !scene->driver || scene->uploaded || (!vertex && !fragment))
        return fail("ShaderPass must precede the first mesh upload");
    for (const char *src : {vertex, fragment})
        if (src && (!*src || std::strlen(src) > 65536)) return fail("Invalid shader length");
    try {
        scene->driver->shaderPass(vertex, fragment);
        return 1;
    } catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetMaterialPasses(UINative3D* scene, uint32_t count,
                                  const UINative3DMaterialPass* passes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !scene->uploaded || count > 4096 || (count && !passes))
        return fail("Missing material pass data or uploaded scene");
    uint32_t end = 0;
    for (uint32_t i=0; i<count; ++i) {
        const auto& pass = passes[i];
        if (pass.first < end || pass.first % 3 || !pass.count || pass.count % 3 ||
            pass.first > scene->indexCount || pass.count > scene->indexCount - pass.first ||
            (!pass.vertex && !pass.fragment)) return fail("Invalid material pass range");
        end = pass.first + pass.count;
        for (const char *src : {pass.vertex, pass.fragment})
            if (src && (!*src || std::strlen(src)>65536)) return fail("Invalid material shader length");
    }
    try { scene->driver->materialPasses(count,passes); return 1; }
    catch (const std::exception& e) { return fail(e.what()); }
}

int UINative3D_SetPostChain(UINative3D* scene, uint32_t count, const float* params, const char* const* sources) {
    if (!scene || !scene->driver || !count || count>64 || !params || !sources) return fail("Invalid post chain");
    for(uint32_t i=0;i<count;i++) {
        if(sources[i] && (!*sources[i] || std::strlen(sources[i])>65536)) return fail("Invalid post fragment");
        for(uint32_t k=0;k<12;k++) if(!std::isfinite(params[i*12+k])) return fail("Non-finite post parameter");
    }
    try { scene->driver->postChain(count,params,sources);return 1; }
    catch(const std::exception& e){return fail(e.what());}
}

int UINative3D_SetEffects(UINative3D* scene, const float *data, const float *material,
                          uint32_t count, uint32_t opaque, const float *tree, uint32_t rows) {
    if (!material || !count || count>UI_NATIVE_3D_MAX_VERTICES) return fail("Invalid material stream");
    try {
        std::vector<float> mapped(count*12,0.f);
        for(uint32_t i=0;i<count;i++) std::memcpy(mapped.data()+12*i,material+4*i,4*sizeof(float));
        return UINative3D_SetMappedEffects(scene,data,mapped.data(),count,opaque,tree,rows);
    } catch(const std::exception& e){return fail(e.what());}
}

int UINative3D_SetMappedEffects(UINative3D* scene, const float *data, const float *material,
                          uint32_t count, uint32_t opaque, const float *tree, uint32_t rows) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !scene->uploaded || !data || !material ||
        count != scene->vertexCount || opaque > scene->indexCount || opaque % 3 ||
        !tree || !rows || rows>1049060 || data[3]<0 || data[3]>8) return fail("Invalid effects packet");
    for (unsigned i=0;i<120;++i)
        if (!std::isfinite(data[i])) return fail("Invalid effects parameter");
    for (unsigned i=0;i<12*count;++i)
        if (!(material[i]>=0 && material[i]<=1)) return fail("Invalid material coefficient");
    // A negative row count tag selects the orthographic depth map packet.
    // Four float4 rows describe the light transform + filter, followed by packed depth.
    const bool map = data[116]<0;
    if (map) {
        if (scene->backend!=UI_NATIVE_3D_D3D12) return fail("Shadow maps require D3D12");
        // The built-in PCF shader uses the first light only. Reject maps
        // paired with point/spot/directionless lights or an empty light list.
        if (data[3]<1 || std::floor(data[3])!=data[3] || data[19]!=0 || data[27]!=0 ||
            (std::abs(data[24])+std::abs(data[25])+std::abs(data[26]))<1e-6f)
            return fail("Shadow map requires the first directional light");
        const float size=-data[116];
        if (!(size==256 || size==512 || size==1024 || size==2048) ||
            rows<4+uint32_t(size*size)/4 || data[117]!=0)
            return fail("Invalid shadow map dimensions");
        for (unsigned i=0;i<16;++i) if(!std::isfinite(tree[i])) return fail("Invalid shadow map basis");
        if (tree[12]<0 || tree[12]>.02f || tree[13]<0 || tree[13]>3 || std::floor(tree[13])!=tree[13] || tree[14]<0 || tree[14]>1)
            return fail("Invalid shadow map parameters");
        // Optional city reflection proxies follow the packed depth samples.
        const uint32_t start=4+uint32_t(size*size)/4;
        if (tree[15]<0 || tree[15]>240 || tree[15]!=float(uint32_t(tree[15])) ||
            rows!=start+2*uint32_t(tree[15])) return fail("Invalid reflection count");
        for (uint32_t i=start;i<rows;i+=2) {
            const float* box=tree+4*i;
            for (unsigned j=0;j<8;++j)
                if(!std::isfinite(box[j])) return fail("Invalid reflection proxy");
            if(box[0]>box[4] || box[1]>box[5] || box[2]>box[6] ||
               (box[7]!=0 && box[7]!=1)) return fail("Invalid reflection bounds");
        }
    } else if (rows>196605 || (rows==1 && data[116]!=0) || (rows!=1 && (rows%3 || data[116]!=float(rows))) ||
        data[117]<0 || data[117]>255) return fail("Invalid shadow buffer");
    for (uint32_t i=0; !map && i+2<rows; i+=3) {
        float escape=tree[4*i+3];
        if (!(escape>=-1 && escape<0) && !(escape>=float(i+3) && escape<=float(rows) &&
            float(uint32_t(escape))==escape && uint32_t(escape)%3==0)) return fail("Invalid shadow tree");
    }
    try {
        scene->driver->effects(data,material,count,opaque,tree,rows);
        return 1;
    } catch (const std::exception& e) {return fail(e.what());}
}

static int uploadMesh(UINative3D* scene, const UINative3DMesh* mesh, bool update) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertexCount || mesh->vertexCount > UI_NATIVE_3D_MAX_VERTICES ||
        !mesh->indexCount || mesh->indexCount > UI_NATIVE_3D_MAX_INDICES || mesh->indexCount % 3)
        return fail("Invalid indexed triangle list");
    for (uint32_t i = 0; i < mesh->indexCount; ++i)
        if (mesh->indices[i] >= mesh->vertexCount) return fail("Index outside mesh");
    for (uint32_t i = 0; i < mesh->vertexCount; ++i) {
        const auto& v = mesh->vertices[i];
        for (float f : { v.x, v.y, v.z, v.r, v.g, v.b, v.u, v.v })
            if (!std::isfinite(f)) return fail("Non-finite vertex attribute");
    }
    UINative3DMesh input = *mesh;
    const uint8_t white[4] = {255, 255, 255, 255};
    if (!input.rgba) {
        if (input.texWidth || input.texHeight || input.texBytes)
            return fail("Missing albedo bytes");
        input.rgba = white;
        input.texWidth = input.texHeight = 1;
        input.texBytes = 4;
    }
    if (!validArea(input.texWidth, input.texHeight, input.texBytes))
        return fail("Invalid albedo dimensions or truncated data");
    try {
        if (update) {
            if (!scene->uploaded) return fail("Geometry update requires an uploaded mesh");
            scene->driver->updateGeometry(input);
        } else scene->driver->upload(input);
        scene->vertexCount = mesh->vertexCount;
        scene->indexCount = mesh->indexCount;
        scene->uploaded = true;
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh) {
    return uploadMesh(scene, mesh, false);
}

int UINative3D_UpdateGeometry(UINative3D* scene, const UINative3DMesh* mesh) {
    return uploadMesh(scene, mesh, true);
}

int UINative3D_Set25DScale(UINative3D* scene, float scale) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !std::isfinite(scale) || scale < 0)
        return fail("Invalid 2.5D scale");
    scene->scale25D = scale;
    return 1;
}

static bool project(float scale25D, const UINative3DCamera& c, uint32_t width, uint32_t height,
                    const uint8_t clear[4], Frame& frame) {
    if (!(c.verticalFov > 1 && c.verticalFov < 179 && c.nearZ > 0 &&
          c.farZ > c.nearZ && std::isfinite(c.farZ))) return fail("Invalid frustum");

    // Use the FPS camera sign conventions from UIScene3D_Render. Hand
    // homogeneous coordinates to the GPU so near clipping and textures remain
    // perspective-correct, including triangles crossing the near plane.
    constexpr float radians = 0.01745329252f;
    const float cy = std::cos(c.yaw * radians), sy = std::sin(c.yaw * radians);
    const float cp = std::cos(c.pitch * radians), sp = std::sin(c.pitch * radians);
    const float fy = 1.f / std::tan(0.5f * c.verticalFov * radians);
    const float fx = fy * float(height) / float(width);
    const float q = c.farZ / (c.farZ - c.nearZ);
    frame.width = width;
    frame.height = height;
    for (unsigned i = 0; i < 4; ++i) frame.clear[i] = clear[i] / 255.f;
    auto row = [&](int n, float x, float y, float z, float bias) {
        float* dest = frame.rows[n];
        dest[0] = x; dest[1] = y; dest[2] = z;
        dest[3] = bias - x * c.x - y * c.y - z * c.z;
    };
    if (scale25D > 0) {
        // UIScene3D_Render projects the rotated point as (x, y + 0.35*z).
        // A constant w keeps its apparent size independent of depth.
        const float sx = 2.f * scale25D / float(width);
        const float syScreen = 2.f * scale25D / float(height);
        const float zToY = 0.35f * cp - sp;
        const float depth = 0.5f / c.farZ;
        row(0, cy * sx, 0, sy * sx, 0);
        row(1, -sy * zToY * syScreen, (cp + 0.35f * sp) * syScreen, cy * zToY * syScreen, 0);
        row(2, sy * cp * depth, -sp * depth, -cy * cp * depth, 0.5f);
        row(3, 0, 0, 0, 1);
    } else {
        row(0, cy * fx, 0, sy * fx, 0);
        row(1, sy * sp * fy, cp * fy, -cy * sp * fy, 0);
        row(2, sy * cp * q, -sp * q, -cy * cp * q, -c.nearZ * q);
        row(3, sy * cp, -sp, -cy * cp, 0);
    }
    for (const auto& vector : frame.rows)
        for (float x : vector) if (!std::isfinite(x)) return fail("Non-finite camera");
    return true;
}

void UINative3D_SetMediaFrame(UINative3D* scene, uint32_t frame) {
    if (scene) scene->mediaFrame=frame;
}

int UINative3D_Render(UINative3D* scene, const UINative3DCamera* camera,
                      uint32_t width, uint32_t height, const uint8_t clear[4],
                      uint8_t* rgba, size_t outputBytes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || scene->window || !scene->uploaded || !camera || !clear || !rgba ||
        !validArea(width, height, outputBytes)) return fail("Missing mesh or invalid offscreen target");
    Frame frame{};
    frame.mediaFrame=scene->mediaFrame;
    if (!project(scene->scale25D, *camera, width, height, clear, frame)) return 0;
    try {
        scene->driver->draw(frame, rgba);
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

UINative3DPresentResult UINative3D_Present(UINative3D* scene, const UINative3DCamera* camera,
                                         uint32_t width, uint32_t height, const uint8_t clear[4]) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !scene->window || !scene->uploaded || !camera || !clear) {
        fail("Missing mesh or invalid window target");
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
    if (!width || !height) return UI_NATIVE_3D_PRESENT_SKIPPED;
    if (!validExtent(width, height)) {
        fail("Invalid window extent");
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
    Frame frame{};
    frame.mediaFrame=scene->mediaFrame;
    if (!project(scene->scale25D, *camera, width, height, clear, frame)) return UI_NATIVE_3D_PRESENT_ERROR;
    try {
        return scene->driver->present(frame) ? UI_NATIVE_3D_PRESENT_SUBMITTED : UI_NATIVE_3D_PRESENT_SKIPPED;
    } catch (const std::exception& e) {
        scene->driver.reset();
        fail(e.what());
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
}
