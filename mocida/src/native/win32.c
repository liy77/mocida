/* Real OS controls, not an SDL window embedding child handles. This host is
 * also compiled by the standalone CMake project without any SDL headers. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <ole2.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include "platform.h"
#include "video/win32.h"
#include "material_region.h"
#include "gesture_input.h"
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
#include "webview_win32.h"
#endif
#include "mouse_events.h"
#include "win32_assets.h"
#include "win32_appearance.h"
#include <uikit/appearance.h>
#include <uikit/native_canvas_win32.h>

enum { FIRST_ID = 100, FIRST_SEGMENT_ID = 4096, TILE = 64, WATCH_TIMER = 1, INPUT_ACTION = 0x10000,
       WM_LAYOUT = WM_APP + 146, WM_FRAME = WM_APP + 147,
       /* frameTimer of a view whose frames follow the monitor instead of a timer. */
       PACED = -1 };
static const wchar_t CLASS_NAME[] = L"Mocida.Native.Controls.v1";
static const DWORD DIALOG_STYLE = WS_POPUP | WS_CAPTION | WS_CLIPCHILDREN;
static const DWORD DIALOG_EX = WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW;

typedef struct NativeHost NativeHost;

typedef struct {
    MocidaRegionCache tile;
    UIMaterialPointer light;
    HBITMAP bitmap;
    void *bgra;
    uint64_t uploaded;
    int width, height;
    int dragging, tracking;
} WinRegion;

typedef struct NativeItem {
    HWND hwnd;
    HWND *segments;
    UIWin32Canvas *canvas;
    MocidaGesture *gesture;
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
    MocidaWinWebView *webview;
#endif
    MocidaPointer pointer;
    HFONT font;
    char *lastText;
    wchar_t *label;
    NativeHost *host;
    RECT placedBounds; /* last logical model frame, not scrolled device pixels */
    RECT devicePlacement; /* last SetWindowPos origin and size (right/bottom hold cx/cy) */
    int devicePlaced;
    int placeAfterFrame; /* an editor whose window moves right after the next composed frame */
    WinRegion *region;
    MocidaRegionCache pane;
    HBRUSH brush;
    uint64_t brushRevision;
    uint64_t underHash; /* composed pixels behind an editor at its last repaint */
    int stale;          /* its pixels did not survive a minimize */
    RECT wantedBounds;  /* where the last composed frame has a MouseArea */
    RECT underRect;     /* where `under` holds them, when it does not hold the whole frame */
    int index, hover, fontPx, scrollPos[2], wheelRemainder[2], canvasRejected, frameTimer;
    int canvasSeen; /* fontSize of the composed canvas when it was last asked to paint */
    struct NativeItem *firstChild, *nextSibling;
    UINT scrollDpi;
} NativeItem;

typedef struct {
    int customTitlebar, maxWidth, maxHeight, maxZoom;
} WinWindowOptions;
#ifdef _MSC_VER
static __declspec(thread) WinWindowOptions pendingOptions;
#else
static _Thread_local WinWindowOptions pendingOptions;
#endif

void UINative_Win32WindowOptions(int32_t customTitlebar, int32_t maxWidth, int32_t maxHeight) {
    pendingOptions.customTitlebar = !!customTitlebar;
    pendingOptions.maxWidth = maxWidth > 0 && maxWidth <= 32767 ? maxWidth : 0;
    pendingOptions.maxHeight = maxHeight > 0 && maxHeight <= 32767 ? maxHeight : 0;
}

void UINative_Win32ContentZoom(int32_t maxPercent) {
    pendingOptions.maxZoom = maxPercent > 100 && maxPercent <= 400 ? maxPercent : 0;
}

#ifdef _MSC_VER
static __declspec(thread) HWND runningWindow;
#else
static _Thread_local HWND runningWindow;
#endif
/* Frames of a moving view follow the monitor: a 16 ms window timer really comes every 25 ms or
 * so, and unevenly. One thread waits for the compositor and asks the window for one frame at a
 * time, so a slow frame never leaves a queue behind it. */
static HANDLE paceWake;
static HWND volatile paceWindow;
static HWND paceAsked; /* UI thread: a WM_FRAME for this window is on its way */

/* A worker can finish between compositor ticks. Consume the one outstanding
 * request, never enqueue a second tick. Leave normal pacing to the compositor
 * when there is no new 3D image, including while the user is in a menu. */
void UIWin32Canvas_FrameReady(void) {
    HWND w = (HWND)InterlockedExchangePointer((PVOID volatile *)&paceWindow, NULL);
    if (w && !PostMessageW(w, WM_FRAME, 0, 0))
        InterlockedCompareExchangePointer((PVOID volatile *)&paceWindow, w, NULL);
}

static DWORD WINAPI pace_frames(void *unused) {
    (void)unused;
    /* Only the pacing worker gets a short scheduling boost. It sleeps
     * between requests and never runs layout or user callbacks. */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    LARGE_INTEGER rate, last, now;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&last);
    /* DwmFlush also waits for pending surface updates. On a busy desktop
     * that can stall an otherwise ready animation for several refreshes.
     * Schedule one wake against the compositor clock instead. Older Windows
     * versions without high-resolution timers keep the compositor wait. */
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                         TIMER_MODIFY_STATE | SYNCHRONIZE);
    LONGLONG period = 0, epoch = 0, sampled = 0;
    const LONGLONG minimum = rate.QuadPart * 4 / 1000;
    for (;;) {
        WaitForSingleObject(paceWake, INFINITE);
        QueryPerformanceCounter(&now);
        if (timer && (!sampled || now.QuadPart - sampled >= rate.QuadPart)) {
            DWM_TIMING_INFO info = {0};
            info.cbSize = sizeof(info);
            sampled = now.QuadPart;
            period = 0;
            if (SUCCEEDED(DwmGetCompositionTimingInfo(NULL, &info)) && info.qpcRefreshPeriod &&
                info.qpcRefreshPeriod <= (ULONGLONG)rate.QuadPart / 20) {
                period = (LONGLONG)info.qpcRefreshPeriod;
                epoch = (LONGLONG)info.qpcVBlank;
                /* Keep the original 250 Hz ceiling on very fast monitors. */
                if (period < minimum) period *= (minimum + period - 1) / period;
            }
        }
        int timed = 0;
        if (period) {
            /* Skip missed refreshes. A slow frame never accrues a backlog. */
            LONGLONG phase = (now.QuadPart - epoch) % period;
            if (phase < 0) phase += period;
            LONGLONG delay = period - phase;
            if (now.QuadPart + delay - last.QuadPart < minimum) delay += period;
            /* High-refresh timers can overshoot the vblank by a scheduler
             * quantum. Sleep for the bulk of the period and reserve at most
             * 500us for the final alignment, only for a requested frame. */
            const LONGLONG deadline = now.QuadPart + delay;
            const LONGLONG lead = period * 120 <= rate.QuadPart ? rate.QuadPart / 2000 : 0;
            LARGE_INTEGER due;
            LONGLONG sleepTicks = delay > lead ? delay - lead : 0;
            if (!sleepTicks) {
                timed = 1;
            } else {
                due.QuadPart = -((sleepTicks * 10000000 + rate.QuadPart - 1) / rate.QuadPart);
                if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE))
                    timed = WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0;
            }
            if (timed && lead) {
                do {
                    YieldProcessor();
                    QueryPerformanceCounter(&now);
                } while (now.QuadPart < deadline && paceWindow);
            }
        }
        if (!timed) {
            do {
                if (FAILED(DwmFlush())) Sleep(8);
                QueryPerformanceCounter(&now);
            } while (now.QuadPart - last.QuadPart < minimum);
        }
        QueryPerformanceCounter(&last);
        HWND w = (HWND)InterlockedExchangePointer((PVOID volatile *)&paceWindow, NULL);
        if (w) PostMessageW(w, WM_FRAME, 0, 0);
    }
}

/* UI thread only. Asks for one WM_FRAME at the next refresh; 0 when there is no pacing thread. */
static int request_frame(HWND w) {
    static int started;
    if (!started) {
        paceWake = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE thread = paceWake ? CreateThread(NULL, 0, pace_frames, NULL, 0, NULL) : NULL;
        started = thread ? 1 : -1;
        if (thread) CloseHandle(thread);
    }
    if (started < 0) return 0;
    if (paceAsked == w) return 1;
    InterlockedExchangePointer((PVOID volatile *)&paceWindow, w);
    if (!SetEvent(paceWake)) return 0;
    paceAsked = w;
    return 1;
}

/* The latest running view with a poll timer, for UINative_RequestPoll from any thread. */
static HWND volatile pollWindow;

void UINative_RequestPoll(void) {
    HWND w = pollWindow;
    if (w) PostMessageW(w, WM_TIMER, WATCH_TIMER, 0);
}

int UINative_WindowSeeThrough(int32_t on) { (void)on; return runningWindow != NULL; }
void UINative_DesktopFollow(void) {}
void UINative_DesktopStop(void) {}
void UINative_DesktopNotify(void (*changed)(void)) { (void)changed; }
void UINative_DesktopSetWindow(int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)x; (void)y; (void)width; (void)height;
}
void UINative_DesktopPump(void) {}
int UINative_DesktopNeedBehind(void) { return 0; }
int UINative_DesktopCopy(int32_t *x, int32_t *y, int32_t *width, int32_t *height,
                         uint64_t *generation, uint32_t *pixels, int32_t capacity) {
    (void)x; (void)y; (void)width; (void)height; (void)generation; (void)pixels; (void)capacity;
    return 0;
}

uintptr_t UINative_WindowHandle(void) {
    return (uintptr_t)runningWindow;
}

int UINative_WindowContentRect(UINativeRect *rect) {
    RECT client, window;
    POINT origin = {0, 0};
    if (!rect || !runningWindow || !GetClientRect(runningWindow, &client) ||
        !GetWindowRect(runningWindow, &window) || !ClientToScreen(runningWindow, &origin)) return 0;
    *rect = (UINativeRect){origin.x - window.left, origin.y - window.top, client.right, client.bottom};
    return 1;
}

void UINative_Win32WindowCommand(int32_t command) {
    HWND w = runningWindow;
    if (!w) return;
    /* Posted, so an event callback never re-enters the host mid-dispatch. */
    switch (command) {
    case UI_NATIVE_WINDOW_MINIMIZE: PostMessageW(w, WM_SYSCOMMAND, SC_MINIMIZE, 0); break;
    case UI_NATIVE_WINDOW_MAXIMIZE:
        PostMessageW(w, WM_SYSCOMMAND, IsZoomed(w) ? SC_RESTORE : SC_MAXIMIZE, 0);
        break;
    case UI_NATIVE_WINDOW_CLOSE: PostMessageW(w, WM_CLOSE, 0, 0); break;
    default: break;
    }
}

#ifdef _MSC_VER
static __declspec(thread) UINT contentDpi = 96;
#else
static _Thread_local UINT contentDpi = 96;
#endif

uint32_t UINative_Win32ContentDpi(void) {
    return contentDpi;
}

uint32_t UINative_ContentScalePercent(void) {
    return (contentDpi * 100u + 48u) / 96u;
}

int UINative_WindowFrame(UINativeRect *frame) {
    RECT r;
    if (!frame || !runningWindow || !GetWindowRect(runningWindow, &r)) return 0;
    *frame = (UINativeRect){r.left, r.top, r.right - r.left, r.bottom - r.top};
    return 1;
}

int UINative_WindowSetFrame(const UINativeRect *frame) {
    if (!frame || !runningWindow || frame->width < 1 || frame->height < 1) return 0;
    return SetWindowPos(runningWindow, NULL, frame->x, frame->y, frame->width, frame->height,
                        SWP_NOZORDER | SWP_NOACTIVATE) != 0;
}

int UINative_WindowSetStyle(uint32_t flags) {
    HWND w = runningWindow;
    if (!w || (flags & ~UI_NATIVE_WINDOW_STYLE_MASK)) return 0;
    LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    const LONG_PTR frame = WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
    style = (flags & UI_NATIVE_WINDOW_UNDECORATED) ? ((style & ~frame) | WS_POPUP) : ((style & ~WS_POPUP) | frame);
    ex = (flags & UI_NATIVE_WINDOW_NO_TASKBAR) ? ((ex | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW)
                                               : ((ex & ~WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW);
    SetWindowLongPtrW(w, GWL_STYLE, style);
    SetWindowLongPtrW(w, GWL_EXSTYLE, ex);
    return SetWindowPos(w, (flags & UI_NATIVE_WINDOW_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED) != 0;
}

int UINative_WindowShow(int32_t visible, int32_t activate) {
    HWND w = runningWindow;
    if (!w) return 0;
    if (!visible) {
        ShowWindow(w, SW_HIDE);
        return 1;
    }
    ShowWindow(w, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (activate) SetForegroundWindow(w);
    return 1;
}

int UINative_WindowVisible(void) {
    return runningWindow && IsWindowVisible(runningWindow);
}

int UINative_WindowActive(void) {
    return runningWindow && GetForegroundWindow() == runningWindow;
}

int UINative_CursorPosition(int32_t *x, int32_t *y) {
    POINT p;
    if (!x || !y || !GetCursorPos(&p)) return 0;
    *x = p.x;
    *y = p.y;
    return 1;
}

typedef struct WinMonitorWalk {
    int32_t want, seen;
    HMONITOR found;
} WinMonitorWalk;

static BOOL CALLBACK walk_monitor(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM data) {
    (void)dc;
    (void)rect;
    WinMonitorWalk *walk = (WinMonitorWalk *)data;
    if (walk->seen++ == walk->want) {
        walk->found = monitor;
        return FALSE;
    }
    return TRUE;
}

int32_t UINative_MonitorCount(void) {
    WinMonitorWalk walk = {-1, 0, NULL};
    EnumDisplayMonitors(NULL, NULL, walk_monitor, (LPARAM)&walk);
    return walk.seen;
}

int UINative_Monitor(int32_t index, UINativeRect *work, UINativeRect *bounds, int32_t *primary) {
    WinMonitorWalk walk = {index, 0, NULL};
    if (index < 0) return 0;
    EnumDisplayMonitors(NULL, NULL, walk_monitor, (LPARAM)&walk);
    MONITORINFO info = {sizeof(info)};
    if (!walk.found || !GetMonitorInfoW(walk.found, &info)) return 0;
    if (work)
        *work = (UINativeRect){info.rcWork.left, info.rcWork.top, info.rcWork.right - info.rcWork.left,
                               info.rcWork.bottom - info.rcWork.top};
    if (bounds)
        *bounds = (UINativeRect){info.rcMonitor.left, info.rcMonitor.top,
                                 info.rcMonitor.right - info.rcMonitor.left,
                                 info.rcMonitor.bottom - info.rcMonitor.top};
    if (primary) *primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    return 1;
}

int32_t UINative_MonitorAt(int32_t x, int32_t y) {
    HMONITOR target = MonitorFromPoint((POINT){x, y}, MONITOR_DEFAULTTONEAREST);
    const int32_t count = UINative_MonitorCount();
    for (int32_t i = 0; i < count; ++i) {
        WinMonitorWalk walk = {i, 0, NULL};
        EnumDisplayMonitors(NULL, NULL, walk_monitor, (LPARAM)&walk);
        if (walk.found == target) return i;
    }
    return -1;
}

struct NativeHost {
    const UINativeView *view;
    WinWindowOptions options;
    const UINativeContainerInfo *info;
    const UINativeSurface *surface;
    int surfaceAttached;
    const UINativeCanvasBinding *canvases;
    HWND window;
    UINT dpi;        /* content DPI: the monitor's, raised by the content zoom */
    UINT monitorDpi; /* the window frame and its size limits always use this */
    /* Last composed frame, behind native overlays; editors crop their backgrounds from it. */
    HDC under;
    HBITMAP underBitmap;
    void *underPixels;
    HGDIOBJ underPrevious;
    int underW, underH, underValid, underPaced;
    int flip; /* the composed canvas presents by itself: 1 yes, -1 this system cannot */
    HWND flipSurface; /* holds the swap chain of a host-composited view */
    HDWP batch[8];
    HWND batchParent[8];
    int batching, batchCount, batchFailed, layoutPending, minimized;
    int placeStill;      /* frames in a row that moved no MouseArea */
    int placeLate;       /* MouseAreas wait for the content above them to stop moving */
    ULONGLONG placeTime; /* when they were last put in place */
    NativeItem *items;
    NativeAssets *assets;
    MocidaWinPaint *paint;
    MocidaWinPaint *shapePaint; /* also used with the stock/system control appearance */
    UIAppearancePalette palette;
    HBRUSH editBrush, disabledBrush;
    int ready, syncing, failed, done, highContrast, solidBackdrop, hasShapes;
    int dialogIndex, dialogActive, hasMouseCoordinates;
    HWND modalFocus;
    HWND lightTarget;
    POINT lightPoint;
    BITMAPINFO bitmap;
    uint32_t tile[TILE * TILE];
};

static wchar_t *utf16(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0 || (size_t)n > SIZE_MAX / sizeof(wchar_t)) return NULL;
    wchar_t *p = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (p && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, p, n)) return p;
    free(p);
    return NULL;
}

static char *input_text(HWND hwnd) {
    int n = GetWindowTextLengthW(hwnd);
    if (n < 0 || n >= INT_MAX || (size_t)n >= SIZE_MAX / sizeof(wchar_t)) return NULL;
    wchar_t *wide = (wchar_t *)calloc((size_t)n + 1, sizeof(wchar_t));
    if (!wide) return NULL;
    GetWindowTextW(hwnd, wide, n + 1);
    int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char *text = bytes > 0 ? (char *)malloc((size_t)bytes) : NULL;
    if (text && !WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, bytes, NULL, NULL)) {
        free(text);
        text = NULL;
    }
    free(wide);
    return text;
}

/* Stock EDIT expects CRLF while the model uses LF on every platform. */
static wchar_t *textarea_utf16(const char *text) {
    wchar_t *lf = utf16(text);
    if (!lf || !wcschr(lf, L'\n')) return lf;
    const size_t n = wcslen(lf);
    if (n > (SIZE_MAX / sizeof(wchar_t) - 1) / 2) { free(lf); return NULL; }
    wchar_t *crlf = (wchar_t *)malloc((2 * n + 1) * sizeof(wchar_t));
    if (crlf) {
        wchar_t *out = crlf;
        for (const wchar_t *in = lf; *in; ++in) {
            if (*in == L'\n') *out++ = L'\r';
            *out++ = *in;
        }
        *out = 0;
    }
    free(lf);
    return crlf;
}

static char *edit_model_text(HWND w, int kind) {
    char *text = input_text(w);
    if (text && kind == UI_NATIVE_TEXTAREA) {
        char *out = text;
        for (const char *in = text; *in; ++in) {
            if (*in == '\r') {
                if (in[1] != '\n') *out++ = '\n';
            } else {
                *out++ = *in;
            }
        }
        *out = 0;
    }
    return text;
}

static int pixels(const NativeHost *h, int value) {
    return MulDiv(value, (int)h->dpi, 96);
}

static int acrylicWanted; /* see UINative_WindowAcrylic */

static DWORD window_style(const NativeHost *h) {
    /* DWM gives its system backdrops only to windows with a caption; a custom title bar still
     * covers it (WM_NCCALCSIZE). */
    return h->options.customTitlebar
        ? WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
          (acrylicWanted ? WS_CAPTION : 0)
        : WS_OVERLAPPEDWINDOW;
}

static RECT frame(const NativeHost *h, int width, int height) {
    RECT r = {0, 0, MulDiv(width, (int)h->monitorDpi, 96), MulDiv(height, (int)h->monitorDpi, 96)};
    /* A custom title bar's client covers the whole frame (WM_NCCALCSIZE). */
    if (!h->options.customTitlebar)
        AdjustWindowRectExForDpi(&r, window_style(h), FALSE, WS_EX_CONTROLPARENT, h->monitorDpi);
    return r;
}

static void refresh_tile(NativeHost *h) {
    HIGHCONTRASTW contrast = {0};
    contrast.cbSize = sizeof(contrast);
    h->highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                      (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const int reduced = mocida_native_reduce();
    h->solidBackdrop = !h->view->material || reduced;
    BITMAPINFOHEADER *b = &h->bitmap.bmiHeader;
    b->biSize = sizeof(*b);
    b->biWidth = TILE;
    b->biHeight = -TILE; /* row zero is the upper edge */
    b->biPlanes = 1;
    b->biBitCount = 32;
    b->biCompression = BI_RGB;
    for (int y = 0; y < TILE; ++y) {
        for (int x = 0; x < TILE; ++x) {
            h->tile[y * TILE + x] = mocida_native_sample(h->view,
                (float)x / (TILE - 1), (float)y / (TILE - 1), reduced);
        }
    }
    /* Unsupported attributes simply leave the system title bar unchanged. */
    BOOL dark = !h->highContrast && (h->view->flags & UI_NATIVE_DARK);
    DwmSetWindowAttribute(h->window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    if (h->options.customTitlebar) {
        /* The app draws its own chrome: round the frame and drop the accent outline. */
        DWORD round = 2 /* DWMWCP_ROUND */, border = 0xFFFFFFFE /* DWMWA_COLOR_NONE */;
        DwmSetWindowAttribute(h->window, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
        DwmSetWindowAttribute(h->window, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    }
}

static void paint_paper_at(NativeHost *h, HDC dc, POINT origin) {
    RECT parent;
    GetClientRect(h->window, &parent);
    OffsetRect(&parent, origin.x, origin.y);
    if (GetPropW(h->window, L"MocidaAcrylic")) {
        /* Black is clear to DWM: the backdrop shows wherever the composed picture lets it. */
        FillRect(dc, &parent, (HBRUSH)GetStockObject(BLACK_BRUSH));
        return;
    }
    if (h->highContrast) {
        FillRect(dc, &parent, GetSysColorBrush(COLOR_WINDOW));
        return;
    }
    if (h->solidBackdrop) {
        COLORREF before = SetDCBrushColor(dc, mocida_win_color(h->tile[0]));
        FillRect(dc, &parent, GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, before);
        return;
    }
    int saved = SaveDC(dc);
    if (saved) {
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
    }
    StretchDIBits(dc, origin.x, origin.y, parent.right - parent.left, parent.bottom - parent.top,
                  0, 0, TILE, TILE, h->tile, &h->bitmap, DIB_RGB_COLORS, SRCCOPY);
    if (saved) RestoreDC(dc, saved);
}

static void paint_shape(HDC dc, RECT r, const UINativeControl *c, float scale) {
    int w, h;
    uint32_t *data = mocida_native_shape_pixels(c, scale, &w, &h);
    if (!data) return;
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bitmap) {
        memcpy(bits, data, (size_t)w * h * 4);
        HDC src = CreateCompatibleDC(dc);
        if (src) {
            HGDIOBJ old = SelectObject(src, bitmap);
            const BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            AlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, src, 0, 0, w, h, blend);
            SelectObject(src, old);
            DeleteDC(src);
        }
        DeleteObject(bitmap);
    }
    free(data);
}

/* Decorative shapes are painted in source order onto the host, not onto
 * separately opaque child windows. Labels reuse this background so the
 * shape underneath remains visible through their text. */
static void paint_backdrop_at(NativeHost *h, HDC dc, POINT origin) {
    paint_paper_at(h, dc, origin);
    if (!h->hasShapes) return;
    RECT clip;
    if (GetClipBox(dc, &clip) <= NULLREGION) return;
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        if (c->kind != UI_NATIVE_RECTANGLE) continue;
        RECT r = {origin.x + pixels(h, c->x), origin.y + pixels(h, c->y),
                  origin.x + pixels(h, c->x + c->width), origin.y + pixels(h, c->y + c->height)};
        RECT intersection;
        if (!IntersectRect(&intersection, &r, &clip)) continue;
        if (c->imageFit) paint_shape(dc, r, c, h->dpi / 96.f);
        else
            mocida_win_round_fill(h->shapePaint, dc, r, pixels(h, c->minimum), c->textColor);
    }
}

/* Keep Windows EDIT semantics. A single sampled tile supplies the editor,
 * its frame, and the parts of an overlay visible behind its children. */
static HBRUSH pane_brush(NativeItem *item, HDC dc, int width, int height) {
    NativeHost *h = item->host;
    const UINativeControl *c = &h->view->controls[item->index];
    if (!h->paint || h->highContrast || width < 2 || height < 2 ||
        (int64_t)width * height > 2097152 || mocida_native_reduce()) return NULL;
    RECT client;
    GetClientRect(h->window, &client);
    if (client.right <= 0 || client.bottom <= 0) return NULL;
    const int field = c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA;
    const float scale = h->dpi / 96.f;
    const int active = field && GetFocus() == item->hwnd;
    MocidaRegionWindowSource source;
    uint64_t key = mocida_native_region_window_source(&source, h->view, item->index,
        client.right / scale, client.bottom / scale);
    MocidaRegionCache *tile = &item->pane;
    if (!mocida_native_control_glass(tile, c, width, height, scale, active, &source, key))
        return NULL;
    if (item->brush && item->brushRevision == tile->revision) return item->brush;

    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bitmap = mem ? CreateCompatibleBitmap(dc, width, height) : NULL;
    HGDIOBJ old = bitmap ? SelectObject(mem, bitmap) : NULL;
    HBRUSH brush = NULL;
    if (old && old != HGDI_ERROR) {
        BITMAPINFO info = {0};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = tile->width;
        info.bmiHeader.biHeight = -tile->height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        /* Flatten only the rounded fringe against the application backdrop. */
        uint32_t *rgb = malloc((size_t)tile->width * tile->height * sizeof(*rgb));
        if (rgb) {
            for (int i = 0; i < tile->width * tile->height; ++i) {
                const uint32_t px = tile->pixels[i];
                const unsigned a = px >> 24;
                uint32_t col = px & 0xffffffu;
                if (a < 255) {
                    const float x = c->x + ((i % tile->width) + .5f) * tile->logicalWidth / tile->width;
                    const float y = c->y + ((i / tile->width) + .5f) * tile->logicalHeight / tile->height;
                    const uint32_t back = mocida_native_region_window(&source, x, y);
                    col += UIMaterial_MixRGB(back, 0, a / 255.f);
                }
                rgb[i] = col;
            }
            SetStretchBltMode(mem, HALFTONE);
            SetBrushOrgEx(mem, 0, 0, NULL);
            int rows = StretchDIBits(mem, 0, 0, width, height, 0, 0, tile->width, tile->height,
                                     rgb, &info, DIB_RGB_COLORS, SRCCOPY);
            if (rows && rows != GDI_ERROR) brush = CreatePatternBrush(bitmap);
            free(rgb);
        }
        SelectObject(mem, old);
    }
    if (mem) DeleteDC(mem);
    if (bitmap) DeleteObject(bitmap);
    if (brush) {
        if (item->brush) DeleteObject(item->brush);
        item->brush = brush;
        item->brushRevision = tile->revision;
    }
    return brush;
}

static int panel_background(NativeHost *h, HWND child, HDC dc) {
    if (!h->info || !h->paint || h->highContrast) return 0;
    int index = GetDlgCtrlID(child) - FIRST_ID;
    if (h->dialogIndex >= 0 && h->items[h->dialogIndex].hwnd == child) index = h->dialogIndex;
    if (index < 0 || index >= h->view->count) return 0;
    if (h->info[index].parent >= 0) index = h->info[index].parent;
    const int kind = h->view->controls[index].kind;
    if (kind != UI_NATIVE_POPUP && kind != UI_NATIVE_DIALOG) return 0;
    NativeItem *panel = &h->items[index];
    RECT bounds, box;
    if (!GetClientRect(panel->hwnd, &bounds) || !GetClientRect(child, &box)) return 0;
    HBRUSH brush = pane_brush(panel, dc, bounds.right, bounds.bottom);
    if (!brush) return 0;
    POINT anchor = {0, 0}, old;
    MapWindowPoints(panel->hwnd, child, &anchor, 1);
    SetBrushOrgEx(dc, anchor.x, anchor.y, &old);
    FillRect(dc, &box, brush);
    SetBrushOrgEx(dc, old.x, old.y, NULL);
    return 1;
}

static void paint_backdrop(NativeHost *h, HDC dc, HWND child) {
    if (child && panel_background(h, child, dc)) return;
    if (child && h->info && !h->highContrast) {
        int index = GetDlgCtrlID(child) - FIRST_ID;
        if (index >= 0 && index < h->view->count) {
            if (h->info[index].parent >= 0) index = h->info[index].parent;
            const UINativeControl *card = &h->view->controls[index];
            if (card->kind == UI_NATIVE_POPUP) {
                RECT box;
                GetClientRect(child, &box);
                COLORREF old = SetDCBrushColor(dc, mocida_win_color(card->textColor));
                FillRect(dc, &box, GetStockObject(DC_BRUSH));
                SetDCBrushColor(dc, old);
                return;
            }
        }
    }
    POINT origin = {0, 0};
    if (child) MapWindowPoints(h->window, child, &origin, 1);
    paint_backdrop_at(h, dc, origin);
}

static void drop_region(WinRegion *part) {
    if (!part) return;
    if (part->bitmap) DeleteObject(part->bitmap);
    mocida_native_region_drop(&part->tile);
    free(part);
}

static void paint_region(NativeItem *item, HWND window, HDC dc) {
    NativeHost *h = item->host;
    WinRegion *part = item->region;
    const UINativeControl *c = &h->view->controls[item->index];
    RECT client, rect;
    GetClientRect(h->window, &client);
    GetClientRect(window, &rect);
    if (client.right < 1 || client.bottom < 1 || rect.right < 1 || rect.bottom < 1) return;
    paint_backdrop(h, dc, window);
    const float scale = h->dpi / 96.f;
    MocidaRegionWindowSource source;
    const uint64_t generation = mocida_native_region_window_source(&source, h->view, item->index,
        client.right / scale, client.bottom / scale);
    const int reduced = h->highContrast || mocida_native_reduce();
    if (!mocida_native_region_tile(&part->tile, c, h->view, (float)c->x, (float)c->y,
        rect.right / scale, rect.bottom / scale, scale, reduced, part->light,
        mocida_native_region_window, &source, generation)) return;
    /* High contrast uses the user's actual system window color. No visual
     * information is conveyed only by this decoration. */
    if (h->highContrast) return;
    const MocidaRegionCache *tile = &part->tile;
    if (!part->bitmap || part->width != tile->width || part->height != tile->height) {
        if (part->bitmap) DeleteObject(part->bitmap);
        BITMAPINFO info = {0};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = tile->width;
        info.bmiHeader.biHeight = -tile->height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        part->bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &part->bgra, NULL, 0);
        if (!part->bitmap) return;
        part->width = tile->width;
        part->height = tile->height;
        part->uploaded = 0;
    }
    if (part->uploaded != tile->revision) {
        /* Synchronize outstanding GDI reads of the DIB before overwriting a
         * cached pose. Mouse motion, not a timer, invalidates this upload. */
        GdiFlush();
        memcpy(part->bgra, tile->pixels, (size_t)tile->width * tile->height * 4u);
        part->uploaded = tile->revision;
    }
    HDC bitmap = CreateCompatibleDC(dc);
    if (!bitmap) return;
    HGDIOBJ old = SelectObject(bitmap, part->bitmap);
    if (old && old != HGDI_ERROR) {
        const BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        AlphaBlend(dc, 0, 0, rect.right, rect.bottom, bitmap, 0, 0, tile->width, tile->height, blend);
        SelectObject(bitmap, old);
    }
    DeleteDC(bitmap);
}

static void region_motion(NativeItem *item, HWND w, LPARAM lp, float strength) {
    const UINativeControl *c = &item->host->view->controls[item->index];
    if (!c->bold) return;
    RECT box;
    GetClientRect(w, &box);
    if (box.right < 1 || box.bottom < 1) return;
    const float u = (float)GET_X_LPARAM(lp) / box.right;
    const float v = (float)GET_Y_LPARAM(lp) / box.bottom;
    if (strength < 1.0f && !mocida_native_region_hit(c, u * c->width, v * c->height))
        strength = 0.f;
    if (mocida_native_region_light(&item->region->light, u, v, strength))
        InvalidateRect(w, NULL, FALSE);
}

static LRESULT CALLBACK region_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR token, DWORD_PTR ref) {
    NativeItem *item = (NativeItem *)ref;
    WinRegion *part = item->region;
    const UINativeControl *c = &item->host->view->controls[item->index];
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        paint_region(item, window, dc);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_region(item, window, (HDC)wp);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST: {
        if (!c->bold || item->host->highContrast || mocida_native_reduce()) return HTTRANSPARENT;
        POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(window, &p);
        const float inverse = 96.f / item->host->dpi;
        return mocida_native_region_hit(c, p.x * inverse, p.y * inverse) ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_MOUSEMOVE:
        if (!part->tracking) {
            TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, window, 0};
            part->tracking = TrackMouseEvent(&track) != 0;
        }
        region_motion(item, window, lp, part->dragging ? 1.f : .75f);
        return 0;
    case WM_MOUSELEAVE:
        part->tracking = 0;
        if (!part->dragging) region_motion(item, window, 0, 0.f);
        return 0;
    case WM_LBUTTONDOWN:
        if (c->bold) {
            part->dragging = 1;
            SetCapture(window);
            region_motion(item, window, lp, 1.f);
        }
        return 0;
    case WM_LBUTTONUP:
        part->dragging = 0;
        if (GetCapture() == window) ReleaseCapture();
        region_motion(item, window, lp, .75f);
        return 0;
    case WM_CAPTURECHANGED:
        if (part->dragging) {
            part->dragging = 0;
            region_motion(item, window, 0, 0.f);
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, region_proc, token);
        break;
    }
    return DefSubclassProc(window, msg, wp, lp);
}

static int composed_view(const NativeHost *h);
static HBRUSH composed_under_brush(NativeHost *h, NativeItem *item, int window);
#include "win32_controls.inc"

static int font_matches(HFONT font, const wchar_t *expected) {
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return 0;
    HGDIOBJ old = SelectObject(dc, font);
    wchar_t name[LF_FACESIZE];
    int ok = old && GetTextFaceW(dc, LF_FACESIZE, name) &&
             CompareStringOrdinal(name, -1, expected, -1, TRUE) == CSTR_EQUAL;
    if (old) SelectObject(dc, old);
    DeleteDC(dc);
    return ok;
}

const wchar_t *UIWin32_TextFamily(void); /* canvas/win32.cpp */

static HFONT control_font(NativeAssets *assets, int index, const UINativeControl *c, UINT dpi) {
    /* Windows 11 ships Segoe UI Variable, the face current system apps use. */
    static const wchar_t *system_family;
    if (!system_family) {
        const wchar_t *chosen = UIWin32_TextFamily();
        system_family = chosen ? chosen : L"Segoe UI Variable Text";
        HFONT probe = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, system_family);
        if (!probe || !font_matches(probe, system_family)) system_family = L"Segoe UI";
        if (probe) DeleteObject(probe);
    }
    const wchar_t *family = c->fontFamily ? mocida_win_family(assets, index) : system_family;
    const int size = c->fontSize ? c->fontSize :
        (c->kind == UI_NATIVE_BUTTON ? UI_APPEARANCE_BUTTON_SIZE : UI_APPEARANCE_LABEL_SIZE);
    HFONT font = CreateFontW(-MulDiv(size, (int)dpi, 96), 0, 0, 0,
                             c->bold ? FW_BOLD : FW_NORMAL, c->italic != 0, c->kind == UI_NATIVE_LINK, 0, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, family);
    if (font && c->fontFamily && !font_matches(font, family)) {
        DeleteObject(font);
        return NULL; /* GDI substituted a different face. */
    }
    return font;
}

int mocida_native_check_assets(const UINativeView *view) {
    NativeAssets *assets = mocida_win_load_assets(view);
    if (!assets) return 0;
    int okay = 1;
    for (int i = 0; i < view->count; ++i) {
        const UINativeControl *c = &view->controls[i];
        if (c->kind == UI_NATIVE_VIDEO && !mocida_win_video_check(c)) {
            okay = 0;
            break;
        }
        if (!c->fontFamily || c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_SLIDER || c->kind == UI_NATIVE_PROGRESS) continue;
        HFONT font = control_font(assets, i, c, 96);
        if (!font) {
            okay = 0;
            break;
        }
        DeleteObject(font);
    }
    mocida_win_drop_assets(assets);
    return okay;
}

static int update_fonts(NativeHost *h) {
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        NativeItem *item = &h->items[i];
        if (c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_SLIDER || c->kind == UI_NATIVE_PROGRESS ||
            c->kind == UI_NATIVE_POPUP || c->kind == UI_NATIVE_SPINNER ||
            c->kind == UI_NATIVE_SCROLL || c->kind == UI_NATIVE_DIALOG ||
            c->kind == UI_NATIVE_MATERIAL_REGION || c->kind == UI_NATIVE_GESTURE ||
            c->kind == UI_NATIVE_WEBVIEW || c->kind == UI_NATIVE_MOUSE_AREA ||
            c->kind == UI_NATIVE_CANVAS) continue;
        HFONT font = control_font(h->assets, i, c, h->dpi);
        if (!font) return 0;
        SendMessageW(item->hwnd, WM_SETFONT, (WPARAM)font, FALSE);
        if (item->segments)
            for (int j = 0; j < h->info[i].itemCount; ++j)
                SendMessageW(item->segments[j], WM_SETFONT, (WPARAM)font, FALSE);
        if (item->font) DeleteObject(item->font);
        item->font = font;
        if (c->kind == UI_NATIVE_INPUT) {
            int space = styled(h) ? 0 : pixels(h, 7);
            item->fontPx = pixels(h, c->fontSize ? c->fontSize : UI_APPEARANCE_LABEL_SIZE) + pixels(h, 3);
            HDC dc = GetDC(item->hwnd);
            if (dc) {
                HGDIOBJ previous = SelectObject(dc, font);
                TEXTMETRICW metrics;
                if (previous && previous != HGDI_ERROR) {
                    if (GetTextMetricsW(dc, &metrics)) item->fontPx = metrics.tmHeight;
                    SelectObject(dc, previous);
                }
                ReleaseDC(item->hwnd, dc);
            }
            SendMessageW(item->hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(space, space));
            SetWindowPos(item->hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE |
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOREDRAW);
            /* Repaint with the next frame: a synchronous repaint renders the whole canvas again. */
            RedrawWindow(item->hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
        }
    }
    return 1;
}

/* Axis indices match the Win32 SB_HORZ/SB_VERT values. */
static int scroll_enabled(NativeItem *item, int axis) {
    return mocida_native_scroll_axes(&item->host->view->controls[item->index]) & (1 << axis);
}

static void place(NativeHost *h, int index, int scrollX, int scrollY) {
    const UINativeControl *c = &h->view->controls[index];
    h->items[index].placedBounds = (RECT){c->x, c->y, c->width, c->height};
    const int x = pixels(h, c->x), y = pixels(h, c->y);
    if (c->kind == UI_NATIVE_DIALOG) {
        POINT origin = {x, y};
        RECT r = {0, 0, pixels(h, c->width), pixels(h, c->height)};
        ClientToScreen(h->window, &origin);
        AdjustWindowRectExForDpi(&r, DIALOG_STYLE, FALSE, DIALOG_EX, h->dpi);
        SetWindowPos(h->items[index].hwnd, NULL, origin.x + r.left, origin.y + r.top,
                     r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_NOZORDER);
        return;
    }
    NativeItem *item = &h->items[index];
    const RECT device = {x - scrollX, y - scrollY, pixels(h, c->x + c->width) - x, pixels(h, c->y + c->height) - y};
    if (item->devicePlaced && EqualRect(&item->devicePlacement, &device)) return;
    item->devicePlaced = 1;
    item->devicePlacement = device;
    const UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW;
    /* Nothing reads a MouseArea's size back during layout, so its move can wait for the batch. */
    if (h->batching && c->kind == UI_NATIVE_MOUSE_AREA) {
        HWND parent = GetParent(item->hwnd);
        int k = 0;
        while (k < h->batchCount && h->batchParent[k] != parent) ++k;
        if (k == h->batchCount && k < (int)(sizeof h->batch / sizeof h->batch[0])) {
            h->batch[k] = BeginDeferWindowPos(64);
            h->batchParent[k] = parent;
            h->batchCount += h->batch[k] != NULL;
        }
        if (k < h->batchCount && h->batch[k]) {
            h->batch[k] = DeferWindowPos(h->batch[k], item->hwnd, NULL, device.left, device.top,
                                         device.right, device.bottom, flags);
            if (h->batch[k]) return;
            h->batchFailed = 1; /* the batch was freed, with the moves already in it */
        }
    }
    SetWindowPos(item->hwnd, NULL, device.left, device.top, device.right, device.bottom, flags);
}

static void begin_batch(NativeHost *h) {
    h->batching = 1;
    h->batchCount = h->batchFailed = 0;
}

/* Applies deferred MouseArea moves. Returns 0 when a batch failed and its moves were lost. */
static int end_batch(NativeHost *h) {
    int ok = !h->batchFailed;
    for (int k = 0; k < h->batchCount; ++k)
        if (!h->batch[k] || !EndDeferWindowPos(h->batch[k])) ok = 0;
    h->batching = h->batchCount = h->batchFailed = 0;
    return ok;
}

static int scroll_extent(NativeItem *item, int axis) {
    NativeHost *h = item->host;
    return pixels(h, axis == SB_HORZ ? h->view->controls[item->index].minimum
                                     : h->info[item->index].contentHeight);
}

static int scroll_page(NativeItem *item, int axis) {
    RECT client;
    GetClientRect(item->hwnd, &client);
    return axis == SB_HORZ ? client.right : client.bottom;
}

static int scroll_position(NativeItem *item, int axis, int requested, BOOL resized) {
    if (!scroll_enabled(item, axis)) return 0;
    const int page = scroll_page(item, axis);
    if (page < 1) return 0;
    const int extent = scroll_extent(item, axis);
    const int maximum = extent > page ? extent - page : 0;
    const int pos = requested < 0 ? 0 : requested > maximum ? maximum : requested;
    if (resized || pos != item->scrollPos[axis]) {
        SCROLLINFO si = { sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL,
                          0, extent > 0 ? extent - 1 : 0, (UINT)page, pos, 0 };
        SetScrollInfo(item->hwnd, axis, &si, TRUE);
    }
    return pos;
}

static BOOL scroll_to(NativeItem *item, int x, int y, BOOL resized) {
    x = scroll_position(item, SB_HORZ, x, resized);
    y = scroll_position(item, SB_VERT, y, resized);
    const BOOL moved = x != item->scrollPos[SB_HORZ] || y != item->scrollPos[SB_VERT];
    if (!resized && !moved) return FALSE;
    item->scrollPos[SB_HORZ] = x;
    item->scrollPos[SB_VERT] = y;
    item->scrollDpi = item->host->dpi;
    if (!resized) {
        for (NativeItem *child = item->firstChild; child; child = child->nextSibling)
            place(item->host, child->index, x, y);
        RedrawWindow(item->hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    return moved;
}

static int reveal(int start, int end, int page, int current) {
    if (start < current || end - start >= page) return start;
    return end > current + page ? end - page : current;
}

static void scroll_focus(NativeItem *item) {
    NativeHost *h = item->host;
    if (!h->ready || !h->info) return;
    /* Work outwards: a focused nested edit/button must be visible in every
       ancestor viewport, rather than only in its immediate parent. */
    for (int parent = h->info[item->index].parent; parent >= 0; parent = h->info[parent].parent) {
        if (h->view->controls[parent].kind != UI_NATIVE_SCROLL) break;
        NativeItem *viewport = &h->items[parent];
        const UINativeControl *c = &h->view->controls[item->index];
        const int x = reveal(pixels(h, c->x), pixels(h, c->x + c->width),
                             scroll_page(viewport, SB_HORZ), viewport->scrollPos[SB_HORZ]);
        const int y = reveal(pixels(h, c->y), pixels(h, c->y + c->height),
                             scroll_page(viewport, SB_VERT), viewport->scrollPos[SB_VERT]);
        scroll_to(viewport, x, y, FALSE);
        item = viewport;
    }
}

static void layout_segments(NativeItem *item) {
    RECT bounds;
    GetClientRect(item->hwnd, &bounds);
    const int count = item->host->info[item->index].itemCount;
    for (int j = 0; j < count; ++j) {
        const int left = MulDiv(bounds.right, j, count);
        const int right = MulDiv(bounds.right, j + 1, count);
        SetWindowPos(item->segments[j], NULL, left, 0, right - left, bounds.bottom,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
    }
}

static int resize_surface(NativeHost *h) {
    if (!h->surfaceAttached) return 1;
    RECT bounds;
    if (!GetClientRect(h->items[h->surface->index].hwnd, &bounds)) return 0;
    return h->surface->onSize(h->surface->userData, (uint32_t)bounds.right, (uint32_t)bounds.bottom);
}

static int composed_view(const NativeHost *h) {
    return h->view->count && h->view->controls[0].kind == UI_NATIVE_CANVAS &&
           h->view->controls[0].minimum == 1;
}

static int canvas_frame(const UICanvasPainter *p, void *data);
static int place_late_editors(NativeHost *h);
static int win_drive_path(const wchar_t *path);

static void drop_under(NativeHost *h) {
    if (h->under) {
        if (h->underPrevious) SelectObject(h->under, h->underPrevious);
        DeleteDC(h->under);
    }
    if (h->underBitmap) DeleteObject(h->underBitmap);
    h->under = NULL;
    h->underBitmap = NULL;
    h->underPixels = NULL;
    h->underPrevious = NULL;
    h->underW = h->underH = h->underValid = 0;
}

/* A memory DC of the composed canvas's client size. */
static HDC composed_under(NativeHost *h) {
    NativeItem *base = &h->items[0];
    RECT full;
    if (!base->canvas || !base->hwnd || !GetClientRect(base->hwnd, &full) ||
        full.right < 1 || full.bottom < 1) return NULL;
    if (!h->under || h->underW != full.right || h->underH != full.bottom) {
        drop_under(h);
        HDC screen = GetDC(base->hwnd);
        if (!screen) return NULL;
        h->under = CreateCompatibleDC(screen);
        /* Use one top-down CPU surface for all editor backgrounds. The flip
         * path already copies the requested strips from its staging texture.
         * A device bitmap here would upload those bytes and download them
         * again just to detect which editors need painting. */
        BITMAPINFO info = {0};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = full.right;
        info.bmiHeader.biHeight = -full.bottom;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        if (h->under) {
            h->underBitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &h->underPixels, NULL, 0);
            if (!h->underBitmap) {
                h->underPixels = NULL;
                h->underBitmap = CreateCompatibleBitmap(screen, full.right, full.bottom);
            }
        }
        ReleaseDC(base->hwnd, screen);
        if (!h->underBitmap) {
            drop_under(h);
            return NULL;
        }
        h->underPrevious = SelectObject(h->under, h->underBitmap);
        h->underW = full.right;
        h->underH = full.bottom;
    }
    return h->under;
}

/* The composed canvas in that DC, rendered again when `repaint` is set or the size or layout
 * changed since the last render. */
static HDC composed_snapshot(NativeHost *h, int repaint) {
    if (!composed_under(h)) return NULL;
    if (repaint || h->underValid != 1) {
        h->underValid = UIWin32Canvas_PaintScaledDC(h->items[0].canvas, h->under, h->underW, h->underH,
                                                    h->dpi, canvas_frame, &h->items[0]);
        if (!h->underValid) return NULL;
    }
    return h->under;
}

static LRESULT CALLBACK flip_surface_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                          UINT_PTR token, DWORD_PTR context) {
    (void)context;
    switch (msg) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(w, NULL); return 0;
    case WM_PRINTCLIENT: return 0;
    case WM_NCDESTROY: RemoveWindowSubclass(w, flip_surface_proc, token); break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static int host_layers(const NativeHost *h) {
    return (h->view->flags & UI_NATIVE_HOST_COMPOSITED) && (GetWindowLongPtrW(h->window, GWL_EXSTYLE) & WS_EX_LAYERED);
}

/* A window that once had a flip chain can cover UpdateLayeredWindow even after the chain is
 * released. Host-composited views therefore present in a child of the canvas that goes away
 * with its chain, which leaves the canvas itself on the DC path. */
static void drop_flip_surface(NativeHost *h) {
    if (!h->flipSurface) return;
    NativeItem *base = &h->items[0];
    UIWin32Canvas_Release(base->canvas);
    DestroyWindow(h->flipSurface);
    h->flipSurface = NULL;
    SetWindowLongPtrW(base->hwnd, GWL_STYLE, GetWindowLongPtrW(base->hwnd, GWL_STYLE) & ~WS_CLIPSIBLINGS);
    if (h->flip > 0) h->flip = 0;
    h->underValid = h->underPaced = 0;
    place_late_editors(h);
}

static HWND flip_surface(NativeHost *h, const RECT *full) {
    HWND base = h->items[0].hwnd;
    if (!(h->view->flags & UI_NATIVE_HOST_COMPOSITED)) return base;
    if (!h->flipSurface) {
        HWND w = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_DISABLED,
                                 0, 0, full->right, full->bottom, base, NULL, GetModuleHandleW(NULL), NULL);
        if (!w) return NULL;
        if (!SetWindowSubclass(w, flip_surface_proc, (UINT_PTR)8, 0)) {
            DestroyWindow(w);
            return NULL;
        }
        h->flipSurface = w;
    } else {
        RECT now;
        if (GetClientRect(h->flipSurface, &now) && (now.right != full->right || now.bottom != full->bottom))
            SetWindowPos(h->flipSurface, NULL, 0, 0, full->right, full->bottom,
                         SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
    }
    return h->flipSurface;
}

/* Draws the composed frame straight to the screen, and keeps what is behind the editors in the
 * DC (`underValid` 2: only there). -1 when this system or this view needs the other way. */
static int composed_present(NativeHost *h) {
    enum { MOST = 32 };
    NativeItem *base = &h->items[0];
    RECT reads[MOST], full;
    int count = 0;
    if (host_layers(h)) {
        drop_flip_surface(h);
        return -1;
    }
    if (h->flip < 0 || (h->view->flags & (UI_NATIVE_HIDDEN | UI_NATIVE_PROBE)) ||
        !GetClientRect(base->hwnd, &full))
        return -1;
    HWND surface = flip_surface(h, &full);
    if (!surface) return -1;
    for (int i = 1; i < h->view->count; ++i) {
        NativeItem *item = &h->items[i];
        SetRectEmpty(&item->underRect);
        if (h->view->controls[i].kind != UI_NATIVE_INPUT || !item->hwnd || !IsWindowVisible(item->hwnd)) continue;
        if (item->placeAfterFrame) {
            /* Read what is behind the place it goes to, not the one it leaves. */
            const UINativeControl *c = &h->view->controls[i];
            SetRect(&item->underRect, pixels(h, c->x), pixels(h, c->y),
                    pixels(h, c->x + c->width), pixels(h, c->y + c->height));
            MapWindowPoints(h->window, base->hwnd, (POINT *)&item->underRect, 2);
        } else {
            if (!GetWindowRect(item->hwnd, &item->underRect)) continue;
            MapWindowPoints(NULL, base->hwnd, (POINT *)&item->underRect, 2);
        }
        /* The ones that no part of the view shows wait outside of it. */
        if (!IntersectRect(&item->underRect, &item->underRect, &full)) continue;
        if (count < MOST) reads[count++] = item->underRect;
        else SetRectEmpty(&item->underRect); /* it has the whole frame drawn when it asks */
    }
    HDC under = count ? composed_under(h) : NULL;
    if (count && !under) return 0;
    if (!h->flip) {
        /* What GDI draws in the children shows above the swap chain only when the canvas leaves
         * them out. */
        SetWindowLongPtrW(base->hwnd, GWL_STYLE, GetWindowLongPtrW(base->hwnd, GWL_STYLE) | WS_CLIPSIBLINGS);
    }
    const int moving = h->view->controls[0].value == 1 && h->underValid == 2;
    const int ok = UIWin32Canvas_PresentPaced(base->canvas, surface, h->dpi, canvas_frame, base,
                                             reads, count, under, moving);
    h->underPaced = ok > 0 && count && moving;
    if (ok < 0) {
        drop_flip_surface(h);
        SetWindowLongPtrW(base->hwnd, GWL_STYLE, GetWindowLongPtrW(base->hwnd, GWL_STYLE) & ~WS_CLIPSIBLINGS);
    }
    if (ok) h->flip = ok;
    h->underValid = ok > 0 && count ? 2 : 0;
    return ok;
}

/* FNV-1a over the composed frame behind `child`; 0 when it cannot be read. */
static uint64_t composed_under_hash(NativeHost *h, HWND child) {
    RECT box;
    POINT at = {0, 0};
    if (!h->under || !GetClientRect(child, &box) || box.right < 1 || box.bottom < 1) return 0;
    MapWindowPoints(child, h->items[0].hwnd, &at, 1);
    if (h->underPixels && at.x >= 0 && at.y >= 0 &&
        at.x <= h->underW - box.right && at.y <= h->underH - box.bottom) {
        GdiFlush();
        uint64_t hash = 1469598103934665603ull;
        const uint32_t *bits = (const uint32_t *)h->underPixels;
        for (int y = 0; y < box.bottom; ++y) {
            const uint32_t *row = bits + (size_t)(at.y + y) * h->underW + at.x;
            for (int x = 0; x < box.right; ++x) {
                hash ^= row[x];
                hash *= 1099511628211ull;
            }
        }
        return hash | 1;
    }
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = box.right;
    info.bmiHeader.biHeight = -box.bottom;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(h->under, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    HDC mem = dib ? CreateCompatibleDC(h->under) : NULL;
    uint64_t hash = 0;
    if (mem && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        if (old && old != HGDI_ERROR && BitBlt(mem, 0, 0, box.right, box.bottom, h->under, at.x, at.y, SRCCOPY)) {
            GdiFlush();
            hash = 1469598103934665603ull;
            const uint32_t *px = (const uint32_t *)bits;
            for (int64_t i = 0, n = (int64_t)box.right * box.bottom; i < n; ++i) {
                hash ^= px[i];
                hash *= 1099511628211ull;
            }
            hash |= 1;
        }
        if (old && old != HGDI_ERROR) SelectObject(mem, old);
    }
    if (mem) DeleteDC(mem);
    if (dib) DeleteObject(dib);
    return hash;
}

/* Moves the editors that waited for a frame. The caller repaints them. */
static int place_late_editors(NativeHost *h) {
    int moved = 0;
    for (int i = 1; i < h->view->count; ++i) {
        if (!h->items[i].placeAfterFrame) continue;
        place(h, i, 0, 0);
        moved = 1;
    }
    return moved;
}

/* Where the window of an editor goes, in device pixels of the host window. Returns 0 when that is
 * outside of it: nothing shows the editor. */
static int editor_place(NativeHost *h, int index, RECT *box) {
    const UINativeControl *c = &h->view->controls[index];
    RECT all, seen;
    SetRect(box, pixels(h, c->x), pixels(h, c->y), pixels(h, c->x + c->width), pixels(h, c->y + c->height));
    return GetClientRect(h->window, &all) && IntersectRect(&seen, &all, box);
}

/* Whether `box` covers the place of an editor that is about to leave the view. */
static int over_leaving_editor(NativeHost *h, const RECT *box) {
    for (int i = 1; i < h->view->count; ++i) {
        const NativeItem *item = &h->items[i];
        RECT next, old, both;
        if (!item->placeAfterFrame || !item->hwnd || !item->devicePlaced || editor_place(h, i, &next)) continue;
        SetRect(&old, item->devicePlacement.left, item->devicePlacement.top,
                item->devicePlacement.left + item->devicePlacement.right,
                item->devicePlacement.top + item->devicePlacement.bottom);
        if (IntersectRect(&both, &old, box)) return 1;
    }
    return 0;
}

/* Moves the editors that waited for a frame, all at once: those that come into view (`in`) or those
 * that leave it. The ones that come have their finished picture waiting in that place: the canvas
 * shows above it until the window is there, so at no moment does the window show what was left
 * there before (white, or another field's text). */
static void move_editors(NativeHost *h, int in) {
    const UINT quiet = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW | SWP_NOCOPYBITS;
    HDC to = NULL, mem = NULL;
    HDWP batch = NULL;
    RECT left[32];
    int leaving = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 1; i < h->view->count; ++i) {
            NativeItem *item = &h->items[i];
            RECT box;
            if (!item->placeAfterFrame || !item->hwnd || editor_place(h, i, &box) != in) continue;
            const int w = box.right - box.left, high = box.bottom - box.top;
            if (pass == 1) {
                const UINativeControl *c = &h->view->controls[i];
                if (!batch) batch = BeginDeferWindowPos(32);
                if (batch) batch = DeferWindowPos(batch, item->hwnd, NULL, box.left, box.top, w, high, quiet);
                if (!batch) SetWindowPos(item->hwnd, NULL, box.left, box.top, w, high, quiet);
                if (!in && item->devicePlaced && leaving < 32) {
                    SetRect(&left[leaving++], item->devicePlacement.left, item->devicePlacement.top,
                            item->devicePlacement.left + item->devicePlacement.right,
                            item->devicePlacement.top + item->devicePlacement.bottom);
                }
                item->placedBounds = (RECT){c->x, c->y, c->width, c->height};
                item->devicePlacement = (RECT){box.left, box.top, w, high};
                item->devicePlaced = 1;
                continue;
            }
            if (!in) continue;
            /* Its frame composed without its text, which the one still on the screen shows. */
            if (!to) {
                if (!composed_snapshot(h, 1)) return;
                to = GetDCEx(h->window, NULL, DCX_CACHE);
                mem = to ? CreateCompatibleDC(to) : NULL;
                if (!mem) break;
            }
            SetWindowPos(item->hwnd, NULL, 0, 0, w, high, quiet | SWP_NOMOVE);
            HBITMAP picture = CreateCompatibleBitmap(to, w, high);
            if (!picture) continue;
            HGDIOBJ old = SelectObject(mem, picture);
            SendMessageW(item->hwnd, WM_PRINT, (WPARAM)mem, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND);
            BitBlt(to, box.left, box.top, w, high, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(picture);
        }
        if (pass == 0 && to) GdiFlush();
    }
    if (batch) EndDeferWindowPos(batch);
    /* What GDI drew for an editor stays on the window after it leaves and shows through a
     * translucent surface, such as an acrylic sidebar: transparent black clears it. */
    if (leaving) {
        HDC dc = GetDCEx(h->window, NULL, DCX_CACHE);
        for (int i = 0; dc && i < leaving; ++i)
            PatBlt(dc, left[i].left, left[i].top, left[i].right - left[i].left, left[i].bottom - left[i].top, BLACKNESS);
        if (dc) ReleaseDC(h->window, dc);
    }
    if (mem) DeleteDC(mem);
    if (to) ReleaseDC(h->window, to);
    for (int i = 1; i < h->view->count; ++i) {
        NativeItem *item = &h->items[i];
        RECT box;
        if (!item->placeAfterFrame || !item->hwnd || editor_place(h, i, &box) != in) continue;
        item->placeAfterFrame = 0;
        if (in) {
            RedrawWindow(item->hwnd, NULL, NULL, RDW_VALIDATE | RDW_NOERASE | RDW_NOFRAME);
            /* Where another editor is leaving, what it left behind is still on the screen:
             * `refresh_composed_editors` then paints this one again. */
            item->underHash = over_leaving_editor(h, &box) ? 0 : composed_under_hash(h, item->hwnd);
        }
    }
}

/* A view that never rests (a mascot, a wave) posts its next frame before this one ends, and
 * WM_PAINT only comes when nothing else waits: without this, a control stays unpainted. */
static void paint_waiting(HWND w) {
    if (w && IsWindowVisible(w) && GetUpdateRect(w, NULL, FALSE)) UpdateWindow(w);
}

/* After a composed frame, move the editors that waited for it and repaint the ones whose
 * background pixels changed: they crop the frame and are clipped out of it, so nothing else
 * redraws them. Now, not with a later WM_PAINT: while a view scrolls, its frames come first and
 * the editor would show what another window left in that place (another field's text, or white). */
static void refresh_composed_editors(NativeHost *h) {
    place_late_editors(h);
    for (int i = 1; i < h->view->count; ++i) {
        const int kind = h->view->controls[i].kind;
        if (kind != UI_NATIVE_INPUT && kind != UI_NATIVE_BUTTON) continue;
        NativeItem *item = &h->items[i];
        if (kind == UI_NATIVE_BUTTON) {
            paint_waiting(item->hwnd);
            continue;
        }
        if (!item->hwnd || !IsWindowVisible(item->hwnd) || (h->underValid == 2 && IsRectEmpty(&item->underRect))) {
            item->underHash = 0;
            item->placeAfterFrame = 0;
            continue;
        }
        if (h->view->controls[i].minimum && !item->placeAfterFrame && !item->stale) continue; /* its own text is under it */
        const int moved = item->placeAfterFrame;
        item->placeAfterFrame = 0;
        const uint64_t hash = composed_under_hash(h, item->hwnd);
        /* One that is out of the view now keeps the mark until it is back. */
        if (!moved && !item->stale && (!hash || hash == item->underHash)) {
            paint_waiting(item->hwnd);
            continue;
        }
        item->underHash = hash;
        item->stale = 0;
        RedrawWindow(item->hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_UPDATENOW);
    }
}

/* A borderless editor on a composed view shows the canvas pixels behind it,
 * so the authored field surface stays the only visible box. */
static HBRUSH composed_under_brush(NativeHost *h, NativeItem *item, int window) {
    NativeItem *base = &h->items[0];
    RECT full, box;
    POINT at = {0, 0};
    if (!base->canvas || !base->hwnd || !GetClientRect(base->hwnd, &full)) return NULL;
    if (item->placeAfterFrame) {
        /* It is being painted for the place it goes to. */
        const UINativeControl *c = &h->view->controls[item->index];
        RECT outer;
        POINT inner = {0, 0};
        if (!GetWindowRect(item->hwnd, &outer) || !ClientToScreen(item->hwnd, &inner) ||
            !GetClientRect(item->hwnd, &box)) return NULL;
        at.x = pixels(h, c->x);
        at.y = pixels(h, c->y);
        if (window) {
            SetRect(&box, 0, 0, outer.right - outer.left, outer.bottom - outer.top);
        } else {
            at.x += inner.x - outer.left;
            at.y += inner.y - outer.top;
        }
        MapWindowPoints(h->window, base->hwnd, &at, 1);
    } else if (window) {
        if (!GetWindowRect(item->hwnd, &box)) return NULL;
        at.x = box.left;
        at.y = box.top;
        ScreenToClient(base->hwnd, &at);
        OffsetRect(&box, -box.left, -box.top);
    } else {
        if (!GetClientRect(item->hwnd, &box)) return NULL;
        MapWindowPoints(item->hwnd, base->hwnd, &at, 1);
    }
    if (full.right < 1 || full.bottom < 1 || box.right < 1 || box.bottom < 1) return NULL;
    const RECT kept = item->underRect;
    const int here = h->underValid == 2 && h->under && at.x >= kept.left && at.y >= kept.top &&
                     at.x + box.right <= kept.right && at.y + box.bottom <= kept.bottom;
    HDC whole = here ? h->under : composed_snapshot(h, 0);
    if (!whole) return NULL;
    HDC part = CreateCompatibleDC(whole);
    HBITMAP crop = part ? CreateCompatibleBitmap(whole, box.right, box.bottom) : NULL;
    HBRUSH brush = NULL;
    if (crop) {
        HGDIOBJ oldPart = SelectObject(part, crop);
        BitBlt(part, 0, 0, box.right, box.bottom, whole, at.x, at.y, SRCCOPY);
        SelectObject(part, oldPart);
        brush = CreatePatternBrush(crop);
        DeleteObject(crop);
    }
    if (part) DeleteDC(part);
    if (brush) {
        if (item->brush) DeleteObject(item->brush);
        item->brush = brush;
        item->brushRevision = 0;
    }
    /* Without the frame, what was there a moment ago is closer than the system's window color. */
    return brush ? brush : item->brush;
}

/* Present composed frames through the paint DC when native children overlap.
 * Unlike an HWND swap chain, it respects the sibling clipping region. */
static int has_native_overlays(const NativeHost *h) {
    if (!composed_view(h)) return 0;
    for (int i = 1; i < h->view->count; ++i) {
        int kind = h->view->controls[i].kind;
        if (kind == UI_NATIVE_BUTTON || kind == UI_NATIVE_INPUT || kind == UI_NATIVE_VIDEO) return 1;
    }
    return 0;
}

/* Content zoom: past the design size, the content DPI grows with the client area
 * (the smaller of the two axes), up to the configured maximum. */
static void apply_zoom(NativeHost *h) {
    if (!h->options.maxZoom || !h->monitorDpi || h->view->width <= 0 || h->view->height <= 0) return;
    RECT bounds;
    if (!GetClientRect(h->window, &bounds) || bounds.right <= 0 || bounds.bottom <= 0) return;
    const double designW = MulDiv(h->view->width, (int)h->monitorDpi, 96);
    const double designH = MulDiv(h->view->height, (int)h->monitorDpi, 96);
    double zoom = min(bounds.right / designW, bounds.bottom / designH);
    zoom = max(1.0, min(zoom, h->options.maxZoom / 100.0));
    const UINT dpi = (UINT)(h->monitorDpi * zoom + 0.5);
    if (dpi == h->dpi) return;
    h->dpi = dpi;
    if (h->ready && !update_fonts(h)) h->failed = 1;
}

static void layout(NativeHost *h) {
    RECT bounds;
    GetClientRect(h->window, &bounds);
    /* A minimized window keeps a sliver of a client area: a layout for it would send the editors
     * across the window, where what they draw stays after it is restored. */
    if (IsIconic(h->window) || bounds.right <= 0 || bounds.bottom <= 0) return;
    apply_zoom(h);
    contentDpi = h->dpi;
    h->underValid = 0;
    if (h->view->onLayout)
        h->view->onLayout(h->view->userData, MulDiv(bounds.right, 96, h->dpi),
                          MulDiv(bounds.bottom, 96, h->dpi));
    begin_batch(h);
    for (int i = 0; i < h->view->count; ++i) {
        NativeItem *item = &h->items[i];
        const int parent = h->info ? h->info[i].parent : -1;
        const NativeItem *viewport = parent >= 0 ? &h->items[parent] : NULL;
        place(h, i, viewport ? viewport->scrollPos[SB_HORZ] : 0,
                    viewport ? viewport->scrollPos[SB_VERT] : 0);
        if (item->segments) layout_segments(item);
        if (h->view->controls[i].kind == UI_NATIVE_SCROLL) {
            int x = item->scrollPos[SB_HORZ], y = item->scrollPos[SB_VERT];
            if (item->scrollDpi && item->scrollDpi != h->dpi) {
                x = MulDiv(x, (int)h->dpi, (int)item->scrollDpi);
                y = MulDiv(y, (int)h->dpi, (int)item->scrollDpi);
            }
            scroll_to(item, x, y, TRUE);
        }
    }
    if (!end_batch(h)) {
        for (int i = 0; i < h->view->count; ++i) {
            if (h->view->controls[i].kind != UI_NATIVE_MOUSE_AREA) continue;
            const int parent = h->info ? h->info[i].parent : -1;
            const NativeItem *viewport = parent >= 0 ? &h->items[parent] : NULL;
            h->items[i].devicePlaced = 0;
            place(h, i, viewport ? viewport->scrollPos[SB_HORZ] : 0,
                        viewport ? viewport->scrollPos[SB_VERT] : 0);
        }
    }
    if (!resize_surface(h)) h->failed = 1;
    RedrawWindow(h->window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

/* BUTTON interprets & as a mnemonic prefix. Only these controls need
 * escaping: STATIC has SS_NOPREFIX and EDIT always uses literal text. */
static wchar_t *button_label(const char *s) {
    if (!strchr(s, '&')) return utf16(s);
    size_t n = strlen(s);
    if (n > (SIZE_MAX - 1) / 2) return NULL;
    char *escaped = (char *)malloc(n * 2 + 1);
    if (!escaped) return NULL;
    char *out = escaped;
    while (*s) {
        if (*s == '&') *out++ = '&';
        *out++ = *s++;
    }
    *out = 0;
    wchar_t *label = utf16(escaped);
    free(escaped);
    return label;
}

static int sync_text(NativeItem *item, const char *text, int kind) {
    const char *s = text ? text : "";
    if (item->lastText && strcmp(item->lastText, s) == 0) return 1;
    char *copy = (char *)malloc(strlen(s) + 1);
    if (!copy) return 0;
    memcpy(copy, s, strlen(s) + 1);
    wchar_t *label = NULL;
    const int isButton = kind == UI_NATIVE_BUTTON || kind == UI_NATIVE_TOGGLE ||
                         kind == UI_NATIVE_CHECKBOX || kind == UI_NATIVE_RADIO || kind == UI_NATIVE_LINK;
    if (isButton) {
        label = utf16(s);
        if (!label) { free(copy); return 0; }
    }
    /* Sending WM_SETTEXT on every edit would reset caret, IME and undo. */
    char *current = kind == UI_NATIVE_INPUT || kind == UI_NATIVE_TEXTAREA
        ? edit_model_text(item->hwnd, kind) : NULL;
    if (!current || strcmp(current, s) != 0) {
        wchar_t *w = isButton
            ? button_label(s) : kind == UI_NATIVE_TEXTAREA ? textarea_utf16(s) : utf16(s);
        int ok = w && SetWindowTextW(item->hwnd, w);
        free(w);
        if (!ok) {
            free(label);
            free(copy);
            free(current);
            return 0;
        }
    }
    free(current);
    free(item->lastText);
    item->lastText = copy;
    free(item->label);
    item->label = label;
    return 1;
}

static int sync_segments(NativeItem *item, int selected) {
    const int count = item->host->info[item->index].itemCount;
    if (selected < 0 || selected >= count) return 0;
    for (int j = 0; j < count; ++j) {
        HWND button = item->segments[j];
        const LONG_PTR style = GetWindowLongPtrW(button, GWL_STYLE);
        const LONG_PTR tab = j == selected ? WS_TABSTOP : 0;
        if ((style & WS_TABSTOP) != tab)
            SetWindowLongPtrW(button, GWL_STYLE, (style & ~((LONG_PTR)WS_TABSTOP)) | tab);
        const WPARAM checked = j == selected ? BST_CHECKED : BST_UNCHECKED;
        if ((WPARAM)SendMessageW(button, BM_GETCHECK, 0, 0) != checked)
            SendMessageW(button, BM_SETCHECK, checked, 0);
    }
    return 1;
}

static int sync_tab_items(HWND tabs, const UINativeContainerInfo *info) {
    int current = (int)SendMessageW(tabs, TCM_GETITEMCOUNT, 0, 0);
    while (current > info->itemCount)
        if (!SendMessageW(tabs, TCM_DELETEITEM, (WPARAM)--current, 0)) return 0;
    for (int i = 0; i < info->itemCount; ++i) {
        wchar_t label[257]; /* validated UTF-8 limit is at most 256 bytes */
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, info->items[i], -1, label, 257))
            return 0;
        TCITEMW item = { .mask = TCIF_TEXT, .pszText = label };
        BOOL ok;
        if (i < current) {
            wchar_t old[257];
            TCITEMW existing = { .mask = TCIF_TEXT, .pszText = old, .cchTextMax = 257 };
            ok = SendMessageW(tabs, TCM_GETITEMW, (WPARAM)i, (LPARAM)&existing) &&
                 (!wcscmp(old, label) || SendMessageW(tabs, TCM_SETITEMW, (WPARAM)i, (LPARAM)&item));
        } else {
            ok = SendMessageW(tabs, TCM_INSERTITEMW, (WPARAM)i, (LPARAM)&item) == i;
        }
        if (!ok) return 0;
    }
    return 1;
}

static void sync_modal(NativeHost *h) {
    if (h->dialogIndex < 0 || !h->ready) return;
    HWND dialog = h->items[h->dialogIndex].hwnd;
    const int active = h->view->controls[h->dialogIndex].value != 0;
    if (active && !h->dialogActive) {
        h->modalFocus = GetFocus();
        h->dialogActive = 1;
        for (int i = 0; i < h->view->count; ++i) {
            NativeItem *item = &h->items[i];
            if (!item->gesture || !item->gesture->pressed) continue;
            KillTimer(item->hwnd, 2);
            mocida_gesture_cancel(item->gesture);
            if (GetCapture() == item->hwnd) ReleaseCapture();
        }
        EnableWindow(h->window, FALSE);
    } else if (!active && h->dialogActive) {
        ShowWindow(dialog, SW_HIDE);
        h->dialogActive = 0;
        EnableWindow(h->window, TRUE);
        if (IsWindowVisible(h->window)) {
            SetActiveWindow(h->window);
            if (IsChild(h->window, h->modalFocus)) SetFocus(h->modalFocus);
        }
        h->modalFocus = NULL;
    }
    if (active && IsWindowVisible(h->window) && !IsWindowVisible(dialog)) {
        ShowWindow(dialog, SW_SHOW);
        HWND focus = GetNextDlgTabItem(dialog, NULL, FALSE);
        if (focus) SetFocus(focus);
    }
}

/* The maximize caption glyph (U+E922 in Segoe Fluent Icons / MDL2 Assets)
 * turns into the restore glyph (U+E923) while the window is maximized. */
static const char *caption_text(HWND control, const char *text) {
    if (text && !strcmp(text, "\xEE\xA4\xA2") && IsZoomed(GetAncestor(control, GA_ROOT)))
        return "\xEE\xA4\xA3";
    return text;
}

/* Composed views paint their own caption glyphs and need the window state. */
static int window_maximized;
int UINative_Win32Maximized(void) { return window_maximized; }

/* Starts or stops the frames of a composed canvas that moves by itself. */
static void pace_canvas(NativeItem *item) {
    if (!composed_view(item->host)) return;
    HWND w = item->hwnd;
    /* 1 animates the whole frame. 2 only advances moving pictures: the view says at which refresh
     * one of them changes, so each step stays as long as its file says. */
    const int moving = item->host->view->controls[item->index].value;
    const int pace = 16;
    if (moving && request_frame(w)) {
        if (item->frameTimer > 0) KillTimer(w, 1);
        item->frameTimer = PACED;
    } else if (moving && item->frameTimer != pace && SetTimer(w, 1, pace, NULL)) item->frameTimer = pace;
    if (!moving && item->frameTimer) {
        KillTimer(w, 1);
        item->frameTimer = 0;
    }
}

/* Asks for a paint, unless a composed frame came out the same as the one in view. Gives whether
 * it asked. */
static int repaint_canvas(NativeItem *item) {
    const int frame = composed_view(item->host) ? item->host->view->controls[item->index].fontSize : 0;
    const int settle = frame && item->host->underPaced && item->host->view->controls[0].value != 1;
    if (frame && frame == item->canvasSeen && !settle) {
        pace_canvas(item);
        return 0;
    }
    item->canvasSeen = frame;
    InvalidateRect(item->hwnd, NULL, FALSE);
    return 1;
}

static void sync_controls(NativeHost *h) {
    h->syncing = 1;
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        NativeItem *item = &h->items[i];
        HWND w = item->hwnd;
        if (c->kind == UI_NATIVE_POPUP) {
            if (!c->value && IsChild(w, GetFocus())) SetFocus(h->window);
            ShowWindow(w, c->value ? SW_SHOWNA : SW_HIDE);
            continue;
        }
        if (c->kind == UI_NATIVE_SPINNER) continue;
        if (c->kind == UI_NATIVE_CANVAS) {
            repaint_canvas(item);
            continue;
        }
        if (c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_SCROLL || c->kind == UI_NATIVE_SURFACE || c->kind == UI_NATIVE_DIALOG ||
            c->kind == UI_NATIVE_RECTANGLE || c->kind == UI_NATIVE_MOUSE_AREA ||
            c->kind == UI_NATIVE_MATERIAL_REGION || c->kind == UI_NATIVE_GESTURE ||
            c->kind == UI_NATIVE_WEBVIEW) continue;
        if (mocida_native_is_segmented(c->kind)) {
            if (!sync_segments(item, c->value)) {
                h->failed = 1;
                break;
            }
            continue;
        }
        if (mocida_native_is_tabs(c->kind)) {
            if (c->value < 0 || c->value >= h->info[i].itemCount ||
                (c->kind == UI_NATIVE_TABS_DYNAMIC &&
                 (!mocida_native_valid_tabs(c, &h->info[i]) || !sync_tab_items(w, &h->info[i])))) {
                h->failed = 1;
                break;
            }
            if ((int)SendMessageW(w, TCM_GETCURSEL, 0, 0) != c->value)
                SendMessageW(w, TCM_SETCURSEL, (WPARAM)c->value, 0);
            continue;
        }
        if (c->kind == UI_NATIVE_VIDEO) {
            // A composed player swaps its clip when the path signal changes.
            const char *path = c->assetPath ? c->assetPath : "";
            if (!item->lastText || strcmp(item->lastText, path) != 0) {
                char *copy = (char *)malloc(strlen(path) + 1);
                if (!copy) {
                    h->failed = 1;
                    break;
                }
                memcpy(copy, path, strlen(path) + 1);
                if (item->lastText && !mocida_win_video_reload(w, c, IsWindowVisible(w))) {
                    free(copy);
                    continue;
                }
                free(item->lastText);
                item->lastText = copy;
            }
            continue;
        }
        if (c->kind == UI_NATIVE_PROGRESS) {
            if ((int)SendMessageW(w, PBM_GETPOS, 0, 0) != c->value) {
                SendMessageW(w, PBM_SETPOS, (WPARAM)(INT_PTR)c->value, 0);
                InvalidateRect(w, NULL, FALSE);
            }
            continue;
        }
        const char *text = c->kind == UI_NATIVE_FILE_DROP && (!c->text || !*c->text)
            ? "Drop files here" : c->text;
        if (c->kind == UI_NATIVE_BUTTON) text = caption_text(w, text);
        if (c->kind == UI_NATIVE_BUTTON && !!IsWindowEnabled(w) == !!c->value)
            EnableWindow(w, !c->value);
        if (!sync_text(item, text, c->kind)) {
            h->failed = 1;
            break;
        }
        if (c->kind == UI_NATIVE_RADIO) {
            const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
            const LONG_PTR tab = c->value && !(c->maximum & UI_NATIVE_RADIO_DISABLED) ? WS_TABSTOP : 0;
            if ((style & WS_TABSTOP) != tab)
                SetWindowLongPtrW(w, GWL_STYLE, (style & ~((LONG_PTR)WS_TABSTOP)) | tab);
            const WPARAM value = c->value ? BST_CHECKED : BST_UNCHECKED;
            if ((WPARAM)SendMessageW(w, BM_GETCHECK, 0, 0) != value)
                SendMessageW(w, BM_SETCHECK, value, 0);
        } else if (c->kind == UI_NATIVE_TOGGLE || c->kind == UI_NATIVE_CHECKBOX) {
            WPARAM value = c->value ? BST_CHECKED : BST_UNCHECKED;
            if ((WPARAM)SendMessageW(w, BM_GETCHECK, 0, 0) != value)
                SendMessageW(w, BM_SETCHECK, value, 0);
        } else if (c->kind == UI_NATIVE_SLIDER &&
                   (int)SendMessageW(w, TBM_GETPOS, 0, 0) != c->value) {
            SendMessageW(w, TBM_SETPOS, TRUE, c->value);
        }
    }
    if (!h->failed) sync_modal(h);
    h->syncing = 0;
}

static int moving_frame_changed(const NativeHost *h) {
    if (!h->hasMouseCoordinates) return 0;
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        if (!(h->view->controls[0].kind == UI_NATIVE_CANVAS && h->view->controls[0].minimum == 1) &&
            c->kind != UI_NATIVE_MATERIAL_REGION &&
            (c->kind != UI_NATIVE_MOUSE_AREA || c->value != UI_NATIVE_MOUSE_COORDINATES)) continue;
        const RECT *placed = &h->items[i].placedBounds;
        if (c->x != placed->left || c->y != placed->top ||
            c->width != placed->right || c->height != placed->bottom) return 1;
    }
    return 0;
}

/* Moves only the composed targets whose frame changed. */
static void place_composed_now(NativeHost *h, int areas) {
    if (IsIconic(h->window)) return; /* the layout on restore places them */
    const int batch = !h->batching;
    if (batch) begin_batch(h);
    for (int i = 1; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        const RECT *placed = &h->items[i].placedBounds;
        if (!areas && c->kind == UI_NATIVE_MOUSE_AREA) continue;
        if (c->x == placed->left && c->y == placed->top &&
            c->width == placed->right && c->height == placed->bottom) {
            h->items[i].placeAfterFrame = 0;
            continue;
        }
        if (c->kind == UI_NATIVE_INPUT && h->flip > 0 && !IsIconic(h->window) && IsWindowVisible(h->items[0].hwnd)) {
            /* Its window and the frame around it change together, in `refresh_composed_editors`. */
            h->items[i].placeAfterFrame = 1;
            InvalidateRect(h->items[0].hwnd, NULL, FALSE);
            continue;
        }
        place(h, i, 0, 0);
        // place uses SWP_NOREDRAW. Real children are excluded from the canvas
        // and must invalidate their own client and non-client areas on scroll.
        if (c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_BUTTON)
            RedrawWindow(h->items[i].hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
    }
    if (areas) {
        h->placeLate = 0;
        h->placeTime = GetTickCount64();
    }
    if (!batch || end_batch(h)) return;
    for (int i = 1; i < h->view->count; ++i) {
        if (h->view->controls[i].kind != UI_NATIVE_MOUSE_AREA) continue;
        h->items[i].devicePlaced = 0;
        place(h, i, 0, 0);
    }
}

/* Moving dozens of windows costs more than a whole frame. MouseAreas show nothing, so while the
 * content moves they stay behind: some frames in a row that leave them where they are (a scroll
 * that slows down moves in every other one), or the pointer (`steer_pointer`), put them in place. */
static void place_composed(NativeHost *h) {
    int moved = 0;
    for (int i = 1; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        if (c->kind != UI_NATIVE_MOUSE_AREA) continue;
        const RECT want = {c->x, c->y, c->width, c->height};
        if (EqualRect(&h->items[i].wantedBounds, &want)) continue;
        h->items[i].wantedBounds = want;
        moved = 1;
    }
    h->placeStill = moved ? 0 : h->placeStill + 1;
    const int wait = (moved || h->placeLate && h->placeStill < 12) && h->view->controls[0].value == 1 && h->items[0].frameTimer == PACED && !GetCapture();
    if (wait) h->placeLate = 1;
    place_composed_now(h, !wait);
}

/* A pointer message for MouseAreas that are not in place yet. Puts them there and gives the
 * message to the one now under the pointer; 0 when it can be dropped, as a move among many. */
static int steer_pointer(NativeHost *h, MSG *msg) {
    if (msg->message == WM_MOUSEMOVE && GetTickCount64() - h->placeTime < 60) return 0;
    POINT at = {GET_X_LPARAM(msg->lParam), GET_Y_LPARAM(msg->lParam)};
    ClientToScreen(msg->hwnd, &at);
    place_composed_now(h, 1);
    HWND under = GetCapture() ? NULL : WindowFromPoint(at);
    if (under && (under == h->window || IsChild(h->window, under))) msg->hwnd = under;
    ScreenToClient(msg->hwnd, &at);
    msg->lParam = MAKELPARAM(at.x, at.y);
    return 1;
}

static void sync_composed_pointer(NativeHost *h) {
    place_composed(h);
    HWND canvas = h->items[0].hwnd;
    // Present now. A sustained stream of input otherwise starves WM_PAINT.
    if (repaint_canvas(&h->items[0]) && IsWindowVisible(canvas)) UpdateWindow(canvas);
}

static void dispatch_event(NativeHost *h, HWND w, int code, const char *pointer) {
    if (!h->ready || h->syncing || h->done || h->failed || !w) return;
    int index = GetDlgCtrlID(w) - FIRST_ID;
    if (index < 0 || index >= h->view->count || h->items[index].hwnd != w) return;
    UINativeControl *c = &h->view->controls[index];
    if (mocida_native_hidden_popup(h->view, h->info, index)) return;
    if (h->dialogIndex >= 0 && (h->info[index].parent == h->dialogIndex) != h->dialogActive) return;
    int value = 1;
    char *text = NULL;
    if (c->kind == UI_NATIVE_RADIO && code == BN_CLICKED) {
        if (!mocida_native_select_radio(h->view, index)) return;
    } else if ((c->kind == UI_NATIVE_TOGGLE || c->kind == UI_NATIVE_CHECKBOX) && code == BN_CLICKED) {
        value = SendMessageW(w, BM_GETCHECK, 0, 0) == BST_CHECKED;
        c->value = value;
    } else if (c->kind == UI_NATIVE_SLIDER && code == -1) {
        value = (int)SendMessageW(w, TBM_GETPOS, 0, 0);
        /* Finish the themed track before a GPU present can block input. */
        if (styled(h) && IsWindowVisible(w))
            RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_NOERASE | RDW_UPDATENOW);
        if (value == c->value) return;
        c->value = value;
    } else if (mocida_native_is_tabs(c->kind) && code == TCN_SELCHANGE) {
        value = (int)SendMessageW(w, TCM_GETCURSEL, 0, 0);
        if (value < 0 || value >= h->info[index].itemCount || value == c->value) return;
        c->value = value;
    } else if ((c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) && code == INPUT_ACTION) {
        if (!c->maximum) return;
        value = 1;
    } else if ((c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) && code == EN_CHANGE) {
        text = edit_model_text(w, c->kind);
        if (!text) {
            h->failed = 1;
            return;
        }
        value = 0;
    } else if (c->kind == UI_NATIVE_MOUSE_AREA) {
        if (code < UI_NATIVE_MOUSE_CLICK || code > UI_NATIVE_MOUSE_DRAG_END) return;
        value = code;
    } else if (c->kind == UI_NATIVE_LINK && code == BN_CLICKED) {
        if (c->assetPath && !(h->view->flags & (UI_NATIVE_PROBE | UI_NATIVE_HIDDEN))) {
            wchar_t *url = utf16(c->assetPath);
            if (url) ShellExecuteW(h->window, L"open", url, NULL, NULL, SW_SHOWNORMAL);
            free(url);
        }
    } else if (c->kind != UI_NATIVE_BUTTON || c->value || code != BN_CLICKED) {
        return;
    }
    h->syncing = 1;
    if (h->view->onEvent && h->view->onEvent(h->view->userData, index, value, pointer ? pointer : text)) h->done = 1;
    h->syncing = 0;
    if (!h->done && h->view->onEvent) {
        if (composed_view(h) && c->kind == UI_NATIVE_MOUSE_AREA) {
            sync_composed_pointer(h);
            return;
        }
        sync_controls(h);
        if (!h->failed && moving_frame_changed(h)) layout(h);
        else if (!h->failed && !resize_surface(h)) h->failed = 1;
    }
    free(text);
}

static void dispatch(NativeHost *h, HWND w, int code) {
    dispatch_event(h, w, code, NULL);
}

static void select_segment(NativeItem *item, int value, int keyboard) {
    NativeHost *h = item->host;
    if (!h->ready || h->syncing || h->done || h->failed || h->dialogActive ||
        value < 0 || value >= h->info[item->index].itemCount) return;
    UINativeControl *control = &h->view->controls[item->index];
    if (value != control->value) {
        control->value = value;
        h->syncing = 1;
        if (h->view->onEvent && h->view->onEvent(h->view->userData, item->index, value, NULL))
            h->done = 1;
        h->syncing = 0;
        if (!h->done) {
            sync_controls(h);
            if (!h->failed && !resize_surface(h)) h->failed = 1;
        }
    }
    if (keyboard && !h->done && !h->failed) SetFocus(item->segments[control->value]);
}

static LRESULT CALLBACK segment_button_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                            UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    if (msg == WM_GETDLGCODE)
        return DefSubclassProc(w, msg, wp, lp) | DLGC_WANTARROWS;
    if (msg == WM_KEYDOWN) {
        const int count = item->host->info[item->index].itemCount;
        const int current = GetDlgCtrlID(w) - FIRST_SEGMENT_ID;
        int value;
        switch (wp) {
        case VK_LEFT:
        case VK_UP: value = (current + count - 1) % count; break;
        case VK_RIGHT:
        case VK_DOWN: value = (current + 1) % count; break;
        case VK_HOME: value = 0; break;
        case VK_END: value = count - 1; break;
        default: return DefSubclassProc(w, msg, wp, lp);
        }
        select_segment(item, value, 1);
        return 0;
    }
    if (styled(item->host)) {
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
            if (wp) paint_segment(item, w, (HDC)wp);
            else if (msg == WM_PAINT) {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(w, &ps);
                if (dc) paint_segment(item, w, dc);
                EndPaint(w, &ps);
            }
            return 0;
        }
        if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == BM_SETCHECK ||
            msg == BM_SETSTATE || msg == WM_LBUTTONUP || msg == WM_LBUTTONDOWN) {
            LRESULT result = DefSubclassProc(w, msg, wp, lp);
            InvalidateRect(w, NULL, FALSE);
            return result;
        }
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, segment_button_proc, token);
    return DefSubclassProc(w, msg, wp, lp);
}

static LRESULT CALLBACK segmented_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    NativeHost *h = item->host;
    switch (msg) {
    case WM_COMMAND:
        if (lp && HIWORD(wp) == BN_CLICKED) {
            const int part = LOWORD(wp) - FIRST_SEGMENT_ID;
            if (part >= 0 && part < h->info[item->index].itemCount && item->segments[part] == (HWND)lp)
                select_segment(item, part, 0);
        }
        return 0;
    case WM_ERASEBKGND: {
        RECT bounds;
        GetClientRect(w, &bounds);
        FillRect((HDC)wp, &bounds, GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(w, &paint);
        FillRect(dc, &paint.rcPaint, GetSysColorBrush(COLOR_WINDOW));
        EndPaint(w, &paint);
        return 0;
    }
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wp, GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, segmented_proc, token);
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static int add_segments(NativeItem *item, HINSTANCE instance) {
    const UINativeContainerInfo *info = &item->host->info[item->index];
    item->segments = (HWND *)calloc((size_t)info->itemCount, sizeof(HWND));
    if (!item->segments ||
        !SetWindowSubclass(item->hwnd, segmented_proc, (UINT_PTR)3, (DWORD_PTR)item)) return 0;
    for (int j = 0; j < info->itemCount; ++j) {
        const DWORD style = WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | (!j ? WS_GROUP : 0);
        wchar_t *label = button_label(info->items[j]);
        if (!label) return 0;
        HWND w = CreateWindowExW(0, L"BUTTON", label, style, 0, 0, 1, 1, item->hwnd,
                                 (HMENU)(INT_PTR)(FIRST_SEGMENT_ID + j), instance, NULL);
        free(label);
        if (!w || !SetWindowSubclass(w, segment_button_proc, (UINT_PTR)3, (DWORD_PTR)item))
            return 0;
        item->segments[j] = w;
    }
    return 1;
}

static NativeItem *find_viewport(NativeHost *h, HWND window) {
    if (!h->info) return NULL;
    while (window && window != h->window) {
        const int index = GetDlgCtrlID(window) - FIRST_ID;
        if (index >= 0 && index < h->view->count && h->items[index].hwnd == window) {
            const int kind = h->view->controls[index].kind;
            if (kind == UI_NATIVE_TEXTAREA) return NULL; /* Keep the editor's own scrollbar. */
            if (kind == UI_NATIVE_SCROLL) return &h->items[index];
        }
        window = GetAncestor(window, GA_PARENT);
    }
    return NULL;
}

static BOOL scroll_step(NativeItem *item, int axis, int pos) {
    return scroll_to(item, axis == SB_HORZ ? pos : item->scrollPos[SB_HORZ],
                           axis == SB_VERT ? pos : item->scrollPos[SB_VERT], FALSE);
}

static BOOL scroll_wheel(NativeItem *item, int axis, int delta) {
    UINT lines = 3;
    (void)SystemParametersInfoW(axis == SB_VERT ? SPI_GETWHEELSCROLLLINES : SPI_GETWHEELSCROLLCHARS,
                                0, &lines, 0);
    if (!lines || !delta) return FALSE;
    NativeHost *h = item->host;
    while (item) {
        if (scroll_enabled(item, axis)) {
            const int page = scroll_page(item, axis);
            const int max = scroll_extent(item, axis) - page;
            const int current = item->scrollPos[axis];
            if ((delta > 0 && current < max) || (delta < 0 && current > 0)) {
                item->wheelRemainder[axis] += delta;
                const int steps = item->wheelRemainder[axis] / WHEEL_DELTA;
                item->wheelRemainder[axis] %= WHEEL_DELTA;
                const int line = pixels(h, 16);
                const int distance = lines > (UINT)(INT_MAX / line)
                    ? page : (int)lines * line;
                scroll_step(item, axis, current + steps * (distance < page ? distance : page));
                return TRUE;
            }
            item->wheelRemainder[axis] = 0;
        }
        const int parent = h->info[item->index].parent;
        item = parent >= 0 ? &h->items[parent] : NULL;
    }
    return FALSE;
}

static LRESULT CALLBACK scroll_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                     UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    NativeHost *h = item->host;
    switch (msg) {
    case WM_VSCROLL:
    case WM_HSCROLL:
        if (!lp) {
            const int axis = msg == WM_HSCROLL ? SB_HORZ : SB_VERT;
            SCROLLINFO si = { sizeof(si), SIF_TRACKPOS, 0, 0, 0, 0, 0 };
            int next = item->scrollPos[axis];
            switch (LOWORD(wp)) {
            case SB_LINEUP: next -= pixels(h, 16); break;
            case SB_LINEDOWN: next += pixels(h, 16); break;
            case SB_PAGEUP: next -= scroll_page(item, axis); break;
            case SB_PAGEDOWN: next += scroll_page(item, axis); break;
            case SB_TOP: next = 0; break;
            case SB_BOTTOM: next = INT_MAX; break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION:
                if (GetScrollInfo(w, axis, &si)) next = si.nTrackPos;
                break;
            default: return 0;
            }
            scroll_step(item, axis, next);
            return 0;
        }
        return SendMessageW(h->window, msg, wp, lp);
    case WM_MOUSEWHEEL:
        scroll_wheel(item, SB_VERT, -GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_MOUSEHWHEEL:
        scroll_wheel(item, SB_HORZ, GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_DRAWITEM:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
        return SendMessageW(h->window, msg, wp, lp);
    case WM_ERASEBKGND:
        paint_backdrop(h, (HDC)wp, w);
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(w, &paint);
        paint_backdrop(h, dc, w);
        EndPaint(w, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_backdrop(h, (HDC)wp, w);
        return 0;
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, scroll_proc, token);
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static void pointer_payload(void *context, int kind, const char *text);

static int incoming_paste(HWND owner);
static int incoming_drop(HDROP drop);
static void drop_release(HWND window);

/* Whether focus arriving now shows its ring: a click focuses a button without drawing one around it,
 * as `:focus-visible` does on the web; the keyboard still gets it. */
static int ring_focus(void) {
    return GetKeyState(VK_LBUTTON) >= 0 && GetKeyState(VK_RBUTTON) >= 0;
}

static LRESULT CALLBACK tree_keys(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                   UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    NativeHost *h = item->host;
    const int kind = h->view->controls[item->index].kind;
    if (msg == WM_PASTE && (kind == UI_NATIVE_INPUT || kind == UI_NATIVE_TEXTAREA) && incoming_paste(w)) return 0;
    if (msg == WM_SETFOCUS) scroll_focus(item);
    if (composed_view(h) && !(h->view->flags & UI_NATIVE_PROBE) &&
        (msg == WM_SETFOCUS || msg == WM_KILLFOCUS))
        pointer_payload(item, 11, msg == WM_SETFOCUS &&
            (kind == UI_NATIVE_INPUT || kind == UI_NATIVE_TEXTAREA || ring_focus()) ? "1" : "0");
    const UINativeControl *c = &h->view->controls[item->index];
    if (kind == UI_NATIVE_INPUT && c->assetPath && (msg == WM_PAINT || msg == WM_PRINTCLIENT)) {
        LRESULT result = DefSubclassProc(w, msg, wp, lp);
        /* Like a native placeholder on macOS, the hint stays while focused until typing. */
        if (!GetWindowTextLengthW(w)) {
            HDC dc = wp ? (HDC)wp : GetDC(w);
            int saved = dc ? SaveDC(dc) : 0;
            if (saved) {
                RECT r;
                SendMessageW(w, EM_GETRECT, 0, (LPARAM)&r);
                SelectObject(dc, item->font);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, styled(h) ? mocida_win_color(h->palette.disabledText) : GetSysColor(COLOR_GRAYTEXT));
                wchar_t *hint = utf16(c->assetPath);
                if (hint) DrawTextW(dc, hint, -1, &r, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                free(hint);
                RestoreDC(dc, saved);
            }
            if (!wp && dc) ReleaseDC(w, dc);
        }
        return result;
    }
    /* A file dropped on a single-line field becomes its text, then submits it. */
    if (kind == UI_NATIVE_INPUT && msg == WM_DROPFILES) {
        HDROP drop = (HDROP)wp;
        UINT length = DragQueryFileW(drop, 0, NULL, 0);
        if (length && length < MOCIDA_FILE_DROP_MAX_BYTES && !h->dialogActive) {
            wchar_t *wide = (wchar_t *)calloc((size_t)length + 1, sizeof(*wide));
            if (wide && DragQueryFileW(drop, 0, wide, length + 1) == length && win_drive_path(wide)) {
                SetWindowTextW(w, wide);
                if (c->maximum) dispatch(h, w, INPUT_ACTION);
            }
            free(wide);
        }
        DragFinish(drop);
        return 0;
    }
    if (kind == UI_NATIVE_INPUT && c->assetPath && (msg == WM_SETFOCUS || msg == WM_KILLFOCUS))
        InvalidateRect(w, NULL, TRUE);
    if ((kind == UI_NATIVE_INPUT || kind == UI_NATIVE_TEXTAREA) && c->maximum) {
        int submit = kind == UI_NATIVE_INPUT;
        int action = submit ? wp == VK_RETURN :
            wp == 'S' && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0;
        if (msg == WM_GETDLGCODE && action) return DefSubclassProc(w, msg, wp, lp) | DLGC_WANTMESSAGE;
        if (msg == WM_KEYDOWN && action) {
            if (!(lp & (1L << 30))) dispatch(h, w, INPUT_ACTION);
            return 0;
        }
        if (msg == WM_CHAR && wp == (submit ? '\r' : 19)) return 0;
    }
    if (kind == UI_NATIVE_LINK && msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(32649))); /* IDC_HAND */
        return TRUE;
    }
    if (kind == UI_NATIVE_LINK && msg == WM_GETDLGCODE && wp == VK_RETURN)
        return DefSubclassProc(w, msg, wp, lp) | DLGC_WANTMESSAGE;
    if (kind == UI_NATIVE_LINK && msg == WM_KEYDOWN && wp == VK_RETURN) {
        if (!(lp & (1L << 30))) SendMessageW(w, BM_CLICK, 0, 0);
        return 0;
    }
    if (kind == UI_NATIVE_RADIO && msg == WM_GETDLGCODE)
        return DefSubclassProc(w, msg, wp, lp) | DLGC_WANTARROWS;
    if (kind == UI_NATIVE_RADIO && msg == WM_KEYDOWN &&
        (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN)) {
        const int step = (wp == VK_LEFT || wp == VK_UP) ? -1 : 1;
        const int next = mocida_native_step_radio(h->view, item->index, step);
        if (next != item->index) {
            dispatch(h, h->items[next].hwnd, BN_CLICKED);
            if (!h->done && !h->failed && h->view->controls[next].value && GetFocus() == w)
                SetFocus(h->items[next].hwnd);
        }
        return 0;
    }
    if (mocida_native_is_tabs(kind) && msg == WM_GETDLGCODE)
        return DefSubclassProc(w, msg, wp, lp) | DLGC_WANTARROWS;
    if (mocida_native_is_tabs(kind) && msg == WM_KEYDOWN) {
        const int previous = (int)SendMessageW(w, TCM_GETCURSEL, 0, 0);
        const int count = h->info[item->index].itemCount;
        int next;
        switch (wp) {
        case VK_LEFT: next = previous > 0 ? previous - 1 : 0; break;
        case VK_RIGHT: next = previous + 1 < count ? previous + 1 : count - 1; break;
        case VK_HOME: next = 0; break;
        case VK_END: next = count - 1; break;
        default: return DefSubclassProc(w, msg, wp, lp);
        }
        if (next != previous) {
            /* TCM_SETCURFOCUS can synchronously emit TCN_SELCHANGE. Finish
             * updating the native control before delivering one callback,
             * which is allowed to restore the former selection. */
            const int wasSyncing = h->syncing;
            h->syncing = 1;
            SendMessageW(w, TCM_SETCURFOCUS, (WPARAM)next, 0);
            if ((int)SendMessageW(w, TCM_GETCURSEL, 0, 0) != next)
                SendMessageW(w, TCM_SETCURSEL, (WPARAM)next, 0);
            h->syncing = wasSyncing;
            dispatch(h, w, TCN_SELCHANGE);
        }
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, tree_keys, token);
    return DefSubclassProc(w, msg, wp, lp);
}

static LRESULT CALLBACK host_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    NativeHost *h = (NativeHost *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        h = ((CREATESTRUCTW *)lp)->lpCreateParams;
        h->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)h);
    }
    if (!h) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_DROPFILES:
        incoming_drop((HDROP)wp);
        DragFinish((HDROP)wp);
        return 0;
    case WM_COMMAND:
        if (lp) dispatch(h, (HWND)lp, HIWORD(wp));
        /* IDCANCEL is only the Escape key here. It never closes the window. */
        return 0;
    case WM_NOTIFY: {
        const NMHDR *header = (const NMHDR *)lp;
        if (header && header->code == (UINT)TCN_SELCHANGE)
            dispatch(h, header->hwndFrom, TCN_SELCHANGE);
        return 0;
    }
    case WM_HSCROLL:
        dispatch(h, (HWND)lp, -1);
        return 0;
    case WM_CONTEXTMENU:
        /* Children pass an unhandled right click up here. */
        if (h->ready && composed_view(h)) {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            char at[48];
            if (pt.x == -1 && pt.y == -1) break;
            ScreenToClient(window, &pt);
            snprintf(at, sizeof(at), "%d,%d", MulDiv(pt.x, 96, h->dpi), MulDiv(pt.y, 96, h->dpi));
            pointer_payload(&h->items[0], 13, at);
            return 0;
        }
        break;
    case WM_TIMER:
        if (wp == 3 && h->surfaceAttached && !IsIconic(window) && !resize_surface(h)) h->failed = 1;
        if (wp == WATCH_TIMER && h->view->onPoll && !h->syncing) {
            int result = h->view->onPoll(h->view->userData);
            if (result == UI_NATIVE_SIGNAL_REDRAW ||
                (result == UI_NATIVE_CANVAS_REDRAW && composed_view(h))) {
                sync_controls(h);
                /* Background data moves targets too, not only the pointer. */
                if (!h->failed && composed_view(h)) place_composed(h);
            }
            else if (result) h->done = 1;
        }
        return 0;
    case WM_MOVE:
        if (h->ready && h->dialogIndex >= 0) place(h, h->dialogIndex, 0, 0);
        break;
    case WM_STYLECHANGING:
        if ((int)wp == GWL_EXSTYLE && h->flipSurface && (((const STYLESTRUCT *)lp)->styleNew & WS_EX_LAYERED))
            drop_flip_surface(h);
        break;
    case WM_STYLECHANGED:
        if ((int)wp == GWL_EXSTYLE && h->ready && (h->view->flags & UI_NATIVE_HOST_COMPOSITED) && composed_view(h)) {
            const STYLESTRUCT *s = (const STYLESTRUCT *)lp;
            if ((s->styleOld ^ s->styleNew) & WS_EX_LAYERED) {
                if (s->styleNew & WS_EX_LAYERED) drop_flip_surface(h);
                InvalidateRect(h->items[0].hwnd, NULL, FALSE);
            }
        }
        break;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) window_maximized = wp == SIZE_MAXIMIZED;
        /* What the editors had drawn is gone after a minimize, though what is behind them did not
         * change: the next composed frame paints them again. */
        if (wp == SIZE_MINIMIZED) {
            h->minimized = 1;
        } else if (h->ready && h->minimized) {
            h->minimized = 0;
            for (int i = 1; i < h->view->count; ++i) h->items[i].stale = 1;
        }
        /* A maximize or a drag delivers sizes in bursts; lay out once for the latest. */
        if (h->ready && wp != SIZE_MINIMIZED && !h->layoutPending)
            h->layoutPending = PostMessageW(window, WM_LAYOUT, 0, 0);
        return 0;
    case WM_LAYOUT:
        h->layoutPending = 0;
        if (h->ready && !IsIconic(window)) {
            layout(h);
            sync_controls(h);
        }
        return 0;
    case WM_DPICHANGED: {
        UINT dpi = LOWORD(wp);
        if (dpi) h->dpi = h->monitorDpi = dpi;
        if (h->ready && !update_fonts(h)) h->failed = 1;
        const RECT *r = (const RECT *)lp;
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        if (h->ready) layout(h);
        return 0;
    }
    case WM_NCCALCSIZE:
        if (!h->options.customTitlebar || !wp) break;
        /* The app draws all chrome: the client covers the frame, so no accent
         * strip shows. A maximized window would overhang the monitor by the
         * frame thickness, so keep that much out of the client. */
        if (IsZoomed(window)) {
            RECT *r = &((NCCALCSIZE_PARAMS *)lp)->rgrc[0];
            const int edge = GetSystemMetricsForDpi(SM_CXFRAME, h->dpi) +
                             GetSystemMetricsForDpi(SM_CXPADDEDBORDER, h->dpi);
            InflateRect(r, -edge, -edge);
        }
        return 0;
    case WM_NCHITTEST: {
        if (!h->options.customTitlebar) break;
        LRESULT hit = DefWindowProcW(window, msg, wp, lp);
        if (hit != HTCLIENT) return hit;
        POINT point = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(window, &point);
        if (!IsZoomed(window)) {
            RECT client;
            GetClientRect(window, &client);
            const int edge = GetSystemMetricsForDpi(SM_CXFRAME, h->dpi) +
                             GetSystemMetricsForDpi(SM_CXPADDEDBORDER, h->dpi);
            const int left = point.x < edge, right = point.x >= client.right - edge;
            const int top = point.y < edge, bottom = point.y >= client.bottom - edge;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }
        /* Child controls keep their clicks. Empty title-strip space drags
         * the window and supports the standard double-click gesture. */
        if (point.y >= pixels(h, 32)) return HTCLIENT;
        if (h->items && composed_view(h) && h->view->count > 1) {
            /* Windows asks the parent first. A caption response prevents
             * delivery to the composed buttons, even when their HWND covers
             * this point. WS_EX_TRANSPARENT is for painting, not input. */
            HWND child = ChildWindowFromPointEx(window, point, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
            if (child && child != window && child != h->items[0].hwnd &&
                child != h->items[1].hwnd) return HTCLIENT;
        }
        return HTCAPTION;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *info = (MINMAXINFO *)lp;
        RECT min = frame(h, h->view->minWidth, h->view->minHeight);
        if (h->view->minWidth) info->ptMinTrackSize.x = min.right - min.left;
        if (h->view->minHeight) info->ptMinTrackSize.y = min.bottom - min.top;
        if (h->options.maxWidth || h->options.maxHeight) {
            RECT limit = frame(h, h->options.maxWidth, h->options.maxHeight);
            if (h->options.maxWidth) {
                LONG w = limit.right - limit.left;
                info->ptMaxTrackSize.x = w;
                if (info->ptMaxSize.x > w) info->ptMaxSize.x = w;
            }
            if (h->options.maxHeight) {
                LONG height = limit.bottom - limit.top;
                info->ptMaxTrackSize.y = height;
                if (info->ptMaxSize.y > height) info->ptMaxSize.y = height;
            }
        }
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        if (h->ready) {
            int before = styled(h);
            refresh_tile(h);
            if (before != styled(h) && !update_fonts(h)) h->failed = 1;
            RedrawWindow(window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
        }
        break;
    case WM_ERASEBKGND:
        /* Controls may ask the parent to draw into a translated DC. */
        paint_backdrop(h, (HDC)wp, NULL);
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        paint_backdrop(h, dc, NULL);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_backdrop(h, (HDC)wp, NULL);
        return 0;
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *draw = (const DRAWITEMSTRUCT *)lp;
        if (!draw || draw->CtlID < FIRST_ID) break;
        UINT index = draw->CtlID - FIRST_ID;
        if (index >= (UINT)h->view->count || draw->hwndItem != h->items[index].hwnd) break;
        if (draw->CtlType == ODT_BUTTON && h->view->controls[index].kind == UI_NATIVE_LINK) {
            HDC dc = draw->hDC;
            int saved = SaveDC(dc);
            if (!saved) break;
            IntersectClipRect(dc, draw->rcItem.left, draw->rcItem.top, draw->rcItem.right, draw->rcItem.bottom);
            paint_backdrop(h, dc, draw->hwndItem);
            SelectObject(dc, h->items[index].font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, h->highContrast ? GetSysColor(COLOR_HOTLIGHT) :
                         mocida_win_color(draw->itemState & ODS_SELECTED ? h->palette.ink : h->palette.focus));
            RECT bounds = draw->rcItem;
            const wchar_t *title = h->items[index].label;
            if (title) DrawTextW(dc, title, -1, &bounds, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            if ((draw->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS)
                DrawFocusRect(dc, &bounds);
            RestoreDC(dc, saved);
            return TRUE;
        }
        if (draw->CtlType != ODT_STATIC || h->view->controls[index].kind != UI_NATIVE_IMAGE) break;
        paint_backdrop(h, draw->hDC, draw->hwndItem);
        if (!mocida_win_draw_image(h->assets, (int)index, draw->hDC, &draw->rcItem, h->dpi)) h->failed = 1;
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        if (h->highContrast) break;
        HWND child = (HWND)lp;
        HDC dc = (HDC)wp;
        int index = GetDlgCtrlID(child) - FIRST_ID;
        if (index >= 0 && index < h->view->count && h->items[index].hwnd == child) {
            const UINativeControl *c = &h->view->controls[index];
            if (c->kind == UI_NATIVE_INPUT && composed_view(h)) {
                HBRUSH under = composed_under_brush(h, &h->items[index], 0);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, mocida_win_color(h->palette.ink));
                if (under) {
                    SetBrushOrgEx(dc, 0, 0, NULL);
                    return (LRESULT)under;
                }
                SetBkColor(dc, mocida_win_color(h->palette.surface));
                return (LRESULT)h->editBrush;
            }
            if ((c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) && styled(h)) {
                BOOL enabled = IsWindowEnabled(child);
                RECT outer;
                POINT pos = {0,0};
                HBRUSH glass = NULL;
                if (enabled && GetWindowRect(child,&outer) && ClientToScreen(child,&pos)) {
                    glass = pane_brush(&h->items[index],dc,outer.right-outer.left,outer.bottom-outer.top);
                    if (glass) SetBrushOrgEx(dc, outer.left-pos.x, outer.top-pos.y, NULL);
                }
                SetBkMode(dc, glass ? TRANSPARENT : OPAQUE);
                SetBkColor(dc, mocida_win_color(enabled ? h->palette.surface : h->palette.disabledBackground));
                SetTextColor(dc, mocida_win_color(enabled ? h->palette.ink : h->palette.disabledText));
                return (LRESULT)(glass ? glass : enabled ? h->editBrush : h->disabledBrush);
            }
            if (c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA) break; /* true OS colors in system mode */
            if (msg == WM_CTLCOLOREDIT) break;
            paint_backdrop(h, dc, child);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, mocida_win_color(c->textColor ? c->textColor : h->palette.ink));
            return (LRESULT)GetStockObject(NULL_BRUSH);
        }
        break;
    }
    case WM_CLOSE:
        if (h->ready && composed_view(h) && h->view->controls[0].maximum == UI_NATIVE_CANVAS_KEYS &&
            h->view->onEvent) {
            pointer_payload(&h->items[0], UI_NATIVE_CANVAS_CLOSE, NULL);
            return 0;
        }
        /* fall through */
    case WM_DESTROY:
        h->done = 1;
        if (h->ready) PostMessageW(window, WM_NULL, 0, 0);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        h->window = NULL;
        break;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

/* One rotating trail of dots, drawn at the current DPI. The child owns
 * its timer, so forms without a spinner retain the blocking message loop. */
static LRESULT CALLBACK spinner_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                     UINT_PTR token, DWORD_PTR data) {
    NativeHost *h = (NativeHost *)data;
    switch (msg) {
    case WM_TIMER:
        if (IsWindowVisible(w)) InvalidateRect(w, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        static const int ring[12][2] = {{0,-100},{50,-87},{87,-50},{100,0},{87,50},{50,87},
                                        {0,100},{-50,87},{-87,50},{-100,0},{-87,-50},{-50,-87}};
        PAINTSTRUCT ps;
        HDC dc = msg == WM_PAINT ? BeginPaint(w, &ps) : (HDC)wp;
        RECT box;
        GetClientRect(w, &box);
        paint_backdrop(h, dc, w);
        int d = min(box.right, box.bottom);
        int phase = (int)((GetTickCount64() / 75) % 12);
        COLORREF old = SetDCBrushColor(dc, h->highContrast ? GetSysColor(COLOR_WINDOWTEXT)
                                                           : mocida_win_color(h->palette.accent));
        HGDIOBJ pen = SelectObject(dc, GetStockObject(NULL_PEN));
        HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        for (int j = 0; j < 10; ++j) {
            const int *unit = ring[(phase + 12 - j) % 12];
            int x = box.right / 2 + MulDiv(unit[0], d, 260);
            int y = box.bottom / 2 + MulDiv(unit[1], d, 260);
            int size = max(1, MulDiv(12 - j, d, 68));
            int left = x - size / 2, top = y - size / 2;
            Ellipse(dc, left, top, left + size, top + size);
        }
        SelectObject(dc, brush);
        SelectObject(dc, pen);
        SetDCBrushColor(dc, old);
        if (msg == WM_PAINT) EndPaint(w, &ps);
        return 0;
    }
    case WM_NCDESTROY:
        KillTimer(w, 1);
        RemoveWindowSubclass(w, spinner_proc, token);
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static LRESULT CALLBACK dialog_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                      UINT_PTR token, DWORD_PTR data) {
    NativeHost *h = (NativeHost *)data;
    switch (msg) {
    case WM_CLOSE: /* This modal closes via its authored actions only. */
        return 0;
    case WM_COMMAND:
        if (!lp) return 0;
        /* fall through */
    case WM_NOTIFY:
    case WM_HSCROLL:
    case WM_DRAWITEM:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
        return SendMessageW(h->window, msg, wp, lp);
    case WM_ERASEBKGND:
        paint_backdrop(h, (HDC)wp, w);
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(w, &paint);
        paint_backdrop(h, dc, w);
        EndPaint(w, &paint);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint_backdrop(h, (HDC)wp, w);
        return 0;
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, dialog_proc, token);
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static void mouse_notify(NativeItem *item, unsigned events, POINT local) {
    NativeHost *h = item->host;
    const UINativeControl *control = &h->view->controls[item->index];
    events &= mocida_mouse_mask(control);
    if (composed_view(h)) {
        /* One position per input sample. Skip redundant hover/move events
         * for the captured pointer, including the threshold crossing. */
        if (events & (1u << UI_NATIVE_MOUSE_DRAG)) events = 1u << UI_NATIVE_MOUSE_DRAG;
        else if (events & (1u << UI_NATIVE_MOUSE_MOVE)) events = 1u << UI_NATIVE_MOUSE_MOVE;
    }
    if (!events) return;
    const int coordinates = control->value == UI_NATIVE_MOUSE_COORDINATES;
    if (coordinates) MapWindowPoints(item->hwnd, h->window, &local, 1);
    const float dip = 96.f / (float)h->dpi;
    char data[MOCIDA_MOUSE_PAYLOAD_BYTES];
    const char *payload = mocida_mouse_payload(coordinates, local.x * dip, local.y * dip, data);
    for (int event = UI_NATIVE_MOUSE_CLICK; event <= UI_NATIVE_MOUSE_DRAG_END; ++event)
        if (events & (1u << event)) dispatch_event(h, item->hwnd, event, payload);
}

/* A transparent hit area can miss queued mouse moves, especially when the
 * window underneath is repainted. Reconcile against the actual cursor
 * without rerendering an unchanged pose or interfering with capture. */
static int composed_move_target(const UINativeControl *c) {
    return c->kind == UI_NATIVE_MOUSE_AREA && (c->maximum & (1u << UI_NATIVE_MOUSE_MOVE));
}

static void reconcile_material_hover(NativeHost *h) {
    POINT pt;
    if (!h->ready || h->syncing || h->dialogActive || GetCapture() ||
        IsIconic(h->window) || !IsWindowVisible(h->window) || !GetCursorPos(&pt)) return;
    HWND target = WindowFromPoint(pt);
    const int index = target && GetParent(target) == h->window ? GetDlgCtrlID(target) - FIRST_ID : -1;
    if (index < 1 || index >= h->view->count || target != h->items[index].hwnd ||
        !composed_move_target(&h->view->controls[index])) target = NULL;
    if (h->lightTarget && h->lightTarget != target) {
        HWND previous = h->lightTarget;
        h->lightTarget = NULL;
        if (!target)
            dispatch_event(h, previous, UI_NATIVE_MOUSE_LEAVE, "0,0");
    }
    if (!target || !ScreenToClient(target, &pt)) return;
    if (target == h->lightTarget && pt.x == h->lightPoint.x && pt.y == h->lightPoint.y) return;
    h->lightTarget = target;
    h->lightPoint = pt;
    mouse_notify(&h->items[index], 1u << UI_NATIVE_MOUSE_MOVE, pt);
}

static HWND running_video(int index) {
    NativeHost *h = runningWindow ? (NativeHost *)GetWindowLongPtrW(runningWindow, GWLP_USERDATA) : NULL;
    if (!h || !h->ready || index < 1 || index >= h->view->count ||
        h->view->controls[index].kind != UI_NATIVE_VIDEO) return NULL;
    return h->items[index].hwnd;
}
int UINative_Win32VideoControl(int index, int paused, int muted, int rate, int seek) {
    HWND w = running_video(index);
    return w && mocida_win_video_control(w, paused, muted, rate, seek);
}
int UINative_Win32VideoState(int index, double *state) {
    HWND w = running_video(index);
    return w && mocida_win_video_state(w, state);
}

/* Clickable text inside the composed surface, in logical window coordinates. */
static int link_areas[128 * 4];
static int link_count;
void UINative_Win32LinkAreas(const int *areas, int count) {
    if (count < 0 || !areas) count = 0;
    if (count > 128) count = 128;
    if (count) memcpy(link_areas, areas, (size_t)count * 4 * sizeof(int));
    link_count = count;
}
static int over_link(NativeHost *h) {
    POINT pt;
    if (!GetCursorPos(&pt) || !ScreenToClient(h->window, &pt)) return 0;
    const int x = MulDiv(pt.x, 96, h->dpi), y = MulDiv(pt.y, 96, h->dpi);
    for (int i = 0; i < link_count; ++i) {
        const int *r = link_areas + i * 4;
        if (x >= r[0] && y >= r[1] && x < r[0] + r[2] && y < r[1] + r[3]) return 1;
    }
    return 0;
}

static LRESULT CALLBACK mouse_area_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                        UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    const float scale = 96.f / (float)item->host->dpi;
    const POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    const int action = composed_view(item->host) ? item->host->view->controls[item->index].minimum : 0;
    if (action == 2 || action == 3 || action == 7 || action == 8) {
        if (msg == WM_GETDLGCODE && (wp == VK_SPACE || wp == VK_RETURN || wp == VK_HOME ||
            wp == VK_END || (wp >= VK_LEFT && wp <= VK_DOWN))) return DLGC_WANTMESSAGE;
        if (msg == WM_LBUTTONDOWN) SetFocus(w);
        if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS)
            pointer_payload(item, 11, msg == WM_SETFOCUS && ring_focus() ? "1" : "0");
        if (msg == WM_KEYDOWN && (action == 3 || action == 7) && (wp == VK_SPACE || wp == VK_RETURN)) {
            if (!(lp & (1L << 30))) pointer_payload(item, 1, NULL);
            return 0;
        }
        if (msg == WM_KEYDOWN && (action == 2 || action == 8)) {
            const char *key = wp == VK_HOME ? "Home" : wp == VK_END ? "End" :
                wp == VK_LEFT || wp == VK_DOWN ? "ArrowLeft" :
                wp == VK_RIGHT || wp == VK_UP ? "ArrowRight" : NULL;
            if (key) {
                pointer_payload(item, 12, key);
                return 0;
            }
        }
    }
    switch (msg) {
    case WM_NCHITTEST:
        /* The composed surface covers the whole window: in a custom title bar it
         * lets the empty strip through, so the host can drag the window. Buttons
         * there are their own windows above the surface and keep their clicks. */
        if (item->index == 1 && action == 1 && item->host->options.customTitlebar) {
            POINT top = pt;
            ScreenToClient(item->host->window, &top);
            if (top.y < pixels(item->host, 32)) return HTTRANSPARENT;
        }
        return HTCLIENT;
    case WM_SETCURSOR:
        if (action != 1 || LOWORD(lp) != HTCLIENT) break;
        SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(over_link(item->host) ? 32649 : 32512)));
        return TRUE;
    case WM_LBUTTONDOWN:
        SetCapture(w);
        if (GetCapture() == w)
            mouse_notify(item, mocida_mouse_press(&item->pointer, pt.x * scale, pt.y * scale), pt);
        return 0;
    case WM_MOUSEMOVE: {
        RECT bounds;
        GetClientRect(w, &bounds);
        const int inside = PtInRect(&bounds, pt);
        const unsigned mask = mocida_mouse_mask(&item->host->view->controls[item->index]);
        const unsigned hoverMask = (1u << UI_NATIVE_MOUSE_ENTER) | (1u << UI_NATIVE_MOUSE_LEAVE);
        // Even an enter-only subscription needs the OS leave notification to re-arm.
        if (inside && !item->pointer.inside && (mask & hoverMask)) {
            TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, w, 0};
            TrackMouseEvent(&track);
        }
        if (action && inside && (mask & (1u << UI_NATIVE_MOUSE_MOVE))) {
            item->host->lightTarget = w;
            item->host->lightPoint = pt;
        }
        const int held = (action == 2 || action == 5 || action == 8) && item->pointer.pressed && GetCapture() == w;
        const unsigned events = held
            ? mocida_mouse_held(&item->pointer, action != 5, pt.x * scale, pt.y * scale, inside, mask)
            : mocida_mouse_motion(&item->pointer, pt.x * scale, pt.y * scale, inside, mask);
        mouse_notify(item, events, pt);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (action && composed_move_target(&item->host->view->controls[item->index])) {
            item->pointer.inside = 0;
            if (item->host->lightTarget == w) reconcile_material_hover(item->host);
            return 0;
        }
        mouse_notify(item, mocida_mouse_hover(&item->pointer, 0), pt);
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == w) {
            RECT bounds;
            GetClientRect(w, &bounds);
            if ((action == 5 || action == 2 || action == 8) && item->pointer.dragging)
                mouse_notify(item, 1u << UI_NATIVE_MOUSE_DRAG, pt);
            unsigned events = mocida_mouse_release(&item->pointer, PtInRect(&bounds, pt));
            if (!events && action) events = 1u << UI_NATIVE_MOUSE_LEAVE;
            ReleaseCapture();
            mouse_notify(item, events, pt);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (item->pointer.pressed && action) mouse_notify(item, 1u << UI_NATIVE_MOUSE_LEAVE, pt);
        mouse_notify(item, mocida_mouse_release(&item->pointer, 0), pt);
        return 0;
    case WM_CANCELMODE:
        if (GetCapture() == w) ReleaseCapture();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(w, &ps);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, mouse_area_proc, token);
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

/* Lets the system's acrylic show where the composed picture of the window is translucent.
 * Asked before the window exists, it is set up before the first frame: a window that once
 * had an opaque swap chain keeps showing it under a translucent one. 0 when this system or
 * this window has none: paint it opaque then. */
int UINative_WindowAcrylic(void) {
    HWND window = runningWindow;
    if (mocida_native_reduce()) return 0;
    if (!window) return acrylicWanted = 1;
    if (GetPropW(window, L"MocidaAcrylic")) return 1;
    if (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED) return 0;
    const BOOL dark = TRUE;
    const int transient = 3; /* DWMSBT_TRANSIENTWINDOW */
    DwmSetWindowAttribute(window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    if (FAILED(DwmSetWindowAttribute(window, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &transient, sizeof(transient))))
        return 0;
    const MARGINS sheet = {-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(window, &sheet);
    /* The sheet would show the caption DWM draws: no color, title or icon of its own. */
    const DWORD none = 0xFFFFFFFE; /* DWMWA_COLOR_NONE */
    DwmSetWindowAttribute(window, 35 /* DWMWA_CAPTION_COLOR */, &none, sizeof(none));
    typedef HRESULT(WINAPI * Theme)(HWND, int, PVOID, DWORD);
    HMODULE themes = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Theme theme = themes ? (Theme)(void *)GetProcAddress(themes, "SetWindowThemeAttribute") : NULL;
    const DWORD hide[2] = {0x3, 0x3}; /* WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON, and that mask */
    if (theme) theme(window, 1 /* WTA_NONCLIENT */, (PVOID)hide, sizeof(hide));
    SetPropW(window, L"MocidaAcrylic", (HANDLE)1);
    /* The caption it has now is covered like the rest of the frame. */
    SetWindowPos(window, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return 1;
}

static int canvas_frame(const UICanvasPainter *p, void *data) {
    NativeItem *item = (NativeItem *)data;
    const UINativeCanvasBinding *binding = &item->host->canvases[item->index];
    /* The paper that goes under a canvas would be what shows through an acrylic one. */
    const int ok = item->index == 0 && GetPropW(item->host->window, L"MocidaAcrylic")
        ? binding->paint(p, binding->userData)
        : mocida_native_canvas_paint(p, item->host->view, binding);
    item->canvasRejected = !ok;
    return ok;
}

static LRESULT CALLBACK canvas_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    switch (msg) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        item->canvasRejected = 0;
        int ok = 1;
        if (!IsRectEmpty(&ps.rcPaint)) {
            const int whole = item->index == 0 && composed_view(item->host);
            if (whole && item->host->flip > 0) {
                move_editors(item->host, 1);
                /* The last frame has their text in the place they leave. */
                move_editors(item->host, 0);
            }
            const int shown = whole ? composed_present(item->host) : -1;
            if (shown >= 0) {
                ok = shown;
                if (ok) refresh_composed_editors(item->host);
            } else if (has_native_overlays(item->host)) {
                RECT bounds;
                if (item->index == 0) place_late_editors(item->host);
                GetClientRect(w, &bounds);
                /* Only clip opaque controls. Transparent MouseAreas are also
                 * siblings, so clipping every sibling would hide the lens. */
                NativeHost *host = item->host;
                for (int i = 1; i < host->view->count; ++i) {
                    int kind = host->view->controls[i].kind;
                    if (kind != UI_NATIVE_BUTTON && kind != UI_NATIVE_INPUT && kind != UI_NATIVE_VIDEO) continue;
                    RECT r;
                    HWND child = host->items[i].hwnd;
                    if (!IsWindowVisible(child) || !GetWindowRect(child, &r)) continue;
                    MapWindowPoints(NULL, w, (POINT *)&r, 2);
                    if (kind == UI_NATIVE_VIDEO) {
                        /* A player draws itself; its rounded corners still show the canvas. */
                        HRGN shape = CreateRectRgn(0, 0, 0, 0);
                        if (shape && GetWindowRgn(child, shape) != ERROR) {
                            OffsetRgn(shape, r.left, r.top);
                            ExtSelectClipRgn(dc, shape, RGN_DIFF);
                        } else {
                            ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
                        }
                        if (shape) DeleteObject(shape);
                        continue;
                    }
                    ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
                }
                HDC frame = item->index == 0 ? composed_snapshot(host, 1) : NULL;
                if (frame) {
                    ok = BitBlt(dc, 0, 0, bounds.right, bounds.bottom, frame, 0, 0, SRCCOPY);
                    refresh_composed_editors(host);
                } else
                    ok = UIWin32Canvas_PaintScaledDC(item->canvas, dc, bounds.right, bounds.bottom,
                                                    item->host->dpi, canvas_frame, item);
            } else {
                ok = UIWin32Canvas_PaintWindowDpi(item->canvas, w, item->host->dpi, canvas_frame, item);
            }
        }
        if (!ok && item->canvasRejected) {
            item->host->failed = 1;
            PostMessageW(item->host->window, WM_NULL, 0, 0);
        }
        EndPaint(w, &ps);
        // A periodic clock keeps painting time inside the frame budget. Never
        // postpone the next tick just because a mouse event caused a repaint.
        pace_canvas(item);
        return 0;
    }
    case WM_FRAME:
        paceAsked = NULL;
        if (!composed_view(item->host) || item->frameTimer != PACED) return 0;
        if (IsIconic(item->host->window) || !IsWindowVisible(w)) {
            /* Nobody sees it: look again now and then. */
            item->frameTimer = SetTimer(w, 1, 200, NULL) ? 200 : 0;
            return 0;
        }
        /* The next one is asked for first: the wait for the refresh then runs beside the work, and
         * a frame a little longer than it does not lose a whole one. */
        request_frame(w);
        pointer_payload(item, 10, NULL);
        /* Now: input and timers would come before a paint. */
        if (GetUpdateRect(w, NULL, FALSE)) UpdateWindow(w);
        return 0;
    case WM_TIMER:
        if (wp == 3 && composed_view(item->host)) {
            reconcile_material_hover(item->host);
            return 0;
        }
        if (wp == 2 && item->host->view->controls[item->index].minimum == 2) {
            if (!IsIconic(item->host->window)) InvalidateRect(w, NULL, FALSE);
            return 0;
        }
        if (wp == 1 && composed_view(item->host)) {
            if (item->frameTimer > 0 && !IsIconic(item->host->window) && IsWindowVisible(w))
                pointer_payload(item, 10, NULL);
        }
        return 0;
    case WM_PRINTCLIENT: {
        RECT r;
        GetClientRect(w, &r);
        return UIWin32Canvas_PaintScaledDC(item->canvas, (HDC)wp, r.right, r.bottom,
                                          item->host->dpi, canvas_frame, item);
    }
    case WM_DESTROY:
        if (item->index == 0 && item->host->flipSurface) {
            UIWin32Canvas_Release(item->canvas);
            item->host->flipSurface = NULL;
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, canvas_proc, token);
        InterlockedCompareExchangePointer((PVOID volatile *)&paceWindow, NULL, w);
        if (paceAsked == w) paceAsked = NULL;
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static void pointer_payload(void *context, int kind, const char *text) {
    NativeItem *item = (NativeItem *)context;
    NativeHost *h = item->host;
    if (!h->ready || h->syncing || h->done || h->failed || h->dialogActive || !h->view->onEvent)
        return;
    const UINativeControl *canvas = &h->view->controls[item->index];
    const int still = kind == 10 && composed_view(h) && canvas->value == 2 ? canvas->fontSize : 0;
    h->syncing = 1;
    if (h->view->onEvent(h->view->userData, item->index, kind, text)) h->done = 1;
    h->syncing = 0;
    if (h->done) return;
    if (still && canvas->value == 2 && canvas->fontSize == still) return; /* no picture moved */
    /* On the first wheel step, start pacing before placing the hit areas.
     * Otherwise a long list moves every transparent child HWND synchronously
     * just this once, before the first paint can switch to paced placement. */
    if (kind == 9 && composed_view(h) && h->view->controls[0].value == 1)
        pace_canvas(&h->items[0]);
    sync_controls(h);
    if (!h->failed && composed_view(h)) place_composed(h);
}

static LRESULT CALLBACK gesture_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                     UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    NativeHost *h = item->host;
    MocidaGesture *g = item->gesture;
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_MOUSEMOVE) {
        if (!h->ready || h->dialogActive) return 0;
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        RECT r;
        GetClientRect(w, &r);
        const BOOL inside = PtInRect(&r, pt);
        MapWindowPoints(w, h->window, &pt, 1);
        const int x = MulDiv(pt.x, 96, h->dpi), y = MulDiv(pt.y, 96, h->dpi);
        const uint64_t now = GetTickCount64();
        if (msg == WM_LBUTTONDOWN) {
            if (!inside) return 0;
            SetCapture(w);
            mocida_gesture_down(g, x, y, now);
            if (mocida_gesture_has(g, UI_NATIVE_LONG_PRESS)) SetTimer(w, 2, (UINT)g->longMs, NULL);
        } else if (msg == WM_LBUTTONUP) {
            mocida_gesture_up(g, x, y, inside, now, pointer_payload, item);
            KillTimer(w, 2);
            if (GetCapture() == w) ReleaseCapture();
        } else {
            if (inside && !g->hovered) {
                TRACKMOUSEEVENT tm = { sizeof(tm), TME_LEAVE, w, 0 };
                TrackMouseEvent(&tm);
            }
            mocida_gesture_move(g, x, y, inside, now, pointer_payload, item);
        }
        return 0;
    }
    switch (msg) {
    case WM_MOUSELEAVE:
        mocida_gesture_enter(g, 0, pointer_payload, item);
        return 0;
    case WM_TIMER:
        if (wp == 2) {
            KillTimer(w, 2);
            mocida_gesture_hold(g, GetTickCount64(), pointer_payload, item);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        KillTimer(w, 2);
        mocida_gesture_cancel(g);
        break;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(32649))); /* IDC_HAND */
        return TRUE;
    case WM_NCDESTROY:
        KillTimer(w, 2);
        RemoveWindowSubclass(w, gesture_proc, token);
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

static int win_drive_path(const wchar_t *path) {
    if (!path[0] || !path[1] || !path[2]) return 0;
    if (!wcsncmp(path, L"\\\\?\\", 4)) path += 4; /* extended-length local drive */
    return ((path[0] >= L'a' && path[0] <= L'z') || (path[0] >= L'A' && path[0] <= L'Z')) &&
           path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

static LRESULT CALLBACK file_drop_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR token, DWORD_PTR context) {
    NativeItem *item = (NativeItem *)context;
    NativeHost *host = item->host;
    if (msg == WM_DROPFILES) {
        HDROP drop = (HDROP)wp;
        UINT count = DragQueryFileW(drop, UINT_MAX, NULL, 0);
        if (count > MOCIDA_FILE_DROP_LIMIT) count = MOCIDA_FILE_DROP_LIMIT;
        for (UINT i = 0; i < count && !host->done && !host->dialogActive; ++i) {
            UINT length = DragQueryFileW(drop, i, NULL, 0);
            if (!length || length >= MOCIDA_FILE_DROP_MAX_BYTES) continue;
            wchar_t *wide = (wchar_t *)calloc((size_t)length + 1, sizeof(*wide));
            if (!wide) break;
            if (DragQueryFileW(drop, i, wide, length + 1) == length && win_drive_path(wide)) {
                int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
                if (n > 0 && n <= MOCIDA_FILE_DROP_MAX_BYTES) {
                    char *path = (char *)malloc((size_t)n);
                    if (path && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1,
                            path, n, NULL, NULL) && mocida_native_drop_text(path))
                        pointer_payload(item, 1, path);
                    free(path);
                }
            }
            free(wide);
        }
        DragFinish(drop);
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, file_drop_proc, token);
    return DefSubclassProc(w, msg, wp, lp);
}
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
static void webview_ready(void *data, int value, const char *text) {
    NativeItem *item = (NativeItem *)data;
    if (!(item->host->view->flags & UI_NATIVE_PROBE)) pointer_payload(item, value, text);
}

static LRESULT CALLBACK webview_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                     UINT_PTR token, DWORD_PTR data) {
    NativeItem *item = (NativeItem *)data;
    switch (msg) {
    case WM_SIZE: mocida_win_webview_resize(item->webview); break;
    case WM_SETFOCUS: mocida_win_webview_focus(item->webview); break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, webview_proc, token);
        mocida_win_webview_destroy(item->webview);
        item->webview = NULL;
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}
#endif

static void video_failed(void *data) {
    NativeHost *host = (NativeHost *)data;
    host->failed = 1;
    PostMessageW(host->window, WM_CLOSE, 0, 0);
}
static int add_controls(NativeHost *h, HINSTANCE instance) {
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
        DWORD ex = 0;
        const wchar_t *name;
        switch (c->kind) {
        case UI_NATIVE_SURFACE:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
            break;
        case UI_NATIVE_CANVAS:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE;
            break;
        case UI_NATIVE_RECTANGLE:
            name = L"STATIC";
            style = WS_CHILD; /* geometry only; painted by the parent */
            if (!h->hasShapes) h->shapePaint = mocida_win_paint_create();
            h->hasShapes = 1;
            break;
        case UI_NATIVE_MOUSE_AREA:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | SS_NOTIFY;
            if (composed_view(h) && (c->minimum == 2 || c->minimum == 3 || c->minimum == 7 || c->minimum == 8)) style |= WS_TABSTOP;
            ex = WS_EX_TRANSPARENT;
            break;
        case UI_NATIVE_MATERIAL_REGION:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE;
            break;
        case UI_NATIVE_VIDEO:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS;
            break;
        case UI_NATIVE_IMAGE:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | SS_OWNERDRAW;
            break;
        case UI_NATIVE_TEXT:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | SS_NOPREFIX;
            if (!(c->value & UI_NATIVE_TEXT_WORD_WRAP)) style |= SS_CENTERIMAGE | SS_ENDELLIPSIS;
            if (c->value & UI_NATIVE_TEXT_CENTER) style |= SS_CENTER;
            if (c->value & UI_NATIVE_TEXT_RIGHT) style |= SS_RIGHT;
            break;
        case UI_NATIVE_LINK:
            /* Keep native tab/space and click behavior without requiring a
             * Common Controls v6 activation context for SysLink. */
            name = L"BUTTON";
            style |= BS_OWNERDRAW;
            break;
        case UI_NATIVE_BUTTON:
            name = L"BUTTON";
            style |= BS_PUSHBUTTON;
            break;
        case UI_NATIVE_RADIO:
            name = L"BUTTON";
            style = WS_CHILD | WS_VISIBLE | BS_RADIOBUTTON |
                    (c->maximum & UI_NATIVE_RADIO_DISABLED ? WS_DISABLED : 0) |
                    (c->maximum & UI_NATIVE_RADIO_LINK ? BS_PUSHLIKE : 0);
            break;
        case UI_NATIVE_TOGGLE:
        case UI_NATIVE_CHECKBOX:
            name = L"BUTTON";
            style |= BS_AUTOCHECKBOX;
            break;
        case UI_NATIVE_PROGRESS:
            name = PROGRESS_CLASSW;
            style = WS_CHILD | WS_VISIBLE | PBS_SMOOTH;
            break;
        case UI_NATIVE_SLIDER:
            name = TRACKBAR_CLASSW;
            style |= TBS_HORZ | TBS_NOTICKS | TBS_TRANSPARENTBKGND;
            break;
        case UI_NATIVE_INPUT:
            name = L"EDIT";
            style |= ES_AUTOHSCROLL;
            if (c->value) style |= ES_PASSWORD;
            /* A composed field paints its own surface; the editor only carries text. */
            ex = composed_view(h) ? 0 : WS_EX_CLIENTEDGE;
            if (!c->value) ex |= WS_EX_ACCEPTFILES;
            break;
        case UI_NATIVE_TEXTAREA:
            name = L"EDIT";
            style |= ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | WS_VSCROLL;
            if (c->value == UI_NATIVE_TEXTAREA_NOWRAP) style |= ES_AUTOHSCROLL | WS_HSCROLL;
            ex = WS_EX_CLIENTEDGE;
            break;
        case UI_NATIVE_FILE_DROP:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | WS_BORDER | SS_CENTER | SS_CENTERIMAGE |
                    SS_NOPREFIX | SS_ENDELLIPSIS;
            ex = WS_EX_ACCEPTFILES;
            break;
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
        case UI_NATIVE_WEBVIEW:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPCHILDREN | SS_CENTER | SS_CENTERIMAGE;
            ex = WS_EX_CONTROLPARENT;
            break;
#endif
        case UI_NATIVE_GESTURE:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | SS_NOTIFY;
            break;
        case UI_NATIVE_POPUP:
            name = L"STATIC";
            style = WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | SS_NOTIFY;
            ex = WS_EX_CONTROLPARENT;
            break;
        case UI_NATIVE_SPINNER:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE;
            break;
        case UI_NATIVE_DIALOG:
            name = L"STATIC";
            style = DIALOG_STYLE;
            ex = DIALOG_EX;
            break;
        case UI_NATIVE_SCROLL:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN;
            if (mocida_native_scroll_axes(c) & UI_NATIVE_SCROLL_HORIZONTAL) style |= WS_HSCROLL;
            if (mocida_native_scroll_axes(c) & UI_NATIVE_SCROLL_VERTICAL) style |= WS_VSCROLL;
            ex = WS_EX_CONTROLPARENT;
            break;
        case UI_NATIVE_SEGMENTED:
        case UI_NATIVE_SEGMENTED_SYSTEM_GLASS:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN;
            ex = WS_EX_CONTROLPARENT;
            break;
        case UI_NATIVE_TABS:
        case UI_NATIVE_TABS_DYNAMIC:
            name = WC_TABCONTROLW;
            style |= TCS_SINGLELINE | TCS_FOCUSONBUTTONDOWN;
            break;
        default: return 0;
        }
        const int parent = h->info ? h->info[i].parent : -1;
        HWND owner = parent >= 0 ? h->items[parent].hwnd : h->window;
        const BOOL dialog = c->kind == UI_NATIVE_DIALOG;
        wchar_t *title = dialog ? utf16(c->text) : NULL;
        if (dialog && !title) return 0;
        HWND w = CreateWindowExW(ex, name, title ? title : L"", style, 0, 0, 1, 1, owner,
                                 dialog ? NULL : (HMENU)(INT_PTR)(FIRST_ID + i), instance, NULL);
        free(title);
        if (!w) return 0;
        if (c->kind == UI_NATIVE_SPINNER &&
            (!SetWindowSubclass(w, spinner_proc, (UINT_PTR)7, (DWORD_PTR)h) ||
             !SetTimer(w, 1, 75, NULL))) return 0;
        if (c->kind == UI_NATIVE_POPUP) {
            if (!SetWindowSubclass(w, dialog_proc, (UINT_PTR)3, (DWORD_PTR)h)) return 0;
            SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            for (int j = 0; j < i; ++j) {
                HWND sibling = h->items[j].hwnd;
                if (GetParent(sibling) == h->window)
                    SetWindowLongPtrW(sibling, GWL_STYLE, GetWindowLongPtrW(sibling, GWL_STYLE) | WS_CLIPSIBLINGS);
            }
        }
        if (dialog) {
            h->dialogIndex = i;
            if (styled(h)) {
                BOOL dark = !!(h->view->flags & UI_NATIVE_DARK);
                const DWORD round = 2;
                DwmSetWindowAttribute(w, 20, &dark, sizeof(dark));
                DwmSetWindowAttribute(w, 33, &round, sizeof(round));
            }
            if (!SetWindowSubclass(w, dialog_proc, (UINT_PTR)3, (DWORD_PTR)h)) return 0;
        }
        NativeItem *item = &h->items[i];
        item->hwnd = w;
        item->host = h;
        item->index = i;
        if (c->kind == UI_NATIVE_FILE_DROP &&
            !SetWindowSubclass(w, file_drop_proc, (UINT_PTR)5, (DWORD_PTR)item)) return 0;
#ifdef MOCIDA_NATIVE_WEBVIEW_WIN32
        if (c->kind == UI_NATIVE_WEBVIEW) {
            if (!SetWindowSubclass(w, webview_proc, (UINT_PTR)6, (DWORD_PTR)item)) return 0;
            item->webview = mocida_win_webview_create(w, c->text, webview_ready, item);
            if (!item->webview) return 0;
        }
#endif
        if (c->kind == UI_NATIVE_GESTURE) {
            item->gesture = (MocidaGesture *)calloc(1, sizeof(*item->gesture));
            if (!item->gesture) return 0;
            mocida_gesture_init(item->gesture, c);
            if (!SetWindowSubclass(w, gesture_proc, (UINT_PTR)4, (DWORD_PTR)item)) return 0;
        }
        if (parent >= 0) {
            item->nextSibling = h->items[parent].firstChild;
            h->items[parent].firstChild = item;
        }
        if (c->kind == UI_NATIVE_TEXTAREA) SendMessageW(w, EM_SETLIMITTEXT, 0, 0);
        if (c->kind == UI_NATIVE_VIDEO && !mocida_win_video_attach(w, c,
                !(h->view->flags & (UI_NATIVE_PROBE | UI_NATIVE_HIDDEN)), video_failed, h)) return 0;
        if (c->kind == UI_NATIVE_CANVAS) {
            item->canvas = UIWin32Canvas_Create();
            if (c->minimum == 2 && !(h->view->flags & (UI_NATIVE_HIDDEN | UI_NATIVE_PROBE)) &&
                !SetTimer(w, 2, 16, NULL)) return 0;
            if (!item->canvas || !SetWindowSubclass(w, canvas_proc, (UINT_PTR)3, (DWORD_PTR)item))
                return 0;
        }
        if (c->kind == UI_NATIVE_MOUSE_AREA) {
            h->hasMouseCoordinates |= c->value == UI_NATIVE_MOUSE_COORDINATES;
            if (!SetWindowSubclass(w, mouse_area_proc, (UINT_PTR)3, (DWORD_PTR)item)) return 0;
            SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        if (c->kind == UI_NATIVE_MATERIAL_REGION) {
            item->region = (WinRegion *)calloc(1, sizeof(WinRegion));
            if (!item->region || !SetWindowSubclass(w, region_proc, (UINT_PTR)4, (DWORD_PTR)item)) return 0;
        }
        if (c->kind == UI_NATIVE_SCROLL &&
            !SetWindowSubclass(w, scroll_proc, (UINT_PTR)2, (DWORD_PTR)item)) return 0;
        if (mocida_native_is_segmented(c->kind) && !add_segments(item, instance)) return 0;
        if (((composed_view(h) && (c->kind == UI_NATIVE_BUTTON || c->kind == UI_NATIVE_INPUT)) ||
             parent >= 0 || mocida_native_is_tabs(c->kind) || c->kind == UI_NATIVE_RADIO || c->kind == UI_NATIVE_LINK ||
             (c->kind == UI_NATIVE_INPUT && (c->maximum || c->assetPath)) ||
             (c->kind == UI_NATIVE_TEXTAREA && c->maximum)) &&
            !SetWindowSubclass(w, tree_keys, (UINT_PTR)2, (DWORD_PTR)item)) return 0;
        if (h->paint &&
            c->kind != UI_NATIVE_LINK && c->kind != UI_NATIVE_TEXT && c->kind != UI_NATIVE_IMAGE &&
            c->kind != UI_NATIVE_SURFACE && c->kind != UI_NATIVE_VIDEO &&
            c->kind != UI_NATIVE_POPUP && c->kind != UI_NATIVE_SPINNER &&
            c->kind != UI_NATIVE_SCROLL && !dialog &&
            c->kind != UI_NATIVE_RECTANGLE && c->kind != UI_NATIVE_MOUSE_AREA &&
            c->kind != UI_NATIVE_CANVAS && c->kind != UI_NATIVE_MATERIAL_REGION &&
            c->kind != UI_NATIVE_GESTURE && c->kind != UI_NATIVE_FILE_DROP && c->kind != UI_NATIVE_WEBVIEW &&
            !mocida_native_is_segmented(c->kind) &&
            !SetWindowSubclass(w, themed_control, (UINT_PTR)1, (DWORD_PTR)item)) {
            /* Continue fully native using the stock paints. Earlier
             * subclasses also stop painting when the atlas is gone. */
            mocida_win_paint_destroy(h->paint);
            h->paint = NULL;
        }
        if (c->kind == UI_NATIVE_SLIDER) {
            SendMessageW(w, TBM_SETRANGEMIN, FALSE, c->minimum);
            SendMessageW(w, TBM_SETRANGEMAX, TRUE, c->maximum);
        } else if (c->kind == UI_NATIVE_PROGRESS) {
            SendMessageW(w, PBM_SETRANGE32, (WPARAM)(INT_PTR)c->minimum, (LPARAM)c->maximum);
        } else if (mocida_native_is_tabs(c->kind) && !sync_tab_items(w, &h->info[i])) {
            return 0;
        }
    }
    if (composed_view(h)) {
        for (int i = 0; i < h->view->count; ++i)
            SetWindowPos(h->items[i].hwnd, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (!update_fonts(h)) return 0;
    sync_controls(h);
    return !h->failed;
}

int mocida_native_platform_run(const UINativeView *view, const UINativeContainerInfo *info,
                               const UINativeSurface *surface,
                               const UINativeCanvasBinding *canvases) {
    NativeHost h = {0};
    h.options = pendingOptions;
    UINative_Win32WindowOptions(0, 0, 0);
    UINative_Win32ContentZoom(0);
    h.dialogIndex = -1;
    int result = UI_NATIVE_UNAVAILABLE;
    HINSTANCE instance = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX common = { sizeof(common), ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_TAB_CLASSES };
    if (!InitCommonControlsEx(&common)) return result;
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = host_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); /* IDC_ARROW */
    /* Hosts can embed a standard application icon without a separate asset file. */
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    wc.lpszClassName = CLASS_NAME;
    if (!RegisterClassExW(&wc)) return result;
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    h.view = view;
    h.info = info;
    h.surface = surface;
    h.canvases = canvases;
    h.palette = UIAppearance_GetPalette(view->flags & UI_NATIVE_DARK);
    if (!UIAppearance_UsesSystem()) {
        h.editBrush = CreateSolidBrush(mocida_win_color(h.palette.surface));
        h.disabledBrush = CreateSolidBrush(mocida_win_color(h.palette.disabledBackground));
        if (h.editBrush && h.disabledBrush) h.paint = mocida_win_paint_create();
    }
    h.dpi = GetDpiForSystem();
    if (!h.dpi) h.dpi = 96;
    h.monitorDpi = h.dpi;
    h.items = (NativeItem *)calloc((size_t)view->count, sizeof(NativeItem));
    wchar_t *title = utf16(view->title);
    if (!h.items || !title) goto cleanup;
    for (int i = 0; i < view->count; ++i) {
        if (view->fontCount || view->controls[i].fontFamily || view->controls[i].kind == UI_NATIVE_IMAGE) {
            h.assets = mocida_win_load_assets(view);
            if (!h.assets) goto cleanup;
            break;
        }
    }
    RECT r = frame(&h, view->width, view->height);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (h.options.customTitlebar) {
        RECT work = {0};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        x = work.left + max(0, (work.right - work.left - (r.right - r.left)) / 2);
        y = work.top + max(0, (work.bottom - work.top - (r.bottom - r.top)) / 2);
    }
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, CLASS_NAME, title,
                         window_style(&h) | WS_CLIPCHILDREN, x, y,
                         r.right - r.left, r.bottom - r.top, NULL, NULL, instance, &h))
        goto cleanup;
    UINT dpi = GetDpiForWindow(h.window);
    if (dpi && dpi != h.dpi) {
        h.dpi = h.monitorDpi = dpi;
        r = frame(&h, view->width, view->height);
        SetWindowPos(h.window, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    refresh_tile(&h);
    if (!add_controls(&h, instance)) goto cleanup;
    if (view->onPoll && !(view->flags & UI_NATIVE_PROBE) &&
        !SetTimer(h.window, WATCH_TIMER, 200, NULL)) goto cleanup;
    /* Allocate before any app callback so auto can fall back safely. */
    if (surface) {
        place(&h, surface->index, 0, 0);
        h.surfaceAttached = surface->onAttach(surface->userData, UI_NATIVE_SURFACE_HWND,
                                              h.items[surface->index].hwnd);
        if (!h.surfaceAttached || !resize_surface(&h)) goto cleanup;
        if (view->controls[surface->index].minimum == 2 &&
            !(view->flags & (UI_NATIVE_HIDDEN | UI_NATIVE_PROBE)) &&
            !SetTimer(h.window, 3, 16, NULL)) goto cleanup;
    }
    h.ready = 1;
    runningWindow = h.window;
    if (view->onPoll && !(view->flags & UI_NATIVE_PROBE)) pollWindow = h.window;
    if (acrylicWanted) UINative_WindowAcrylic();
    layout(&h);
    sync_modal(&h);
    if (view->flags & UI_NATIVE_PROBE) {
        for (int i = 0; i < view->count; ++i) {
            if (view->controls[i].kind == UI_NATIVE_BUTTON && !view->controls[i].value &&
                !mocida_native_hidden_popup(view, info, i) &&
                (h.dialogIndex < 0 || (info[i].parent == h.dialogIndex) == h.dialogActive)) {
                SendMessageW(h.items[i].hwnd, BM_CLICK, 0, 0);
                break;
            }
        }
        /* A hidden probe receives no WM_PAINT. Exercise the real Canvas
         * callback after dispatch, including reactive Scene3D captions. */
        for (int i = 0; i < view->count && !h.failed; ++i) {
            if (view->controls[i].kind != UI_NATIVE_CANVAS) continue;
            HWND child = h.items[i].hwnd;
            RECT r;
            if (!GetClientRect(child, &r) || r.right < 1 || r.bottom < 1 ||
                (uint64_t)r.right * r.bottom > 16777216u) {
                h.failed = 1;
                break;
            }
            HDC dc = CreateCompatibleDC(NULL);
            HBITMAP bitmap = CreateBitmap(r.right, r.bottom, 1, 32, NULL);
            HGDIOBJ old = dc && bitmap ? SelectObject(dc, bitmap) : NULL;
            if (!old || old == HGDI_ERROR || !SendMessageW(child, WM_PRINTCLIENT, (WPARAM)dc, 0))
                h.failed = 1;
            if (old && old != HGDI_ERROR) SelectObject(dc, old);
            if (bitmap) DeleteObject(bitmap);
            if (dc) DeleteDC(dc);
        }
    } else {
        if (!(view->flags & UI_NATIVE_HIDDEN)) {
            if (composed_view(&h)) {
                for (int i = 1; i < view->count; ++i) {
                    const UINativeControl *c = &view->controls[i];
                    if (composed_move_target(c)) {
                        SetTimer(h.items[0].hwnd, 3, 16, NULL);
                        break;
                    }
                }
            }
            ShowWindow(h.window, SW_SHOWNORMAL);
            UpdateWindow(h.window);
            if (!resize_surface(&h)) h.failed = 1;
            HWND first = GetNextDlgTabItem(h.window, NULL, FALSE);
            if (first && !h.dialogActive) SetFocus(first);
            sync_modal(&h);
        }
        while (!h.done && !h.failed) {
            MSG msg;
            BOOL read = GetMessageW(&msg, NULL, 0, 0);
            if (read <= 0) {
                if (read == 0) PostQuitMessage((int)msg.wParam);
                else h.failed = 1;
                break;
            }
            if (h.placeLate && msg.message >= WM_MOUSEFIRST && msg.message <= WM_MOUSELAST &&
                msg.message != WM_MOUSEWHEEL && msg.message != WM_MOUSEHWHEEL && !steer_pointer(&h, &msg)) continue;
            if (info && (msg.message == WM_MOUSEWHEEL || msg.message == WM_MOUSEHWHEEL)) {
                const POINT screen = {GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)};
                if (composed_view(&h) && view->count > 1 && view->controls[1].kind == UI_NATIVE_MOUSE_AREA &&
                    view->controls[1].minimum == 1 && msg.message == WM_MOUSEWHEEL) {
                    POINT pt = screen;
                    ScreenToClient(h.window, &pt);
                    /* A burst of touchpad samples can add up to a full detent.
                     * Preserve the input mode and never merge different targets,
                     * modifiers or directions into the first sample. */
                    int delta = GET_WHEEL_DELTA_WPARAM(msg.wParam);
                    const int precise = delta > -WHEEL_DELTA && delta < WHEEL_DELTA;
                    MSG next;
                    while (delta > -32000 && delta < 32000 &&
                           PeekMessageW(&next, msg.hwnd, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_NOREMOVE)) {
                        const int step = GET_WHEEL_DELTA_WPARAM(next.wParam);
                        if (next.message != WM_MOUSEWHEEL || next.hwnd != msg.hwnd || next.lParam != msg.lParam ||
                            LOWORD(next.wParam) != LOWORD(msg.wParam) || (step < 0) != (delta < 0) ||
                            (step > -WHEEL_DELTA && step < WHEEL_DELTA) != precise)
                            break;
                        if (!PeekMessageW(&next, msg.hwnd, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_REMOVE)) break;
                        delta += GET_WHEEL_DELTA_WPARAM(next.wParam);
                    }
                    char payload[64];
                    snprintf(payload, sizeof(payload), precise ? "%d,%d,%d,1" : "%d,%d,%d",
                        MulDiv(pt.x, 96, h.dpi), MulDiv(pt.y, 96, h.dpi), -delta);
                    pointer_payload(&h.items[1], 9, payload);
                    /* pointer_payload already synchronized and invalidated the canvas.
                     * Present it now, before the next batch of wheel events. */
                    HWND canvas = h.items[0].hwnd;
                    if (!h.done && !h.failed && GetUpdateRect(canvas, NULL, FALSE) && IsWindowVisible(canvas))
                        UpdateWindow(canvas);
                    continue;
                }
                NativeItem *item = find_viewport(&h, WindowFromPoint(screen));
                if (item) {
                    const int delta = GET_WHEEL_DELTA_WPARAM(msg.wParam);
                    const int axis = msg.message == WM_MOUSEHWHEEL ||
                                     (GET_KEYSTATE_WPARAM(msg.wParam) & MK_SHIFT) ? SB_HORZ : SB_VERT;
                    scroll_wheel(item, axis, msg.message == WM_MOUSEHWHEEL ? delta : -delta);
                    continue;
                }
            }
            if (composed_view(&h) && view->controls[0].maximum == UI_NATIVE_CANVAS_KEYS &&
                !h.dialogActive && (msg.hwnd == h.window || msg.hwnd == h.items[0].hwnd ||
                (view->count > 1 && view->controls[1].kind == UI_NATIVE_MOUSE_AREA &&
                 msg.hwnd == h.items[1].hwnd)) &&
                (msg.message == WM_KEYDOWN || msg.message == WM_CHAR)) {
                char payload[64];
                if (msg.message == WM_KEYDOWN) {
                    snprintf(payload, sizeof(payload), "%u,%d,%d", (unsigned)msg.wParam,
                             GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0);
                    TranslateMessage(&msg);
                    pointer_payload(&h.items[0], UI_NATIVE_CANVAS_KEY, payload);
                } else {
                    snprintf(payload, sizeof(payload), "%u", (unsigned)msg.wParam);
                    pointer_payload(&h.items[0], UI_NATIVE_CANVAS_CHAR, payload);
                }
                continue;
            }
            if (composed_view(&h) && !h.dialogActive && msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                /* Before any control sees it. Holding the key closes one thing, not all of them. */
                if (!(msg.lParam & (1L << 30))) pointer_payload(&h.items[0], UI_NATIVE_CANVAS_ESCAPE, NULL);
                continue;
            }
            HWND keyWindow = h.dialogActive ? h.items[h.dialogIndex].hwnd : h.window;
            if (!IsDialogMessageW(keyWindow, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
    result = h.failed ? UI_NATIVE_ERROR : UI_NATIVE_COMPLETE;
cleanup:
    h.ready = 0;
    if (h.window) drop_release(h.window);
    if (runningWindow == h.window) runningWindow = NULL;
    if (pollWindow == h.window) pollWindow = NULL;
    if (h.surfaceAttached) surface->onDetach(surface->userData);
    if (h.dialogIndex >= 0) DestroyWindow(h.items[h.dialogIndex].hwnd);
    if (h.window) DestroyWindow(h.window);
    drop_under(&h);
    if (h.items) {
        for (int i = 0; i < view->count; ++i) {
            if (h.items[i].font) DeleteObject(h.items[i].font);
            free(h.items[i].lastText);
            free(h.items[i].label);
            free(h.items[i].segments);
            UIWin32Canvas_Destroy(h.items[i].canvas);
            drop_region(h.items[i].region);
            if (h.items[i].brush) DeleteObject(h.items[i].brush);
            mocida_native_region_drop(&h.items[i].pane);
            free(h.items[i].gesture);
        }
    }
    mocida_win_drop_assets(h.assets);
    mocida_win_paint_destroy(h.paint);
    mocida_win_paint_destroy(h.shapePaint);
    if (h.editBrush) DeleteObject(h.editBrush);
    if (h.disabledBrush) DeleteObject(h.disabledBrush);
    free(h.items);
    free(title);
    if (previous) SetThreadDpiAwarenessContext(previous);
    UnregisterClassW(CLASS_NAME, instance);
    return result;
}

/* Open-file picker. The dialog runs on its own STA thread so the UI thread keeps
 * painting without re-entering the host from inside an input event; the owner
 * window is disabled while it is shown, exactly as with a modal call. */
#include <shobjidl.h>

static volatile LONG pick_state; /* 0 idle, 1 open, 2 chosen, 3 cancelled */
static char pick_path[32768];
static wchar_t pick_label[256];
static wchar_t pick_pattern[512];
static HWND pick_owner;
static int pick_many;

/* Several paths travel in one string, apart by '|', which no Windows name may
 * hold. A path that does not fit whole is left out. */
static int join_path(char *all, size_t capacity, const wchar_t *wide) {
    const size_t used = strlen(all);
    const size_t gap = used ? 1 : 0;
    if (used + gap + 1 >= capacity) return 0;
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, all + used + gap,
                            (int)(capacity - used - gap), NULL, NULL) <= 0) {
        all[used] = 0;
        return 0;
    }
    if (gap) all[used] = '|';
    return 1;
}

static int pick_item(IShellItem *item) {
    PWSTR wide = NULL;
    if (FAILED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &wide))) return 0;
    const int kept = join_path(pick_path, sizeof(pick_path), wide);
    CoTaskMemFree(wide);
    return kept;
}

static DWORD WINAPI pick_thread(LPVOID unused) {
    (void)unused;
    LONG result = 3;
    if (SUCCEEDED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        IFileOpenDialog *d = NULL;
        if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                       &IID_IFileOpenDialog, (void **)&d))) {
            if (pick_pattern[0]) {
                COMDLG_FILTERSPEC spec[2] = {{pick_label, pick_pattern}, {L"*.*", L"*.*"}};
                d->lpVtbl->SetFileTypes(d, 2, spec);
            }
            FILEOPENDIALOGOPTIONS options = 0;
            d->lpVtbl->GetOptions(d, &options);
            d->lpVtbl->SetOptions(d, options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
                                         (pick_many ? FOS_ALLOWMULTISELECT : 0));
            IShellItemArray *all = NULL;
            if (SUCCEEDED(d->lpVtbl->Show(d, pick_owner)) && SUCCEEDED(d->lpVtbl->GetResults(d, &all))) {
                DWORD count = 0;
                all->lpVtbl->GetCount(all, &count);
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem *item = NULL;
                    if (FAILED(all->lpVtbl->GetItemAt(all, i, &item))) continue;
                    if (pick_item(item)) result = 2;
                    item->lpVtbl->Release(item);
                }
                all->lpVtbl->Release(all);
            }
            d->lpVtbl->Release(d);
        }
        CoUninitialize();
    }
    InterlockedExchange(&pick_state, result);
    if (pick_owner) PostMessageW(pick_owner, WM_NULL, 0, 0);
    return 0;
}

int UINative_OpenFileBegin(const char *filter) { return UINative_OpenFilesBegin(filter, 0); }

int UINative_OpenFilesBegin(const char *filter, int32_t many) {
    if (InterlockedCompareExchange(&pick_state, 1, 0) != 0) return 0;
    pick_many = many != 0;
    pick_label[0] = pick_pattern[0] = 0;
    pick_path[0] = 0;
    if (filter && *filter) {
        const char *bar = strchr(filter, '|');
        const char *pattern = bar ? bar + 1 : filter;
        int n = bar ? (int)(bar - filter) : (int)strlen(filter);
        int w = n > 0 ? MultiByteToWideChar(CP_UTF8, 0, filter, n, pick_label, 255) : 0;
        pick_label[w > 0 ? w : 0] = 0;
        if (!MultiByteToWideChar(CP_UTF8, 0, pattern, -1, pick_pattern, 511)) pick_pattern[0] = 0;
        if (!pick_label[0]) wcscpy(pick_label, pick_pattern);
    }
    pick_owner = GetActiveWindow();
    HANDLE thread = CreateThread(NULL, 0, pick_thread, NULL, 0, NULL);
    if (!thread) {
        InterlockedExchange(&pick_state, 0);
        return 0;
    }
    CloseHandle(thread);
    return 1;
}

int UINative_OpenFilePoll(char *out, int32_t capacity) {
    LONG state = InterlockedCompareExchange(&pick_state, 0, 0);
    if (state == 1) return 0;
    if (state == 0) return -1;
    int result = -1;
    size_t n = strlen(pick_path);
    if (state == 2 && out && capacity > 0 && n < (size_t)capacity) {
        memcpy(out, pick_path, n + 1);
        result = 1;
    }
    InterlockedExchange(&pick_state, 0);
    return result;
}

/* Files that reach the window without a dialog: dropped on it, or pasted into a
 * text field. UI thread only; the view takes them on its next poll. */
static char incoming_files[32768];
static int accept_files;

static int incoming_add(const wchar_t *path) {
    return win_drive_path(path) && join_path(incoming_files, sizeof(incoming_files), path);
}

static int incoming_drop(HDROP drop) {
    int kept = 0;
    const UINT count = DragQueryFileW(drop, UINT_MAX, NULL, 0);
    for (UINT i = 0; i < count && i < MOCIDA_FILE_DROP_LIMIT; ++i) {
        const UINT length = DragQueryFileW(drop, i, NULL, 0);
        wchar_t *wide = length && length < MOCIDA_FILE_DROP_MAX_BYTES
            ? (wchar_t *)calloc((size_t)length + 1, sizeof(*wide)) : NULL;
        if (wide && DragQueryFileW(drop, i, wide, length + 1) == length) kept += incoming_add(wide);
        free(wide);
    }
    if (kept) UINative_RequestPoll();
    return kept;
}

/* A copied picture (a screenshot, say) has no file yet: it becomes a .bmp in the
 * temporary folder. */
static int incoming_picture(HANDLE dib) {
    const SIZE_T size = GlobalSize(dib);
    const BITMAPINFOHEADER *head = size > sizeof(*head) ? (const BITMAPINFOHEADER *)GlobalLock(dib) : NULL;
    if (!head) return 0;
    int kept = 0;
    SIZE_T colors = head->biClrUsed;
    if (!colors && head->biBitCount <= 8) colors = (SIZE_T)1 << head->biBitCount;
    SIZE_T bits = head->biSize + colors * sizeof(RGBQUAD);
    if (head->biCompression == BI_BITFIELDS && head->biSize == sizeof(*head)) bits += 3 * sizeof(DWORD);
    wchar_t folder[MAX_PATH], path[MAX_PATH + 48];
    const DWORD n = GetTempPathW(MAX_PATH, folder);
    if (head->biSize >= sizeof(*head) && bits < size && size < 0x7fffff00 && n && n < MAX_PATH) {
        wsprintfW(path, L"%sColado-%u-%u.bmp", folder, (unsigned)GetCurrentProcessId(), (unsigned)GetTickCount());
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            BITMAPFILEHEADER lead = {0};
            lead.bfType = 0x4d42;
            lead.bfSize = (DWORD)(sizeof(lead) + size);
            lead.bfOffBits = (DWORD)(sizeof(lead) + bits);
            DWORD a = 0, b = 0;
            const int whole = WriteFile(file, &lead, sizeof(lead), &a, NULL) &&
                WriteFile(file, head, (DWORD)size, &b, NULL) && a == sizeof(lead) && b == size;
            CloseHandle(file);
            if (whole) kept = incoming_add(path);
            if (!kept) DeleteFileW(path);
        }
    }
    GlobalUnlock(dib);
    if (kept) UINative_RequestPoll();
    return kept;
}

/* 1 when the clipboard held files or a picture and they went to the view. */
static int incoming_paste(HWND owner) {
    if (!accept_files) return 0;
    const int files = IsClipboardFormatAvailable(CF_HDROP);
    if (!files && (IsClipboardFormatAvailable(CF_UNICODETEXT) || !IsClipboardFormatAvailable(CF_DIB))) return 0;
    if (!OpenClipboard(owner)) return 0;
    HANDLE data = GetClipboardData(files ? CF_HDROP : CF_DIB);
    const int kept = data ? (files ? incoming_drop((HDROP)data) : incoming_picture(data)) : 0;
    CloseClipboard();
    return kept > 0;
}

/* Files dragged over the window. WM_DROPFILES only tells of the drop, so the window
 * is an OLE drop target; where that fails it still takes the drop the old way. */
static int dragged_files;
static HWND drop_window;

static UINT dragged_count(IDataObject *data) {
    FORMATETC want = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM held;
    if (!data || FAILED(data->lpVtbl->GetData(data, &want, &held))) return 0;
    const UINT count = DragQueryFileW((HDROP)held.hGlobal, UINT_MAX, NULL, 0);
    ReleaseStgMedium(&held);
    return count;
}

static void dragged_set(UINT count) {
    const int now = (int)(count < 9999 ? count : 9999);
    if (now == dragged_files) return;
    dragged_files = now;
    UINative_RequestPoll();
}

static HRESULT STDMETHODCALLTYPE drop_query(IDropTarget *self, REFIID id, void **out) {
    static const IID unknown = { 0x00000000, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
    static const IID target = { 0x00000122, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
    *out = IsEqualIID(id, &unknown) || IsEqualIID(id, &target) ? self : NULL;
    return *out ? S_OK : E_NOINTERFACE;
}

/* One object for the process: its count does not matter. */
static ULONG STDMETHODCALLTYPE drop_count(IDropTarget *self) { (void)self; return 1; }

static HRESULT STDMETHODCALLTYPE drop_enter(IDropTarget *self, IDataObject *data, DWORD keys, POINTL at, DWORD *effect) {
    (void)self; (void)keys; (void)at;
    dragged_set(dragged_count(data));
    *effect &= dragged_files ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_over(IDropTarget *self, DWORD keys, POINTL at, DWORD *effect) {
    (void)self; (void)keys; (void)at;
    *effect &= dragged_files ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_leave(IDropTarget *self) {
    (void)self;
    dragged_set(0);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_done(IDropTarget *self, IDataObject *data, DWORD keys, POINTL at, DWORD *effect) {
    FORMATETC want = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM held;
    int kept = 0;
    (void)self; (void)keys; (void)at;
    if (SUCCEEDED(data->lpVtbl->GetData(data, &want, &held))) {
        kept = incoming_drop((HDROP)held.hGlobal);
        ReleaseStgMedium(&held);
    }
    dragged_set(0);
    *effect &= kept ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

static IDropTargetVtbl drop_calls = {
    drop_query, drop_count, drop_count, drop_enter, drop_over, drop_leave, drop_done
};
static IDropTarget drop_target = { &drop_calls };

static void drop_release(HWND window) {
    if (!drop_window || drop_window != window) return;
    RevokeDragDrop(drop_window);
    OleUninitialize();
    drop_window = NULL;
    dragged_files = 0;
}

void UINative_AcceptFiles(int32_t on) {
    accept_files = on != 0;
    if (!runningWindow) return;
    if (!on) {
        drop_release(runningWindow);
        DragAcceptFiles(runningWindow, FALSE);
        return;
    }
    if (drop_window == runningWindow) return;
    if (SUCCEEDED(OleInitialize(NULL))) {
        if (SUCCEEDED(RegisterDragDrop(runningWindow, &drop_target))) {
            drop_window = runningWindow;
            return;
        }
        OleUninitialize();
    }
    DragAcceptFiles(runningWindow, TRUE);
}

int UINative_DraggedFiles(void) { return dragged_files; }

int UINative_TakeIncomingFiles(char *out, int32_t capacity) {
    const size_t n = strlen(incoming_files);
    if (!n) return 0;
    const int fits = out && capacity > 0 && n < (size_t)capacity;
    if (fits) memcpy(out, incoming_files, n + 1);
    incoming_files[0] = 0;
    return fits;
}
