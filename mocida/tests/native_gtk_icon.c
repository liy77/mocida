#include <gtk/gtk.h>
#include <stdint.h>
#include <stdio.h>
#include <uikit/native.h>

typedef struct {
    unsigned pictures;
    uint32_t center[4], corner[4];
    gboolean checked;
} Capture;

static uint32_t at(cairo_surface_t *image, int x, int y) {
    cairo_surface_flush(image);
    return ((uint32_t *)(cairo_image_surface_get_data(image) +
        y * cairo_image_surface_get_stride(image)))[x];
}

static void inspect(GtkWidget *widget, Capture *cap) {
    if (cap->pictures >= 4) return;
    if (atk_object_get_role(gtk_widget_get_accessible(widget)) == ATK_ROLE_IMAGE &&
        gtk_widget_get_allocated_width(widget) == 80 && gtk_widget_get_allocated_height(widget) == 80) {
        uint32_t center, corner;
        cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 80, 80);
        cairo_t *cr = cairo_create(image);
        gtk_widget_draw(widget, cr);
        cairo_destroy(cr);
        center = at(image, 40, 40);
        corner = at(image, 1, 1);
        cairo_surface_destroy(image);
        cap->center[cap->pictures] = center;
        cap->corner[cap->pictures] = corner;
        ++cap->pictures;
    }
    if (!GTK_IS_CONTAINER(widget)) return;
    GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
    for (GList *i = children; i; i = i->next) inspect(i->data, cap);
    g_list_free(children);
}

static int capture(void *data) {
    Capture *cap = data;
    cap->pictures = 0;
    GList *wins = gtk_window_list_toplevels();
    for (GList *i = wins; i; i = i->next)
        if (gtk_widget_get_mapped(i->data)) inspect(i->data, cap);
    g_list_free(wins);
    if (cap->pictures != 4) return 0;
    cap->checked = TRUE;
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    if (!gtk_init_check(NULL, NULL)) return 77;
    UINativeControl items[4] = {0};
    Capture seen = {0};
    UINativeView v = {.title = "Mocida GTK icon pixels", .width = 400, .height = 110,
        .controls = items, .count = 4, .onPoll = capture, .userData = &seen};
    const uint32_t tints[4] = {0xffffffff, 0xff28c878, 0x8040a0f0, 0xffa030f0};
    for (int i = 0; i < 4; ++i) {
        items[i] = (UINativeControl){.kind = UI_NATIVE_ICON, .assetPath = argv[1],
            .x = 12 + i * 96, .y = 12, .width = 80, .height = 80, .imageFit = UI_NATIVE_FIT_CONTAIN,
            .minimum = i == 3 ? 24 : 0, .maximum = i % 2, .textColor = tints[i]};
    }
    if (!UINative_CheckAssets(&v)) return 2;
    items[0].value = 1; /* SF symbols are Apple-only, not a fallback placeholder on GTK. */
    if (UINative_CheckAssets(&v)) return 3;
    items[0].value = 0;
    if (UINative_Run(&v) != UI_NATIVE_COMPLETE || !seen.checked) return 4;
    unsigned plain = 0, green = 0, translucent = 0, rounded = 0;
    for (unsigned i = 0; i < seen.pictures; ++i) {
        plain += seen.center[i] == 0xffffffff && seen.corner[i] == 0xffffffff;
        green += seen.center[i] == 0xff28c878 && seen.corner[i] == 0xff28c878;
        translucent += seen.center[i] == 0x80205078 && seen.corner[i] == 0x80205078;
        rounded += seen.center[i] == 0xffa030f0 && seen.corner[i] == 0;
        printf("GTK icon [%u]: center=%08x corner=%08x\n", i, seen.center[i], seen.corner[i]);
    }
    return plain == 1 && green == 1 && translucent == 1 && rounded == 1 ? 0 : 5;
}
