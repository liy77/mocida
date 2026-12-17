#ifndef MOCIDA_NATIVE_PLATFORM_H
#define MOCIDA_NATIVE_PLATFORM_H

#include <uikit/native_surface.h>
#include <uikit/material.h>
#include <uikit/appearance.h>
#include <stdlib.h>
#include <string.h>

/* Bound pixel work before decoding. Limits apply to the native form only. */
#define MOCIDA_IMAGE_MAX_SIDE 8192
#define MOCIDA_IMAGE_MAX_PIXELS 16777216
#define MOCIDA_IMAGE_TOTAL_PIXELS 33554432
#define MOCIDA_IMAGE_MAX_BYTES 67108864
#define MOCIDA_FONT_MAX_BYTES 16777216
#define MOCIDA_FONT_COUNT_MAX 16

enum { MOCIDA_FILE_DROP_LIMIT = 128, MOCIDA_FILE_DROP_MAX_BYTES = 32768 };

static inline int mocida_native_drop_text(const char *path) {
    return path && *path && strlen(path) <= MOCIDA_FILE_DROP_MAX_BYTES && !strpbrk(path, "\r\n");
}

static inline int mocida_native_reduce(void) {
#ifdef _MSC_VER
    char v[2];
    size_t size;
    return getenv_s(&size, v, sizeof(v), "MOCIDA_REDUCE_TRANSPARENCY") == 0 &&
           size == 2 && v[0] == '1';
#else
    const char *v = getenv("MOCIDA_REDUCE_TRANSPARENCY");
    return v && v[0] == '1' && !v[1];
#endif
}

/* A tiny, reusable material tile. Keep body text legible even at a metal
 * highlight; native controls retain OS contrast and focus behavior. */
static inline uint32_t mocida_native_sample(const UINativeView *view,
                                             float u, float v, int reduce) {
    const int dark = (view->flags & UI_NATIVE_DARK) != 0;
    const uint32_t paper = UIAppearance_GetPalette(dark).paper;
    const int material = view->material == UI_NATIVE_MATERIAL_GLASS ? UIMATERIAL_LIQUID_GLASS
                       : view->material == UI_NATIVE_MATERIAL_METAL ? UIMATERIAL_LIQUID_METAL
                       : view->material == UI_NATIVE_MATERIAL_VIBRANCY ? UIMATERIAL_VIBRANCY : 0;
    return UIAppearance_SampleBackdrop(paper, material, u, v, reduce);
}

#ifdef __cplusplus
extern "C" {
#endif

int mocida_native_check_assets(const UINativeView *view);
/* Synthetic probes and queued events must not activate a hidden card. */
static inline int mocida_native_hidden_popup(const UINativeView *view,
                                              const UINativeContainerInfo *tree, int index) {
    const int parent = tree ? tree[index].parent : -1;
    return parent >= 0 && view->controls[parent].kind == UI_NATIVE_POPUP &&
           !view->controls[parent].value;
}

static inline int mocida_native_scroll_axes(const UINativeControl *scroll) {
    return scroll->value ? scroll->value : UI_NATIVE_SCROLL_VERTICAL;
}

static inline int mocida_native_scroll_document_width(const UINativeControl *scroll) {
    return (mocida_native_scroll_axes(scroll) & UI_NATIVE_SCROLL_HORIZONTAL)
        ? scroll->minimum : scroll->width - UI_NATIVE_SCROLL_GUTTER;
}

static inline int mocida_native_is_tabs(int32_t kind) {
    return kind == UI_NATIVE_TABS || kind == UI_NATIVE_TABS_DYNAMIC;
}

int mocida_native_valid_tabs(const UINativeControl *control, const UINativeContainerInfo *info);

static inline int mocida_native_same_radio(const UINativeControl *a, const UINativeControl *b) {
    return a->kind == UI_NATIVE_RADIO && b->kind == UI_NATIVE_RADIO && a->minimum == b->minimum;
}

/* Preserve the model for raw C callers as well as MUI. Callers may veto or
 * change the group again from onEvent; restore native visuals after dispatch. */
static inline int mocida_native_select_radio(const UINativeView *view, int index) {
    UINativeControl *chosen = &view->controls[index];
    if (chosen->kind != UI_NATIVE_RADIO || chosen->value || (chosen->maximum & UI_NATIVE_RADIO_DISABLED)) return 0;
    for (int i = 0; i < view->count; ++i) {
        UINativeControl *c = &view->controls[i];
        if (mocida_native_same_radio(chosen, c)) c->value = i == index;
    }
    return 1;
}

static inline int mocida_native_step_radio(const UINativeView *view, int from, int step) {
    const UINativeControl *origin = &view->controls[from];
    for (int n = 1; n < view->count; ++n) {
        const int i = (from + step * n + view->count) % view->count;
        if (mocida_native_same_radio(origin, &view->controls[i]) && !(view->controls[i].maximum & UI_NATIVE_RADIO_DISABLED))
            return i;
    }
    return from;
}

static inline int mocida_native_is_segmented(int32_t kind) {
    return kind == UI_NATIVE_SEGMENTED || kind == UI_NATIVE_SEGMENTED_SYSTEM_GLASS;
}

int mocida_native_platform_run(const UINativeView *view, const UINativeContainerInfo *info,
                               const UINativeSurface *surface,
                               const UINativeCanvasBinding *canvases);

static inline int mocida_native_canvas_paint(const UICanvasPainter *p, const UINativeView *view,
                                             const UINativeCanvasBinding *binding) {
    const uint32_t paper = UIAppearance_GetPalette((view->flags & UI_NATIVE_DARK) != 0).paper;
    return p->ops->fillRect(p->context, 0, 0, p->width, p->height, (paper << 8) | 0xffu)
        && binding->paint(p, binding->userData);
}
int mocida_native_image_size(const char *path, int32_t *width, int32_t *height);

#ifdef __cplusplus
}
#endif
#endif
