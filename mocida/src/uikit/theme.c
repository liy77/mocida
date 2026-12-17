#include <uikit/theme.h>

static UITheme g_theme;
static int g_themeInited;

static void Fill(UITheme* out, int dark) {
    const UIAppearancePalette p = UIAppearance_GetPalette(dark);
    out->primary = UITheme_ColorRGB(p.accent);
    out->onPrimary = UITheme_ColorRGB(p.onAccent);
    out->surface = UITheme_ColorRGB(p.surface);
    out->onSurface = UITheme_ColorRGB(p.ink);
    out->background = UITheme_ColorRGB(p.paper);
    out->border = UITheme_ColorRGB(p.border);
    out->success = UITheme_ColorRGB(dark ? 0x60c89du : 0x227a52u);
    out->warning = UITheme_ColorRGB(dark ? 0xf1c675u : 0x915d12u);
    out->danger = UITheme_ColorRGB(dark ? 0xffa29du : 0xaf2834u);
    out->disabled = UITheme_ColorRGB(p.disabledText);
    out->radius = UI_APPEARANCE_CONTROL_RADIUS;
    out->spacing = UI_APPEARANCE_GAP;
    out->fontSizeSmall = 12.0f;
    out->fontSizeMedium = UI_APPEARANCE_LABEL_SIZE;
    out->fontSizeLarge = 24.0f;
}

void UITheme_FillLight(UITheme* out) {
    if (out) Fill(out, 0);
}

void UITheme_FillDark(UITheme* out) {
    if (out) Fill(out, 1);
}

void UITheme_FillForBackground(UITheme* out, UIColor background) {
    if (!out) return;
    Fill(out, UIAppearance_DarkBackground(UITheme_PackRGB(background)));
    out->background = background;
}

const UITheme* UITheme_GetGlobal(void) {
    if (!g_themeInited) {
        Fill(&g_theme, 0);
        g_themeInited = 1;
    }
    return &g_theme;
}

void UITheme_SetGlobal(const UITheme* t) {
    if (!t) return;
    g_theme = *t;
    g_themeInited = 1;
}
