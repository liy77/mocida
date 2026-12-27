/* Deterministic recognition across all hosts: no physics, timer, or screen. */
#include "gesture_input.h"
#include "mouse_events.h"
#include <assert.h>
#include <string.h>

typedef struct Trace {
    int events[24];
    char payload[96];
    int last;
} Trace;

static void emit(void *data, int kind, const char *text) {
    Trace *trace = data;
    assert(trace->last < 24);
    trace->events[trace->last++] = kind;
    assert(strlen(text) < sizeof(trace->payload));
    memcpy(trace->payload, text, strlen(text) + 1);
}

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

int main(void) {
    MocidaGesture state = {0};
    const UINativeControl spec = {
        .kind = UI_NATIVE_GESTURE, .value = UI_NATIVE_GESTURE_MASK, .minimum = 500, .maximum = 8,
    };
    Trace trace = {0};
    mocida_gesture_init(&state, &spec);
    mocida_gesture_move(&state, 10, 20, 1, 1, emit, &trace);
    REQUIRE(trace.last == 1 && trace.events[0] == UI_NATIVE_GESTURE_ENTER);
    mocida_gesture_down(&state, 10, 20, 10);
    mocida_gesture_up(&state, 10, 20, 1, 20, emit, &trace);
    REQUIRE(trace.last == 2 && trace.events[1] == UI_NATIVE_TAP);
    mocida_gesture_down(&state, 13, 22, 38);
    mocida_gesture_up(&state, 13, 22, 1, 52, emit, &trace);
    REQUIRE(trace.last == 3 && trace.events[2] == UI_NATIVE_DOUBLE_TAP);
    mocida_gesture_down(&state, 10, 20, 70);
    mocida_gesture_hold(&state, 569, emit, &trace);
    REQUIRE(trace.last == 3);
    mocida_gesture_hold(&state, 570, emit, &trace);
    mocida_gesture_hold(&state, 671, emit, &trace);
    mocida_gesture_up(&state, 10, 20, 1, 690, emit, &trace);
    REQUIRE(trace.last == 4 && trace.events[3] == UI_NATIVE_LONG_PRESS);

    mocida_gesture_down(&state, 6, 4, 1000);
    mocida_gesture_move(&state, 10, 6, 1, 1030, emit, &trace);
    REQUIRE(trace.last == 4);
    mocida_gesture_move(&state, 10, 18, 1, 1050, emit, &trace);
    REQUIRE(trace.last == 6 && trace.events[4] == UI_NATIVE_DRAG_START &&
        trace.events[5] == UI_NATIVE_DRAG_CHANGE && !strcmp(trace.payload, "10,18,4,14,0"));
    mocida_gesture_up(&state, 10, 28, 0, 1060, emit, &trace);
    REQUIRE(trace.last == 7 && trace.events[6] == UI_NATIVE_DRAG_END);

    /* A swipe-only area does not claim continuous drag. */
    state.mask = 1 << (UI_NATIVE_SWIPE - 1);
    mocida_gesture_down(&state, 50, 50, 1200);
    mocida_gesture_move(&state, 47, 14, 1, 1260, emit, &trace);
    mocida_gesture_up(&state, 48, 0, 1, 1290, emit, &trace);
    REQUIRE(trace.last == 8 && trace.events[7] == UI_NATIVE_SWIPE &&
        !strcmp(trace.payload, "48,0,-2,-50,3"));
    mocida_gesture_down(&state, 40, 40, 1300);
    mocida_gesture_cancel(&state);
    mocida_gesture_up(&state, 100, 40, 1, 1310, emit, &trace);
    REQUIRE(trace.last == 8);

    /* A view that repaints under the pointer sends motion that went nowhere: still a click. */
    const unsigned all = 0x1fe;
    MocidaPointer pointer = {0};
    mocida_mouse_press(&pointer, 20, 10);
    mocida_mouse_held(&pointer, 0, 20, 10, 1, all);
    mocida_mouse_held(&pointer, 0, 21, 11, 1, all);
    REQUIRE(mocida_mouse_release(&pointer, 1) == 1u << UI_NATIVE_MOUSE_CLICK);
    mocida_mouse_press(&pointer, 20, 10);
    REQUIRE(mocida_mouse_held(&pointer, 0, 20, 19, 1, all) == 1u << UI_NATIVE_MOUSE_DRAG);
    REQUIRE(mocida_mouse_held(&pointer, 0, 20, 11, 1, all) == 1u << UI_NATIVE_MOUSE_DRAG);
    REQUIRE(mocida_mouse_release(&pointer, 1) == 1u << UI_NATIVE_MOUSE_DRAG_END);
    mocida_mouse_press(&pointer, 20, 10);
    REQUIRE(mocida_mouse_held(&pointer, 1, 20, 10, 1, all) == 1u << UI_NATIVE_MOUSE_DRAG);
    REQUIRE(mocida_mouse_release(&pointer, 1) == 1u << UI_NATIVE_MOUSE_DRAG_END);
    puts("Native recognizer: hover, tap, double, long, drag, swipe and cancellation verified");
    return 0;
}
