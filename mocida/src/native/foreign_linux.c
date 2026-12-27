/* Other apps' windows on Linux. X11 reads EWMH and sends input with XTest.
 * Wayland lists windows through AT-SPI. WSLg shows those windows on the
 * Windows desktop, so the helper lists, focuses and drives that desktop. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <uikit/native.h>
#include <gtk/gtk.h>

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int mocida_wsl_session(void);
int mocida_wsl_lock(int *inFd, int *outFd);
void mocida_wsl_unlock(void);

static int io_exact(int fd, void *buf, size_t n, int writing) {
    unsigned char *p = buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = writing ? write(fd, p + got, n - got) : read(fd, p + got, n - got);
        if (r <= 0) return 0;
        got += (size_t)r;
    }
    return 1;
}

static int put32(int fd, int32_t v) { return io_exact(fd, &v, 4, 1); }
static int get32(int fd, int32_t *v) { return io_exact(fd, v, 4, 0); }
static int put64(int fd, int64_t v) { return io_exact(fd, &v, 8, 1); }
static int get64(int fd, int64_t *v) { return io_exact(fd, v, 8, 0); }

static int put_text(int fd, const char *text) {
    int32_t n = text ? (int32_t)strlen(text) : 0;
    if (!put32(fd, n)) return 0;
    return n == 0 || io_exact(fd, (void *)text, (size_t)n, 1);
}

static int get_text(int fd, char *out, size_t cap) {
    int32_t n = 0;
    if (!get32(fd, &n) || n < 0 || n > 8192) return 0;
    char *tmp = malloc((size_t)n + 1);
    if (!tmp) return 0;
    if (n && !io_exact(fd, tmp, (size_t)n, 0)) { free(tmp); return 0; }
    tmp[n] = 0;
    if (out && cap) {
        size_t copy = (size_t)n < cap - 1 ? (size_t)n : cap - 1;
        memcpy(out, tmp, copy);
        out[copy] = 0;
    }
    free(tmp);
    return 1;
}

static void lower_copy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!cap) return;
    for (; src && src[i] && i + 1 < cap; i++) {
        char c = src[i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    dst[i] = 0;
}

static void strip_wsl_title(char *title) {
    size_t n = strlen(title);
    const char *tails[] = {" (Ubuntu)", " (Ubuntu-24.04)", " (Ubuntu-22.04)", NULL};
    for (int i = 0; tails[i]; i++) {
        size_t t = strlen(tails[i]);
        if (n > t && strcmp(title + n - t, tails[i]) == 0) {
            title[n - t] = 0;
            return;
        }
    }
}

/* ---- WSLg helper ---- */

static int32_t wsl_list(UINativeForeignWindow *out, int32_t capacity) {
    int in = -1, fd = -1;
    if (!mocida_wsl_lock(&in, &fd)) return 0;
    int32_t cmd = 8, ok = 0, count = 0, written = 0;
    int good = put32(in, cmd) && get32(fd, &ok) && ok && get32(fd, &count) && count >= 0 && count < 4096;
    for (int32_t i = 0; good && i < count; i++) {
        int64_t id = 0;
        int32_t pid = 0, x = 0, y = 0, w = 0, h = 0;
        char title[512], program[128];
        good = get64(fd, &id) && get32(fd, &pid) && get32(fd, &x) && get32(fd, &y) && get32(fd, &w) && get32(fd, &h)
            && get_text(fd, title, sizeof title) && get_text(fd, program, sizeof program);
        if (!good || !out || written >= capacity) continue;
        if (strcmp(program, "msrdc") == 0) strip_wsl_title(title);
        if (!title[0]) continue;
        if (strcmp(program, "textinputhost") == 0 || strcmp(program, "shellexperiencehost") == 0) continue;
        UINativeForeignWindow *slot = &out[written++];
        memset(slot, 0, sizeof *slot);
        slot->id = (intptr_t)id;
        slot->pid = (uint32_t)pid;
        slot->x = x; slot->y = y; slot->width = w; slot->height = h;
        if (strncmp(title, "MoonFall", 8) == 0) continue;
        snprintf(slot->title, sizeof slot->title, "%s", title);
        lower_copy(slot->program, sizeof slot->program, program);
    }
    mocida_wsl_unlock();
    return good ? written : 0;
}

static int wsl_simple_id(int32_t cmd, intptr_t id) {
    int in = -1, fd = -1, ok = 0;
    int64_t raw = (int64_t)id;
    if (!mocida_wsl_lock(&in, &fd)) return 0;
    int good = put32(in, cmd) && put64(in, raw) && get32(fd, &ok);
    mocida_wsl_unlock();
    return good && ok;
}

static int wsl_frame(intptr_t id, UINativeRect *frame) {
    int in = -1, fd = -1, ok = 0;
    int32_t x = 0, y = 0, w = 0, h = 0;
    int64_t raw = (int64_t)id;
    if (!frame || !mocida_wsl_lock(&in, &fd)) return 0;
    int32_t cmd = 10;
    int good = put32(in, cmd) && put64(in, raw) && get32(fd, &ok) && ok
        && get32(fd, &x) && get32(fd, &y) && get32(fd, &w) && get32(fd, &h);
    mocida_wsl_unlock();
    if (!good) return 0;
    *frame = (UINativeRect){x, y, w, h};
    return w > 0 && h > 0;
}

static intptr_t wsl_foreground(void) {
    int in = -1, fd = -1, ok = 0;
    int64_t id = 0;
    if (!mocida_wsl_lock(&in, &fd)) return 0;
    int32_t cmd = 11;
    int good = put32(in, cmd) && get32(fd, &ok) && get64(fd, &id);
    mocida_wsl_unlock();
    return good && ok ? (intptr_t)id : 0;
}

static int wsl_pair(int32_t cmd, int32_t a, int32_t b) {
    int in = -1, fd = -1, ok = 0;
    if (!mocida_wsl_lock(&in, &fd)) return 0;
    int good = put32(in, cmd) && put32(in, a) && put32(in, b) && get32(fd, &ok);
    mocida_wsl_unlock();
    return good && ok;
}

static int wsl_text(int32_t cmd, const char *text) {
    int in = -1, fd = -1, ok = 0;
    if (!text || !mocida_wsl_lock(&in, &fd)) return 0;
    int good = put32(in, cmd) && put_text(in, text) && get32(fd, &ok);
    mocida_wsl_unlock();
    return good && ok;
}

/* ---- X11 ---- */

typedef struct X11 {
    void *lib, *xtst;
    void *(*open)(const char *);
    int (*close)(void *);
    unsigned long (*root)(void *);
    unsigned long (*atom)(void *, const char *, int);
    int (*prop)(void *, unsigned long, unsigned long, long, long, int, unsigned long,
                unsigned long *, int *, unsigned long *, unsigned long *, unsigned char **);
    int (*free)(void *);
    int (*attrs)(void *, unsigned long, void *);
    int (*translate)(void *, unsigned long, unsigned long, int, int, int *, int *, unsigned long *);
    int (*fetch)(void *, unsigned long, char **);
    int (*send)(void *, unsigned long, int, long, void *);
    int (*flush)(void *);
    unsigned long (*focus)(void *, unsigned long *, int *);
    int (*query)(void *, unsigned long, unsigned long *, unsigned long *, int *, int *, int *, int *, unsigned *);
    int (*motion)(void *, int, int, int, unsigned long);
    int (*button)(void *, unsigned, int, unsigned long);
    unsigned (*keycode)(void *, unsigned long);
    int (*key)(void *, unsigned, int, unsigned long);
    unsigned long (*keysym)(const char *);
    void *display;
} X11;

static X11 x11;

static int x11_load(void) {
    if (x11.display) return 1;
    if (!getenv("DISPLAY") || !getenv("DISPLAY")[0]) return 0;
    if (!x11.lib) {
        x11.lib = dlopen("libX11.so.6", RTLD_NOW);
        x11.xtst = dlopen("libXtst.so.6", RTLD_NOW);
        if (!x11.lib) return 0;
        x11.open = dlsym(x11.lib, "XOpenDisplay");
        x11.close = dlsym(x11.lib, "XCloseDisplay");
        x11.root = dlsym(x11.lib, "XDefaultRootWindow");
        x11.atom = dlsym(x11.lib, "XInternAtom");
        x11.prop = dlsym(x11.lib, "XGetWindowProperty");
        x11.free = dlsym(x11.lib, "XFree");
        x11.attrs = dlsym(x11.lib, "XGetWindowAttributes");
        x11.translate = dlsym(x11.lib, "XTranslateCoordinates");
        x11.fetch = dlsym(x11.lib, "XFetchName");
        x11.send = dlsym(x11.lib, "XSendEvent");
        x11.flush = dlsym(x11.lib, "XFlush");
        x11.focus = dlsym(x11.lib, "XGetInputFocus");
        x11.query = dlsym(x11.lib, "XQueryPointer");
        x11.keycode = dlsym(x11.lib, "XKeysymToKeycode");
        x11.keysym = dlsym(x11.lib, "XStringToKeysym");
        if (x11.xtst) {
            x11.motion = dlsym(x11.xtst, "XTestFakeMotionEvent");
            x11.button = dlsym(x11.xtst, "XTestFakeButtonEvent");
            x11.key = dlsym(x11.xtst, "XTestFakeKeyEvent");
        }
    }
    if (!x11.open || !x11.prop || !x11.atom || !x11.root) return 0;
    /* Windows are read from more than one thread at once. */
    int (*threads)(void) = dlsym(x11.lib, "XInitThreads");
    if (threads) threads();
    x11.display = x11.open(NULL);
    return x11.display != NULL;
}

static unsigned char *x11_property(unsigned long window, const char *name, unsigned long *count, int *format) {
    unsigned long type = 0, after = 0;
    unsigned char *data = NULL;
    int fmt = 0;
    unsigned long atom = x11.atom(x11.display, name, 1);
    if (!atom) return NULL;
    if (x11.prop(x11.display, window, atom, 0, 4096, 0, 0, &type, &fmt, count, &after, &data) != 0) return NULL;
    if (format) *format = fmt;
    return data;
}

static void x11_text(unsigned long window, char *out, size_t cap) {
    out[0] = 0;
    int format = 0;
    unsigned long count = 0;
    unsigned char *data = x11_property(window, "_NET_WM_NAME", &count, &format);
    if (data && count) {
        size_t n = count < cap - 1 ? count : cap - 1;
        memcpy(out, data, n);
        out[n] = 0;
        x11.free(data);
        return;
    }
    if (data) x11.free(data);
    char *name = NULL;
    if (x11.fetch && x11.fetch(x11.display, window, &name) && name) {
        snprintf(out, cap, "%s", name);
        x11.free(name);
    }
}

static uint32_t x11_pid(unsigned long window) {
    unsigned long count = 0;
    int format = 0;
    unsigned char *data = x11_property(window, "_NET_WM_PID", &count, &format);
    uint32_t pid = 0;
    if (data && count) pid = (uint32_t)(*(unsigned long *)data);
    if (data) x11.free(data);
    return pid;
}

static void program_of(uint32_t pid, char *out, size_t cap) {
    out[0] = 0;
    if (!pid) return;
    char path[64];
    snprintf(path, sizeof path, "/proc/%u/comm", pid);
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(out, (int)cap, f)) {
        size_t n = strlen(out);
        if (n && out[n - 1] == '\n') out[n - 1] = 0;
        lower_copy(out, cap, out);
    }
    fclose(f);
}

static int x11_frame_of(unsigned long window, UINativeRect *frame) {
    /* XWindowAttributes is larger than this prefix; only x, y, width, height
     * are read, and those sit at the start after the two visual pointers... 
     * The layout is not stable enough to index by hand. Ask the root instead. */
    (void)window;
    (void)frame;
    return 0;
}

/* XTranslateCoordinates plus the window geometry from XGetGeometry, loaded
 * beside the other Xlib calls. */
static int (*x11_geometry)(void *, unsigned long, unsigned long *, int *, int *, unsigned *, unsigned *, unsigned *, unsigned *);

static int x11_bounds(unsigned long window, UINativeRect *frame) {
    if (!x11_load() || !frame) return 0;
    if (!x11_geometry) x11_geometry = dlsym(x11.lib, "XGetGeometry");
    if (!x11_geometry || !x11.translate) return 0;
    unsigned long root = 0, child = 0;
    int x = 0, y = 0;
    unsigned w = 0, h = 0, bw = 0, depth = 0;
    if (!x11_geometry(x11.display, window, &root, &x, &y, &w, &h, &bw, &depth)) return 0;
    int rx = 0, ry = 0;
    if (!x11.translate(x11.display, window, x11.root(x11.display), 0, 0, &rx, &ry, &child)) return 0;
    *frame = (UINativeRect){rx, ry, (int32_t)w, (int32_t)h};
    return w > 0 && h > 0;
}

static int32_t x11_list(UINativeForeignWindow *out, int32_t capacity) {
    if (!x11_load()) return 0;
    unsigned long count = 0;
    int format = 0;
    unsigned char *data = x11_property(x11.root(x11.display), "_NET_CLIENT_LIST_STACKING", &count, &format);
    if (!data || !count) {
        if (data) x11.free(data);
        data = x11_property(x11.root(x11.display), "_NET_CLIENT_LIST", &count, &format);
    }
    if (!data || !count) {
        if (data) x11.free(data);
        return 0;
    }
    unsigned long *ids = (unsigned long *)data;
    int32_t written = 0;
    /* Stacking is bottom to top. The host wants the front window first. */
    for (long i = (long)count - 1; i >= 0; i--) {
        unsigned long id = ids[i];
        char title[256];
        x11_text(id, title, sizeof title);
        if (!title[0]) continue;
        if (!out || written >= capacity) { written++; continue; }
        UINativeForeignWindow *slot = &out[written++];
        memset(slot, 0, sizeof *slot);
        slot->id = (intptr_t)id;
        slot->pid = x11_pid(id);
        UINativeRect frame = {0};
        if (x11_bounds(id, &frame)) {
            slot->x = frame.x; slot->y = frame.y; slot->width = frame.width; slot->height = frame.height;
        }
        snprintf(slot->title, sizeof slot->title, "%s", title);
        program_of(slot->pid, slot->program, sizeof slot->program);
    }
    x11.free(data);
    return written > capacity ? capacity : written;
}

static int x11_activate(intptr_t id) {
    if (!x11_load() || !x11.send || id <= 0) return 0;
    unsigned char event[192];
    memset(event, 0, sizeof event);
    /* XClientMessageEvent: type, serial, send_event, display, window, message_type, format, data. */
    *(int *)event = 33; /* ClientMessage */
    *(unsigned long *)(event + 32) = (unsigned long)id;
    *(unsigned long *)(event + 40) = x11.atom(x11.display, "_NET_ACTIVE_WINDOW", 0);
    *(int *)(event + 48) = 32;
    *(long *)(event + 56) = 1;
    long mask = (1L << 20) | (1L << 19); /* SubstructureNotify | SubstructureRedirect */
    int ok = x11.send(x11.display, x11.root(x11.display), 0, mask, event);
    if (x11.flush) x11.flush(x11.display);
    return ok != 0;
}

static intptr_t x11_foreground(void) {
    if (!x11_load()) return 0;
    unsigned long count = 0;
    int format = 0;
    unsigned char *data = x11_property(x11.root(x11.display), "_NET_ACTIVE_WINDOW", &count, &format);
    intptr_t id = 0;
    if (data && count) id = (intptr_t)(*(unsigned long *)data);
    if (data) x11.free(data);
    return id;
}

static unsigned long keysym_of(const char *key) {
    if (!strcmp(key, "return") || !strcmp(key, "enter")) return 0xff0d;
    if (!strcmp(key, "escape") || !strcmp(key, "esc")) return 0xff1b;
    if (!strcmp(key, "tab")) return 0xff09;
    if (!strcmp(key, "space")) return 0x20;
    if (!strcmp(key, "backspace")) return 0xff08;
    if (!strcmp(key, "delete")) return 0xffff;
    if (!strcmp(key, "home")) return 0xff50;
    if (!strcmp(key, "end")) return 0xff57;
    if (!strcmp(key, "page-up")) return 0xff55;
    if (!strcmp(key, "page-down")) return 0xff56;
    if (!strcmp(key, "up")) return 0xff52;
    if (!strcmp(key, "down")) return 0xff54;
    if (!strcmp(key, "left")) return 0xff51;
    if (!strcmp(key, "right")) return 0xff53;
    if (!strcmp(key, "ctrl")) return 0xffe3;
    if (!strcmp(key, "alt")) return 0xffe9;
    if (!strcmp(key, "shift")) return 0xffe1;
    if (!strcmp(key, "win") || !strcmp(key, "cmd")) return 0xffeb;
    if (!strcmp(key, "comma")) return ',';
    if (!strcmp(key, "period")) return '.';
    if (!strcmp(key, "slash")) return '/';
    if (!strcmp(key, "backslash")) return '\\';
    if (!strcmp(key, "minus")) return '-';
    if (!strcmp(key, "equal")) return '=';
    if (key[0] && !key[1]) return (unsigned char)key[0];
    if (key[0] == 'f' && key[1]) {
        int n = atoi(key + 1);
        if (n >= 1 && n <= 12) return 0xffbe + (unsigned long)(n - 1);
    }
    return 0;
}

/* Presses and lets go of keys together; `only` 1 just presses them, 2 just lets go. */
static int x11_chord(const char *combo, int only) {
    if (!x11_load() || !x11.key || !x11.keycode || !combo) return 0;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", combo);
    unsigned codes[8];
    int n = 0;
    for (char *tok = strtok(buf, "+"); tok && n < 8; tok = strtok(NULL, "+")) {
        unsigned long sym = keysym_of(tok);
        if (!sym && x11.keysym) sym = x11.keysym(tok);
        unsigned code = sym ? x11.keycode(x11.display, sym) : 0;
        if (!code) return 0;
        codes[n++] = code;
    }
    for (int i = 0; i < n && only != 2; i++) x11.key(x11.display, codes[i], 1, 0);
    for (int i = n - 1; i >= 0 && only != 1; i--) x11.key(x11.display, codes[i], 0, 0);
    if (x11.flush) x11.flush(x11.display);
    return n > 0;
}

/* The next character of a UTF-8 text as a key symbol; 0 when the bytes are no character. */
static unsigned long next_keysym(const unsigned char **at) {
    const unsigned char *p = *at;
    unsigned long c = *p++;
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (c >= 0x80 && !more) return 0;
    if (more) c &= 0x3f >> more;
    for (int i = 0; i < more; i++, p++) {
        if ((*p & 0xc0) != 0x80) return 0;
        c = c << 6 | (*p & 0x3f);
    }
    *at = p;
    if (c == '\n' || c == '\r') return 0xff0d;
    if (c == '\t') return 0xff09;
    return c < 0x100 ? c : 0x01000000 | c;
}

/* Types any text. A character the keyboard has is pressed where it is, with shift when it needs
 * it; the others (accents behind a dead key, other scripts, emoji) sit on unused keys meanwhile. */
static int x11_type(const char *text) {
    enum { SPARE = 24 };
    static unsigned long *(*mapping)(void *, unsigned char, int, int *);
    static int (*change)(void *, int, int, unsigned long *, int);
    static int (*range)(void *, int *, int *);
    static int (*sync)(void *, int);
    if (!text || !x11_load() || !x11.key || !x11.keycode) return 0;
    if (!mapping) {
        change = dlsym(x11.lib, "XChangeKeyboardMapping");
        range = dlsym(x11.lib, "XDisplayKeycodes");
        sync = dlsym(x11.lib, "XSync");
        mapping = dlsym(x11.lib, "XGetKeyboardMapping");
    }
    if (!mapping || !change || !range || !sync) return 0;
    int low = 0, high = 0, width = 0;
    range(x11.display, &low, &high);
    int keys = high - low + 1;
    unsigned long *map = mapping(x11.display, (unsigned char)low, keys, &width);
    if (!map) return 0;
    unsigned shift = x11.keycode(x11.display, 0xffe1);
    int spare[SPARE], spares = 0;
    for (int k = keys - 1; k >= 0 && spares < SPARE; k--) {
        int empty = 1;
        for (int l = 0; l < width; l++) empty &= map[k * width + l] == 0;
        if (empty) spare[spares++] = k + low;
    }
    const unsigned char *p = (const unsigned char *)text;
    int ok = 1;
    while (*p && ok) {
        /* As much of the text as the unused keys can hold, so that programs learn them once. */
        unsigned long lent[SPARE];
        int used = 0;
        const unsigned char *end = p;
        struct { unsigned char code, shift; } keysTo[256];
        int n = 0;
        while (*end && n < 256) {
            const unsigned char *before = end;
            unsigned long sym = next_keysym(&end);
            if (!sym) { ok = 0; break; }
            int code = 0, level = 0;
            for (int l = 0; l < 2 && l < width && !code; l++)
                for (int k = 0; k < keys && !code; k++) {
                    unsigned long here = map[k * width + l];
                    /* Letters are listed once on some keyboards: the capital is with shift. */
                    if (here == sym && !(l == 0 && sym >= 'A' && sym <= 'Z')) { code = k + low; level = l; }
                    else if (l == 0 && sym >= 'A' && sym <= 'Z' && here == sym + 32) { code = k + low; level = 1; }
                }
            if (!code) {
                int s = 0;
                while (s < used && lent[s] != sym) s++;
                if (s == used) {
                    if (used == spares) { end = before; break; }
                    unsigned long both[2] = {sym, sym};
                    change(x11.display, spare[s], 2, both, 1);
                    lent[used++] = sym;
                }
                code = spare[s];
            }
            keysTo[n].code = (unsigned char)code;
            keysTo[n++].shift = (unsigned char)level;
        }
        if (!n) { ok = 0; break; }
        if (used) { sync(x11.display, 0); usleep(60000); }
        for (int i = 0; i < n; i++) {
            if (keysTo[i].shift) x11.key(x11.display, shift, 1, 0);
            x11.key(x11.display, keysTo[i].code, 1, 0);
            x11.key(x11.display, keysTo[i].code, 0, 0);
            if (keysTo[i].shift) x11.key(x11.display, shift, 0, 0);
            if (i % 24 == 23) { sync(x11.display, 0); usleep(2000); }
        }
        sync(x11.display, 0);
        if (used) {
            /* Not before the program has read them. */
            usleep(120000);
            unsigned long none[2] = {0, 0};
            for (int s = 0; s < used; s++) change(x11.display, spare[s], 2, none, 1);
            sync(x11.display, 0);
        }
        p = end;
    }
    x11.free(map);
    return ok;
}

static int x11_wheel(int32_t dx, int32_t dy) {
    if (!x11_load() || !x11.button) return 0;
    int notches = dy < 0 ? -dy : dy;
    notches = (notches + 50) / 100;
    if (dy && notches < 1) notches = 1;
    unsigned button = dy > 0 ? 5 : 4;
    for (int i = 0; i < notches; i++) {
        x11.button(x11.display, button, 1, 0);
        x11.button(x11.display, button, 0, 0);
    }
    notches = dx < 0 ? -dx : dx;
    notches = (notches + 50) / 100;
    if (dx && notches < 1) notches = 1;
    button = dx > 0 ? 7 : 6;
    for (int i = 0; dx && i < notches; i++) {
        x11.button(x11.display, button, 1, 0);
        x11.button(x11.display, button, 0, 0);
    }
    if (x11.flush) x11.flush(x11.display);
    return 1;
}

/* ---- AT-SPI ---- */

/* The windows as the accessibility bus tells them, over a connection of our own: any thread may
 * ask, and all questions of a round are out at once, so that one slow program costs its own time
 * and not everybody's. */

#define SPI_MAX 128
/* Far above the ids the X server gives out. */
#define SPI_MARK ((intptr_t)1 << 40)
#define ACCESSIBLE "org.a11y.atspi.Accessible"
enum { SPI_WAIT = 300 };

typedef struct { char *name, *path; intptr_t id; } SpiWindow;
/* Under `listLock`, as is the list of windows further down. */
static GRecMutex listLock;
static SpiWindow spiWindows[SPI_MAX];
static int spiCount;
static intptr_t spiActive;

/* Some programs, browsers among them, tell when a window of theirs comes to the front but do not
 * keep it in the window's state: what they said last is kept here. */
static GMutex frontLock;
static char *frontName, *frontPath;

/* On the connection's own thread. */
static GDBusMessage *spi_hears(GDBusConnection *bus, GDBusMessage *message, gboolean incoming, gpointer data) {
    (void)bus; (void)data;
    if (!incoming || g_dbus_message_get_message_type(message) != G_DBUS_MESSAGE_TYPE_SIGNAL) return message;
    const char *interface = g_dbus_message_get_interface(message), *member = g_dbus_message_get_member(message);
    const char *name = g_dbus_message_get_sender(message), *path = g_dbus_message_get_path(message);
    if (!interface || !member || !name || !path) return message;
    int came = -1;
    if (!strcmp(interface, "org.a11y.atspi.Event.Window")) came = !strcmp(member, "Activate") ? 1 : !strcmp(member, "Deactivate") ? 0 : -1;
    if (!strcmp(interface, "org.a11y.atspi.Event.Object") && !strcmp(member, "StateChanged")) {
        GVariant *body = g_dbus_message_get_body(message);
        const char *state = "";
        gint32 on = 0;
        if (body && g_str_has_prefix(g_variant_get_type_string(body), "(si")) {
            g_variant_get_child(body, 0, "&s", &state);
            g_variant_get_child(body, 1, "i", &on);
        }
        if (!strcmp(state, "active")) came = on != 0;
    }
    if (came < 0) return message;
    g_mutex_lock(&frontLock);
    const int same = frontName && !strcmp(frontName, name) && !strcmp(frontPath, path);
    if (came ? !same : same) {
        g_free(frontName);
        g_free(frontPath);
        frontName = came ? g_strdup(name) : NULL;
        frontPath = came ? g_strdup(path) : NULL;
    }
    g_mutex_unlock(&frontLock);
    return message;
}

static void spi_listen(GDBusConnection *bus) {
    static const char *const rules[] = {
        "type='signal',interface='org.a11y.atspi.Event.Window',member='Activate'",
        "type='signal',interface='org.a11y.atspi.Event.Window',member='Deactivate'",
        "type='signal',interface='org.a11y.atspi.Event.Object',member='StateChanged',arg0='active'"};
    static const char *const events[] = {"window:activate", "window:deactivate", "object:state-changed:active"};
    g_dbus_connection_add_filter(bus, spi_hears, NULL, NULL);
    for (int i = 0; i < 3; i++) {
        g_dbus_connection_call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch",
            g_variant_new("(s)", rules[i]), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
        /* Programs only tell what somebody signed up for. */
        g_dbus_connection_call(bus, "org.a11y.atspi.Registry", "/org/a11y/atspi/registry", "org.a11y.atspi.Registry", "RegisterEvent",
            g_variant_new("(sass)", events[i], NULL, ""), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    }
}

static GDBusConnection *spi_bus(void) {
    static GDBusConnection *bus;
    static gint64 failed;
    if (bus && !g_dbus_connection_is_closed(bus)) return bus;
    g_clear_object(&bus);
    if (failed && g_get_monotonic_time() - failed < 3 * G_USEC_PER_SEC) return NULL;
    GDBusConnection *session = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    GVariant *told = session ? g_dbus_connection_call_sync(session, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", NULL,
        G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL) : NULL;
    if (told) {
        const char *address = NULL;
        g_variant_get(told, "(&s)", &address);
        bus = g_dbus_connection_new_for_address_sync(address,
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, NULL);
        if (bus) {
            g_dbus_connection_set_exit_on_close(bus, FALSE);
            spi_listen(bus);
        }
        g_variant_unref(told);
    }
    if (session) g_object_unref(session);
    failed = bus ? 0 : g_get_monotonic_time();
    return bus;
}

/* A question whose answer lands in `slot`, NULL when none came. */
typedef struct { GVariant **slot; int *left; } SpiQuestion;

static void spi_answered(GObject *bus, GAsyncResult *result, gpointer data) {
    SpiQuestion *question = data;
    *question->slot = g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), result, NULL);
    --*question->left;
    g_free(question);
}

static void spi_ask(GDBusConnection *bus, int *left, GVariant **slot, const char *name, const char *path, const char *interface,
                    const char *method, GVariant *with, const char *answer) {
    SpiQuestion *question = g_new(SpiQuestion, 1);
    *question = (SpiQuestion){slot, left};
    *slot = NULL;
    ++*left;
    g_dbus_connection_call(bus, name, path, interface, method, with, G_VARIANT_TYPE(answer), G_DBUS_CALL_FLAGS_NO_AUTO_START, SPI_WAIT,
        NULL, spi_answered, question);
}

/* Every question answers or times out, so this ends. */
static void spi_round(GMainContext *turn, int *left) {
    while (*left > 0) g_main_context_iteration(turn, TRUE);
}

/* The same for a window as long as it lives: its program and its place in that program's bus. */
static intptr_t spi_name(const char *path, unsigned pid) {
    uint32_t hash = 5381u ^ pid;
    for (const char *p = path; p && *p; p++) hash = hash * 33u ^ (unsigned char)*p;
    return SPI_MARK | (intptr_t)hash;
}

static int spi_is_window(uint32_t role) {
    return role == 16 || role == 19 || role == 23 || role == 69;
}

static void spi_forget(SpiWindow *w) {
    g_free(w->name);
    g_free(w->path);
    *w = (SpiWindow){0};
}

typedef struct {
    char *name, *path;
    unsigned pid;
    GVariant *role, *title, *states, *extents;
} SpiFound;

static int32_t spi_list(UINativeForeignWindow *out, int32_t capacity) {
    static GHashTable *pids; /* a name on the bus is given out only once */
    GDBusConnection *bus = spi_bus();
    if (!bus) return 0;
    if (!pids) pids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GMainContext *turn = g_main_context_new();
    g_main_context_push_thread_default(turn);
    int left = 0;
    GVariant *root = NULL;
    spi_ask(bus, &left, &root, "org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root", ACCESSIBLE, "GetChildren", NULL, "(a(so))");
    spi_round(turn, &left);
    GVariant *apps = root ? g_variant_get_child_value(root, 0) : NULL;
    const gsize count = apps ? g_variant_n_children(apps) : 0;
    GVariant **kids = g_new0(GVariant *, count + 1), **owners = g_new0(GVariant *, count + 1);
    for (gsize i = 0; i < count; i++) {
        const char *name, *path;
        g_variant_get_child(apps, i, "(&s&o)", &name, &path);
        if (!g_hash_table_contains(pids, name))
            spi_ask(bus, &left, &owners[i], "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                "GetConnectionUnixProcessID", g_variant_new("(s)", name), "(u)");
    }
    spi_round(turn, &left);
    const unsigned own = (unsigned)getpid();
    for (gsize i = 0; i < count; i++) {
        const char *name, *path;
        g_variant_get_child(apps, i, "(&s&o)", &name, &path);
        if (owners[i]) {
            guint32 pid = 0;
            g_variant_get(owners[i], "(u)", &pid);
            g_hash_table_insert(pids, g_strdup(name), GUINT_TO_POINTER(pid));
            g_variant_unref(owners[i]);
        }
        /* This program would have to answer itself, on the thread that may be the one asking. */
        if (GPOINTER_TO_UINT(g_hash_table_lookup(pids, name)) != own)
            spi_ask(bus, &left, &kids[i], name, path, ACCESSIBLE, "GetChildren", NULL, "(a(so))");
    }
    spi_round(turn, &left);

    SpiFound *found = g_new0(SpiFound, SPI_MAX);
    int windows = 0;
    for (gsize i = 0; i < count; i++) {
        const char *name, *path;
        g_variant_get_child(apps, i, "(&s&o)", &name, &path);
        const unsigned pid = GPOINTER_TO_UINT(g_hash_table_lookup(pids, name));
        GVariant *list = kids[i] ? g_variant_get_child_value(kids[i], 0) : NULL;
        const gsize many = list ? g_variant_n_children(list) : 0;
        for (gsize j = 0; j < many && windows < SPI_MAX; j++) {
            SpiFound *f = &found[windows++];
            g_variant_get_child(list, j, "(so)", &f->name, &f->path);
            f->pid = pid;
            spi_ask(bus, &left, &f->role, f->name, f->path, ACCESSIBLE, "GetRole", NULL, "(u)");
            spi_ask(bus, &left, &f->title, f->name, f->path, "org.freedesktop.DBus.Properties", "Get",
                g_variant_new("(ss)", ACCESSIBLE, "Name"), "(v)");
            spi_ask(bus, &left, &f->states, f->name, f->path, ACCESSIBLE, "GetState", NULL, "(au)");
            spi_ask(bus, &left, &f->extents, f->name, f->path, "org.a11y.atspi.Component", "GetExtents", g_variant_new("(u)", 0), "((iiii))");
        }
        if (list) g_variant_unref(list);
        if (kids[i]) g_variant_unref(kids[i]);
    }
    spi_round(turn, &left);

    for (int i = 0; i < spiCount; i++) spi_forget(&spiWindows[i]);
    spiCount = 0;
    spiActive = 0;
    int32_t written = 0;
    for (int i = 0; i < windows; i++) {
        SpiFound *f = &found[i];
        guint32 role = 0, states = 0;
        if (f->role) g_variant_get(f->role, "(u)", &role);
        if (f->states) {
            GVariant *words = g_variant_get_child_value(f->states, 0);
            if (g_variant_n_children(words) > 0) g_variant_get_child(words, 0, "u", &states);
            g_variant_unref(words);
        }
        GVariant *box = f->title ? g_variant_get_child_value(f->title, 0) : NULL, *title = box ? g_variant_get_variant(box) : NULL;
        const char *text = title && g_variant_is_of_type(title, G_VARIANT_TYPE_STRING) ? g_variant_get_string(title, NULL) : "";
        if (spi_is_window(role) && text[0]) {
            const intptr_t id = spi_name(f->path, f->pid);
            spiWindows[spiCount++] = (SpiWindow){g_steal_pointer(&f->name), g_steal_pointer(&f->path), id};
            if (!spiActive && states >> 1 & 1) spiActive = id;
            if (out && written < capacity) {
                UINativeForeignWindow *slot = &out[written++];
                memset(slot, 0, sizeof *slot);
                slot->id = id;
                slot->pid = f->pid;
                snprintf(slot->title, sizeof slot->title, "%s", text);
                program_of(f->pid, slot->program, sizeof slot->program);
                gint32 x = 0, y = 0, w = 0, h = 0;
                if (f->extents) g_variant_get(f->extents, "((iiii))", &x, &y, &w, &h);
                slot->x = x; slot->y = y; slot->width = w; slot->height = h;
            }
        }
        if (title) g_variant_unref(title);
        if (box) g_variant_unref(box);
        g_free(f->name);
        g_free(f->path);
        GVariant *answers[] = {f->role, f->title, f->states, f->extents};
        for (int k = 0; k < 4; k++) if (answers[k]) g_variant_unref(answers[k]);
    }
    g_mutex_lock(&frontLock);
    for (int i = 0; i < spiCount && !spiActive && frontName; i++)
        if (!strcmp(spiWindows[i].name, frontName) && !strcmp(spiWindows[i].path, frontPath)) spiActive = spiWindows[i].id;
    g_mutex_unlock(&frontLock);
    g_free(found);
    g_free(kids);
    g_free(owners);
    if (apps) g_variant_unref(apps);
    if (root) g_variant_unref(root);
    g_main_context_pop_thread_default(turn);
    g_main_context_unref(turn);
    return written;
}

/* Asks the window itself to take the focus. */
static int spi_grab(intptr_t id) {
    char *name = NULL, *path = NULL;
    g_rec_mutex_lock(&listLock);
    GDBusConnection *bus = spi_bus();
    if (bus) g_object_ref(bus);
    for (int i = 0; i < spiCount; i++) if (spiWindows[i].id == id) { name = g_strdup(spiWindows[i].name); path = g_strdup(spiWindows[i].path); break; }
    g_rec_mutex_unlock(&listLock);
    gboolean took = FALSE;
    GVariant *answer = bus && name ? g_dbus_connection_call_sync(bus, name, path, "org.a11y.atspi.Component", "GrabFocus", NULL,
        G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL) : NULL;
    if (answer) { g_variant_get(answer, "(b)", &took); g_variant_unref(answer); }
    if (bus) g_object_unref(bus);
    g_free(name);
    g_free(path);
    return took;
}

static int spi_id(intptr_t id) { return (id & SPI_MARK) == SPI_MARK; }

/* ---- Wayland ---- */

int mocida_portal_uses(uint32_t device);
int mocida_portal_area(UINativeRect *place);
int mocida_portal_motion(int32_t x, int32_t y);
int mocida_portal_button(int32_t button, int32_t down);
int mocida_portal_wheel(int32_t across, int32_t down);
int mocida_portal_key(unsigned long symbol, int32_t down);
void mocida_portal_flush(void);
int mocida_wayland_desktop(void);
enum { KEYBOARD = 1, POINTER = 2 };

static unsigned long symbol_of(const char *key) {
    unsigned long symbol = keysym_of(key);
    return symbol || !x11_load() || !x11.keysym ? symbol : x11.keysym(key);
}

/* The desktop mixes up keys that come all at once: a letter would arrive before its Ctrl. */
static void portal_stroke(unsigned long symbol, int down) {
    mocida_portal_key(symbol, down);
    mocida_portal_flush();
    usleep(6000);
}

static int portal_chord(const char *combo, int only) {
    char buf[128];
    snprintf(buf, sizeof buf, "%s", combo ? combo : "");
    unsigned long keys[8];
    int n = 0;
    for (char *tok = strtok(buf, "+"); tok && n < 8; tok = strtok(NULL, "+")) if (!(keys[n++] = symbol_of(tok))) return 0;
    for (int i = 0; i < n && only != 2; i++) portal_stroke(keys[i], 1);
    for (int i = n - 1; i >= 0 && only != 1; i--) portal_stroke(keys[i], 0);
    return n > 0;
}

/* The clipboard belongs to the interface's thread. */
typedef struct { const char *text; char *before; GMutex lock; GCond done; int ready; } Paste;

static gboolean swap_clipboard(gpointer data) {
    Paste *paste = data;
    GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    paste->before = gtk_clipboard_wait_for_text(clipboard);
    gtk_clipboard_set_text(clipboard, paste->text, -1);
    g_mutex_lock(&paste->lock);
    paste->ready = 1;
    g_cond_signal(&paste->done);
    g_mutex_unlock(&paste->lock);
    return G_SOURCE_REMOVE;
}

static gboolean restore_clipboard(gpointer before) {
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), before, -1);
    g_free(before);
    return G_SOURCE_REMOVE;
}

/* Characters the keyboard has are typed; a text with others (accents behind a dead key, other
 * scripts, emoji) is pasted, and what was in the clipboard comes back. */
static int portal_type(const char *text) {
    if (!text) return 0;
    int known = 1;
    for (const unsigned char *p = (const unsigned char *)text; *p && known;) {
        unsigned long symbol = next_keysym(&p);
        if (!symbol) return 0;
        known = x11_load() && x11.keycode ? x11.keycode(x11.display, symbol) != 0 : symbol < 0x80 || symbol > 0xff00;
    }
    if (known) {
        for (const unsigned char *p = (const unsigned char *)text; *p;) {
            unsigned long symbol = next_keysym(&p);
            /* The desktop adds Shift by itself where a character needs it, and mixes up keys that
             * come all at once. */
            mocida_portal_key(symbol, 1);
            mocida_portal_flush();
            usleep(3000);
            mocida_portal_key(symbol, 0);
            mocida_portal_flush();
            usleep(3000);
        }
        mocida_portal_flush();
        return 1;
    }
    Paste paste = {.text = text};
    g_mutex_init(&paste.lock);
    g_cond_init(&paste.done);
    g_mutex_lock(&paste.lock);
    g_idle_add(swap_clipboard, &paste);
    while (!paste.ready) g_cond_wait(&paste.done, &paste.lock);
    g_mutex_unlock(&paste.lock);
    usleep(80000);
    int ok = portal_chord("ctrl+v", 0);
    if (paste.before) g_timeout_add(600, restore_clipboard, paste.before);
    usleep(120000);
    return ok;
}

/* ---- public ---- */

static UINativeForeignWindow cache[256];
static int32_t cacheCount;

/* Under `listLock`. */
static int32_t list_windows(void) {
    cacheCount = 0;
    if (mocida_wsl_session()) cacheCount = wsl_list(cache, 256);
    if (cacheCount <= 0) cacheCount = x11_list(cache, 256);
    if (mocida_wayland_desktop() && !mocida_wsl_session()) {
        /* The X server only knows the windows that go through it. */
        UINativeForeignWindow found[SPI_MAX];
        UINativeRect screen = {0, 0, 0, 0};
        if (!mocida_portal_area(&screen) && x11_load()) {
            int (*width)(void *, int) = dlsym(x11.lib, "XDisplayWidth"), (*height)(void *, int) = dlsym(x11.lib, "XDisplayHeight");
            if (width && height) { screen.width = width(x11.display, 0); screen.height = height(x11.display, 0); }
        }
        int32_t old = cacheCount < 0 ? 0 : cacheCount, n = spi_list(found, SPI_MAX), front = -1;
        for (int32_t i = 0; i < n && cacheCount < 256; i++) {
            int same = 0;
            for (int32_t j = 0; j < old; j++) same |= cache[j].pid == found[i].pid && !strcmp(cache[j].title, found[i].title);
            if (same) continue;
            if (found[i].id == spiActive) front = cacheCount;
            /* Nobody tells where it is: anywhere on the screen. */
            found[i].x = screen.x; found[i].y = screen.y; found[i].width = screen.width; found[i].height = screen.height;
            cache[cacheCount++] = found[i];
        }
        if (front > 0) {
            UINativeForeignWindow top = cache[front];
            memmove(cache + 1, cache, (size_t)front * sizeof *cache);
            cache[0] = top;
        }
    }
    if (cacheCount <= 0) cacheCount = spi_list(cache, 256);
    if (cacheCount < 0) cacheCount = 0;
    return cacheCount;
}

/* Several threads want to know at the same time: who waited takes the list just made. */
static int32_t refresh(void) {
    static gint64 made;
    const gint64 asked = g_get_monotonic_time();
    g_rec_mutex_lock(&listLock);
    if (made <= asked) {
        const gint64 began = g_get_monotonic_time();
        list_windows();
        made = began;
    }
    const int32_t count = cacheCount;
    g_rec_mutex_unlock(&listLock);
    return count;
}

static intptr_t active_now(void) {
    g_rec_mutex_lock(&listLock);
    const intptr_t id = spiActive;
    g_rec_mutex_unlock(&listLock);
    return id;
}

int32_t UINative_ForeignList(UINativeForeignWindow *out, int32_t capacity) {
    g_rec_mutex_lock(&listLock);
    int32_t n = refresh();
    if (out && capacity > 0) {
        if (n > capacity) n = capacity;
        memcpy(out, cache, (size_t)n * sizeof *out);
    }
    g_rec_mutex_unlock(&listLock);
    return n;
}

static int cached(intptr_t id, UINativeForeignWindow *out) {
    int known = 0;
    g_rec_mutex_lock(&listLock);
    if (cacheCount <= 0) refresh();
    for (int32_t i = 0; i < cacheCount && !known; i++) if (cache[i].id == id) { *out = cache[i]; known = 1; }
    g_rec_mutex_unlock(&listLock);
    return known;
}

intptr_t UINative_ForeignForeground(void) {
    if (mocida_wsl_session()) {
        intptr_t id = wsl_foreground();
        if (id) return id;
    }
    intptr_t id = x11_foreground();
    if (id && !mocida_wayland_desktop()) return id;
    g_rec_mutex_lock(&listLock);
    refresh();
    const intptr_t active = spiActive, first = cacheCount > 0 ? cache[0].id : 0;
    g_rec_mutex_unlock(&listLock);
    /* The X server may keep the last window of its own that was in front. */
    if (mocida_wayland_desktop() && active) return active;
    return id ? id : first;
}

/* A Wayland compositor only lets the person choose the window in front. KWin runs a script; the
 * others are asked as the person would, going through the windows one by one. */
static int wayland_activate(intptr_t id) {
    refresh();
    if (active_now() == id) return 1;
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    UINativeForeignWindow known, *window = &known;
    if (!cached(id, window)) return 0;
    if (desktop && strstr(desktop, "KDE")) {
        char path[] = "/tmp/mocida-front-XXXXXX";
        int fd = mkstemp(path);
        if (fd >= 0) {
            dprintf(fd, "const all = workspace.windowList ? workspace.windowList() : workspace.clientList();\n"
                        "for (const w of all) if (w.pid === %u && w.normalWindow) { if (workspace.windowList) workspace.activeWindow = w; else workspace.activeClient = w; break; }\n", window->pid);
            close(fd);
            GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
            GVariant *ret = bus ? g_dbus_connection_call_sync(bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript",
                g_variant_new("(ss)", path, path), G_VARIANT_TYPE("(i)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL) : NULL;
            if (ret) {
                g_variant_unref(ret);
                ret = g_dbus_connection_call_sync(bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "start", NULL, NULL,
                    G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
                if (ret) g_variant_unref(ret);
                usleep(150000);
                ret = g_dbus_connection_call_sync(bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
                    g_variant_new("(s)", path), NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
                if (ret) g_variant_unref(ret);
            }
            if (bus) g_object_unref(bus);
            unlink(path);
            refresh();
            if (active_now() == id) return 1;
        }
    }
    if (!mocida_portal_uses(KEYBOARD)) return 0;
    /* The switch happens when Alt is let go, and puts that window first in the desktop's order.
     * So the n-th try goes n windows back: to the next one that was not in front yet. */
    const int windows = refresh();
    for (int n = 1; n <= windows && n <= 12 && active_now() != id; n++) {
        portal_stroke(0xffe9, 1);
        for (int i = 0; i < n; i++) {
            portal_stroke(0xff1b, 1);
            portal_stroke(0xff1b, 0);
        }
        mocida_portal_key(0xffe9, 0);
        mocida_portal_flush();
        for (int i = 0; i < 6 && active_now() != id; i++) {
            usleep(30000);
            refresh();
        }
    }
    return active_now() == id;
}

int UINative_ForeignActivate(intptr_t id) {
    if (id == 0) return 0;
    if (mocida_wsl_session() && wsl_simple_id(9, id)) return 1;
    if (!spi_id(id) && x11_activate(id)) return 1;
    if (mocida_wayland_desktop() && !mocida_wsl_session()) return wayland_activate(id);
    if (spi_grab(id)) return 1;
    refresh();
    return spi_grab(id);
}

static int x11_close(intptr_t id) {
    if (!x11_load() || !x11.send || id <= 0) return 0;
    unsigned char event[192];
    memset(event, 0, sizeof event);
    *(int *)event = 33; /* ClientMessage */
    *(unsigned long *)(event + 32) = (unsigned long)id;
    *(unsigned long *)(event + 40) = x11.atom(x11.display, "_NET_CLOSE_WINDOW", 0);
    *(int *)(event + 48) = 32;
    *(long *)(event + 56) = 0;
    long mask = (1L << 20) | (1L << 19);
    int ok = x11.send(x11.display, x11.root(x11.display), 0, mask, event);
    if (x11.flush) x11.flush(x11.display);
    return ok != 0;
}

int UINative_ForeignClose(intptr_t id) {
    if (id == 0) return 0;
    if (mocida_wsl_session() && wsl_simple_id(18, id)) return 1;
    if (x11_close(id)) return 1;
    return 0;
}

int UINative_ForeignFrame(intptr_t id, UINativeRect *frame) {
    if (!frame || id == 0) return 0;
    if (mocida_wsl_session() && wsl_frame(id, frame)) return 1;
    if (x11_bounds((unsigned long)id, frame)) return 1;
    UINativeForeignWindow slot;
    if (!cached(id, &slot) || slot.width < 1 || slot.height < 1) return 0;
    *frame = (UINativeRect){slot.x, slot.y, slot.width, slot.height};
    return 1;
}

int UINative_ForeignTitle(intptr_t id, char *out, int32_t capacity) {
    if (!out || capacity < 1) return 0;
    out[0] = 0;
    /* Titles change all the time: the window itself is asked before the list of a moment ago. */
    if (!mocida_wsl_session() && x11_load()) {
        x11_text((unsigned long)id, out, (size_t)capacity);
        if (out[0]) return 1;
    }
    UINativeForeignWindow slot;
    if (cached(id, &slot)) {
        snprintf(out, (size_t)capacity, "%s", slot.title);
        return out[0] != 0;
    }
    return 0;
}

uint32_t UINative_ForeignPid(intptr_t id) {
    UINativeForeignWindow slot;
    if (cached(id, &slot)) return slot.pid;
    if (!mocida_wsl_session() && x11_load()) return x11_pid((unsigned long)id);
    return 0;
}

int UINative_ForeignProgram(uint32_t pid, char *out, int32_t capacity) {
    if (!out || capacity < 1) return 0;
    out[0] = 0;
    g_rec_mutex_lock(&listLock);
    if (cacheCount <= 0) refresh();
    for (int32_t i = 0; i < cacheCount && !out[0]; i++)
        if (cache[i].pid == pid) snprintf(out, (size_t)capacity, "%s", cache[i].program);
    g_rec_mutex_unlock(&listLock);
    if (out[0]) return 1;
    program_of(pid, out, (size_t)capacity);
    return out[0] != 0;
}

intptr_t UINative_ForeignAt(int32_t x, int32_t y) {
    intptr_t under = 0;
    g_rec_mutex_lock(&listLock);
    int32_t n = refresh();
    for (int32_t i = 0; i < n && !under; i++) {
        const UINativeForeignWindow *w = &cache[i];
        if (x >= w->x && y >= w->y && x < w->x + w->width && y < w->y + w->height) under = w->id;
    }
    g_rec_mutex_unlock(&listLock);
    return under;
}

int UINative_PointerMove(int32_t x, int32_t y) {
    if (mocida_wsl_session() && wsl_pair(12, x, y)) return 1;
    if (mocida_portal_uses(POINTER)) return mocida_portal_motion(x, y);
    if (x11_load() && x11.motion) {
        int ok = x11.motion(x11.display, -1, x, y, 0);
        if (x11.flush) x11.flush(x11.display);
        return ok != 0;
    }
    return 0;
}

int UINative_PointerClick(int32_t button, int32_t count) {
    if (mocida_wsl_session() && wsl_pair(13, button, count)) return 1;
    if (mocida_portal_uses(POINTER)) {
        int ok = 1;
        for (int i = 0; i < (count < 1 ? 1 : count); i++) {
            if (i) usleep(60000);
            ok = mocida_portal_button(button, 1);
            mocida_portal_flush();
            usleep(18000);
            ok = mocida_portal_button(button, 0) && ok;
            mocida_portal_flush();
        }
        return ok;
    }
    if (!x11_load() || !x11.button) return 0;
    unsigned b = button == 3 ? 3 : button == 2 ? 2 : 1;
    if (count < 1) count = 1;
    for (int i = 0; i < count; i++) {
        x11.button(x11.display, b, 1, 0);
        x11.button(x11.display, b, 0, 0);
    }
    if (x11.flush) x11.flush(x11.display);
    return 1;
}

int UINative_PointerButton(int32_t button, int32_t down) {
    if (mocida_wsl_session() && wsl_pair(17, button, down)) return 1;
    if (mocida_portal_uses(POINTER)) return mocida_portal_button(button, down);
    if (!x11_load() || !x11.button) return 0;
    unsigned b = button == 3 ? 3 : button == 2 ? 2 : 1;
    int ok = x11.button(x11.display, b, down != 0, 0);
    if (x11.flush) x11.flush(x11.display);
    return ok != 0;
}

int UINative_Wheel(int32_t dx, int32_t dy) {
    if (mocida_wsl_session()) {
        int ndy = dy == 0 ? 0 : (dy > 0 ? -1 : 1) * (((dy < 0 ? -dy : dy) + 50) / 100) * 120;
        int ndx = dx == 0 ? 0 : (dx > 0 ? 1 : -1) * (((dx < 0 ? -dx : dx) + 50) / 100) * 120;
        if (dy && ndy == 0) ndy = dy > 0 ? -120 : 120;
        if (dx && ndx == 0) ndx = dx > 0 ? 120 : -120;
        if (wsl_pair(14, ndx, ndy)) return 1;
    }
    if (mocida_portal_uses(POINTER)) {
        int down = (abs(dy) + 50) / 100, across = (abs(dx) + 50) / 100;
        if (dy && !down) down = 1;
        if (dx && !across) across = 1;
        return mocida_portal_wheel(dx < 0 ? -across : across, dy < 0 ? -down : down);
    }
    return x11_wheel(dx, dy);
}

int UINative_Key(const char *combo) {
    if (mocida_wsl_session() && wsl_text(15, combo)) return 1;
    if (mocida_portal_uses(KEYBOARD)) return portal_chord(combo, 0);
    return x11_chord(combo, 0);
}

/* Keeps keys down until it is called again with 0. */
int UINative_KeyHold(const char *combo, int32_t down) {
    if (mocida_portal_uses(KEYBOARD)) return portal_chord(combo, down ? 1 : 2);
    return x11_chord(combo, down ? 1 : 2);
}

int UINative_Type(const char *text) {
    if (mocida_wsl_session() && wsl_text(16, text)) return 1;
    if (mocida_portal_uses(KEYBOARD)) return portal_type(text);
    return x11_type(text);
}
