#ifndef UIKIT_MATERIAL_H
#define UIKIT_MATERIAL_H

/* Portable, allocation-free surface recipes. This header has no dependency
 * on SDL, a window system, the C runtime's math library or an OS compositor.
 * Use these functions in a native gradient mesh or sample into a cached tile.
 * The material IDs match UIBackdropMaterial and are append-only. */
#include <stdint.h>

#define UIMATERIAL_LIQUID_GLASS 7
#define UIMATERIAL_LIQUID_METAL 14

static inline float UIMaterial_Unit(float x) {
    return !(x > 0.0f) ? 0.0f : (x < 1.0f ? x : 1.0f);
}

static inline uint32_t UIMaterial_MixRGB(uint32_t a, uint32_t b, float amount) {
    const unsigned t = (unsigned)(UIMaterial_Unit(amount) * 256.0f + 0.5f);
    const unsigned s = 256u - t;
    const uint32_t rb = (a & 0xff00ffu) * s + (b & 0xff00ffu) * t + 0x800080u;
    const uint32_t g = (a & 0xff00u) * s + (b & 0xff00u) * t + 0x8000u;
    return ((rb >> 8) & 0xff00ffu) | ((g >> 8) & 0xff00u);
}

/* Smooth, finite reflection of a broad light. Avoid long, rectangular
 * specular strips: light follows the shape, not an imaginary title bar. */
static inline float UIMaterial_Glint(float offset) {
    const float t = UIMaterial_Unit(1.0f - offset * offset);
    return t * t * (3.0f - 2.0f * t);
}

/* Return a surface color before alpha composition. Glass has a pair of
 * offset light pools. Metal reflects a curved, cool studio environment:
 * two softened highlights and a shadow fold across an opaque tinted alloy.
 * No wall clock, noise seed, pixel readback or per-pixel trig is required. */
static inline uint32_t UIMaterial_SurfaceRGB(int material, float u, float v, uint32_t tint) {
    const float x = UIMaterial_Unit(u);
    const float y = UIMaterial_Unit(v);
    if (material == UIMATERIAL_LIQUID_GLASS) {
        const float left = UIMaterial_Glint((x - 0.09f) * 1.85f) * UIMaterial_Glint(y * 1.65f);
        const float right = UIMaterial_Glint((1.0f - x) * 2.10f) * UIMaterial_Glint((y - 0.92f) * 1.90f);
        return UIMaterial_MixRGB(tint, 0xe7f5ffu, 0.22f * left + 0.15f * right);
    }
    if (material == UIMATERIAL_LIQUID_METAL) {
        const float d = y - 0.41f;
        const float t = x + 0.46f * d - 0.59f * d * d;
        const float key = UIMaterial_Glint((t - 0.22f) * 5.0f);
        const float rim = UIMaterial_Glint((t - 0.88f) * 7.0f);
        const float valley = UIMaterial_Glint((t - 0.50f) * 3.35f);
        const uint32_t base = UIMaterial_MixRGB(tint, 0x151d2cu, 0.12f + 0.32f * valley);
        return UIMaterial_MixRGB(base, 0xf6fbffu, 0.73f * key + 0.51f * rim);
    }
    return tint & 0xffffffu;
}

/* u,v: normalized surface coordinates. Colors in and out: 0x00RRGGBB.
 * The host supplies the already drawn (optionally softened) backdrop RGB
 * and handles shape clipping. Reduced transparency always yields solid tint.
 * A flat background is a valid native fallback, not a system blur request. */
static inline uint32_t UIMaterial_SampleRGB(int material, float u, float v,
                                            uint32_t tint, uint32_t backdrop,
                                            float tintOpacity, int reduceTransparency) {
    if (reduceTransparency ||
        (material != UIMATERIAL_LIQUID_GLASS && material != UIMATERIAL_LIQUID_METAL))
        return tint & 0xffffffu;
    return UIMaterial_MixRGB(backdrop, UIMaterial_SurfaceRGB(material, u, v, tint), tintOpacity);
}

#endif /* UIKIT_MATERIAL_H */
