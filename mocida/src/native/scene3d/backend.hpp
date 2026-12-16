#pragma once
#include <uikit/native_scene3d.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace mocida3d {
struct Frame {
    uint32_t width, height;
    float clear[4];
    float rows[4][4];
};

struct Backend {
    std::string adapter;
    virtual ~Backend() = default;
    virtual void upload(const UINative3DMesh&) = 0;
    virtual void draw(const Frame&, uint8_t*) = 0;
};

std::unique_ptr<Backend> createD3D12();
std::unique_ptr<Backend> createVulkan();
} // namespace mocida3d
