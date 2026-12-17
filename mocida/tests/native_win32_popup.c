/* Real Win32 button dispatch and painted pixels without stealing focus. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <uikit/native.h>

enum { ACTIVITY, OPEN_CARD, OTHER, CARD, DISMISS, COUNT };
typedef struct {
    UINativeControl *controls;
    int opened, other, dismissed, failed;
} Test;

#define CHECK(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->failed = 1; return 1; \
} } while (0)

static int on_event(void *data, int32_t index, int32_t value, const char *text) {
    Test *t = data;
    (void)text;
    CHECK(t, value == 1);
    switch (index) {
    case OPEN_CARD: ++t->opened; t->controls[CARD].value = 1; break;
    case OTHER: ++t->other; break;
    case DISMISS: ++t->dismissed; t->controls[CARD].value = 0; break;
    default: CHECK(t, 0);
    }
    return 0;
}

static unsigned frame(HWND w) {
    RECT rect;
    GetClientRect(w, &rect);
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bitmap = CreateBitmap(rect.right, rect.bottom, 1, 32, NULL);
    HGDIOBJ old = SelectObject(dc, bitmap);
    SendMessageW(w, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
    unsigned hash = 0;
    for (int y = 0; y < rect.bottom; ++y)
        for (int x = 0; x < rect.right; ++x)
            hash = (hash * 16777619u) ^ GetPixel(dc, x, y);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return hash;
}

static int poll(void *data) {
    Test *t = data;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", L"Mocida popup verification");
    CHECK(t, window && !IsWindowVisible(window));
    HWND popup = GetDlgItem(window, 100 + CARD);
    HWND spinner = GetDlgItem(window, 100 + ACTIVITY);
    HWND dismiss = GetDlgItem(popup, 100 + DISMISS);
    CHECK(t, spinner && popup && dismiss && !(GetWindowLongPtrW(popup, GWL_STYLE) & WS_VISIBLE));
    SendMessageW(dismiss, BM_CLICK, 0, 0);
    CHECK(t, !t->dismissed);
    SendMessageW(GetDlgItem(window, 100 + OPEN_CARD), BM_CLICK, 0, 0);
    CHECK(t, t->opened && IsWindowEnabled(window) && (GetWindowLongPtrW(popup, GWL_STYLE) & WS_VISIBLE));
    SendMessageW(GetDlgItem(window, 100 + OTHER), BM_CLICK, 0, 0);
    CHECK(t, t->other == 1);
    SendMessageW(dismiss, BM_CLICK, 0, 0);
    CHECK(t, t->dismissed == 1 && !(GetWindowLongPtrW(popup, GWL_STYLE) & WS_VISIBLE));
    unsigned first = frame(spinner);
    Sleep(100);
    CHECK(t, first != frame(spinner));
    return 1;
}

int main(void) {
    UINativeControl controls[COUNT] = {
        [ACTIVITY] = { .kind = UI_NATIVE_SPINNER, .x = 12, .y = 12, .width = 32, .height = 32 },
        [OPEN_CARD] = { .kind = UI_NATIVE_BUTTON, .text = "Details", .x = 52, .y = 12, .width = 180, .height = 36 },
        [OTHER] = { .kind = UI_NATIVE_BUTTON, .text = "Other", .x = 52, .y = 52, .width = 180, .height = 36 },
        [CARD] = { .kind = UI_NATIVE_POPUP, .x = 52, .y = 96, .width = 212, .height = 68, .textColor = 0xffdaeaff },
        [DISMISS] = { .kind = UI_NATIVE_BUTTON, .text = "Dismiss", .x = 16, .y = 16, .width = 180, .height = 36 },
    };
    UINativeContainerInfo tree[COUNT] = {
        { .parent = -1 }, { .parent = -1 }, { .parent = -1 }, { .parent = -1 }, { .parent = CARD },
    };
    Test test = { .controls = controls };
    UINativeView view = {
        .title = "Mocida popup verification", .width = 320, .height = 190, .flags = UI_NATIVE_HIDDEN,
        .controls = controls, .count = COUNT, .userData = &test, .onEvent = on_event, .onPoll = poll,
    };
    CHECK(&test, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
    CHECK(&test, !test.failed && test.opened == 1 && test.dismissed == 1);
    puts("Win32: spinner pixels change, hidden popup actions are suppressed and visible cards remain non-modal");
    return 0;
}
