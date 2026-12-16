#include <uikit/native_scene3d.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using Vertex = UINative3DVertex;
using Bytes = std::vector<uint8_t>;
using Context = std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)>;
constexpr uint8_t sky[] = {16, 25, 41, 255};

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "Failed at line %d: %s [%s]\n", __LINE__, #expr, UINative3D_Error()); \
    throw std::runtime_error("native 3D regression"); \
} } while (0)

struct Mesh {
    std::vector<Vertex> vertices;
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
};

Bytes draw(UINative3D* scene, UINative3DCamera camera, uint32_t w = 480, uint32_t h = 300) {
    Bytes pixels(w * h * 4 + 16, 0xcc);
    CHECK(UINative3D_Render(scene, &camera, w, h, sky, pixels.data(), pixels.size() - 16));
    for (size_t i = pixels.size() - 16; i < pixels.size(); ++i) CHECK(pixels[i] == 0xcc);
    pixels.resize(pixels.size() - 16);
    return pixels;
}

unsigned countChanged(const Bytes& pixels) {
    unsigned count = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        if (std::memcmp(pixels.data() + i, sky, 4)) ++count;
    }
    return count;
}

void save(const char* path, const Bytes& pixels, int w, int h) {
    std::FILE* f = std::fopen(path, "wb");
    CHECK(f != nullptr);
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (size_t i = 0; i < pixels.size(); i += 4) std::fwrite(pixels.data() + i, 1, 3, f);
    CHECK(std::fclose(f) == 0);
}

Bytes exercise(UINative3DBackend backend, const char* image) {
    Context scene(UINative3D_Create(backend), UINative3D_Destroy);
    CHECK(scene);
    auto* gpu = scene.get();
    std::printf("%s: %s\n", backend == UI_NATIVE_3D_D3D12 ? "D3D12" : "Vulkan",
                UINative3D_Adapter(gpu));

    // Exact receiver/caster geometry + FPS eye of verifyFlatReceiver in
    // test_virtual_shadows.c. This checks projection and coverage, NOT VSM.
    UINative3DCamera eye{0, 0, 0, 0, -15, 78, 1, 2000};
    const float floor[] = {-260,120,-120, 260,120,-120, 260,120,-520, -260,120,-520};
    const float top[] = {-45,10,-275, 45,10,-275, 45,10,-365, -45,10,-365};
    Mesh fixture;
    fixture.quad(floor, .2f, .4f, .9f);
    fixture.quad(top, .9f, .2f, .1f);
    auto input = fixture.view();
    uint8_t small[12]{};
    CHECK(!UINative3D_Render(gpu, &eye, 1, 1, sky, small, sizeof small));
    CHECK(UINative3D_Upload(gpu, &input));
    CHECK(!UINative3D_Render(gpu, &eye, 2, 2, sky, small, sizeof small));
    CHECK(!UINative3D_Render(gpu, &eye, 8193, 1, sky, small, sizeof small));
    auto first = draw(gpu, eye);
    CHECK(first == draw(gpu, eye));
    unsigned blue = 0, red = 0;
    for (size_t i = 0; i < first.size(); i += 4) {
        if (first[i+2] > 200 && first[i] < 90) ++blue;
        if (first[i] > 200 && first[i+2] < 90) ++red;
    }
    std::printf("Scene3D fixture: %u receiver, %u caster pixels\n", blue, red);
    CHECK(blue > 18000 && red > 35);
    CHECK(first[(180 * 480 + 240) * 4 + 2] > 200);
    CHECK(first[(100 * 480 + 240) * 4 + 2] == sky[2]);
    CHECK(countChanged(draw(gpu, eye, 317, 199)) > 8000); // non-aligned row pitch
    CHECK(draw(gpu, eye) == first); // resize back, same upload
    auto turned = eye;
    turned.yaw = 180;
    CHECK(!countChanged(draw(gpu, turned))); // no stale depth or color
    turned.pitch = std::numeric_limits<float>::quiet_NaN();
    CHECK(!UINative3D_Render(gpu, &turned, 1, 1, sky, small, sizeof small));
    auto invalid = input;
    invalid.indexCount -= 1;
    CHECK(!UINative3D_Upload(gpu, &invalid));
    fixture.indices[0] = input.vertexCount;
    CHECK(!UINative3D_Upload(gpu, &input));
    fixture.indices[0] = 0;
    fixture.vertices[0].x = std::numeric_limits<float>::infinity();
    CHECK(!UINative3D_Upload(gpu, &input));
    CHECK(draw(gpu, eye) == first); // earlier upload is independent of CPU data

    // Near quad goes first; the distant quad must never paint over it.
    Mesh overlap;
    overlap.quad({-20,20,-100, 20,20,-100, 20,-20,-100, -20,-20,-100}, 1, 0, 0);
    overlap.quad({-100,100,-200, 100,100,-200, 100,-100,-200, -100,-100,-200}, 0, 1, 0);
    eye.pitch = 0;
    input = overlap.view();
    CHECK(UINative3D_Upload(gpu, &input));
    auto depth = draw(gpu, eye);
    CHECK(depth[(150 * 480 + 240) * 4] > 250);
    CHECK(depth[(150 * 480 + 300) * 4 + 1] > 250);
    std::rotate(overlap.indices.begin(), overlap.indices.begin() + 6, overlap.indices.end());
    CHECK(UINative3D_Upload(gpu, &input));
    CHECK(draw(gpu, eye) == depth);
    auto clipped = eye;
    clipped.nearZ = 120;
    CHECK(draw(gpu, clipped)[(150 * 480 + 240) * 4 + 1] > 250);
    clipped.farZ = 180;
    CHECK(!countChanged(draw(gpu, clipped)));

    // Asymmetric texture detects V inversion and bad pitch/row copies.
    Mesh card;
    card.quad({-80,80,-150, 80,80,-150, 80,-80,-150, -80,-80,-150}, 1, 1, 1);
    uint8_t tex[] = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,255,255};
    input = card.view();
    input.texWidth = input.texHeight = 2;
    input.rgba = tex;
    input.texBytes = sizeof tex - 1;
    CHECK(!UINative3D_Upload(gpu, &input));
    input.texBytes = sizeof tex;
    CHECK(UINative3D_Upload(gpu, &input));
    auto sampled = draw(gpu, eye);
    CHECK(sampled[(80 * 480 + 170) * 4] > 245);
    CHECK(sampled[(80 * 480 + 310) * 4 + 1] > 245);
    CHECK(sampled[(220 * 480 + 170) * 4 + 2] > 245);
    CHECK(sampled[(220 * 480 + 310) * 4 + 1] > 245);

    // Three visible faces, a floor, and back-facing surfaces competing for
    // depth. Data is uploaded once, then both cameras render the same batch.
    Mesh cube;
    cube.quad(floor, .42f, .52f, .66f);
    cube.quad({-45,120,-275, 45,120,-275, 45,10,-275, -45,10,-275}, .22f,.73f,.91f);
    cube.quad({-45,120,-365, 45,120,-365, 45,10,-365, -45,10,-365}, .13f,.44f,.62f);
    cube.quad({-45,120,-275, -45,120,-365, -45,10,-365, -45,10,-275}, .18f,.54f,.74f);
    cube.quad({45,120,-275, 45,120,-365, 45,10,-365, 45,10,-275}, .16f,.44f,.58f);
    cube.quad(top, .54f,.94f,.98f);
    cube.quad({-45,120,-275, 45,120,-275, 45,120,-365, -45,120,-365}, .12f,.32f,.45f);
    input = cube.view();
    CHECK(UINative3D_Upload(gpu, &input));
    auto front = draw(gpu, eye);
    eye = {150, -80, -70, -31, -28, 54, 1, 2000};
    auto final = draw(gpu, eye);
    CHECK(front != final && countChanged(final) > 30000);
    CHECK(final == draw(gpu, eye));
    if (image) save(image, final, 480, 300);
    final.insert(final.end(), sampled.begin(), sampled.end());
    final.insert(final.end(), first.begin(), first.end());
    return final;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) return 2;
    try {
        const char* image = argc == 3 ? argv[2] : nullptr;
        if (!std::strcmp(argv[1], "compare")) {
            auto a = exercise(UI_NATIVE_3D_D3D12, nullptr);
            auto b = exercise(UI_NATIVE_3D_VULKAN, nullptr);
            CHECK(a.size() == b.size());
            unsigned mismatches = 0;
            for (size_t i = 0; i < a.size(); i += 4) {
                for (int c = 0; c < 4; ++c) {
                    if (std::abs(int(a[i+c]) - int(b[i+c])) > 2) {
                        ++mismatches;
                        break;
                    }
                }
            }
            std::printf("Cross-API: %u of %zu pixels outside 2/255 tolerance\n", mismatches, a.size()/4);
            CHECK(size_t(mismatches) * 1000 < a.size()/4);
        } else if (!std::strcmp(argv[1], "d3d12")) exercise(UI_NATIVE_3D_D3D12, image);
        else if (!std::strcmp(argv[1], "vulkan")) exercise(UI_NATIVE_3D_VULKAN, image);
        else return 2;
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
