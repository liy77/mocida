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
void UIWin32Canvas_Destroy(UIWin32Canvas *canvas);

/* Render to the client area, e.g. between BeginPaint and EndPaint. The adapter
 * reuses the render target and brush, resizes on demand, and recreates on the
 * next frame after a device-loss result. Returns 0 on failure or empty area. */
int UIWin32Canvas_PaintWindow(UIWin32Canvas *canvas, HWND window,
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
