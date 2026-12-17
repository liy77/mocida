#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <oleacc.h>
#include <oleauto.h>
#include <stdio.h>
#include <string.h>
#include <uikit/native.h>

static const wchar_t title[] = L"Mocida hidden native Link fixture";
static const char url[] = "https://example.test/guide";

typedef struct { int events, ticks, failed; } Test;

static int event(void *data, int32_t index, int32_t value, const char *text) {
    Test *test = data;
    ++test->events;
    if (index != 0 || value != 1 || !text || strcmp(text, url)) test->failed = 1;
    return 0; /* no opener: this is only a native activation observer */
}

static BOOL CALLBACK find_host(HWND wnd, LPARAM data) {
    wchar_t caption[128];
    if (GetWindowTextW(wnd, caption, (int)_countof(caption)) &&
        wcscmp(caption, title) == 0) {
        *(HWND *)data = wnd;
        return FALSE;
    }
    return TRUE;
}

static int poll(void *data) {
    Test *test = data;
    ++test->ticks;
    HWND host = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_host, (LPARAM)&host);
    const HWND control = host ? GetDlgItem(host, 100) : NULL;
    wchar_t name[32];
    if (!control || !GetClassNameW(control, name, (int)_countof(name)) ||
        wcscmp(name, L"SysLink") || test->events) {
        fputs("missing stock link, or it activated while mounting\n", stderr);
        test->failed = 1;
        return 1;
    }
    IAccessible *accessible = NULL;
    VARIANT child, role;
    VariantInit(&child);
    VariantInit(&role);
    V_VT(&child) = VT_I4;
    V_I4(&child) = 1; /* the first and only anchor */
    if (FAILED(AccessibleObjectFromWindow(control, OBJID_CLIENT, &IID_IAccessible,
                                           (void **)&accessible)) ||
        FAILED(IAccessible_get_accRole(accessible, child, &role)) ||
        V_VT(&role) != VT_I4 || V_I4(&role) != ROLE_SYSTEM_LINK) {
        fputs("SysLink child did not expose the native accessibility link role\n", stderr);
        test->failed = 1;
    }
    VariantClear(&role);
    if (accessible) IAccessible_Release(accessible);

    LITEM item = {0};
    item.mask = LIF_ITEMINDEX | LIF_STATE;
    item.iLink = 0;
    item.stateMask = LIS_FOCUSED;
    item.state = LIS_FOCUSED;
    if (!SendMessageW(control, LM_SETITEM, 0, (LPARAM)&item)) test->failed = 1;
    SendMessageW(control, WM_KEYDOWN, VK_RETURN, 1);
    SendMessageW(control, WM_KEYUP, VK_RETURN, 1);
    if (test->events != 1) {
        fputs("Enter did not cause exactly one native link notification\n", stderr);
        test->failed = 1;
    }
    return 1;
}

int main(void) {
    Test test = {0};
    UINativeControl link = {.kind = UI_NATIVE_LINK, .text = "Research & tools",
        .x = 10, .y = 10, .width = 320, .height = 40, .assetPath = url};
    UINativeView view = {.title = "Mocida hidden native Link fixture",
        .width = 360, .height = 80, .flags = UI_NATIVE_HIDDEN,
        .controls = &link, .count = 1, .userData = &test, .onEvent = event, .onPoll = poll};
    const HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const int status = UINative_Run(&view);
    if (SUCCEEDED(init)) CoUninitialize();
    if (status != UI_NATIVE_COMPLETE || test.failed || test.ticks != 1 || test.events != 1) {
        fprintf(stderr, "native Link: status=%d, ticks=%d, events=%d\n", status, test.ticks, test.events);
        return 1;
    }
    return 0;
}
