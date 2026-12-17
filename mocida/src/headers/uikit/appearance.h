#ifndef MOCIDA_UIKIT_APPEARANCE_H
#define MOCIDA_UIKIT_APPEARANCE_H

/* Mocida's shared desktop control appearance, independent of SDL/OS APIs.
 * Render hosts supply the widget states and input semantics; these are only
 * the paints and logical dimensions. Do not add ornamental title strips. */
#include <stdint.h>
#include <uikit/material.h>
#include <stdlib.h>
#include <string.h>

enum {
    UI_APPEARANCE_CONTROL_RADIUS = 10,
    UI_APPEARANCE_PANEL_RADIUS = 18,
    UI_APPEARANCE_GAP = 12,
    UI_APPEARANCE_BUTTON_HEIGHT = 36,
    UI_APPEARANCE_TEXTFIELD_HEIGHT = 36,
    UI_APPEARANCE_SLIDER_HEIGHT = 36,
    UI_APPEARANCE_TOGGLE_ROW_HEIGHT = 28,
    UI_APPEARANCE_TEXT_LINE_PADDING = 8,
    UI_APPEARANCE_TEXT_LINE_MIN = 24,
    UI_APPEARANCE_INPUT_INSET = 12,
    UI_APPEARANCE_LABEL_SIZE = 15,
    UI_APPEARANCE_BUTTON_SIZE = 14,
    UI_APPEARANCE_SLIDER_TRACK = 4,
    UI_APPEARANCE_SLIDER_THUMB = 18,
    UI_APPEARANCE_SWITCH_WIDTH = 40,
    UI_APPEARANCE_SWITCH_HEIGHT = 24,
    UI_APPEARANCE_FOCUS_WIDTH = 2,
    UI_APPEARANCE_SWITCH_INSET = 3
};

/* Opaque sRGB, packed 0xRRGGBB. Keep text/focus/selection checked against
 * their actual surfaces, not the accent in isolation. */
typedef struct UIAppearancePalette {
    uint32_t paper, surface, ink, muted;
    uint32_t accent, onAccent, accentHover, accentPressed;
    uint32_t border, track, knob, focus;
    uint32_t materialTint, switchOff, disabledBackground, disabledText;
} UIAppearancePalette;

static inline UIAppearancePalette UIAppearance_GetPalette(int dark) {
    const UIAppearancePalette light = {
        0xf5f7fau, 0xffffffu, 0x182436u, 0x52627au,
        0x2d56beu, 0xffffffu, 0x3b64c9u, 0x2348a8u,
        0x7786a0u, 0x7e8ca5u, 0xffffffu, 0x315fd4u,
        0xe3ebf7u, 0x7889a5u, 0xe1e7f1u, 0x566580u
    };
    const UIAppearancePalette night = {
        0x0f1723u, 0x202c40u, 0xf1f5fbu, 0xa8b9d0u,
        0x8aaaffu, 0x0d1a34u, 0xa0baffu, 0x7496f1u,
        0x7788a5u, 0x71829eu, 0xf7faffu, 0x90b3ffu,
        0x1c2b42u, 0x61728fu, 0x2d3a52u, 0xa3b3cdu
    };
    return dark ? night : light;
}

/* Choose contrasting defaults for an authored opaque window color. */
static inline int UIAppearance_DarkBackground(uint32_t rgb) {
    const unsigned r = (rgb >> 16) & 255u, g = (rgb >> 8) & 255u, b = rgb & 255u;
    return 2126u * r + 7152u * g + 722u * b < 1280000u;
}

/* Same portable wallpaper recipe behind native controls and the SDL scene.
 * It never samples desktop pixels or makes the window transparent. */
static inline uint32_t UIAppearance_SampleVibrancy(uint32_t paper, uint32_t tint,
                                                   float u, float v, int reduced) {
    if (reduced) return paper & 0xffffffu;
    const int dark = UIAppearance_DarkBackground(paper);
    const UIAppearancePalette p = UIAppearance_GetPalette(dark);
    /* Bound tint and a restrained light pool so existing palette ink keeps
       contrast even when the author supplied a very bright or dark tint. */
    const uint32_t neutral = UIMaterial_MixRGB(p.surface, paper, 0.12f);
    const uint32_t accented = UIMaterial_MixRGB(neutral, tint, dark ? 0.17f : 0.16f);
    const float pool = UIMaterial_Glint((UIMaterial_Unit(u) - 0.31f) * 1.35f)
                     * UIMaterial_Glint((UIMaterial_Unit(v) - 0.22f) * 1.68f);
    return UIMaterial_MixRGB(accented, dark ? 0x455875u : 0xfafdffu, pool * 0.22f);
}

static inline uint32_t UIAppearance_SampleBackdrop(uint32_t paper, int material,
                                                    float u, float v, int reduced) {
    if (material == UIMATERIAL_VIBRANCY)
        return UIAppearance_SampleVibrancy(paper, UIAppearance_GetPalette(
            UIAppearance_DarkBackground(paper)).materialTint, u, v, reduced);
    if (reduced || (material != UIMATERIAL_LIQUID_GLASS && material != UIMATERIAL_LIQUID_METAL))
        return paper & 0xffffffu;
    const int dark = UIAppearance_DarkBackground(paper);
    const UIAppearancePalette palette = UIAppearance_GetPalette(dark);
    const float tintOpacity = material == UIMATERIAL_LIQUID_METAL
        ? (dark ? 0.27f : 0.54f) : 0.86f;
    return UIMaterial_SampleRGB(material, u, v, palette.materialTint, paper, tintOpacity, 0);
}

/* Read at host construction, not during drawing. System appearance is an
 * escape hatch for platform control painting, not a backend selector. */
static inline int UIAppearance_UsesSystem(void) {
#if defined(_MSC_VER)
    char option[7];
    size_t size = 0;
    return getenv_s(&size, option, sizeof(option), "MOCIDA_UI_APPEARANCE") == 0
        && size == sizeof(option) && strcmp(option, "system") == 0;
#else
    const char* option = getenv("MOCIDA_UI_APPEARANCE");
    return option && strcmp(option, "system") == 0;
#endif
}

#endif
