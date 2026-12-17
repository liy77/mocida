/* Actual software Cairo/Pango pixels from the GTK painter. No display or SDL. */
#include "../src/native/canvas/painter.h"
#include <stdio.h>
#include <stdlib.h>

#define TEST(e) do { if (!(e)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #e); return EXIT_FAILURE; } } while (0)

static int paint(const UICanvasPainter *p, void *data) {
    if (p->width != 40 || p->height != 32) return 0;
    ++*(int *)data;
    const UICanvasPoint shape[] = {{15, 2}, {25, 2}, {21, 7}, {25, 12}, {15, 12}};
    return p->ops->fillRect(p->context, -8, -8, 22, 23, 0xff1818ff) &&
           p->ops->fillCircle(p->context, 10, 16, 6, 0x18ff18ff) &&
           p->ops->fillPolygon(p->context, shape, 5, 0x1830ffff) &&
           p->ops->drawText(p->context, "Q", "Sans", 12, 25, 1, 0x000000ff);
}

static uint32_t rgb(cairo_surface_t *s, int x, int y) {
    unsigned char *pixels = cairo_image_surface_get_data(s);
    return ((const uint32_t *)(pixels + y * cairo_image_surface_get_stride(s)))[x] & 0xffffffu;
}

int main(void) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 100, 66);
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    cairo_paint(cr);
    cairo_translate(cr, 8, 4);
    cairo_scale(cr, 2, 1.5);
    int calls = 0;
    const UINativeView view = {0};
    const UINativeCanvasBinding canvas = {paint, &calls};
    TEST(mocida_canvas_cairo(cr, 40, 32, &view, &canvas));
    cairo_surface_flush(s);
    TEST(calls == 1 && cairo_status(cr) == CAIRO_STATUS_SUCCESS);
    TEST(rgb(s, 7, 6) == 0 && rgb(s, 88, 5) == 0);
    TEST(rgb(s, 10, 12) == 0xff1818u);
    TEST(rgb(s, 28, 28) == 0x18ff18u);
    TEST(rgb(s, 42, 12) == 0x1830ffu);
    const uint32_t paper = UIAppearance_GetPalette(0).paper;
    int ink = 0;
    for (int y = 6; y < 28; ++y)
        for (int x = 59; x < 84; ++x) ink += rgb(s, x, y) != paper;
    TEST(ink > 10);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    puts("GTK Canvas pixel positions, clipping and Pango text passed");
    return EXIT_SUCCESS;
}
