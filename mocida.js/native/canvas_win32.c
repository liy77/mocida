#include <node_api.h>
#include <uikit/native_canvas_win32.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_COMMANDS = 4096, MAX_DIM = 4096, MAX_PIXELS = 4194304 };
typedef struct {
    UIWin32Canvas *canvas;
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ stock_bitmap;
    uint8_t *bgra;
    uint32_t w, h;
    int busy;
} CanvasOwner;
typedef struct {
    napi_env env;
    napi_value commands;
    uint32_t count, clear;
} Frame;
static const napi_type_tag canvas_tag = {0x64400652198a1120ULL, 0x331fdec8b6e25fe2ULL};

static napi_value err(napi_env env, const char *message) {
    bool pending;
    if (napi_is_exception_pending(env, &pending) == napi_ok && !pending)
        napi_throw_error(env, NULL, message);
    return NULL;
}
static void dispose(CanvasOwner *owner) {
    UIWin32Canvas_Destroy(owner->canvas);
    owner->canvas = NULL;
    if (owner->dc && owner->stock_bitmap) SelectObject(owner->dc, owner->stock_bitmap);
    if (owner->bitmap) DeleteObject(owner->bitmap);
    if (owner->dc) DeleteDC(owner->dc);
    owner->bitmap = NULL;
    owner->dc = NULL;
    owner->stock_bitmap = NULL;
    owner->bgra = NULL;
}
static void finalize(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    CanvasOwner *owner = data;
    dispose(owner);
    free(owner);
}
static int u32(napi_env env, napi_value val, uint32_t max, uint32_t *out) {
    double n;
    if (napi_get_value_double(env, val, &n) != napi_ok || !(n >= 0 && n <= max)) return 0;
    *out = (uint32_t)n;
    return n == *out;
}
static int coord(napi_env env, napi_value val, float *out) {
    double n;
    if (napi_get_value_double(env, val, &n) != napi_ok || !(n >= -32768 && n <= 32768)) return 0;
    *out = (float)n;
    return 1;
}
static int list(napi_env env, napi_value val, uint32_t *count) {
    bool array;
    return napi_is_array(env, val, &array) == napi_ok && array &&
        napi_get_array_length(env, val, count) == napi_ok;
}
static char *utf8(napi_env env, napi_value arg, size_t max) {
    size_t len, actual;
    if (napi_get_value_string_utf8(env, arg, NULL, 0, &len) != napi_ok || len > max) return NULL;
    char *s = malloc(len + 1);
    if (!s) return NULL;
    if (napi_get_value_string_utf8(env, arg, s, len + 1, &actual) != napi_ok ||
        len != actual || memchr(s, '\0', len) || strpbrk(s, "\r\n")) {
        free(s);
        return NULL;
    }
    return s;
}

static int paint_polygon(const UICanvasPainter *p, napi_env env, napi_value arg, uint32_t color) {
    napi_value backing;
    napi_typedarray_type type;
    void *bytes;
    bool plain = false, detached = true;
    size_t count, offset;
    if (napi_get_typedarray_info(env, arg, &type, &count, &bytes, &backing, &offset) != napi_ok ||
        type != napi_float32_array || !bytes || count < 6 || count > 8192 || count % 2 ||
        napi_is_arraybuffer(env, backing, &plain) != napi_ok || !plain ||
        napi_is_detached_arraybuffer(env, backing, &detached) != napi_ok || detached) return 0;
    UICanvasPoint *points = malloc((count / 2) * sizeof(*points));
    if (!points) return 0;
    const float *xy = bytes;
    for (size_t i = 0; i < count / 2; ++i) {
        const float x = xy[2 * i], y = xy[2 * i + 1];
        if (!(x >= -32768 && x <= 32768 && y >= -32768 && y <= 32768)) {
            free(points);
            return 0;
        }
        points[i].x = x; points[i].y = y;
    }
    const int ok = p->ops->fillPolygon(p->context, points, count / 2, color);
    free(points);
    return ok;
}
static int paint_command(const UICanvasPainter *p, napi_env env, napi_value command) {
    uint32_t count, op, color;
    napi_value a[7];
    if (!list(env, command, &count) || count < 3 || count > 7) return 0;
    for (uint32_t i = 0; i < count; ++i)
        if (napi_get_element(env, command, i, &a[i]) != napi_ok) return 0;
    if (!u32(env, a[0], 3, &op) || !u32(env, a[count - 1], UINT32_MAX, &color)) return 0;
    float x, y, w, h;
    if (op == 0)
        return count == 6 && coord(env, a[1], &x) && coord(env, a[2], &y) &&
            coord(env, a[3], &w) && coord(env, a[4], &h) && w > 0 && h > 0 &&
            p->ops->fillRect(p->context, x, y, w, h, color);
    if (op == 1)
        return count == 5 && coord(env, a[1], &x) && coord(env, a[2], &y) &&
            coord(env, a[3], &w) && w > 0 && p->ops->fillCircle(p->context, x, y, w, color);
    if (op == 2) return count == 3 && paint_polygon(p, env, a[1], color);
    if (count != 7 || !coord(env, a[3], &w) || w < 1 || w > 512 ||
        !coord(env, a[4], &x) || !coord(env, a[5], &y)) return 0;
    char *content = utf8(env, a[1], 16384), *family = utf8(env, a[2], 127);
    const int ok = content && family && p->ops->drawText(p->context, content, family, w, x, y, color);
    free(content);
    free(family);
    return ok;
}
static int paint(const UICanvasPainter *p, void *data) {
    Frame *frame = data;
    if (!p->ops->fillRect(p->context, 0, 0, p->width, p->height, frame->clear)) return 0;
    for (uint32_t i = 0; i < frame->count; ++i) {
        napi_handle_scope scope;
        napi_value command;
        if (napi_open_handle_scope(frame->env, &scope) != napi_ok) return 0;
        const int ok = napi_get_element(frame->env, frame->commands, i, &command) == napi_ok &&
            paint_command(p, frame->env, command);
        (void)napi_close_handle_scope(frame->env, scope);
        if (!ok) return 0;
    }
    return 1;
}

static int ensure_extent(CanvasOwner *owner, uint32_t width, uint32_t height) {
    if (owner->bitmap && owner->w == width && owner->h == height) return 1;
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = (LONG)width;
    info.bmiHeader.biHeight = -(LONG)height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels = NULL;
    HBITMAP next = CreateDIBSection(owner->dc, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    if (!next) return 0;
    HGDIOBJ old = SelectObject(owner->dc, next);
    if (!old || old == HGDI_ERROR || !pixels) {
        if (old && old != HGDI_ERROR) SelectObject(owner->dc, old);
        DeleteObject(next);
        return 0;
    }
    if (owner->bitmap) DeleteObject(owner->bitmap);
    else owner->stock_bitmap = old;
    owner->bitmap = next;
    owner->bgra = pixels;
    owner->w = width;
    owner->h = height;
    return 1;
}
static napi_value create_canvas(napi_env env, napi_callback_info info) {
    (void)info;
    CanvasOwner *owner = calloc(1, sizeof(*owner));
    if (!owner) return err(env, "Could not allocate NativeCanvas");
    owner->canvas = UIWin32Canvas_Create();
    owner->dc = CreateCompatibleDC(NULL);
    napi_value result;
    if (!owner->canvas || !owner->dc || napi_create_external(env, owner, finalize, NULL, &result) != napi_ok) {
        finalize(env, owner, NULL);
        return err(env, "Direct2D/DirectWrite initialization failed");
    }
    if (napi_type_tag_object(env, result, &canvas_tag) != napi_ok) return NULL;
    return result;
}
static CanvasOwner *get_owner(napi_env env, napi_value value) {
    bool match = false;
    void *owner;
    if (napi_check_object_type_tag(env, value, &canvas_tag, &match) != napi_ok || !match ||
        napi_get_value_external(env, value, &owner) != napi_ok) return NULL;
    return owner;
}
static napi_value close_canvas(napi_env env, napi_callback_info info) {
    napi_value arg, result;
    size_t count = 1;
    if (napi_get_cb_info(env, info, &count, &arg, NULL, NULL) != napi_ok || count != 1)
        return err(env, "Invalid NativeCanvas handle");
    CanvasOwner *owner = get_owner(env, arg);
    if (!owner || owner->busy) return err(env, "Invalid or busy NativeCanvas handle");
    dispose(owner);
    return napi_get_undefined(env, &result) == napi_ok ? result : NULL;
}
static napi_value render_canvas(napi_env env, napi_callback_info info) {
    napi_value a[5], result;
    size_t count = 5;
    uint32_t w, h;
    Frame frame = { .env = env };
    if (napi_get_cb_info(env, info, &count, a, NULL, NULL) != napi_ok || count != 5 ||
        !u32(env, a[1], MAX_DIM, &w) || !u32(env, a[2], MAX_DIM, &h) || !w || !h || w * h > MAX_PIXELS ||
        !u32(env, a[3], UINT32_MAX, &frame.clear) || (frame.clear & 255) != 255 ||
        !list(env, a[4], &frame.count) || frame.count > MAX_COMMANDS)
        return err(env, "Invalid native canvas frame");
    CanvasOwner *owner = get_owner(env, a[0]);
    if (!owner || !owner->canvas || owner->busy || !ensure_extent(owner, w, h))
        return err(env, "NativeCanvas is closed, busy, or has an unavailable backing bitmap");
    owner->busy = 1;
    frame.commands = a[4];
    const int ok = UIWin32Canvas_PaintDC(owner->canvas, owner->dc, (int)w, (int)h, paint, &frame);
    owner->busy = 0;
    if (!ok || !GdiFlush()) return err(env, "NativeCanvas paint failed");
    const size_t bytes = (size_t)w * h * 4;
    void *rgba;
    if (napi_create_buffer(env, bytes, &rgba, &result) != napi_ok) return NULL;
    uint8_t *out = rgba;
    for (size_t i = 0; i < bytes; i += 4) {
        out[i] = owner->bgra[i + 2]; out[i + 1] = owner->bgra[i + 1];
        out[i + 2] = owner->bgra[i]; out[i + 3] = 255;
    }
    return result;
}

napi_status mocida_js_canvas_exports(napi_env env, napi_value exports) {
    const napi_property_descriptor methods[] = {
        { "createCanvas", NULL, create_canvas, NULL, NULL, NULL, napi_default, NULL },
        { "closeCanvas", NULL, close_canvas, NULL, NULL, NULL, napi_default, NULL },
        { "renderCanvas", NULL, render_canvas, NULL, NULL, NULL, napi_default, NULL },
    };
    return napi_define_properties(env, exports, sizeof(methods) / sizeof(*methods), methods);
}
