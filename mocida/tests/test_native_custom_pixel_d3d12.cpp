#include "native_scene3d_fixture.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {
using Pixel = std::array<uint8_t, 4>;
constexpr auto W = 64u;
constexpr auto H = 64u;
constexpr uint8_t clear[] = {0, 0, 0, 255};
constexpr UINative3DCamera eye{0, 0, 0, 0, 0, 60, 0.5f, 50};

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s: %s\n", message, UINative3D_Error());
        std::exit(1);
    }
}

Pixel center(UINative3D* scene) {
    std::array<uint8_t, W * H * 4> bytes{};
    require(UINative3D_Render(scene, &eye, W, H, clear, bytes.data(), bytes.size()),
            "D3D12 custom expression scene render failed");
    Pixel pixel{};
    std::memcpy(pixel.data(), bytes.data() + (W * (H / 2) + W / 2) * 4, pixel.size());
    return pixel;
}

bool near(const Pixel& pixel, const Pixel& wanted) {
    for (std::size_t i = 0; i < pixel.size(); ++i)
        if (std::abs(int(pixel[i]) - int(wanted[i])) > 2) return false;
    return true;
}
} // namespace

int main() {
    const auto deleter = &UINative3D_Destroy;
    std::unique_ptr<UINative3D, decltype(deleter)> scene(UINative3D_Create(UI_NATIVE_3D_D3D12),
                                                       deleter);
    require(bool(scene), "D3D12 custom expression scene creation failed");
    mocida3d_test::Mesh quad;
    quad.quad({-1,-1,-2, 1,-1,-2, 1,1,-2, -1,1,-2}, 1, 0, 0);
    auto mesh = quad.view();
    require(UINative3D_Upload(scene.get(), &mesh), "D3D12 mesh upload failed");
    require(near(center(scene.get()), Pixel{255, 0, 0, 255}), "default pixel must be red");

    const char swizzle[] = "color.bgr";
    require(UINative3D_SetPixelExpression(scene.get(), swizzle, sizeof swizzle - 1),
            "D3D12 custom shader expression not accepted");
    require(near(center(scene.get()), Pixel{0, 0, 255, 255}), "custom expression must turn red blue");
    const char badTokens[] = "color; return 0";
    require(!UINative3D_SetPixelExpression(scene.get(), badTokens, sizeof badTokens - 1),
            "D3D12 accepted shader statements");
    const char badSyntax[] = "float3(color.r,)";
    require(!UINative3D_SetPixelExpression(scene.get(), badSyntax, sizeof badSyntax - 1),
            "D3D12 failed to report invalid HLSL expression syntax");
    require(near(center(scene.get()), Pixel{0, 0, 255, 255}),
            "bad expression must not disable the active shader");

    UINative3DDraw material{0, mesh.indexCount, UI_NATIVE_3D_ALPHA_BLEND,
                            UI_NATIVE_3D_BILLBOARD_NONE, 0.25f, 0.5f, {0, 0, -2}};
    require(UINative3D_UploadMaterials(scene.get(), &mesh, &material, 1), "blend material upload failed");
    require(near(center(scene.get()), Pixel{0, 0, 64, 255}),
            "custom RGB shader must preserve source alpha blending");
    material.alphaMode = UI_NATIVE_3D_ALPHA_MASK;
    require(UINative3D_UploadMaterials(scene.get(), &mesh, &material, 1), "mask material upload failed");
    require(near(center(scene.get()), Pixel{0, 0, 0, 255}),
            "custom RGB shader must preserve cutout coverage");

    require(UINative3D_SetPixelExpression(scene.get(), nullptr, 0), "default shader reset failed");
    require(UINative3D_Upload(scene.get(), &mesh), "default material restore failed");
    require(near(center(scene.get()), Pixel{255, 0, 0, 255}), "default pixel not restored");
    return 0;
}
