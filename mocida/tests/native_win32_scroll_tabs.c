/* Exercise only this thread's own hidden Win32 controls, without desktop input. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <uikit/native.h>

enum { TABS, CHANNEL, VIEWPORT, FIRST, LINE1, LINE2, LINE3, LINE4, LAST, OPENED, COUNT };
static const wchar_t title[] = L"Mocida scroll and tabs regression";
typedef struct {
    UINativeControl *controls;
    HWND window;
    int layout_count, wide, high, failure;
    int tab_events, first_events, last_events, reject_tabs;
} Test;

#define CHECK(t, expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    (t)->failure = 1; return 1; \
} } while (0)

static BOOL CALLBACK find_view(HWND hwnd, LPARAM param) {
    wchar_t label[64];
    GetWindowTextW(hwnd, label, 64);
    if (wcscmp(label, title) != 0) return TRUE;
    ((Test *)param)->window = hwnd;
    return FALSE;
}

static HWND child(HWND parent, const wchar_t *name, const wchar_t *label, LONG_PTR style) {
    for (HWND hwnd = GetWindow(parent, GW_CHILD); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT)) {
        wchar_t type[64], text[64];
        GetClassNameW(hwnd, type, 64);
        GetWindowTextW(hwnd, text, 64);
        if (!wcscmp(type, name) && (!label || !wcscmp(text, label)) &&
            (GetWindowLongPtrW(hwnd, GWL_STYLE) & style) == style) return hwnd;
    }
    return NULL;
}

static void layout(void *context, int32_t width, int32_t height) {
    Test *t = context;
    t->controls[TABS].width = width - 48;
    t->wide = width;
    t->high = height;
    ++t->layout_count;
}

static int event(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = context;
    (void)text;
    if (index == TABS) {
        CHECK(t, value == 0 || value == 1);
        ++t->tab_events;
        t->controls[TABS].value = t->reject_tabs ? 0 : value;
        t->controls[CHANNEL].text = t->controls[TABS].value ? "Channel: 1" : "Channel: 0";
    } else if (index == FIRST || index == LAST) {
        CHECK(t, value == 1);
        if (index == FIRST) ++t->first_events;
        else ++t->last_events;
        t->controls[OPENED].text = t->first_events + t->last_events == 1 ? "Opened: 1" : "Opened: 2";
    } else {
        CHECK(t, 0 && "unexpected event");
    }
    return 0;
}

static int position(HWND viewport, int *maximum) {
    SCROLLINFO info = { sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS };
    if (!GetScrollInfo(viewport, SB_VERT, &info)) return -1;
    if (maximum) *maximum = info.nMax + 1 - (int)info.nPage;
    return info.nPos;
}

static int poll(void *context) {
    Test *t = context;
    EnumThreadWindows(GetCurrentThreadId(), find_view, (LPARAM)t);
    CHECK(t, t->window && !IsWindowVisible(t->window));
    HWND tab = child(t->window, WC_TABCONTROLW, NULL, 0);
    HWND viewport = child(t->window, L"Static", NULL, WS_VSCROLL);
    CHECK(t, tab && viewport && SendMessageW(tab, TCM_GETITEMCOUNT, 0, 0) == 2);
    HWND first = child(viewport, L"Button", L"Open first entry", 0);
    HWND last = child(viewport, L"Button", L"Open last entry", 0);
    CHECK(t, first && last);
    int max = 0;
    CHECK(t, position(viewport, &max) == 0 && max > 0);

    UINT dpi = GetDpiForWindow(t->window);
    CHECK(t, dpi > 0);
    const POINT hit = { MulDiv(150, dpi, 96), MulDiv(114, dpi, 96) };
    CHECK(t, ChildWindowFromPoint(viewport, hit) != last);
    CHECK(t, SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 0);
    SendMessageW(tab, WM_KEYDOWN, VK_RIGHT, 0);
    SendMessageW(tab, WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(t, SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 1 && t->tab_events == 1);
    CHECK(t, child(t->window, L"Static", L"Channel: 1", 0));
    SendMessageW(first, BM_CLICK, 0, 0);
    CHECK(t, t->first_events == 1 && t->last_events == 0);

    UINT lines = 3;
    (void)SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    SendMessageW(viewport, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)-WHEEL_DELTA), 0);
    int wheel = position(viewport, NULL);
    CHECK(t, wheel >= 0 && (lines == 0 ? wheel == 0 : wheel > 0));
    SendMessageW(viewport, WM_VSCROLL, SB_BOTTOM, 0);
    CHECK(t, position(viewport, NULL) == max && ChildWindowFromPoint(viewport, hit) == last);

    RECT r;
    CHECK(t, GetWindowRect(t->window, &r));
    int old_w = t->wide, old_h = t->high, old_layouts = t->layout_count;
    CHECK(t, SetWindowPos(t->window, NULL, 0, 0, r.right - r.left + MulDiv(96, dpi, 96),
          r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    CHECK(t, t->layout_count > old_layouts && t->wide == old_w + 96 && t->high == old_h);
    CHECK(t, position(viewport, NULL) == max && ChildWindowFromPoint(viewport, hit) == last);
    CHECK(t, SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 1 && t->tab_events == 1);

    SendMessageW(viewport, WM_VSCROLL, SB_TOP, 0);
    CHECK(t, position(viewport, NULL) == 0 && ChildWindowFromPoint(viewport, hit) != last);
    /* Simulate the notification a tab-focus transition delivers, without
     * foregrounding a window, changing global input or stealing actual focus. */
    SendMessageW(last, WM_SETFOCUS, 0, 0);
    CHECK(t, position(viewport, NULL) == max && ChildWindowFromPoint(viewport, hit) == last);
    SendMessageW(last, BM_CLICK, 0, 0);
    CHECK(t, t->first_events == 1 && t->last_events == 1);
    CHECK(t, child(t->window, L"Static", L"Opened: 2", 0));
    SendMessageW(tab, WM_KEYDOWN, VK_HOME, 0);
    CHECK(t, SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 0 && t->tab_events == 2);
    /* A host callback may veto selection. One physical action must not
     * dispatch twice when the platform sends a synchronous notification. */
    t->reject_tabs = 1;
    SendMessageW(tab, WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(t, SendMessageW(tab, TCM_GETCURSEL, 0, 0) == 0 && t->tab_events == 3);
    CHECK(t, child(t->window, L"Static", L"Channel: 0", 0));
    return 1;
}

int main(void) {
    UINativeControl controls[COUNT] = {
        [TABS] = { .kind = UI_NATIVE_TABS, .x = 24, .y = 71, .width = 432, .height = 56, .maximum = 1 },
        [CHANNEL] = { .kind = UI_NATIVE_TEXT, .text = "Channel: 0", .x = 24, .y = 139, .width = 432, .height = 24 },
        [VIEWPORT] = { .kind = UI_NATIVE_SCROLL, .x = 24, .y = 175, .width = 432, .height = 132 },
        [FIRST] = { .kind = UI_NATIVE_BUTTON, .text = "Open first entry", .width = 296, .height = 36 },
        [LINE1] = { .kind = UI_NATIVE_TEXT, .text = "Package checked", .y = 44, .width = 296, .height = 40 },
        [LINE2] = { .kind = UI_NATIVE_TEXT, .text = "Manifest verified", .y = 92, .width = 296, .height = 40 },
        [LINE3] = { .kind = UI_NATIVE_TEXT, .text = "Archive prepared", .y = 140, .width = 296, .height = 40 },
        [LINE4] = { .kind = UI_NATIVE_TEXT, .text = "Report completed", .y = 188, .width = 296, .height = 40 },
        [LAST] = { .kind = UI_NATIVE_BUTTON, .text = "Open last entry", .y = 236, .width = 296, .height = 36 },
        [OPENED] = { .kind = UI_NATIVE_TEXT, .text = "Opened: 0", .x = 24, .y = 319, .width = 432, .height = 24 },
    };
    static const char *const labels[] = { "Overview", "History" };
    UINativeContainerInfo containers[COUNT];
    for (int i = 0; i < COUNT; ++i)
        containers[i] = (UINativeContainerInfo){ .parent = (i >= FIRST && i <= LAST) ? VIEWPORT : -1 };
    containers[TABS].items = labels;
    containers[TABS].itemCount = 2;
    containers[VIEWPORT].contentHeight = 272;
    Test t = { .controls = controls };
    UINativeView view = {
        .title = "Mocida scroll and tabs regression",
        .width = 480, .height = 380, .minWidth = 480, .minHeight = 380,
        .flags = UI_NATIVE_HIDDEN,
        .controls = controls, .count = COUNT, .userData = &t,
        .onEvent = event, .onLayout = layout, .onPoll = poll
    };
    CHECK(&t, !strcmp(UINative_Backend(), "win32"));
    containers[LAST].parent = TABS;
    CHECK(&t, UINative_RunTree(&view, containers) == UI_NATIVE_INVALID && !t.layout_count);
    containers[LAST].parent = VIEWPORT;
    int result = UINative_RunTree(&view, containers);
    CHECK(&t, result == UI_NATIVE_COMPLETE && !t.failure && t.first_events == 1 && t.last_events == 1);
    puts("Win32: tabs keyboard/selection, wheel, clipped hit, resize and focus reveal verified");
    return 0;
}
