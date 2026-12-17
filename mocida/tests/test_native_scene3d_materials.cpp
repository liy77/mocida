#include <uikit/native_scene3d.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#define REQUIRE(cond) do { if (!(cond)) { std::fprintf(stderr, "%s failed: %s\n", #cond, UINative3D_Error()); std::exit(1); } } while (0)
struct Mesh {
    std::vector<UINative3DVertex> vertices;
    std::vector<uint32_t> indices;
    void quad(float z, float r, float g, float b) {
        uint32_t first = static_cast<uint32_t>(vertices.size());
        vertices.push_back({-.9f, -.9f, z, r,g,b, 0,0});
        vertices.push_back({ .9f, -.9f, z, r,g,b, 1,0});
        vertices.push_back({ .9f,  .9f, z, r,g,b, 1,1});
        vertices.push_back({-.9f,  .9f, z, r,g,b, 0,1});
        for (uint32_t ix : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(first + ix);
    }
    UINative3DMesh desc() const {
        return {vertices.data(), static_cast<uint32_t>(vertices.size()),
                indices.data(), static_cast<uint32_t>(indices.size()), nullptr, 0, 0, 0};
    }
};
static bool near(uint8_t actual, int expected) { return std::abs(int(actual) - expected) <= 3; }
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto backend = !std::strcmp(argv[1], "vulkan") ? UI_NATIVE_3D_VULKAN :
                         !std::strcmp(argv[1], "d3d12") ? UI_NATIVE_3D_D3D12 : UI_NATIVE_3D_METAL;
    std::unique_ptr<UINative3D, void(*)(UINative3D*)> scene(UINative3D_Create(backend), UINative3D_Destroy);
    if (!scene && backend == UI_NATIVE_3D_METAL &&
        !std::strcmp(UINative3D_Error(), "Metal: no system default device")) return 77;
    REQUIRE(scene);
    if (UINative3D_SupportsSampleCount(scene.get(), 4)) REQUIRE(UINative3D_SetSampleCount(scene.get(), 4));
    std::printf("Material pixels: %s\n", UINative3D_Adapter(scene.get()));
    constexpr uint32_t side = 96;
    std::array<uint8_t,side*side*4> out{};
    constexpr std::array<uint8_t,4> black{0,0,0,255};
    auto pixel = [&](uint32_t x, uint32_t y) { return &out.at((y * side + x)*4); };
    auto print = [](const char* desc, const uint8_t* c) {
        std::printf("%s: rgba=(%u,%u,%u,%u)\n",desc,c[0],c[1],c[2],c[3]);
    };
    const UINative3DCamera eye{0,0,0,0,0,45,.1f,20};
    auto render = [&](const UINative3DCamera& camera) {
        REQUIRE(UINative3D_Render(scene.get(), &camera, side, side, black.data(), out.data(), out.size()));
    };
    {
        Mesh m;
        m.quad(-2,1,0,0); m.quad(-4,0,0,1); m.quad(-3,0,1,0);
        auto mesh = m.desc();
        mesh.indexCount = 12;
        const UINative3DDraw order[] = {
            {0,6,UI_NATIVE_3D_ALPHA_BLEND,0,.5f,.5f,{0,0,-2}},
            {6,6,UI_NATIVE_3D_ALPHA_BLEND,0,.5f,.5f,{0,0,-4}},
            {12,6,UI_NATIVE_3D_ALPHA_OPAQUE,0,1,.5f,{0,0,-3}},
        };
        REQUIRE(UINative3D_UploadMaterials(scene.get(), &mesh, order, 2));
        render(eye);
        auto* c = pixel(48,48); print("ordered transparent layers", c);
        REQUIRE(near(c[0],128) && near(c[1],0) && near(c[2],64) && c[3]==255);
        auto reversed = eye;
        reversed.z = -6;
        reversed.yaw = 180;
        render(reversed);
        c = pixel(48,48);
        REQUIRE(near(c[0],64) && near(c[1],0) && near(c[2],128) && c[3]==255);
        REQUIRE(!UINative3D_UploadMaterials(scene.get(), &mesh, order, 1));
        render(reversed);
        c = pixel(48,48);
        REQUIRE(near(c[0],64) && near(c[2],128)); // rejected ranges keep previous mesh
        mesh.indexCount = 18;
        REQUIRE(UINative3D_UploadMaterials(scene.get(), &mesh, order, 3));
        render(eye);
        c = pixel(48,48); print("opaque depth occludes distant translucent layer", c);
        REQUIRE(near(c[0],128) && near(c[1],128) && near(c[2],0) && c[3]==255);
    }
    {
        Mesh m; m.quad(-3,1,1,1);
        auto mesh = m.desc();
        constexpr uint8_t albedo[] = {255,255,255,0, 255,255,255,255};
        mesh.rgba = albedo; mesh.texWidth = 2; mesh.texHeight = 1; mesh.texBytes = sizeof albedo;
        const UINative3DDraw mask[] = {{0,6,UI_NATIVE_3D_ALPHA_MASK,0,1,.5f,{0,0,-3}}};
        REQUIRE(UINative3D_UploadMaterials(scene.get(), &mesh, mask, 1));
        render(eye);
        auto* left = pixel(22,48); auto* right = pixel(74,48);
        print("cutout left",left); print("cutout right",right);
        REQUIRE(left[0]==0 && left[1]==0 && left[2]==0 && left[3]==255);
        REQUIRE(right[0]>=245 && right[1]>=245 && right[2]>=245 && right[3]==255);
    }
    {
        Mesh m; m.quad(-3,1,0,0);
        auto mesh = m.desc();
        constexpr uint8_t tex[] = {255,255,255,128};
        mesh.rgba = tex; mesh.texWidth = mesh.texHeight = 1; mesh.texBytes = sizeof tex;
        const UINative3DDraw blend[] = {{0,6,UI_NATIVE_3D_ALPHA_BLEND,0,.5f,.5f,{0,0,-3}}};
        REQUIRE(UINative3D_UploadMaterials(scene.get(), &mesh, blend, 1));
        render(eye);
        auto* c = pixel(48,48); print("texture alpha times draw opacity",c);
        REQUIRE(near(c[0],64) && near(c[1],0) && near(c[2],0) && c[3]==255);
    }
    {
        Mesh m; m.quad(0,1,0,0);
        const auto mesh = m.desc();
        const UINative3DDraw sprite[] = {{0,6,UI_NATIVE_3D_ALPHA_BLEND,1,.5f,.5f,{3,0,0}}};
        REQUIRE(UINative3D_UploadMaterials(scene.get(), &mesh, sprite, 1));
        auto yawed = eye; yawed.yaw = 90; render(yawed);
        auto* c = pixel(48,48); print("sprite rotated toward camera",c);
        REQUIRE(near(c[0],128) && near(c[1],0) && near(c[2],0) && c[3]==255);
    }
    {
        std::unique_ptr<UINative3D, void(*)(UINative3D*)> sorted(
            UINative3D_Create(backend), UINative3D_Destroy);
        REQUIRE(sorted && UINative3D_SetTriangleSort(sorted.get(), 1));
        Mesh m;
        m.quad(-2,1,0,0); m.quad(-4,1,0,0); m.quad(-3,0,0,1);
        auto mesh = m.desc();
        const UINative3DDraw materials[] = {
            {0,12,UI_NATIVE_3D_ALPHA_BLEND,0,.5f,.5f,{0,0,-2}},
            {12,6,UI_NATIVE_3D_ALPHA_BLEND,0,.5f,.5f,{0,0,-3}},
        };
        REQUIRE(UINative3D_UploadMaterials(sorted.get(), &mesh, materials, 2));
        REQUIRE(!UINative3D_SetTriangleSort(sorted.get(), 0)); // prepared once for this upload
        REQUIRE(UINative3D_Render(sorted.get(), &eye, side, side, black.data(), out.data(), out.size()));
        const auto* c = pixel(48,48); print("triangle depth interleaves two objects", c);
        REQUIRE(near(c[0],159) && near(c[1],0) && near(c[2],64) && c[3]==255);
    }

}
