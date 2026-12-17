/* Browser policy is testable without importing a platform browser or opening a window. */
#include "web_input.h"
#include <uikit/native.h>
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

int main(void) {
    static const char *allowed[] = {
        "about:blank", "http://127.0.0.1:8080/", "https://[::1]/", "https://example.invalid/a@b"
    };
    static const char *denied[] = {
        NULL, "", "about:config", "file:///tmp/foo", "javascript:void(0)", "data:text/html,x",
        "app://local/about", "http://", "http:///example.invalid", "https://user@example.invalid/",
        "https://user:pass@example.invalid", "https://example.invalid\\@test", " https://example.invalid/",
        "https://example.invalid/\r\n"
    };
    for (unsigned i = 0; i < sizeof(allowed) / sizeof(*allowed); ++i)
        CHECK(mocida_native_web_url(allowed[i]));
    UINativeControl control = {.kind = UI_NATIVE_WEBVIEW, .width = 60, .height = 48};
    UINativeView view = {.title = "Never opens", .width = 120, .height = 80,
        .flags = UI_NATIVE_HIDDEN, .count = 1, .controls = &control};
    for (unsigned i = 0; i < sizeof(denied) / sizeof(*denied); ++i) {
        CHECK(!mocida_native_web_url(denied[i]));
        control.text = denied[i];
        CHECK(UINative_Run(&view) == UI_NATIVE_INVALID);
    }
    if (!UINative_WebViewAvailable()) {
        control.text = "about:blank";
        CHECK(UINative_Run(&view) == UI_NATIVE_UNAVAILABLE);
    }
    puts("Native WebView blocks local/special/credentialed URLs before mounting");
    return 0;
}
