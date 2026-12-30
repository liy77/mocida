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
/* A nonzero generation identifies an immutable image until the next frame.
 * Use zero to upload unconditionally. No pointer is held after the call. */
int UIWin32Canvas_DrawFrame(const UICanvasPainter *p, const uint32_t *pixels, uint64_t generation,
                             uint32_t w, uint32_t h, float x, float y, float dw, float dh);
/* Signal that a worker completed a frame. Coalesces with an existing tick. */
void UIWin32Canvas_FrameReady(void);
/* Render a logical 96-DPI frame to a caller-owned top-down BGRA buffer. */
int UIWin32Canvas_Readback(int w, int h, UICanvasPaint paint, void *context,
                           unsigned char *out, size_t capacity);
void UIWin32Canvas_Destroy(UIWin32Canvas *canvas);

/* A wrapped paragraph with styled UTF-16 ranges, laid out once and drawn at any scale. */
enum { UI_RICH_BOLD = 1, UI_RICH_ITALIC = 2, UI_RICH_STRIKE = 4, UI_RICH_MONO = 8, UI_RICH_LINK = 16 };
typedef struct UIRichSpan {
    uint32_t start, length, style;
} UIRichSpan;
typedef struct UIRichText UIRichText;
int UIWin32_ReadPicture(const wchar_t *path, uint32_t limit, uint32_t *w, uint32_t *h, uint32_t **pixels);
void UIWin32_FreePicture(uint32_t *pixels);
UIRichText *UIRich_Create(const uint16_t *text, uint32_t length, const UIRichSpan *spans,
                          uint32_t count, float size, float maxWidth);
void UIRich_Destroy(UIRichText *rich);
int UIRich_Metrics(UIRichText *rich, uint32_t length, float out[5]);
int UIRich_Range(UIRichText *rich, uint32_t start, uint32_t length, float *out, int capacity);
int UIRich_Draw(const UICanvasPainter *p, UIRichText *rich, float x, float y, float scale,
                const float clip[4], uint32_t rgba, uint32_t link);
int UIWin32Canvas_DrawSprite(const UICanvasPainter *p, const uint32_t *pixels, uint32_t w, uint32_t h,
                             const float box[4], const float clip[4], const float *round,
                             const float *tag, uint32_t tagColor, float opacity);

/* Render to the client area, e.g. between BeginPaint and EndPaint. The adapter
 * reuses the render target and brush, resizes on demand, and recreates on the
 * next frame after a device-loss result. Returns 0 on failure or empty area. */
int UIWin32Canvas_PaintWindow(UIWin32Canvas *canvas, HWND window,
                              UICanvasPaint paint, void *context);
/* Same, with logical coordinates determined by dpi instead of the window's. */
int UIWin32Canvas_PaintWindowDpi(UIWin32Canvas *canvas, HWND window, unsigned dpi,
                                 UICanvasPaint paint, void *context);

/* Same, straight to the screen through a flip-model swap chain, which waits for neither GDI nor
 * the refresh. GDI cannot draw in the window from then on. Children above it stay in view only
 * while it has WS_CLIPSIBLINGS. The finished pixels of `reads` (client pixels) also go to the
 * same place of `under`, a memory DC. Returns -1, with nothing drawn, where the system has no
 * such swap chain: use another way for that window. */
int UIWin32Canvas_Present(UIWin32Canvas *canvas, HWND window, unsigned dpi, UICanvasPaint paint, void *context,
                          const RECT *reads, int count, HDC under);

/* When moving, an unchanged read rectangle can use the previous frame's
 * background. Finish each animation with a synchronous presentation. */
int UIWin32Canvas_PresentPaced(UIWin32Canvas *canvas, HWND window, unsigned dpi, UICanvasPaint paint, void *context,
                               const RECT *reads, int count, HDC under, int moving);
/* Releases the swap chain of UIWin32Canvas_Present, so that its window can go. */
void UIWin32Canvas_Release(UIWin32Canvas *canvas);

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
