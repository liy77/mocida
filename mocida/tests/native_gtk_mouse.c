/* Exercise actual GTK host signal handlers on a hidden EventBox. */
#include <gtk/gtk.h>
#include <uikit/native.h>

static const char title[] = "Mocida GTK pointer smoke";
typedef struct { int events[20], count, fail; } Test;

#define TEST(condition) do { if (!(condition)) { \
    g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    t->fail = 1; return 1; \
} } while (0)

static GtkWidget *event_box(GtkWidget *root) {
    if (GTK_IS_EVENT_BOX(root)) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *box = NULL;
    for (GList *it = children; it && !box; it = it->next) box = event_box(it->data);
    g_list_free(children);
    return box;
}

static int action(void *ctx, int32_t index, int32_t event, const char *text) {
    Test *t = ctx;
    TEST(index == 0 && !text && t->count < 20);
    t->events[t->count++] = event;
    return 0;
}

static void pointer(GtkWidget *box, const char *signal, GdkEvent *ev) {
    gboolean handled = FALSE;
    g_signal_emit_by_name(box, signal, ev, &handled);
}

static int poll(void *ctx) {
    Test *t = ctx;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = NULL;
    for (GList *it = windows; it; it = it->next)
        if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), title) == 0)
            window = GTK_WIDGET(it->data);
    g_list_free(windows);
    TEST(window && !gtk_widget_get_visible(window));
    GtkWidget *box = event_box(window);
    TEST(box && !gtk_event_box_get_visible_window(GTK_EVENT_BOX(box)));
    GtkAllocation bounds = {0, 0, 100, 60};
    gtk_widget_size_allocate(box, &bounds);
    GdkEvent *move = gdk_event_new(GDK_MOTION_NOTIFY);
    GdkEvent *down = gdk_event_new(GDK_BUTTON_PRESS);
    GdkEvent *up = gdk_event_new(GDK_BUTTON_RELEASE);
    move->motion.x = down->button.x = 15;
    move->motion.y = down->button.y = 12;
    down->button.button = up->button.button = 1;
    pointer(box, "motion-notify-event", move);
    pointer(box, "button-press-event", down);
    move->motion.x = up->button.x = 140;
    up->button.y = 12;
    pointer(box, "motion-notify-event", move);
    pointer(box, "button-release-event", up);
    gdk_event_free(move);
    gdk_event_free(down);
    gdk_event_free(up);
    const int expected[] = {UI_NATIVE_MOUSE_ENTER, UI_NATIVE_MOUSE_MOVE, UI_NATIVE_MOUSE_PRESS,
                            UI_NATIVE_MOUSE_LEAVE, UI_NATIVE_MOUSE_DRAG_START,
                            UI_NATIVE_MOUSE_DRAG, UI_NATIVE_MOUSE_DRAG_END};
    TEST(t->count == G_N_ELEMENTS(expected));
    for (int i = 0; i < t->count; ++i) TEST(t->events[i] == expected[i]);
    return 1;
}

int main(void) {
    Test test = {0};
    Test *t = &test;
    UINativeControl control = {.kind = UI_NATIVE_MOUSE_AREA, .width = 100, .height = 60,
                               .maximum = UI_NATIVE_MOUSE_EVENTS_MASK};
    const UINativeView view = {.title = title, .width = 160, .height = 120,
                               .flags = UI_NATIVE_HIDDEN, .controls = &control, .count = 1,
                               .userData = t, .onEvent = action, .onPoll = poll};
    TEST(UINative_Run(&view) == UI_NATIVE_COMPLETE);
    TEST(!t->fail && t->count == 7);
    g_print("GTK3: hover, press, captured drag and release without click verified\n");
    return 0;
}
