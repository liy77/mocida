#include <node_api.h>
#include <uikit/native_scene3d.h>
#include <float.h>
#include <stdlib.h>
#include <string.h>

enum { OP_CLOSE, OP_ADAPTER, OP_SAMPLE_CHECK, OP_SAMPLE_SET, OP_UPLOAD, OP_RENDER };
typedef struct { UINative3D *ptr; } Owner;
static const napi_type_tag scene_tag = { 0xf53e0f7f9e4a1b91ULL, 0x69e830be1b952640ULL };

static napi_value invalid(napi_env env, const char *message) {
    napi_throw_type_error(env, NULL, message);
    return NULL;
}
static napi_value failed(napi_env env) {
    const char *message = UINative3D_Error();
    napi_throw_error(env, NULL, *message ? message : "NativeScene3D operation failed");
    return NULL;
}
static void destroy(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    Owner *owner = data;
    UINative3D_Destroy(owner->ptr);
    free(owner);
}
static napi_value scene_backend(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value result;
    if (napi_create_string_utf8(env, MOCIDA_NODE_SCENE_NAME, NAPI_AUTO_LENGTH, &result) != napi_ok) return NULL;
    return result;
}
static napi_value create_scene(napi_env env, napi_callback_info info) {
    (void)info;
    UINative3D *scene = UINative3D_Create(MOCIDA_NODE_SCENE_KIND);
    if (!scene) return failed(env);
    Owner *owner = malloc(sizeof(*owner));
    if (!owner) {
        UINative3D_Destroy(scene);
        napi_throw_error(env, NULL, "Could not allocate mesh context");
        return NULL;
    }
    owner->ptr = scene;
    napi_value handle;
    if (napi_create_external(env, owner, destroy, NULL, &handle) != napi_ok) {
        destroy(env, owner, NULL);
        return NULL;
    }
    if (napi_type_tag_object(env, handle, &scene_tag) != napi_ok) return NULL;
    return handle;
}

static int u32(napi_env env, napi_value value, uint32_t max, uint32_t *out) {
    double n;
    if (napi_get_value_double(env, value, &n) != napi_ok || !(n >= 0 && n <= max)) return 0;
    *out = (uint32_t)n;
    return *out == n;
}
static int f32(napi_env env, napi_value value, float *out) {
    double n;
    if (napi_get_value_double(env, value, &n) != napi_ok || !(n >= -FLT_MAX && n <= FLT_MAX)) return 0;
    *out = (float)n;
    return 1;
}
static int typed(napi_env env, napi_value arg, napi_typedarray_type expected, void **data, size_t *length) {
    napi_value backing;
    napi_typedarray_type kind;
    bool plain = false, detached = true;
    size_t offset;
    return napi_get_typedarray_info(env, arg, &kind, length, data, &backing, &offset) == napi_ok &&
        kind == expected && napi_is_arraybuffer(env, backing, &plain) == napi_ok && plain &&
        napi_is_detached_arraybuffer(env, backing, &detached) == napi_ok && !detached && *data;
}
static int extent(uint32_t w, uint32_t h) {
    return w && h && w <= 8192 && h <= 8192 && (uint64_t)w * h <= 16777216;
}

static napi_value upload(napi_env env, UINative3D *scene, const napi_value *a, napi_value result) {
    void *vertices, *indices, *texture = NULL;
    size_t vertexFloats, indexCount, bytes = 0;
    UINative3DMesh mesh = {0};
    napi_valuetype textureType;
    if (!typed(env, a[0], napi_float32_array, &vertices, &vertexFloats) ||
        !typed(env, a[1], napi_uint32_array, &indices, &indexCount))
        return invalid(env, "Provide non-shared, attached Float32Array vertices and Uint32Array indices");
    if (!vertexFloats || vertexFloats % 8 || vertexFloats / 8 > UI_NATIVE_3D_MAX_VERTICES ||
        !indexCount || indexCount > UI_NATIVE_3D_MAX_INDICES || indexCount % 3)
        return invalid(env, "Invalid xyz/rgb/uv vertices or triangle indices");
    if (!u32(env, a[2], 8192, &mesh.texWidth) || !u32(env, a[3], 8192, &mesh.texHeight) ||
        napi_typeof(env, a[4], &textureType) != napi_ok ||
        (textureType == napi_null ? (mesh.texWidth || mesh.texHeight)
           : (!extent(mesh.texWidth, mesh.texHeight) ||
              !typed(env, a[4], napi_uint8_array, &texture, &bytes) ||
              bytes != (size_t)mesh.texWidth * mesh.texHeight * 4)))
        return invalid(env, "Invalid albedo extent or bytes; provide a non-shared RGBA8 array");

    // Native scene's downstream GPU upload owns its inputs before returning.
    // Copy packed float attributes into C struct storage for the native ABI.
    mesh.vertexCount = (uint32_t)(vertexFloats / 8);
    const size_t vertexBytes = mesh.vertexCount * sizeof(UINative3DVertex);
    UINative3DVertex *copy = malloc(vertexBytes);
    if (!copy) {
        napi_throw_error(env, NULL, "Could not allocate mesh vertices");
        return NULL;
    }
    memcpy(copy, vertices, vertexBytes);
    mesh.vertices = copy;
    mesh.indices = indices;
    mesh.indexCount = (uint32_t)indexCount;
    mesh.rgba = texture;
    mesh.texBytes = bytes;
    const int ok = UINative3D_Upload(scene, &mesh);
    free(copy);
    return ok ? result : failed(env);
}

static napi_value render(napi_env env, UINative3D *scene, const napi_value *a) {
    uint32_t w, h, n;
    uint8_t rgba[4];
    UINative3DCamera c;
    if (!u32(env, a[0], 8192, &w) || !u32(env, a[1], 8192, &h) || !extent(w, h))
        return invalid(env, "Invalid offscreen extent");
    if (!f32(env, a[2], &c.x) || !f32(env, a[3], &c.y) || !f32(env, a[4], &c.z) ||
        !f32(env, a[5], &c.yaw) || !f32(env, a[6], &c.pitch) || !f32(env, a[7], &c.verticalFov) ||
        !f32(env, a[8], &c.nearZ) || !f32(env, a[9], &c.farZ))
        return invalid(env, "Camera coordinates and frustum must be finite");
    for (int i = 0; i < 4; ++i) {
        if (!u32(env, a[10 + i], 255, &n)) return invalid(env, "Clear must be RGBA8");
        rgba[i] = (uint8_t)n;
    }
    const size_t bytes = (size_t)w * h * 4;
    napi_value result;
    void *pixels;
    if (napi_create_buffer(env, bytes, &pixels, &result) != napi_ok) return NULL;
    return UINative3D_Render(scene, &c, w, h, rgba, pixels, bytes) ? result : failed(env);
}

static napi_value scene_call(napi_env env, napi_callback_info info) {
    napi_value a[16], result;
    size_t count = 16;
    uint32_t op, sample;
    bool match = false;
    Owner *owner;
    if (napi_get_cb_info(env, info, &count, a, NULL, NULL) != napi_ok || count < 2 ||
        !u32(env, a[1], OP_RENDER, &op) ||
        napi_check_object_type_tag(env, a[0], &scene_tag, &match) != napi_ok || !match ||
        napi_get_value_external(env, a[0], (void **)&owner) != napi_ok ||
        napi_get_undefined(env, &result) != napi_ok)
        return invalid(env, "Invalid native scene handle");
    if (op == OP_CLOSE) {
        UINative3D_Destroy(owner->ptr);
        owner->ptr = NULL;
        return result;
    }
    if (!owner->ptr) return invalid(env, "NativeScene3D is closed");
    switch (op) {
        case OP_ADAPTER:
            return napi_create_string_utf8(env, UINative3D_Adapter(owner->ptr), NAPI_AUTO_LENGTH, &result)
                == napi_ok ? result : NULL;
        case OP_SAMPLE_CHECK:
        case OP_SAMPLE_SET:
            if (count != 3 || !u32(env, a[2], 4, &sample) ||
                (sample != 1 && sample != 2 && sample != 4))
                return invalid(env, "MSAA requires 1, 2, or 4 samples");
            if (op == OP_SAMPLE_SET) return UINative3D_SetSampleCount(owner->ptr, sample) ? result : failed(env);
            return napi_get_boolean(env, UINative3D_SupportsSampleCount(owner->ptr, sample) != 0, &result)
                == napi_ok ? result : NULL;
        case OP_UPLOAD:
            if (count != 7) return invalid(env, "Invalid mesh upload parameters");
            return upload(env, owner->ptr, a + 2, result);
        case OP_RENDER:
            if (count != 16) return invalid(env, "Invalid frame parameters");
            return render(env, owner->ptr, a + 2);
        default: return invalid(env, "Unsupported scene operation");
    }
}

napi_status mocida_js_scene_exports(napi_env env, napi_value exports) {
    const napi_property_descriptor methods[] = {
        { "sceneBackend", NULL, scene_backend, NULL, NULL, NULL, napi_default, NULL },
        { "createScene", NULL, create_scene, NULL, NULL, NULL, napi_default, NULL },
        { "sceneCall", NULL, scene_call, NULL, NULL, NULL, napi_default, NULL },
    };
    return napi_define_properties(env, exports, sizeof(methods) / sizeof(*methods), methods);
}
