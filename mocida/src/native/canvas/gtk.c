/* Native GTK painter: draw into the existing widget clip using Cairo/Pango. */
#include "painter.h"
#include <pango/pangocairo.h>
#include <math.h>
#include <string.h>

static void color(cairo_t *cr, uint32_t rgba) {
    cairo_set_source_rgba(cr, (rgba >> 24) / 255.0, ((rgba >> 16) & 255) / 255.0,
                          ((rgba >> 8) & 255) / 255.0, (rgba & 255) / 255.0);
}

static int rect(void *ctx, float x, float y, float w, float h, uint32_t c) {
    if (!(w > 0 && h > 0 && isfinite(x) && isfinite(y) &&
          isfinite(x + w) && isfinite(y + h))) return 0;
    cairo_t *cr = ctx;
    color(cr, c);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

static int circle(void *ctx, float x, float y, float r, uint32_t c) {
    if (!(r > 0 && isfinite(x + r) && isfinite(x - r) && isfinite(y + r) && isfinite(y - r)))
        return 0;
    cairo_t *cr = ctx;
    color(cr, c);
    cairo_arc(cr, x, y, r, 0, 6.283185307179586);
    cairo_fill(cr);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

static int polygon(void *ctx, const UICanvasPoint *points, size_t count, uint32_t c) {
    if (!points || count < 3 || count > 65535) return 0;
    for (size_t i = 0; i < count; ++i)
        if (!isfinite(points[i].x) || !isfinite(points[i].y)) return 0;
    cairo_t *cr = ctx;
    color(cr, c);
    cairo_move_to(cr, points[0].x, points[0].y);
    for (size_t i = 1; i < count; ++i) cairo_line_to(cr, points[i].x, points[i].y);
    cairo_close_path(cr);
    cairo_fill(cr);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

static int text(void *ctx, const char *line, const char *family, float size,
                float x, float y, uint32_t c) {
    if (!line || !*line || !family || !*family || !(size > 0 && size <= 512) ||
        !isfinite(x) || !isfinite(y) || strlen(line) > 65535 || strlen(family) >= 128 ||
        strpbrk(line, "\n\r") || !g_utf8_validate(line, -1, NULL) ||
        !g_utf8_validate(family, -1, NULL)) return 0;
    cairo_t *cr = ctx;
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *font = pango_font_description_new();
    pango_font_description_set_family(font, family);
    pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_font_description_free(font);
    pango_layout_set_text(layout, line, -1);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    color(cr, c);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    cairo_new_path(cr);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

static int blit(cairo_t *cr, const uint32_t *pixels, uint32_t w, uint32_t h,
                double x, double y, double dw, double dh) {
    if (!pixels || !w || !h || w > 8192 || h > 8192 || !(dw > 0 && dh > 0) ||
        !isfinite(x) || !isfinite(y) || !isfinite(dw) || !isfinite(dh)) return 0;
    cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(image) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(image);
        return 0;
    }
    cairo_surface_flush(image);
    unsigned char *data = cairo_image_surface_get_data(image);
    const int stride = cairo_image_surface_get_stride(image);
    for (uint32_t row = 0; row < h; ++row)
        memcpy(data + (size_t)row * stride, pixels + (size_t)row * w, (size_t)w * 4);
    cairo_surface_mark_dirty(image);
    cairo_save(cr);
    cairo_rectangle(cr, x, y, dw, dh);
    cairo_clip(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, dw / w, dh / h);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(image);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

static int draw_pixels(void *ctx, const uint32_t *pixels, uint32_t w, uint32_t h) {
    return blit(ctx, pixels, w, h, 0, 0, w, h);
}

static const UICanvasPainterOps ops = {rect, circle, polygon, text, draw_pixels, NULL};

int UINativeCanvas_DrawPixelsRect(const UICanvasPainter *p, const uint32_t *pixels,
                                  uint32_t w, uint32_t h, float x, float y, float dw, float dh) {
    return p && p->ops == &ops && p->context && blit(p->context, pixels, w, h, x, y, dw, dh);
}

int UINativeCanvas_Readback(int32_t w, int32_t h, int (*paint)(const UICanvasPainter *, void *),
                            void *context, uint8_t *out, size_t capacity) {
    if (!paint || !out || w <= 0 || h <= 0 || w > 8192 || h > 8192 ||
        capacity < (size_t)w * h * 4) return 0;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return 0;
    }
    cairo_t *cr = cairo_create(surface);
    const UICanvasPainter p = {(float)w, (float)h, cr, &ops};
    int ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS && paint(&p, context);
    cairo_destroy(cr);
    if (ok) {
        cairo_surface_flush(surface);
        const unsigned char *data = cairo_image_surface_get_data(surface);
        const int stride = cairo_image_surface_get_stride(surface);
        for (int32_t row = 0; row < h; ++row)
            memcpy(out + (size_t)row * w * 4, data + (size_t)row * stride, (size_t)w * 4);
    }
    cairo_surface_destroy(surface);
    return ok;
}

int mocida_capture_see_through(void);

int mocida_canvas_cairo(cairo_t *cr, double width, double height,
                        const UINativeView *view, const UINativeCanvasBinding *binding) {
    if (!(width > 0 && height > 0) || cairo_status(cr) != CAIRO_STATUS_SUCCESS) return 0;
    const UICanvasPainter p = {(float)width, (float)height, cr, &ops};
    cairo_save(cr);
    cairo_new_path(cr);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_clip(cr);
    /* The shared painter fills the theme paper first. A see-through pill has
     * already cleared the canvas, and that paper would hide the desktop. */
    const int ok = mocida_capture_see_through()
        ? binding && binding->paint && binding->paint(&p, binding->userData)
        : mocida_native_canvas_paint(&p, view, binding);
    cairo_new_path(cr);
    cairo_restore(cr);
    return ok;
}
