/* Native radio roles and UI interactions in this process's own hidden window. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include "native_win32_layout.h"
#include <oleacc.h>
#include <oleauto.h>
#include <stdio.h>
#include <wchar.h>
#include <uikit/native.h>

static const wchar_t window_title[] = L"Mocida segmented regression";
static const wchar_t *const wide_labels[] = {L"Overview", L"Assets", L"History"};

typedef struct Test {
    UINativeControl *control;
    HWND window;
    int events, last, layouts, veto, fail;
} Test;

#define CHECK(t, expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    (t)->fail = 1; return 1; \
} } while (0)

static BOOL CALLBACK find_window(HWND window, LPARAM param) {
    wchar_t title[64];
    GetWindowTextW(window, title, 64);
    if (wcscmp(title, window_title) != 0) return TRUE;
    ((Test *)param)->window = window;
    return FALSE;
}

static HWND find_radio(HWND group, const wchar_t *label) {
    for (HWND child = GetWindow(group, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        wchar_t title[64];
        GetWindowTextW(child, title, 64);
        if (wcscmp(title, label) == 0 &&
            (GetWindowLongPtrW(child, GWL_STYLE) & BS_TYPEMASK) == BS_AUTORADIOBUTTON)
            return child;
    }
    return NULL;
}

static int radio_accessible(HWND button, const wchar_t *label) {
    IAccessible *object = NULL;
    if (FAILED(AccessibleObjectFromWindow(button, OBJID_CLIENT, &IID_IAccessible,
                                           (void **)&object))) return 0;
    VARIANT self, role;
    VariantInit(&self);
    VariantInit(&role);
    V_VT(&self) = VT_I4;
    V_I4(&self) = CHILDID_SELF;
    BSTR title = NULL;
    int okay = SUCCEEDED(IAccessible_get_accRole(object, self, &role)) &&
               V_VT(&role) == VT_I4 && V_I4(&role) == ROLE_SYSTEM_RADIOBUTTON &&
               SUCCEEDED(IAccessible_get_accName(object, self, &title)) &&
               title && wcscmp(title, label) == 0;
    SysFreeString(title);
    VariantClear(&role);
    IAccessible_Release(object);
    return okay;
}

static int selected(HWND *buttons, int index) {
    for (int i = 0; i < 3; ++i) {
        const int checked = SendMessageW(buttons[i], BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int tab = !!(GetWindowLongPtrW(buttons[i], GWL_STYLE) & WS_TABSTOP);
        if (checked != (i == index) || tab != (i == index)) return 0;
    }
    return 1;
}

static int event(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = context;
    CHECK(t, index == 0 && value >= 0 && value < 3 && !text);
    ++t->events;
    t->last = value;
    if (t->veto) t->control->value = 0;
    return 0;
}

static void layout(void *context, int32_t width, int32_t height) {
    Test *t = context;
    (void)height;
    ++t->layouts;
    t->control->width = width - 24;
}

static int geometry(HWND group, HWND *buttons) {
    RECT group_client;
    GetClientRect(group, &group_client);
    int previous = 0;
    for (int j = 0; j < 3; ++j) {
        RECT bounds;
        GetWindowRect(buttons[j], &bounds);
        MapWindowPoints(NULL, group, (POINT *)&bounds, 2);
        if (bounds.left != previous || bounds.right <= previous ||
            bounds.top != 0 || bounds.bottom != group_client.bottom) return 0;
        previous = bounds.right;
    }
    return previous == group_client.right;
}

static int poll(void *context) {
    Test *t = context;
    EnumThreadWindows(GetCurrentThreadId(), find_window, (LPARAM)t);
    CHECK(t, t->window && !IsWindowVisible(t->window));
    HWND group = GetWindow(t->window, GW_CHILD);
    CHECK(t, group);
    HWND buttons[3];
    for (int i = 0; i < 3; ++i) {
        buttons[i] = find_radio(group, wide_labels[i]);
        CHECK(t, buttons[i] && radio_accessible(buttons[i], wide_labels[i]));
    }
    CHECK(t, t->events == 0 && t->control->value == 1 && selected(buttons, 1));
    CHECK(t, GetNextDlgTabItem(t->window, NULL, FALSE) == buttons[1] && geometry(group, buttons));

    SendMessageW(buttons[1], WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(t, t->events == 1 && t->last == 2 && selected(buttons, 2));
    SendMessageW(buttons[2], WM_KEYDOWN, VK_LEFT, 0);
    CHECK(t, t->events == 2 && t->last == 1 && selected(buttons, 1));
    SendMessageW(buttons[0], BM_CLICK, 0, 0);
    CHECK(t, t->events == 3 && t->last == 0 && selected(buttons, 0));
    SendMessageW(buttons[0], BM_CLICK, 0, 0);
    CHECK(t, t->events == 3 && selected(buttons, 0));

    t->veto = 1;
    SendMessageW(buttons[0], WM_KEYDOWN, VK_LEFT, 0);
    CHECK(t, t->events == 4 && t->last == 2 && t->control->value == 0 && selected(buttons, 0));
    RECT window;
    GetWindowRect(t->window, &window);
    int previous = t->layouts;
    CHECK(t, SetWindowPos(t->window, NULL, 0, 0, window.right - window.left + 96,
                          window.bottom - window.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    flush_native_layout(t->window);
    CHECK(t, t->layouts > previous && geometry(group, buttons) && selected(buttons, 0));
    CHECK(t, t->events == 4);
    return 1;
}

int main(void) {
    UINativeControl control = {.kind = UI_NATIVE_SEGMENTED, .x = 12, .y = 12, .width = 396,
                              .height = 36, .value = 1, .minimum = 0, .maximum = 2};
    const char *const labels[] = {"Overview", "Assets", "History"};
    UINativeContainerInfo tree = {.parent = -1, .items = labels, .itemCount = 3};
    Test t = {.control = &control};
    UINativeView view = {.title = "Mocida segmented regression", .width = 420, .height = 96,
                         .minWidth = 240, .minHeight = 72, .flags = UI_NATIVE_HIDDEN,
                         .controls = &control, .count = 1, .userData = &t,
                         .onEvent = event, .onLayout = layout, .onPoll = poll};
    CHECK(&t, UINative_Run(&view) == UI_NATIVE_INVALID);
    tree.itemCount = 1;
    CHECK(&t, UINative_RunTree(&view, &tree) == UI_NATIVE_INVALID);
    tree.itemCount = 3;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    CHECK(&t, SUCCEEDED(com) && UINative_RunTree(&view, &tree) == UI_NATIVE_COMPLETE);
    CHECK(&t, !t.fail && t.events == 4);
    /* Explicit Apple glass retains stock native choices on Windows. */
    control.kind = UI_NATIVE_SEGMENTED_SYSTEM_GLASS;
    control.value = 1;
    CHECK(&t, UINative_RunTree(&view, &tree) == UI_NATIVE_INVALID); /* 36 DIP */
    control.height = 48;
    t = (Test){.control = &control};
    CHECK(&t, UINative_RunTree(&view, &tree) == UI_NATIVE_COMPLETE);
    CoUninitialize();
    CHECK(&t, !t.fail && t.events == 4);
    puts("Native Win32 radio roles, arrows, veto, resize and stock system-glass fallback passed.");
    return 0;
}
