#pragma once
#include <uikit/native_scene3d.h>
#include <vector>

namespace mocida3d_test {
constexpr uint8_t sky[] = {16, 25, 41, 255};
constexpr UINative3DCamera cubeEye{150, -80, -70, -31, -28, 54, 1, 2000};
constexpr uint8_t cubeAlbedo[] = {255,255,255,255, 180,195,210,255, 225,215,205,255, 255,225,230,255};

struct Mesh {
    std::vector<UINative3DVertex> vertices;
    std::vector<uint32_t> indices;

    void quad(const float (&xyz)[12], float r, float g, float b) {
        uint32_t first = uint32_t(vertices.size());
        for (unsigned i = 0; i < 4; ++i) {
            vertices.push_back({xyz[3*i], xyz[3*i+1], xyz[3*i+2], r, g, b,
                                float(i == 1 || i == 2), float(i < 2)});
        }
        for (unsigned i : {0, 1, 2, 0, 2, 3}) indices.push_back(first + i);
    }

    UINative3DMesh view() const {
        return {vertices.data(), uint32_t(vertices.size()),
                indices.data(), uint32_t(indices.size()), nullptr, 0, 0, 0};
    }
    UINative3DMesh texturedView() const {
        auto mesh = view();
        mesh.rgba = cubeAlbedo;
        mesh.texWidth = mesh.texHeight = 2;
        mesh.texBytes = sizeof cubeAlbedo;
        return mesh;
    }
};

inline Mesh cubeFixture() {
    Mesh cube;
    cube.quad({-260,120,-120, 260,120,-120, 260,120,-520, -260,120,-520}, .42f,.52f,.66f);
    cube.quad({-45,120,-275, 45,120,-275, 45,10,-275, -45,10,-275}, .22f,.73f,.91f);
    cube.quad({-45,120,-365, 45,120,-365, 45,10,-365, -45,10,-365}, .13f,.44f,.62f);
    cube.quad({-45,120,-275, -45,120,-365, -45,10,-365, -45,10,-275}, .18f,.54f,.74f);
    cube.quad({45,120,-275, 45,120,-365, 45,10,-365, 45,10,-275}, .16f,.44f,.58f);
    cube.quad({-45,10,-275, 45,10,-275, 45,10,-365, -45,10,-365}, .54f,.94f,.98f);
    cube.quad({-45,120,-275, 45,120,-275, 45,120,-365, -45,120,-365}, .12f,.32f,.45f);
    return cube;
}
} // namespace mocida3d_test
