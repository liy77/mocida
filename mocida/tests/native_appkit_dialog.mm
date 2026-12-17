/* AppKit-owned panel/modal event routing; never show either window. */
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <uikit/native.h>

enum { SHOW, OTHER, DIALOG, ACCEPT, COUNT };
typedef struct {
    UINativeControl *controls;
    int show, other, accepted, error;
} Test;

#define REQUIRE(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static NSButton *button(NSView *root, NSString *label) {
    if ([root isKindOfClass:NSButton.class] && [((NSButton *)root).title isEqualToString:label])
        return (NSButton *)root;
    for (NSView *child in root.subviews) {
        NSButton *match = button(child, label);
        if (match) return match;
    }
    return nil;
}

static int edited(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = (Test *)context;
    (void)text;
    REQUIRE(t, value == 1);
    if (index == SHOW) {
        ++t->show;
        t->controls[DIALOG].value = 1;
    } else if (index == OTHER) {
        ++t->other;
    } else if (index == ACCEPT) {
        ++t->accepted;
        t->controls[DIALOG].value = 0;
    } else {
        REQUIRE(t, 0 && "unexpected control");
    }
    return 0;
}

static int poll(void *context) {
    Test *t = (Test *)context;
    NSWindow *window = nil;
    NSPanel *dialog = nil;
    for (NSWindow *candidate in NSApp.windows) {
        if ([candidate.title isEqualToString:@"Mocida AppKit modal verification"]) window = candidate;
        if ([candidate.title isEqualToString:@"Confirm deployment"] &&
            [candidate isKindOfClass:NSPanel.class]) dialog = (NSPanel *)candidate;
    }
    REQUIRE(t, window && dialog && !window.visible && !dialog.visible);
    REQUIRE(t, dialog.worksWhenModal);
    NSButton *show = button(window.contentView, @"Open modal");
    NSButton *other = button(window.contentView, @"Other action");
    NSButton *accept = button(dialog.contentView, @"Confirm");
    REQUIRE(t, show && other && accept);
    [accept performClick:nil];
    REQUIRE(t, !t->accepted);
    [show performClick:nil];
    REQUIRE(t, t->show == 1);
    [other performClick:nil];
    REQUIRE(t, !t->other);
    [accept performClick:nil];
    REQUIRE(t, t->accepted == 1);
    [other performClick:nil];
    REQUIRE(t, t->other == 1);
    return 1;
}

int main(void) {
    @autoreleasepool {
        UINativeControl controls[COUNT] = {};
        controls[SHOW] = { UI_NATIVE_BUTTON, "Open modal", 8, 8, 180, 36 };
        controls[OTHER] = { UI_NATIVE_BUTTON, "Other action", 8, 54, 180, 36 };
        controls[DIALOG] = { UI_NATIVE_DIALOG, "Confirm deployment", 26, 16, 216, 160 };
        controls[ACCEPT] = { UI_NATIVE_BUTTON, "Confirm", 8, 92, 170, 36 };
        const UINativeContainerInfo tree[COUNT] = {
            { -1, 0, NULL, 0 }, { -1, 0, NULL, 0 }, { -1, 0, NULL, 0 }, { DIALOG, 0, NULL, 0 },
        };
        Test t = {};
        t.controls = controls;
        UINativeView view = {};
        view.title = "Mocida AppKit modal verification";
        view.width = 268;
        view.height = 192;
        view.flags = UI_NATIVE_HIDDEN;
        view.controls = controls;
        view.count = COUNT;
        view.userData = &t;
        view.onEvent = edited;
        view.onPoll = poll;
        REQUIRE(&t, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
        REQUIRE(&t, !t.error && t.show == 1 && t.other == 1 && t.accepted == 1);
        puts("AppKit: owned NSPanel and modal action gating verified");
    }
    return 0;
}
