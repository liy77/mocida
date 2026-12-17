#include "backend.hpp"
#include <cmath>
#include <cstdio>

using namespace mocida3d;
struct UINative3D {
    std::unique_ptr<Backend> driver;
    bool uploaded = false;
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

static bool validArea(uint32_t w, uint32_t h, size_t bytes) {
    return w && h && w <= 8192 && h <= 8192 &&
           uint64_t(w) * h <= 16777216 && size_t(w) * h * 4 <= bytes;
}

int UINative3D_Upload(UINative3D* scene, const UINative3DMesh* mesh) {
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
        scene->driver->upload(input);
        scene->uploaded = true;
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}

int UINative3D_Render(UINative3D* scene, const UINative3DCamera* camera,
                      uint32_t width, uint32_t height, const uint8_t clear[4],
                      uint8_t* rgba, size_t outputBytes) {
    lastError[0] = 0;
    if (!scene || !scene->driver || !scene->uploaded || !camera || !clear || !rgba ||
        !validArea(width, height, outputBytes)) return fail("Missing mesh or invalid target");
    const auto& c = *camera;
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
    Frame frame = {width, height, {}, {}};
    for (unsigned i = 0; i < 4; ++i) frame.clear[i] = clear[i] / 255.f;
    auto row = [&](int n, float x, float y, float z, float bias) {
        float* dest = frame.rows[n];
        dest[0] = x; dest[1] = y; dest[2] = z;
        dest[3] = bias - x * c.x - y * c.y - z * c.z;
    };
    row(0, cy * fx, 0, sy * fx, 0);
    row(1, sy * sp * fy, cp * fy, -cy * sp * fy, 0);
    row(2, sy * cp * q, -sp * q, -cy * cp * q, -c.nearZ * q);
    row(3, sy * cp, -sp, -cy * cp, 0);
    for (const auto& vector : frame.rows)
        for (float x : vector) if (!std::isfinite(x)) return fail("Non-finite camera");
    try {
        scene->driver->draw(frame, rgba);
        return 1;
    } catch (const std::exception& e) {
        scene->driver.reset();
        return fail(e.what());
    }
}
