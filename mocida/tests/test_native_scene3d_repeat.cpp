#include <uikit/native_scene3d.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {
using Pixel = std::array<uint8_t, 4>;
static_assert(sizeof(Pixel) == 4, "native scene pixel layout must be RGBA8");

constexpr uint32_t width = 128, height = 64, atlasWidth = 8, planeHeight = 4;
constexpr Pixel black{0, 0, 0, 255}, red{255, 0, 0, 255}, blue{0, 0, 255, 255}, green{0, 255, 0, 255};
constexpr UINative3DCamera eye{0, 0, 0, 0, 0, 60, 0.5f, 50};

void require(bool ok, const char* reason) {
    if (!ok) {
        std::fprintf(stderr, "%s: %s\n", reason, UINative3D_Error());
        std::exit(1);
    }
}

constexpr uint32_t pack(uint32_t lo, uint32_t hi) { return lo | (hi << 16); }

void print(const char* name, const Pixel& c) {
    std::printf("%s=(%u,%u,%u,%u)\n", name, unsigned(c[0]), unsigned(c[1]), unsigned(c[2]), unsigned(c[3]));
}

void repeatTile(UINative3D* scene, bool vertical, bool pbr) {
    // Constant depth fills the viewport for an FOV of 60 degrees at 2:1.
    // The first period uses negative UVs, and the second uses positive UVs.
    constexpr float x = 2.309401f, y = 1.1547005f;
    const float u0 = vertical ? .3f : -1.f, u1 = vertical ? .6f : 1.f;
    const float v0 = vertical ? -1.f : .3f, v1 = vertical ? 1.f : .6f;
    const UINative3DVertex vertices[] = {
        {-x, -y, -2, 1, 1, 1, u0, v0}, { x, -y, -2, 1, 1, 1, u1, v0},
        { x,  y, -2, 1, 1, 1, u1, v1}, {-x,  y, -2, 1, 1, 1, u0, v1},
    };
    constexpr uint32_t indices[] = {0, 1, 2, 0, 2, 3};

    // Leave adjacent atlas pixels green to expose a remap or gutter error.
    // The horizontal tile is 2x2, the vertical one 1x2: an extent decoded
    // in the wrong order cannot accidentally produce the same vertical test.
    const uint32_t atlasHeight = pbr ? 5 * planeHeight : planeHeight;
    std::vector<Pixel> atlas(atlasWidth * atlasHeight, green);
    if (pbr) {
        // Suppress base color; the red/blue pattern is only in emissive plane 4.
        for (uint32_t i = 0; i < atlasWidth * planeHeight; ++i) atlas[i] = black;
    }
    for (uint32_t row = 0; row < planeHeight; ++row) {
        const auto base = ((pbr ? 4 * planeHeight : 0) + row) * atlasWidth;
        if (vertical) {
            // Top gutter copies last row; bottom gutter copies first row.
            const Pixel stripe = row % 2 ? red : blue;
            atlas[base + 1] = atlas[base + 2] = atlas[base + 3] = stripe;
        } else {
            atlas[base + 1] = blue; atlas[base + 2] = red;
            atlas[base + 3] = blue; atlas[base + 4] = red;
        }
    }
    const UINative3DMesh mesh{
        vertices, 4, indices, 6, atlas.front().data(), atlasWidth, atlasHeight, atlas.size() * sizeof(Pixel)
    };
    UINative3DDraw draw{};
    draw.indexCount = 6;
    draw.opacity = 1;
    draw.center[2] = -2;
    draw.flags = UI_NATIVE_3D_REPEAT_UV;
    if (pbr) draw.flags |= UI_NATIVE_3D_MATERIAL_PBR | UI_NATIVE_3D_MAP_EMISSIVE;
    draw.roughness = 0.5f;
    draw.atlasOrigin = pack(2, 1);
    draw.atlasExtent = pack(vertical ? 1 : 2, 2);
    require(UINative3D_UploadMaterials(scene, &mesh, &draw, 1), "repeat atlas upload failed");

    auto invalid = draw;
    invalid.atlasOrigin = pack(0, 1);
    require(!UINative3D_UploadMaterials(scene, &mesh, &invalid, 1),
            "repeat atlas accepted a tile with no left gutter");

    std::array<Pixel, width * height> pixels{};
    require(UINative3D_Render(scene, &eye, width, height, black.data(), pixels.front().data(), sizeof pixels),
            "repeat atlas render failed");
    const auto point = [&](uint32_t pos) -> const Pixel& {
        return pixels[vertical ? pos * width + width / 2 : height / 2 * width + pos];
    };
    const auto axisLength = vertical ? height : width;
    const auto p1 = axisLength / 8, p2 = p1 + axisLength / 4;
    const auto& r0 = point(p1);
    const auto& b0 = point(p2);
    const auto& r1 = point(p1 + axisLength / 2);
    const auto& b1 = point(p2 + axisLength / 2);
    const auto& seam0 = point(axisLength / 2 - 1);
    const auto& seam1 = point(axisLength / 2);
    std::printf("Repeat %s (%s):\n", vertical ? "V" : "U", pbr ? "PBR emissive" : "base color");
    print("negative red", r0); print("negative blue", b0);
    print("positive red", r1); print("positive blue", b1);
    print("seam before", seam0); print("seam after", seam1);

    const unsigned mainMin = pbr ? 175 : 235;
    const unsigned otherMax = pbr ? 65 : 25;
    for (const auto c : {r0, r1})
        require(c[0] > mainMin && c[1] < otherMax && c[2] < otherMax && c[3] == 255,
                "repeat tile emitted an unexpected red texel");
    for (const auto c : {b0, b1})
        require(c[0] < otherMax && c[1] < otherMax && c[2] > mainMin && c[3] == 255,
                "repeat tile emitted an unexpected blue texel");
    for (const auto c : {seam0, seam1})
        require(c[0] > 60 && c[1] < otherMax && c[2] > 60 && c[3] == 255,
                "repeat seam did not blend both periodic gutters or leaked an adjacent tile");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    UINative3DBackend backend;
    if (!std::strcmp(argv[1], "vulkan")) backend = UI_NATIVE_3D_VULKAN;
    else if (!std::strcmp(argv[1], "d3d12")) backend = UI_NATIVE_3D_D3D12;
    else if (!std::strcmp(argv[1], "metal")) backend = UI_NATIVE_3D_METAL;
    else return 2;

    std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)> scene(
        UINative3D_Create(backend), UINative3D_Destroy);
    if (!scene && backend == UI_NATIVE_3D_METAL &&
        !std::strcmp(UINative3D_Error(), "Metal: no system default device")) {
        std::fprintf(stderr, "%s\n", UINative3D_Error());
        return 77;
    }
    require(bool(scene), "repeat atlas test could not create the requested native backend");
    std::printf("Repeat atlas pixels: %s\n", UINative3D_Adapter(scene.get()));

    repeatTile(scene.get(), false, false);
    repeatTile(scene.get(), true, false);
    if (backend != UI_NATIVE_3D_METAL) repeatTile(scene.get(), false, true);
}
