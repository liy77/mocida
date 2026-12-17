#ifndef MOCIDA_NATIVE_GESTURE_INPUT_H
#define MOCIDA_NATIVE_GESTURE_INPUT_H

#include <uikit/native.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Low-level hosts supply logical pointer coordinates and monotonic ms.
 * No polling is used except an armed long-press timer for a held pointer. */
typedef struct MocidaGesture {
    int mask, longMs, dragDistance;
    int x, y, originX, originY, tapX, tapY;
    int pressed, dragging, held, hovered;
    uint64_t downAt, sampledAt, tapAt;
    double vx, vy;
} MocidaGesture;

typedef void (*MocidaGestureEvent)(void *, int, const char *);

static inline int mocida_gesture_has(const MocidaGesture *g, int kind) {
    return (g->mask & (1 << (kind - 1))) != 0;
}

static inline void mocida_gesture_init(MocidaGesture *g, const UINativeControl *c) {
    g->mask = c->value;
    g->longMs = c->minimum;
    g->dragDistance = c->maximum;
}

static inline int64_t mocida_gesture_distance2(int x, int y, int a, int b) {
    int64_t dx = (int64_t)x - a, dy = (int64_t)y - b;
    return dx * dx + dy * dy;
}

static inline void mocida_gesture_emit(const MocidaGesture *g, int kind, int dir,
                                       MocidaGestureEvent action, void *ctx) {
    if (!mocida_gesture_has(g, kind)) return;
    char event[96];
    snprintf(event, sizeof(event), "%d,%d,%d,%d,%d",
        g->x, g->y, g->x - g->originX, g->y - g->originY, dir);
    action(ctx, kind, event);
}

static inline void mocida_gesture_down(MocidaGesture *g, int x, int y, uint64_t now) {
    g->pressed = 1;
    g->dragging = g->held = 0;
    g->originX = g->x = x;
    g->originY = g->y = y;
    g->downAt = g->sampledAt = now;
    g->vx = g->vy = 0.0;
}

static inline void mocida_gesture_cancel(MocidaGesture *g) {
    g->pressed = g->dragging = g->held = 0;
}

static inline void mocida_gesture_sample(MocidaGesture *g, int x, int y, uint64_t now) {
    if (g->pressed) {
        double dt = now > g->sampledAt ? (double)(now - g->sampledAt) : 1.0;
        g->vx = g->vx * 0.55 + (x - g->x) * 0.45 / dt;
        g->vy = g->vy * 0.55 + (y - g->y) * 0.45 / dt;
        g->sampledAt = now;
    }
    g->x = x;
    g->y = y;
}

static inline void mocida_gesture_hold(MocidaGesture *g, uint64_t now,
                                       MocidaGestureEvent action, void *ctx) {
    if (!g->pressed || g->held || g->dragging || !mocida_gesture_has(g, UI_NATIVE_LONG_PRESS) ||
        now < g->downAt || now - g->downAt < (uint64_t)g->longMs ||
        mocida_gesture_distance2(g->x, g->y, g->originX, g->originY) > 100)
        return;
    g->held = 1;
    mocida_gesture_emit(g, UI_NATIVE_LONG_PRESS, 0, action, ctx);
}

static inline void mocida_gesture_enter(MocidaGesture *g, int inside,
                                        MocidaGestureEvent action, void *ctx) {
    if (!!inside == g->hovered) return;
    g->hovered = !!inside;
    mocida_gesture_emit(g, inside ? UI_NATIVE_GESTURE_ENTER : UI_NATIVE_GESTURE_LEAVE,
                        0, action, ctx);
}

static inline void mocida_gesture_move(MocidaGesture *g, int x, int y, int inside, uint64_t now,
                                       MocidaGestureEvent action, void *ctx) {
    mocida_gesture_sample(g, x, y, now);
    mocida_gesture_enter(g, inside, action, ctx);
    if (!g->pressed || g->held) return;
    const int dragEvents = (1 << (UI_NATIVE_DRAG_START - 1)) |
                           (1 << (UI_NATIVE_DRAG_CHANGE - 1)) |
                           (1 << (UI_NATIVE_DRAG_END - 1));
    const int threshold = g->dragDistance;
    if (!g->dragging && (g->mask & dragEvents) &&
        mocida_gesture_distance2(x, y, g->originX, g->originY) >= threshold * threshold) {
        g->dragging = 1;
        mocida_gesture_emit(g, UI_NATIVE_DRAG_START, 0, action, ctx);
    }
    if (g->dragging) mocida_gesture_emit(g, UI_NATIVE_DRAG_CHANGE, 0, action, ctx);
    else mocida_gesture_hold(g, now, action, ctx);
}

static inline void mocida_gesture_up(MocidaGesture *g, int x, int y, int inside, uint64_t now,
                                     MocidaGestureEvent action, void *ctx) {
    if (!g->pressed) return;
    mocida_gesture_sample(g, x, y, now);
    mocida_gesture_hold(g, now, action, ctx);
    const int64_t distance2 = mocida_gesture_distance2(x, y, g->originX, g->originY);
    if (g->dragging) {
        mocida_gesture_emit(g, UI_NATIVE_DRAG_END, 0, action, ctx);
    } else if (!g->held && distance2 > 0 && mocida_gesture_has(g, UI_NATIVE_SWIPE) &&
               (distance2 >= 48 * 48 || g->vx * g->vx + g->vy * g->vy >= 0.35 * 0.35)) {
        const int tx = x - g->originX, ty = y - g->originY;
        const int dir = abs(tx) >= abs(ty) ? (tx < 0 ? 1 : 2) : (ty < 0 ? 3 : 4);
        mocida_gesture_emit(g, UI_NATIVE_SWIPE, dir, action, ctx);
    } else if (!g->held && inside && distance2 <= 100) {
        if (mocida_gesture_has(g, UI_NATIVE_DOUBLE_TAP) && g->tapAt &&
            now >= g->tapAt && now - g->tapAt <= 420 &&
            mocida_gesture_distance2(x, y, g->tapX, g->tapY) <= 144) {
            mocida_gesture_emit(g, UI_NATIVE_DOUBLE_TAP, 0, action, ctx);
            g->tapAt = 0;
        } else {
            if (mocida_gesture_has(g, UI_NATIVE_TAP)) mocida_gesture_emit(g, UI_NATIVE_TAP, 0, action, ctx);
            g->tapAt = now;
            g->tapX = x;
            g->tapY = y;
        }
    }
    mocida_gesture_cancel(g);
}
#endif
