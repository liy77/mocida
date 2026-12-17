#include "platform.h"
#include <uikit/icon_names.h>
#include "web_input.h"
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
#include "webview_win32.h"
#endif
#include "material_region.h"
#include <string.h>

/* The only public native entry points are always available, including
 * configurations built without a native host. They never initialize SDL. */
const char *UINative_Backend(void) {
#if defined(MOCIDA_NATIVE_WIN32)
    return "win32";
#elif defined(MOCIDA_NATIVE_APPKIT)
    return "appkit";
#elif defined(MOCIDA_NATIVE_GTK)
    return "gtk3";
#else
    return "none";
#endif
}

int UINative_VideoAvailable(void) {
#if defined(MOCIDA_NATIVE_GTK_VIDEO) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_WIN32)
    return 1;
#else
    return 0;
#endif
}

int UINative_WebViewAvailable(void) {
#if defined(MOCIDA_NATIVE_WEBVIEW_WIN32)
    return mocida_win_webview_available();
#elif defined(MOCIDA_NATIVE_WEBVIEW_GTK) || defined(MOCIDA_NATIVE_WEBVIEW_APPKIT)
    return 1;
#else
    return 0;
#endif
}

const char *UINative_IconFallbackKey(const char *symbol) {
    return mocida_icon_builtin(symbol);
}

static int valid_system_symbol(const char *s) {
#if defined(MOCIDA_NATIVE_APPKIT)
    if (!s || !*s || strlen(s) > 128 || *s == '.') return 0;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
              (*s >= '0' && *s <= '9') || *s == '.' || *s == '_' || *s == '-')) return 0;
    return 1;
#else
    (void)s;
    return 0;
#endif
}

static int ascii_alnum(unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= 'a' && ch <= 'z');
}

static int ascii_hex(unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F') ||
           (ch >= 'a' && ch <= 'f');
}

int UINative_LinkUrlAllowed(const char *url) {
    if (!url) return 0;
    size_t n = 0;
    for (; url[n]; ++n) {
        const unsigned char ch = (unsigned char)url[n];
        if (n >= 2048 || ch < 33 || ch > 126 || ch == '\\' || ch == '"' ||
            ch == '<' || ch == '>' || ch == 96) return 0;
    }
    const char *p = url;
    const char *scheme = "http";
    for (int i = 0; i < 4; ++i, ++p) {
        if ((*p | 0x20) != scheme[i]) return 0;
    }
    if ((*p | 0x20) == 's') ++p;
    if (strncmp(p, "://", 3) != 0) return 0;
    p += 3;
    const char *host = p;
    if (*p == '[') {
        int colons = 0;
        for (++p; *p && *p != ']'; ++p) {
            if (*p == ':') ++colons;
            else if (*p != '.' && !ascii_hex((unsigned char)*p)) return 0;
        }
        if (*p != ']' || colons < 2) return 0;
        ++p;
    } else {
        for (;;) {
            if (!ascii_alnum((unsigned char)*p)) return 0;
            int length = 0;
            do {
                if (++length > 63) return 0;
                ++p;
            } while (ascii_alnum((unsigned char)*p) || *p == '-');
            if (p[-1] == '-') return 0;
            if (*p != '.') break;
            ++p;
            /* RFC-style rooted DNS names are allowed; empty intermediate labels aren't. */
            if (!*p || strchr(":/?#", *p)) break;
        }
        if (p - host > 253) return 0;
    }
    if (*p == ':') {
        int port = 0;
        if (*++p < '0' || *p > '9') return 0;
        do {
            port = port * 10 + (*p++ - '0');
            if (port > 65535) return 0;
        } while (*p >= '0' && *p <= '9');
        if (!port) return 0;
    }
    return !*p || strchr("/?#", *p) != NULL;
}

int UINative_OpenLink(const char *url) {
#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK)
    return UINative_LinkUrlAllowed(url) && mocida_native_platform_open_link(url);
#else
    (void)url;
    return 0;
#endif
}

static int valid_utf8(const char *text) {
    const unsigned char *s = (const unsigned char *)text;
    if (!s) return 1; /* NULL is an empty label. */
    while (*s) {
        const unsigned char first = *s++;
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return 0;
        if ((first == 0xe0 && *s < 0xa0) || (first == 0xed && *s >= 0xa0) ||
            (first == 0xf0 && *s < 0x90) || (first == 0xf4 && *s >= 0x90))
            return 0;
        int n = first < 0xe0 ? 1 : (first < 0xf0 ? 2 : 3);
        while (n-- > 0) {
            if ((*s++ & 0xc0) != 0x80) return 0;
        }
    }
    return 1;
}

int UINative_ImageSize(const char *path, int32_t *width, int32_t *height) {
    if (!width || !height || width == height) return 0;
    *width = *height = 0;
#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK)
    int32_t w = 0, h = 0;
    if (!path || !*path || !valid_utf8(path) ||
        !mocida_native_image_size(path, &w, &h) ||
        w < 1 || h < 1 || w > MOCIDA_IMAGE_MAX_SIDE || h > MOCIDA_IMAGE_MAX_SIDE ||
        (int64_t)w * h > MOCIDA_IMAGE_MAX_PIXELS)
        return 0;
    *width = w;
    *height = h;
    return 1;
#else
    (void)path;
    return 0;
#endif
}

int mocida_native_valid_tabs(const UINativeControl *c, const UINativeContainerInfo *info) {
    if (!info || info->parent != -1 || info->contentHeight || !info->items ||
        info->itemCount < UI_NATIVE_TABS_MIN || info->itemCount > UI_NATIVE_TABS_MAX ||
        c->minimum != 0 || c->maximum != info->itemCount - 1 ||
        c->value < 0 || c->value >= info->itemCount) return 0;
    for (int j = 0; j < info->itemCount; ++j) {
        const char *label = info->items[j];
        if (!label || !*label || !valid_utf8(label) ||
            strpbrk(label, "\r\n") || strlen(label) > 256) return 0;
    }
    return 1;
}
static int valid_view(const UINativeView *v, const UINativeContainerInfo *info,
                      const UINativeSurface *surface, const UINativeCanvasBinding *canvases) {
    if (!v || !v->controls || v->count < 1 || v->count > 1024 ||
        v->width < 1 || v->width > 32767 || v->height < 1 || v->height > 32767 ||
        v->minWidth < 0 || v->minWidth > v->width ||
        v->minHeight < 0 || v->minHeight > v->height ||
        (v->flags & ~(UI_NATIVE_DARK | UI_NATIVE_PROBE | UI_NATIVE_HIDDEN)) ||
        v->material < UI_NATIVE_MATERIAL_NONE || v->material > UI_NATIVE_MATERIAL_VIBRANCY ||
        v->fontCount < 0 || v->fontCount > MOCIDA_FONT_COUNT_MAX || (v->fontCount && !v->fonts) ||
        !valid_utf8(v->title))
        return 0;

    if (surface && (!info || surface->index < 0 || surface->index >= v->count ||
        v->controls[surface->index].kind != UI_NATIVE_SURFACE ||
        !surface->onAttach || !surface->onSize || !surface->onDetach))
        return 0;

    for (int i = 0; i < v->fontCount; ++i) {
        const UINativeFont *f = &v->fonts[i];
        if (!f->family || !*f->family || !valid_utf8(f->family) ||
            !f->path || !*f->path || !valid_utf8(f->path)) return 0;
        for (int j = 0; j < i; ++j)
            if (strcmp(f->family, v->fonts[j].family) == 0) return 0;
    }
    int dialogs = 0, popups = 0, regions = 0, videos = 0, icons = 0;
    int gradients = 0;
    for (int i = 0; i < v->count; ++i) {
        const UINativeControl *c = &v->controls[i];
        const int region = c->kind == UI_NATIVE_MATERIAL_REGION;
        const int video = c->kind == UI_NATIVE_VIDEO;
        const int icon = c->kind == UI_NATIVE_ICON;
        const int canvas = c->kind == UI_NATIVE_CANVAS;
        if (canvas != !!(canvases && canvases[i].paint)) return 0;
        const int layer = c->kind == UI_NATIVE_RECTANGLE || c->kind == UI_NATIVE_MOUSE_AREA || canvas;
        const int isSurface = surface && i == surface->index;
        if ((!region && !layer && !isSurface && !video && !icon && c->kind != UI_NATIVE_TEXTAREA && c->kind != UI_NATIVE_GESTURE &&
             c->kind != UI_NATIVE_FILE_DROP && c->kind != UI_NATIVE_WEBVIEW && c->kind != UI_NATIVE_RADIO &&
             c->kind != UI_NATIVE_LINK &&
             !(info && (c->kind == UI_NATIVE_TABS_DYNAMIC || c->kind == UI_NATIVE_DIALOG ||
                        c->kind == UI_NATIVE_POPUP)) &&
             (c->kind < UI_NATIVE_TEXT ||
               c->kind > (info ? UI_NATIVE_SEGMENTED_SYSTEM_GLASS : UI_NATIVE_CHECKBOX))) ||
            (region && (++regions > UI_NATIVE_MATERIAL_REGION_LIMIT ||
                        !mocida_native_valid_region(c) || !mocida_native_valid_region_underlay(v, i) ||
                        (info && info[i].parent != -1))) ||
            c->x < 0 || c->x > 32767 || c->y < 0 || c->y > 32767 ||
            c->width < 1 || c->width > 32767 || c->height < 1 || c->height > 32767 ||
            c->fontSize < 0 || c->fontSize > 512 || !valid_utf8(c->text) ||
            !valid_utf8(c->fontFamily) || (c->fontFamily && !*c->fontFamily) ||
            (c->textColor && !icon && ((!region && c->kind != UI_NATIVE_TEXT && c->kind != UI_NATIVE_RECTANGLE) ||
                              (c->textColor >> 24) != 255)) ||
            (layer && info && info[i].parent != -1) ||
            (c->kind == UI_NATIVE_RECTANGLE && (!c->textColor || c->minimum < 0 || c->minimum > 32 ||
                c->value < UI_NATIVE_SHAPE_SOLID || c->value > UI_NATIVE_SHAPE_DIAGONAL_ALT ||
                (c->value != UI_NATIVE_SHAPE_SOLID &&
                 (++gradients > UI_NATIVE_SHAPE_GRADIENT_LIMIT || c->maximum < 0 || c->maximum > 0xffffff)))) ||
            (c->kind == UI_NATIVE_MOUSE_AREA && ((c->maximum & ~UI_NATIVE_MOUSE_EVENTS_MASK) ||
                (c->value != 0 && c->value != UI_NATIVE_MOUSE_COORDINATES))) ||
            (video && (++videos > 1 || !c->assetPath ||
                !*c->assetPath || !valid_utf8(c->assetPath) || (c->value & ~UI_NATIVE_VIDEO_MASK) ||
                c->minimum < 0 || c->minimum > 512 || c->maximum < 0 || c->maximum > 1000 ||
                c->imageFit < UI_NATIVE_FIT_CONTAIN || c->imageFit > UI_NATIVE_FIT_STRETCH)) ||
            (icon && (++icons > 32 || !c->assetPath || !*c->assetPath || !valid_utf8(c->assetPath) ||
                c->value < 0 || c->value > 1 || (c->value && !valid_system_symbol(c->assetPath)) ||
                (c->textColor && !(c->textColor >> 24)) ||
                c->minimum < 0 || c->minimum > 512 || c->maximum < 0 || c->maximum > 1 ||
                c->imageFit != UI_NATIVE_FIT_CONTAIN)) ||
            (c->kind == UI_NATIVE_IMAGE &&
                (!c->assetPath || !*c->assetPath || !valid_utf8(c->assetPath) ||
                 c->imageFit < UI_NATIVE_FIT_CONTAIN || c->imageFit > UI_NATIVE_FIT_CENTER)))
            return 0;
        if (c->kind == UI_NATIVE_CHECKBOX && c->value != 0 && c->value != 1) return 0;
        if (c->kind == UI_NATIVE_RADIO) {
            if (!c->text || !*c->text || strpbrk(c->text, "\r\n") ||
                c->minimum < 1 || c->minimum > v->count ||
                (c->maximum & ~(UI_NATIVE_RADIO_DISABLED | UI_NATIVE_RADIO_LINK)) ||
                c->value < 0 || c->value > 1) return 0;
            int seen = 0, selected = 0;
            for (int j = 0; j < v->count; ++j) {
                const UINativeControl *peer = &v->controls[j];
                if (!mocida_native_same_radio(c, peer)) continue;
                if (j < i) { seen = 1; break; }
                selected += peer->value == 1;
            }
            if (!seen && selected != 1) return 0;
        }
        if (c->kind == UI_NATIVE_LINK &&
            (!c->text || !*c->text || strlen(c->text) > 1024 ||
             strpbrk(c->text, "<>\r\n") || !UINative_LinkUrlAllowed(c->assetPath))) return 0;
        if (c->kind == UI_NATIVE_FILE_DROP &&
            ((info && info[i].parent != -1) || c->value || c->minimum || c->maximum)) return 0;
        if (c->kind == UI_NATIVE_WEBVIEW &&
            ((info && info[i].parent != -1) || !mocida_native_web_url(c->text))) return 0;
        if (c->kind == UI_NATIVE_GESTURE &&
            (c->value <= 0 || (c->value & ~UI_NATIVE_GESTURE_MASK) ||
             c->minimum < 50 || c->minimum > 10000 || c->maximum < 1 || c->maximum > 128 ||
             (info && info[i].parent != -1))) return 0;
        if (c->kind == UI_NATIVE_TEXTAREA &&
            ((c->value != UI_NATIVE_TEXTAREA_WRAP && c->value != UI_NATIVE_TEXTAREA_NOWRAP) ||
             (c->text && strchr(c->text, '\r')))) return 0;
        if (info) {
            const UINativeContainerInfo *m = &info[i];
            if (m->parent < -1 || m->parent >= i || (isSurface && m->parent != -1)) return 0;
            /* Keep the floating card after all main-form controls, including
             * on hosts whose stacking follows native child insertion order. */
            if (popups && (m->parent < 0 || v->controls[m->parent].kind != UI_NATIVE_POPUP)) return 0;
            if (m->parent >= 0) {
                const UINativeControl *parent = &v->controls[m->parent];
                if (parent->kind == UI_NATIVE_DIALOG) {
                    if (c->kind == UI_NATIVE_SCROLL || c->x + c->width > parent->width ||
                        c->y + c->height > parent->height) return 0;
                } else if (parent->kind == UI_NATIVE_POPUP) {
                    if ((c->kind != UI_NATIVE_TEXT && c->kind != UI_NATIVE_BUTTON && c->kind != UI_NATIVE_INPUT &&
                         c->kind != UI_NATIVE_TOGGLE && c->kind != UI_NATIVE_CHECKBOX &&
                         c->kind != UI_NATIVE_SLIDER && c->kind != UI_NATIVE_IMAGE && c->kind != UI_NATIVE_PROGRESS &&
                         c->kind != UI_NATIVE_TEXTAREA) ||
                        c->x + c->width > parent->width || c->y + c->height > parent->height)
                        return 0;
                } else if (parent->kind != UI_NATIVE_SCROLL ||
                           c->x + c->width > mocida_native_scroll_document_width(parent) ||
                           c->y + c->height > info[m->parent].contentHeight) {
                    return 0;
                }
            }
            if (c->kind == UI_NATIVE_SCROLL) {
                const int axes = mocida_native_scroll_axes(c);
                if (m->items || m->itemCount || (axes & ~UI_NATIVE_SCROLL_BOTH) ||
                    ((axes & UI_NATIVE_SCROLL_VERTICAL) && c->width <= UI_NATIVE_SCROLL_GUTTER) ||
                    ((axes & UI_NATIVE_SCROLL_HORIZONTAL) &&
                        (c->minimum < 1 || c->minimum > 32767 || c->height <= UI_NATIVE_SCROLL_GUTTER)) ||
                    m->contentHeight <= 0 || m->contentHeight > 32767 ||
                    (!(axes & UI_NATIVE_SCROLL_VERTICAL) &&
                        m->contentHeight > c->height - UI_NATIVE_SCROLL_GUTTER))
                    return 0;
            } else if (c->kind == UI_NATIVE_DIALOG) {
                if (++dialogs > 1 || m->parent != -1 || m->items || m->itemCount || m->contentHeight ||
                    c->value < 0 || c->value > 1 || c->width > v->width || c->height > v->height ||
                    (c->text && strpbrk(c->text, "\r\n"))) return 0;
            } else if (c->kind == UI_NATIVE_POPUP) {
                if (++popups > 1 || m->parent != -1 || m->items || m->itemCount || m->contentHeight ||
                    c->value < 0 || c->value > 1 || c->x + c->width > v->width ||
                    c->y + c->height > v->height || (c->text && strpbrk(c->text, "\r\n"))) return 0;
            } else if (mocida_native_is_tabs(c->kind) || mocida_native_is_segmented(c->kind)) {
                if (c->kind == UI_NATIVE_SEGMENTED_SYSTEM_GLASS && c->height < 42) return 0;
                if (!mocida_native_valid_tabs(c, m)) return 0;
            } else {
                if (m->items || m->itemCount || m->contentHeight) return 0;
            }
        }
        if ((c->kind == UI_NATIVE_SLIDER || c->kind == UI_NATIVE_PROGRESS) &&
            (c->minimum >= c->maximum || c->value < c->minimum || c->value > c->maximum))
            return 0;
    }
    return 1;
}

static int check_assets(const UINativeView *view, const UINativeContainerInfo *info,
                        const UINativeSurface *surface, const UINativeCanvasBinding *canvases) {
#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK)
    if (!valid_view(view, info, surface, canvases)) return 0;
    if (!UINative_VideoAvailable())
        for (int i = 0; i < view->count; ++i)
            if (view->controls[i].kind == UI_NATIVE_VIDEO) return 0;
    return mocida_native_check_assets(view);
#else
    (void)view;
    (void)info;
    (void)surface;
    (void)canvases;
    return 0;
#endif
}

int UINative_CheckAssets(const UINativeView *view) {
    return check_assets(view, NULL, NULL, NULL);
}

int UINative_CheckTreeAssets(const UINativeView *view, const UINativeContainerInfo *info) {
    return info && check_assets(view, info, NULL, NULL);
}

int UINative_CheckSurfaceAssets(const UINativeView *view, const UINativeContainerInfo *info,
                               const UINativeSurface *surface) {
    return info && surface && check_assets(view, info, surface, NULL);
}

static int run_view(const UINativeView *view, const UINativeContainerInfo *info,
                    const UINativeSurface *surface, const UINativeCanvasBinding *canvases) {
    if (!valid_view(view, info, surface, canvases)) return UI_NATIVE_INVALID;
    for (int i = 0; i < view->count; ++i)
        if (view->controls[i].kind == UI_NATIVE_WEBVIEW && !UINative_WebViewAvailable())
            return UI_NATIVE_UNAVAILABLE;
#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK)
    if (!UINative_VideoAvailable()) {
        for (int i = 0; i < view->count; ++i)
            if (view->controls[i].kind == UI_NATIVE_VIDEO) return UI_NATIVE_UNAVAILABLE;
    }
    /* The public contract restricts Run to the application UI thread. */
    static int running;
    if (running) return UI_NATIVE_ERROR;
    running = 1;
    const int result = mocida_native_platform_run(view, info, surface, canvases);
    running = 0;
    return result;
#else
    return UI_NATIVE_UNAVAILABLE;
#endif
}

int UINative_Run(const UINativeView *view) {
    return run_view(view, NULL, NULL, NULL);
}

int UINative_RunTree(const UINativeView *view, const UINativeContainerInfo *info) {
    return info ? run_view(view, info, NULL, NULL) : UI_NATIVE_INVALID;
}

int UINative_RunSurface(const UINativeView *view, const UINativeContainerInfo *info,
                        const UINativeSurface *surface) {
    return info && surface ? run_view(view, info, surface, NULL) : UI_NATIVE_INVALID;
}

int UINative_RunCanvasTree(const UINativeView *view, const UINativeContainerInfo *info,
                           const UINativeCanvasBinding *canvases) {
    return canvases ? run_view(view, info, NULL, canvases) : UI_NATIVE_INVALID;
}

int UINative_CheckCanvasTreeAssets(const UINativeView *view, const UINativeContainerInfo *info,
                                  const UINativeCanvasBinding *canvases) {
    return canvases && check_assets(view, info, NULL, canvases);
}

int UINative_RunCanvasSurfaceTree(const UINativeView *view, const UINativeContainerInfo *info,
                                  const UINativeSurface *surface,
                                  const UINativeCanvasBinding *canvases) {
    return info && surface && canvases ? run_view(view, info, surface, canvases) : UI_NATIVE_INVALID;
}

int UINative_CheckCanvasSurfaceTreeAssets(const UINativeView *view, const UINativeContainerInfo *info,
                                          const UINativeSurface *surface,
                                          const UINativeCanvasBinding *canvases) {
    return info && surface && canvases && check_assets(view, info, surface, canvases);
}
