/* No SDL, display server, or native host required. Exercise the shared recipes
 * in Release builds as well: a disabled assert must never mask a regression. */
#include <uikit/material.h>
#include <uikit/material_glass.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); return EXIT_FAILURE; } } while (0)

static int delta(uint32_t a, uint32_t b) {
    int max = 0;
    for (int i = 0; i < 24; i += 8) {
        int d = abs((int)((a >> i) & 255u) - (int)((b >> i) & 255u));
        if (d > max) max = d;
    }
    return max;
}

int main(void) {
    const uint32_t tint = 0x202c40u;
    const uint32_t back = 0x8042b6u;
    /* Glass bends detail only inside a bounded rim. Keep zero controls
     * exact and ensure the extra rim knots never fold or invert the mesh. */
    const float band = UIMaterial_GlassEdgeBand(240.0f, 112.0f);
    CHECK(band == 18.0f);
    CHECK(UIMaterial_GlassEdgeBand(40.0f, 20.0f) < band);
    CHECK(UIMaterial_GlassEdgeShift(0.0f, band, 0.0f) == 0.0f);
    CHECK(UIMaterial_GlassEdgeShift(band, band, 1.0f) == 0.0f);
    CHECK(UIMaterial_GlassEdgeShift(band * 2.0f, band, 1.0f) == 0.0f);
    CHECK(UIMaterial_GlassEdgeShift(0.0f, band, 1.0f) >
          UIMaterial_GlassEdgeShift(band * 0.5f, band, 1.0f));
    CHECK(UIMaterial_GlassEdgeShift(0.0f, band, 1.0f) < band * 0.5f);
    for (int j = 1; j <= 8; ++j)
        CHECK(UIMaterial_GlassMeshAxis(j, 8, 240.0f, band) >
              UIMaterial_GlassMeshAxis(j - 1, 8, 240.0f, band));
    CHECK(UIMaterial_GlassMeshAxis(2, 8, 240.0f, band) == band);
    CHECK(UIMaterial_GlassMeshAxis(6, 8, 240.0f, band) == 240.0f - band);
    CHECK(UIMaterial_MixRGB(0xff0099u, 0x00ff66u, 0.5f) == 0x808080u);
    CHECK(UIMaterial_MixRGB(0xffffffu, 0u, 0.0f) == 0xffffffu);
    CHECK(UIMaterial_MixRGB(0u, 0xffffffu, 1.0f) == 0xffffffu);
    CHECK(UIMaterial_SampleRGB(0, 0, 0, tint, back, 0.5f, 0) == tint);
    const int recipes[] = { UIMATERIAL_LIQUID_GLASS, UIMATERIAL_LIQUID_METAL };
    for (int i = 0; i < 2; ++i) {
        const int m = recipes[i];
        CHECK(UIMaterial_SampleRGB(m, 0, 0, tint, back, 0.0f, 0) == back);
        CHECK(UIMaterial_SampleRGB(m, 0, 0, tint, back, 0.5f, 1) == tint);
        CHECK(UIMaterial_SampleRGB(m, -2, 8, tint, back, 3.0f, 0)
              == UIMaterial_SurfaceRGB(m, 0, 1, tint));
        /* The upper edge is not a constant horizontal highlight. Its
         * reflection fades smoothly into the body rather than stepping. */
        uint32_t first = UIMaterial_SurfaceRGB(m, 0, 0, tint);
        int span = 0;
        for (int x = 0; x <= 64; ++x) {
            const float u = (float)x / 64.0f;
            uint32_t prev = UIMaterial_SurfaceRGB(m, u, 0, tint);
            if (delta(first, prev) > span) span = delta(first, prev);
            for (int y = 1; y <= 512; ++y) {
                uint32_t col = UIMaterial_SurfaceRGB(m, u, (float)y / 512.0f, tint);
                CHECK((col >> 24) == 0);
                CHECK(delta(col, prev) <= 8);
                prev = col;
            }
        }
        CHECK(span > (m == UIMATERIAL_LIQUID_METAL ? 100 : 20));
    }
    return EXIT_SUCCESS;
}
