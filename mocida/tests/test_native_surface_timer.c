/* Exercise the host timer without needing a GPU. GTK must run on an X11
 * display: Wayland frame callbacks depend on real child-buffer commits. */
#include <uikit/native_surface.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int32_t kind;
    unsigned attached, frames, polls, detached, afterDetach;
} Probe;

static int attach(void *data, int32_t kind, void *handle) {
    Probe *p = data;
    if (kind != p->kind || !handle) return 0;
    p->attached++;
    return 1;
}

static int refresh(void *data, uint32_t width, uint32_t height) {
    Probe *p = data;
    if (p->detached) p->afterDetach++;
    if (width && height) p->frames++;
    return UI_NATIVE_SURFACE_PRESENTED;
}

static void detach(void *data) { ((Probe *)data)->detached++; }
static int poll(void *data) { return ++((Probe *)data)->polls >= 3; }

static int run(int32_t flags, Probe *p) {
    UINativeControl control = {0};
    control.kind = UI_NATIVE_SURFACE;
    control.x = control.y = 8;
    control.width = 120;
    control.height = 90;
    const UINativeContainerInfo info = {-1, 0, NULL, 0};
    const UINativeView view = {
        .title = "Mocida - Native Surface Timer", .width = 150, .height = 110,
        .flags = flags, .controls = &control, .count = 1, .userData = p, .onPoll = poll
    };
    const UINativeSurface surface = {0, p, attach, refresh, detach};
    const int status = UINative_RunSurface(&view, &info, &surface);
    printf("flags=%d status=%d frames=%u attach=%u detach=%u polls=%u late=%u\n",
           flags, status, p->frames, p->attached, p->detached, p->polls, p->afterDetach);
    return status == UI_NATIVE_COMPLETE && p->attached == 1 && p->detached == 1 && !p->afterDetach;
}

int main(void) {
    const char *backend = UINative_Backend();
    int32_t kind;
    if (!strcmp(backend, "win32")) kind = UI_NATIVE_SURFACE_HWND;
    else if (!strcmp(backend, "appkit")) kind = UI_NATIVE_SURFACE_METAL_LAYER;
    else if (!strcmp(backend, "gtk3")) kind = UI_NATIVE_SURFACE_XLIB;
    else return 77;

    Probe plain = {.kind = kind}, animated = {.kind = kind};
    Probe probe = {.kind = kind}, hidden = {.kind = kind};
    if (!run(0, &plain) || !run(UI_NATIVE_ANIMATE_SURFACE, &animated) ||
        !run(UI_NATIVE_ANIMATE_SURFACE | UI_NATIVE_PROBE, &probe) ||
        !run(UI_NATIVE_ANIMATE_SURFACE | UI_NATIVE_HIDDEN, &hidden))
        return 1;
    return !(animated.frames >= plain.frames + 4 && probe.frames >= 1 && probe.frames <= 3 &&
             hidden.frames >= 1 && hidden.frames < animated.frames && probe.polls == 0);
}
