/* Exercise motion -> sprite -> motion -> idle on a real GTK frame clock. */
#include <gtk/gtk.h>
#include <uikit/native.h>

static UINativeControl canvas = {.kind = UI_NATIVE_CANVAS, .width = 160, .height = 120,
                                 .minimum = 1, .value = 1};
static int paints, ticks, idle_polls;

static int paint(const UICanvasPainter *p, void *ctx) {
    (void)ctx;
    ++paints;
    return p->ops->fillRect(p->context, ticks, 0, 12, 12, 0x2277ffff);
}

static int event(void *ctx, int32_t index, int32_t value, const char *text) {
    (void)ctx;
    (void)text;
    if (index != 0 || value != 10) return 0;
    ++ticks;
    canvas.value = ticks == 3 ? 2 : ticks >= 6 ? 0 : 1;
    return ticks > 6;
}

static int poll_idle(void *ctx) {
    (void)ctx;
    return ticks >= 6 && ++idle_polls >= 2;
}

int main(void) {
    if (!gtk_init_check(NULL, NULL)) return 77;
    const UINativeCanvasBinding binding = {paint, NULL};
    const UINativeView view = {.title = "Mocida frame clock", .width = 160, .height = 120,
                               .controls = &canvas, .count = 1, .onEvent = event, .onPoll = poll_idle};
    int result = UINative_RunCanvasTree(&view, NULL, &binding);
    g_print("status %d, paints %d, ticks %d, idle polls %d\n", result, paints, ticks, idle_polls);
    return !(result == UI_NATIVE_COMPLETE && paints >= 6 && ticks == 6 && idle_polls == 2);
}
