#pragma once

#include <uikit/native_scene3d.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mocida3d {

inline constexpr uint32_t maxTransparentTriangles = 16384;

// Build camera-independent world-space sort anchors from indexed triangles.
// The GPU keeps the original index buffer. A draw range is split only when
// it is both translucent and a fixed-world mesh; a billboard's anchor is
// also its shader pivot, so its triangles remain together as one draw.
// Return nullptr on success or a static diagnostic without changing output.
// The caller may pass the same vector as input and output.
inline const char* prepareTransparentTriangles(const UINative3DMesh& mesh,
                                               const std::vector<UINative3DDraw>& input,
                                               std::vector<UINative3DDraw>& output) {
    const auto split = [](const UINative3DDraw& draw) {
        return draw.alphaMode == UI_NATIVE_3D_ALPHA_BLEND &&
               draw.billboard == UI_NATIVE_3D_BILLBOARD_NONE;
    };
    uint32_t triangleCount = 0;
    std::size_t unsplitCount = 0;
    for (const auto& draw : input) {
        if (!split(draw)) {
            ++unsplitCount;
            continue;
        }
        if (!mesh.vertices || !mesh.indices || !draw.indexCount || draw.indexCount % 3 ||
            draw.firstIndex > mesh.indexCount || draw.indexCount > mesh.indexCount - draw.firstIndex)
            return "Invalid blended triangle sort range";
        const auto added = draw.indexCount / 3;
        if (added > maxTransparentTriangles - triangleCount)
            return "Native triangle alpha sorting supports at most 16384 blended mesh triangles";
        triangleCount += added;
    }

    std::vector<UINative3DDraw> candidate;
    candidate.reserve(unsplitCount + triangleCount);
    for (const auto& draw : input) {
        if (!split(draw)) {
            candidate.push_back(draw);
            continue;
        }
        const uint32_t end = draw.firstIndex + draw.indexCount;
        for (uint32_t index = draw.firstIndex; index < end; index += 3) {
            auto tri = draw;
            tri.firstIndex = index;
            tri.indexCount = 3;
            double center[3]{};
            for (uint32_t corner = 0; corner < 3; ++corner) {
                const auto vertex = mesh.indices[index + corner];
                if (vertex >= mesh.vertexCount) return "Index outside blended triangle mesh";
                const auto& point = mesh.vertices[vertex];
                center[0] += point.x;
                center[1] += point.y;
                center[2] += point.z;
            }
            for (unsigned axis = 0; axis < 3; ++axis) {
                tri.center[axis] = static_cast<float>(center[axis] / 3.0);
                if (!std::isfinite(tri.center[axis])) return "Non-finite blended triangle centroid";
            }
            candidate.push_back(tri);
        }
    }
    output.swap(candidate);
    return nullptr;
}

} // namespace mocida3d
