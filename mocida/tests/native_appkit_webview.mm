/* Real WKWebView with a private data store, exercised against in-memory markup. */
#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#include <uikit/native.h>
#include <stdio.h>

static NSString *const windowTitle = @"Mocida isolated AppKit web probe";
static NSString *const documentTitle = @"Mocida WKWebView fixture";

typedef struct Test {
    int launches, polls;
    bool submitted, privateStore, verified;
} Test;

static WKWebView *find_webview(NSView *view) {
    if ([view isKindOfClass:WKWebView.class]) return (WKWebView *)view;
    for (NSView *child in view.subviews) {
        WKWebView *web = find_webview(child);
        if (web) return web;
    }
    return nil;
}

static int on_page(void *data, int32_t index, int32_t value, const char *text) {
    (void)text;
    Test *test = (Test *)data;
    if (index == 0 && value == 1) ++test->launches;
    return 0;
}

static int poll(void *data) {
    Test *test = (Test *)data;
    for (NSWindow *window in NSApp.windows) {
        if (![window.title isEqualToString:windowTitle]) continue;
        WKWebView *web = find_webview(window.contentView);
        if (!web) continue;
        if (!test->submitted && test->launches > 0) {
            test->submitted = true;
            test->privateStore = !web.configuration.websiteDataStore.persistent;
            [web evaluateJavaScript:@"document.title='Mocida WKWebView fixture';"
                  completionHandler:nil]; // fixture uses native test access, not a production bridge
        }
        if ([web.title isEqualToString:documentTitle]) test->verified = true;
    }
    return test->verified || ++test->polls > 90;
}

int main(void) {
    @autoreleasepool {
        Test test = {};
        const UINativeControl browser = {.kind = UI_NATIVE_WEBVIEW, .text = "about:blank", .width = 340, .height = 220};
        const UINativeView view = {
            .title = windowTitle.UTF8String, .width = 340, .height = 220,
            .flags = UI_NATIVE_HIDDEN, .controls = &browser, .count = 1,
            .userData = &test, .onEvent = on_page, .onPoll = poll,
        };
        const int status = UINative_Run(&view);
        if (status != UI_NATIVE_COMPLETE || test.launches != 1 || !test.privateStore || !test.verified) {
            fprintf(stderr, "status=%d loads=%d private=%d verified=%d polls=%d\n",
                    status, test.launches, test.privateStore, test.verified, test.polls);
            return 1;
        }
        puts("AppKit: actual WKWebView completed the blank navigation, processed fixture content and used a non-persistent store");
        return 0;
    }
}
