#include <uikit/glass.h>
#include <uikit/material_metal.h>
#include <string.h>
#include <stdlib.h>

// =====================================================================
// Material helpers (pure logic — same on every platform)
// =====================================================================

UIBackdropMaterial UIBackdrop_FromString(const char* effect) {
    if (!effect || !effect[0]) return UI_BACKDROP_AUTO;

    // Case-insensitive compare against a known set. Hyphens and underscores
    // are treated the same so "mica-alt" and "mica_alt" both work. Colons,
    // slashes and dots also collapse to dashes so `method:liquid`,
    // `method/liquid`, `method.liquid` and `method-liquid` all map to the
    // same key.
    char buf[64];
    size_t n = 0;
    for (const char* p = effect; *p && n < sizeof(buf) - 1; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c == '_' || c == ':' || c == '/' || c == '.') c = '-';
        buf[n++] = c;
    }
    buf[n] = '\0';

    if (!strcmp(buf, "auto"))             return UI_BACKDROP_AUTO;
    if (!strcmp(buf, "none") ||
        !strcmp(buf, "off"))              return UI_BACKDROP_NONE;
    if (!strcmp(buf, "mica"))             return UI_BACKDROP_MICA;
    if (!strcmp(buf, "mica-alt"))         return UI_BACKDROP_MICA_ALT;
    if (!strcmp(buf, "acrylic"))          return UI_BACKDROP_ACRYLIC;
    if (!strcmp(buf, "acrylic-legacy"))   return UI_BACKDROP_ACRYLIC_LEGACY;
    if (!strcmp(buf, "metal") || !strcmp(buf, "liquid-metal") ||
        !strcmp(buf, "liquidmetal"))       return UI_BACKDROP_LIQUID_METAL;
    if (!strcmp(buf, "liquidglass") ||
        !strcmp(buf, "liquid") ||
        !strcmp(buf, "liquid-glass") ||
        !strcmp(buf, "glass") ||
        !strcmp(buf, "web-glass"))        return UI_BACKDROP_LIQUID_GLASS;
    // method:liquid (or method:liquid-glass) — explicit alias for the
    // macOS 26+ / iOS 26+ Liquid Glass material. Resolves to the same family
    // as effect:liquid, kept distinct so .mui authors can write
    //   Glass { method: "liquid", ... }
    // and still use effect: for the broader material picker.
    if (!strcmp(buf, "method-liquid") ||
        !strcmp(buf, "method-liquid-glass")) return UI_BACKDROP_LIQUID_GLASS;
    if (!strcmp(buf, "portable-vibrancy")) return UI_BACKDROP_PORTABLE_VIBRANCY;
    // Bare "vibrancy" / "frost" aliases — useful on web where the in-app
    // simulation is the only path and authors want a short token.
    if (!strcmp(buf, "vibrancy") ||
        !strcmp(buf, "vibrancy-sidebar")) return UI_BACKDROP_VIBRANCY_SIDEBAR;
    if (!strcmp(buf, "vibrancy-header"))  return UI_BACKDROP_VIBRANCY_HEADER;
    if (!strcmp(buf, "vibrancy-menu"))    return UI_BACKDROP_VIBRANCY_MENU;
    if (!strcmp(buf, "vibrancy-popover")) return UI_BACKDROP_VIBRANCY_POPOVER;
    if (!strcmp(buf, "vibrancy-hud"))     return UI_BACKDROP_VIBRANCY_HUD;
    if (!strcmp(buf, "frost") ||
        !strcmp(buf, "frosted"))          return UI_BACKDROP_ACRYLIC;
    if (!strcmp(buf, "kde-window"))       return UI_BACKDROP_KDE_BLUR_WINDOW;
    if (!strcmp(buf, "kde-region") ||
        !strcmp(buf, "kde-blur"))         return UI_BACKDROP_KDE_BLUR_REGION;

    return UI_BACKDROP_AUTO;
}

uint32_t UIBackdropMaterial_SupportedProps(UIBackdropMaterial m) {
    switch (m) {
        case UI_BACKDROP_MICA:
        case UI_BACKDROP_MICA_ALT:
            return UI_GLASS_PROP_TINT;

        case UI_BACKDROP_ACRYLIC:
        case UI_BACKDROP_ACRYLIC_LEGACY:
            return UI_GLASS_PROP_TINT | UI_GLASS_PROP_BLUR | UI_GLASS_PROP_NOISE;

        case UI_BACKDROP_LIQUID_METAL:
            return UI_GLASS_PROP_TINT;

        case UI_BACKDROP_LIQUID_GLASS:
            // In-app / web simulation paints blur + refraction + light grain.
            return UI_GLASS_PROP_TINT | UI_GLASS_PROP_BLUR
                 | UI_GLASS_PROP_REFRACTION | UI_GLASS_PROP_NOISE;

        case UI_BACKDROP_VIBRANCY_SIDEBAR:
        case UI_BACKDROP_VIBRANCY_HEADER:
        case UI_BACKDROP_VIBRANCY_MENU:
        case UI_BACKDROP_VIBRANCY_POPOVER:
            return UI_GLASS_PROP_STATE | UI_GLASS_PROP_TINT
                 | UI_GLASS_PROP_BLUR | UI_GLASS_PROP_NOISE;

        case UI_BACKDROP_VIBRANCY_HUD:
            return UI_GLASS_PROP_STATE | UI_GLASS_PROP_TINT
                 | UI_GLASS_PROP_BLUR | UI_GLASS_PROP_NOISE;

        case UI_BACKDROP_KDE_BLUR_WINDOW:
        case UI_BACKDROP_KDE_BLUR_REGION:
            return UI_GLASS_PROP_TINT | UI_GLASS_PROP_BLUR;

        case UI_BACKDROP_NONE:
        case UI_BACKDROP_AUTO:
        default:
            // The in-app fallback understands everything it can paint.
            return UI_GLASS_PROP_TINT | UI_GLASS_PROP_BLUR | UI_GLASS_PROP_NOISE;
    }
}

int UIBackdropMaterial_IsWindowWide(UIBackdropMaterial m) {
    return m == UI_BACKDROP_MICA
        || m == UI_BACKDROP_MICA_ALT
        || m == UI_BACKDROP_KDE_BLUR_WINDOW;
}

// =====================================================================
// UIGlass widget (mirrors UIStack, plus the glass styling fields)
// =====================================================================

UIGlass* UIGlass_Create(UIBackdropMaterial material) {
    UIGlass* g = (UIGlass*)calloc(1, sizeof(UIGlass));
    if (!g) return NULL;
    g->__widget_type = UI_WIDGET_GLASS;
#if defined(MOCIDA_WEB)
    // No OS window-wide materials in the browser — map them to liquid glass so
    // Glass{} still frosts in-canvas content via the WebGL simulation.
    if (material == UI_BACKDROP_AUTO ||
        material == UI_BACKDROP_MICA ||
        material == UI_BACKDROP_MICA_ALT ||
        material == UI_BACKDROP_KDE_BLUR_WINDOW) {
        material = UI_BACKDROP_LIQUID_GLASS;
    }
#endif
    g->material      = material;
    g->radius        = 0.0f;
    g->tint          = (UIColor){ 255, 255, 255, 1.0f };
    g->tintOpacity   = 0.5f;
    g->thickness     = UI_GLASS_REGULAR;
    g->refraction    = 0.0f;
    g->blurPx        = 16.0f;
    g->noise         = 0.0f;
    g->vibrancyState = UI_VIBRANCY_ACTIVE;
    g->orientation   = 0; // vertical
    g->spacing       = 8.0f;

    // Material-tuned defaults (setters / MUI props still override). Tuned so
    // the in-app + web simulation of each type reads differently — liquid has
    // refraction + lighter tint, acrylic is grainier, vibrancy sits between.
    switch (material) {
        case UI_BACKDROP_LIQUID_METAL:
            g->blurPx      = 0.0f;
            g->tint        = (UIColor){ 233, 236, 240, 1.0f };
            g->tintOpacity = 1.0f;
            break;
        case UI_BACKDROP_LIQUID_GLASS:
            g->blurPx      = 8.0f;
            g->refraction  = 0.75f;
            g->tintOpacity = 0.16f;
            g->noise       = 0.02f;
            break;
        case UI_BACKDROP_ACRYLIC:
        case UI_BACKDROP_ACRYLIC_LEGACY:
            g->blurPx      = 28.0f;
            g->tintOpacity = 0.42f;
            g->noise       = 0.18f;
            break;
        case UI_BACKDROP_VIBRANCY_SIDEBAR:
            g->blurPx = 20.0f; g->tintOpacity = 0.38f; g->noise = 0.04f; break;
        case UI_BACKDROP_VIBRANCY_HEADER:
            g->blurPx = 18.0f; g->tintOpacity = 0.34f; g->noise = 0.04f; break;
        case UI_BACKDROP_VIBRANCY_MENU:
        case UI_BACKDROP_VIBRANCY_POPOVER:
            g->blurPx = 22.0f; g->tintOpacity = 0.40f; g->noise = 0.05f; break;
        case UI_BACKDROP_VIBRANCY_HUD:
            g->blurPx = 26.0f; g->tintOpacity = 0.48f; g->noise = 0.16f; break;
        case UI_BACKDROP_KDE_BLUR_REGION:
            g->blurPx = 20.0f; g->tintOpacity = 0.35f; break;
        default:
            break;
    }

    g->items = UIChildren_Create(16);
    if (!g->items) { free(g); return NULL; }
    return g;
}

static unsigned g_pointerLitGlass;
int UIGlass__HasPointerLight(void) { return g_pointerLitGlass != 0; }
UIGlass* UIGlass_SetPointerLight(UIGlass* g, int enabled) {
    if (g) {
        if (enabled && !g->pointerLight) ++g_pointerLitGlass;
        if (!enabled && g->pointerLight) --g_pointerLitGlass;
        g->pointerLight = enabled != 0;
        if (!enabled) {
            g->lightCaptured = 0;
            g->light.strength = 0.0f;
        }
    }
    return g;
}
UIGlass* UIGlass_SetRadius(UIGlass* g, float radius) {
    if (g) g->radius = radius;
    return g;
}

UIGlass* UIGlass_SetMetalPreset(UIGlass* g, const char* preset) {
    if (!g || g->material != UI_BACKDROP_LIQUID_METAL || !preset) return g;
    UIMetalPreset value;
    if (!strcmp(preset,"chrome")) value=UI_METAL_CHROME;
    else if (!strcmp(preset,"gold")) value=UI_METAL_GOLD;
    else if (!strcmp(preset,"gunmetal")) value=UI_METAL_GUNMETAL;
    else if (!strcmp(preset,"rose")) value=UI_METAL_ROSE;
    else return g;
    g->metalPreset=value;
    const uint32_t tint=UIMetal_Preset(value).tint;
    const float alpha=g->tint.a;
    g->tint=(UIColor){ tint>>16, (tint>>8)&255u, tint&255u, alpha };
    return g;
}

UIGlass* UIGlass_SetTint(UIGlass* g, UIColor tint) {
    if (g) g->tint = tint;
    return g;
}

UIGlass* UIGlass_SetTintOpacity(UIGlass* g, float opacity) {
    if (g) g->tintOpacity = opacity;
    return g;
}

UIGlass* UIGlass_SetThickness(UIGlass* g, UIGlassThickness thickness) {
    if (g) g->thickness = thickness;
    return g;
}

UIGlass* UIGlass_SetBlur(UIGlass* g, float px) {
    if (g) g->blurPx = px;
    return g;
}

UIGlass* UIGlass_SetRefraction(UIGlass* g, float refraction) {
    if (g) g->refraction = refraction;
    return g;
}

UIGlass* UIGlass_SetNoise(UIGlass* g, float noise) {
    if (g) g->noise = noise;
    return g;
}

UIGlass* UIGlass_SetVibrancyState(UIGlass* g, UIVibrancyState state) {
    if (g) g->vibrancyState = state;
    return g;
}

UIGlass* UIGlass_SetOrientation(UIGlass* g, int horizontal) {
    if (g) g->orientation = horizontal ? 1 : 0;
    return g;
}

UIGlass* UIGlass_SetSpacing(UIGlass* g, float spacing) {
    if (g) g->spacing = spacing;
    return g;
}

UIGlass* UIGlass_SetAlign(UIGlass* g, int align) {
    if (g) g->align = align;
    return g;
}

UIGlass* UIGlass_SetJustify(UIGlass* g, int justify) {
    if (g) g->justify = justify;
    return g;
}

UIGlass* UIGlass_SetPadding(UIGlass* g, float l, float t, float r, float b) {
    if (!g) return g;
    g->paddingLeft   = l;
    g->paddingTop    = t;
    g->paddingRight  = r;
    g->paddingBottom = b;
    return g;
}

UIGlass* UIGlass_SetFreeLayout(UIGlass* g, int enabled) {
    if (g) g->freeLayout = enabled ? 1 : 0;
    return g;
}

int UIGlass_AddItem(UIGlass* g, UIWidget* item) {
    if (!g || !item) return 0;
    return UIChildren_Add(g->items, item);
}

void UIGlass_GetContentSize(UIGlass* g, float* outW, float* outH) {
    float w = 0.0f, h = 0.0f;
    if (g && g->items) {
        for (int i = 0; i < g->items->count; i++) {
            UIWidget* it = g->items->children[i];
            if (!it || !it->visible) continue;
            const float iw = it->width  ? *it->width  : 0.0f;
            const float ih = it->height ? *it->height : 0.0f;
            if (g->orientation == 1) {        // horizontal
                w += iw + (w > 0 ? g->spacing : 0.0f);
                if (ih > h) h = ih;
            } else {                          // vertical
                h += ih + (h > 0 ? g->spacing : 0.0f);
                if (iw > w) w = iw;
            }
        }
        w += g->paddingLeft + g->paddingRight;
        h += g->paddingTop  + g->paddingBottom;
    }
    if (outW) *outW = w;
    if (outH) *outH = h;
}

void UIGlass_Destroy(UIGlass* g) {
    if (!g) return;
    if (g->pointerLight) --g_pointerLitGlass;
    if (g->items) UIChildren_Destroy(g->items);
    free(g);
}

// ---- global glass controls (live) ----
static int   g_glassGlobalEnabled   = -1;
static float g_glassGlobalBlurScale = 1.0f;
static float g_glassGlobalTintScale = 1.0f;

void  UIGlass_SetGlobalEnabled(int on)         { g_glassGlobalEnabled = on ? 1 : 0; }
int UIGlass_GetGlobalEnabled(void) {
    /* Resolve the startup preference once. The live switch still wins. */
    if (g_glassGlobalEnabled < 0) {
        const char* reduce = getenv("MOCIDA_REDUCE_TRANSPARENCY");
        g_glassGlobalEnabled = !(reduce && strcmp(reduce, "1") == 0);
    }
    return g_glassGlobalEnabled;
}
void  UIGlass_SetGlobalBlurScale(float scale)  { g_glassGlobalBlurScale = (scale < 0.0f) ? 0.0f : scale; }
float UIGlass_GetGlobalBlurScale(void)         { return g_glassGlobalBlurScale; }
void  UIGlass_SetGlobalTintScale(float scale)  { g_glassGlobalTintScale = (scale < 0.0f) ? 0.0f : scale; }
float UIGlass_GetGlobalTintScale(void)         { return g_glassGlobalTintScale; }
