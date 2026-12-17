#include "../src/native/scene3d/triangle_sort.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace mocida3d;

namespace {

void check(bool result, const char* message) {
    if (!result) {
        std::fprintf(stderr, "%s\n", message);
        std::abort();
    }
}

UINative3DDraw makeDraw(uint32_t first, uint32_t count, uint32_t alpha, float anchor) {
    return {first, count, alpha, UI_NATIVE_3D_BILLBOARD_NONE, .8f, .42f, {0, 0, anchor}, 0};
}

void sortsMeshTrianglesAcrossObjectsWithSameAnchor() {
    std::array<UINative3DVertex, 9> vertices{};
    for (unsigned tri = 0; tri < 3; ++tri) {
        constexpr float depths[] = {-48.f, -12.f, -30.f};
        for (unsigned corner = 0; corner < 3; ++corner) {
            constexpr float xs[] = {-2.f, 1.f, 7.f};
            constexpr float ys[] = {4.f, -1.f, 0.f};
            auto& v = vertices[tri * 3 + corner];
            v.x = xs[corner];
            v.y = ys[corner];
            v.z = depths[tri];
        }
    }
    const uint32_t indices[] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    const UINative3DMesh mesh{vertices.data(), 9, indices, 9, nullptr, 0, 0, 0};
    std::vector<UINative3DDraw> input{
        makeDraw(0, 6, UI_NATIVE_3D_ALPHA_BLEND, -30),
        makeDraw(6, 3, UI_NATIVE_3D_ALPHA_BLEND, -30),
    };
    input[0].flags = UI_NATIVE_3D_IGNORE_TEXTURE_ALPHA;
    std::vector<UINative3DDraw> output;
    check(!prepareTransparentTriangles(mesh, input, output), "valid translucent batches rejected");
    check(output.size() == 3, "expected one material range per triangle");
    check(output[0].center[0] == 2 && output[0].center[1] == 1, "wrong x/y centroid");
    check(output[1].firstIndex == 3 && output[1].indexCount == 3 &&
          output[1].opacity == input[0].opacity && output[1].alphaCutoff == input[0].alphaCutoff &&
          output[1].flags == input[0].flags, "triangulated range lost material state");
    std::stable_sort(output.begin(), output.end(), [](const auto& a, const auto& b) {
        // Camera facing -Z: farther means a more negative world Z centroid.
        return a.center[2] < b.center[2];
    });
    check(output[0].firstIndex == 0 && output[1].firstIndex == 6 && output[2].firstIndex == 3,
          "mesh triangles do not interleave by depth across objects");
}

void preservesOtherMaterialsAndBillboardPivots() {
    auto billboard = makeDraw(0, 6, UI_NATIVE_3D_ALPHA_BLEND, -75);
    billboard.billboard = UI_NATIVE_3D_BILLBOARD_Y_AXIS;
    billboard.center[1] = 13;
    const UINative3DMesh mesh{};
    std::vector<UINative3DDraw> input{billboard,
        makeDraw(6, 6, UI_NATIVE_3D_ALPHA_OPAQUE, 1),
        makeDraw(12, 6, UI_NATIVE_3D_ALPHA_MASK, 2)};
    check(!prepareTransparentTriangles(mesh, input, input), "in-place unchanged draws rejected");
    check(input.size() == 3 && input[0].indexCount == 6 && input[0].center[1] == 13 &&
          input[1].firstIndex == 6 && input[2].firstIndex == 12 && input[2].indexCount == 6,
          "non-expanded range or billboard pivot changed");
}

void boundsTheWorkAndPreservesOutputOnError() {
    UINative3DVertex vertex{};
    std::vector<uint32_t> indices((maxTransparentTriangles + 1) * 3);
    UINative3DMesh mesh{&vertex, 1, indices.data(), static_cast<uint32_t>(indices.size()),
                        nullptr, 0, 0, 0};
    std::vector<UINative3DDraw> input{makeDraw(0, mesh.indexCount, UI_NATIVE_3D_ALPHA_BLEND, 0)};
    std::vector<UINative3DDraw> output{makeDraw(0, 3, UI_NATIVE_3D_ALPHA_OPAQUE, 42)};
    check(prepareTransparentTriangles(mesh, input, output), "triangle cap did not reject input");
    check(output.size() == 1 && output[0].center[2] == 42, "overbudget input modified output");

    input[0].indexCount = maxTransparentTriangles * 3;
    check(!prepareTransparentTriangles(mesh, input, output), "exact triangle cap should be accepted");
    check(output.size() == maxTransparentTriangles, "wrong number of triangles at cap");

    input[0].indexCount = 3;
    indices[1] = 1;
    check(prepareTransparentTriangles(mesh, input, output), "invalid vertex index accepted");
    indices[1] = 0;
    vertex.z = std::numeric_limits<float>::quiet_NaN();
    check(prepareTransparentTriangles(mesh, input, output), "non-finite centroid accepted");
    check(output.size() == maxTransparentTriangles, "invalid input modified output");

    vertex.z = std::numeric_limits<float>::max();
    check(!prepareTransparentTriangles(mesh, input, output) && output[0].center[2] == vertex.z,
          "a finite extreme coordinate overflowed its centroid");
}

} // namespace

int main() {
    sortsMeshTrianglesAcrossObjectsWithSameAnchor();
    preservesOtherMaterialsAndBillboardPivots();
    boundsTheWorkAndPreservesOutputOnError();
}
