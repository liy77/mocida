#ifndef MOCIDA_UIKIT_NATIVE_CANVAS_WIN32_H
#define MOCIDA_UIKIT_NATIVE_CANVAS_WIN32_H

#include <uikit/canvas_painter.h>

#ifdef _WIN32
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Win32 desktop Direct2D + DirectWrite adapter; no SDL dependency. Create,
 * render and destroy on the same UI thread. A frame callback may not re-enter
 * or destroy the adapter. The caller owns the HWND/HDC and must keep its
 * HWND alive until the canvas is destroyed. */
typedef struct UIWin32Canvas UIWin32Canvas;

UIWin32Canvas *UIWin32Canvas_Create(void);
/* Draw premultiplied 0xAARRGGBB pixels without covering the background. */
int UIWin32Canvas_DrawIcon(const UICanvasPainter *p, const uint32_t *pixels,
                           uint32_t w, uint32_t h, float x, float y, float dw, float dh);
/* Draw opaque 0xFFRRGGBB pixels into logical bounds during a Win32 paint. */
int UIWin32Canvas_DrawPixelsRect(const UICanvasPainter *p, const uint32_t *pixels,
                                 uint32_t w, uint32_t h, float x, float y, float dw, float dh);
/* Render a logical 96-DPI frame to a caller-owned top-down BGRA buffer. */
int UIWin32Canvas_Readback(int w, int h, UICanvasPaint paint, void *context,
                           unsigned char *out, size_t capacity);
void UIWin32Canvas_Destroy(UIWin32Canvas *canvas);

/* Render to the client area, e.g. between BeginPaint and EndPaint. The adapter
 * reuses the render target and brush, resizes on demand, and recreates on the
 * next frame after a device-loss result. Returns 0 on failure or empty area. */
int UIWin32Canvas_PaintWindow(UIWin32Canvas *canvas, HWND window,
                              UICanvasPaint paint, void *context);
/* Same, with logical coordinates determined by dpi instead of the window's. */
int UIWin32Canvas_PaintWindowDpi(UIWin32Canvas *canvas, HWND window, unsigned dpi,
                                 UICanvasPaint paint, void *context);

/* Render to the top-left pixel region of a BGRA-compatible memory DC or
 * device context at 96 DPI. Useful for capture/testing without a visible
 * window. Caller keeps the DC valid for the entire frame. */
int UIWin32Canvas_PaintDC(UIWin32Canvas *canvas, HDC dc, int width, int height,
                          UICanvasPaint paint, void *context);

/* Physical pixel bounds, with logical coordinates determined by dpi. */
int UIWin32Canvas_PaintScaledDC(UIWin32Canvas *canvas, HDC dc, int width, int height,
                                 unsigned dpi, UICanvasPaint paint, void *context);

#ifdef __cplusplus
}
#endif
#endif
#endif
