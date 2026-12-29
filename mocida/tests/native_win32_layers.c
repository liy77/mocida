/* A real hidden Win32 form: overlapping rounded fills, subscribed MouseArea,
 * actual HWND hit testing, and release-outside cancellation. */
#include <windows.h>
#include <uikit/native.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TITLE L"Mocida composition smoke"
#define VERIFY(x) do { if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

typedef struct Probe {
    int events, errors, didPoll, paints;
    float width, height;
    int sequence[32], sequenceLen;
} Probe;

static int draw(const UICanvasPainter *p, void *data) {
    Probe *probe = data;
    ++probe->paints;
    probe->width = p->width;
    probe->height = p->height;
    const UICanvasPoint arrow[] = {{9, 4}, {22, 4}, {18, 9}, {22, 14}, {9, 14}};
    uint32_t pixels[56 * 30];
    for (int i = 0; i < 56 * 30; ++i) pixels[i] = 0xff7442c0u;
    return p->ops->drawPixels && p->ops->drawPixels(p->context, pixels, 56, 30) &&
           p->ops->fillRect(p->context, -4, 0, 8, 32, 0xff1818ff) &&
           p->ops->fillCircle(p->context, 28, 10, 4, 0x18ff18ff) &&
           p->ops->fillPolygon(p->context, arrow, 5, 0x1818ffff) &&
           p->ops->drawText(p->context, "A", "Segoe UI", 8, 36, 2, 0x191919ff);
}

static int click(void *user, int32_t index, int32_t value, const char *text) {
    Probe *p = user;
    if (index != 3 || value < UI_NATIVE_MOUSE_CLICK || value > UI_NATIVE_MOUSE_DRAG_END || text || p->sequenceLen >= 32) ++p->errors;
    else p->sequence[p->sequenceLen++] = value;
    if (value == UI_NATIVE_MOUSE_CLICK) ++p->events;
    return 0;
}

static int drive(Probe *p) {
    const HWND window = FindWindowW(L"Mocida.Native.Controls.v1", TITLE);
    VERIFY(window);
    const UINT dpi = GetDpiForWindow(window);
    #define DIP(v) MulDiv((v), dpi, 96)
    const HWND target = GetDlgItem(window, 103);
    const HWND canvas = GetDlgItem(window, 104);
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
    COLORREF start = GetPixel(dc, DIP(10), DIP(10));
    COLORREF end = GetPixel(dc, DIP(190), DIP(10));
    VERIFY(GetRValue(start) > 225 && GetBValue(start) < 30);
    VERIFY(GetBValue(end) > 225 && GetRValue(end) < 30);
    VERIFY(canvas);
    VERIFY(PatBlt(dc, 0, 0, DIP(200), DIP(160), BLACKNESS));
    VERIFY(SendMessageW(canvas, WM_PRINTCLIENT, (WPARAM)dc, 0));
    VERIFY(p->paints == 1 && p->width >= 55 && p->width <= 57 && p->height >= 29 && p->height <= 31);
    VERIFY(GetPixel(dc, DIP(1), DIP(3)) == RGB(0xff, 0x18, 0x18));
    VERIFY(GetPixel(dc, DIP(28), DIP(10)) == RGB(0x18, 0xff, 0x18));
    VERIFY(GetPixel(dc, DIP(12), DIP(7)) == RGB(0x18, 0x18, 0xff));
    VERIFY(GetPixel(dc, DIP(47), DIP(26)) == RGB(0x74, 0x42, 0xc0));
    VERIFY(GetPixel(dc, DIP(74), DIP(4)) == RGB(0, 0, 0)); /* clip */
    VERIFY(SetWindowPos(canvas, NULL, 0, 0, DIP(80), DIP(40),
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    VERIFY(SendMessageW(canvas, WM_PRINTCLIENT, (WPARAM)dc, 0));
    VERIFY(p->paints == 2 && p->width >= 79 && p->width <= 81 && p->height >= 39 && p->height <= 41);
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
    p->sequenceLen = 0;
    SendMessageW(target, WM_MOUSEMOVE, 0, inside);
    SendMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, inside);
    SendMessageW(target, WM_MOUSEMOVE, MK_LBUTTON, outside);
    SendMessageW(target, WM_LBUTTONUP, 0, outside);
    const int expected[] = {UI_NATIVE_MOUSE_ENTER, UI_NATIVE_MOUSE_MOVE, UI_NATIVE_MOUSE_PRESS,
                            UI_NATIVE_MOUSE_LEAVE, UI_NATIVE_MOUSE_DRAG_START,
                            UI_NATIVE_MOUSE_DRAG, UI_NATIVE_MOUSE_DRAG_END};
    VERIFY(p->sequenceLen == sizeof(expected) / sizeof(expected[0]));
    for (int i = 0; i < p->sequenceLen; ++i) VERIFY(p->sequence[i] == expected[i]);
    VERIFY(p->events == 1); /* drag does not become a click */
    #undef DIP
    return 0;
}

static int poll(void *user) {
    Probe *p = user;
    p->didPoll++;
    p->errors += drive(p);
    return 1;
}

/* The composed route uses one backing canvas, a scroll target and two
 * keyboard-focusable targets. Drive the real dialog loop in a hidden window. */
static int composed_input(void *user, int32_t i, int32_t code, const char *text) {
    Probe *p = user;
    if (i == 2 && code == 12 && text && !strcmp(text, "Home")) p->events |= 1;
    if (i == 3 && code == 1) p->events |= 2;
    if (i == 1 && code == 9 && text) {
        const char *y = strchr(text, ',');
        const char *delta = y ? strchr(y + 1, ',') : NULL;
        if (delta && !strcmp(delta, ",120") && !(p->events & 4)) p->events |= 4;
        else if (delta && !strcmp(delta, ",120,1") && (p->events & 12) == 4) p->events |= 8;
        else if (delta && !strcmp(delta, ",-12,1") && (p->events & 24) == 8) p->events |= 16;
        else ++p->errors;
    }
    return 0;
}

static int composed_poll(void *user) {
    Probe *p = user;
    if (p->didPoll++) return 1;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", TITLE);
    HWND slider = GetDlgItem(window, 102), toggle = GetDlgItem(window, 103);
    if (!window || !slider || !toggle) return 1;
    if (!(GetWindowLongW(slider, GWL_STYLE) & WS_TABSTOP) ||
        !(GetWindowLongW(toggle, GWL_STYLE) & WS_TABSTOP)) ++p->errors;
    const UINT dpi = GetDpiForWindow(window);
    POINT point = {MulDiv(30, dpi, 96), MulDiv(30, dpi, 96)};
    if (ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE) != slider) ++p->errors;
    ClientToScreen(window, &point);
    PostMessageW(slider, WM_KEYDOWN, VK_HOME, 0);
    PostMessageW(toggle, WM_KEYDOWN, VK_SPACE, 0);
    const LPARAM at = MAKELPARAM(point.x, point.y);
    PostMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), at);
    /* Same distance as the detent, delivered as a single precision gesture.
     * Reversing direction must then produce a distinct event. */
    for (int j = 0; j < 10; ++j)
        PostMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, -12), at);
    PostMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, 12), at);
    return 0;
}

static int composed_test(void) {
    Probe p = {0};
    UINativeControl controls[] = {
        {.kind=UI_NATIVE_CANVAS, .width=240, .height=180, .minimum=1},
        {.kind=UI_NATIVE_MOUSE_AREA, .width=240, .height=180, .minimum=1, .value=1, .maximum=0x1c4},
        {.kind=UI_NATIVE_MOUSE_AREA, .width=180, .height=30, .x=20, .y=20, .minimum=2, .value=1, .maximum=0x1c4},
        {.kind=UI_NATIVE_MOUSE_AREA, .width=46, .height=26, .x=20, .y=80, .minimum=3, .value=1, .maximum=2}
    };
    UINativeView view = {.title="Mocida composition smoke", .width=240, .height=180,
                         .flags=UI_NATIVE_HIDDEN, .controls=controls, .count=4,
                         .userData=&p, .onEvent=composed_input, .onPoll=composed_poll};
    UINativeCanvasBinding binds[4] = {{.paint=draw, .userData=&p}};
    UINativeContainerInfo info[4] = {{.parent=-1},{.parent=-1},{.parent=-1},{.parent=-1}};
    VERIFY(UINative_RunCanvasTree(&view, info, binds) == UI_NATIVE_COMPLETE);
    VERIFY(p.didPoll == 2 && p.errors == 0 && p.events == 31);
    return 0;
}

int main(void) {
    VERIFY(!composed_test());
    UINativeControl items[] = {
        {.kind = UI_NATIVE_RECTANGLE, .x = 24, .y = 23, .width = 152, .height = 110,
         .minimum = 12, .textColor = 0xff2464a4},
        {.kind = UI_NATIVE_RECTANGLE, .x = 52, .y = 48, .width = 50, .height = 50,
         .minimum = 25, .textColor = 0xff74c424},
        {.kind = UI_NATIVE_TEXT, .text = "Overlay", .x = 46, .y = 56, .width = 100, .height = 30},
        {.kind = UI_NATIVE_MOUSE_AREA, .x = 42, .y = 49, .width = 110, .height = 57, .maximum = UI_NATIVE_MOUSE_EVENTS_MASK},
        {.kind = UI_NATIVE_CANVAS, .x = 66, .y = 115, .width = 56, .height = 30},
        {.kind = UI_NATIVE_RECTANGLE, .x = 0, .y = 1, .width = 200, .height = 18,
         .textColor = 0xffff0000u, .value = (int32_t)0xff0000ffu, .imageFit = UI_NATIVE_FILL_HORIZONTAL},
    };
    Probe p = {0};
    UINativeView view = {.title = "Mocida composition smoke", .width = 200, .height = 160,
                         .flags = UI_NATIVE_HIDDEN, .controls = items,
                         .count = 6, .userData = &p, .onEvent = click, .onPoll = poll};
    UINativeCanvasBinding binds[6] = {{0}};
    binds[4].paint = draw;
    binds[4].userData = &p;
    VERIFY(UINative_Run(&view) == UI_NATIVE_INVALID);
    VERIFY(UINative_CheckCanvasTreeAssets(&view, NULL, binds));
    VERIFY(UINative_RunCanvasTree(&view, NULL, binds) == UI_NATIVE_COMPLETE);
    VERIFY(p.didPoll == 1 && p.events == 1 && !p.errors);
    items[3].maximum = 1 << 15;
    VERIFY(UINative_RunCanvasTree(&view, NULL, binds) == UI_NATIVE_INVALID);
    items[3].maximum = 0;
    items[0].textColor = 0x802464a4;
    VERIFY(UINative_RunCanvasTree(&view, NULL, binds) == UI_NATIVE_INVALID);
    puts("Win32 native layer pixels, hit testing, hover/captured drag and Canvas clipping/resize passed");
    return 0;
}
