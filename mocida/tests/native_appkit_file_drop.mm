/* A private pasteboard exercises native AppKit drop callbacks without Finder or clipboard effects. */
#import <AppKit/AppKit.h>
#include <uikit/native.h>
#include <stdio.h>

@interface MocidaDropFixture : NSObject
@property(nonatomic, strong) NSPasteboard *draggingPasteboard;
- (NSDragOperation)draggingSourceOperationMask;
@end
@implementation MocidaDropFixture
- (NSDragOperation)draggingSourceOperationMask { return NSDragOperationCopy; }
@end

typedef struct { int count, error; } Test;
#define REQUIRE(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static int event(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = (Test *)context;
    REQUIRE(t, index == 0 && value == 1 && text && t->count < 2);
    NSString *expected = t->count ? @"/tmp/MocidaFixture/two.txt" : @"/tmp/MocidaFixture/Café 01.png";
    NSString *path = [NSString stringWithUTF8String:text];
    REQUIRE(t, [path.precomposedStringWithCanonicalMapping isEqualToString:expected]);
    t->count++;
    return 0;
}

static int poll(void *context) {
    Test *t = (Test *)context;
    NSWindow *window = nil;
    for (NSWindow *w in NSApp.windows)
        if ([w.title isEqualToString:@"Mocida AppKit local drop"]) { window = w; break; }
    REQUIRE(t, window && !window.visible);
    NSView *area = nil;
    for (NSView *w in window.contentView.subviews)
        if ([w isKindOfClass:NSBox.class]) { area = w; break; }
    REQUIRE(t, area);
    MocidaDropFixture *fixture = [MocidaDropFixture new];
    fixture.draggingPasteboard = [NSPasteboard pasteboardWithUniqueName];
    [fixture.draggingPasteboard clearContents];
    BOOL wrote = [fixture.draggingPasteboard writeObjects:@[
        [NSURL fileURLWithPath:@"/tmp/MocidaFixture/Café 01.png" isDirectory:NO],
        [NSURL URLWithString:@"file://not-local.example/tmp/skip.txt"],
        [NSURL fileURLWithPath:@"/tmp/MocidaFixture/two.txt" isDirectory:NO],
    ]];
    REQUIRE(t, wrote);
    id<NSDraggingInfo> drag = (id<NSDraggingInfo>)fixture;
    REQUIRE(t, [area draggingEntered:drag] == NSDragOperationCopy);
    REQUIRE(t, [area performDragOperation:drag]);
    [fixture.draggingPasteboard releaseGlobally];
    REQUIRE(t, t->count == 2);
    return 1;
}

int main(void) {
    @autoreleasepool {
        UINativeControl c = {};
        c.kind = UI_NATIVE_FILE_DROP;
        c.x = 8; c.y = 8; c.width = 220; c.height = 90;
        Test t = {};
        UINativeView view = {};
        view.title = "Mocida AppKit local drop";
        view.width = 240;
        view.height = 110;
        view.flags = UI_NATIVE_HIDDEN;
        view.controls = &c;
        view.count = 1;
        view.userData = &t;
        view.onEvent = event;
        view.onPoll = poll;
        REQUIRE(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE && !t.error && t.count == 2);
        puts("AppKit: private pasteboard delivered local Unicode paths and rejected a remote file URI");
    }
    return 0;
}
