/* A text field on a composed view that never stops drawing. The field scrolls, rests, and is
 * asked to repaint; what is on the screen must always be the canvas behind it, never the
 * white of an unpainted window. Needs a desktop: the window is really shown. */
#include <windows.h>
#include <uikit/native.h>
#include <stdio.h>
#include <stdlib.h>

#define TITLE L"Mocida editor smoke"
enum { WIDTH = 420, HEIGHT = 300, FIELD_W = 300, FIELD_H = 24 };

typedef struct Probe {
    UINativeControl *controls;
    int frames, polls, checks, failed;
} Probe;

static int draw(const UICanvasPainter *p, void *data) {
    (void)data;
    return p->ops->fillRect(p->context, 0, 0, p->width, p->height, 0x182040ff);
}

/* Counts the pixels of the field, as the screen shows them, that are not the canvas. */
static int wrong_pixels(HWND edit, int *total) {
    RECT r;
    GetWindowRect(edit, &r);
    const int w = r.right - r.left, h = r.bottom - r.top;
    HDC screen = GetDC(NULL), mem = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bitmap);
    BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
    int wrong = 0;
    *total = w * h;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const COLORREF c = GetPixel(mem, x, y);
            wrong += abs(GetRValue(c) - 0x18) + abs(GetGValue(c) - 0x20) + abs(GetBValue(c) - 0x40) > 12;
        }
    SelectObject(mem, old);
    DeleteObject(bitmap);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
    return wrong;
}

static int event(void *user, int32_t index, int32_t code, const char *text) {
    Probe *p = user;
    (void)text;
    if (index != 0 || code != 10) return 0;
    ++p->controls[0].fontSize; /* another frame to draw, always */
    ++p->frames;
    /* Two places in turn: one field stops where the other one was. It parks between them. */
    UINativeControl *field = &p->controls[1 + p->frames / 40 % 2], *other = &p->controls[2 - p->frames / 40 % 2];
    const int step = p->frames % 40;
    field->x = 40;
    field->y = 40 + (step < 20 ? step * 8 : 160);
    field->width = FIELD_W;
    field->height = FIELD_H;
    other->x = 0;
    other->y = HEIGHT;
    other->width = other->height = 1;
    /* A frame takes a while, so the queue is never empty. */
    Sleep(12);
    return 0;
}

static int poll(void *user) {
    Probe *p = user;
    HWND window = FindWindowW(L"Mocida.Native.Controls.v1", TITLE);
    if (!window) return ++p->failed;
    if (++p->polls < 6) return 0;
    for (int i = 1; i <= 2; ++i) {
        HWND edit = GetDlgItem(window, 100 + i);
        if (p->controls[i].width < FIELD_W || !edit) continue;
        if (p->polls % 2) InvalidateRect(edit, NULL, TRUE);
        typedef HRESULT(WINAPI * Flush)(void);
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        Flush flush = dwm ? (Flush)(void *)GetProcAddress(dwm, "DwmFlush") : NULL;
        if (flush) flush();
        int total = 0;
        const int wrong = wrong_pixels(edit, &total);
        ++p->checks;
        /* A caret is a few pixels. */
        if (wrong * 50 > total) {
            printf("poll %d, field %d at frame %d: %d of %d pixels are not the canvas\n",
                   p->polls, i, p->frames, wrong, total);
            ++p->failed;
        }
    }
    return p->polls >= 30;
}

int main(void) {
    UINativeControl controls[] = {
        {.kind = UI_NATIVE_CANVAS, .width = WIDTH, .height = HEIGHT, .minimum = 1, .value = 1, .fontSize = 1},
        {.kind = UI_NATIVE_INPUT, .text = "", .y = HEIGHT, .width = 1, .height = 1, .fontSize = 15},
        {.kind = UI_NATIVE_INPUT, .text = "", .y = HEIGHT, .width = 1, .height = 1, .fontSize = 15},
    };
    Probe p = {.controls = controls};
    UINativeView view = {.title = "Mocida editor smoke", .width = WIDTH, .height = HEIGHT,
                         .controls = controls, .count = 3, .userData = &p, .onEvent = event, .onPoll = poll};
    UINativeCanvasBinding binds[3] = {{.paint = draw, .userData = &p}};
    UINativeContainerInfo info[3] = {{.parent = -1}, {.parent = -1}, {.parent = -1}};
    const int result = UINative_RunCanvasTree(&view, info, binds);
    printf("%d frames, %d looks at a field, %d failed, result %d\n", p.frames, p.checks, p.failed, result);
    return !(result == UI_NATIVE_COMPLETE && p.checks > 8 && p.frames > 60 && !p.failed);
}
