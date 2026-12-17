#include <uikit/native_scene3d.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, #condition, UINative3D_Error()); \
    std::exit(1); \
} } while (0)

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    UINative3DBackend backend;
    if (std::strcmp(argv[1], "vulkan") == 0) backend = UI_NATIVE_3D_VULKAN;
    else if (std::strcmp(argv[1], "d3d12") == 0) backend = UI_NATIVE_3D_D3D12;
    else return 2;
    std::unique_ptr<UINative3D, void(*)(UINative3D*)> scene(UINative3D_Create(backend), UINative3D_Destroy);
    CHECK(scene);

    constexpr uint32_t side = 97; // Exact center pixel lies on the optical axis.
    std::array<uint8_t, side * side * 4> rgba{};
    constexpr std::array<uint8_t, 4> clear{0, 0, 0, 255};
    constexpr std::array<UINative3DVertex, 4> vertices{{
        {-1,-1,-3,1,0,0,0,0}, {1,-1,-3,1,0,0,1,0},
        {1,1,-3,1,0,0,1,1}, {-1,1,-3,1,0,0,0,1},
    }};
    constexpr std::array<uint32_t, 6> tris{0,1,2,0,2,3};
    UINative3DMesh mesh{vertices.data(), 4, tris.data(), 6, nullptr, 0, 0, 0};
    UINative3DDraw draw{0, 6, UI_NATIVE_3D_ALPHA_OPAQUE, UI_NATIVE_3D_BILLBOARD_NONE, 1, .5f, {0,0,-3},
                        UI_NATIVE_3D_MATERIAL_PBR, 0, 1};
    const UINative3DCamera eye{0, 0, 0, 0, 0, 45, .1f, 20};
    auto render = [&](const char* label) {
        CHECK(UINative3D_Render(scene.get(), &eye, side, side, clear.data(), rgba.data(), rgba.size()));
        const auto* c = &rgba[((side / 2) * side + side / 2) * 4];
        std::printf("%s: rgba=(%u, %u, %u, %u)\n", label,
                    unsigned(c[0]), unsigned(c[1]), unsigned(c[2]), unsigned(c[3]));
        CHECK(c[3] == 255);
        return std::array<int, 3>{c[0], c[1], c[2]};
    };

    CHECK(UINative3D_Upload(scene.get(), &mesh));
    const auto legacy = render("legacy unlit");
    CHECK((legacy == std::array<int, 3>{255, 0, 0}));

    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto dielectric = render("red dielectric, roughness 1");
    // Diffuse reflection is red, the untinted dielectric highlight isn't.
    CHECK(dielectric[0] > 125 && dielectric[0] < 210 && dielectric[1] > 5 && dielectric[2] > 5);
    draw.metallic = 1;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto metallic = render("red metal, roughness 1");
    CHECK(metallic[0] > 60 && metallic[0] < dielectric[0] - 20 && metallic[1] == 0 && metallic[2] == 0);
    draw.roughness = .3f;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto smooth = render("red metal, roughness .3");
    CHECK(std::abs(smooth[0] - metallic[0]) > 10 && smooth[1] == 0 && smooth[2] == 0);

    constexpr uint8_t texel[] = {128, 255, 255, 255};
    mesh.rgba = texel;
    mesh.texWidth = mesh.texHeight = 1;
    mesh.texBytes = sizeof texel;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto textured = render("red metal with an sRGB albedo texel");
    CHECK(textured[0] < smooth[0] - 15 && textured[1] == 0 && textured[2] == 0);

    // Invalid factors and unsupported geometry must fail without replacing
    // the successfully uploaded draw or its pixels.
    draw.roughness = std::numeric_limits<float>::quiet_NaN();
    CHECK(!UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    draw.roughness = 1;
    draw.billboard = UI_NATIVE_3D_BILLBOARD_SCREEN;
    CHECK(!UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    CHECK(render("valid upload survives invalid PBR draws") == textured);
    auto layeredVertices = vertices;
    for (auto& v : layeredVertices) v.v = 0.1f; // exact center of base plane
    constexpr uint8_t layered[] = {
        255,255,255,255, // base
        255,255,0,255,   // roughness 1, metallic 0
        255,128,128,255, // tangent-facing normal
        0,0,0,255,       // removes indirect only
        0,0,180,255,     // blue emission
    };
    mesh.vertices = layeredVertices.data();
    mesh.rgba = layered;
    mesh.texHeight = 5;
    mesh.texBytes = sizeof layered;
    draw.billboard = UI_NATIVE_3D_BILLBOARD_NONE;
    draw.flags = UI_NATIVE_3D_MATERIAL_PBR | UI_NATIVE_3D_MAP_METAL_ROUGHNESS;
    draw.metallic = 1;
    draw.roughness = 1;
    draw.normalScale = draw.occlusionStrength = 1;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    CHECK(render("metallic-roughness data plane") == dielectric);
    draw.flags |= UI_NATIVE_3D_MAP_OCCLUSION;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto occluded = render("occlusion removes indirect light");
    CHECK(occluded[0] < dielectric[0]);
    draw.flags |= UI_NATIVE_3D_MAP_EMISSIVE;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto glowing = render("emissive plane contributes blue radiance");
    CHECK(glowing[2] > occluded[2] + 80);
    draw.flags |= UI_NATIVE_3D_MAP_NORMAL;
    // Nondegenerate UV gradients for tangent-space reconstruction.
    layeredVertices[2].v = layeredVertices[3].v = .12f;
    layeredVertices[0].v = layeredVertices[1].v = .08f;
    CHECK(UINative3D_UploadMaterials(scene.get(), &mesh, &draw, 1));
    const auto tilted = render("normal plane affects direct light");
    CHECK(std::abs(tilted[0] - glowing[0]) >= 15 && tilted[2] > 80);

}
