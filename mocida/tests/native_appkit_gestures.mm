/* Exercise AppKit's live event methods on a hidden native gesture surface. */
#import <AppKit/AppKit.h>
#include <uikit/native.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int count, events[8], error;
    char payload[96];
} Test;

#define REQUIRE(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static int event(void *data, int32_t index, int32_t value, const char *text) {
    Test *t = (Test *)data;
    REQUIRE(t, index == 0 && t->count < 8 && text && strlen(text) < sizeof(t->payload));
    t->events[t->count++] = value;
    memcpy(t->payload, text, strlen(text) + 1);
    return 0;
}

static NSEvent *pointer(NSView *view, NSEventType type, int x, int y) {
    const NSPoint p = [view convertPoint:NSMakePoint(x, y) toView:nil];
    return [NSEvent mouseEventWithType:type
        location:p modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
        windowNumber:view.window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
}

static int poll(void *data) {
    Test *t = (Test *)data;
    NSWindow *window = nil;
    for (NSWindow *w in NSApp.windows)
        if ([w.title isEqualToString:@"Mocida AppKit pointer probe"]) { window = w; break; }
    REQUIRE(t, window && !window.visible);
    NSView *area = nil;
    for (NSView *view in window.contentView.subviews)
        if (NSEqualSizes(view.frame.size, NSMakeSize(180, 100))) { area = view; break; }
    REQUIRE(t, area);
    NSEvent *start = pointer(area, NSEventTypeLeftMouseDown, 34, 34);
    NSEvent *tap = pointer(area, NSEventTypeLeftMouseUp, 34, 34);
    NSEvent *drag = pointer(area, NSEventTypeLeftMouseDragged, 84, 38);
    NSEvent *end = pointer(area, NSEventTypeLeftMouseUp, 84, 38);
    REQUIRE(t, start && tap && drag && end);
    [area mouseDown:start];
    [area mouseUp:tap];
    REQUIRE(t, t->count == 1 && t->events[0] == UI_NATIVE_TAP);
    REQUIRE(t, !strcmp(t->payload, "54,49,0,0,0"));
    [area mouseDown:start];
    [area mouseDragged:drag];
    [area mouseUp:end];
    REQUIRE(t, t->count == 4 && t->events[1] == UI_NATIVE_DRAG_START &&
        t->events[2] == UI_NATIVE_DRAG_CHANGE && t->events[3] == UI_NATIVE_DRAG_END);
    REQUIRE(t, !strcmp(t->payload, "104,53,50,4,0"));
    return 1;
}

int main(void) {
    @autoreleasepool {
        UINativeControl area = {};
        area.kind = UI_NATIVE_GESTURE;
        area.x = 20;
        area.y = 15;
        area.width = 180;
        area.height = 100;
        area.value = (1 << (UI_NATIVE_TAP-1)) | (1 << (UI_NATIVE_DRAG_START-1)) |
                     (1 << (UI_NATIVE_DRAG_CHANGE-1)) | (1 << (UI_NATIVE_DRAG_END-1));
        area.minimum = 500;
        area.maximum = 8;
        Test t = {};
        UINativeView view = {};
        view.title = "Mocida AppKit pointer probe";
        view.width = 250;
        view.height = 150;
        view.flags = UI_NATIVE_HIDDEN;
        view.controls = &area;
        view.count = 1;
        view.userData = &t;
        view.onEvent = event;
        view.onPoll = poll;
        REQUIRE(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE);
        REQUIRE(&t, !t.error && t.count == 4);
        puts("AppKit: actual view tap/drag coordinate routing verified");
    }
    return 0;
}
