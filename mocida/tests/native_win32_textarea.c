/* Hidden stock EDIT regression. No global keyboard/clipboard interaction. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <uikit/native.h>

static const wchar_t title[] = L"Mocida native multiline probe";
typedef struct {
    UINativeControl *control;
    HWND window;
    int events, error;
} Test;

#define REQUIRE(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static BOOL CALLBACK find_window(HWND w, LPARAM data) {
    wchar_t text[64];
    GetWindowTextW(w, text, 64);
    if (wcscmp(text, title)) return TRUE;
    ((Test *)data)->window = w;
    return FALSE;
}

static int edited(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = context;
    REQUIRE(t, index == 0 && value == 0 && text);
    REQUIRE(t, !strcmp(text, "Caf\303\251\nsecond line!"));
    t->control->text = "Caf\303\251\nsecond line!";
    t->events++;
    return 0;
}

static int poll(void *context) {
    Test *t = context;
    EnumThreadWindows(GetCurrentThreadId(), find_window, (LPARAM)t);
    REQUIRE(t, t->window && !IsWindowVisible(t->window));
    HWND edit = GetWindow(t->window, GW_CHILD);
    REQUIRE(t, edit && (GetWindowLongPtrW(edit, GWL_STYLE) & ES_MULTILINE));
    wchar_t value[64];
    GetWindowTextW(edit, value, 64);
    REQUIRE(t, !wcscmp(value, L"Caf\u00e9\r\nsecond line"));
    REQUIRE(t, SendMessageW(edit, EM_GETLINECOUNT, 0, 0) == 2);
    const DWORD length = (DWORD)wcslen(value);
    SendMessageW(edit, EM_SETSEL, length, length);
    SendMessageW(edit, EM_REPLACESEL, TRUE, (LPARAM)L"!");
    REQUIRE(t, t->events == 1);
    REQUIRE(t, SendMessageW(edit, EM_CANUNDO, 0, 0));
    DWORD first = 0, last = 0;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&first, (LPARAM)&last);
    REQUIRE(t, first == length + 1 && last == first);
    return 1;
}

int main(void) {
    UINativeControl area = {
        .kind = UI_NATIVE_TEXTAREA, .text = "Caf\303\251\nsecond line", .width = 240, .height = 108,
    };
    Test t = { .control = &area };
    UINativeView view = {
        .title = "Mocida native multiline probe", .width = 260, .height = 128,
        .flags = UI_NATIVE_HIDDEN, .controls = &area, .count = 1,
        .onEvent = edited, .onPoll = poll, .userData = &t,
    };
    REQUIRE(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE);
    REQUIRE(&t, t.events == 1 && !t.error);
    puts("Win32: native multiline Unicode, LF model, edit callback, caret and undo verified");
    return 0;
}
