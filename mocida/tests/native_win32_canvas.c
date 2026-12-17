#include <uikit/native_canvas_win32.h>

#include <stdio.h>
#include <wchar.h>
#include <windowsx.h>
#include "canvas_basic_scene.h"

typedef struct {
    UIWin32Canvas *canvas;
    int frames, failures, clicks, clickX, clickY;
    float width, height;
} WindowScene;

static int Paint(const UICanvasPainter *p, void *context) {
    WindowScene *scene = (WindowScene *)context;
    ++scene->frames;
    scene->width = p->width;
    scene->height = p->height;
    if (!CanvasBasicScene(p, NULL)) return 0;
    return !scene->clicks ||
           p->ops->fillCircle(p->context, (float)scene->clickX, (float)scene->clickY,
                             8, 0x00ffffffu);
}

static LRESULT CALLBACK WindowProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    WindowScene *scene = (WindowScene *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW *create = (const CREATESTRUCTW *)lp;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)create->lpCreateParams);
    } else if (msg == WM_PAINT && scene) {
        PAINTSTRUCT info;
        BeginPaint(window, &info);
        if (!UIWin32Canvas_PaintWindow(scene->canvas, window, Paint, scene))
            ++scene->failures;
        EndPaint(window, &info);
        return 0;
    } else if (msg == WM_LBUTTONDOWN && scene) {
        const UINT dpi = GetDpiForWindow(window);
        scene->clickX = MulDiv(GET_X_LPARAM(lp), 96, dpi ? (int)dpi : 96);
        scene->clickY = MulDiv(GET_Y_LPARAM(lp), 96, dpi ? (int)dpi : 96);
        ++scene->clicks;
        InvalidateRect(window, NULL, FALSE);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

static int ExtraScene(const UICanvasPainter *p, void *unused) {
    const UICanvasPoint concave[] = {{20, 20}, {160, 20}, {160, 160},
                                     {90, 90}, {20, 160}};
    (void)unused;
    return p->ops->fillRect(p->context, 0, 0, p->width, p->height, 0x000080ffu) &&
           p->ops->fillPolygon(p->context, concave, 5, 0xffff00ffu) &&
           p->ops->drawText(p->context, "Mocida: S\xc3\xa3" "o", "Arial", 32,
                            50, 240, 0xffffffffu) &&
           p->ops->fillRect(p->context, 300, 80, 80, 80, 0xff000080u) &&
           !p->ops->fillPolygon(p->context, concave, 2, 0xffffffffu) &&
           !p->ops->fillCircle(p->context, 100, 50, -3, 0xffffffffu) &&
           !p->ops->drawText(p->context, "\xff", "Arial", 32, 0, 0, 0xffffffffu);
}

static int WriteBmp(const char *path, const BITMAPINFOHEADER *info, const void *pixels) {
    BITMAPFILEHEADER header = {0};
    const DWORD pixelsSize = (DWORD)info->biWidth * (DWORD)(-info->biHeight) * 4u;
    header.bfType = 0x4d42;
    header.bfOffBits = (DWORD)(sizeof(header) + sizeof(*info));
    header.bfSize = header.bfOffBits + pixelsSize;
    HANDLE output = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    if (output == INVALID_HANDLE_VALUE) return 0;
    DWORD wrote = 0;
    const int ok = WriteFile(output, &header, (DWORD)sizeof(header), &wrote, NULL) &&
                   wrote == sizeof(header) &&
                   WriteFile(output, info, (DWORD)sizeof(*info), &wrote, NULL) &&
                   wrote == sizeof(*info) &&
                   WriteFile(output, pixels, pixelsSize, &wrote, NULL) &&
                   wrote == pixelsSize;
    CloseHandle(output);
    return ok;
}

static int TestPixels(UIWin32Canvas *canvas, const char *capture) {
    enum { WIDTH = 800, HEIGHT = 600 };
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = WIDTH;
    info.bmiHeader.biHeight = -HEIGHT;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    HDC dc = CreateCompatibleDC(NULL);
    void *memory = NULL;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, NULL, 0);
    HGDIOBJ old = bitmap && dc ? SelectObject(dc, bitmap) : NULL;
    int ok = 0;
    if (memory && old && old != HGDI_ERROR &&
        !UIWin32Canvas_PaintDC(canvas, dc, 0, HEIGHT, CanvasBasicScene, NULL) &&
        UIWin32Canvas_PaintDC(canvas, dc, WIDTH, HEIGHT, CanvasBasicScene, NULL)) {
        GdiFlush();
        const uint32_t *pixels = (const uint32_t *)memory;
#define PIXEL(x, y) (pixels[(y) * WIDTH + (x)] & 0x00ffffffu)
        int bright = 0;
        for (int y = 400; y < 447; ++y)
            for (int x = 50; x < 285; ++x)
                bright += PIXEL(x, y) == 0x00ffffffu;
        ok = PIXEL(15, 15) == 0x00000080u && PIXEL(100, 100) == 0x00ff0000u &&
             PIXEL(400, 250) == 0x0000ff00u && PIXEL(601, 270) == 0x00ffff00u &&
             bright > 100;
        if (ok && capture) ok = WriteBmp(capture, &info.bmiHeader, memory);
        /* Repaint exactly to exercise cached font, shape and DC target. */
        if (ok) ok = UIWin32Canvas_PaintDC(canvas, dc, WIDTH, HEIGHT, CanvasBasicScene, NULL);
        if (ok) ok = UIWin32Canvas_PaintDC(canvas, dc, WIDTH, HEIGHT, ExtraScene, NULL);
        if (ok) {
            GdiFlush();
            bright = 0;
            for (int y = 240; y < 283; ++y)
                for (int x = 50; x < 250; ++x)
                    bright += PIXEL(x, y) == 0x00ffffffu;
            ok = PIXEL(90, 40) == 0x00ffff00u && PIXEL(90, 140) == 0x00000080u &&
                 bright > 100 && ((PIXEL(320, 100) >> 16) & 255u) >= 126u &&
                 ((PIXEL(320, 100) >> 16) & 255u) <= 130u &&
                 (PIXEL(320, 100) & 0xffffu) >= 62u &&
                 (PIXEL(320, 100) & 0xffffu) <= 65u;
        }
#undef PIXEL
    }
    if (old && old != HGDI_ERROR) SelectObject(dc, old);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    return ok;
}

static int TestWindow(void) {
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW spec = {0};
    spec.lpfnWndProc = WindowProc;
    spec.hInstance = instance;
    spec.lpszClassName = L"MocidaNativeCanvasTest";
    if (!RegisterClassW(&spec)) return 0;
    WindowScene scene = {0};
    scene.canvas = UIWin32Canvas_Create();
    if (!scene.canvas) {
        UnregisterClassW(spec.lpszClassName, instance);
        return 0;
    }
    HWND window = CreateWindowExW(0, spec.lpszClassName, L"Mocida Canvas 2D",
        WS_OVERLAPPEDWINDOW, 0, 0, 820, 640, NULL, NULL, instance, &scene);
    if (!window) {
        UIWin32Canvas_Destroy(scene.canvas);
        UnregisterClassW(spec.lpszClassName, instance);
        return 0;
    }
    /* Private hidden HWND; dispatch only its own lifecycle and pointer event. */
    SendMessageW(window, WM_PAINT, 0, 0);
    float initial = scene.width;
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(200, 200));
    int resized = SetWindowPos(window, NULL, 0, 0, 960, 720,
                              SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SendMessageW(window, WM_PAINT, 0, 0);
    RECT after = {0};
    const UINT dpi = GetDpiForWindow(window);
    const int gotClient = GetClientRect(window, &after);
    const float expectedWidth = (float)after.right * 96.0f / (dpi ? (float)dpi : 96.0f);
    int ok = resized && gotClient && scene.frames >= 2 && scene.failures == 0 &&
             scene.clicks == 1 && scene.width > initial &&
             scene.width >= expectedWidth - 1.0f && scene.width <= expectedWidth + 1.0f;
    UIWin32Canvas_Destroy(scene.canvas);
    SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    DestroyWindow(window);
    UnregisterClassW(spec.lpszClassName, instance);
    return ok;
}

int main(int argc, char **argv) {
    if (argc > 2) { fputs("usage: native_win32_canvas [capture.bmp]\n", stderr); return 2; }
    UIWin32Canvas *canvas = UIWin32Canvas_Create();
    if (!canvas) { fputs("Direct2D/DirectWrite initialization failed\n", stderr); return 1; }
    const int pixels = TestPixels(canvas, argc == 2 ? argv[1] : NULL);
    UIWin32Canvas_Destroy(canvas);
    const int window = TestWindow();
    printf("canvas basic: shapes/text/concavity/UTF-8=%s, hidden HWND/resize/input=%s\n",
           pixels ? "ok" : "failed", window ? "ok" : "failed");
    return !(pixels && window);
}
