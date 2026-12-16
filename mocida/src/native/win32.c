/* Real OS controls, not an SDL window embedding child handles. This host is
 * also compiled by the standalone CMake project without any SDL headers. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include "platform.h"
#include "win32_assets.h"

enum { FIRST_ID = 100, TILE = 64, WATCH_TIMER = 1 };
static const wchar_t CLASS_NAME[] = L"Mocida.Native.Controls.v1";

typedef struct {
    HWND hwnd;
    HFONT font;
    char *lastText;
} NativeItem;

typedef struct {
    const UINativeView *view;
    HWND window;
    UINT dpi;
    NativeItem *items;
    NativeAssets *assets;
    int ready, syncing, failed, done, highContrast;
    BITMAPINFO bitmap;
    uint32_t tile[TILE * TILE];
} NativeHost;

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

static int pixels(const NativeHost *h, int value) {
    return MulDiv(value, (int)h->dpi, 96);
}

static RECT frame(const NativeHost *h, int width, int height) {
    RECT r = {0, 0, pixels(h, width), pixels(h, height)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_CONTROLPARENT, h->dpi);
    return r;
}

static void refresh_tile(NativeHost *h) {
    HIGHCONTRASTW contrast = {0};
    contrast.cbSize = sizeof(contrast);
    h->highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                      (contrast.dwFlags & HCF_HIGHCONTRASTON);
    const int reduced = mocida_native_reduce();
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
}

static void paint_backdrop(NativeHost *h, HDC dc, HWND child) {
    RECT area;
    GetClientRect(h->window, &area);
    if (h->highContrast) {
        if (child) GetClientRect(child, &area);
        FillRect(dc, &area, GetSysColorBrush(COLOR_WINDOW));
        return;
    }
    POINT origin = {0, 0};
    if (child) MapWindowPoints(h->window, child, &origin, 1);
    int saved = SaveDC(dc);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchDIBits(dc, origin.x, origin.y, area.right, area.bottom,
                  0, 0, TILE, TILE, h->tile, &h->bitmap, DIB_RGB_COLORS, SRCCOPY);
    if (saved) RestoreDC(dc, saved);
}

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

static HFONT control_font(NativeAssets *assets, int index, const UINativeControl *c, UINT dpi) {
    const wchar_t *family = c->fontFamily ? mocida_win_family(assets, index) : L"Segoe UI";
    HFONT font = CreateFontW(-MulDiv(c->fontSize ? c->fontSize : 15, (int)dpi, 96), 0, 0, 0,
                             c->bold ? FW_BOLD : FW_NORMAL, c->italic != 0, 0, 0, DEFAULT_CHARSET,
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
        if (!c->fontFamily || c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_SLIDER) continue;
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
        if (c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_SLIDER) continue;
        HFONT font = control_font(h->assets, i, c, h->dpi);
        if (!font) return 0;
        SendMessageW(item->hwnd, WM_SETFONT, (WPARAM)font, FALSE);
        if (item->font) DeleteObject(item->font);
        item->font = font;
        if (c->kind == UI_NATIVE_INPUT) {
            int space = pixels(h, 7);
            SendMessageW(item->hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(space, space));
        }
    }
    return 1;
}

static void layout(NativeHost *h) {
    RECT bounds;
    GetClientRect(h->window, &bounds);
    if (bounds.right <= 0 || bounds.bottom <= 0) return;
    if (h->view->onLayout)
        h->view->onLayout(h->view->userData, MulDiv(bounds.right, 96, h->dpi),
                          MulDiv(bounds.bottom, 96, h->dpi));
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        SetWindowPos(h->items[i].hwnd, NULL, pixels(h, c->x), pixels(h, c->y),
                     pixels(h, c->width), pixels(h, c->height),
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
    }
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
    /* Sending WM_SETTEXT on every edit would reset caret, IME and undo. */
    char *current = kind == UI_NATIVE_INPUT ? input_text(item->hwnd) : NULL;
    if (!current || strcmp(current, s) != 0) {
        wchar_t *w = kind == UI_NATIVE_BUTTON || kind == UI_NATIVE_TOGGLE ? button_label(s) : utf16(s);
        int ok = w && SetWindowTextW(item->hwnd, w);
        free(w);
        if (!ok) {
            free(copy);
            free(current);
            return 0;
        }
    }
    free(current);
    free(item->lastText);
    item->lastText = copy;
    return 1;
}

static void sync_controls(NativeHost *h) {
    h->syncing = 1;
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        NativeItem *item = &h->items[i];
        HWND w = item->hwnd;
        if (c->kind == UI_NATIVE_IMAGE) continue;
        if (!sync_text(item, c->text, c->kind)) {
            h->failed = 1;
            break;
        }
        if (c->kind == UI_NATIVE_TOGGLE) {
            WPARAM value = c->value ? BST_CHECKED : BST_UNCHECKED;
            if ((WPARAM)SendMessageW(w, BM_GETCHECK, 0, 0) != value)
                SendMessageW(w, BM_SETCHECK, value, 0);
        } else if (c->kind == UI_NATIVE_SLIDER &&
                   (int)SendMessageW(w, TBM_GETPOS, 0, 0) != c->value) {
            SendMessageW(w, TBM_SETPOS, TRUE, c->value);
        }
    }
    h->syncing = 0;
}

static void dispatch(NativeHost *h, HWND w, int code) {
    if (!h->ready || h->syncing || h->done || h->failed || !w) return;
    int index = GetDlgCtrlID(w) - FIRST_ID;
    if (index < 0 || index >= h->view->count || h->items[index].hwnd != w) return;
    UINativeControl *c = &h->view->controls[index];
    int value = 1;
    char *text = NULL;
    if (c->kind == UI_NATIVE_TOGGLE && code == BN_CLICKED) {
        value = SendMessageW(w, BM_GETCHECK, 0, 0) == BST_CHECKED;
        c->value = value;
    } else if (c->kind == UI_NATIVE_SLIDER && code == -1) {
        value = (int)SendMessageW(w, TBM_GETPOS, 0, 0);
        if (value == c->value) return;
        c->value = value;
    } else if (c->kind == UI_NATIVE_INPUT && code == EN_CHANGE) {
        text = input_text(w);
        if (!text) {
            h->failed = 1;
            return;
        }
        value = 0;
    } else if (c->kind != UI_NATIVE_BUTTON || code != BN_CLICKED) {
        return;
    }
    h->syncing = 1;
    if (h->view->onEvent && h->view->onEvent(h->view->userData, index, value, text)) h->done = 1;
    h->syncing = 0;
    if (!h->done && h->view->onEvent) sync_controls(h);
    free(text);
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
    case WM_COMMAND:
        if (lp) dispatch(h, (HWND)lp, HIWORD(wp));
        else if (LOWORD(wp) == IDCANCEL) h->done = 1;
        return 0;
    case WM_HSCROLL:
        dispatch(h, (HWND)lp, -1);
        return 0;
    case WM_TIMER:
        if (wp == WATCH_TIMER && h->view->onPoll && h->view->onPoll(h->view->userData)) h->done = 1;
        return 0;
    case WM_SIZE:
        if (h->ready && wp != SIZE_MINIMIZED) layout(h);
        return 0;
    case WM_DPICHANGED: {
        h->dpi = LOWORD(wp);
        if (h->ready && !update_fonts(h)) h->failed = 1;
        const RECT *r = (const RECT *)lp;
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        if (h->ready) layout(h);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *info = (MINMAXINFO *)lp;
        RECT min = frame(h, h->view->minWidth, h->view->minHeight);
        if (h->view->minWidth) info->ptMinTrackSize.x = min.right - min.left;
        if (h->view->minHeight) info->ptMinTrackSize.y = min.bottom - min.top;
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        if (h->ready) {
            refresh_tile(h);
            RedrawWindow(window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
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
        if (!draw || draw->CtlType != ODT_STATIC || draw->CtlID < FIRST_ID) break;
        UINT index = draw->CtlID - FIRST_ID;
        if (index >= (UINT)h->view->count || h->view->controls[index].kind != UI_NATIVE_IMAGE ||
            draw->hwndItem != h->items[index].hwnd) break;
        paint_backdrop(h, draw->hDC, draw->hwndItem);
        if (!mocida_win_draw_image(h->assets, (int)index, draw->hDC, &draw->rcItem, h->dpi)) h->failed = 1;
        return TRUE;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        if (h->highContrast) break;
        HDC dc = (HDC)wp;
        paint_backdrop(h, dc, (HWND)lp);
        SetBkMode(dc, TRANSPARENT);
        COLORREF textColor = h->view->flags & UI_NATIVE_DARK ? RGB(241, 245, 251) : RGB(23, 37, 59);
        int index = GetDlgCtrlID((HWND)lp) - FIRST_ID;
        if (index >= 0 && index < h->view->count && h->items[index].hwnd == (HWND)lp) {
            uint32_t rgb = h->view->controls[index].textColor;
            if (rgb) textColor = RGB(rgb >> 16, rgb >> 8, rgb);
        }
        SetTextColor(dc, textColor);
        return (LRESULT)GetStockObject(NULL_BRUSH);
    }
    case WM_CLOSE:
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

static int add_controls(NativeHost *h, HINSTANCE instance) {
    for (int i = 0; i < h->view->count; ++i) {
        const UINativeControl *c = &h->view->controls[i];
        DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
        DWORD ex = 0;
        const wchar_t *name;
        switch (c->kind) {
        case UI_NATIVE_IMAGE:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | SS_OWNERDRAW;
            break;
        case UI_NATIVE_TEXT:
            name = L"STATIC";
            style = WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS;
            break;
        case UI_NATIVE_BUTTON:
            name = L"BUTTON";
            style |= BS_PUSHBUTTON;
            break;
        case UI_NATIVE_TOGGLE:
            name = L"BUTTON";
            style |= BS_AUTOCHECKBOX;
            break;
        case UI_NATIVE_SLIDER:
            name = TRACKBAR_CLASSW;
            style |= TBS_HORZ | TBS_NOTICKS | TBS_TRANSPARENTBKGND;
            break;
        case UI_NATIVE_INPUT:
            name = L"EDIT";
            style |= ES_AUTOHSCROLL;
            ex = WS_EX_CLIENTEDGE;
            break;
        default: return 0;
        }
        HWND w = CreateWindowExW(ex, name, L"", style, 0, 0, 1, 1, h->window,
                                 (HMENU)(INT_PTR)(FIRST_ID + i), instance, NULL);
        if (!w) return 0;
        h->items[i].hwnd = w;
        if (c->kind == UI_NATIVE_SLIDER) {
            SendMessageW(w, TBM_SETRANGEMIN, FALSE, c->minimum);
            SendMessageW(w, TBM_SETRANGEMAX, TRUE, c->maximum);
        }
    }
    if (!update_fonts(h)) return 0;
    sync_controls(h);
    return !h->failed;
}

int mocida_native_platform_run(const UINativeView *view) {
    NativeHost h = {0};
    int result = UI_NATIVE_UNAVAILABLE;
    HINSTANCE instance = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX common = { sizeof(common), ICC_BAR_CLASSES };
    if (!InitCommonControlsEx(&common)) return result;
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = host_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); /* IDC_ARROW */
    wc.lpszClassName = CLASS_NAME;
    if (!RegisterClassExW(&wc)) return result;
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    h.view = view;
    h.dpi = GetDpiForSystem();
    if (!h.dpi) h.dpi = 96;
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
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, CLASS_NAME, title,
                         WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                         r.right - r.left, r.bottom - r.top, NULL, NULL, instance, &h))
        goto cleanup;
    UINT dpi = GetDpiForWindow(h.window);
    if (dpi && dpi != h.dpi) {
        h.dpi = dpi;
        r = frame(&h, view->width, view->height);
        SetWindowPos(h.window, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    refresh_tile(&h);
    if (!add_controls(&h, instance)) goto cleanup;
    if (view->onPoll && !(view->flags & UI_NATIVE_PROBE) &&
        !SetTimer(h.window, WATCH_TIMER, 200, NULL)) goto cleanup;
    h.ready = 1;
    layout(&h);
    if (view->flags & UI_NATIVE_PROBE) {
        for (int i = 0; i < view->count; ++i) {
            if (view->controls[i].kind == UI_NATIVE_BUTTON) {
                SendMessageW(h.items[i].hwnd, BM_CLICK, 0, 0);
                break;
            }
        }
    } else {
        if (!(view->flags & UI_NATIVE_HIDDEN)) {
            ShowWindow(h.window, SW_SHOWNORMAL);
            UpdateWindow(h.window);
            HWND first = GetNextDlgTabItem(h.window, NULL, FALSE);
            if (first) SetFocus(first);
        }
        while (!h.done && !h.failed) {
            MSG msg;
            BOOL read = GetMessageW(&msg, NULL, 0, 0);
            if (read <= 0) {
                if (read == 0) PostQuitMessage((int)msg.wParam);
                else h.failed = 1;
                break;
            }
            if (!IsDialogMessageW(h.window, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
    result = h.failed ? UI_NATIVE_ERROR : UI_NATIVE_COMPLETE;
cleanup:
    h.ready = 0;
    if (h.window) DestroyWindow(h.window);
    if (h.items) {
        for (int i = 0; i < view->count; ++i) {
            if (h.items[i].font) DeleteObject(h.items[i].font);
            free(h.items[i].lastText);
        }
    }
    mocida_win_drop_assets(h.assets);
    free(h.items);
    free(title);
    if (previous) SetThreadDpiAwarenessContext(previous);
    UnregisterClassW(CLASS_NAME, instance);
    return result;
}
