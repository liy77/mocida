#ifndef MOCIDA_NATIVE_ICON_STYLE_H
#define MOCIDA_NATIVE_ICON_STYLE_H

#include <stdint.h>

/* Pixels are native uint32_t 0xAARRGGBB (premultiplied, as used by Cairo,
 * Win32 WIC PBGRA, and Core Graphics host-order RGBA). SDL Icon modulates the
 * existing artwork color, not just its alpha mask. SF symbols instead begin
 * as a white mask, as in the SDL system-symbol adapter. */
static inline unsigned mocida_icon_mul(unsigned a, unsigned b) {
    return (a * b + 127u) / 255u;
}
static inline uint32_t mocida_icon_pixel(uint32_t pixel, uint32_t argb, int mask) {
    const unsigned a = pixel >> 24;
    const unsigned opacity = argb >> 24;
    const unsigned r = mask ? a : ((pixel >> 16) & 255u);
    const unsigned g = mask ? a : ((pixel >> 8) & 255u);
    const unsigned b = mask ? a : (pixel & 255u);
    return (mocida_icon_mul(a, opacity) << 24) |
        (mocida_icon_mul(r, mocida_icon_mul((argb >> 16) & 255u, opacity)) << 16) |
        (mocida_icon_mul(g, mocida_icon_mul((argb >> 8) & 255u, opacity)) << 8) |
        mocida_icon_mul(b, mocida_icon_mul(argb & 255u, opacity));
}

#endif
