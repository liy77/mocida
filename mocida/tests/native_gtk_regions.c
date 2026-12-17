#include <gtk/gtk.h>
#include <uikit/native.h>
#include <uikit/appearance.h>

#include <stdio.h>
#include <stdlib.h>

enum { W = 108, H = 72, COUNT = 6, SHAPES = 2 };
typedef struct {
    GtkWidget *boxes[COUNT];
    int count, passed, reduced;
    UINativeControl *glass;
} Probe;

static void collect(GtkWidget *widget, gpointer user) {
    Probe *probe = user;
    if (GTK_IS_EVENT_BOX(widget) && probe->count < COUNT)
        probe->boxes[probe->count++] = widget;
    if (GTK_IS_CONTAINER(widget))
        gtk_container_foreach(GTK_CONTAINER(widget), collect, user);
}

static void draw(GtkWidget *widget, uint32_t *pixels) {
    cairo_surface_t *image = cairo_image_surface_create_for_data((unsigned char *)pixels,
        CAIRO_FORMAT_ARGB32, W, H, 4 * W);
    cairo_t *cr = cairo_create(image);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    gtk_widget_draw(widget, cr);
    cairo_surface_flush(image);
    cairo_destroy(cr);
    cairo_surface_destroy(image);
}

static void input(GtkWidget *widget, GdkEventType type, double x, double y, GdkModifierType state) {
    GdkEvent *event = gdk_event_new(type);
    GdkWindow *window = gtk_widget_get_window(widget);
    if (window) event->any.window = g_object_ref(window);
    event->any.send_event = TRUE;
    if (type == GDK_MOTION_NOTIFY) {
        event->motion.x = x;
        event->motion.y = y;
        event->motion.state = state;
    } else if (type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE) {
        event->button.button = 1;
        event->button.x = x;
        event->button.y = y;
        event->button.state = state;
    } else {
        event->crossing.x = x;
        event->crossing.y = y;
    }
    gtk_widget_event(widget, event);
    gdk_event_free(event);
}

#define VERIFY(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (0)

static int poll(void *user) {
    Probe *probe = user;
    GList *toplevels = gtk_window_list_toplevels();
    GtkWidget *window = NULL;
    for (GList *p = toplevels; p; p = p->next) {
        GtkWidget *widget = GTK_WIDGET(p->data);
        if (!g_strcmp0(gtk_window_get_title(GTK_WINDOW(widget)), "Mocida GTK material region probe"))
            window = widget;
    }
    g_list_free(toplevels);
    VERIFY(window && gtk_widget_get_mapped(window));
    collect(window, probe);
    VERIFY(probe->count == COUNT);
    uint32_t first[W * H] = {0}, next[W * H] = {0}, colors[COUNT];
    for (int i = 0; i < COUNT; ++i) {
        GtkWidget *box = probe->boxes[i];
        VERIFY(gtk_widget_get_allocated_width(box) == W && gtk_widget_get_allocated_height(box) == H);
        draw(box, first);
        colors[i] = first[(H / 2) * W + W / 2];
        VERIFY(first[0] == 0 && (colors[i] >> 24) == 255);
        if (probe->reduced) VERIFY((colors[i] & 0xffffffu) == UIAppearance_GetPalette(1).paper);
    }
    if (!probe->reduced) {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < i; ++j) VERIFY(colors[i] != colors[j]);
    }
    GtkWidget *lens = probe->boxes[4];
    draw(lens, first);
    probe->glass->italic = 0;
    draw(lens, next);
    int rim = 0;
    for (int y = 23; y < 49; ++y) {
        for (int x = 0; x < W; ++x) {
            if (x >= 20 && x < W - 20) VERIFY(first[y * W + x] == next[y * W + x]);
            else rim += first[y * W + x] != next[y * W + x];
        }
    }
    if (probe->reduced) VERIFY(rim == 0);
    else {
        VERIFY(rim > 10);
        VERIFY(colors[4] == 0xff24528cu);
    }
    probe->glass->italic = 255;
    printf("GTK authored Glass rim changes %d pixels; center preserved\n", rim);

    GtkWidget *box = probe->boxes[0];
    draw(box, first);
    input(box, GDK_MOTION_NOTIFY, 28, 23, 0);
    draw(box, next);
    int hover = 0, drag = 0;
    for (int i = 0; i < W * H; ++i) hover += first[i] != next[i];
    input(box, GDK_BUTTON_PRESS, 28, 23, 0);
    input(box, GDK_MOTION_NOTIFY, 74, 53, GDK_BUTTON1_MASK);
    draw(box, next);
    for (int i = 0; i < W * H; ++i) drag += first[i] != next[i];
    input(box, GDK_BUTTON_RELEASE, 74, 53, GDK_BUTTON1_MASK);
    input(box, GDK_LEAVE_NOTIFY, 0, 0, 0);
    draw(box, next);
    for (int i = 0; i < W * H; ++i) VERIFY(first[i] == next[i]);
    VERIFY(probe->reduced ? hover == 0 && drag == 0 : hover > 1000 && drag > 1000);
    printf("GTK native region: hover changes %d / drag changes %d of %d pixels; reduced=%d\n",
           hover, drag, W * H, probe->reduced);
    probe->passed = 1;
    return 1;
}

int main(void) {
    if (!gtk_init_check(NULL, NULL))
        return getenv("MOCIDA_EXPECT_BACKEND") ? EXIT_FAILURE : 77;
    Probe probe = {0};
    probe.reduced = !g_strcmp0(g_getenv("MOCIDA_REDUCE_TRANSPARENCY"), "1");
    UINativeControl items[COUNT + SHAPES] = {0};
    UINativeControl *regions = items + SHAPES;
    probe.glass = &regions[4];
    items[0] = (UINativeControl){
        .kind = UI_NATIVE_RECTANGLE, .x = 126, .y = 90, .width = W, .height = H, .textColor = 0xff24528cu,
    };
    items[1] = (UINativeControl){
        .kind = UI_NATIVE_RECTANGLE, .x = 129, .y = 90, .width = 5, .height = H, .textColor = 0xfff5c577u,
    };
    for (int i = 0; i < COUNT; ++i) {
        UINativeRegionStyle style = {0};
        style.material = i < 4 ? UI_NATIVE_MATERIAL_METAL : i == 4 ? UI_NATIVE_MATERIAL_GLASS : UI_NATIVE_MATERIAL_VIBRANCY;
        style.alloy = i < 4 ? i : 0;
        style.radius = 21;
        style.refraction = i == 4 ? 1.f : 0.f;
        style.opacity = i == 4 ? 0.f : i == 5 ? .72f : 1.f;
        style.pointerLight = 1;
        regions[i].x = 10 + (i % 3) * (W + 8);
        regions[i].y = 10 + (i / 3) * (H + 8);
        regions[i].width = W;
        regions[i].height = H;
        if (!UINative_InitMaterialRegion(&regions[i], &style)) return EXIT_FAILURE;
    }
    UINativeView view = {0};
    view.title = "Mocida GTK material region probe";
    view.flags = UI_NATIVE_DARK;
    view.material = UI_NATIVE_MATERIAL_VIBRANCY;
    view.width = 366;
    view.height = 180;
    view.count = COUNT + SHAPES;
    view.controls = items;
    view.onPoll = poll;
    view.userData = &probe;
    const int result = UINative_Run(&view);
    if (result != UI_NATIVE_COMPLETE || !probe.passed) {
        fprintf(stderr, "region probe failed: result=%d passed=%d\n", result, probe.passed);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
