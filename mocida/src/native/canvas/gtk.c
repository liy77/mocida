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

static int draw_pixels(void *ctx, const uint32_t *pixels, uint32_t w, uint32_t h) {
    if (!pixels || !w || !h || w > 4096 || h > 4096) return 0;
    cairo_t *cr = ctx;
    cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    if (cairo_surface_status(image) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(image);
        return 0;
    }
    memcpy(cairo_image_surface_get_data(image), pixels, (size_t)w * h * 4);
    cairo_surface_mark_dirty(image);
    cairo_save(cr);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(image);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

int mocida_canvas_cairo(cairo_t *cr, double width, double height,
                        const UINativeView *view, const UINativeCanvasBinding *binding) {
    if (!(width > 0 && height > 0) || cairo_status(cr) != CAIRO_STATUS_SUCCESS) return 0;
    static const UICanvasPainterOps ops = {rect, circle, polygon, text, draw_pixels, NULL};
    const UICanvasPainter p = {(float)width, (float)height, cr, &ops};
    cairo_save(cr);
    cairo_new_path(cr);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_clip(cr);
    const int ok = mocida_native_canvas_paint(&p, view, binding);
    cairo_new_path(cr);
    cairo_restore(cr);
    return ok;
}
