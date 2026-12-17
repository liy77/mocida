/* Drive actual Win32 controls in a private hidden window, then inspect
 * edge coverage, standard accessibility roles and both appearances. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <oleacc.h>
#include <stdio.h>
#include <stdlib.h>
#include <uikit/appearance.h>
#include <uikit/native.h>

enum { BUTTON, TOGGLE, SLIDER, FIELD, CHECKBOX, PROGRESS, COUNT };
typedef struct {
    HDC dc;
    HWND window;
    HWND child[COUNT];
    UINativeControl *controls;
    HBITMAP bitmap;
    HGDIOBJ oldBitmap;
    int checks, failed;
    int events[COUNT];
    int layouts;
    int scale;
    int systemMode;
} Test;

#define CHECK(t, expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    (t)->failed = 1; \
    return 1; \
} } while (0)

static int dip(Test *t, int n) { return MulDiv(n, t->scale, 96); }
static COLORREF color(uint32_t rgb) { return RGB(rgb >> 16, rgb >> 8, rgb); }

static BOOL CALLBACK find_view(HWND w, LPARAM p) {
    Test *t = (Test *)p;
    wchar_t title[100];
    GetWindowTextW(w, title, (int)(sizeof(title) / sizeof(*title)));
    if (lstrcmpW(title, L"Mocida style regression window") != 0) return TRUE;
    t->window = w;
    return FALSE;
}

static HRESULT accessible(HWND hwnd, int state, LONG *value) {
    IAccessible *accessible = NULL;
    HRESULT hr = AccessibleObjectFromWindow(hwnd, OBJID_CLIENT, &IID_IAccessible,
                                             (void **)&accessible);
    if (SUCCEEDED(hr)) {
        VARIANT child, out;
        VariantInit(&child);
        VariantInit(&out);
        child.vt = VT_I4;
        child.lVal = CHILDID_SELF;
        hr = state ? IAccessible_get_accState(accessible, child, &out) :
                     IAccessible_get_accRole(accessible, child, &out);
        if (SUCCEEDED(hr) && out.vt == VT_I4) *value = out.lVal;
        VariantClear(&out);
        IAccessible_Release(accessible);
    }
    return hr;
}

static void paint(Test *t, HWND widget) {
    PatBlt(t->dc, 0, 0, 900, 200, BLACKNESS);
    SendMessageW(widget, WM_PRINT, (WPARAM)t->dc, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND);
}

static int on_poll(void *p) {
    Test *t = (Test *)p;
    EnumThreadWindows(GetCurrentThreadId(), find_view, (LPARAM)t);
    CHECK(t, t->window != NULL);
    t->scale = (int)GetDpiForWindow(t->window);
    CHECK(t, t->scale > 0);
    const LONG expected[] = {ROLE_SYSTEM_PUSHBUTTON, ROLE_SYSTEM_CHECKBUTTON,
                             ROLE_SYSTEM_SLIDER, ROLE_SYSTEM_TEXT, ROLE_SYSTEM_CHECKBUTTON};
    HWND previous = NULL;
    for (int n = 0; n < PROGRESS; ++n) {
        t->child[n] = GetNextDlgTabItem(t->window, previous, FALSE);
        CHECK(t, t->child[n] != NULL && t->child[n] != previous);
        previous = t->child[n];
        LONG controlRole = 0;
        CHECK(t, SUCCEEDED(accessible(previous, 0, &controlRole)) && controlRole == expected[n]);
    }
    CHECK(t, GetNextDlgTabItem(t->window, previous, FALSE) == t->child[BUTTON]);
    t->child[PROGRESS] = GetDlgItem(t->window, GetDlgCtrlID(t->child[CHECKBOX]) + 1);
    LONG role = 0;
    CHECK(t, t->child[PROGRESS] && SUCCEEDED(accessible(t->child[PROGRESS], 0, &role)));
    CHECK(t, role == ROLE_SYSTEM_PROGRESSBAR);
    HWND button = t->child[BUTTON], toggle = t->child[TOGGLE];
    HWND slider = t->child[SLIDER], edit = t->child[FIELD];
    const UIAppearancePalette palette = UIAppearance_GetPalette(1);
    if (!t->systemMode) {
        PatBlt(t->dc, 0, 0, 900, 200, BLACKNESS);
        RECT client;
        CHECK(t, GetClientRect(button, &client));
        CHECK(t, SendMessageW(t->window, WM_CTLCOLORBTN, (WPARAM)t->dc, (LPARAM)button));
        CHECK(t, GetPixel(t->dc, 0, 0) == color(palette.paper));
        CHECK(t, GetPixel(t->dc, client.right + 1, 1) == RGB(0, 0, 0));
        CHECK(t, GetPixel(t->dc, 1, client.bottom + 1) == RGB(0, 0, 0));
        CHECK(t, PtVisible(t->dc, client.right + 1, 1));
        paint(t, button);
        /* Parent-DC controls must never erase siblings outside their client. */
        CHECK(t, GetPixel(t->dc, dip(t, 152), dip(t, 5)) == RGB(0, 0, 0));
        CHECK(t, GetPixel(t->dc, dip(t, 5), dip(t, 45)) == RGB(0, 0, 0));
        CHECK(t, GetPixel(t->dc, 0, 0) == color(palette.paper));
        CHECK(t, GetPixel(t->dc, dip(t, 92), dip(t, 5)) == color(palette.accent));
        /* At least one corner sample is partially covered, not binary. */
        int aa = 0;
        for (int y = 0; y < dip(t, UI_APPEARANCE_CONTROL_RADIUS); ++y)
            for (int x = 0; x < dip(t, UI_APPEARANCE_CONTROL_RADIUS); ++x) {
                COLORREF px = GetPixel(t->dc, x, y);
                aa |= px != CLR_INVALID && px != color(palette.paper) && px != color(palette.accent);
            }
        CHECK(t, aa);
        EnableWindow(button, FALSE);
        paint(t, button);
        CHECK(t, GetPixel(t->dc, dip(t, 92), dip(t, 5)) == color(palette.disabledBackground));
        EnableWindow(button, TRUE);
        SendMessageW(button, BM_SETSTATE, TRUE, 0);
        paint(t, button);
        CHECK(t, GetPixel(t->dc, dip(t, 92), dip(t, 5)) == color(palette.accentPressed));
        SendMessageW(button, BM_SETSTATE, FALSE, 0);
        SendMessageW(button, WM_MOUSEMOVE, 0, MAKELPARAM(15, 15));
        paint(t, button);
        CHECK(t, GetPixel(t->dc, dip(t, 92), dip(t, 5)) == color(palette.accentHover));
        SendMessageW(button, WM_MOUSELEAVE, 0, 0);

        paint(t, edit);
        CHECK(t, GetPixel(t->dc, 0, 0) == color(palette.paper));
        CHECK(t, GetPixel(t->dc, dip(t, 95), dip(t, 4)) == color(palette.surface));
    }
    /* Use only this hidden window's HWNDs. No SendInput, system theme
     * changes, desktop captures, or global focus setters. */
    SendMessageW(toggle, BM_CLICK, 0, 0);
    CHECK(t, SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_CHECKED);
    CHECK(t, t->events[TOGGLE] == 1);
    LONG check = 0;
    CHECK(t, SUCCEEDED(accessible(toggle, 1, &check)) && (check & STATE_SYSTEM_CHECKED));
    if (!t->systemMode) {
        paint(t, toggle);
        CHECK(t, GetPixel(t->dc, dip(t, 229), dip(t, 14)) == color(palette.accent));
    }
    SendMessageW(toggle, WM_KEYDOWN, VK_SPACE, 0);
    SendMessageW(toggle, WM_KEYUP, VK_SPACE, 0);
    CHECK(t, SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(t, t->events[TOGGLE] == 2);
    CHECK(t, SUCCEEDED(accessible(toggle, 1, &check)) && !(check & STATE_SYSTEM_CHECKED));
    HWND checkbox = t->child[CHECKBOX], progress = t->child[PROGRESS];
    CHECK(t, SendMessageW(progress, PBM_GETPOS, 0, 0) == 2500);
    SendMessageW(checkbox, WM_KEYDOWN, VK_SPACE, 0);
    SendMessageW(checkbox, WM_KEYUP, VK_SPACE, 0);
    CHECK(t, t->events[CHECKBOX] == 1 && t->events[PROGRESS] == 0);
    CHECK(t, SUCCEEDED(accessible(checkbox, 1, &check)) && (check & STATE_SYSTEM_CHECKED));
    CHECK(t, SendMessageW(progress, PBM_GETPOS, 0, 0) == 7500);
    int start = (int)SendMessageW(slider, TBM_GETPOS, 0, 0);
    SendMessageW(slider, WM_KEYDOWN, VK_RIGHT, 0);
    CHECK(t, SendMessageW(slider, TBM_GETPOS, 0, 0) == start + 1);
    CHECK(t, t->events[SLIDER] == 1);
    if (!t->systemMode) {
        RECT client, dirty;
        /* Windows discards update regions for hidden controls. Show only
         * this test window without activating it, then restore its state. */
        const BOOL wasVisible = IsWindowVisible(t->window);
        if (!wasVisible) ShowWindow(t->window, SW_SHOWNOACTIVATE);
        CHECK(t, IsWindowVisible(slider) && GetClientRect(slider, &client));
        /* Move the native thumb, then clear any redraw from TBM_SETPOS
         * so only the trackbar notification path can invalidate the slider. */
        SendMessageW(slider, TBM_SETPOS, FALSE, start - 10);
        ValidateRect(slider, NULL);
        SendMessageW(t->window, WM_HSCROLL, MAKEWPARAM(TB_THUMBTRACK, start - 10), (LPARAM)slider);
        CHECK(t, t->events[SLIDER] == 2 && t->controls[SLIDER].value == start - 10);
        CHECK(t, GetUpdateRect(slider, &dirty, FALSE) && EqualRect(&dirty, &client));
        ValidateRect(slider, NULL);
        SendMessageW(t->window, WM_HSCROLL, MAKEWPARAM(TB_ENDTRACK, 0), (LPARAM)slider);
        CHECK(t, t->events[SLIDER] == 2 && !GetUpdateRect(slider, NULL, FALSE));
        if (!wasVisible) ShowWindow(t->window, SW_HIDE);
    }
    CHECK(t, SetWindowTextW(edit, L"Caf\x00e9 / \x03b1"));
    CHECK(t, t->events[FIELD] == 1);
    RECT bounds;
    CHECK(t, GetWindowRect(t->window, &bounds));
    CHECK(t, SetWindowPos(t->window, NULL, 0, 0, (int)(bounds.right - bounds.left) + dip(t, 40),
                          (int)(bounds.bottom - bounds.top) + dip(t, 12), SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER));
    CHECK(t, t->layouts >= 2);
    SendMessageW(button, BM_CLICK, 0, 0);
    CHECK(t, t->events[BUTTON] == 1);
    {
        /* Catch per-paint GDI leaks in both paths. Warm all variants first. */
        for (int n = 0; n < COUNT; ++n) paint(t, t->child[n]);
        DWORD objects = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        LARGE_INTEGER freq, begin, end;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&begin);
        for (int i = 0; i < 200; ++i)
            for (int n = 0; n < COUNT; ++n)
                SendMessageW(t->child[n], WM_PRINT, (WPARAM)t->dc, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND);
        GdiFlush();
        QueryPerformanceCounter(&end);
        CHECK(t, objects && GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == objects);
        printf("%d %s hidden control paint calls (no desktop capture): %.2f ms\n",
               200 * COUNT, t->systemMode ? "system" : "Mocida",
               1000.0 * (double)(end.QuadPart - begin.QuadPart) / (double)freq.QuadPart);
    }
    /* Simulate DPI transitions for this private window. Snap both anchored
     * edges independently, notably the half-pixel at 125% and 150%. */
    const int dpis[] = {120, 144, 192, 96};
    for (size_t i = 0; i < sizeof(dpis) / sizeof(dpis[0]); ++i) {
        const int dpi = dpis[i];
        CHECK(t, GetWindowRect(t->window, &bounds));
        const RECT scaled = {bounds.left, bounds.top, bounds.left + MulDiv(430, dpi, 96),
                             bounds.top + MulDiv(355, dpi, 96)};
        SendMessageW(t->window, WM_DPICHANGED, MAKELONG(dpi, dpi), (LPARAM)&scaled);
        RECT buttonBounds;
        POINT origin = {0, 0};
        CHECK(t, GetWindowRect(button, &buttonBounds) && ClientToScreen(t->window, &origin));
        CHECK(t, buttonBounds.left - origin.x == MulDiv(21, dpi, 96));
        CHECK(t, buttonBounds.right - origin.x == MulDiv(21 + 141, dpi, 96));
        CHECK(t, buttonBounds.bottom - origin.y == MulDiv(18 + 38, dpi, 96));
    }
    ++t->checks;
    return 1;
}

static int on_event(void *p, int32_t index, int32_t value, const char *text) {
    Test *t = (Test *)p;
    CHECK(t, index >= 0 && index < COUNT && (index != TOGGLE || value == (t->events[TOGGLE] + 1) % 2));
    if (index == FIELD) CHECK(t, text && strcmp(text, "Caf\xc3\xa9 / \xce\xb1") == 0);
    if (index == CHECKBOX) t->controls[PROGRESS].value = value ? 7500 : 2500;
    t->events[index]++;
    return 0;
}

static void on_layout(void *p, int32_t width, int32_t height) {
    Test *t = (Test *)p;
    if (width < 320 || height < 265) t->failed = 1;
    t->layouts++;
}

int main(void) {
    Test t = {0};
    t.systemMode = UIAppearance_UsesSystem();
    HIGHCONTRASTW preferences = {0};
    preferences.cbSize = sizeof(preferences);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(preferences), &preferences, 0))
        t.systemMode |= (preferences.dwFlags & HCF_HIGHCONTRASTON) != 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(com)) return EXIT_FAILURE;
    t.dc = CreateCompatibleDC(NULL);
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = 900;
    info.bmiHeader.biHeight = -200;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    t.bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!t.dc || !t.bitmap) return EXIT_FAILURE;
    t.oldBitmap = SelectObject(t.dc, t.bitmap);
    UINativeControl controls[COUNT] = {
        [BUTTON] = {.kind = UI_NATIVE_BUTTON, .text = "Apply & close", .x = 21, .y = 18, .width = 141, .height = 38},
        [TOGGLE] = {.kind = UI_NATIVE_TOGGLE, .text = "Snapping", .x = 20, .y = 65, .width = 260, .height = 34},
        [SLIDER] = {.kind = UI_NATIVE_SLIDER, .x = 20, .y = 112, .width = 300, .height = 36,
                    .minimum = 0, .maximum = 100, .value = 60},
        [FIELD] = {.kind = UI_NATIVE_INPUT, .text = "Title", .x = 20, .y = 162, .width = 300, .height = 36},
        [CHECKBOX] = {.kind = UI_NATIVE_CHECKBOX, .text = "Process files", .x = 20, .y = 210, .width = 300, .height = 24},
        [PROGRESS] = {.kind = UI_NATIVE_PROGRESS, .x = 20, .y = 246, .width = 300, .height = 8,
                      .minimum = 0, .maximum = 10000, .value = 2500},
    };
    t.controls = controls;
    UINativeView view = {.title = "Mocida style regression window", .width = 360, .height = 285,
        .minWidth = 320, .minHeight = 265, .flags = UI_NATIVE_DARK | UI_NATIVE_HIDDEN,
        .controls = controls, .count = COUNT, .userData = &t, .onEvent = on_event,
        .onLayout = on_layout, .onPoll = on_poll};
    int status = UINative_Run(&view);
    SelectObject(t.dc, t.oldBitmap);
    DeleteObject(t.bitmap);
    DeleteDC(t.dc);
    CoUninitialize();
    if (status != UI_NATIVE_COMPLETE || t.failed || t.checks != 1) return EXIT_FAILURE;
    printf("Win32 %s: MSAA roles and checked state, tab traversal order, keyboard controls, resize and events passed\n",
           t.systemMode ? "system paint" : "Mocida paint");
    return EXIT_SUCCESS;
}
