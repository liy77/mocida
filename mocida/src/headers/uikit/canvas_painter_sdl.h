#ifndef MOCIDA_UIKIT_CANVAS_PAINTER_SDL_H
#define MOCIDA_UIKIT_CANVAS_PAINTER_SDL_H

#include <uikit/canvas.h>
#include <uikit/canvas_painter.h>
#include <math.h>

/* Legacy SDL Canvas compatibility adapter, borrowed for OnFrame only.
 * Uses the active transform and blend mode and writes the fill color and
 * path like direct Canvas calls. Legacy calls cannot report draw failures. */
static inline UIColor UICanvasPainter_SDLColor(uint32_t rgba) {
    UIColor color = {(int)((rgba >> 24) & 255), (int)((rgba >> 16) & 255),
                     (int)((rgba >> 8) & 255), (float)(rgba & 255) / 255.0f};
    return color;
}

static inline int UICanvasPainter_SDLRect(void *context, float x, float y,
                                          float w, float h, uint32_t rgba) {
    UICanvas *canvas = (UICanvas *)context;
    if (!(w > 0 && h > 0) || !isfinite(x) || !isfinite(y) ||
        !isfinite(x + w) || !isfinite(y + h)) return 0;
    UICanvas_SetFillColor(canvas, UICanvasPainter_SDLColor(rgba));
    UICanvas_FillRect(canvas, x, y, w, h);
    return 1;
}

static inline int UICanvasPainter_SDLCircle(void *context, float x, float y,
                                            float r, uint32_t rgba) {
    UICanvas *canvas = (UICanvas *)context;
    if (!(r > 0) || !isfinite(x - r) || !isfinite(x + r) ||
        !isfinite(y - r) || !isfinite(y + r)) return 0;
    UICanvas_SetFillColor(canvas, UICanvasPainter_SDLColor(rgba));
    UICanvas_FillCircle(canvas, x, y, r);
    return 1;
}

static inline int UICanvasPainter_SDLPolygon(void *context, const UICanvasPoint *p,
                                             size_t n, uint32_t rgba) {
    UICanvas *canvas = (UICanvas *)context;
    if (!p || n < 3 || n > 65535) return 0;
    for (size_t i = 0; i < n; ++i)
        if (!isfinite(p[i].x) || !isfinite(p[i].y)) return 0;
    UICanvas_SetFillColor(canvas, UICanvasPainter_SDLColor(rgba));
    UICanvas_BeginPath(canvas);
    UICanvas_MoveTo(canvas, p[0].x, p[0].y);
    for (size_t i = 1; i < n; ++i) UICanvas_LineTo(canvas, p[i].x, p[i].y);
    UICanvas_ClosePath(canvas);
    UICanvas_Fill(canvas);
    return 1;
}

static inline int UICanvasPainter_SDLText(void *context, const char *text,
                                         const char *family, float size, float x,
                                         float y, uint32_t rgba) {
    UICanvas *canvas = (UICanvas *)context;
    if (!text || !isfinite(x) || !isfinite(y) || !(size > 0 && size <= 4096))
        return 0;
    if (!*text) return 1;
    if (!family || !*family) family = "Segoe UI";
    UICanvas_SetFillColor(canvas, UICanvasPainter_SDLColor(rgba));
    UICanvas_DrawText(canvas, text, x, y, family, size);
    return 1;
}

static inline int UICanvas_PaintSDL(UICanvas *canvas, UICanvasPaint paint,
                                    void *context) {
    static const UICanvasPainterOps ops = {
        UICanvasPainter_SDLRect, UICanvasPainter_SDLCircle,
        UICanvasPainter_SDLPolygon, UICanvasPainter_SDLText, NULL, NULL
    };
    if (!canvas || !paint || !UICanvas_GetRenderer(canvas)) return 0;
    const UICanvasPainter painter = {UICanvas_GetWidth(canvas),
                                    UICanvas_GetHeight(canvas), canvas, &ops};
    return paint(&painter, context);
}

#endif
