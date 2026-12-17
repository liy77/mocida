#pragma once
#include <uikit/native_scene3d.h>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

namespace mocida3d {
struct Frame {
    uint32_t width, height;
    float clear[4];
    float rows[4][4];
    const UINative3DDraw* draws = nullptr;
    uint32_t drawCount = 0;
    float spriteScale[2]{}, eye[3]{};
};

struct DrawUniforms {
    float rows[4][4], controls[4], anchor[4], scale[4], material[4];
};
static_assert(sizeof(DrawUniforms) == 32 * sizeof(float), "packed shader controls required");

inline DrawUniforms makeDrawUniforms(const Frame& frame, const UINative3DDraw* draw) {
    DrawUniforms value{};
    std::memcpy(value.rows, frame.rows, sizeof value.rows);
    value.controls[0] = 1;
    if (draw) {
        value.controls[0] = draw->opacity;
        value.controls[1] = draw->alphaCutoff;
        value.controls[2] = float(draw->alphaMode);
        value.controls[3] = float(draw->flags & UI_NATIVE_3D_IGNORE_TEXTURE_ALPHA);
        std::memcpy(value.anchor, draw->center, sizeof draw->center);
        value.anchor[3] = float(draw->billboard);
        value.scale[0] = frame.spriteScale[0];
        value.scale[1] = frame.spriteScale[1];
        if (draw->flags & UI_NATIVE_3D_MATERIAL_PBR) {
            // PBR is a fixed world mesh; its anchor xyz carries eye position.
            std::memcpy(value.anchor, frame.eye, sizeof frame.eye);
            value.scale[2] = draw->metallic;
            value.scale[3] = 1.f + draw->roughness;
            value.scale[0] = 0.2f;
            value.scale[1] = float((draw->flags & 60u) >> 2);
            value.material[0] = draw->normalScale;
            value.material[1] = draw->occlusionStrength;
        }
        if (draw->flags & UI_NATIVE_3D_REPEAT_UV) {
            std::memcpy(&value.material[2], &draw->atlasOrigin, sizeof(uint32_t));
            std::memcpy(&value.material[3], &draw->atlasExtent, sizeof(uint32_t));
        }
    }
    return value;
}

// Last completed synchronous readback. Compare actual values, never caller
// pointers. The uploaded GPU mesh/atlas generation advances on every upload.
class ReadbackReuse {
    Frame last{};
    uint64_t generation = 0, renderedGeneration = 0;
    uint32_t lastSamples = 0;
public:
    void invalidate() { lastSamples = 0; }
    void uploaded() { ++generation; invalidate(); }
    bool matches(const Frame& frame, uint32_t samples) const {
        return lastSamples == samples && generation == renderedGeneration &&
            last.width == frame.width && last.height == frame.height &&
            !std::memcmp(last.clear, frame.clear, sizeof last.clear) &&
            !std::memcmp(last.rows, frame.rows, sizeof last.rows);
    }
    void remember(const Frame& frame, uint32_t samples) {
        last = frame;
        renderedGeneration = generation;
        lastSamples = samples;
    }
};

// Only call with a validated sample count in {1, 2, 4}.
constexpr unsigned sampleSlot(uint32_t count) { return count >> 1; }

struct Backend {
    std::string adapter;
    virtual ~Backend() = default;
    virtual void upload(const UINative3DMesh&) = 0;
    virtual void draw(const Frame&, uint8_t*) = 0;
    virtual void attachWindow(UINative3DWindowKind, void*) {
        throw std::runtime_error("Window presentation unsupported by the requested backend");
    }
    virtual bool present(const Frame&) {
        throw std::runtime_error("Window presentation unsupported by the requested backend");
    }
    virtual bool supportsMaterials() const { return false; }
    virtual bool supportsPbr() const { return false; }
    virtual void setShaderProgram(uint32_t, const char*, size_t bytes) {
        if (bytes) throw std::runtime_error("Custom shader programs require Direct3D 12");
    }
    virtual void setPixelExpression(const char*, size_t bytes) {
        if (bytes) throw std::runtime_error("Custom pixel expressions require Direct3D 12");
    }
    virtual bool supportsSampleCount(uint32_t count) const { return count == 1; }
    virtual void setSampleCount(uint32_t) {}
};

std::unique_ptr<Backend> createD3D12();
std::unique_ptr<Backend> createVulkan();
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
std::unique_ptr<Backend> createVulkanForWindow(UINative3DWindowKind, void*);
#endif
std::unique_ptr<Backend> createMetal();
} // namespace mocida3d
