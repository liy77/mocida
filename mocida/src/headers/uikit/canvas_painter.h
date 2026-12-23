#ifndef MOCIDA_UIKIT_CANVAS_PAINTER_H
#define MOCIDA_UIKIT_CANVAS_PAINTER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Backend-neutral immediate paint subset. Coordinates and text size are in
 * logical points, colors are unpremultiplied 0xRRGGBBAA, and text is UTF-8.
 * A painter is borrowed for one callback and must not escape that callback.
 * Implementations submit in call order, clip to the surface, and return 0 on
 * error. Drawing methods do not transfer ownership of input data. */
typedef struct UICanvasPoint {
    float x, y;
} UICanvasPoint;

typedef struct UICanvasPainterOps {
    int (*fillRect)(void *, float x, float y, float w, float h, uint32_t rgba);
    int (*fillCircle)(void *, float x, float y, float radius, uint32_t rgba);
    /* A closed, simple polygon; may be concave. */
    int (*fillPolygon)(void *, const UICanvasPoint *, size_t, uint32_t rgba);
    /* Single line, origin at the top-left of the line box. */
    int (*drawText)(void *, const char *, const char *family, float size,
                    float x, float y, uint32_t rgba);
    /* Optional native compositor operation. Opaque top-left 0xFFRRGGBB
     * words, tightly packed, borrowed until return. One pixel per point. */
    int (*drawPixels)(void *, const uint32_t *pixels, uint32_t width, uint32_t height);
    /* Optional clipped single line. Alignment 0 = top left, 1 = middle left,
     * 2 = middle center. Both rectangles use logical coordinates. */
    int (*drawTextBox)(void *, const char *, const char *family, float size,
                       float x, float y, float w, float h, float clipX, float clipY,
                       float clipW, float clipH, int alignment, uint32_t rgba);
} UICanvasPainterOps;

typedef struct UICanvasPainter {
    float width, height;
    void *context;
    const UICanvasPainterOps *ops;
} UICanvasPainter;

/* Return nonzero when every required operation was submitted successfully. */
typedef int (*UICanvasPaint)(const UICanvasPainter *, void *);

#ifdef __cplusplus
}
#endif
#endif
