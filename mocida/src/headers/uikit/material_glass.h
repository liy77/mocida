#ifndef UIKIT_MATERIAL_GLASS_H
#define UIKIT_MATERIAL_GLASS_H

#include <uikit/material.h>

/* Original portable optical model: a fixed-width curved rim and an
 * unchanged central image. Inputs are in logical points, never screen pixels. */
static inline float UIMaterial_GlassEdgeBand(float width, float height) {
    const float shorter = width < height ? width : height;
    const float band = shorter * 0.23f;
    return band < 18.0f ? band : 18.0f;
}

static inline float UIMaterial_GlassEdgeShift(float depth, float band, float amount) {
    if (band <= 0.0f || depth >= band || amount <= 0.0f) return 0.0f;
    const float edge = UIMaterial_Unit(1.0f - depth / band);
    return band * 0.40f * UIMaterial_Unit(amount) * edge * edge * (3.0f - 2.0f * edge);
}

/* Place a pair of mesh knots within the rim at each end without increasing
 * the mesh budget. The long middle spans intentionally preserve detail. */
static inline float UIMaterial_GlassMeshAxis(int i, int n, float length, float band) {
    if (n < 5) return n > 0 ? length * (float)i / (float)n : 0.0f;
    if (band > length * 0.25f) band = length * 0.25f;
    if (i <= 1) return i == 0 ? 0.0f : band * 0.45f;
    if (i >= n - 1) return i == n ? length : length - band * 0.45f;
    return band + (length - 2.0f * band) * (float)(i - 2) / (float)(n - 4);
}

#endif
