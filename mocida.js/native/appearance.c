#include <node_api.h>
#include <uikit/appearance.h>

/* One call per tile, no per-pixel JS crossings or borrowed engine pointers. */
enum { MAX_EDGE = 4096, MAX_PIXELS = 4194304 };

static napi_value node_error(napi_env env) {
    bool pending = false;
    if (napi_is_exception_pending(env, &pending) == napi_ok && !pending)
        napi_throw_error(env, NULL, "Mocida: Node-API operation failed");
    return NULL;
}

static int arguments(napi_env env, napi_callback_info info, size_t expected, napi_value *args) {
    size_t count = expected;
    if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok) {
        node_error(env);
        return 0;
    }
    if (count < expected) {
        napi_throw_type_error(env, NULL, "Mocida: missing native arguments");
        return 0;
    }
    return 1;
}

static int number(napi_env env, napi_value value, double low, double high,
                  const char *range, double *out) {
    if (napi_get_value_double(env, value, out) != napi_ok) {
        napi_throw_type_error(env, NULL, "Mocida: expected a number");
        return 0;
    }
    /* The comparison also rejects NaN and infinities before integer casts. */
    if (!(*out >= low && *out <= high)) {
        napi_throw_range_error(env, NULL, range);
        return 0;
    }
    return 1;
}

static int integer(napi_env env, napi_value value, uint32_t low, uint32_t high,
                   const char *range, uint32_t *out) {
    double parsed;
    if (!number(env, value, low, high, range, &parsed)) return 0;
    *out = (uint32_t)parsed;
    if ((double)*out != parsed) {
        napi_throw_range_error(env, NULL, range);
        return 0;
    }
    return 1;
}

static int boolean(napi_env env, napi_value value, bool *out) {
    if (napi_get_value_bool(env, value, out) == napi_ok) return 1;
    napi_throw_type_error(env, NULL, "Mocida: expected a boolean");
    return 0;
}

static int backdrop_args(napi_env env, const napi_value args[5], uint32_t *paper,
                         uint32_t *material, bool *reduced) {
    if (!integer(env, args[0], 0, 0xffffffu, "Paper must be an RGB integer (0x000000 to 0xffffff)", paper) ||
        !integer(env, args[1], 0, UIMATERIAL_VIBRANCY, "Unsupported backdrop material", material) ||
        !boolean(env, args[4], reduced)) return 0;
    if (*material != 0 && *material != UIMATERIAL_LIQUID_GLASS && *material != UIMATERIAL_LIQUID_METAL &&
        *material != UIMATERIAL_VIBRANCY) {
        napi_throw_range_error(env, NULL, "Unsupported backdrop material");
        return 0;
    }
    return 1;
}

static napi_value get_palette(napi_env env, napi_callback_info info) {
    napi_value args[1], result, color;
    bool dark;
    if (!arguments(env, info, 1, args) || !boolean(env, args[0], &dark)) return NULL;
    const UIAppearancePalette p = UIAppearance_GetPalette(dark);
    if (napi_create_object(env, &result) != napi_ok) return node_error(env);
#define PALETTE(name) \
    if (napi_create_uint32(env, p.name, &color) != napi_ok || \
        napi_set_named_property(env, result, #name, color) != napi_ok) return node_error(env);
    PALETTE(paper) PALETTE(surface) PALETTE(ink) PALETTE(muted)
    PALETTE(accent) PALETTE(onAccent) PALETTE(accentHover) PALETTE(accentPressed)
    PALETTE(border) PALETTE(track) PALETTE(knob) PALETTE(focus)
    PALETTE(materialTint) PALETTE(switchOff) PALETTE(disabledBackground) PALETTE(disabledText)
#undef PALETTE
    return result;
}

static napi_value sample(napi_env env, napi_callback_info info) {
    napi_value args[5], result;
    uint32_t paper, material;
    double u, v;
    bool reduced;
    const char *range = "Backdrop coordinates must be in [0, 1]";
    if (!arguments(env, info, 5, args) ||
        !backdrop_args(env, args, &paper, &material, &reduced) ||
        !number(env, args[2], 0, 1, range, &u) || !number(env, args[3], 0, 1, range, &v)) return NULL;
    const uint32_t rgb = UIAppearance_SampleBackdrop(paper, (int)material, (float)u, (float)v, reduced);
    if (napi_create_uint32(env, rgb, &result) != napi_ok) return node_error(env);
    return result;
}

static float coordinate(uint32_t position, uint32_t length) {
    return length == 1 ? 0.5f : (float)((double)position / (length - 1));
}

static napi_value tile(napi_env env, napi_callback_info info) {
    napi_value args[5], result;
    uint32_t paper, material, width, height;
    bool reduced;
    const char *range = "Tile dimensions must be integers from 1 to 4096";
    if (!arguments(env, info, 5, args) ||
        !backdrop_args(env, args, &paper, &material, &reduced) ||
        !integer(env, args[2], 1, MAX_EDGE, range, &width) ||
        !integer(env, args[3], 1, MAX_EDGE, range, &height)) return NULL;
    const size_t count = (size_t)width * height;
    if (count > MAX_PIXELS) {
        napi_throw_range_error(env, NULL, "Tile exceeds 4194304 pixels");
        return NULL;
    }
    void *bytes;
    if (napi_create_buffer(env, count * 4, &bytes, &result) != napi_ok) return node_error(env);
    uint8_t *out = bytes;
    for (uint32_t y = 0; y < height; ++y) {
        const float v = coordinate(y, height);
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t color = UIAppearance_SampleBackdrop(
                paper, (int)material, coordinate(x, width), v, reduced);
            *out++ = (uint8_t)(color >> 16);
            *out++ = (uint8_t)(color >> 8);
            *out++ = (uint8_t)color;
            *out++ = 255;
        }
    }
    return result;
}

napi_status mocida_js_window_exports(napi_env env, napi_value exports);

#if defined(MOCIDA_NODE_SCENE_KIND)
napi_status mocida_js_scene_exports(napi_env env, napi_value exports);
#endif
#if defined(MOCIDA_NODE_WIN32_CANVAS)
napi_status mocida_js_canvas_exports(napi_env env, napi_value exports);
#endif
NAPI_MODULE_INIT() {
    const napi_property_descriptor methods[] = {
        { "palette", NULL, get_palette, NULL, NULL, NULL, napi_default, NULL },
        { "sample", NULL, sample, NULL, NULL, NULL, napi_default, NULL },
        { "tile", NULL, tile, NULL, NULL, NULL, napi_default, NULL },
    };
    if (napi_define_properties(env, exports, sizeof(methods) / sizeof(*methods), methods) != napi_ok)
        return node_error(env);
    if (mocida_js_window_exports(env, exports) != napi_ok) return node_error(env);
#if defined(MOCIDA_NODE_SCENE_KIND)
    if (mocida_js_scene_exports(env, exports) != napi_ok) return node_error(env);
#endif
#if defined(MOCIDA_NODE_WIN32_CANVAS)
    if (mocida_js_canvas_exports(env, exports) != napi_ok) return node_error(env);
#endif
    return exports;
}
