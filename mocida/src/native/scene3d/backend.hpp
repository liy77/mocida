#pragma once
#include <uikit/native_scene3d.h>
#include <cstring>
#include <memory>
#include <vector>
#include <stdexcept>
#include <string>

namespace mocida3d {
struct Frame {
    uint32_t width, height;
    uint32_t mediaFrame=0;
    float clear[4];
    float rows[4][4];
};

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
            last.mediaFrame == frame.mediaFrame && last.width == frame.width && last.height == frame.height &&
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

struct UploadSpan { uint32_t first, count; };
using Changes = std::vector<UploadSpan>;

struct Backend {
    float reflectionPlane[4]{};
    virtual void atmosphere(const float*,const float*) {}
    std::string adapter;
    virtual ~Backend() = default;
    virtual void postChain(uint32_t,const float*,const char* const*) {
        throw std::runtime_error("Post-processing requires D3D12");
    }
    virtual void updateRanges(const UINative3DMesh&,const Changes&) {
        throw std::runtime_error("Incremental triangle lists require D3D12");
    }
    virtual void gpuShadow(const float*,uint32_t) {
        throw std::runtime_error("Device shadow maps require D3D12");
    }
    virtual void effects(const float*,const float*,uint32_t,uint32_t,const float*,uint32_t,const Changes*,const Changes*,bool) {
        throw std::runtime_error("Scene effects require D3D12");
    }
    virtual void indexedPose(uint32_t,uint32_t,const uint32_t*,uint32_t) {
        throw std::runtime_error("Indexed poses require D3D12");
    }
    virtual void rigidRanges(const UINative3DRigidRange*,uint32_t) {
        throw std::runtime_error("Rigid triangle lists require D3D12");
    }
    virtual void opaqueOrder(const uint32_t*,uint32_t) {
        throw std::runtime_error("Ordered triangle lists require D3D12");
    }
    virtual void materialPasses(uint32_t,const UINative3DMaterialPass*) {
        throw std::runtime_error("Per-material shaders require D3D12");
    }
    virtual void shaderPass(const char*, const char*) {
        throw std::runtime_error("Custom graphics stages unavailable on this driver");
    }
    virtual bool updateTexture(const UINative3DMesh&,const uint32_t*,uint32_t){return false;}
    virtual void updateGeometry(const UINative3DMesh& mesh) { upload(mesh); }
    virtual void upload(const UINative3DMesh&) = 0;
    virtual void draw(const Frame&, uint8_t*) = 0;
    virtual void attachWindow(UINative3DWindowKind, void*) {
        throw std::runtime_error("Window presentation unsupported by the requested backend");
    }
    virtual bool present(const Frame&) {
        throw std::runtime_error("Window presentation unsupported by the requested backend");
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
