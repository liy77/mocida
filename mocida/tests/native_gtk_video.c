#include <gtk/gtk.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <uikit/native.h>

typedef struct {
    gint64 start;
    uint64_t first, last;
    unsigned changes, lateChanges, captures;
    gboolean animate;
} Capture;

static GtkWidget *find_video(GtkWidget *w) {
    if (atk_object_get_role(gtk_widget_get_accessible(w)) == ATK_ROLE_VIDEO) return w;
    if (!GTK_IS_CONTAINER(w)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(w));
    GtkWidget *video = NULL;
    for (GList *i = children; i && !video; i = i->next) video = find_video(i->data);
    g_list_free(children);
    return video;
}

static int capture(void *data) {
    Capture *seen = data;
    GtkWidget *video = NULL;
    GList *tops = gtk_window_list_toplevels();
    for (GList *i = tops; i && !video; i = i->next)
        if (gtk_widget_get_mapped(i->data)) video = find_video(i->data);
    g_list_free(tops);
    const gint64 now = g_get_monotonic_time();
    if (!seen->start) seen->start = now;
    const gint64 elapsed = now - seen->start;
    if (video && gtk_widget_get_mapped(video) && gtk_widget_get_allocated_width(video) == 240) {
        cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 240, 144);
        cairo_t *cr = cairo_create(img);
        gtk_widget_draw(video, cr);
        cairo_destroy(cr);
        cairo_surface_flush(img);
        int colored = 0;
        uint64_t hash = UINT64_C(1469598103934665603);
        const unsigned char *pixels = cairo_image_surface_get_data(img);
        const int stride = cairo_image_surface_get_stride(img);
        for (int y = 12; y < 132; ++y) {
            const uint32_t *row = (const uint32_t *)(pixels + y * stride);
            for (int x = 12; x < 228; ++x) {
                const uint32_t rgb = row[x] & UINT32_C(0xffffff);
                if (((rgb >> 8) & 255) > 112) ++colored;
                hash = (hash ^ rgb) * UINT64_C(1099511628211);
            }
        }
        cairo_surface_destroy(img);
        if (colored > 100) {
            if (!seen->captures) seen->first = hash;
            else if (seen->last != hash) {
                ++seen->changes;
                if (elapsed > 1500000) ++seen->lateChanges; /* 1.2-second clip already ended */
            }
            seen->last = hash;
            ++seen->captures;
        }
    }
    return elapsed > (seen->animate ? 2400000 : 800000);
}

static int verify(UINativeView *view, int animate) {
    Capture frame = {.animate = animate};
    view->userData = &frame;
    const int rc = UINative_Run(view);
    printf("GTK native Video %s: %u decoded captures, %u changes, %u after first EOS, %" PRIx64 " to %" PRIx64 "\n",
           animate ? "playing/repeat" : "paused", frame.captures, frame.changes, frame.lateChanges,
           frame.first, frame.last);
    return rc == UI_NATIVE_COMPLETE && frame.captures >= 3 &&
        (animate ? frame.changes >= 3 && frame.lateChanges >= 1
                 : frame.changes == 0 && frame.first == frame.last);
}

int main(int argc, char **argv) {
    if (argc != 2 || !UINative_VideoAvailable()) return 1;
    if (!gtk_init_check(NULL, NULL)) return 77;
    UINativeControl control = {.kind = UI_NATIVE_VIDEO, .assetPath = argv[1],
        .x = 12, .y = 12, .width = 240, .height = 144, .minimum = 15,
        .maximum = 650, .imageFit = UI_NATIVE_FIT_COVER, .value = UI_NATIVE_VIDEO_MUTED};
    UINativeView view = {.title = "Mocida local movie", .width = 264, .height = 168,
        .count = 1, .controls = &control, .onPoll = capture};
    if (!UINative_CheckAssets(&view)) return 2;
    control.assetPath = "https://invalid.example/native-probe.mp4";
    if (UINative_CheckAssets(&view)) return 3;
    control.assetPath = argv[1];
    if (!verify(&view, 0)) return 4;
    control.value |= UI_NATIVE_VIDEO_AUTOPLAY | UI_NATIVE_VIDEO_REPEAT;
    if (!verify(&view, 1)) return 5;
    return 0;
}
