/* Wayland desktop capture for Liquid Glass. The session asks xdg-desktop-portal
 * ScreenCast for a monitor and reads the PipeWire stream; grim and the Screenshot
 * portal cover a session whose stream is not up yet. PipeWire is loaded at run
 * time. The see-through window is left out of the picture kept under it: a
 * monitor stream includes that window, so the glass would otherwise sample itself. */
#define _POSIX_C_SOURCE 200809L
#include <uikit/native.h>
#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "wsl_glass_src.h"

static GtkWidget *captureWindow;
static int seeThrough;
static int hiding;
static guint hideTimer;

void mocida_capture_bind_window(GtkWidget *window) {
    captureWindow = window;
    if (!window) {
        seeThrough = 0;
        hiding = 0;
        if (hideTimer) {
            g_source_remove(hideTimer);
            hideTimer = 0;
        }
    }
}

int UINative_WindowSeeThrough(int32_t on) {
    seeThrough = on;
    if (!captureWindow) return 0;
    if (!seeThrough && hiding) {
        gtk_widget_set_opacity(captureWindow, 1.0);
        hiding = 0;
    }
    if (gtk_widget_get_window(captureWindow))
        gdk_window_set_opaque_region(gtk_widget_get_window(captureWindow), seeThrough ? cairo_region_create() : NULL);
    static GtkCssProvider *css;
    if (!css) {
        css = gtk_css_provider_new();
        gtk_css_provider_load_from_data(css,
            "window.mocida-glass, window.mocida-glass entry { background-color: transparent; background-image: none; border-color: transparent; box-shadow: none; }",
            -1, NULL);
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    GtkStyleContext *style = gtk_widget_get_style_context(captureWindow);
    if (seeThrough) gtk_style_context_add_class(style, "mocida-glass");
    else gtk_style_context_remove_class(style, "mocida-glass");
    gtk_widget_queue_draw(captureWindow);
    return 1;
}

int mocida_capture_see_through(void) { return seeThrough; }

/* ---- PipeWire ABI used by the stream, loaded from libpipewire-0.3.so.0 ---- */

struct spa_list { struct spa_list *next, *prev; };
struct spa_callbacks { const void *funcs; void *data; };
struct spa_hook {
    struct spa_list link;
    struct spa_callbacks cb;
    void (*removed)(struct spa_hook *hook);
    void *priv;
};
struct spa_pod { uint32_t size, type; };
struct spa_chunk { uint32_t offset, size; int32_t stride, flags; };
struct spa_data {
    uint32_t type, flags;
    int64_t fd;
    uint32_t mapoffset, maxsize;
    void *data;
    struct spa_chunk *chunk;
};
struct spa_buffer {
    uint32_t n_metas, n_datas;
    void *metas;
    struct spa_data *datas;
};
struct pw_buffer {
    struct spa_buffer *buffer;
    void *user_data;
    uint64_t size, requested;
};
enum pw_stream_state { PW_STREAM_STATE_ERROR = -1, PW_STREAM_STATE_UNCONNECTED = 0 };
struct pw_stream_control;
struct spa_command;
struct pw_stream_events {
    uint32_t version;
    void (*destroy)(void *data);
    void (*state_changed)(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error);
    void (*control_info)(void *data, uint32_t id, const struct pw_stream_control *control);
    void (*io_changed)(void *data, uint32_t id, void *area, uint32_t size);
    void (*param_changed)(void *data, uint32_t id, const struct spa_pod *param);
    void (*add_buffer)(void *data, struct pw_buffer *buffer);
    void (*remove_buffer)(void *data, struct pw_buffer *buffer);
    void (*process)(void *data);
    void (*drained)(void *data);
    void (*command)(void *data, const struct spa_command *command);
    void (*trigger_done)(void *data);
};

enum {
    SPA_DATA_MemPtr = 1,
    SPA_DATA_MemFd = 2,
    SPA_DATA_DmaBuf = 3,
    SPA_TYPE_Int = 4,
    SPA_TYPE_Id = 3,
    SPA_TYPE_Rectangle = 10,
    SPA_TYPE_Fraction = 11,
    SPA_TYPE_Object = 15,
    SPA_TYPE_OBJECT_Format = 0x40003,
    SPA_TYPE_OBJECT_ParamBuffers = 0x40004,
    SPA_PARAM_EnumFormat = 3,
    SPA_PARAM_Format = 4,
    SPA_PARAM_Buffers = 5,
    SPA_FORMAT_mediaType = 1,
    SPA_FORMAT_mediaSubtype = 2,
    SPA_FORMAT_VIDEO_format = 0x20001,
    SPA_FORMAT_VIDEO_size = 0x20003,
    SPA_MEDIA_TYPE_video = 2,
    SPA_MEDIA_SUBTYPE_raw = 1,
    SPA_VIDEO_FORMAT_RGBx = 7,
    SPA_VIDEO_FORMAT_BGRx = 8,
    SPA_VIDEO_FORMAT_RGBA = 11,
    SPA_VIDEO_FORMAT_BGRA = 12,
    SPA_VIDEO_FORMAT_ARGB = 13,
    SPA_VIDEO_FORMAT_ABGR = 14,
    SPA_VIDEO_FORMAT_RGB = 15,
    SPA_VIDEO_FORMAT_BGR = 16,
    SPA_PARAM_BUFFERS_dataType = 6,
    PW_DIRECTION_INPUT = 0,
    PW_STREAM_FLAG_AUTOCONNECT = 1 << 0,
    PW_STREAM_FLAG_MAP_BUFFERS = 1 << 2,
    PW_ID_ANY = 0xffffffffu
};

typedef struct Pw Pw;
struct Pw {
    void *lib;
    void (*init)(int *, char ***);
    void *(*thread_loop_new)(const char *, const void *);
    void (*thread_loop_destroy)(void *);
    int (*thread_loop_start)(void *);
    void (*thread_loop_stop)(void *);
    void (*thread_loop_lock)(void *);
    void (*thread_loop_unlock)(void *);
    void *(*thread_loop_get_loop)(void *);
    void *(*context_new)(void *, void *, size_t);
    void (*context_destroy)(void *);
    void *(*context_connect_fd)(void *, int, void *, size_t);
    void *(*properties_new)(const char *, ...);
    void *(*stream_new)(void *, const char *, void *);
    void (*stream_destroy)(void *);
    void (*stream_add_listener)(void *, struct spa_hook *, const struct pw_stream_events *, void *);
    int (*stream_connect)(void *, int, uint32_t, int, const struct spa_pod **, uint32_t);
    struct pw_buffer *(*stream_dequeue_buffer)(void *);
    int (*stream_queue_buffer)(void *, struct pw_buffer *);
    int (*stream_update_params)(void *, const struct spa_pod **, uint32_t);
};

static Pw pw;
static int pwTried;

static void *sym(void *lib, const char *name) { return dlsym(lib, name); }

static int pw_load(void) {
    if (pw.lib) return 1;
    if (pwTried) return 0;
    pwTried = 1;
    pw.lib = dlopen("libpipewire-0.3.so.0", RTLD_NOW);
    if (!pw.lib) return 0;
    pw.init = sym(pw.lib, "pw_init");
    pw.thread_loop_new = sym(pw.lib, "pw_thread_loop_new");
    pw.thread_loop_destroy = sym(pw.lib, "pw_thread_loop_destroy");
    pw.thread_loop_start = sym(pw.lib, "pw_thread_loop_start");
    pw.thread_loop_stop = sym(pw.lib, "pw_thread_loop_stop");
    pw.thread_loop_lock = sym(pw.lib, "pw_thread_loop_lock");
    pw.thread_loop_unlock = sym(pw.lib, "pw_thread_loop_unlock");
    pw.thread_loop_get_loop = sym(pw.lib, "pw_thread_loop_get_loop");
    pw.context_new = sym(pw.lib, "pw_context_new");
    pw.context_destroy = sym(pw.lib, "pw_context_destroy");
    pw.context_connect_fd = sym(pw.lib, "pw_context_connect_fd");
    pw.properties_new = sym(pw.lib, "pw_properties_new");
    pw.stream_new = sym(pw.lib, "pw_stream_new");
    pw.stream_destroy = sym(pw.lib, "pw_stream_destroy");
    pw.stream_add_listener = sym(pw.lib, "pw_stream_add_listener");
    pw.stream_connect = sym(pw.lib, "pw_stream_connect");
    pw.stream_dequeue_buffer = sym(pw.lib, "pw_stream_dequeue_buffer");
    pw.stream_queue_buffer = sym(pw.lib, "pw_stream_queue_buffer");
    pw.stream_update_params = sym(pw.lib, "pw_stream_update_params");
    if (!pw.init || !pw.thread_loop_new || !pw.stream_connect || !pw.stream_update_params || !pw.context_connect_fd) {
        dlclose(pw.lib);
        pw.lib = NULL;
        return 0;
    }
    pw.init(NULL, NULL);
    return 1;
}

/* ---- latest monitor picture, and the copy that leaves the glass window out ---- */

static pthread_mutex_t shotLock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t *shot;
static int shotW, shotH, shotX, shotY;
static uint64_t shotGen;
static uint32_t *behind;
static int behindW, behindH;
static int winX, winY, winW, winH;
static int needBehind = 1;
/* The WSLg helper composites the windows under the glass window, so that
 * picture is already the desktop behind it and must replace the old one. */
static int shotIsBehind;
static void (*notify)(void);

static int overlaps(int x, int y, int w, int h) {
    return winW > 0 && winH > 0 && x < winX + winW && y < winY + winH && x + w > winX && y + h > winY;
}

static void publish_shot(uint32_t *pixels, int w, int h, int ox, int oy) {
    pthread_mutex_lock(&shotLock);
    free(shot);
    shot = pixels;
    shotW = w;
    shotH = h;
    shotX = ox;
    shotY = oy;
    shotGen++;
    if (behindW != w || behindH != h) {
        free(behind);
        behind = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
        behindW = behind ? w : 0;
        behindH = behind ? h : 0;
        needBehind = 1;
    }
    if (behind) {
        if (hiding || !seeThrough || shotIsBehind) {
            memcpy(behind, pixels, (size_t)w * (size_t)h * sizeof(uint32_t));
            needBehind = 0;
        } else {
            /* Keep the desktop that was under the window; refresh the rest. */
            for (int y = 0; y < h; ++y) {
                int sy = oy + y;
                for (int x = 0; x < w; ++x) {
                    int sx = ox + x;
                    if (sx >= winX && sy >= winY && sx < winX + winW && sy < winY + winH) continue;
                    behind[y * w + x] = pixels[y * w + x];
                }
            }
        }
    }
    pthread_mutex_unlock(&shotLock);
    if (notify) notify();
    UINative_RequestPoll();
}

static uint32_t pack_pixel(const unsigned char *p, int format) {
    unsigned r, g, b;
    switch (format) {
    case SPA_VIDEO_FORMAT_BGRx:
    case SPA_VIDEO_FORMAT_BGRA:
        b = p[0]; g = p[1]; r = p[2];
        break;
    case SPA_VIDEO_FORMAT_RGBx:
    case SPA_VIDEO_FORMAT_RGBA:
        r = p[0]; g = p[1]; b = p[2];
        break;
    case SPA_VIDEO_FORMAT_ARGB:
        r = p[1]; g = p[2]; b = p[3];
        break;
    case SPA_VIDEO_FORMAT_ABGR:
        b = p[1]; g = p[2]; r = p[3];
        break;
    case SPA_VIDEO_FORMAT_RGB:
        r = p[0]; g = p[1]; b = p[2];
        return 0xff000000u | (r << 16) | (g << 8) | b;
    case SPA_VIDEO_FORMAT_BGR:
        b = p[0]; g = p[1]; r = p[2];
        return 0xff000000u | (r << 16) | (g << 8) | b;
    default:
        b = p[0]; g = p[1]; r = p[2];
        break;
    }
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static int pixel_stride(int format) {
    return format == SPA_VIDEO_FORMAT_RGB || format == SPA_VIDEO_FORMAT_BGR ? 3 : 4;
}

/* ---- SPA pods, enough to offer raw video and accept the buffers ---- */

typedef struct { uint8_t *data; uint32_t size, cap; } Pod;

static void pod_bytes(Pod *p, const void *src, uint32_t n) {
    if (p->size + n > p->cap) return;
    memcpy(p->data + p->size, src, n);
    p->size += n;
}

static void pod_raw(Pod *p, const void *src, uint32_t n) {
    uint32_t pad = (n + 7u) & ~7u;
    if (p->size + pad > p->cap) return;
    pod_bytes(p, src, n);
    while (p->size < ((p->size + 7u) & ~7u) && p->size < p->cap) p->data[p->size++] = 0;
    (void)pad;
}

static uint32_t pod_begin(Pod *p, uint32_t type) {
    uint32_t at = p->size;
    struct spa_pod head = {0, type};
    pod_raw(p, &head, 8);
    return at;
}

static void pod_end(Pod *p, uint32_t at) {
    uint32_t size = p->size - at - 8;
    memcpy(p->data + at, &size, 4);
}

static void pod_id(Pod *p, uint32_t v) {
    struct { uint32_t size, type, value, pad; } b = {4, SPA_TYPE_Id, v, 0};
    pod_raw(p, &b, 16);
}
static void pod_int(Pod *p, int32_t v) {
    struct { uint32_t size, type; int32_t value, pad; } b = {4, SPA_TYPE_Int, v, 0};
    pod_raw(p, &b, 16);
}
static void pod_prop(Pod *p, uint32_t key) {
    uint32_t head[2] = {key, 0};
    pod_raw(p, head, 8);
}
static void pod_rect(Pod *p, uint32_t w, uint32_t h) {
    struct { uint32_t size, type, w, h; } b = {8, SPA_TYPE_Rectangle, w, h};
    pod_raw(p, &b, 16);
}
static void pod_frac(Pod *p, uint32_t n, uint32_t d) {
    struct { uint32_t size, type, n, d; } b = {8, SPA_TYPE_Fraction, n, d};
    pod_raw(p, &b, 16);
}

static void pod_choice_id(Pod *p, const uint32_t *ids, int n) {
    uint32_t at = pod_begin(p, 19); /* SPA_TYPE_Choice */
    struct { uint32_t type, flags, csize, ctype; } body = {3, 0, 4, SPA_TYPE_Id}; /* Enum */
    pod_raw(p, &body, 16);
    for (int i = 0; i < n; ++i) pod_bytes(p, &ids[i], 4);
    pod_end(p, at);
    while ((p->size & 7u) && p->size < p->cap) p->data[p->size++] = 0;
}

static void pod_choice_rect(Pod *p, uint32_t w, uint32_t h) {
    uint32_t at = pod_begin(p, 19);
    struct { uint32_t type, flags, csize, ctype, dw, dh, minw, minh, maxw, maxh; } b = {
        1, 0, 8, SPA_TYPE_Rectangle, w, h, 1, 1, 8192, 8192};
    pod_raw(p, &b, 40);
    pod_end(p, at);
}
static void pod_choice_frac(Pod *p) {
    uint32_t at = pod_begin(p, 19);
    struct { uint32_t type, flags, csize, ctype, n, d, minn, mind, maxn, maxd; } b = {
        1, 0, 8, SPA_TYPE_Fraction, 30, 1, 0, 1, 144, 1};
    pod_raw(p, &b, 40);
    pod_end(p, at);
}

static struct spa_pod *build_enum_format(uint8_t *buf, uint32_t cap, uint32_t *outSize) {
    Pod p = {buf, 0, cap};
    uint32_t at = pod_begin(&p, SPA_TYPE_Object);
    uint32_t body[2] = {SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat};
    pod_raw(&p, body, 8);
    pod_prop(&p, SPA_FORMAT_mediaType); pod_id(&p, SPA_MEDIA_TYPE_video);
    pod_prop(&p, SPA_FORMAT_mediaSubtype); pod_id(&p, SPA_MEDIA_SUBTYPE_raw);
    uint32_t formats[] = {
        SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA,
        SPA_VIDEO_FORMAT_ARGB, SPA_VIDEO_FORMAT_RGB
    };
    pod_prop(&p, SPA_FORMAT_VIDEO_format);
    pod_choice_id(&p, formats, 6);
    pod_prop(&p, SPA_FORMAT_VIDEO_size);
    pod_choice_rect(&p, 1920, 1080);
    pod_prop(&p, 0x20004); /* framerate */
    pod_choice_frac(&p);
    pod_end(&p, at);
    *outSize = p.size;
    return (struct spa_pod *)buf;
}

static struct spa_pod *build_buffers(uint8_t *buf, uint32_t cap) {
    Pod p = {buf, 0, cap};
    uint32_t at = pod_begin(&p, SPA_TYPE_Object);
    uint32_t body[2] = {SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers};
    pod_raw(&p, body, 8);
    pod_prop(&p, SPA_PARAM_BUFFERS_dataType);
    pod_int(&p, (1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd));
    pod_end(&p, at);
    return (struct spa_pod *)buf;
}

static int pod_u32(const struct spa_pod *pod, uint32_t *out) {
    if (!pod || pod->size < 4) return 0;
    memcpy(out, (const uint8_t *)pod + 8, 4);
    return 1;
}

static void parse_format(const struct spa_pod *param, int *format, int *w, int *h) {
    if (!param || param->type != SPA_TYPE_Object || param->size < 8) return;
    const uint8_t *p = (const uint8_t *)param + 16;
    const uint8_t *end = (const uint8_t *)param + 8 + param->size;
    while (p + 16 <= end) {
        uint32_t key;
        memcpy(&key, p, 4);
        const struct spa_pod *val = (const struct spa_pod *)(p + 8);
        if (8 + val->size > (uint32_t)(end - (p + 8))) break;
        if (key == (uint32_t)SPA_FORMAT_VIDEO_format) {
            uint32_t v = 0;
            if (val->type == SPA_TYPE_Id) pod_u32(val, &v);
            else if (val->type == 19 && val->size >= 20) memcpy(&v, (const uint8_t *)val + 24, 4);
            *format = (int)v;
        } else if (key == (uint32_t)SPA_FORMAT_VIDEO_size && val->size >= 8) {
            uint32_t wh[2] = {0, 0};
            const uint8_t *body = (const uint8_t *)val + 8;
            if (val->type == SPA_TYPE_Rectangle) memcpy(wh, body, 8);
            else if (val->type == 19 && val->size >= 24) memcpy(wh, body + 16, 8);
            *w = (int)wh[0];
            *h = (int)wh[1];
        }
        uint32_t step = (8 + val->size + 7u) & ~7u;
        p += step;
    }
}

/* ---- stream ---- */

static void *pwLoop, *pwContext, *pwCore, *pwStream;
static struct spa_hook pwHook;
static int videoFormat, videoW, videoH;
static int streamX, streamY;
static volatile int streamLive;

static void on_param(void *data, uint32_t id, const struct spa_pod *param) {
    (void)data;
    if (!param || id != (uint32_t)SPA_PARAM_Format) return;
    parse_format(param, &videoFormat, &videoW, &videoH);
    uint8_t buf[256];
    const struct spa_pod *params[1] = {build_buffers(buf, sizeof buf)};
    pw.stream_update_params(pwStream, params, 1);
}

static void on_process(void *data) {
    (void)data;
    struct pw_buffer *b = pw.stream_dequeue_buffer(pwStream);
    if (!b || !b->buffer || b->buffer->n_datas < 1) {
        if (b) pw.stream_queue_buffer(pwStream, b);
        return;
    }
    struct spa_data *d = &b->buffer->datas[0];
    const unsigned char *src = d->data;
    void *mapped = NULL;
    size_t mappedSize = 0;
    if (!src && d->fd >= 0 && (d->type == SPA_DATA_MemFd || d->type == SPA_DATA_MemPtr)) {
        mappedSize = d->mapoffset + d->maxsize;
        mapped = mmap(NULL, mappedSize, PROT_READ, MAP_SHARED, (int)d->fd, 0);
        if (mapped != MAP_FAILED) src = (const unsigned char *)mapped + d->mapoffset;
        else mapped = NULL;
    }
    int w = videoW, h = videoH, format = videoFormat ? videoFormat : SPA_VIDEO_FORMAT_BGRx;
    int stride = d->chunk && d->chunk->stride ? d->chunk->stride : w * pixel_stride(format);
    uint32_t offset = d->chunk ? d->chunk->offset : 0;
    if (src && w > 0 && h > 0 && w <= 8192 && h <= 8192 && stride >= w * pixel_stride(format)) {
        uint32_t *pixels = malloc((size_t)w * (size_t)h * sizeof(uint32_t));
        if (pixels) {
            int bpp = pixel_stride(format);
            for (int y = 0; y < h; ++y) {
                const unsigned char *row = src + offset + (size_t)y * (size_t)stride;
                for (int x = 0; x < w; ++x) pixels[y * w + x] = pack_pixel(row + x * bpp, format);
            }
            publish_shot(pixels, w, h, streamX, streamY);
            streamLive = 1;
        }
    }
    if (mapped) munmap(mapped, mappedSize);
    pw.stream_queue_buffer(pwStream, b);
}

static const struct pw_stream_events streamEvents = {
    .version = 2,
    .param_changed = on_param,
    .process = on_process,
};

static void stream_stop(void) {
    if (pwLoop) pw.thread_loop_lock(pwLoop);
    if (pwStream) { pw.stream_destroy(pwStream); pwStream = NULL; }
    if (pwContext) { pw.context_destroy(pwContext); pwContext = NULL; }
    pwCore = NULL;
    if (pwLoop) {
        pw.thread_loop_unlock(pwLoop);
        pw.thread_loop_stop(pwLoop);
        pw.thread_loop_destroy(pwLoop);
        pwLoop = NULL;
    }
    streamLive = 0;
}

static int stream_start(int fd, uint32_t node) {
    if (!pw_load() || fd < 0) return 0;
    stream_stop();
    pwLoop = pw.thread_loop_new("mocida-glass", NULL);
    if (!pwLoop || pw.thread_loop_start(pwLoop) < 0) { stream_stop(); return 0; }
    pw.thread_loop_lock(pwLoop);
    pwContext = pw.context_new(pw.thread_loop_get_loop(pwLoop), NULL, 0);
    pwCore = pwContext ? pw.context_connect_fd(pwContext, fd, NULL, 0) : NULL;
    void *props = pw.properties_new(
        "media.type", "Video",
        "media.category", "Capture",
        "media.role", "Screen",
        NULL);
    (void)node;
    pwStream = pwCore ? pw.stream_new(pwCore, "mocida-desktop", props) : NULL;
    if (!pwStream) {
        pw.thread_loop_unlock(pwLoop);
        stream_stop();
        if (fd >= 0) close(fd);
        return 0;
    }
    memset(&pwHook, 0, sizeof pwHook);
    pw.stream_add_listener(pwStream, &pwHook, &streamEvents, NULL);
    uint8_t buf[512];
    uint32_t size = 0;
    const struct spa_pod *params[1] = {build_enum_format(buf, sizeof buf, &size)};
    int ok = pw.stream_connect(pwStream, PW_DIRECTION_INPUT, node,
        PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1) >= 0;
    pw.thread_loop_unlock(pwLoop);
    if (!ok) stream_stop();
    return ok;
}

/* ---- portal ---- */

static GDBusConnection *bus;
static char *sessionPath;
static volatile int portalBusy, portalReady, followOn;
static pthread_t portalThread;
static int portalThreadOn;

static char *sender_token(GDBusConnection *connection) {
    const char *name = g_dbus_connection_get_unique_name(connection);
    if (!name) return NULL;
    if (name[0] == ':') name++;
    char *out = g_strdup(name);
    for (char *p = out; *p; ++p) if (*p == '.') *p = '_';
    return out;
}

typedef struct { GMainLoop *loop; guint32 response; GVariant *results; } Reply;

static void on_response(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface,
                        const gchar *signal, GVariant *params, gpointer data) {
    (void)c; (void)sender; (void)path; (void)iface; (void)signal;
    Reply *reply = data;
    guint32 response = 2;
    GVariant *results = NULL;
    g_variant_get(params, "(u@a{sv})", &response, &results);
    reply->response = response;
    reply->results = results;
    g_main_loop_quit(reply->loop);
}

static int portal_call(const char *method, GVariant *args, char **handleOut) {
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_sync(bus, "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop", "org.freedesktop.portal.ScreenCast", method, args,
        G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 120000, NULL, &err);
    if (!ret) {
        if (err) g_error_free(err);
        return 0;
    }
    const char *handle = NULL;
    g_variant_get(ret, "(&o)", &handle);
    if (handleOut) *handleOut = g_strdup(handle);
    g_variant_unref(ret);
    return 1;
}

static int wait_request(const char *handle, GVariant **results) {
    Reply reply = {g_main_loop_new(NULL, FALSE), 2, NULL};
    guint sub = g_dbus_connection_signal_subscribe(bus, "org.freedesktop.portal.Desktop",
        "org.freedesktop.portal.Request", "Response", handle, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
        on_response, &reply, NULL);
    g_main_loop_run(reply.loop);
    g_dbus_connection_signal_unsubscribe(bus, sub);
    g_main_loop_unref(reply.loop);
    if (reply.response != 0 || !reply.results) {
        if (reply.results) g_variant_unref(reply.results);
        return 0;
    }
    *results = reply.results;
    return 1;
}

static int read_stream(GVariant *results, uint32_t *node) {
    GVariant *streams = g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})"));
    if (!streams || g_variant_n_children(streams) < 1) {
        if (streams) g_variant_unref(streams);
        return 0;
    }
    GVariant *one = g_variant_get_child_value(streams, 0);
    GVariant *props = NULL;
    g_variant_get(one, "(u@a{sv})", node, &props);
    if (props) {
        GVariant *pos = g_variant_lookup_value(props, "position", G_VARIANT_TYPE("(ii)"));
        GVariant *size = g_variant_lookup_value(props, "size", G_VARIANT_TYPE("(ii)"));
        if (pos) {
            gint32 x = 0, y = 0;
            g_variant_get(pos, "(ii)", &x, &y);
            streamX = x;
            streamY = y;
            g_variant_unref(pos);
        }
        if (size) g_variant_unref(size);
        g_variant_unref(props);
    }
    g_variant_unref(one);
    g_variant_unref(streams);
    return 1;
}

static int portal_open(void) {
    GError *err = NULL;
    bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!bus) { if (err) g_error_free(err); return 0; }
    char *sender = sender_token(bus);
    if (!sender) return 0;
    char token[64], sessionToken[64], path[256];
    snprintf(token, sizeof token, "mocida%u", (unsigned)getpid());
    snprintf(sessionToken, sizeof sessionToken, "mocidas%u", (unsigned)getpid());
    snprintf(path, sizeof path, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);

    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(token));
    g_variant_builder_add(&opts, "{sv}", "session_handle_token", g_variant_new_string(sessionToken));
    char *handle = NULL;
    if (!portal_call("CreateSession", g_variant_new("(a{sv})", &opts), &handle)) { g_free(sender); return 0; }
    GVariant *results = NULL;
    int ok = wait_request(handle, &results);
    g_free(handle);
    if (!ok) { g_free(sender); return 0; }
    const char *session = NULL;
    if (!g_variant_lookup(results, "session_handle", "&s", &session) || !session) {
        g_variant_unref(results);
        g_free(sender);
        return 0;
    }
    sessionPath = g_strdup(session);
    g_variant_unref(results);

    snprintf(token, sizeof token, "mocidasel%u", (unsigned)getpid());
    snprintf(path, sizeof path, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(token));
    g_variant_builder_add(&opts, "{sv}", "types", g_variant_new_uint32(1));
    g_variant_builder_add(&opts, "{sv}", "multiple", g_variant_new_boolean(FALSE));
    g_variant_builder_add(&opts, "{sv}", "cursor_mode", g_variant_new_uint32(1));
    g_variant_builder_add(&opts, "{sv}", "persist_mode", g_variant_new_uint32(2));
    handle = NULL;
    ok = portal_call("SelectSources", g_variant_new("(oa{sv})", sessionPath, &opts), &handle);
    if (ok) {
        results = NULL;
        ok = wait_request(handle, &results);
        if (results) g_variant_unref(results);
    }
    g_free(handle);
    if (!ok) { g_free(sender); return 0; }

    snprintf(token, sizeof token, "mocidago%u", (unsigned)getpid());
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(token));
    handle = NULL;
    ok = portal_call("Start", g_variant_new("(osa{sv})", sessionPath, "", &opts), &handle);
    uint32_t node = PW_ID_ANY;
    if (ok) {
        results = NULL;
        ok = wait_request(handle, &results) && read_stream(results, &node);
        if (results) g_variant_unref(results);
    }
    g_free(handle);
    if (!ok) { g_free(sender); return 0; }

    GVariantBuilder remote;
    g_variant_builder_init(&remote, G_VARIANT_TYPE("a{sv}"));
    GUnixFDList *fds = NULL;
    GVariant *ret = g_dbus_connection_call_with_unix_fd_list_sync(bus, "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop", "org.freedesktop.portal.ScreenCast", "OpenPipeWireRemote",
        g_variant_new("(oa{sv})", sessionPath, &remote), G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE, 15000, NULL, &fds, NULL, &err);
    g_free(sender);
    if (!ret) { if (err) g_error_free(err); if (fds) g_object_unref(fds); return 0; }
    gint32 index = -1;
    g_variant_get(ret, "(h)", &index);
    g_variant_unref(ret);
    int fd = fds ? g_unix_fd_list_get(fds, index, &err) : -1;
    if (fds) g_object_unref(fds);
    if (fd < 0) { if (err) g_error_free(err); return 0; }
    return stream_start(fd, node);
}

static int load_pixbuf(const char *path, int ox, int oy) {
    GError *err = NULL;
    GdkPixbuf *pix = gdk_pixbuf_new_from_file(path, &err);
    if (!pix) { if (err) g_error_free(err); return 0; }
    int w = gdk_pixbuf_get_width(pix), h = gdk_pixbuf_get_height(pix);
    int stride = gdk_pixbuf_get_rowstride(pix), n = gdk_pixbuf_get_n_channels(pix);
    const unsigned char *src = gdk_pixbuf_get_pixels(pix);
    uint32_t *pixels = NULL;
    if (w > 0 && h > 0 && w <= 8192 && h <= 8192 && n >= 3)
        pixels = malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (pixels) {
        for (int y = 0; y < h; ++y) {
            const unsigned char *row = src + (size_t)y * (size_t)stride;
            for (int x = 0; x < w; ++x) {
                const unsigned char *p = row + x * n;
                pixels[y * w + x] = 0xff000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            }
        }
        publish_shot(pixels, w, h, ox, oy);
    }
    g_object_unref(pix);
    return pixels != NULL;
}

static int grim_once(void) {
    char tmpl[] = "/tmp/mocida-glass-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return 0;
    close(fd);
    char cmd[160];
    snprintf(cmd, sizeof cmd, "grim -t png '%s' >/dev/null 2>&1", tmpl);
    int ok = system(cmd) == 0 && load_pixbuf(tmpl, 0, 0);
    unlink(tmpl);
    return ok;
}

static int screenshot_portal(void) {
    if (!bus) {
        GError *err = NULL;
        bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
        if (!bus) { if (err) g_error_free(err); return 0; }
    }
    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "interactive", g_variant_new_boolean(FALSE));
    g_variant_builder_add(&opts, "{sv}", "modal", g_variant_new_boolean(FALSE));
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_sync(bus, "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Screenshot", "Screenshot",
        g_variant_new("(sa{sv})", "", &opts), G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE, 15000, NULL, &err);
    if (!ret) { if (err) g_error_free(err); return 0; }
    const char *handle = NULL;
    g_variant_get(ret, "(&o)", &handle);
    char *owned = g_strdup(handle);
    g_variant_unref(ret);
    GVariant *results = NULL;
    int ok = wait_request(owned, &results);
    g_free(owned);
    if (!ok) return 0;
    const char *uri = NULL;
    ok = g_variant_lookup(results, "uri", "&s", &uri) && uri;
    char *file = ok ? g_filename_from_uri(uri, NULL, NULL) : NULL;
    g_variant_unref(results);
    if (!file) return 0;
    ok = load_pixbuf(file, 0, 0);
    g_free(file);
    return ok;
}

/* ---- WSLg: the Windows desktop is the picture behind the glass ---- */

static pid_t wslPid;
static int wslIn = -1, wslOut = -1;
static int wslReady;
static pthread_mutex_t wslLock = PTHREAD_MUTEX_INITIALIZER;

static int io_exact(int fd, void *buf, size_t n, int writing) {
    unsigned char *p = buf;
    size_t got = 0;
    while (got < n) {
        if (!writing) {
            struct pollfd wait = {fd, POLLIN, 0};
            /* A helper that never answers must not freeze the pill. */
            if (poll(&wait, 1, 1500) <= 0) return 0;
        }
        ssize_t r = writing ? write(fd, p + got, n - got) : read(fd, p + got, n - got);
        if (r <= 0) return 0;
        got += (size_t)r;
    }
    return 1;
}

static int wsl_i32(int fd, int32_t *v, int writing) {
    return io_exact(fd, v, 4, writing);
}

int mocida_wsl_session(void) {
    /* Asked on every frame, and it never changes. */
    static int known = -1;
    if (known < 0) known = access("/mnt/c/Windows/System32/cmd.exe", F_OK) == 0;
    return known;
}

static int wsl_compile(char *exe, size_t exeLen) {
    const char *home = getenv("HOME");
    if (!home) return 0;
    char dir[512], src[560];
    snprintf(dir, sizeof dir, "%s/.cache/mocida", home);
    g_mkdir_with_parents(dir, 0755);
    snprintf(src, sizeof src, "%s/wsl_glass.cs", dir);
    snprintf(exe, exeLen, "%s/wsl_glass.exe", dir);
    int stale = 1;
    FILE *old = fopen(src, "rb");
    if (old) {
        fseek(old, 0, SEEK_END);
        long n = ftell(old);
        fseek(old, 0, SEEK_SET);
        if (n == (long)strlen(mocida_wsl_glass_cs)) {
            char *prev = malloc((size_t)n + 1);
            if (prev && fread(prev, 1, (size_t)n, old) == (size_t)n && memcmp(prev, mocida_wsl_glass_cs, (size_t)n) == 0)
                stale = 0;
            free(prev);
        }
        fclose(old);
    }
    FILE *f = fopen(src, "wb");
    if (!f) return 0;
    fputs(mocida_wsl_glass_cs, f);
    fclose(f);
    if (!stale && access(exe, F_OK) == 0) { chmod(exe, 0755); return 1; }
    remove(exe);
    const char *csc = "/mnt/c/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe";
    if (access(csc, F_OK) != 0) return 0;
    char *wsrc = g_filename_to_utf8(src, -1, NULL, NULL, NULL);
    gchar *outUri = NULL;
    /* csc is a Windows program: give it Windows paths. */
    gchar *winSrc = NULL, *winExe = NULL;
    {
        gchar *argv[] = {"wslpath", "-w", src, NULL};
        gchar *stdoutText = NULL;
        if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &stdoutText, NULL, NULL, NULL) && stdoutText) {
            winSrc = g_strstrip(stdoutText);
        }
    }
    {
        gchar *argv[] = {"wslpath", "-w", exe, NULL};
        gchar *stdoutText = NULL;
        if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &stdoutText, NULL, NULL, NULL) && stdoutText) {
            winExe = g_strstrip(stdoutText);
        }
    }
    (void)wsrc; (void)outUri;
    if (!winSrc || !winExe) { g_free(winSrc); g_free(winExe); return 0; }
    gchar *outArg = g_strdup_printf("-out:%s", winExe);
    gchar *argv[] = {(gchar *)csc, "-nologo", "-r:System.Windows.Forms.dll", "-r:System.Drawing.dll", outArg, winSrc, NULL};
    gint status = 0;
    gboolean ok = g_spawn_sync(NULL, argv, NULL, 0, NULL, NULL, NULL, NULL, &status, NULL) && g_spawn_check_wait_status(status, NULL);
    g_free(outArg); g_free(winSrc); g_free(winExe);
    if (!ok || access(exe, F_OK) != 0) return 0;
    chmod(exe, 0755);
    return 1;
}

static int wsl_start(void) {
    if (wslReady) return 1;
    if (!mocida_wsl_session()) return 0;
    char exe[560];
    if (!wsl_compile(exe, sizeof exe)) return 0;
    int toHelper[2], fromHelper[2];
    if (pipe(toHelper) || pipe(fromHelper)) return 0;
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        dup2(toHelper[0], 0);
        dup2(fromHelper[1], 1);
        close(toHelper[0]); close(toHelper[1]);
        close(fromHelper[0]); close(fromHelper[1]);
        execl(exe, exe, (char *)NULL);
        _exit(127);
    }
    close(toHelper[0]);
    close(fromHelper[1]);
    wslPid = pid;
    wslIn = toHelper[1];
    wslOut = fromHelper[0];
    wslReady = 1;
    return 1;
}

static void wsl_stop(void) {
    if (!wslReady) return;
    close(wslIn);
    close(wslOut);
    wslIn = wslOut = -1;
    if (wslPid > 0) {
        kill(wslPid, SIGTERM);
        waitpid(wslPid, NULL, 0);
    }
    wslPid = 0;
    wslReady = 0;
}

/* Foreign-window calls share this helper. The caller holds the lock between
 * mocida_wsl_lock and mocida_wsl_unlock, and uses the two pipes itself. */
int mocida_wsl_lock(int *inFd, int *outFd) {
    if (!inFd || !outFd || !wsl_start()) return 0;
    pthread_mutex_lock(&wslLock);
    *inFd = wslIn;
    *outFd = wslOut;
    return 1;
}

void mocida_wsl_unlock(void) { pthread_mutex_unlock(&wslLock); }

static int wsl_bind_locked(int32_t w, int32_t h) {
    const char *title = captureWindow ? gtk_window_get_title(GTK_WINDOW(captureWindow)) : "";
    if (!title) title = "";
    int32_t cmd = 3, n = (int32_t)strlen(title), ok = 0;
    if (w < 1) w = winW;
    if (h < 1) h = winH;
    if ((w < 1 || h < 1) && captureWindow) {
        int cw = 0, ch = 0;
        gtk_window_get_size(GTK_WINDOW(captureWindow), &cw, &ch);
        if (w < 1) w = cw;
        if (h < 1) h = ch;
    }
    if (!wsl_i32(wslIn, &cmd, 1) || !wsl_i32(wslIn, &n, 1)) return 0;
    if (n > 0 && !io_exact(wslIn, (void *)title, (size_t)n, 1)) return 0;
    if (!wsl_i32(wslIn, &w, 1) || !wsl_i32(wslIn, &h, 1) || !wsl_i32(wslOut, &ok, 0)) return 0;
    return ok;
}

int mocida_wsl_window_frame(UINativeRect *frame) {
    if (!frame || !wsl_start()) return 0;
    pthread_mutex_lock(&wslLock);
    int32_t cmd = 5, ok = 0, x = 0, y = 0, w = 0, h = 0;
    int good = wsl_bind_locked(0, 0) && wsl_i32(wslIn, &cmd, 1) && wsl_i32(wslOut, &ok, 0) && ok &&
               wsl_i32(wslOut, &x, 0) && wsl_i32(wslOut, &y, 0) && wsl_i32(wslOut, &w, 0) && wsl_i32(wslOut, &h, 0);
    pthread_mutex_unlock(&wslLock);
    if (!good || w < 1 || h < 1) return 0;
    *frame = (UINativeRect){x, y, w, h};
    return 1;
}

int mocida_wsl_window_move(const UINativeRect *frame) {
    if (!frame || !wsl_start()) return 0;
    pthread_mutex_lock(&wslLock);
    int32_t cmd = 4, ok = 0;
    int32_t x = frame->x, y = frame->y, w = frame->width, h = frame->height;
    int good = wsl_bind_locked(frame->width, frame->height) && wsl_i32(wslIn, &cmd, 1) && wsl_i32(wslIn, &x, 1) && wsl_i32(wslIn, &y, 1) &&
               wsl_i32(wslIn, &w, 1) && wsl_i32(wslIn, &h, 1) && wsl_i32(wslOut, &ok, 0);
    pthread_mutex_unlock(&wslLock);
    return good && ok;
}

int UINative_HotkeyPressed(void) {
    if (!mocida_wsl_session() || !wsl_start()) return 0;
    pthread_mutex_lock(&wslLock);
    int32_t cmd = 19, hit = 0;
    int good = wsl_i32(wslIn, &cmd, 1) && wsl_i32(wslOut, &hit, 0);
    if (!good) wsl_stop();
    pthread_mutex_unlock(&wslLock);
    return good && hit;
}

int mocida_wsl_cursor(int32_t *x, int32_t *y) {
    if (!x || !y || !wsl_start()) return 0;
    pthread_mutex_lock(&wslLock);
    int32_t cmd = 2, ok = 0, cx = 0, cy = 0;
    int good = wsl_i32(wslIn, &cmd, 1) && wsl_i32(wslOut, &ok, 0) && ok && wsl_i32(wslOut, &cx, 0) && wsl_i32(wslOut, &cy, 0);
    pthread_mutex_unlock(&wslLock);
    if (!good) return 0;
    *x = cx; *y = cy;
    return 1;
}

static int wsl_show(int visible) {
    if (!wsl_start()) return 0;
    pthread_mutex_lock(&wslLock);
    int32_t cmd = 7, v = visible, ok = 0;
    int good = wsl_bind_locked(0, 0) && wsl_i32(wslIn, &cmd, 1) && wsl_i32(wslIn, &v, 1) && wsl_i32(wslOut, &ok, 0);
    pthread_mutex_unlock(&wslLock);
    return good && ok;
}

static int wsl_capture_once(void) {
    if (!wsl_start()) return 0;
    /* The UI thread publishes the frame. Asking Windows for the title from
     * this thread deadlocks when the UI thread is inside the same helper. */
    UINativeRect frame = {winX, winY, winW, winH};
    if (frame.width < 1 || frame.height < 1) return 0;
    /* The helper paints the windows under this one, the same picture the
     * Windows pill captures. The glass window itself stays out, so the UI
     * thread does not have to hide it for the shot. */
    pthread_mutex_lock(&wslLock);
    int32_t cmd = 6, ok = 0, w = 0, h = 0;
    int32_t x = frame.x, y = frame.y, cw = frame.width, ch = frame.height;
    int sent = wsl_i32(wslIn, &cmd, 1) && wsl_i32(wslIn, &x, 1) && wsl_i32(wslIn, &y, 1) &&
               wsl_i32(wslIn, &cw, 1) && wsl_i32(wslIn, &ch, 1) && wsl_i32(wslOut, &ok, 0);
    uint32_t *pixels = NULL;
    if (sent && ok && wsl_i32(wslOut, &w, 0) && wsl_i32(wslOut, &h, 0) && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
        pixels = malloc((size_t)w * (size_t)h * 4);
        if (!pixels || !io_exact(wslOut, pixels, (size_t)w * (size_t)h * 4, 0)) {
            free(pixels);
            pixels = NULL;
        }
    }
    pthread_mutex_unlock(&wslLock);
    if (!pixels) return 0;
    /* The helper writes BGRA, the same byte order pack_pixel expects. */
    for (int i = 0; i < w * h; ++i) {
        unsigned char *p = (unsigned char *)&pixels[i];
        pixels[i] = pack_pixel(p, SPA_VIDEO_FORMAT_BGRA);
    }
    shotIsBehind = 1;
    publish_shot(pixels, w, h, frame.x, frame.y);
    shotIsBehind = 0;
    return 1;
}

int mocida_x11_cursor(int32_t *x, int32_t *y) {
    if (!x || !y || !getenv("DISPLAY") || !getenv("DISPLAY")[0]) return 0;
    static void *lib;
    static void *(*openDisplay)(const char *);
    static unsigned long (*rootWindow)(void *);
    static int (*query)(void *, unsigned long, unsigned long *, unsigned long *, int *, int *, int *, int *, unsigned *);
    static int (*closeDisplay)(void *);
    if (!lib) {
        lib = dlopen("libX11.so.6", RTLD_NOW);
        if (!lib) return 0;
        openDisplay = dlsym(lib, "XOpenDisplay");
        rootWindow = dlsym(lib, "XDefaultRootWindow");
        query = dlsym(lib, "XQueryPointer");
        closeDisplay = dlsym(lib, "XCloseDisplay");
    }
    if (!openDisplay || !rootWindow || !query || !closeDisplay) return 0;
    void *display = openDisplay(NULL);
    if (!display) return 0;
    unsigned long root = rootWindow(display), rootRet = 0, child = 0;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned mask = 0;
    int ok = query(display, root, &rootRet, &child, &rx, &ry, &wx, &wy, &mask);
    closeDisplay(display);
    if (!ok) return 0;
    *x = rx; *y = ry;
    return 1;
}

static void *portal_main(void *arg) {
    (void)arg;
    portalBusy = 1;
    if (mocida_wsl_session() && wsl_start()) {
        portalReady = 1;
        portalBusy = 0;
        while (followOn) {
            wsl_capture_once();
            g_usleep(hiding ? 10000 : 40000);
        }
        return NULL;
    }
    if (!portal_open()) {
        /* The stream needs the desktop's permission. Until a frame arrives, a
         * compositor grab or the screenshot portal still gives the glass a picture. */
        if (!grim_once()) screenshot_portal();
    }
    portalReady = 1;
    portalBusy = 0;
    while (followOn && !streamLive) {
        if (!grim_once()) screenshot_portal();
        for (int i = 0; i < 8 && followOn && !streamLive; ++i) g_usleep(50000);
    }
    return NULL;
}

void UINative_DesktopFollow(void) {
    const char *wayland = getenv("WAYLAND_DISPLAY");
    const char *backend = getenv("GDK_BACKEND");
    if (!wayland || !*wayland || (backend && strcmp(backend, "x11") == 0)) return;
    followOn = 1;
    needBehind = 1;
    if (!portalThreadOn) {
        portalThreadOn = 1;
        pthread_create(&portalThread, NULL, portal_main, NULL);
    }
}

void UINative_DesktopStop(void) {
    followOn = 0;
    if (portalThreadOn) {
        pthread_join(portalThread, NULL);
        portalThreadOn = 0;
    }
    stream_stop();
    if (sessionPath && bus) {
        g_dbus_connection_call(bus, "org.freedesktop.portal.Desktop", sessionPath,
            "org.freedesktop.portal.Session", "Close", NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL, NULL);
    }
    g_free(sessionPath);
    sessionPath = NULL;
    wsl_stop();
    pthread_mutex_lock(&shotLock);
    free(shot); shot = NULL;
    free(behind); behind = NULL;
    shotW = shotH = behindW = behindH = 0;
    pthread_mutex_unlock(&shotLock);
}

void UINative_DesktopNotify(void (*cb)(void)) { notify = cb; }

void UINative_DesktopSetWindow(int32_t x, int32_t y, int32_t width, int32_t height) {
    int moved = x != winX || y != winY || width != winW || height != winH;
    winX = x; winY = y; winW = width; winH = height;
    if (moved) needBehind = 1;
}

int UINative_DesktopNeedBehind(void) { return seeThrough && needBehind; }

static gboolean reveal_window(gpointer data) {
    (void)data;
    hideTimer = 0;
    hiding = 0;
    if (captureWindow) gtk_widget_set_opacity(captureWindow, 1.0);
    UINative_RequestPoll();
    return G_SOURCE_REMOVE;
}

void UINative_DesktopPump(void) {
    /* WSLg capture already leaves this window out. Hiding it would only blink. */
    if (mocida_wsl_session()) return;
    if (!captureWindow || !seeThrough || !needBehind || hiding) return;
    /* One compositor frame with the glass window invisible, so the monitor
     * picture is the desktop behind it rather than the glass itself. */
    hiding = 1;
    gtk_widget_set_opacity(captureWindow, 0.0);
    if (hideTimer) g_source_remove(hideTimer);
    hideTimer = g_timeout_add(160, reveal_window, NULL);
}

int UINative_DesktopCopy(int32_t *x, int32_t *y, int32_t *width, int32_t *height,
                         uint64_t *generation, uint32_t *pixels, int32_t capacity) {
    pthread_mutex_lock(&shotLock);
    int w = behind ? behindW : 0, h = behind ? behindH : 0;
    if (x) *x = shotX;
    if (y) *y = shotY;
    if (width) *width = w;
    if (height) *height = h;
    if (generation) *generation = shotGen;
    int ok = w > 0 && h > 0 && behind;
    if (ok && pixels) {
        if (capacity < w * h) ok = 0;
        else memcpy(pixels, behind, (size_t)w * (size_t)h * sizeof(uint32_t));
    }
    pthread_mutex_unlock(&shotLock);
    return ok;
}
