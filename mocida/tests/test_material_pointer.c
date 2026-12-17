/* SDL-free material recipe and authored-surface contrast regression. */
#include <uikit/appearance.h>
#include <math.h>
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

static float linear(unsigned c) {
    float t = (float)c / 255.0f;
    return t <= 0.04045f ? t / 12.92f : powf((t + 0.055f) / 1.055f, 2.4f);
}
static float luminance(uint32_t rgb) {
    return 0.2126f * linear((rgb >> 16) & 255u)
         + 0.7152f * linear((rgb >> 8) & 255u)
         + 0.0722f * linear(rgb & 255u);
}
static float contrast(uint32_t a, uint32_t b) {
    const float x = luminance(a), y = luminance(b);
    return (fmaxf(x, y) + 0.05f) / (fminf(x, y) + 0.05f);
}
int main(void) {
    const uint32_t tint = 0x52718au;
    const UIMaterialPointer left = {0.18f, 0.56f, 1.0f}, right = {0.82f, 0.56f, 1.0f};
    const int materials[] = {UIMATERIAL_LIQUID_GLASS, UIMATERIAL_LIQUID_METAL};
    for (unsigned i = 0; i < sizeof materials / sizeof *materials; ++i) {
        const int m = materials[i];
        CHECK(UIMaterial_SurfacePointerRGB(m, 0.18f, 0.56f, tint, 0) ==
              UIMaterial_SurfaceRGB(m, 0.18f, 0.56f, tint));
        CHECK(luminance(UIMaterial_SurfacePointerRGB(m, 0.18f, 0.56f, tint, &left)) >
              luminance(UIMaterial_SurfacePointerRGB(m, 0.18f, 0.56f, tint, &right)) + 0.12f);
        CHECK(luminance(UIMaterial_SurfacePointerRGB(m, 0.82f, 0.56f, tint, &right)) >
              luminance(UIMaterial_SurfacePointerRGB(m, 0.82f, 0.56f, tint, &left)) + 0.12f);
    }
    float minimum = 100.0f;
    for (int dark = 0; dark <= 1; ++dark) {
        const UIAppearancePalette p = UIAppearance_GetPalette(dark);
        CHECK(UIAppearance_SampleVibrancy(p.paper, tint, 0.13f, 0.25f, 1) == p.paper);
        for (unsigned y = 0; y <= 8; ++y) for (unsigned x = 0; x <= 8; ++x) {
            for (uint32_t sample = 0; sample <= 0xffffffu; sample += 0xffffffu) {
                const uint32_t bg = UIAppearance_SampleVibrancy(p.paper, sample, x / 8.0f, y / 8.0f, 0);
                minimum = fminf(minimum, contrast(p.ink, bg));
                CHECK(contrast(p.ink, bg) >= 4.5f);
                CHECK(contrast(p.focus, bg) >= 3.0f);
            }
        }
    }
    printf("Pointer shifts both reflections; adaptive Vibrancy body-text contrast >= %.2f:1\n", minimum);
    return 0;
}
