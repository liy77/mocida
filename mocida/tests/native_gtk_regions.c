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

typedef struct {
    UINativeControl *controls;
    int previousX, previousY, x, y, presses, moves, releases, phase, passed, invalid;
    int layoutPolls;
    GtkWidget *lens, *mouse, *window;
} MovingProbe;

static int move_lens(void *data, int32_t index, int32_t event, const char *text) {
    MovingProbe *p = data;
    int x, y;
    if (index != 3 || !text || sscanf(text, "%d,%d", &x, &y) != 2) {
        p->invalid = 1;
        return 1;
    }
    if (event == UI_NATIVE_MOUSE_PRESS) {
        p->previousX = x;
        p->previousY = y;
        ++p->presses;
    } else if (event == UI_NATIVE_MOUSE_DRAG) {
        p->x = CLAMP(p->x + x - p->previousX, 12, 170);
        p->y = CLAMP(p->y + y - p->previousY, 16, 82);
        p->previousX = x;
        p->previousY = y;
        p->controls[2].x = p->controls[3].x = p->x;
        p->controls[2].y = p->controls[3].y = p->y;
        ++p->moves;
    } else if (event == UI_NATIVE_MOUSE_DRAG_END) ++p->releases;
    return 0;
}

/* GtkFixed moves its child on a future allocation. Compositors can
 * throttle that allocation while the rest of the suite opens/closes
 * other windows, and GtkWindow coordinates may also include GTK chrome.
 * Wait for the real frame relative to the fixed layout that owns it. */
static int settled_lens_frame(MovingProbe *p, int expectedX, int expectedY) {
    GtkWidget *fixed = gtk_widget_get_parent(p->lens);
    int x = -1, y = -1;
    const gboolean positioned = GTK_IS_FIXED(fixed) &&
        gtk_widget_translate_coordinates(p->lens, fixed, 0, 0, &x, &y);
    if (positioned && x == expectedX && y == expectedY) {
        p->layoutPolls = 0;
        return 1;
    }
    if (++p->layoutPolls < 10) return 0;
    fprintf(stderr, "GTK lens allocation did not settle: actual %d,%d; expected %d,%d\n",
            x, y, expectedX, expectedY);
    return -1;
}

static int moving_poll(void *data) {
    MovingProbe *p = data;
    uint32_t pixels[W * H] = {0};
    if (p->phase == 0) {
        GList *windows = gtk_window_list_toplevels();
        for (GList *item = windows; item; item = item->next) {
            GtkWidget *w = item->data;
            if (!g_strcmp0(gtk_window_get_title(GTK_WINDOW(w)), "Mocida GTK moving glass"))
                p->window = w;
        }
        g_list_free(windows);
        VERIFY(p->window && gtk_widget_get_mapped(p->window));
        Probe found = {0};
        collect(p->window, &found);
        VERIFY(found.count == 2);
        p->lens = found.boxes[0];
        p->mouse = found.boxes[1];
        draw(p->lens, pixels);
        VERIFY(pixels[W * (H / 2) + W / 2] == 0xff24528cu);
        input(p->mouse, GDK_BUTTON_PRESS, W / 2, H / 2, 0);
        input(p->mouse, GDK_MOTION_NOTIFY, W / 2 + 120, H / 2 + 8, GDK_BUTTON1_MASK);
        VERIFY(p->moves == 1 && p->presses == 1 && !p->invalid);
        VERIFY(p->x == 140 && p->y == 36);
    } else if (p->phase == 1) {
        const int settled = settled_lens_frame(p, 140, 36);
        if (settled != 1) return settled < 0;
        draw(p->lens, pixels);
        VERIFY(pixels[W * (H / 2) + W / 2] == 0xffc1774bu);
        input(p->mouse, GDK_MOTION_NOTIFY, W / 2 + 500, H / 2 + 500, GDK_BUTTON1_MASK);
        VERIFY(p->x == 170 && p->y == 82 && p->moves == 2);
    } else {
        const int settled = settled_lens_frame(p, 170, 82);
        if (settled != 1) return settled < 0;
        input(p->mouse, GDK_BUTTON_RELEASE, W / 2, H / 2, GDK_BUTTON1_MASK);
        VERIFY(p->releases == 1);
        puts("GTK moving Glass: blue to amber, same view, clipped to 170,82, one release");
        p->passed = 1;
        return 1;
    }
    ++p->phase;
    return 0;
}

static int test_moving_lens(void) {
    UINativeControl items[] = {
        {.kind=UI_NATIVE_RECTANGLE, .x=12,.y=16,.width=115,.height=140,.textColor=0xff24528cu},
        {.kind=UI_NATIVE_RECTANGLE, .x=130,.y=16,.width=160,.height=140,.textColor=0xffc1774bu},
        {.x=20,.y=28,.width=W,.height=H},
        {.kind=UI_NATIVE_MOUSE_AREA,.x=20,.y=28,.width=W,.height=H,
         .value=UI_NATIVE_MOUSE_COORDINATES,
         .maximum=(1<<UI_NATIVE_MOUSE_PRESS)|(1<<UI_NATIVE_MOUSE_DRAG)|(1<<UI_NATIVE_MOUSE_DRAG_END)},
    };
    UINativeRegionStyle style = {UI_NATIVE_MATERIAL_GLASS, 0, 18, 0, 0, 1, 0, 0};
    VERIFY(UINative_InitMaterialRegion(&items[2], &style));
    MovingProbe p = {.controls=items,.x=20,.y=28};
    UINativeView view = {.title="Mocida GTK moving glass",.width=306,.height=182,
       .count=4,.controls=items,.flags=UI_NATIVE_DARK,.onEvent=move_lens,
       .onPoll=moving_poll,.userData=&p};
    VERIFY(UINative_Run(&view) == UI_NATIVE_COMPLETE && p.passed);
    return 0;
}

static void find_gradient(GtkWidget *widget, gpointer ptr) {
    GtkWidget **out = ptr;
    if (GTK_IS_DRAWING_AREA(widget) && gtk_widget_get_allocated_width(widget) == W &&
        gtk_widget_get_allocated_height(widget) == H) *out = widget;
    if (GTK_IS_CONTAINER(widget)) gtk_container_foreach(GTK_CONTAINER(widget), find_gradient, ptr);
}

static int gradient_poll(void *data) {
    int *passed = data;
    GList *toplevels = gtk_window_list_toplevels();
    GtkWidget *shape = NULL, *window = NULL;
    for (GList *p = toplevels; p; p = p->next) {
        GtkWidget *w = p->data;
        if (!g_strcmp0(gtk_window_get_title(GTK_WINDOW(w)), "Mocida GTK native gradient probe"))
            window = w;
    }
    g_list_free(toplevels);
    VERIFY(window);
    find_gradient(window, &shape);
    VERIFY(shape);
    uint32_t pixels[W * H] = {0};
    draw(shape, pixels);
    VERIFY(pixels[0] == 0);
    const uint32_t left = pixels[W * (H/2) + 14] & 0xffffffu;
    const uint32_t right = pixels[W * (H/2) + 94] & 0xffffffu;
    VERIFY((left >> 16) > 180 && (left & 255u) < 75);
    VERIFY((right >> 16) < 72 && (right & 255u) > 180);
    Probe found = {0};
    collect(window, &found);
    VERIFY(found.count == 1);
    draw(found.boxes[0], pixels);
    const uint32_t center = pixels[W * 24 + 24] & 0xffffffu;
    VERIFY((center >> 16) >= 114 && (center >> 16) <= 144);
    VERIFY((center & 255u) >= 108 && (center & 255u) <= 140);
    printf("GTK native Gradient: painted #%06x -> #%06x with clear Glass #%06x\n", left, right, center);
    *passed = 1;
    return 1;
}

static int test_gradient(void) {
    UINativeControl items[] = {
        {.kind=UI_NATIVE_RECTANGLE,.x=12,.y=12,.width=W,.height=H,.minimum=20,
         .value=UI_NATIVE_SHAPE_HORIZONTAL,.textColor=0xffff0000u,.maximum=0x0000ff},
        {.x=42,.y=24,.width=48,.height=48},
    };
    const UINativeRegionStyle style = {UI_NATIVE_MATERIAL_GLASS,0,14,0,0,1,0,0};
    VERIFY(UINative_InitMaterialRegion(&items[1], &style));
    int passed = 0;
    const UINativeView view = {.title="Mocida GTK native gradient probe",.width=132,.height=96,
        .count=2,.controls=items,.flags=UI_NATIVE_DARK,.onPoll=gradient_poll,.userData=&passed};
    VERIFY(UINative_Run(&view) == UI_NATIVE_COMPLETE && passed);
    return 0;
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
    if (!probe.reduced && (test_moving_lens() || test_gradient())) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
