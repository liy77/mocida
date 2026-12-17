/* Real AppKit child NSView; hidden/visible changes never create a modal window. */
#import <AppKit/AppKit.h>
#include <uikit/native.h>
#include <stdio.h>

enum { OPEN, BACKGROUND, CARD, ACTION, COUNT };
typedef struct Test {
    UINativeControl *controls;
    int events[COUNT], failed;
} Test;

#define CHECK(t, c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); (t)->failed=1; return 1; } } while (0)

static int action(void *data, int32_t index, int32_t value, const char *text) {
    (void)value;
    (void)text;
    Test *t = (Test *)data;
    ++t->events[index];
    if (index == OPEN) t->controls[CARD].value = 1;
    if (index == ACTION) t->controls[CARD].value = 0;
    return 0;
}

static NSButton *button(NSView *node, NSString *label) {
    if ([node isKindOfClass:NSButton.class] && [((NSButton *)node).title isEqualToString:label])
        return (NSButton *)node;
    for (NSView *child in node.subviews) {
        NSButton *match = button(child, label);
        if (match) return match;
    }
    return nil;
}

static void click(NSButton *button) {
    [button sendAction:button.action to:button.target];
}

static int poll(void *data) {
    Test *t = (Test *)data;
    NSWindow *window = nil;
    for (NSWindow *candidate in NSApp.windows)
        if ([candidate.title isEqualToString:@"Mocida test AppKit popup"]) window = candidate;
    CHECK(t, window && !window.visible && !window.attachedSheet);
    NSButton *open = button(window.contentView, @"Open popup");
    NSButton *background = button(window.contentView, @"Background control");
    NSButton *item = button(window.contentView, @"Dismiss");
    CHECK(t, open && background && item);
    NSView *card = item.superview;
    CHECK(t, card && card.hidden && card.superview == window.contentView);
    CHECK(t, window.contentView.subviews.lastObject == card);
    click(item);
    CHECK(t, t->events[ACTION] == 0);
    click(open);
    CHECK(t, t->events[OPEN] == 1 && !card.hidden && !window.attachedSheet);
    click(background);
    CHECK(t, t->events[BACKGROUND] == 1);
    click(item);
    CHECK(t, t->events[ACTION] == 1 && card.hidden && !window.attachedSheet);
    return 1;
}

int main(void) {
    @autoreleasepool {
        UINativeControl controls[COUNT] = {
            {.kind = UI_NATIVE_BUTTON, .text = "Open popup", .x = 10, .y = 10, .width = 140, .height = 36},
            {.kind = UI_NATIVE_BUTTON, .text = "Background control", .x = 45, .y = 85, .width = 140, .height = 36},
            {.kind = UI_NATIVE_POPUP, .text = "Card", .x = 32, .y = 70, .width = 200, .height = 70},
            {.kind = UI_NATIVE_BUTTON, .text = "Dismiss", .x = 16, .y = 13, .width = 130, .height = 36},
        };
        const UINativeContainerInfo tree[COUNT] = {
            {.parent = -1}, {.parent = -1}, {.parent = -1}, {.parent = CARD},
        };
        Test test = {.controls = controls};
        const UINativeView view = {.title = "Mocida test AppKit popup", .width = 330, .height = 220,
            .flags = UI_NATIVE_HIDDEN, .controls = controls, .count = COUNT,
            .userData = &test, .onEvent = action, .onPoll = poll};
        CHECK(&test, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
        CHECK(&test, !test.failed && test.events[ACTION] == 1);
        puts("AppKit: popup is an overlaid NSView with stock children and independent background input");
    }
    return 0;
}
