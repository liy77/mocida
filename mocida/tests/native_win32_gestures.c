/* Hidden Win32 pointer path, without global input injection. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <uikit/native.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef struct {
    HWND window;
    int events[8];
    char latest[64];
    int count, error;
} Test;

#define CHECK(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static BOOL CALLBACK find(HWND window, LPARAM data) {
    wchar_t title[64];
    GetWindowTextW(window, title, 64);
    if (!wcscmp(title, L"Mocida gestures regression")) ((Test *)data)->window = window;
    return TRUE;
}

static int event(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = (Test *)context;
    CHECK(t, index == 0 && t->count < 8 && text && strlen(text) < sizeof(t->latest));
    t->events[t->count++] = value;
    memcpy(t->latest, text, strlen(text) + 1);
    return 0;
}

static int poll(void *context) {
    Test *t = context;
    EnumThreadWindows(GetCurrentThreadId(), find, (LPARAM)t);
    CHECK(t, t->window && !IsWindowVisible(t->window));
    HWND control = GetWindow(t->window, GW_CHILD);
    CHECK(t, control);
    const UINT dpi = GetDpiForWindow(t->window);
    const LPARAM start = MAKELPARAM(MulDiv(34, dpi, 96), MulDiv(34, dpi, 96));
    const LPARAM farther = MAKELPARAM(MulDiv(84, dpi, 96), MulDiv(38, dpi, 96));
    SendMessageW(control, WM_LBUTTONDOWN, MK_LBUTTON, start);
    SendMessageW(control, WM_LBUTTONUP, 0, start);
    CHECK(t, t->count == 1 && t->events[0] == 1);
    CHECK(t, !strcmp(t->latest, "54,49,0,0,0"));
    SendMessageW(control, WM_LBUTTONDOWN, MK_LBUTTON, start);
    SendMessageW(control, WM_MOUSEMOVE, MK_LBUTTON, farther);
    SendMessageW(control, WM_LBUTTONUP, 0, farther);
    CHECK(t, t->count == 4 && t->events[1] == 4 && t->events[2] == 5 && t->events[3] == 6);
    CHECK(t, !strcmp(t->latest, "104,53,50,4,0"));
    /* Pointer capture loss must cancel the gesture without synthesizing tap. */
    SendMessageW(control, WM_LBUTTONDOWN, MK_LBUTTON, start);
    SendMessageW(control, WM_CAPTURECHANGED, 0, 0);
    SendMessageW(control, WM_LBUTTONUP, 0, start);
    CHECK(t, t->count == 4);
    return 1;
}

int main(void) {
    UINativeControl control = {
        .kind = UI_NATIVE_GESTURE, .x = 20, .y = 15, .width = 180, .height = 100,
        .value = (1 << (1 - 1)) | (1 << (4 - 1)) | (1 << (5 - 1)) | (1 << (6 - 1)),
        .minimum = 500, .maximum = 8,
    };
    Test t = {0};
    UINativeView view = {
        .title = "Mocida gestures regression", .width = 250, .height = 150, .flags = UI_NATIVE_HIDDEN,
        .controls = &control, .count = 1, .userData = &t, .onEvent = event, .onPoll = poll,
    };
    CHECK(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE);
    CHECK(&t, !t.error && t.count == 4);
    puts("Win32: actual HWND tap/drag coordinates, ordering and capture cancellation verified");
    return 0;
}
