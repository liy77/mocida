/* What a Wayland session lets a program do only with the person's permission, asked once through
 * xdg-desktop-portal and remembered: see the screen and use the mouse and the keyboard (one
 * RemoteDesktop + ScreenCast session) and a shortcut that works everywhere (GlobalShortcuts). */
#define _POSIX_C_SOURCE 200809L
#include <uikit/native.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DESKTOP "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define REMOTE "org.freedesktop.portal.RemoteDesktop"
#define CAST "org.freedesktop.portal.ScreenCast"
#define KEYS "org.freedesktop.portal.GlobalShortcuts"

int mocida_wsl_session(void);

int mocida_wayland_desktop(void) {
    const char *wayland = getenv("WAYLAND_DISPLAY");
    return wayland && *wayland;
}

/* ---- requests ---- */

static GDBusConnection *session_bus(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static GDBusConnection *bus;
    pthread_mutex_lock(&lock);
    if (!bus && (bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL)) != NULL) {
        /* So that the permission is kept under the app's own name. */
        const char *app = g_getenv("MOCIDA_APP_ID");
        GVariant *done = app ? g_dbus_connection_call_sync(bus, DESKTOP, PATH, "org.freedesktop.host.portal.Registry", "Register",
            g_variant_new("(sa{sv})", app, NULL), NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL) : NULL;
        if (done) g_variant_unref(done);
    }
    pthread_mutex_unlock(&lock);
    return bus;
}

static uint32_t portal_version(const char *iface) {
    GDBusConnection *bus = session_bus();
    GVariant *ret = bus ? g_dbus_connection_call_sync(bus, DESKTOP, PATH, "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", iface, "version"), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL) : NULL;
    if (!ret) return 0;
    GVariant *value = NULL;
    g_variant_get(ret, "(v)", &value);
    uint32_t version = value && g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32) ? g_variant_get_uint32(value) : 0;
    if (value) g_variant_unref(value);
    g_variant_unref(ret);
    return version;
}

typedef struct { GMainLoop *loop; guint32 response; GVariant *results; } Reply;

static void on_reply(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                     const char *signal, GVariant *params, gpointer data) {
    (void)c; (void)sender; (void)path; (void)iface; (void)signal;
    Reply *reply = data;
    if (!reply->results) g_variant_get(params, "(u@a{sv})", &reply->response, &reply->results);
    g_main_loop_quit(reply->loop);
}

static gboolean give_up(gpointer loop) {
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

/* Asks and waits for the answer, which may be the person's. `before` holds what goes before the
 * options in the call; the options get a handle_token. NULL when refused. */
static GVariant *ask(const char *iface, const char *method, GVariant **before, int count, GVariantBuilder *options, int seconds) {
    static gint number;
    GDBusConnection *bus = session_bus();
    if (!bus) return NULL;
    char token[48], path[256], *name = g_strdup(g_dbus_connection_get_unique_name(bus) + 1);
    snprintf(token, sizeof token, "mocida%d_%d", (int)getpid(), g_atomic_int_add(&number, 1));
    snprintf(path, sizeof path, PATH "/request/%s/%s", g_strdelimit(name, ".", '_'), token);
    g_free(name);
    g_variant_builder_add(options, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *parts[5];
    for (int i = 0; i < count; i++) parts[i] = before[i];
    parts[count] = g_variant_builder_end(options);

    GMainContext *context = g_main_context_new();
    g_main_context_push_thread_default(context);
    Reply reply = {g_main_loop_new(context, FALSE), 2, NULL};
    guint sub = g_dbus_connection_signal_subscribe(bus, DESKTOP, "org.freedesktop.portal.Request", "Response", path, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, on_reply, &reply, NULL);
    GVariant *ret = g_dbus_connection_call_sync(bus, DESKTOP, PATH, iface, method, g_variant_new_tuple(parts, count + 1),
        NULL, G_DBUS_CALL_FLAGS_NONE, 30000, NULL, NULL);
    if (ret) {
        g_variant_unref(ret);
        GSource *limit = g_timeout_source_new_seconds((guint)seconds);
        g_source_set_callback(limit, give_up, reply.loop, NULL);
        g_source_attach(limit, context);
        g_main_loop_run(reply.loop);
        g_source_destroy(limit);
        g_source_unref(limit);
    }
    g_dbus_connection_signal_unsubscribe(bus, sub);
    g_main_context_pop_thread_default(context);
    g_main_loop_unref(reply.loop);
    g_main_context_unref(context);
    if (reply.response != 0 && reply.results) {
        g_variant_unref(reply.results);
        reply.results = NULL;
    }
    return reply.results;
}

static char *create_session(const char *iface, const char *token) {
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "session_handle_token", g_variant_new_string(token));
    GVariant *results = ask(iface, "CreateSession", NULL, 0, &options, 30);
    char *path = NULL;
    if (results) {
        GVariant *value = g_variant_lookup_value(results, "session_handle", NULL);
        if (value) { path = g_variant_dup_string(value, NULL); g_variant_unref(value); }
        g_variant_unref(results);
    }
    return path;
}

/* ---- the screen, the mouse and the keyboard ---- */

static pthread_mutex_t opening = PTHREAD_MUTEX_INITIALIZER;
static char *desk;                /* the session */
static volatile uint32_t devices; /* what may be used: 1 keyboard, 2 pointer */
static uint32_t node;
static UINativeRect area;         /* what the stream shows, in desktop coordinates */
static gint64 refused;
static guint closing;
static volatile int gone;         /* the session ended by itself */

static char *token_file(void) {
    const char *app = g_getenv("MOCIDA_APP_ID");
    char *dir = g_build_filename(g_get_user_data_dir(), app ? app : "mocida", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *file = g_build_filename(dir, "screen-permission", NULL);
    g_free(dir);
    return file;
}

static void on_closed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                      const char *signal, GVariant *params, gpointer data) {
    (void)c; (void)sender; (void)path; (void)iface; (void)signal; (void)params; (void)data;
    /* The person stopped sharing. */
    devices = 0;
    refused = g_get_monotonic_time();
    gone = 1;
}

static void read_streams(GVariant *results) {
    GVariant *streams = g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})"));
    if (!streams) return;
    if (g_variant_n_children(streams) > 0) {
        GVariant *props = NULL;
        g_variant_get_child(streams, 0, "(u@a{sv})", &node, &props);
        area = (UINativeRect){0, 0, 0, 0};
        g_variant_lookup(props, "position", "(ii)", &area.x, &area.y);
        g_variant_lookup(props, "size", "(ii)", &area.width, &area.height);
        g_variant_unref(props);
    }
    g_variant_unref(streams);
}

/* Opens the session, asking the person the first time. */
static int open_locked(void) {
    if (gone) {
        g_free(desk);
        desk = NULL;
        gone = 0;
    }
    if (desk) return 1;
    /* A no is a no for a while. */
    if (refused && g_get_monotonic_time() - refused < 60 * G_USEC_PER_SEC) return 0;
    int remote = portal_version(REMOTE) > 0;
    if (!remote && !portal_version(CAST)) return 0;
    char *file = token_file(), *token = NULL, *path = create_session(remote ? REMOTE : CAST, "mocidadesk");
    g_file_get_contents(file, &token, NULL, NULL);
    int ok = path != NULL;
    GVariantBuilder options;
    if (ok && remote) {
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&options, "{sv}", "types", g_variant_new_uint32(3));
        if (portal_version(REMOTE) >= 2) {
            g_variant_builder_add(&options, "{sv}", "persist_mode", g_variant_new_uint32(2));
            if (token && *token) g_variant_builder_add(&options, "{sv}", "restore_token", g_variant_new_string(token));
        }
        GVariant *before[] = {g_variant_new_object_path(path)};
        GVariant *results = ask(REMOTE, "SelectDevices", before, 1, &options, 30);
        ok = results != NULL;
        if (results) g_variant_unref(results);
    }
    if (ok) {
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&options, "{sv}", "types", g_variant_new_uint32(1));
        g_variant_builder_add(&options, "{sv}", "multiple", g_variant_new_boolean(FALSE));
        g_variant_builder_add(&options, "{sv}", "cursor_mode", g_variant_new_uint32(1));
        if (!remote && portal_version(CAST) >= 4) {
            g_variant_builder_add(&options, "{sv}", "persist_mode", g_variant_new_uint32(2));
            if (token && *token) g_variant_builder_add(&options, "{sv}", "restore_token", g_variant_new_string(token));
        }
        GVariant *before[] = {g_variant_new_object_path(path)};
        GVariant *results = ask(CAST, "SelectSources", before, 1, &options, 30);
        ok = results != NULL;
        if (results) g_variant_unref(results);
    }
    if (ok) {
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        GVariant *before[] = {g_variant_new_object_path(path), g_variant_new_string("")};
        GVariant *results = ask(remote ? REMOTE : CAST, "Start", before, 2, &options, 180);
        ok = results != NULL;
        if (results) {
            const char *again = NULL;
            node = 0;
            read_streams(results);
            uint32_t allowed = 0;
            g_variant_lookup(results, "devices", "u", &allowed);
            devices = allowed;
            /* The screen without the mouse and the keyboard is not kept: the person could never
             * turn them on, as the desktop would not ask again. */
            if (remote && !(allowed & 2)) remove(file);
            else if (g_variant_lookup(results, "restore_token", "&s", &again) && again && *again) g_file_set_contents(file, again, -1, NULL);
            g_variant_unref(results);
        }
    }
    if (ok) {
        desk = path;
        path = NULL;
        closing = g_dbus_connection_signal_subscribe(session_bus(), DESKTOP, "org.freedesktop.portal.Session", "Closed", desk, NULL,
            G_DBUS_SIGNAL_FLAGS_NONE, on_closed, NULL, NULL);
        /* The desktop makes the pointer at its first motion and loses what comes right after:
         * one that goes nowhere has it ready. */
        if (devices & 2) g_dbus_connection_call(session_bus(), DESKTOP, PATH, REMOTE, "NotifyPointerMotion",
            g_variant_new("(oa{sv}dd)", desk, NULL, 0.0, 0.0), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
        /* The same with the keyboard and its first key: one that means nothing (KEY_UNKNOWN). */
        for (uint32_t down = 2; (devices & 1) && down-- > 0;)
            g_dbus_connection_call(session_bus(), DESKTOP, PATH, REMOTE, "NotifyKeyboardKeycode",
                g_variant_new("(oa{sv}iu)", desk, NULL, 240, down), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    } else {
        refused = g_get_monotonic_time();
    }
    g_free(path);
    g_free(token);
    g_free(file);
    return ok;
}

/* The screen as a PipeWire stream: its connection (-1 without permission), node and place. */
int mocida_portal_screen(uint32_t *stream, UINativeRect *place) {
    pthread_mutex_lock(&opening);
    int fd = -1;
    if (open_locked() && node) {
        GUnixFDList *fds = NULL;
        GVariant *ret = g_dbus_connection_call_with_unix_fd_list_sync(session_bus(), DESKTOP, PATH, CAST, "OpenPipeWireRemote",
            g_variant_new("(oa{sv})", desk, NULL), G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 15000, NULL, &fds, NULL, NULL);
        if (ret) {
            gint32 index = -1;
            g_variant_get(ret, "(h)", &index);
            g_variant_unref(ret);
            if (fds) fd = g_unix_fd_list_get(fds, index, NULL);
        }
        if (fds) g_object_unref(fds);
        *stream = node;
        *place = area;
    }
    pthread_mutex_unlock(&opening);
    return fd;
}

/* Lets go of the screen: the desktop stops saying that it is shared. */
void mocida_portal_close(void) {
    pthread_mutex_lock(&opening);
    if (desk && closing) g_dbus_connection_signal_unsubscribe(session_bus(), closing);
    closing = 0;
    if (desk && !gone) g_dbus_connection_call(session_bus(), DESKTOP, desk, "org.freedesktop.portal.Session", "Close", NULL, NULL,
        G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL, NULL);
    g_free(desk);
    desk = NULL;
    devices = 0;
    gone = 0;
    pthread_mutex_unlock(&opening);
}

/* The monitor that is shared; 0 before the permission. */
int mocida_portal_area(UINativeRect *place) {
    if (!desk || area.width < 1) return 0;
    *place = area;
    return 1;
}

/* Whether the mouse (2) or the keyboard (1) goes through the portal; asks when it was not yet. */
int mocida_portal_uses(uint32_t device) {
    if (!mocida_wayland_desktop() || mocida_wsl_session()) return 0;
    if (devices & device) return 1;
    pthread_mutex_lock(&opening);
    open_locked();
    pthread_mutex_unlock(&opening);
    return (devices & device) != 0;
}

/* Why the mouse and the keyboard cannot be used: 0 they can, 1 the person left them off, 2 this
 * desktop does not offer them. */
int mocida_portal_muted(void) {
    if (!mocida_wayland_desktop() || mocida_wsl_session() || mocida_portal_uses(2)) return 0;
    return portal_version(REMOTE) > 0 ? 1 : 2;
}

static int notify(const char *method, GVariant *first, GVariant *second, GVariant *third) {
    GDBusConnection *bus = session_bus();
    pthread_mutex_lock(&opening);
    char *path = g_strdup(desk);
    pthread_mutex_unlock(&opening);
    GVariant *parts[5] = {path ? g_variant_new_object_path(path) : NULL, g_variant_new("a{sv}", NULL), first, second, third};
    if (!bus || !path) {
        for (int i = 1; i < 5; i++) if (parts[i]) g_variant_unref(g_variant_ref_sink(parts[i]));
        return 0;
    }
    g_dbus_connection_call(bus, DESKTOP, PATH, REMOTE, method, g_variant_new_tuple(parts, third ? 5 : 4), NULL,
        G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    g_free(path);
    return 1;
}

static int32_t lastX, lastY;
static volatile int moved;
static volatile gint64 movedAt;

/* Where the last motion of ours left the pointer: nothing else tells. */
int mocida_portal_pointer(int32_t *x, int32_t *y) {
    if (!moved) return 0;
    *x = lastX; *y = lastY;
    return 1;
}

void mocida_portal_flush(void);

int mocida_portal_motion(int32_t x, int32_t y) {
    if (!moved || x != lastX || y != lastY) movedAt = g_get_monotonic_time();
    lastX = x; lastY = y; moved = 1;
    return notify("NotifyPointerMotionAbsolute", g_variant_new_uint32(node), g_variant_new_double(x - area.x), g_variant_new_double(y - area.y));
}

/* 1 left, 2 middle, 3 right. */
int mocida_portal_button(int32_t button, int32_t down) {
    int32_t code = button == 3 ? 0x111 : button == 2 ? 0x112 : 0x110;
    /* The desktop finds what is under the pointer once a frame: a press that comes with the
     * motion would go to what was there before. */
    gint64 since = g_get_monotonic_time() - movedAt;
    if (down && since >= 0 && since < 35000) {
        mocida_portal_flush();
        g_usleep((gulong)(35000 - since));
    }
    return notify("NotifyPointerButton", g_variant_new_int32(code), g_variant_new_uint32(down != 0), NULL);
}

/* For a game: at once, the pointer is in its window already. */
int mocida_portal_press(int32_t button, int32_t down) {
    return notify("NotifyPointerButton", g_variant_new_int32(button == 3 ? 0x111 : button == 2 ? 0x112 : 0x110),
        g_variant_new_uint32(down != 0), NULL);
}

/* A key by its place on the keyboard, as X numbers them. */
int mocida_portal_keycode(int32_t code, int32_t down) {
    return notify("NotifyKeyboardKeycode", g_variant_new_int32(code - 8), g_variant_new_uint32(down != 0), NULL);
}

/* Notches: positive down and right. */
int mocida_portal_wheel(int32_t across, int32_t down) {
    int ok = 1;
    if (down) ok = notify("NotifyPointerAxisDiscrete", g_variant_new_uint32(0), g_variant_new_int32(down), NULL);
    if (across) ok = notify("NotifyPointerAxisDiscrete", g_variant_new_uint32(1), g_variant_new_int32(across), NULL);
    return ok;
}

int mocida_portal_key(unsigned long symbol, int32_t down) {
    return notify("NotifyKeyboardKeysym", g_variant_new_int32((int32_t)symbol), g_variant_new_uint32(down != 0), NULL);
}

/* What was sent has reached the desktop. */
void mocida_portal_flush(void) {
    GDBusConnection *bus = session_bus();
    if (bus) g_dbus_connection_flush_sync(bus, NULL, NULL);
}

/* ---- the shortcut ---- */

static volatile int pressed;
static char *trigger, *purpose;
static pthread_mutex_t shortcutLock = PTHREAD_MUTEX_INITIALIZER;
static GMainLoop *listening;

int mocida_portal_pressed(void) { return g_atomic_int_compare_and_exchange(&pressed, 1, 0); }

static void on_activated(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                         const char *signal, GVariant *params, gpointer data) {
    (void)c; (void)sender; (void)path; (void)iface; (void)signal; (void)params; (void)data;
    g_atomic_int_set(&pressed, 1);
    UINative_RequestPoll();
}

static void *listen_shortcut(void *data) {
    (void)data;
    GMainContext *context = g_main_context_new();
    g_main_context_push_thread_default(context);
    pthread_mutex_lock(&shortcutLock);
    char *want = g_strdup(trigger), *what = g_strdup(purpose);
    GMainLoop *loop = listening = g_main_loop_new(context, FALSE);
    pthread_mutex_unlock(&shortcutLock);
    guint sub = g_dbus_connection_signal_subscribe(session_bus(), DESKTOP, KEYS, "Activated", PATH, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, on_activated, NULL, NULL);
    static gint number;
    char token[32];
    snprintf(token, sizeof token, "mocidakeys%d", g_atomic_int_add(&number, 1));
    char *session = create_session(KEYS, token);
    if (session) {
        GVariantBuilder one, all, options;
        g_variant_builder_init(&one, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&one, "{sv}", "description", g_variant_new_string(what));
        g_variant_builder_add(&one, "{sv}", "preferred_trigger", g_variant_new_string(want));
        g_variant_builder_init(&all, G_VARIANT_TYPE("a(sa{sv})"));
        g_variant_builder_add(&all, "(sa{sv})", "open", &one);
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        GVariant *before[] = {g_variant_new_object_path(session), g_variant_builder_end(&all), g_variant_new_string("")};
        GVariant *results = ask(KEYS, "BindShortcuts", before, 3, &options, 180);
        if (results) {
            g_variant_unref(results);
            g_main_loop_run(loop);
        }
        GVariant *closed = g_dbus_connection_call_sync(session_bus(), DESKTOP, session, "org.freedesktop.portal.Session", "Close",
            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL);
        if (closed) g_variant_unref(closed);
    }
    g_dbus_connection_signal_unsubscribe(session_bus(), sub);
    pthread_mutex_lock(&shortcutLock);
    if (listening == loop) listening = NULL;
    pthread_mutex_unlock(&shortcutLock);
    g_main_context_pop_thread_default(context);
    g_main_loop_unref(loop);
    g_main_context_unref(context);
    g_free(session); g_free(want); g_free(what);
    return NULL;
}

int UINative_HotkeyPortal(const char *combination, const char *description) {
    if (!combination || !mocida_wayland_desktop() || mocida_wsl_session() || !portal_version(KEYS)) return 0;
    pthread_mutex_lock(&shortcutLock);
    g_free(trigger); g_free(purpose);
    trigger = g_strdup(combination);
    purpose = g_strdup(description ? description : "");
    if (listening) g_main_loop_quit(listening);
    pthread_mutex_unlock(&shortcutLock);
    pthread_t thread;
    if (pthread_create(&thread, NULL, listen_shortcut, NULL) != 0) return 0;
    pthread_detach(thread);
    return 1;
}
