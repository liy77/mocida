#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <uikit/native.h>

static const wchar_t title[] = L"Mocida hidden native Spinner fixture";
typedef struct { int events, ticks, failed, paints, timers; } Test;

static int event(void *data, int32_t index, int32_t value, const char *text) {
    (void)index; (void)value; (void)text;
    ++((Test *)data)->events;
    return 0;
}

static BOOL CALLBACK find_host(HWND wnd, LPARAM data) {
    wchar_t caption[128];
    if (GetWindowTextW(wnd, caption, (int)_countof(caption)) && wcscmp(caption, title) == 0) {
        *(HWND *)data = wnd;
        return FALSE;
    }
    return TRUE;
}

static LRESULT CALLBACK observe(HWND wnd, UINT msg, WPARAM wp, LPARAM lp,
                                UINT_PTR token, DWORD_PTR data) {
    Test *test = (Test *)data;
    if (msg == WM_TIMER) ++test->timers;
    if (msg == WM_PAINT) ++test->paints;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(wnd, observe, token);
    return DefSubclassProc(wnd, msg, wp, lp);
}

static int poll(void *data) {
    Test *test = data;
    HWND host = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_host, (LPARAM)&host);
    if (!host) { test->failed = 1; return 1; }
    ++test->ticks;
    if (test->ticks == 1) {
        for (int i = 0; i < 2; ++i) {
            const HWND child = GetDlgItem(host, 100 + i);
            wchar_t name[64];
            const LONG_PTR style = child ? GetWindowLongPtrW(child, GWL_STYLE) : 0;
            if (!child || !GetClassNameW(child, name, (int)_countof(name)) ||
                wcscmp(name, PROGRESS_CLASSW) || !(style & PBS_MARQUEE) ||
                !!(style & WS_VISIBLE) != (i == 0) || IsWindowVisible(child) ||
                !SetWindowSubclass(child, observe, 19, (DWORD_PTR)test)) {
                test->failed = 1;
                return 1;
            }
        }
    }
    return test->ticks >= 4;
}

int main(void) {
    Test test = {0};
    UINativeControl controls[] = {
        {.kind = UI_NATIVE_SPINNER, .x = 10, .y = 10, .width = 32, .height = 32, .value = 1},
        {.kind = UI_NATIVE_SPINNER, .x = 55, .y = 10, .width = 32, .height = 32, .value = 0},
    };
    UINativeView view = {.title = "Mocida hidden native Spinner fixture",
        .width = 100, .height = 60, .flags = UI_NATIVE_HIDDEN,
        .controls = controls, .count = 2, .userData = &test, .onEvent = event, .onPoll = poll};
    const int status = UINative_Run(&view);
    if (status != UI_NATIVE_COMPLETE || test.failed || test.ticks != 4 ||
        test.events || test.paints || test.timers) {
        fprintf(stderr, "Spinner: status=%d failed=%d ticks=%d events=%d paints=%d timers=%d\n",
                status, test.failed, test.ticks, test.events, test.paints, test.timers);
        return 1;
    }
    controls[0].value = 2;
    return UINative_Run(&view) == UI_NATIVE_INVALID ? 0 : 1;
}
