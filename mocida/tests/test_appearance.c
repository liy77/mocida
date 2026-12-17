/* Shared style contract: no window or SDL initialization needed. */
#include <uikit/theme.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); return EXIT_FAILURE; } } while (0)

static double linear(uint32_t b) {
    const double v = (double)(b & 255u) / 255.0;
    return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}

static double lightness(uint32_t c) {
    return 0.2126 * linear(c >> 16) + 0.7152 * linear(c >> 8) + 0.0722 * linear(c);
}

static double contrast(uint32_t a, uint32_t b) {
    const double x = lightness(a), y = lightness(b);
    return (fmax(x, y) + 0.05) / (fmin(x, y) + 0.05);
}

int main(void) {
    for (int dark = 0; dark < 2; ++dark) {
        const UIAppearancePalette p = UIAppearance_GetPalette(dark);
        const UIColor paper = UITheme_ColorRGB(p.paper);
        UITheme theme;
        UITheme_FillForBackground(&theme, paper);
        CHECK(UIAppearance_DarkBackground(p.paper) == dark);
        CHECK(UITheme_PackRGB(theme.background) == p.paper);
        CHECK(UITheme_PackRGB(theme.onSurface) == p.ink);
        CHECK(UITheme_PackRGB(theme.primary) == p.accent);
        CHECK(theme.radius == UI_APPEARANCE_CONTROL_RADIUS);
        CHECK(theme.fontSizeMedium == UI_APPEARANCE_LABEL_SIZE);
        CHECK(contrast(p.ink, p.paper) >= 4.5);
        CHECK(contrast(p.ink, p.surface) >= 4.5);
        CHECK(contrast(p.muted, p.surface) >= 4.5);
        CHECK(contrast(p.onAccent, p.accent) >= 4.5);
        CHECK(contrast(p.onAccent, p.accentHover) >= 4.5);
        CHECK(contrast(p.onAccent, p.accentPressed) >= 4.5);
        CHECK(contrast(p.border, p.surface) >= 3.0);
        CHECK(contrast(p.border, p.paper) >= 3.0);
        CHECK(contrast(p.track, p.paper) >= 3.0);
        CHECK(contrast(p.focus, p.surface) >= 3.0);
        CHECK(contrast(p.switchOff, p.paper) >= 3.0);
        const int kinds[] = { UIMATERIAL_LIQUID_GLASS, UIMATERIAL_LIQUID_METAL };
        for (int i = 0; i < 2; ++i) {
            const int material = kinds[i];
            const uint32_t a = UIAppearance_SampleBackdrop(p.paper, material, 0.1f, 0.2f, 0);
            const uint32_t b = UIAppearance_SampleBackdrop(p.paper, material, 0.5f, 0.7f, 0);
            CHECK(a != b);
            CHECK(UIAppearance_SampleBackdrop(p.paper, material, 0.1f, 0.2f, 1) == p.paper);
            for (int y = 0; y < 16; ++y) {
                for (int x = 0; x < 16; ++x) {
                    const uint32_t bg = UIAppearance_SampleBackdrop(p.paper, material,
                        (x + 0.5f) / 16.0f, (y + 0.5f) / 16.0f, 0);
                    CHECK(contrast(p.ink, bg) >= 4.5);
                }
            }
        }
    }
    CHECK(UI_APPEARANCE_SLIDER_TRACK < UI_APPEARANCE_SLIDER_THUMB);
    CHECK(UI_APPEARANCE_SWITCH_WIDTH > UI_APPEARANCE_SWITCH_HEIGHT);
    CHECK(UI_APPEARANCE_SWITCH_HEIGHT <= UI_APPEARANCE_TOGGLE_ROW_HEIGHT);
    CHECK(UI_APPEARANCE_CONTROL_RADIUS < UI_APPEARANCE_TEXTFIELD_HEIGHT / 2);
    return EXIT_SUCCESS;
}
