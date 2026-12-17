/* Verify independent radio groups, stock accessibility and keyboard navigation. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <oleacc.h>
#include <oleauto.h>
#include <uikit/native.h>
#include <stdio.h>
#include <wchar.h>

typedef struct { UINativeControl *items; int events, last, fail, veto; } Probe;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); p->fail = 1; return 1; } } while (0)

static int role(HWND window, const wchar_t *expected) {
    IAccessible *object = NULL;
    if (FAILED(AccessibleObjectFromWindow(window, OBJID_CLIENT, &IID_IAccessible, (void **)&object))) return 0;
    VARIANT self, result;
    VariantInit(&self);
    VariantInit(&result);
    V_VT(&self) = VT_I4;
    V_I4(&self) = CHILDID_SELF;
    BSTR name = NULL;
    const int ok = SUCCEEDED(IAccessible_get_accRole(object, self, &result)) &&
                   V_VT(&result) == VT_I4 && V_I4(&result) == ROLE_SYSTEM_RADIOBUTTON &&
                   SUCCEEDED(IAccessible_get_accName(object, self, &name)) && name &&
                   wcscmp(name, expected) == 0;
    SysFreeString(name);
    VariantClear(&result);
    IAccessible_Release(object);
    return ok;
}

static int select_option(void *ctx, int32_t index, int32_t value, const char *text) {
    Probe *p = ctx;
    CHECK(index >= 0 && index < 5 && value == 1 && !text);
    CHECK(p->items[index].value == 1);
    p->last = index;
    ++p->events;
    if (p->veto) {
        p->items[0].value = 1;
        p->items[2].value = 0;
    }
    return 0;
}

static int selected(HWND *radios, int first, int second) {
    for (int i = 0; i < 5; ++i) {
        const int checked = SendMessageW(radios[i], BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int tab = (GetWindowLongPtrW(radios[i], GWL_STYLE) & WS_TABSTOP) != 0;
        if (checked != (i == first || i == second) || tab != checked) return 0;
    }
    return 1;
}

static int poll(void *ctx) {
    Probe *p = ctx;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", L"Mocida radio groups probe");
    CHECK(window && GetWindowThreadProcessId(window, NULL) == GetCurrentThreadId() && !IsWindowVisible(window));
    HWND radios[5];
    const wchar_t *labels[] = {L"Local", L"Unavailable", L"Remote & shared", L"Full", L"Draft"};
    for (int i = 0; i < 5; ++i) {
        radios[i] = GetDlgItem(window, 100 + i);
        CHECK(radios[i] && role(radios[i], labels[i]));
    }
    CHECK(!IsWindowEnabled(radios[1]) && selected(radios, 0, 3));
    SendMessageW(radios[0], WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(p->events == 1 && p->last == 2 && selected(radios, 2, 3)); /* skip disabled */
    SendMessageW(radios[2], WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(p->events == 2 && p->last == 0 && selected(radios, 0, 3)); /* wrap within group */
    SendMessageW(radios[4], BM_CLICK, 0, 0);
    CHECK(p->events == 3 && p->last == 4 && selected(radios, 0, 4)); /* other group untouched */
    SendMessageW(radios[4], BM_CLICK, 0, 0);
    CHECK(p->events == 3 && selected(radios, 0, 4));
    p->veto = 1;
    SendMessageW(radios[0], WM_KEYDOWN, VK_DOWN, 0);
    CHECK(p->events == 4 && p->last == 2 && selected(radios, 0, 4));
    return 1;
}

int main(void) {
    UINativeControl items[5] = {
        {.kind = UI_NATIVE_RADIO, .text = "Local", .value = 1, .minimum = 1},
        {.kind = UI_NATIVE_RADIO, .text = "Unavailable", .minimum = 1, .maximum = 1},
        {.kind = UI_NATIVE_RADIO, .text = "Remote & shared", .minimum = 1},
        {.kind = UI_NATIVE_RADIO, .text = "Full", .value = 1, .minimum = 2, .maximum = UI_NATIVE_RADIO_LINK},
        {.kind = UI_NATIVE_RADIO, .text = "Draft", .minimum = 2, .maximum = UI_NATIVE_RADIO_LINK},
    };
    for (int i = 0; i < 5; ++i) {
        items[i].x = 12;
        items[i].y = 10 + i * 32;
        items[i].width = 230;
        items[i].height = 30;
    }
    Probe test = {.items = items};
    Probe *p = &test;
    UINativeView view = {.title = "Mocida radio groups probe", .width = 260, .height = 184,
                         .flags = UI_NATIVE_HIDDEN, .controls = items, .count = 5,
                         .userData = p, .onEvent = select_option, .onPoll = poll};
    items[2].value = 1;
    CHECK(UINative_Run(&view) == UI_NATIVE_INVALID);
    items[2].value = 0;
    const HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    CHECK(SUCCEEDED(com));
    const int result = UINative_Run(&view);
    CoUninitialize();
    CHECK(result == UI_NATIVE_COMPLETE && !p->fail && p->events == 4);
    puts("Win32: keyboard, disabled skipping, independent groups, callback veto and native radio roles passed");
    return 0;
}
