#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <uikit/native.h>
#include <uikit/appearance.h>

#include <stdio.h>
#include <stdlib.h>

enum { BOX_W = 108, BOX_H = 72, BOXES = 6, SHAPES = 2 };
typedef struct {
    int reduced;
    int passed;
    int polls;
    UINativeControl *glass;
} Probe;

static uint32_t rgb_at(const uint32_t *pixels, int x, int y, int width) {
    return pixels[y * width + x] & 0xffffffu;
}

static int capture(HWND child, uint32_t *out) {
    RECT r = {0};
    if (!child || !GetClientRect(child, &r) || r.right < 1 || r.bottom < 1) return 0;
    /* Test exactly the real child view's native paint path, without showing
     * a window, reading any desktop pixels or stealing the pointer. */
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return 0;
    BITMAPINFO format = {0};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = r.right;
    format.bmiHeader.biHeight = -r.bottom;
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    format.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = bitmap ? SelectObject(dc, bitmap) : NULL;
    int ok = old && old != HGDI_ERROR;
    if (ok) {
        SendMessageW(child, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
        GdiFlush();
        for (int y = 0; y < BOX_H; ++y)
            for (int x = 0; x < BOX_W; ++x)
                out[y * BOX_W + x] = rgb_at(bits, x * r.right / BOX_W, y * r.bottom / BOX_H, r.right);
        SelectObject(dc, old);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return ok;
}

#define VERIFY(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (0)

static int poll(void *user) {
    Probe *probe = user;
    ++probe->polls;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", L"Mocida Win32 regional material probe");
    DWORD pid = 0;
    if (window) GetWindowThreadProcessId(window, &pid);
    VERIFY(window && pid == GetCurrentProcessId());
    uint32_t first[BOX_W * BOX_H];
    uint32_t after[BOX_W * BOX_H];
    uint32_t sample[BOXES];
    const uint32_t paper = UIAppearance_GetPalette(1).paper;
    for (int i = 0; i < BOXES; ++i) {
        HWND child = GetDlgItem(window, 100 + SHAPES + i);
        VERIFY(capture(child, first));
        sample[i] = rgb_at(first, BOX_W / 2, BOX_H / 2, BOX_W);
        if (probe->reduced) VERIFY(sample[i] == paper);
        else if (i != 4) VERIFY(sample[i] != first[0]); /* actual clipped rounded corner */
    }
    if (!probe->reduced) {
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < i; ++j) VERIFY(sample[i] != sample[j]);
        }
    }
    /* Compare the real glass HWND against itself with refraction disabled:
     * transparent center retains the chart, while its authored vertical
     * bar is actually bent near the rim. */
    HWND lens = GetDlgItem(window, 100 + SHAPES + 4);
    VERIFY(capture(lens, first));
    probe->glass->italic = 0;
    VERIFY(capture(lens, after));
    int rim = 0;
    for (int y = 23; y < 49; ++y) {
        for (int x = 0; x < BOX_W; ++x) {
            if (x >= 20 && x < BOX_W - 20) VERIFY(first[y * BOX_W + x] == after[y * BOX_W + x]);
            else rim += first[y * BOX_W + x] != after[y * BOX_W + x];
        }
    }
    if (probe->reduced) VERIFY(rim == 0);
    else {
        VERIFY(rim > 10);
        VERIFY(sample[4] == 0x24528cu);
    }
    probe->glass->italic = 255;
    printf("Win32 authored Glass rim changes %d pixels; center preserved\n", rim);

    HWND child = GetDlgItem(window, 100 + SHAPES);
    RECT receiver = {0};
    VERIFY(GetClientRect(child, &receiver));
    VERIFY(capture(child, first));
    const LPARAM start = MAKELPARAM(receiver.right / 3, receiver.bottom / 3);
    const LPARAM finish = MAKELPARAM(3 * receiver.right / 4, 3 * receiver.bottom / 4);
    SendMessageW(child, WM_MOUSEMOVE, 0, start);
    VERIFY(capture(child, after));
    int hover = 0, drag = 0;
    for (int i = 0; i < BOX_W * BOX_H; ++i) hover += first[i] != after[i];
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, start);
    SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, finish);
    VERIFY(capture(child, after));
    for (int i = 0; i < BOX_W * BOX_H; ++i) drag += first[i] != after[i];
    SendMessageW(child, WM_LBUTTONUP, 0, finish);
    SendMessageW(child, WM_MOUSELEAVE, 0, 0);
    VERIFY(capture(child, after));
    for (int i = 0; i < BOX_W * BOX_H; ++i) VERIFY(first[i] == after[i]);
    VERIFY(probe->reduced ? hover == 0 && drag == 0 : hover > 1000 && drag > 1000);
    printf("Win32 native region: four distinct alloys=%d; hover changes %d / drag changes %d of %d pixels; reduced=%d\n",
        !probe->reduced, hover, drag, BOX_W * BOX_H, probe->reduced);
    probe->passed = 1;
    return 1;
}

typedef struct {
    UINativeControl *controls;
    int startX, startY, x, y, presses, moves, releases, passed, invalid;
} moving_probe;

static int move_lens(void *data, int32_t index, int32_t event, const char *text) {
    moving_probe *p = data;
    int x, y;
    if (index != 3 || !text || sscanf(text, "%d,%d", &x, &y) != 2) {
        p->invalid = 1;
        return 1;
    }
    if (event == UI_NATIVE_MOUSE_PRESS) {
        p->startX = x;
        p->startY = y;
        ++p->presses;
    } else if (event == UI_NATIVE_MOUSE_DRAG) {
        int nx = p->x + x - p->startX, ny = p->y + y - p->startY;
        p->startX = x;
        p->startY = y;
        p->x = nx < 12 ? 12 : nx > 170 ? 170 : nx;
        p->y = ny < 16 ? 16 : ny > 82 ? 82 : ny;
        p->controls[2].x = p->controls[3].x = p->x;
        p->controls[2].y = p->controls[3].y = p->y;
        ++p->moves;
    } else if (event == UI_NATIVE_MOUSE_DRAG_END) ++p->releases;
    return 0;
}

static int move_poll(void *data) {
    moving_probe *p = data;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", L"Mocida moving glass capture");
    DWORD pid = 0;
    if (window) GetWindowThreadProcessId(window, &pid);
    VERIFY(window && pid == GetCurrentProcessId());
    HWND lens = GetDlgItem(window, 102);
    HWND mouse = GetDlgItem(window, 103);
    VERIFY(lens && mouse);
    uint32_t pixels[BOX_W * BOX_H];
    VERIFY(capture(lens, pixels));
    VERIFY(rgb_at(pixels, BOX_W/2, BOX_H/2, BOX_W) == 0x24528cu);
    const float scale = GetDpiForWindow(window) / 96.f;
    const int halfX = (int)(BOX_W * scale * .5f), halfY = (int)(BOX_H * scale * .5f);
    SendMessageW(mouse, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(halfX, halfY));
    SendMessageW(mouse, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(halfX + (int)(120 * scale),
                                                          halfY + (int)(8 * scale)));
    VERIFY(p->moves == 1 && p->presses == 1 && !p->invalid);
    VERIFY(p->x >= 139 && p->x <= 141 && p->y >= 35 && p->y <= 37);
    VERIFY(capture(lens, pixels));
    VERIFY(rgb_at(pixels, BOX_W/2, BOX_H/2, BOX_W) == 0xc1774bu);
    /* Cross the bounded layer, then reverse a single tick. */
    SendMessageW(mouse, WM_MOUSEMOVE, MK_LBUTTON,
                 MAKELPARAM(halfX + (int)(500 * scale), halfY + (int)(500 * scale)));
    VERIFY(p->x == 170 && p->y == 82 && p->moves == 2);
    const POINT root = {(int)(170 * scale), (int)(82 * scale)};
    POINT actual = {0, 0};
    MapWindowPoints(lens, window, &actual, 1);
    VERIFY(abs(actual.x - root.x) <= 1 && abs(actual.y - root.y) <= 1);
    SendMessageW(mouse, WM_LBUTTONUP, 0, MAKELPARAM(halfX, halfY));
    VERIFY(p->releases == 1 && GetCapture() != mouse);
    printf("Win32 moving Glass: blue to amber, same HWND, clipped to 170,82, one release\n");
    p->passed = 1;
    return 1;
}

static int test_moving_lens(void) {
    UINativeControl items[] = {
        {.kind=UI_NATIVE_RECTANGLE, .x=12,.y=16,.width=115,.height=140,.textColor=0xff24528cu},
        {.kind=UI_NATIVE_RECTANGLE, .x=130,.y=16,.width=160,.height=140,.textColor=0xffc1774bu},
        {.x=20,.y=28,.width=BOX_W,.height=BOX_H},
        {.kind=UI_NATIVE_MOUSE_AREA,.x=20,.y=28,.width=BOX_W,.height=BOX_H,
         .value=UI_NATIVE_MOUSE_COORDINATES,
         .maximum=(1<<UI_NATIVE_MOUSE_PRESS)|(1<<UI_NATIVE_MOUSE_DRAG)|(1<<UI_NATIVE_MOUSE_DRAG_END)},
    };
    UINativeRegionStyle style = {UI_NATIVE_MATERIAL_GLASS, 0, 18, 0, 0, 1, 0, 0};
    VERIFY(UINative_InitMaterialRegion(&items[2], &style));
    moving_probe p = {.controls=items,.x=20,.y=28};
    UINativeView view = {.title="Mocida moving glass capture",.width=306,.height=182,
       .count=4,.controls=items,.flags=UI_NATIVE_HIDDEN|UI_NATIVE_DARK,
       .onEvent=move_lens,.onPoll=move_poll,.userData=&p};
    VERIFY(UINative_Run(&view) == UI_NATIVE_COMPLETE && p.passed);
    return 0;
}

static int gradient_poll(void *data) {
    int *passed = data;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", L"Mocida Win32 native gradient probe");
    DWORD pid = 0;
    if (window) GetWindowThreadProcessId(window, &pid);
    VERIFY(window && pid == GetCurrentProcessId());
    uint32_t pixels[BOX_W * BOX_H];
    VERIFY(capture(window, pixels));
    const uint32_t left = rgb_at(pixels,25,BOX_H/2,BOX_W);
    const uint32_t right = rgb_at(pixels,83,BOX_H/2,BOX_W);
    VERIFY((left >> 16) > 180 && (left & 255u) < 75);
    VERIFY((right >> 16) < 72 && (right & 255u) > 180);
    HWND lens = GetDlgItem(window, 101);
    VERIFY(capture(lens, pixels));
    const uint32_t center = rgb_at(pixels,BOX_W/2,BOX_H/2,BOX_W);
    VERIFY((center >> 16) >= 114 && (center >> 16) <= 144);
    VERIFY((center & 255u) >= 108 && (center & 255u) <= 140);
    printf("Win32 native Gradient: painted #%06x -> #%06x with clear Glass #%06x\n", left, right, center);
    *passed = 1;
    return 1;
}

static int test_gradient(void) {
    UINativeControl items[] = {
        {.kind=UI_NATIVE_RECTANGLE, .x=12,.y=12,.width=BOX_W,.height=BOX_H,.minimum=20,
         .value=UI_NATIVE_SHAPE_HORIZONTAL,.textColor=0xffff0000u,.maximum=0x0000ff},
        {.x=42,.y=24,.width=48,.height=48},
    };
    const UINativeRegionStyle style = {UI_NATIVE_MATERIAL_GLASS, 0, 14, 0, 0, 1, 0, 0};
    VERIFY(UINative_InitMaterialRegion(&items[1], &style));
    int passed = 0;
    const UINativeView view = {.title="Mocida Win32 native gradient probe",.width=132,.height=96,
        .count=2,.controls=items,.flags=UI_NATIVE_HIDDEN|UI_NATIVE_DARK,
        .onPoll=gradient_poll,.userData=&passed};
    VERIFY(UINative_Run(&view) == UI_NATIVE_COMPLETE && passed);
    return 0;
}

int main(void) {
    Probe probe = {0};
    char reduce[4] = {0};
    probe.reduced = GetEnvironmentVariableA("MOCIDA_REDUCE_TRANSPARENCY", reduce, sizeof(reduce)) == 1 &&
                    reduce[0] == '1';
    UINativeControl items[BOXES + SHAPES] = {0};
    UINativeControl *regions = items + SHAPES;
    probe.glass = &regions[4];
    items[0] = (UINativeControl){
        .kind = UI_NATIVE_RECTANGLE, .x = 126, .y = 90, .width = BOX_W,
        .height = BOX_H, .textColor = 0xff24528cu,
    };
    items[1] = (UINativeControl){
        .kind = UI_NATIVE_RECTANGLE, .x = 129, .y = 90, .width = 5,
        .height = BOX_H, .textColor = 0xfff5c577u,
    };
    for (int i = 0; i < BOXES; ++i) {
        UINativeRegionStyle style = {0};
        style.material = i < 4 ? UI_NATIVE_MATERIAL_METAL : i == 4 ? UI_NATIVE_MATERIAL_GLASS : UI_NATIVE_MATERIAL_VIBRANCY;
        style.alloy = i < 4 ? i : 0;
        style.radius = 21;
        style.refraction = i == 4 ? 1.f : 0.f;
        style.opacity = i == 4 ? 0.f : i == 5 ? .72f : 1.f;
        style.pointerLight = 1;
        regions[i].x = 10 + (i % 3) * (BOX_W + 8);
        regions[i].y = 10 + (i / 3) * (BOX_H + 8);
        regions[i].width = BOX_W;
        regions[i].height = BOX_H;
        if (!UINative_InitMaterialRegion(&regions[i], &style)) return EXIT_FAILURE;
    }
    UINativeView view = {0};
    view.title = "Mocida Win32 regional material probe";
    view.flags = UI_NATIVE_HIDDEN | UI_NATIVE_DARK;
    view.material = UI_NATIVE_MATERIAL_VIBRANCY;
    view.width = 366;
    view.height = 180;
    view.count = BOXES + SHAPES;
    view.controls = items;
    view.onPoll = poll;
    view.userData = &probe;
    const int result = UINative_Run(&view);
    if (result != UI_NATIVE_COMPLETE || probe.polls != 1 || !probe.passed) {
        fprintf(stderr, "region probe failed: result=%d polls=%d passed=%d\n", result, probe.polls, probe.passed);
        return EXIT_FAILURE;
    }
    if (!probe.reduced && (test_moving_lens() || test_gradient())) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
