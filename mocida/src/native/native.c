#include "platform.h"
#include "web_input.h"
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
#include "webview_win32.h"
#endif
#include "material_region.h"
#include <string.h>

#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK) || \
    defined(MOCIDA_NATIVE_UIKIT)
#define MOCIDA_NATIVE_HOST 1
#endif

/* The only public native entry points are always available, including
 * configurations built without a native host. They never initialize SDL. */
const char *UINative_Backend(void) {
#if defined(MOCIDA_NATIVE_WIN32)
    return "win32";
#elif defined(MOCIDA_NATIVE_APPKIT)
    return "appkit";
#elif defined(MOCIDA_NATIVE_GTK)
    return "gtk3";
#elif defined(MOCIDA_NATIVE_UIKIT)
    return "uikit";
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

#if !defined(MOCIDA_NATIVE_WIN32)
int UINative_OpenFileBegin(const char *filter) {
    (void)filter;
    return 0;
}

int UINative_OpenFilePoll(char *out, int32_t capacity) {
    (void)out;
    (void)capacity;
    return -1;
}

int UINative_OpenFilesBegin(const char *filter, int32_t many) {
    (void)filter;
    (void)many;
    return 0;
}

void UINative_AcceptFiles(int32_t on) { (void)on; }

int UINative_DraggedFiles(void) { return 0; }

int UINative_TakeIncomingFiles(char *out, int32_t capacity) {
    (void)out;
    (void)capacity;
    return 0;
}
#endif

#if !defined(MOCIDA_NATIVE_WIN32) && !defined(MOCIDA_NATIVE_APPKIT) && !defined(MOCIDA_NATIVE_GTK)
/* Built without a desktop host: there is no window, cursor or monitor to reach. */
int UINative_WindowFrame(UINativeRect *frame) { (void)frame; return 0; }
int UINative_WindowSetFrame(const UINativeRect *frame) { (void)frame; return 0; }
int UINative_WindowSetStyle(uint32_t flags) { (void)flags; return 0; }
int UINative_WindowShow(int32_t visible, int32_t activate) { (void)visible; (void)activate; return 0; }
int UINative_WindowVisible(void) { return 0; }
int UINative_WindowActive(void) { return 0; }
int UINative_CursorPosition(int32_t *x, int32_t *y) { (void)x; (void)y; return 0; }
int32_t UINative_MonitorCount(void) { return 0; }
int UINative_Monitor(int32_t index, UINativeRect *work, UINativeRect *bounds, int32_t *primary) {
    (void)index; (void)work; (void)bounds; (void)primary;
    return 0;
}
int32_t UINative_MonitorAt(int32_t x, int32_t y) { (void)x; (void)y; return -1; }
#ifndef MOCIDA_NATIVE_UIKIT
uint32_t UINative_ContentScalePercent(void) { return 100; }
void UINative_RequestPoll(void) {}
#endif
uintptr_t UINative_WindowHandle(void) { return 0; }
int UINative_WindowContentRect(UINativeRect *rect) { (void)rect; return 0; }
int UINative_WindowSeeThrough(int32_t on) { (void)on; return 0; }
void UINative_DesktopFollow(void) {}
void UINative_DesktopStop(void) {}
void UINative_DesktopNotify(void (*changed)(void)) { (void)changed; }
void UINative_DesktopSetWindow(int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)x; (void)y; (void)width; (void)height;
}
void UINative_DesktopPump(void) {}
int UINative_DesktopNeedBehind(void) { return 0; }
int UINative_DesktopCopy(int32_t *x, int32_t *y, int32_t *width, int32_t *height,
                         uint64_t *generation, uint32_t *pixels, int32_t capacity) {
    (void)x; (void)y; (void)width; (void)height; (void)generation; (void)pixels; (void)capacity;
    return 0;
}
int UINativeCanvas_DrawPixelsRect(const UICanvasPainter *p, const uint32_t *pixels,
                                  uint32_t w, uint32_t h, float x, float y, float dw, float dh) {
    (void)p; (void)pixels; (void)w; (void)h; (void)x; (void)y; (void)dw; (void)dh;
    return 0;
}
int UINativeCanvas_Readback(int32_t w, int32_t h, int (*paint)(const UICanvasPainter *, void *),
                            void *context, uint8_t *out, size_t capacity) {
    (void)w; (void)h; (void)paint; (void)context; (void)out; (void)capacity;
    return 0;
}
#endif

int UINative_ImageSize(const char *path, int32_t *width, int32_t *height) {
    if (!width || !height || width == height) return 0;
    *width = *height = 0;
#ifdef MOCIDA_NATIVE_HOST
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
/* Every Win32 player owns its window; the other hosts still keep one. */
#ifdef MOCIDA_NATIVE_WIN32
enum { MOCIDA_VIDEOS_MAX = 8 };
#else
enum { MOCIDA_VIDEOS_MAX = 1 };
#endif
/* What only the UIKit host draws. A desktop host refuses the view instead of showing it wrong. */
#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK)
enum { TOUCH_HOST = 0 };
#else
enum { TOUCH_HOST = 1 };
#endif

static int in_touch_scroll(const UINativeView *v, const UINativeContainerInfo *info, int i) {
    const int parent = info[i].parent;
    return TOUCH_HOST && parent >= 0 && parent < i && v->controls[parent].kind == UI_NATIVE_SCROLL;
}

static int tinted(const UINativeControl *c) {
    return TOUCH_HOST && (c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_PROGRESS);
}

static int valid_view(const UINativeView *v, const UINativeContainerInfo *info,
                      const UINativeSurface *surface, const UINativeCanvasBinding *canvases) {
    if (!v || !v->controls || v->count < 1 || v->count > 1024 ||
        v->width < 1 || v->width > 32767 || v->height < 1 || v->height > 32767 ||
        v->minWidth < 0 || v->minWidth > v->width ||
        v->minHeight < 0 || v->minHeight > v->height ||
        (v->flags & ~(UI_NATIVE_DARK | UI_NATIVE_PROBE | UI_NATIVE_HIDDEN | UI_NATIVE_HOST_COMPOSITED)) ||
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
    int dialogs = 0, popups = 0, regions = 0, videos = 0;
    for (int i = 0; i < v->count; ++i) {
        const UINativeControl *c = &v->controls[i];
        const int region = c->kind == UI_NATIVE_MATERIAL_REGION;
        const int video = c->kind == UI_NATIVE_VIDEO;
        const int canvas = c->kind == UI_NATIVE_CANVAS;
        if (canvas != !!(canvases && canvases[i].paint)) return 0;
        const int layer = c->kind == UI_NATIVE_RECTANGLE || c->kind == UI_NATIVE_MOUSE_AREA || canvas;
        const int isSurface = surface && i == surface->index;
        if ((!region && !layer && !isSurface && !video && c->kind != UI_NATIVE_TEXTAREA && c->kind != UI_NATIVE_GESTURE &&
             c->kind != UI_NATIVE_FILE_DROP && c->kind != UI_NATIVE_WEBVIEW && c->kind != UI_NATIVE_RADIO &&
             c->kind != UI_NATIVE_LINK &&
             c->kind != UI_NATIVE_SPINNER &&
             !(info && (c->kind == UI_NATIVE_TABS_DYNAMIC || c->kind == UI_NATIVE_DIALOG ||
                        c->kind == UI_NATIVE_POPUP)) &&
             (c->kind < UI_NATIVE_TEXT ||
               c->kind > (info ? UI_NATIVE_SEGMENTED_SYSTEM_GLASS : UI_NATIVE_CHECKBOX))) ||
            (region && (++regions > UI_NATIVE_MATERIAL_REGION_LIMIT ||
                        !mocida_native_valid_region(c) || (!TOUCH_HOST && !mocida_native_valid_region_underlay(v, i)) ||
                        (info && info[i].parent != -1 && !in_touch_scroll(v, info, i)))) ||
            c->x < 0 || c->x > 32767 || c->y < 0 || c->y > 32767 ||
            c->width < 1 || c->width > 32767 || c->height < 1 || c->height > 32767 ||
            c->fontSize < 0 || c->fontSize > 512 || !valid_utf8(c->text) ||
            !valid_utf8(c->fontFamily) || (c->fontFamily && !*c->fontFamily) ||
            (c->textColor && c->kind != UI_NATIVE_RECTANGLE && !tinted(c) && ((!region && c->kind != UI_NATIVE_TEXT && c->kind != UI_NATIVE_INPUT && c->kind != UI_NATIVE_POPUP) ||
                              (c->textColor >> 24) != 255)) ||
            (layer && info && info[i].parent != -1 && (canvas || !in_touch_scroll(v, info, i))) ||
            (c->kind == UI_NATIVE_RECTANGLE &&
                (c->imageFit < 0 || c->imageFit > (TOUCH_HOST ? UI_NATIVE_FILL_GLOW : UI_NATIVE_FILL_CONIC) ||
                 (c->imageFit == UI_NATIVE_FILL_GLOW && (c->textColor < 1 || c->textColor > 200)) ||
                 c->minimum < 0 || c->minimum > (c->imageFit ? 512 : 32) ||
                 c->maximum < 0 || c->maximum > 8192 ||
                 (!c->imageFit && (c->maximum || c->textColor >> 24 != 255)))) ||
            (c->kind == UI_NATIVE_TEXT && ((c->value & ~(TOUCH_HOST ? 7 | UI_NATIVE_TEXT_MARKDOWN : 7)) || (c->value & 3) == 3)) ||
            (c->kind == UI_NATIVE_MOUSE_AREA && ((c->maximum & ~UI_NATIVE_MOUSE_EVENTS_MASK) ||
                (c->value != 0 && c->value != UI_NATIVE_MOUSE_COORDINATES))) ||
            (video && (++videos > MOCIDA_VIDEOS_MAX || !c->assetPath ||
                !*c->assetPath || !valid_utf8(c->assetPath) || (c->value & ~UI_NATIVE_VIDEO_MASK) ||
                c->minimum < 0 || c->minimum > 512 || c->maximum < 0 || c->maximum > 1000 ||
                c->imageFit < UI_NATIVE_FIT_CONTAIN || c->imageFit > UI_NATIVE_FIT_STRETCH)) ||
            (c->kind == UI_NATIVE_IMAGE &&
                (!c->assetPath || !*c->assetPath || !valid_utf8(c->assetPath) ||
                 c->imageFit < UI_NATIVE_FIT_CONTAIN || c->imageFit > UI_NATIVE_FIT_CENTER)))
            return 0;
        if (c->kind == UI_NATIVE_SPINNER &&
            (c->width != c->height || c->width < 16 || c->width > 64 ||
             c->value || c->minimum || c->maximum)) return 0;
        if (c->kind == UI_NATIVE_CHECKBOX && c->value != 0 && c->value != 1) return 0;
        if ((c->kind == UI_NATIVE_BUTTON || c->kind == UI_NATIVE_INPUT) &&
            c->value != 0 && c->value != 1) return 0;
        if ((c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) &&
            c->maximum != 0 && c->maximum != 1) return 0;
        if ((c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) && c->assetPath &&
            (!valid_utf8(c->assetPath) || strpbrk(c->assetPath, "\r\n"))) return 0;
        if (c->kind == UI_NATIVE_LINK &&
            (!c->text || !*c->text || strpbrk(c->text, "\r\n") ||
             (c->assetPath && (!valid_utf8(c->assetPath) || !mocida_native_web_url(c->assetPath) ||
                               !strcmp(c->assetPath, "about:blank") || strchr(c->assetPath, '"')))))
            return 0;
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
            if (m->parent >= 0) {
                const UINativeControl *parent = &v->controls[m->parent];
                if (parent->kind == UI_NATIVE_POPUP &&
                    c->kind != UI_NATIVE_TEXT && c->kind != UI_NATIVE_BUTTON) return 0;
                if (parent->kind == UI_NATIVE_DIALOG || parent->kind == UI_NATIVE_POPUP) {
                    if (c->kind == UI_NATIVE_SCROLL || c->x + c->width > parent->width ||
                        c->y + c->height > parent->height) return 0;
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
            } else if (c->kind == UI_NATIVE_POPUP) {
                if (++popups > 1 || !c->textColor || m->parent != -1 || m->items ||
                    m->itemCount || m->contentHeight || c->value < 0 || c->value > 1 ||
                    c->x + c->width > v->width || c->y + c->height > v->height) return 0;
            } else if (c->kind == UI_NATIVE_DIALOG) {
                if (++dialogs > 1 || m->parent != -1 || m->items || m->itemCount || m->contentHeight ||
                    c->value < 0 || c->value > 1 || c->width > v->width || c->height > v->height ||
                    (c->text && strpbrk(c->text, "\r\n"))) return 0;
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
#ifdef MOCIDA_NATIVE_HOST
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
#ifdef MOCIDA_NATIVE_HOST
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
