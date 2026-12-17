#include "backend.hpp"
#include "triangle_sort.hpp"
#include <algorithm>
#include <cmath>
#include <vector>
#include <cstdio>

using namespace mocida3d;
struct UINative3D {
    std::unique_ptr<Backend> driver;
    float scale25D = 0;
    bool uploaded = false;
    bool window = false;
    bool triangleSort = false;
    std::vector<UINative3DDraw> draws, ordered;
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

static int upload(UINative3D* scene, const UINative3DMesh* mesh,
                  const UINative3DDraw* draws, uint32_t drawCount) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !mesh || !mesh->vertices || !mesh->indices ||
        !mesh->vertexCount || mesh->vertexCount > UI_NATIVE_3D_MAX_VERTICES ||
        !mesh->indexCount || mesh->indexCount > UI_NATIVE_3D_MAX_INDICES || mesh->indexCount % 3)
        return fail("Invalid indexed triangle list");
    if (drawCount && (!draws || drawCount > 4096 || !scene->driver->supportsMaterials()))
        return fail("Invalid or unsupported native material draw ranges");
    uint32_t nextIndex = 0;
    for (uint32_t i = 0; i < drawCount; ++i) {
        const auto& d = draws[i];
        if (d.firstIndex != nextIndex || !d.indexCount || d.indexCount % 3 ||
            d.indexCount > mesh->indexCount - nextIndex || d.alphaMode > UI_NATIVE_3D_ALPHA_BLEND ||
            d.billboard > UI_NATIVE_3D_BILLBOARD_Y_AXIS || (d.flags & ~127u) ||
            !(d.opacity >= 0 && d.opacity <= 1 && d.alphaCutoff >= 0 && d.alphaCutoff <= 1))
            return fail("Invalid native material draw range or alpha settings");
        if ((d.flags & UI_NATIVE_3D_MATERIAL_PBR) &&
            (!scene->driver->supportsPbr() || d.billboard ||
             !(d.metallic >= 0 && d.metallic <= 1 && d.roughness >= 0 && d.roughness <= 1)))
            return fail("Unsupported native PBR mesh or invalid metallic and roughness factors");
        if ((d.flags & 60u) && (!(d.flags & UI_NATIVE_3D_MATERIAL_PBR) || !mesh->rgba ||
                              !mesh->texHeight || mesh->texHeight % 5))
            return fail("Native PBR maps need a five-plane material atlas");
        if ((d.flags & UI_NATIVE_3D_MAP_NORMAL) && !(d.normalScale >= 0 && d.normalScale <= 16))
            return fail("Invalid native PBR normal scale");
        if ((d.flags & UI_NATIVE_3D_MAP_OCCLUSION) && !(d.occlusionStrength >= 0 && d.occlusionStrength <= 1))
            return fail("Invalid native PBR occlusion strength");
        if (d.flags & UI_NATIVE_3D_REPEAT_UV) {
            const uint32_t x = d.atlasOrigin & 65535u, y = d.atlasOrigin >> 16;
            const uint32_t w = d.atlasExtent & 65535u, h = d.atlasExtent >> 16;
            const auto regionHeight = (d.flags & 60u) ? mesh->texHeight / 5 : mesh->texHeight;
            // Leave both periodic gutters addressable.
            if (!mesh->rgba || !x || !y || !w || !h ||
                x + w >= mesh->texWidth || y + h >= regionHeight)
                return fail("Invalid native repeat texture tile");
        }
        for (float center : d.center)
            if (!std::isfinite(center) || std::abs(center) > 1e10f)
                return fail("Invalid native material sort anchor");
        nextIndex += d.indexCount;
    }
    if (drawCount && nextIndex != mesh->indexCount) return fail("Incomplete material draw ranges");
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
        std::vector<UINative3DDraw> authored, expanded;
        if (drawCount) authored.assign(draws, draws + drawCount);
        if (scene->triangleSort) {
            if (const char* error = prepareTransparentTriangles(input, authored, expanded))
                return fail(error);
        }
        scene->draws = scene->triangleSort ? std::move(expanded) : std::move(authored);
        scene->ordered.reserve(scene->draws.size());
        scene->driver->upload(input);
        scene->uploaded = true;
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh) {
    return upload(scene, mesh, nullptr, 0);
}

int UINative3D_UploadMaterials(UINative3D* scene, const UINative3DMesh* mesh,
                              const UINative3DDraw* draws, uint32_t drawCount) {
    if (!drawCount) return fail("Missing native material draw ranges");
    return upload(scene, mesh, draws, drawCount);
}

int UINative3D_SetPixelExpression(UINative3D* scene, const char* expression, size_t bytes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || (bytes && !expression) || bytes > 1024)
        return fail("Invalid native pixel expression");
    try {
        scene->driver->setPixelExpression(expression, bytes);
        return 1;
    } catch (const std::exception& e) {
        return fail(e.what());
    }
}

int UINative3D_SetShaderProgram(UINative3D* scene, uint32_t stage,
                               const char* source, size_t bytes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || stage > UI_NATIVE_3D_SHADER_PIXEL ||
        (bytes && !source) || bytes > 16 * 1024)
        return fail("Invalid native shader program");
    try {
        scene->driver->setShaderProgram(stage, source, bytes);
        return 1;
    } catch (const std::exception& e) {
        return fail(e.what());
    }
}

int UINative3D_SetTriangleSort(UINative3D* scene, int enabled) {
    lastError[0] = 0;
    if (!scene || !scene->driver || (enabled != 0 && enabled != 1))
        return fail("Invalid native triangle sorting setting");
    if (scene->uploaded && scene->triangleSort != (enabled != 0))
        return fail("Configure native triangle sorting before uploading a mesh");
    scene->triangleSort = enabled != 0;
    return 1;
}

static void sortDraws(UINative3D& scene, Frame& frame) {
    if (scene.draws.empty()) return;
    auto& ordered = scene.ordered;
    ordered.assign(scene.draws.begin(), scene.draws.end());
    const auto rank = [&](const UINative3DDraw& draw) {
        return double(frame.rows[2][0]) * draw.center[0] +
               double(frame.rows[2][1]) * draw.center[1] +
               double(frame.rows[2][2]) * draw.center[2];
    };
    std::stable_sort(ordered.begin(), ordered.end(), [&](const auto& x, const auto& y) {
        const bool xBlend = x.alphaMode == UI_NATIVE_3D_ALPHA_BLEND;
        const bool yBlend = y.alphaMode == UI_NATIVE_3D_ALPHA_BLEND;
        if (xBlend != yBlend) return !xBlend;
        return xBlend && rank(x) > rank(y);
    });
    frame.draws = ordered.data();
    frame.drawCount = static_cast<uint32_t>(ordered.size());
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
    frame.eye[0] = c.x;
    frame.eye[1] = c.y;
    frame.eye[2] = c.z;
    frame.width = width;
    frame.height = height;
    for (unsigned i = 0; i < 4; ++i) frame.clear[i] = clear[i] / 255.f;
    auto row = [&](int n, float x, float y, float z, float bias) {
        float* dest = frame.rows[n];
        dest[0] = x; dest[1] = y; dest[2] = z;
        dest[3] = bias - x * c.x - y * c.y - z * c.z;
    };
    frame.spriteScale[0] = fx;
    frame.spriteScale[1] = fy;
    if (scale25D > 0) {
        // UIScene3D_Render projects the rotated point as (x, y + 0.35*z).
        // A constant w keeps its apparent size independent of depth.
        const float sx = 2.f * scale25D / float(width);
        const float syScreen = 2.f * scale25D / float(height);
        frame.spriteScale[0] = sx;
        frame.spriteScale[1] = syScreen;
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

int UINative3D_Render(UINative3D* scene, const UINative3DCamera* camera,
                      uint32_t width, uint32_t height, const uint8_t clear[4],
                      uint8_t* rgba, size_t outputBytes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || scene->window || !scene->uploaded || !camera || !clear || !rgba ||
        !validArea(width, height, outputBytes)) return fail("Missing mesh or invalid offscreen target");
    Frame frame{};
    if (!project(scene->scale25D, *camera, width, height, clear, frame)) return 0;
    try {
        sortDraws(*scene, frame);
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
    if (!project(scene->scale25D, *camera, width, height, clear, frame)) return UI_NATIVE_3D_PRESENT_ERROR;
    try {
        sortDraws(*scene, frame);
        return scene->driver->present(frame) ? UI_NATIVE_3D_PRESENT_SUBMITTED : UI_NATIVE_3D_PRESENT_SKIPPED;
    } catch (const std::exception& e) {
        scene->driver.reset();
        fail(e.what());
        return UI_NATIVE_3D_PRESENT_ERROR;
    }
}
