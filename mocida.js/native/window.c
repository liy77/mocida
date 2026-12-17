#include "canvas_commands.h"
#include <uikit/native.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT_CONTROLS = 1024, LIMIT_TEXT = 65535, ROW_FIELDS = 16, EDIT_FIELDS = 7 };
typedef struct WindowBridge WindowBridge;
typedef struct {
    WindowBridge *bridge;
    int32_t index;
} CanvasSlot;

struct WindowBridge {
    napi_env env;
    napi_value callback, draw;
    napi_value exception; /* escaped into run_window's callback handle scope */
    UINativeView view;
    UINativeContainerInfo *tree;
    UINativeCanvasBinding *canvases;
    CanvasSlot *canvasSlots;
    int failed, closing;
};

static napi_value argument_error(napi_env env, const char *message) {
    bool pending = false;
    if (napi_is_exception_pending(env, &pending) == napi_ok && !pending)
        napi_throw_type_error(env, NULL, message);
    return NULL;
}

static int read_int(napi_env env, napi_value value, double low, double high, int32_t *out) {
    double n;
    if (napi_get_value_double(env, value, &n) != napi_ok || !(n >= low && n <= high)) return 0;
    *out = (int32_t)n;
    return n == (double)*out;
}

static int read_uint(napi_env env, napi_value value, uint32_t *out) {
    double n;
    if (napi_get_value_double(env, value, &n) != napi_ok || !(n >= 0 && n <= UINT32_MAX)) return 0;
    *out = (uint32_t)n;
    return n == (double)*out;
}

static int read_bool(napi_env env, napi_value value, int32_t *out) {
    bool b;
    if (napi_get_value_bool(env, value, &b) != napi_ok) return 0;
    *out = b ? 1 : 0;
    return 1;
}

static char *read_string(napi_env env, napi_value value) {
    size_t length, actual;
    if (napi_get_value_string_utf8(env, value, NULL, 0, &length) != napi_ok || length > LIMIT_TEXT)
        return NULL;
    char *s = malloc(length + 1);
    if (!s) return NULL;
    if (napi_get_value_string_utf8(env, value, s, length + 1, &actual) != napi_ok ||
        actual != length || memchr(s, '\0', length)) {
        free(s);
        return NULL;
    }
    return s;
}

static int array_length(napi_env env, napi_value value, uint32_t *out) {
    bool array = false;
    return napi_is_array(env, value, &array) == napi_ok && array &&
        napi_get_array_length(env, value, out) == napi_ok;
}

static int fields(napi_env env, napi_value value, uint32_t count, napi_value *out) {
    uint32_t length;
    if (!array_length(env, value, &length) || length != count) return 0;
    for (uint32_t i = 0; i < count; ++i)
        if (napi_get_element(env, value, i, &out[i]) != napi_ok) return 0;
    return 1;
}

static int read_rect(napi_env env, const napi_value *r, int32_t *out) {
    return read_int(env, r[0], 0, 32767, out) && read_int(env, r[1], 0, 32767, out + 1) &&
        read_int(env, r[2], 1, 32767, out + 2) && read_int(env, r[3], 1, 32767, out + 3);
}

static int read_row(napi_env env, napi_value value, UINativeControl *c) {
    napi_value r[ROW_FIELDS];
    int32_t rect[4];
    if (!fields(env, value, ROW_FIELDS, r) ||
        !read_int(env, r[0], UI_NATIVE_TEXT, UI_NATIVE_CANVAS, &c->kind) ||
        (c->kind > UI_NATIVE_SEGMENTED_SYSTEM_GLASS && c->kind != UI_NATIVE_TEXTAREA && c->kind != UI_NATIVE_CANVAS) ||
        !read_rect(env, r + 2, rect) ||
        !read_int(env, r[7], INT32_MIN, INT32_MAX, &c->minimum) ||
        !read_int(env, r[8], c->minimum, INT32_MAX, &c->maximum) ||
        (int64_t)c->maximum - c->minimum > INT32_MAX ||
        !read_int(env, r[6], c->kind == UI_NATIVE_SCROLL ? 0 : c->minimum,
            c->kind == UI_NATIVE_SCROLL ? UI_NATIVE_SCROLL_BOTH : c->maximum, &c->value) ||
        !read_int(env, r[9], 0, 512, &c->fontSize) ||
        !read_bool(env, r[10], &c->bold) ||
        !read_int(env, r[13], UI_NATIVE_FIT_CONTAIN, UI_NATIVE_FIT_CENTER, &c->imageFit) ||
        !read_bool(env, r[14], &c->italic) ||
        !read_uint(env, r[15], &c->textColor)) return 0;
    c->x = rect[0]; c->y = rect[1]; c->width = rect[2]; c->height = rect[3];
    if (!(c->text = read_string(env, r[1])) || !(c->assetPath = read_string(env, r[11]))) return 0;
    char *family = read_string(env, r[12]);
    if (!family) return 0;
    if (*family) c->fontFamily = family;
    else free(family);
    return 1;
}

static int read_tree_row(napi_env env, napi_value row, int32_t index, UINativeContainerInfo *entry) {
    napi_value r[3], value;
    uint32_t items;
    if (!fields(env, row, 3, r) ||
        !read_int(env, r[0], -1, index - 1, &entry->parent) ||
        !read_int(env, r[1], 0, 32767, &entry->contentHeight) ||
        !array_length(env, r[2], &items) || items > UI_NATIVE_TABS_MAX)
        return 0;
    if (!items) return 1;
    const char **labels = calloc(items, sizeof(*labels));
    if (!labels) return 0;
    entry->items = labels;
    entry->itemCount = (int32_t)items;
    for (uint32_t i = 0; i < items; ++i)
        if (napi_get_element(env, r[2], i, &value) != napi_ok ||
            !(labels[i] = read_string(env, value))) return 0;
    return 1;
}

static int apply_edit(WindowBridge *bridge, napi_value edit) {
    napi_env env = bridge->env;
    napi_value r[EDIT_FIELDS];
    int32_t index, value, rect[4];
    if (!fields(env, edit, EDIT_FIELDS, r) ||
        !read_int(env, r[0], 0, bridge->view.count - 1, &index) ||
        !read_rect(env, r + 3, rect)) return 0;
    UINativeControl *c = bridge->view.controls + index;
    if (c->kind == UI_NATIVE_SCROLL || c->kind == UI_NATIVE_TEXTAREA) {
        // Scroll axis and text wrapping are immutable for the host run.
        if (!read_int(env, r[2], c->value, c->value, &value)) return 0;
    } else if (!read_int(env, r[2], c->minimum, c->maximum, &value)) return 0;
    char *text = read_string(env, r[1]);
    if (!text) return 0;
    free((void *)c->text);
    c->text = text;
    c->value = value;
    c->x = rect[0]; c->y = rect[1]; c->width = rect[2]; c->height = rect[3];
    return 1;
}

static int dispatch_inner(WindowBridge *bridge, int phase, int32_t a, int32_t b, const char *text) {
    napi_env env = bridge->env;
    napi_value recv, args[4], result, pair[2], edit;
    int32_t close;
    uint32_t count;
    if (napi_get_undefined(env, &recv) != napi_ok ||
        napi_create_int32(env, phase, &args[0]) != napi_ok ||
        napi_create_int32(env, a, &args[1]) != napi_ok ||
        napi_create_int32(env, b, &args[2]) != napi_ok ||
        (text ? napi_create_string_utf8(env, text, NAPI_AUTO_LENGTH, &args[3])
              : napi_get_null(env, &args[3])) != napi_ok ||
        napi_call_function(env, recv, bridge->callback, 4, args, &result) != napi_ok ||
        !fields(env, result, 2, pair) || !read_bool(env, pair[0], &close) ||
        !array_length(env, pair[1], &count) || count > (uint32_t)bridge->view.count)
        return 0;
    for (uint32_t i = 0; i < count; ++i)
        if (napi_get_element(env, pair[1], i, &edit) != napi_ok || !apply_edit(bridge, edit))
            return 0;
    bridge->closing = close;
    return 1;
}

static void capture_exception(WindowBridge *bridge, napi_escapable_handle_scope scope) {
    napi_value error;
    bool pending;
    bridge->failed = 1;
    // Do not unwind through an OS message handler or painter.
    if (napi_is_exception_pending(bridge->env, &pending) == napi_ok && pending &&
        napi_get_and_clear_last_exception(bridge->env, &error) == napi_ok)
        (void)napi_escape_handle(bridge->env, scope, error, &bridge->exception);
}

static int dispatch(WindowBridge *bridge, int phase, int32_t a, int32_t b, const char *text) {
    if (bridge->failed || bridge->closing) return 1;
    napi_env env = bridge->env;
    napi_escapable_handle_scope scope;
    if (napi_open_escapable_handle_scope(env, &scope) != napi_ok) {
        bridge->failed = 1;
        return 1;
    }
    if (!dispatch_inner(bridge, phase, a, b, text)) capture_exception(bridge, scope);
    (void)napi_close_escapable_handle_scope(env, scope);
    return bridge->failed || bridge->closing;
}

static int event(void *data, int32_t index, int32_t value, const char *text) {
    return dispatch(data, 0, index, value, text);
}
static void layout(void *data, int32_t width, int32_t height) {
    (void)dispatch(data, 1, width, height, NULL);
}
static int poll(void *data) {
    return dispatch(data, 2, 0, 0, NULL);
}

static int draw_canvas(const UICanvasPainter *p, void *data) {
    const CanvasSlot *slot = data;
    WindowBridge *bridge = slot->bridge;
    if (bridge->failed) return 0;
    if (bridge->closing) return 1;
    const napi_env env = bridge->env;
    napi_escapable_handle_scope scope;
    napi_value recv, args[3], commands;
    if (napi_open_escapable_handle_scope(env, &scope) != napi_ok) {
        bridge->failed = 1;
        return 0;
    }
    const int painted =
        napi_get_undefined(env, &recv) == napi_ok &&
        napi_create_int32(env, slot->index, &args[0]) == napi_ok &&
        napi_create_double(env, p->width, &args[1]) == napi_ok &&
        napi_create_double(env, p->height, &args[2]) == napi_ok &&
        napi_call_function(env, recv, bridge->draw, 3, args, &commands) == napi_ok &&
        mocida_js_canvas_submit(env, p, commands);
    if (!painted) capture_exception(bridge, scope);
    (void)napi_close_escapable_handle_scope(env, scope);
    return painted;
}

static int bind_canvases(WindowBridge *bridge) {
    const size_t count = (size_t)bridge->view.count;
    for (size_t i = 0; i < count; ++i) {
        if (bridge->view.controls[i].kind != UI_NATIVE_CANVAS) continue;
        if (!bridge->canvases) {
            bridge->canvases = calloc(count, sizeof(*bridge->canvases));
            bridge->canvasSlots = calloc(count, sizeof(*bridge->canvasSlots));
            if (!bridge->canvases || !bridge->canvasSlots) return 0;
        }
        bridge->canvasSlots[i].bridge = bridge;
        bridge->canvasSlots[i].index = (int32_t)i;
        bridge->canvases[i].paint = draw_canvas;
        bridge->canvases[i].userData = bridge->canvasSlots + i;
    }
    return 1;
}

static void release_view(WindowBridge *bridge) {
    UINativeView *view = &bridge->view;
    free(bridge->canvases);
    free(bridge->canvasSlots);
    if (bridge->tree) {
        for (int32_t i = 0; i < view->count; ++i) {
            const UINativeContainerInfo *entry = &bridge->tree[i];
            for (int32_t j = 0; j < entry->itemCount; ++j) free((void *)entry->items[j]);
            free((void *)entry->items);
        }
        free(bridge->tree);
    }
    if (view->controls) {
        for (int32_t i = 0; i < view->count; ++i) {
            free((void *)view->controls[i].text);
            free((void *)view->controls[i].assetPath);
            free((void *)view->controls[i].fontFamily);
        }
        free(view->controls);
    }
    free((void *)view->title);
}

static napi_value run_window(napi_env env, napi_callback_info info) {
    WindowBridge bridge = {0};
    bridge.env = env;
    UINativeView *view = &bridge.view;
    napi_value args[11], row, sidecar, result;
    size_t argc = 11;
    uint32_t count;
    uint32_t tree_count;
    napi_valuetype callback_type;
    if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc != 11 ||
        !read_int(env, args[1], 1, 32767, &view->width) || !read_int(env, args[2], 1, 32767, &view->height) ||
        !read_int(env, args[3], 0, view->width, &view->minWidth) ||
        !read_int(env, args[4], 0, view->height, &view->minHeight) ||
        !read_int(env, args[5], 0, UI_NATIVE_DARK | UI_NATIVE_HIDDEN, &view->flags) ||
        (view->flags & ~(UI_NATIVE_DARK | UI_NATIVE_HIDDEN)) ||
        !read_int(env, args[6], UI_NATIVE_MATERIAL_NONE, UI_NATIVE_MATERIAL_VIBRANCY, &view->material) ||
        !array_length(env, args[7], &count) || count == 0 || count > LIMIT_CONTROLS ||
        (!array_length(env, args[8], &tree_count) || tree_count != count) ||
        napi_typeof(env, args[9], &callback_type) != napi_ok || callback_type != napi_function ||
        napi_typeof(env, args[10], &callback_type) != napi_ok || callback_type != napi_function)
        return argument_error(env, "Invalid native window options");
    view->title = read_string(env, args[0]);
    if (!view->title) return argument_error(env, "Invalid native window title");

    view->count = (int32_t)count;
    view->controls = calloc(count, sizeof(*view->controls));
    bridge.tree = calloc(count, sizeof(*bridge.tree));
    if (!view->controls || !bridge.tree) {
        release_view(&bridge);
        napi_throw_error(env, NULL, "Could not allocate native controls");
        return NULL;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (napi_get_element(env, args[7], i, &row) != napi_ok || !read_row(env, row, view->controls + i) ||
            napi_get_element(env, args[8], i, &sidecar) != napi_ok ||
            !read_tree_row(env, sidecar, (int32_t)i, bridge.tree + i)) {
            release_view(&bridge);
            return argument_error(env, "Invalid native widget");
        }
    }
    if (!bind_canvases(&bridge)) {
        release_view(&bridge);
        napi_throw_error(env, NULL, "Could not allocate native Canvas bindings");
        return NULL;
    }
    bridge.callback = args[9];
    bridge.draw = args[10];
    view->userData = &bridge;
    view->onEvent = event;
    view->onLayout = layout;
    view->onPoll = poll;
    const int status = bridge.canvases
        ? UINative_RunCanvasTree(view, bridge.tree, bridge.canvases)
        : UINative_RunTree(view, bridge.tree);
    release_view(&bridge);
    if (bridge.exception) {
        napi_throw(env, bridge.exception);
        return NULL;
    }
    if (bridge.failed || napi_create_int32(env, status, &result) != napi_ok) {
        napi_throw_error(env, NULL, "NativeWindow callback failed");
        return NULL;
    }
    return result;
}

static napi_value window_backend(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value result;
    if (napi_create_string_utf8(env, UINative_Backend(), NAPI_AUTO_LENGTH, &result) != napi_ok)
        return NULL;
    return result;
}

napi_status mocida_js_window_exports(napi_env env, napi_value exports) {
    const napi_property_descriptor methods[] = {
        { "windowBackend", NULL, window_backend, NULL, NULL, NULL, napi_default, NULL },
        { "runWindow", NULL, run_window, NULL, NULL, NULL, napi_default, NULL },
    };
    return napi_define_properties(env, exports, sizeof(methods) / sizeof(*methods), methods);
}
