#include <uikit/theme.h>

static UITheme g_theme;
static int     g_themeInited = 0;

static void EnsureInited(void) {
    if (g_themeInited) return;
    UITheme_FillLight(&g_theme);
    g_themeInited = 1;
}

void UITheme_FillLight(UITheme* out) {
    if (!out) return;
    out->primary    = (UIColor){ 0, 102, 214, 1.0f };
    out->onPrimary  = (UIColor){ 255, 255, 255, 1.0f };
    out->surface    = (UIColor){ 255, 255, 255, 1.0f };
    out->onSurface  = (UIColor){ 28, 28, 30, 1.0f };
    out->background = (UIColor){ 245, 245, 247, 1.0f };
    out->border     = (UIColor){ 198, 198, 200, 1.0f };
    out->success    = (UIColor){ 34, 197, 94, 1.0f };
    out->warning    = (UIColor){ 250, 204, 21, 1.0f };
    out->danger     = (UIColor){ 239, 68, 68, 1.0f };
    out->disabled   = (UIColor){ 148, 163, 184, 1.0f };
    out->radius     = 10.0f;
    out->spacing    = 8.0f;
    out->fontSizeSmall  = 12.0f;
    out->fontSizeMedium = 16.0f;
    out->fontSizeLarge  = 24.0f;
}

void UITheme_FillDark(UITheme* out) {
    if (!out) return;
    out->primary    = (UIColor){ 0, 104, 214, 1.0f };
    out->onPrimary  = (UIColor){ 255, 255, 255, 1.0f };
    out->surface    = (UIColor){ 40, 40, 43, 1.0f };
    out->onSurface  = (UIColor){ 245, 245, 247, 1.0f };
    out->background = (UIColor){ 28, 28, 30, 1.0f };
    out->border     = (UIColor){ 58, 58, 60, 1.0f };
    out->success    = (UIColor){ 74, 222, 128, 1.0f };
    out->warning    = (UIColor){ 253, 224, 71, 1.0f };
    out->danger     = (UIColor){ 248, 113, 113, 1.0f };
    out->disabled   = (UIColor){ 100, 116, 139, 1.0f };
    out->radius     = 10.0f;
    out->spacing    = 8.0f;
    out->fontSizeSmall  = 12.0f;
    out->fontSizeMedium = 16.0f;
    out->fontSizeLarge  = 24.0f;
}

const UITheme* UITheme_GetGlobal(void) {
    EnsureInited();
    return &g_theme;
}

void UITheme_SetGlobal(const UITheme* t) {
    if (!t) return;
    g_theme = *t;
    g_themeInited = 1;
}
