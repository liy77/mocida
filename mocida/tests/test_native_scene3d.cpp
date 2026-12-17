#include <uikit/native_scene3d.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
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

const char* backendName(UINative3DBackend backend) {
    switch (backend) {
    case UI_NATIVE_3D_D3D12: return "D3D12";
    case UI_NATIVE_3D_VULKAN: return "Vulkan";
    case UI_NATIVE_3D_METAL: return "Metal";
    }
    return "Unknown";
}

struct NoMetalDevice {};

Context makeContext(UINative3DBackend backend) {
    Context scene(UINative3D_Create(backend), UINative3D_Destroy);
    if (!scene && backend == UI_NATIVE_3D_METAL &&
        !std::strcmp(UINative3D_Error(), "Metal: no system default device")) throw NoMetalDevice{};
    CHECK(scene);
    return scene;
}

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

Mesh cubeFixture() {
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

void benchmark(UINative3DBackend backend, const char* sampleArg) {
    using Clock = std::chrono::steady_clock;
    auto scene = makeContext(backend);
    uint32_t samples = 1;
    if (sampleArg && std::strcmp(sampleArg, "1")) {
        if (!std::strcmp(sampleArg, "2")) samples = 2;
        else if (!std::strcmp(sampleArg, "4")) samples = 4;
        else throw std::runtime_error("Benchmark sample count must be 1, 2 or 4");
    }
    CHECK(UINative3D_SetSampleCount(scene.get(), samples));
    auto cube = cubeFixture();
    auto mesh = cube.view();
    CHECK(UINative3D_Upload(scene.get(), &mesh));
    constexpr uint32_t w = 1280, h = 720;
    Bytes pixels(w*h*4);
    std::printf("%s: %s, %ux%u, %ux, synchronous RGBA8\n", backendName(backend),
                UINative3D_Adapter(scene.get()), w, h, samples);
    for (bool moving : {false, true}) {
        constexpr size_t frames = 240, warmup = 24;
        UINative3DCamera eye{150, -80, -70, -31, -28, 54, 1, 2000};
        std::array<double, frames> ms{};
        for (size_t i = 0; i < frames + warmup; ++i) {
            if (moving) eye.yaw = -31.f + float(i % 120) * .025f;
            auto start = Clock::now();
            CHECK(UINative3D_Render(scene.get(), &eye, w, h, sky, pixels.data(), pixels.size()));
            auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (i >= warmup) ms[i-warmup] = elapsed;
        }
        CHECK(pixels[(h/2*w+w/2)*4+2] != 0);
        std::sort(ms.begin(), ms.end());
        std::printf("%s n=%zu p50_ms=%.4f p95_ms=%.4f\n", moving ? "moving" : "unchanged",
                    frames, ms[frames/2], ms[frames*95/100]);
    }
}

Bytes draw(UINative3D* scene, UINative3DCamera camera, uint32_t w = 480, uint32_t h = 300,
           const uint8_t* clear = sky) {
    Bytes pixels(w * h * 4 + 16, 0xcc);
    CHECK(UINative3D_Render(scene, &camera, w, h, clear, pixels.data(), pixels.size() - 16));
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
    bool valid = true;
    for (size_t i = 0; i < pixels.size() && valid; i += 4)
        valid = std::fwrite(pixels.data() + i, 1, 3, f) == 3;
    CHECK(std::fclose(f) == 0);
    CHECK(valid);
}

size_t countCoverage(const Bytes& pixels) {
    size_t count = 0;
    for (size_t i = 3; i < pixels.size(); i += 4)
        count += pixels[i] > 0 && pixels[i] < 255;
    return count;
}

std::array<Bytes, 5> exerciseAA(UINative3DBackend backend, const char* path) {
    auto ctx = makeContext(backend);
    auto* gpu = ctx.get();
    const uint8_t clear[] = {16,25,41,0};
    const uint8_t otherClear[] = {10,20,30,0};
    UINative3DCamera eye{150, -80, -70, -31, -28, 54, 1, 2000};
    auto cube = cubeFixture();
    auto mesh = cube.view();
    const uint8_t tex[] = {255,255,255,255, 180,195,210,255, 225,215,205,255, 255,225,230,255};
    mesh.rgba = tex;
    mesh.texWidth = mesh.texHeight = 2;
    mesh.texBytes = sizeof tex;
    CHECK(UINative3D_Upload(gpu, &mesh));
    CHECK(UINative3D_SupportsSampleCount(gpu, 1));
    CHECK(!UINative3D_SupportsSampleCount(gpu, 0));
    CHECK(!UINative3D_SupportsSampleCount(gpu, 3));
    CHECK(!UINative3D_SupportsSampleCount(gpu, 8));
    std::array<Bytes, 5> outputs;
    outputs[1] = draw(gpu, eye, 480, 300, clear);
    CHECK(!countCoverage(outputs[1])); // No resolved subpixel alpha at 1x.
    CHECK(!UINative3D_SetSampleCount(gpu, 3));
    CHECK(outputs[1] == draw(gpu, eye, 480, 300, clear));
    unsigned highest = 1;
    for (unsigned samples : {2u, 4u}) {
        if (!UINative3D_SupportsSampleCount(gpu, samples)) {
            CHECK(!UINative3D_SetSampleCount(gpu, samples));
            continue;
        }
        highest = samples;
        CHECK(UINative3D_SetSampleCount(gpu, samples));
        CHECK(UINative3D_SetSampleCount(gpu, samples)); // idempotent
        auto& image = outputs[samples];
        image = draw(gpu, eye, 480, 300, clear);
        const auto coverage = countCoverage(image);
        std::printf("%s / %s MSAA %ux: %zu partially covered silhouette pixels\n",
                    backendName(backend), UINative3D_Adapter(gpu), samples, coverage);
        CHECK(coverage > 150); // Slanted textured cuboid + floor, not an edge-free square.
        CHECK(image == draw(gpu, eye, 480, 300, clear));
        CHECK(countCoverage(draw(gpu, eye, 317, 199, clear)) > 80);
        CHECK(image == draw(gpu, eye, 480, 300, clear));
        auto recolored = draw(gpu, eye, 480, 300, otherClear);
        CHECK(std::memcmp(recolored.data(), otherClear, 4) == 0);
        CHECK(image != recolored && image == draw(gpu, eye, 480, 300, clear));
        auto moved = eye;
        moved.x += 10;
        CHECK(image != draw(gpu, moved, 480, 300, clear));
        CHECK(image == draw(gpu, eye, 480, 300, clear));
        const auto inside = (150 * 480 + 240) * 4;
        CHECK(image[inside+3] == 255 && outputs[1][inside+3] == 255);
        for (int c = 0; c < 3; ++c)
            CHECK(std::abs(int(image[inside+c])-int(outputs[1][inside+c])) <= 2);
    }
    if (std::getenv("MOCIDA_REQUIRE_MSAA")) CHECK(highest > 1);
    if (highest == 1) std::printf("Device supports no optional MSAA counts; tested 1x fallback\n");
    if (path) {
        save(path, outputs[highest], 480, 300);
        const std::string baseline = std::string(path) + ".1x.ppm";
        save(baseline.c_str(), outputs[1], 480, 300);
    }

    CHECK(UINative3D_SetSampleCount(gpu, 1));
    CHECK(outputs[1] == draw(gpu, eye, 480, 300, clear));
    mesh.rgba = nullptr;
    mesh.texWidth = mesh.texHeight = mesh.texBytes = 0;
    CHECK(UINative3D_Upload(gpu, &mesh));
    CHECK(outputs[1] != draw(gpu, eye, 480, 300, clear)); // texture upload invalidates
    return outputs;
}

Bytes exercise(UINative3DBackend backend, const char* image) {
    auto scene = makeContext(backend);
    auto* gpu = scene.get();
    std::printf("%s: %s\n", backendName(backend), UINative3D_Adapter(gpu));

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
    auto cube = cubeFixture();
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
        if (!std::strcmp(argv[1], "bench-d3d12")) benchmark(UI_NATIVE_3D_D3D12, image);
        else if (!std::strcmp(argv[1], "bench-vulkan")) benchmark(UI_NATIVE_3D_VULKAN, image);
        else if (!std::strcmp(argv[1], "bench-metal")) benchmark(UI_NATIVE_3D_METAL, image);
        else if (!std::strcmp(argv[1], "aa-d3d12")) exerciseAA(UI_NATIVE_3D_D3D12, image);
        else if (!std::strcmp(argv[1], "aa-vulkan")) exerciseAA(UI_NATIVE_3D_VULKAN, image);
        else if (!std::strcmp(argv[1], "aa-metal")) exerciseAA(UI_NATIVE_3D_METAL, image);
        else if (!std::strcmp(argv[1], "compare-aa") && !image) {
            auto a = exerciseAA(UI_NATIVE_3D_D3D12, nullptr);
            auto b = exerciseAA(UI_NATIVE_3D_VULKAN, nullptr);
            for (unsigned samples : {2u, 4u}) {
                if (a[samples].empty() || b[samples].empty()) continue;
                CHECK(a[samples].size() == b[samples].size());
                size_t differences = 0;
                for (size_t i = 0; i < a[samples].size(); i += 4) {
                    int delta = 0;
                    for (int c = 0; c < 4; ++c)
                        delta = std::max(delta, std::abs(int(a[samples][i+c]) - int(b[samples][i+c])));
                    differences += delta > 2;
                }
                std::printf("MSAA %ux cross-API: %zu of %zu pixels outside 2/255\n",
                            samples, differences, a[samples].size()/4);
                CHECK(differences < a[samples].size()/400); // <1%; sample positions may differ.
            }
        }
        else if (!std::strcmp(argv[1], "compare")) {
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
        else if (!std::strcmp(argv[1], "metal")) exercise(UI_NATIVE_3D_METAL, image);
        else return 2;
        return 0;
    } catch (const NoMetalDevice&) {
        std::fprintf(stderr, "Metal: no system default device\n");
        return 77;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
