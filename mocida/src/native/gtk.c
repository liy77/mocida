/* GTK owns the window, controls, focus/IME and event dispatch; no SDL loop. */
#include "platform.h"

#include <gtk/gtk.h>
#include <string.h>

typedef struct NativeGtk NativeGtk;
typedef struct {
    NativeGtk *host;
    GtkWidget *widget;
    char *modelText;
    int index;
    int x, y, w, h;
} GtkSlot;

struct NativeGtk {
    const UINativeView *view;
    GtkWidget *window;
    GtkWidget *fixed;
    GtkSlot *slots;
    GMainLoop *loop;
    cairo_surface_t *tile;
    int width, height;
    gboolean syncing;
    gboolean closing;
};

static const char *label_text(const UINativeControl *control) {
    return control->text ? control->text : "";
}

/* One small, opaque RGB surface per window. Never resample the material
 * per pixel on each repaint. Cairo scales it at the current display DPI. */
static cairo_surface_t *make_tile(const UINativeView *view) {
    char *theme = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-theme-name", &theme, NULL);
    const int reduce = mocida_native_reduce() || (theme && strstr(theme, "HighContrast"));
    g_free(theme);

    const int size = (reduce || !view->material) ? 1 : 64;
    cairo_surface_t *tile = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size, size);
    if (cairo_surface_status(tile) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(tile);
        return NULL;
    }
    cairo_surface_flush(tile);
    unsigned char *pixels = cairo_image_surface_get_data(tile);
    const int stride = cairo_image_surface_get_stride(tile);
    for (int y = 0; y < size; ++y) {
        uint32_t *row = (uint32_t *)(pixels + y * stride);
        for (int x = 0; x < size; ++x) {
            row[x] = mocida_native_sample(view, (x + 0.5f) / size, (y + 0.5f) / size, reduce);
        }
    }
    cairo_surface_mark_dirty(tile);
    return tile;
}

static gboolean draw_material(GtkWidget *area, cairo_t *cr, gpointer data) {
    const NativeGtk *host = data;
    const double size = cairo_image_surface_get_width(host->tile);
    cairo_save(cr);
    cairo_scale(cr, gtk_widget_get_allocated_width(area) / size,
                gtk_widget_get_allocated_height(area) / size);
    cairo_set_source_surface(cr, host->tile, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
    return TRUE;
}

static void apply_text_style(GtkSlot *slot, const UINativeControl *c) {
    GtkWidget *w = slot->widget;
    if (GTK_IS_BUTTON(w)) {
        w = gtk_bin_get_child(GTK_BIN(w));
        if (GTK_IS_LABEL(w)) gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_END);
    }
    if (!GTK_IS_LABEL(w) && !GTK_IS_ENTRY(w)) return;

    PangoAttrList *attrs = pango_attr_list_new();
    if (c->fontSize > 0)
        pango_attr_list_insert(attrs, pango_attr_size_new_absolute(c->fontSize * PANGO_SCALE));
    if (c->bold) pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));

    /* Only text directly on the shared surface needs a contrasting foreground.
     * Buttons and text fields retain their GTK theme's own foreground. */
    if (c->kind == UI_NATIVE_TEXT || c->kind == UI_NATIVE_TOGGLE) {
        const gboolean dark = (slot->host->view->flags & UI_NATIVE_DARK) != 0;
        pango_attr_list_insert(attrs, dark ? pango_attr_foreground_new(0xf2f2, 0xf5f5, 0xfafa)
                                           : pango_attr_foreground_new(0x1717, 0x2121, 0x3030));
    }
    if (GTK_IS_ENTRY(w)) gtk_entry_set_attributes(GTK_ENTRY(w), attrs);
    else gtk_label_set_attributes(GTK_LABEL(w), attrs);
    pango_attr_list_unref(attrs);
}

static void sync_controls(NativeGtk *host) {
    host->syncing = TRUE;
    for (int i = 0; i < host->view->count; ++i) {
        const UINativeControl *c = &host->view->controls[i];
        GtkSlot *slot = &host->slots[i];
        GtkWidget *w = slot->widget;

        if (slot->x != c->x || slot->y != c->y) {
            gtk_fixed_move(GTK_FIXED(host->fixed), w, c->x, c->y);
            slot->x = c->x;
            slot->y = c->y;
        }
        if (slot->w != c->width || slot->h != c->height) {
            gtk_widget_set_size_request(w, c->width, c->height);
            slot->w = c->width;
            slot->h = c->height;
        }

        if (c->kind == UI_NATIVE_SLIDER) {
            GtkRange *range = GTK_RANGE(w);
            GtkAdjustment *a = gtk_range_get_adjustment(range);
            if (gtk_adjustment_get_lower(a) != c->minimum || gtk_adjustment_get_upper(a) != c->maximum)
                gtk_range_set_range(range, c->minimum, c->maximum);
            if (gtk_range_get_value(range) != c->value) gtk_range_set_value(range, c->value);
        } else if (c->kind == UI_NATIVE_TOGGLE) {
            GtkToggleButton *toggle = GTK_TOGGLE_BUTTON(w);
            if (gtk_toggle_button_get_active(toggle) != !!c->value)
                gtk_toggle_button_set_active(toggle, !!c->value);
        }
        /* Text pointers may reference a buffer updated in place. Keep a copy
         * so unrelated callbacks don't discard unbound input or move its caret. */
        const char *s = label_text(c);
        if (g_strcmp0(slot->modelText, s) == 0) continue;
        g_free(slot->modelText);
        slot->modelText = g_strdup(s);
        if (GTK_IS_LABEL(w)) gtk_label_set_text(GTK_LABEL(w), s);
        else if (GTK_IS_BUTTON(w)) gtk_button_set_label(GTK_BUTTON(w), s);
        else if (GTK_IS_ENTRY(w)) {
            if (strcmp(gtk_entry_get_text(GTK_ENTRY(w)), s) != 0)
                gtk_entry_set_text(GTK_ENTRY(w), s);
        } else if (GTK_IS_SCALE(w)) {
            atk_object_set_name(gtk_widget_get_accessible(w), s);
        }
        apply_text_style(slot, c);
    }
    host->syncing = FALSE;
}

/* GtkFixed treats size requests as minima. An impossible request would
 * overlap the next row on themes with larger controls or accessibility fonts.
 * Validate a complete offscreen tree before invoking any client callback. */
static gboolean controls_fit(NativeGtk *host) {
    for (int i = 0; i < host->view->count; ++i) {
        const GtkSlot *slot = &host->slots[i];
        GtkRequisition minimum;
        gtk_widget_get_preferred_size(slot->widget, &minimum, NULL);
        if (minimum.width > slot->w || minimum.height > slot->h) return FALSE;
    }
    return TRUE;
}

static void resize_controls(NativeGtk *host, int width, int height) {
    if (host->closing || (host->width == width && host->height == height)) return;
    host->width = width;
    host->height = height;
    if (host->view->onLayout) host->view->onLayout(host->view->userData, width, height);
    sync_controls(host);
}

static void size_changed(GtkWidget *area, GtkAllocation *size, gpointer data) {
    (void)area;
    resize_controls(data, size->width, size->height);
}

static void request_close(NativeGtk *host) {
    host->closing = TRUE;
    g_main_loop_quit(host->loop);
}

static void window_destroyed(GtkWidget *window, gpointer data) {
    (void)window;
    NativeGtk *host = data;
    host->window = NULL;
    request_close(host);
}

static void activated(GtkWidget *widget, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (host->syncing || host->closing) return;
    UINativeControl *c = &host->view->controls[slot->index];
    int value = 0;
    const char *text = NULL;
    if (c->kind == UI_NATIVE_TOGGLE)
        value = c->value = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget));
    else if (c->kind == UI_NATIVE_SLIDER)
        value = c->value = (int32_t)gtk_range_get_value(GTK_RANGE(widget));
    else if (c->kind == UI_NATIVE_INPUT) text = gtk_entry_get_text(GTK_ENTRY(widget));
    else value = 1;

    if (host->view->onEvent &&
        host->view->onEvent(host->view->userData, slot->index, value, text)) {
        request_close(host);
    } else if (!host->closing) {
        sync_controls(host);
    }
}

static gboolean poll_watcher(gpointer data) {
    NativeGtk *host = data;
    if (!host->closing && host->view->onPoll(host->view->userData)) request_close(host);
    return G_SOURCE_CONTINUE; /* unregistered synchronously after the loop */
}

static void add_control(NativeGtk *host, int index) {
    GtkSlot *slot = &host->slots[index];
    const UINativeControl *c = &host->view->controls[index];
    slot->host = host;
    slot->index = index;
    slot->x = c->x;
    slot->y = c->y;
    const char *signal = NULL;
    switch (c->kind) {
    case UI_NATIVE_TEXT:
        slot->widget = gtk_label_new(NULL);
        gtk_label_set_xalign(GTK_LABEL(slot->widget), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(slot->widget), PANGO_ELLIPSIZE_END);
        break;
    case UI_NATIVE_BUTTON:
        slot->widget = gtk_button_new_with_label("");
        signal = "clicked";
        break;
    case UI_NATIVE_TOGGLE:
        slot->widget = gtk_check_button_new_with_label("");
        signal = "toggled";
        break;
    case UI_NATIVE_SLIDER:
        slot->widget = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                               c->minimum, c->maximum, 1);
        gtk_scale_set_draw_value(GTK_SCALE(slot->widget), FALSE);
        gtk_range_set_round_digits(GTK_RANGE(slot->widget), 0);
        signal = "value-changed";
        break;
    case UI_NATIVE_INPUT:
        slot->widget = gtk_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(slot->widget), 1);
        signal = "changed";
        break;
    }
    gtk_fixed_put(GTK_FIXED(host->fixed), slot->widget, c->x, c->y);
    if (signal) g_signal_connect(slot->widget, signal, G_CALLBACK(activated), slot);
}

int mocida_native_platform_run(const UINativeView *view) {
    if (!gtk_init_check(NULL, NULL) || !gdk_display_get_default()) return UI_NATIVE_UNAVAILABLE;
    NativeGtk host = {0};
    host.view = view;
    host.tile = make_tile(view);
    if (!host.tile) return UI_NATIVE_UNAVAILABLE;
    host.loop = g_main_loop_new(NULL, FALSE);
    host.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(host.window), view->title ? view->title : "");
    gtk_window_set_default_size(GTK_WINDOW(host.window), view->width, view->height);
    gtk_widget_set_size_request(host.window, MAX(1, view->minWidth), MAX(1, view->minHeight));
    g_signal_connect(host.window, "destroy", G_CALLBACK(window_destroyed), &host);

    /* The overlay keeps fixed control requisitions out of the top-level
     * minimum: a responsive view must be able to shrink after it grows. */
    GtkWidget *overlay = gtk_overlay_new();
    GtkWidget *area = gtk_drawing_area_new();
    host.fixed = gtk_fixed_new();
    gtk_container_add(GTK_CONTAINER(host.window), overlay);
    gtk_container_add(GTK_CONTAINER(overlay), area);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), host.fixed);
    g_signal_connect(area, "draw", G_CALLBACK(draw_material), &host);
    host.slots = g_new0(GtkSlot, view->count);
    for (int i = 0; i < view->count; ++i) add_control(&host, i);
    sync_controls(&host);
    gtk_widget_show_all(overlay);
    int status = UI_NATIVE_UNAVAILABLE;
    if (!controls_fit(&host)) goto cleanup;
    status = UI_NATIVE_COMPLETE;
    resize_controls(&host, view->width, view->height);
    g_signal_connect(area, "size-allocate", G_CALLBACK(size_changed), &host);
    if (view->flags & UI_NATIVE_PROBE) {
        gtk_widget_realize(host.window);
        for (int i = 0; i < view->count; ++i) {
            if (view->controls[i].kind != UI_NATIVE_BUTTON) continue;
            gtk_button_clicked(GTK_BUTTON(host.slots[i].widget));
            break;
        }
    } else {
        if (view->flags & UI_NATIVE_HIDDEN) gtk_widget_realize(host.window);
        else gtk_widget_show(host.window);
        guint timer = view->onPoll ? g_timeout_add(200, poll_watcher, &host) : 0;
        if (!host.closing) g_main_loop_run(host.loop);
        if (timer) g_source_remove(timer);
    }
cleanup:
    if (host.window) gtk_widget_destroy(host.window);
    for (int i = 0; i < view->count; ++i) g_free(host.slots[i].modelText);
    g_free(host.slots);
    cairo_surface_destroy(host.tile);
    g_main_loop_unref(host.loop);
    return status;
}
