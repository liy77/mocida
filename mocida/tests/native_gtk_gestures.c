/* Direct events delivered to a GTK native widget; no system input injection. */
#include <gtk/gtk.h>
#include <uikit/native.h>
#include <string.h>

typedef struct {
    int count, events[8], error;
    char payload[96];
} Test;

#define REQUIRE(t, condition) do { if (!(condition)) { \
    g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static GtkWidget *find(GtkWidget *root) {
    gint w, h;
    gtk_widget_get_size_request(root, &w, &h);
    if (GTK_IS_DRAWING_AREA(root) && w == 180 && h == 100) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *match = NULL;
    for (GList *p = children; p && !match; p = p->next) match = find(GTK_WIDGET(p->data));
    g_list_free(children);
    return match;
}

static int event(void *data, int32_t index, int32_t value, const char *text) {
    Test *t = data;
    REQUIRE(t, index == 0 && t->count < 8 && text && strlen(text) < sizeof(t->payload));
    t->events[t->count++] = value;
    memcpy(t->payload, text, strlen(text) + 1);
    return 0;
}

static void pointer(GtkWidget *widget, GdkEventType type, double x, double y) {
    GdkEvent *e = gdk_event_new(type);
    if (type == GDK_MOTION_NOTIFY) {
        e->motion.x = x;
        e->motion.y = y;
        e->motion.state = GDK_BUTTON1_MASK;
    } else {
        e->button.x = x;
        e->button.y = y;
        e->button.button = 1;
    }
    gboolean handled = FALSE;
    g_signal_emit_by_name(widget, "event", e, &handled);
    gdk_event_free(e);
}

static int poll(void *context) {
    Test *t = context;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = NULL;
    for (GList *it = windows; it && !window; it = it->next)
        if (!g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), "Mocida GTK pointer probe"))
            window = GTK_WIDGET(it->data);
    g_list_free(windows);
    REQUIRE(t, window && !gtk_widget_get_visible(window));
    GtkWidget *area = find(window);
    REQUIRE(t, area);
    pointer(area, GDK_BUTTON_PRESS, 34, 34);
    pointer(area, GDK_BUTTON_RELEASE, 34, 34);
    REQUIRE(t, t->count == 1 && t->events[0] == UI_NATIVE_TAP);
    REQUIRE(t, !strcmp(t->payload, "54,49,0,0,0"));
    pointer(area, GDK_BUTTON_PRESS, 34, 34);
    pointer(area, GDK_MOTION_NOTIFY, 84, 38);
    pointer(area, GDK_BUTTON_RELEASE, 84, 38);
    REQUIRE(t, t->count == 4 && t->events[1] == UI_NATIVE_DRAG_START &&
        t->events[2] == UI_NATIVE_DRAG_CHANGE && t->events[3] == UI_NATIVE_DRAG_END);
    REQUIRE(t, !strcmp(t->payload, "104,53,50,4,0"));
    return 1;
}

int main(void) {
    UINativeControl area = {
        .kind = UI_NATIVE_GESTURE, .x = 20, .y = 15, .width = 180, .height = 100,
        .value = (1 << (UI_NATIVE_TAP-1)) | (1 << (UI_NATIVE_DRAG_START-1)) |
                 (1 << (UI_NATIVE_DRAG_CHANGE-1)) | (1 << (UI_NATIVE_DRAG_END-1)),
        .minimum = 500, .maximum = 8,
    };
    Test t = {0};
    UINativeView view = {
        .title = "Mocida GTK pointer probe", .width = 250, .height = 150, .flags = UI_NATIVE_HIDDEN,
        .controls = &area, .count = 1, .userData = &t, .onEvent = event, .onPoll = poll,
    };
    REQUIRE(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE);
    REQUIRE(&t, !t.error && t.count == 4);
    g_print("GTK3: actual widget tap/drag coordinate routing verified\n");
    return 0;
}
