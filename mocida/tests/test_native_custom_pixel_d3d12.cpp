#include "native_scene3d_fixture.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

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

Pixel sample(UINative3D* scene, unsigned x = W / 2, unsigned y = H / 2) {
    std::array<uint8_t, W * H * 4> bytes{};
    require(UINative3D_Render(scene, &eye, W, H, clear, bytes.data(), bytes.size()),
            "D3D12 custom expression scene render failed");
    Pixel pixel{};
    std::memcpy(pixel.data(), bytes.data() + (W * y + x) * 4, pixel.size());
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
    require(near(sample(scene.get()), Pixel{255, 0, 0, 255}), "default pixel must be red");

    const char swizzle[] = "color.bgr";
    require(UINative3D_SetPixelExpression(scene.get(), swizzle, sizeof swizzle - 1),
            "D3D12 custom shader expression not accepted");
    require(near(sample(scene.get()), Pixel{0, 0, 255, 255}), "custom expression must turn red blue");
    const char badTokens[] = "color; return 0";
    require(!UINative3D_SetPixelExpression(scene.get(), badTokens, sizeof badTokens - 1),
            "D3D12 accepted shader statements");
    const char badSyntax[] = "float3(color.r,)";
    require(!UINative3D_SetPixelExpression(scene.get(), badSyntax, sizeof badSyntax - 1),
            "D3D12 failed to report invalid HLSL expression syntax");
    require(near(sample(scene.get()), Pixel{0, 0, 255, 255}),
            "bad expression must not disable the active shader");

    UINative3DDraw material{0, mesh.indexCount, UI_NATIVE_3D_ALPHA_BLEND,
                            UI_NATIVE_3D_BILLBOARD_NONE, 0.25f, 0.5f, {0, 0, -2}};
    require(UINative3D_UploadMaterials(scene.get(), &mesh, &material, 1), "blend material upload failed");
    require(near(sample(scene.get()), Pixel{0, 0, 64, 255}),
            "custom RGB shader must preserve source alpha blending");
    material.alphaMode = UI_NATIVE_3D_ALPHA_MASK;
    require(UINative3D_UploadMaterials(scene.get(), &mesh, &material, 1), "mask material upload failed");
    require(near(sample(scene.get()), Pixel{0, 0, 0, 255}),
            "custom RGB shader must preserve cutout coverage");

    require(UINative3D_SetPixelExpression(scene.get(), nullptr, 0), "default shader reset failed");
    require(UINative3D_Upload(scene.get(), &mesh), "default material restore failed");
    require(near(sample(scene.get()), Pixel{255, 0, 0, 255}), "default pixel not restored");

    // Full local programs are independent stages. Move a small red quad
    // right in clip space, then use a loop and helper to turn it blue.
    mocida3d_test::Mesh small;
    small.quad({-.5f,-.5f,-2, .5f,-.5f,-2, .5f,.5f,-2, -.5f,.5f,-2}, 1, 0, 0);
    mesh = small.view();
    require(UINative3D_Upload(scene.get(), &mesh), "small quad upload failed");
    require(near(sample(scene.get(), 52), Pixel{0, 0, 0, 255}), "right probe initially covered");
    constexpr auto vertexStage = UI_NATIVE_3D_SHADER_VERTEX;
    constexpr auto pixelStage = UI_NATIVE_3D_SHADER_PIXEL;
    const char vertex[] = R"(
        float moveX(float4 p) { return p.x + 0.65 * p.w; }
        float4 mocidaCustomVertex(float4 pos, float3 local, float3 tint, float2 uv) {
            pos.x = moveX(pos);
            return pos;
        }
    )";
    const char pixel[] = R"(
        float3 changeColor(float3 c, float blend) { return lerp(c, c.bgr, blend); }
        float3 mocidaCustomPixel(float3 color, float2 uv, float alpha) {
            float gain = 0;
            [unroll] for (uint i = 0; i < 4; ++i) { gain += 0.25; }
            return changeColor(color, gain);
        }
    )";
    require(UINative3D_SetShaderProgram(scene.get(), vertexStage, vertex, sizeof vertex - 1),
            "D3D12 vertex program not accepted");
    require(near(sample(scene.get()), Pixel{0, 0, 0, 255}), "old vertex position still covered");
    require(near(sample(scene.get(), 52), Pixel{255, 0, 0, 255}), "new vertex position not covered");
    require(UINative3D_SetShaderProgram(scene.get(), pixelStage, pixel, sizeof pixel - 1),
            "D3D12 pixel program not accepted");
    require(near(sample(scene.get(), 52), Pixel{0, 0, 255, 255}), "pixel program did not change blue");

    const char missingHook[] = "float3 anotherFunction(float3 c) { return c; }";
    require(!UINative3D_SetShaderProgram(scene.get(), pixelStage, missingHook, sizeof missingHook - 1),
            "pixel stage accepted a program with no renderer hook");
    const char forbiddenInclude[] = R"(#include "not-a-local-include.hlsl"
)";
    require(!UINative3D_SetShaderProgram(scene.get(), vertexStage, forbiddenInclude, sizeof forbiddenInclude - 1),
            "vertex stage allowed an external include");
    const char nonAscii[] = {'x', static_cast<char>(0xfe)};
    require(!UINative3D_SetShaderProgram(scene.get(), vertexStage, nonAscii, sizeof nonAscii),
            "vertex stage accepted non-ASCII shader source");
    const std::string oversized(16 * 1024 + 1, ' ');
    require(!UINative3D_SetShaderProgram(scene.get(), pixelStage, oversized.data(), oversized.size()),
            "pixel stage accepted a program larger than 16 KiB");
    const char extraBinding[] = R"(
        Texture2D<float4> extra : register(t42);
        float3 mocidaCustomPixel(float3 color, float2 uv, float alpha) {
            return color + extra.Load(int3(int2(uv), 0)).rgb;
        }
    )";
    require(!UINative3D_SetShaderProgram(scene.get(), pixelStage, extraBinding, sizeof extraBinding - 1),
            "pixel stage accepted a resource absent from the renderer root signature");
    require(near(sample(scene.get(), 52), Pixel{0, 0, 255, 255}),
            "a failed program change did not preserve both previously active stages");

    require(UINative3D_SetShaderProgram(scene.get(), vertexStage, nullptr, 0), "vertex stage reset failed");
    require(near(sample(scene.get(), 52), Pixel{0, 0, 0, 255}), "vertex reset retained displacement");
    require(near(sample(scene.get()), Pixel{0, 0, 255, 255}), "vertex reset changed the pixel program");
    require(UINative3D_SetShaderProgram(scene.get(), pixelStage, nullptr, 0), "pixel stage reset failed");
    require(near(sample(scene.get()), Pixel{255, 0, 0, 255}), "pixel reset did not restore the built-in shader");
    return 0;
}
