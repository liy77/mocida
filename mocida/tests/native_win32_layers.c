/* A real hidden Win32 form: overlapping rounded fills, subscribed MouseArea,
 * actual HWND hit testing, and release-outside cancellation. */
#include <windows.h>
#include <uikit/native.h>
#include <stdio.h>
#include <stdlib.h>

#define TITLE L"Mocida composition smoke"
#define VERIFY(x) do { if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

typedef struct Probe { int events, errors, didPoll; } Probe;

static int click(void *user, int32_t index, int32_t value, const char *text) {
    Probe *p = user;
    if (index != 3 || value != 1 || text) ++p->errors;
    ++p->events;
    return 0;
}

static int drive(Probe *p) {
    const HWND window = FindWindowW(L"Mocida.Native.Controls.v1", TITLE);
    VERIFY(window);
    const UINT dpi = GetDpiForWindow(window);
    #define DIP(v) MulDiv((v), dpi, 96)
    const HWND target = GetDlgItem(window, 103);
    const POINT point = {DIP(62), DIP(65)};
    VERIFY(target && ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE) == target);
    const HDC dc = CreateCompatibleDC(NULL);
    VERIFY(dc);
    HBITMAP bitmap = CreateBitmap(DIP(200), DIP(160), 1, 32, NULL);
    VERIFY(bitmap);
    HGDIOBJ prev = SelectObject(dc, bitmap);
    VERIFY(prev && prev != HGDI_ERROR);
    SendMessageW(window, WM_PRINTCLIENT, (WPARAM)dc, 0);
    const COLORREF base = RGB(0x24, 0x64, 0xa4), top = RGB(0x74, 0xc4, 0x24);
    COLORREF corner = GetPixel(dc, DIP(52), DIP(48));
    COLORREF center = GetPixel(dc, DIP(75), DIP(72));
    COLORREF edge = GetPixel(dc, DIP(31), DIP(42));
    SelectObject(dc, prev);
    DeleteObject(bitmap);
    DeleteDC(dc);
    VERIFY(corner == base && center == top && edge == base);
    const LPARAM inside = MAKELPARAM(DIP(20), DIP(16));
    const LPARAM outside = MAKELPARAM(DIP(120), DIP(16));
    SendMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, inside);
    SendMessageW(target, WM_LBUTTONUP, 0, outside);
    VERIFY(p->events == 0);
    SendMessageW(target, WM_LBUTTONUP, 0, inside);
    VERIFY(p->events == 0);
    SendMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, inside);
    SendMessageW(target, WM_LBUTTONUP, 0, inside);
    VERIFY(p->events == 1 && !p->errors);
    #undef DIP
    return 0;
}

static int poll(void *user) {
    Probe *p = user;
    p->didPoll++;
    p->errors += drive(p);
    return 1;
}

int main(void) {
    UINativeControl items[] = {
        {.kind = UI_NATIVE_RECTANGLE, .x = 24, .y = 23, .width = 152, .height = 110,
         .minimum = 12, .textColor = 0xff2464a4},
        {.kind = UI_NATIVE_RECTANGLE, .x = 52, .y = 48, .width = 50, .height = 50,
         .minimum = 25, .textColor = 0xff74c424},
        {.kind = UI_NATIVE_TEXT, .text = "Overlay", .x = 46, .y = 56, .width = 100, .height = 30},
        {.kind = UI_NATIVE_MOUSE_AREA, .x = 42, .y = 49, .width = 110, .height = 57},
    };
    Probe p = {0};
    UINativeView view = {.title = "Mocida composition smoke", .width = 200, .height = 160,
                         .flags = UI_NATIVE_HIDDEN, .controls = items,
                         .count = 4, .userData = &p, .onEvent = click, .onPoll = poll};
    VERIFY(UINative_Run(&view) == UI_NATIVE_COMPLETE);
    VERIFY(p.didPoll == 1 && p.events == 1 && !p.errors);
    items[0].textColor = 0x802464a4;
    VERIFY(UINative_Run(&view) == UI_NATIVE_INVALID);
    puts("Win32 native layer pixels, hit testing and click cancellation passed");
    return 0;
}
