#include "canvas_commands.h"
#include <stdlib.h>
#include <string.h>

enum { MAX_COMMANDS = 4096 };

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
#if defined(_WIN32)
    const char *default_family = "Segoe UI";
#elif defined(__APPLE__)
    const char *default_family = "Helvetica Neue";
#else
    const char *default_family = "Sans";
#endif
    /* GTK and AppKit require a real family; writing an empty line is a no-op. */
    const int ok = content && family && (!*content ||
        p->ops->drawText(p->context, content, *family ? family : default_family, w, x, y, color));
    free(content);
    free(family);
    return ok;
}
int mocida_js_canvas_submit(napi_env env, const UICanvasPainter *p, napi_value commands) {
    uint32_t count;
    if (!list(env, commands, &count) || count > MAX_COMMANDS) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        napi_handle_scope scope;
        napi_value command;
        if (napi_open_handle_scope(env, &scope) != napi_ok) return 0;
        const int ok = napi_get_element(env, commands, i, &command) == napi_ok &&
            paint_command(p, env, command);
        (void)napi_close_handle_scope(env, scope);
        if (!ok) return 0;
    }
    return 1;
}
