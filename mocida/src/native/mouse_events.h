#ifndef MOCIDA_NATIVE_MOUSE_EVENTS_H
#define MOCIDA_NATIVE_MOUSE_EVENTS_H

#include <uikit/native.h>
#include <math.h>
#include <stdio.h>

enum { MOCIDA_MOUSE_PAYLOAD_BYTES = 64 };

static inline int mocida_mouse_wire_coordinate(float x) {
    if (!isfinite(x)) return 0;
    return (int)roundf(x < -1048576.f ? -1048576.f : x > 1048576.f ? 1048576.f : x);
}

static inline const char *mocida_mouse_payload(int enabled, float x, float y,
        char packet[MOCIDA_MOUSE_PAYLOAD_BYTES]) {
    if (!enabled) return NULL;
    snprintf(packet, MOCIDA_MOUSE_PAYLOAD_BYTES, "%d,%d",
             mocida_mouse_wire_coordinate(x), mocida_mouse_wire_coordinate(y));
    return packet;
}

typedef struct MocidaPointer {
    float startX, startY;
    int inside, pressed, dragging;
} MocidaPointer;

static inline unsigned mocida_mouse_mask(const UINativeControl *control) {
    return control->maximum ? (unsigned)control->maximum : (1u << UI_NATIVE_MOUSE_CLICK);
}

static inline unsigned mocida_mouse_hover(MocidaPointer *pointer, int inside) {
    if (inside == pointer->inside) return 0;
    pointer->inside = inside;
    return 1u << (inside ? UI_NATIVE_MOUSE_ENTER : UI_NATIVE_MOUSE_LEAVE);
}

static inline unsigned mocida_mouse_press(MocidaPointer *pointer, float x, float y) {
    if (pointer->pressed) return 0;
    pointer->pressed = 1;
    pointer->dragging = 0;
    pointer->startX = x;
    pointer->startY = y;
    return 1u << UI_NATIVE_MOUSE_PRESS;
}

static inline unsigned mocida_mouse_motion(MocidaPointer *pointer, float x, float y,
                                            int inside, unsigned mask) {
    unsigned events = mocida_mouse_hover(pointer, inside);
    if (inside) events |= 1u << UI_NATIVE_MOUSE_MOVE;
    if (!pointer->pressed || !(mask & UI_NATIVE_MOUSE_DRAG_MASK)) return events;
    if (!pointer->dragging) {
        const float dx = x - pointer->startX, dy = y - pointer->startY;
        if (dx * dx + dy * dy < 16.f) return events; /* movement under 4 logical points is a click */
        pointer->dragging = 1;
        events |= 1u << UI_NATIVE_MOUSE_DRAG_START;
    }
    return events | (1u << UI_NATIVE_MOUSE_DRAG);
}

/* A captured pointer over a composed target. A slider follows every sample. Everything else needs
 * real travel first: a window that moves or repaints under a pointer at rest sends motion too, and
 * that must not turn a click into a drag. */
static inline unsigned mocida_mouse_held(MocidaPointer *pointer, int slider, float x, float y,
                                          int inside, unsigned mask) {
    const unsigned events = mocida_mouse_motion(pointer, x, y, inside, mask);
    if (!pointer->pressed || !(slider || pointer->dragging)) return events;
    pointer->dragging = 1;
    return 1u << UI_NATIVE_MOUSE_DRAG;
}

static inline unsigned mocida_mouse_release(MocidaPointer *pointer, int inside) {
    if (!pointer->pressed) return 0;
    const int dragged = pointer->dragging;
    pointer->pressed = pointer->dragging = 0;
    if (dragged) return 1u << UI_NATIVE_MOUSE_DRAG_END;
    return inside ? (1u << UI_NATIVE_MOUSE_CLICK) : 0;
}

#endif
