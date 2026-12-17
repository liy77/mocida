#ifndef MOCIDA_TEST_CANVAS_BASIC_SCENE_H
#define MOCIDA_TEST_CANVAS_BASIC_SCENE_H

#include <uikit/canvas_painter.h>

/* Same painter used by the original SDL showcase and native regression.
 * Keep geometry and colors identical when changing the demonstration. */
static int CanvasBasicScene(const UICanvasPainter *p, void *context) {
    const UICanvasPoint triangle[] = {{600, 100}, {700, 300}, {500, 300}};
    (void)context;
    return p->ops->fillRect(p->context, 0, 0, p->width, p->height, 0x000080ffu) &&
           p->ops->fillRect(p->context, 50, 50, 200, 120, 0xff0000ffu) &&
           p->ops->fillCircle(p->context, 400, 250, 80, 0x00ff00ffu) &&
           p->ops->fillPolygon(p->context, triangle, 3, 0xffff00ffu) &&
           p->ops->drawText(p->context, "Canvas 2D OK", "Arial", 32, 50, 400,
                            0xffffffffu);
}

#endif
