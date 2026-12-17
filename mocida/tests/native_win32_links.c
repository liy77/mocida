/* Exercise keyboard and pointer activation without opening an external app. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <uikit/native.h>
#include <stdio.h>

typedef struct { int events, done; } Probe;

static int activate(void *data, int32_t index, int32_t value, const char *text) {
    Probe *probe = data;
    if (index || value != 1 || text) return 1;
    ++probe->events;
    return 0;
}

static int poll(void *data) {
    Probe *probe = data;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", L"Mocida link probe");
    if (!window || GetWindowThreadProcessId(window, NULL) != GetCurrentThreadId()) return 1;
    HWND link = GetDlgItem(window, 100);
    if (!link || !(GetWindowLongPtrW(link, GWL_STYLE) & WS_TABSTOP)) return 1;
    LOGFONTW font;
    if (!GetObjectW((HFONT)SendMessageW(link, WM_GETFONT, 0, 0), sizeof(font), &font) ||
        !font.lfUnderline) return 1;
    SendMessageW(link, WM_KEYDOWN, VK_RETURN, 0);
    if (probe->events != 1) return 1;
    SendMessageW(link, BM_CLICK, 0, 0);
    probe->done = probe->events == 2;
    return 1;
}

int main(void) {
    Probe probe = {0};
    UINativeControl link = {.kind = UI_NATIVE_LINK, .text = "Guide & API", .width = 220, .height = 40};
    UINativeView view = {.title = "Mocida link probe", .width = 240, .height = 90,
                         .flags = UI_NATIVE_HIDDEN, .controls = &link, .count = 1,
                         .userData = &probe, .onEvent = activate, .onPoll = poll};
    link.assetPath = "file:///local";
    if (UINative_Run(&view) != UI_NATIVE_INVALID) return 1;
    link.assetPath = "https://user@example.org/";
    if (UINative_Run(&view) != UI_NATIVE_INVALID) return 1;
    link.assetPath = NULL;
    if (UINative_Run(&view) != UI_NATIVE_COMPLETE || !probe.done) {
        fprintf(stderr, "Link activation failed: events=%d\n", probe.events);
        return 1;
    }
    puts("Win32: link target validation, underline, tab stop, Enter and button activation passed");
    return 0;
}
