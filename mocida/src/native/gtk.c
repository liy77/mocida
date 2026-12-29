/* GTK owns the window, controls, focus/IME and event dispatch; no SDL loop. */
#define _POSIX_C_SOURCE 200809L
#include "platform.h"
#include "material_region.h"
#include "gesture_input.h"
#include "mouse_events.h"
#include "file_drop_gtk.h"
#include "assets_posix.h"
#include "canvas/painter.h"
#include <dlfcn.h>
#include <uikit/appearance.h>

#include <gtk/gtk.h>
#ifdef MOCIDA_NATIVE_GTK_VIDEO
#include "video/gtk.h"
#endif
#ifdef MOCIDA_NATIVE_WEBVIEW_GTK
#include "webview_gtk.h"
#endif
#if defined(MOCIDA_NATIVE_SURFACE_X11) || defined(GDK_WINDOWING_X11)
#include <gdk/gdkx.h>
#endif
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
#include <gdk/gdkwayland.h>
#include <wayland-client.h>
#endif
#if defined(MOCIDA_NATIVE_SURFACE_X11) || defined(MOCIDA_NATIVE_SURFACE_WAYLAND)
#include <uikit/native_scene3d.h>
#define MOCIDA_GTK_SURFACE 1
#endif
#include <pango/pangofc-fontmap.h>
#include <string.h>

typedef struct NativeGtk NativeGtk;
/* The top-level of the view running on the UI thread, for UINative_Window*. */
static GtkWidget *runningWindow;
/* Custom title bar and maximum size for the view about to run. */
static int customTitlebar, maxWidth, maxHeight;
void mocida_capture_bind_window(GtkWidget *window);
int mocida_capture_see_through(void);
int mocida_wsl_session(void);
int mocida_wsl_window_frame(UINativeRect *frame);
int mocida_wsl_window_move(const UINativeRect *frame);
int mocida_wsl_cursor(int32_t *x, int32_t *y);
int mocida_x11_cursor(int32_t *x, int32_t *y);
int mocida_wayland_desktop(void);
int mocida_portal_pointer(int32_t *x, int32_t *y);
typedef struct {
    MocidaRegionCache tile;
    UIMaterialPointer light;
    int dragging;
} GtkRegion;
typedef struct {
    NativeGtk *host;
    GtkWidget *widget;
    GtkWidget *switchControl;
    GtkWidget *caption;
    GtkWidget *dropLabel;
    GtkWidget *document; /* for a real GtkScrolledWindow */
    GtkTextView *textArea;
    MocidaGesture *gesture;
    guint gestureTimer;
    GtkToggleButton **segments; /* allocated only for segmented controls */
    char *modelText;
    cairo_surface_t *image;
    GtkRegion *region;
    int index;
    MocidaPointer pointer;
    int x, y, w, h;
    GtkCssProvider *ink; /* a text field's own colour */
    uint32_t inkColor;
} GtkSlot;

struct NativeGtk {
    const UINativeView *view;
    const UINativeContainerInfo *tree;
    const UINativeSurface *surface;
    gboolean surfaceAttached, surfaceFailed;
    const UINativeCanvasBinding *canvases;
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
    struct wl_surface *waylandSurface;
    struct wl_subsurface *waylandRole;
    struct wl_callback *waylandFrame;
    guint waylandIdle;
    gboolean waylandDirty;
    int waylandX, waylandY, waylandScale;
#endif
    GtkWidget *window;
    GtkWidget *fixed;
    GtkSlot *slots;
    GMainLoop *loop;
    cairo_surface_t *tile;
    GHashTable *images;
    PangoFontMap *fontMap;
    char **aliases;
    GtkCssProvider *skin;
    UIAppearancePalette palette;
    int width, height, dialogIndex;
    gboolean highContrast;
    gboolean syncing;
    gboolean closing, failed;
    guint frameTimer; /* low-rate sprite updates */
    guint frameTick;  /* GDK frame clock while a view is moving */
};

static gboolean high_contrast(void);

static gboolean draw_region(GtkWidget *widget, cairo_t *cr, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    GtkRegion *region = slot->region;
    const UINativeControl *c = &host->view->controls[slot->index];
    const int width = gtk_widget_get_allocated_width(widget);
    const int height = gtk_widget_get_allocated_height(widget);
    const int parentW = gtk_widget_get_allocated_width(host->fixed);
    const int parentH = gtk_widget_get_allocated_height(host->fixed);
    if (width < 1 || height < 1 || parentW < 1 || parentH < 1) return FALSE;
    MocidaRegionWindowSource source;
    const uint64_t generation = mocida_native_region_window_source(&source, host->view, slot->index,
        (float)parentW, (float)parentH);
    if (!mocida_native_region_tile(&region->tile, c, host->view, (float)c->x, (float)c->y,
            (float)width, (float)height, (float)gtk_widget_get_scale_factor(widget),
            mocida_native_reduce() || high_contrast(), region->light,
            mocida_native_region_window, &source, generation)) return FALSE;
    MocidaRegionCache *tile = &region->tile;
    cairo_surface_t *image = cairo_image_surface_create_for_data((unsigned char *)tile->pixels,
        CAIRO_FORMAT_ARGB32, tile->width, tile->height, 4 * tile->width);
    if (cairo_surface_status(image) == CAIRO_STATUS_SUCCESS) {
        cairo_save(cr);
        cairo_scale(cr, (double)width / tile->width, (double)height / tile->height);
        cairo_set_source_surface(cr, image, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
        cairo_rectangle(cr, 0, 0, tile->width, tile->height);
        cairo_fill(cr);
        cairo_restore(cr);
    }
    cairo_surface_destroy(image);
    return TRUE;
}

static gboolean region_event(GtkWidget *widget, GdkEvent *event, gpointer data) {
    GtkSlot *slot = data;
    GtkRegion *region = slot->region;
    const UINativeControl *c = &slot->host->view->controls[slot->index];
    double x = 0, y = 0;
    gdk_event_get_coords(event, &x, &y);
    const int width = MAX(1, gtk_widget_get_allocated_width(widget));
    const int height = MAX(1, gtk_widget_get_allocated_height(widget));
    const gboolean inside = mocida_native_region_hit(c, (float)x * c->width / width,
                                                        (float)y * c->height / height);
    float strength = inside ? .75f : 0.f;
    switch (event->type) {
    case GDK_BUTTON_PRESS:
        if (event->button.button != 1 || !inside ||
            mocida_native_reduce() || high_contrast()) return FALSE;
        region->dragging = 1;
        break;
    case GDK_BUTTON_RELEASE:
        if (event->button.button != 1) return FALSE;
        region->dragging = 0;
        break;
    case GDK_LEAVE_NOTIFY:
        strength = 0.f;
        break;
    case GDK_GRAB_BROKEN:
        region->dragging = 0;
        strength = 0.f;
        break;
    case GDK_ENTER_NOTIFY:
    case GDK_MOTION_NOTIFY:
        break;
    default:
        return FALSE;
    }
    if (mocida_native_region_light(&region->light, (float)x / width, (float)y / height,
        region->dragging ? 1.f : strength))
        gtk_widget_queue_draw(widget);
    return FALSE;
}

static const char *label_text(const UINativeControl *control) {
    return control->text ? control->text : "";
}

static gboolean high_contrast(void) {
    char *theme = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-theme-name", &theme, NULL);
    gboolean enabled = theme && (strstr(theme, "HighContrast") || strstr(theme, "highcontrast"));
    g_free(theme);
    return enabled;
}

/* One small opaque surface per window, scaled at the current display DPI. */
static cairo_surface_t *make_tile(const UINativeView *view, gboolean highContrast) {
    const int reduce = mocida_native_reduce() || highContrast;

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

static void clear_see_through(cairo_t *cr) {
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
}

static gboolean draw_window_glass(GtkWidget *widget, cairo_t *cr, gpointer data) {
    (void)widget;
    (void)data;
    /* The layered Windows pill shows the desktop through clear pixels. The
     * GTK window has to start from the same clear surface, or the theme fill
     * hides the capture. */
    if (mocida_capture_see_through()) clear_see_through(cr);
    return FALSE;
}

/* Clear pixels need a compositor. Without one X11 shows them black, so the window is cut to
 * what was drawn: every pixel of `mask` that is not clear. */
#define MOCIDA_SHAPE_ALPHA 6
static cairo_region_t *shape_of(cairo_surface_t *mask) {
    cairo_region_t *region = cairo_region_create();
    cairo_surface_flush(mask);
    const unsigned char *pixels = cairo_image_surface_get_data(mask);
    const int stride = cairo_image_surface_get_stride(mask);
    const int width = cairo_image_surface_get_width(mask), height = cairo_image_surface_get_height(mask);
    for (int y = 0; y < height; ++y) {
        const unsigned char *row = pixels + y * stride;
        for (int x = 0; x < width; ++x) {
            if (row[x] < MOCIDA_SHAPE_ALPHA) continue;
            const int from = x;
            while (x < width && row[x] >= MOCIDA_SHAPE_ALPHA) ++x;
            cairo_region_union_rectangle(region, &(cairo_rectangle_int_t){from, y, x - from, 1});
        }
    }
    return region;
}

/* Set at the X server, not through GDK: GDK would then draw inside the old shape only, and a
 * window that grows would stay cut. NULL gives the window its rectangle back. */
static void set_window_shape(GtkWidget *widget, const cairo_region_t *region) {
#ifdef GDK_WINDOWING_X11
    static void (*combine)(Display *, Window, int, int, int, XRectangle *, int, int, int);
    static void (*reset)(Display *, Window, int, int, int, Pixmap, int);
    GdkWindow *window = gtk_widget_get_window(widget);
    if (!window || !GDK_IS_X11_WINDOW(window)) return;
    if (!combine) {
        void *ext = dlopen("libXext.so.6", RTLD_NOW);
        if (!ext) return;
        reset = dlsym(ext, "XShapeCombineMask");
        combine = dlsym(ext, "XShapeCombineRectangles");
    }
    if (!combine || !reset) return;
    Display *display = GDK_WINDOW_XDISPLAY(window);
    /* Bounding (0) is what is seen, input (2) follows it by itself; 0 is ShapeSet. */
    if (!region) {
        reset(display, GDK_WINDOW_XID(window), 0, 0, 0, None, 0);
        return;
    }
    const int scale = gdk_window_get_scale_factor(window), count = cairo_region_num_rectangles(region);
    XRectangle *rects = g_new(XRectangle, MAX(1, count));
    for (int i = 0; i < count; ++i) {
        cairo_rectangle_int_t r;
        cairo_region_get_rectangle(region, i, &r);
        rects[i] = (XRectangle){(short)(r.x * scale), (short)(r.y * scale),
                                (unsigned short)(r.width * scale), (unsigned short)(r.height * scale)};
    }
    combine(display, GDK_WINDOW_XID(window), 0, 0, 0, rects, count, 0, 0);
    g_free(rects);
#else
    (void)widget;
    (void)region;
#endif
}

typedef struct {
    cairo_surface_t *mask;
    cairo_region_t *region;
} WindowShape;

static void free_shape(WindowShape *shape) {
    if (shape->mask) cairo_surface_destroy(shape->mask);
    if (shape->region) cairo_region_destroy(shape->region);
    *shape = (WindowShape){0};
}

/* Runs after the children, when the frame is complete. */
static gboolean draw_window_shape(GtkWidget *widget, cairo_t *cr, gpointer data) {
    WindowShape *shape = data;
    if (!mocida_capture_see_through() || gdk_screen_is_composited(gtk_widget_get_screen(widget))) {
        if (shape->region) set_window_shape(widget, NULL);
        free_shape(shape);
        return FALSE;
    }
    const int width = gtk_widget_get_allocated_width(widget), height = gtk_widget_get_allocated_height(widget);
    if (shape->mask && (cairo_image_surface_get_width(shape->mask) != width ||
                        cairo_image_surface_get_height(shape->mask) != height)) {
        cairo_surface_destroy(shape->mask);
        shape->mask = NULL;
    }
    if (!shape->mask) shape->mask = cairo_image_surface_create(CAIRO_FORMAT_A8, width, height);
    /* Only the damaged part of the frame is on the target. */
    cairo_rectangle_list_t *damage = cairo_copy_clip_rectangle_list(cr);
    cairo_t *copy = cairo_create(shape->mask);
    if (damage->status == CAIRO_STATUS_SUCCESS) {
        for (int i = 0; i < damage->num_rectangles; ++i) {
            const cairo_rectangle_t *r = &damage->rectangles[i];
            cairo_rectangle(copy, r->x, r->y, r->width, r->height);
        }
        cairo_clip(copy);
    }
    cairo_rectangle_list_destroy(damage);
    cairo_set_operator(copy, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(copy, cairo_get_target(cr), 0, 0);
    cairo_paint(copy);
    cairo_destroy(copy);
    cairo_region_t *region = shape_of(shape->mask);
    if (!shape->region || !cairo_region_equal(region, shape->region)) {
        set_window_shape(widget, region);
        if (shape->region) cairo_region_destroy(shape->region);
        shape->region = region;
    } else cairo_region_destroy(region);
    /* Clear glass has nothing behind it here: it gets the ground of its theme. */
    const double ground = mocida_capture_see_through() == 2 ? 0.95 : 0.11;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_DEST_OVER);
    cairo_set_source_rgb(cr, ground, ground, ground + 0.02);
    cairo_paint(cr);
    cairo_restore(cr);
    return FALSE;
}

static gboolean draw_material(GtkWidget *area, cairo_t *cr, gpointer data) {
    const NativeGtk *host = data;
    if (mocida_capture_see_through()) {
        clear_see_through(cr);
        return FALSE;
    }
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

typedef struct {
    int32_t width, height;
    uint64_t pixelsAvailable;
    gboolean metadataOnly;
    gboolean rejected;
} ImageProbe;

static void probe_image_size(GdkPixbufLoader *loader, gint width, gint height, gpointer data) {
    ImageProbe *probe = data;
    if (width < 1 || height < 1 || width > MOCIDA_IMAGE_MAX_SIDE ||
        height > MOCIDA_IMAGE_MAX_SIDE ||
        (uint64_t)width * height > MOCIDA_IMAGE_MAX_PIXELS ||
        (uint64_t)width * height > probe->pixelsAvailable) probe->rejected = TRUE;
    else {
        probe->width = width;
        probe->height = height;
    }
    /* Intrinsic sizing never needs a full bitmap. */
    if (probe->metadataOnly || probe->rejected) gdk_pixbuf_loader_set_size(loader, 1, 1);
}

static gboolean load_image(const char *path, ImageProbe *probe, cairo_surface_t **surface) {
    size_t fileBytes = 0;
    FILE *file = mocida_asset_open(path, MOCIDA_IMAGE_MAX_BYTES, &fileBytes);
    if (!file) return FALSE;
    const int type = mocida_asset_type(file);
    const char *decoder = type == MOCIDA_ASSET_PNG ? "png" :
                          type == MOCIDA_ASSET_JPEG ? "jpeg" : NULL;
    GdkPixbufLoader *loader = decoder ? gdk_pixbuf_loader_new_with_type(decoder, NULL) : NULL;
    if (!loader) {
        fclose(file);
        return FALSE;
    }
    g_signal_connect(loader, "size-prepared", G_CALLBACK(probe_image_size), probe);
    unsigned char buffer[8192];
    gboolean okay = TRUE;
    while (fileBytes && !probe->rejected) {
        const size_t size = MIN(fileBytes, sizeof(buffer));
        if (fread(buffer, 1, size, file) != size ||
            !gdk_pixbuf_loader_write(loader, buffer, size, NULL)) {
            okay = FALSE;
            break;
        }
        fileBytes -= size;
        if (probe->metadataOnly && probe->width) break;
    }
    gboolean complete = gdk_pixbuf_loader_close(loader, NULL);
    gboolean valid = okay && !probe->rejected && probe->width && probe->height;
    if (!probe->metadataOnly && valid) {
        GdkPixbuf *pixbuf = gdk_pixbuf_loader_get_pixbuf(loader);
        valid = complete && pixbuf && gdk_pixbuf_get_width(pixbuf) == probe->width &&
                gdk_pixbuf_get_height(pixbuf) == probe->height;
        /* A no-window preflight can decode without a GDK display. Only the
         * real window needs the cached, premultiplied Cairo bitmap. */
        if (valid && surface) {
            *surface = gdk_cairo_surface_create_from_pixbuf(pixbuf, 1, NULL);
            valid = *surface && cairo_surface_status(*surface) == CAIRO_STATUS_SUCCESS;
            if (!valid && *surface) {
                cairo_surface_destroy(*surface);
                *surface = NULL;
            }
        }
    }
    if (!valid) probe->width = probe->height = 0;
    g_object_unref(loader);
    fclose(file);
    return valid;
}

int mocida_native_image_size(const char *path, int32_t *width, int32_t *height) {
    ImageProbe probe = {0};
    if (!width || !height) return 0;
    probe.metadataOnly = TRUE;
    probe.pixelsAvailable = MOCIDA_IMAGE_MAX_PIXELS;
    const int valid = load_image(path, &probe, NULL);
    *width = probe.width;
    *height = probe.height;
    return valid;
}

static void free_image(gpointer image) {
    if (image) cairo_surface_destroy(image);
}

static gboolean prepare_images(NativeGtk *host, gboolean render) {
    uint64_t pixelsLeft = MOCIDA_IMAGE_TOTAL_PIXELS;
    for (int i = 0; i < host->view->count; ++i) {
        const UINativeControl *c = &host->view->controls[i];
        if (c->kind != UI_NATIVE_IMAGE) continue;
        if (!host->images) host->images = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                                             free_image);
        if (g_hash_table_contains(host->images, c->assetPath)) continue;
        ImageProbe probe = {0};
        probe.pixelsAvailable = pixelsLeft;
        cairo_surface_t *image = NULL;
        if (!load_image(c->assetPath, &probe, render ? &image : NULL)) return FALSE;
        pixelsLeft -= (uint64_t)probe.width * probe.height;
        g_hash_table_insert(host->images, g_strdup(c->assetPath), image);
    }
    return TRUE;
}

static gboolean draw_image(GtkWidget *widget, cairo_t *cr, gpointer data) {
    const GtkSlot *slot = data;
    const UINativeControl *c = &slot->host->view->controls[slot->index];
    cairo_surface_t *image = slot->image;
    const double w = gtk_widget_get_allocated_width(widget);
    const double h = gtk_widget_get_allocated_height(widget);
    const double sw = cairo_image_surface_get_width(image);
    const double sh = cairo_image_surface_get_height(image);
    if (w <= 0 || h <= 0) return TRUE;
    const MocidaAssetRect draw = mocida_asset_rect(c->imageFit, w, h, sw, sh);

    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_clip(cr);
    cairo_translate(cr, draw.x, draw.y);
    cairo_scale(cr, draw.width / sw, draw.height / sh);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_rectangle(cr, 0, 0, sw, sh);
    cairo_fill(cr);
    cairo_restore(cr);
    return TRUE;
}

static gboolean prepare_fonts(NativeGtk *host) {
    const UINativeView *view = host->view;
    if (!view->fontCount) return TRUE;
    FcConfig *config = FcInitLoadConfig();
    if (!config) return FALSE;

    /* Add a private alias while the app font is scanned. Don't modify the
     * global font registry or the font map of any unrelated GTK widget. */
    GString *rules = g_string_new("<fontconfig>");
    host->aliases = g_new0(char *, view->fontCount);
    gboolean okay = TRUE;
    for (int i = 0; i < view->fontCount; ++i) {
        const char *path = view->fonts[i].path;
        FILE *file = mocida_asset_open(path, MOCIDA_FONT_MAX_BYTES, NULL);
        okay = file && mocida_asset_type(file) == MOCIDA_ASSET_FONT;
        if (file) fclose(file);
        if (!okay) break;
        char *escaped = g_markup_escape_text(path, -1);
        host->aliases[i] = g_strdup_printf("Mocida private face %d", i);
        g_string_append_printf(rules,
            "<match target=\"scan\"><test name=\"file\" compare=\"eq\"><string>%s</string>"
            "</test><edit name=\"family\" mode=\"prepend_first\" binding=\"strong\">"
            "<string>%s</string></edit></match>", escaped, host->aliases[i]);
        g_free(escaped);
    }
    g_string_append(rules, "</fontconfig>");
    if (okay) okay = FcConfigParseAndLoadFromMemory(config, (const FcChar8 *)rules->str, FcFalse) &&
                    FcConfigSetRescanInterval(config, 0) && FcConfigBuildFonts(config);
    g_string_free(rules, TRUE);
    for (int i = 0; okay && i < view->fontCount; ++i)
        okay = FcConfigAppFontAddFile(config, (const FcChar8 *)view->fonts[i].path);

    /* Do not accidentally match an installed face with the same family. */
    for (int i = 0; okay && i < view->fontCount; ++i) {
        FcPattern *query = FcPatternBuild(NULL, FC_FAMILY, FcTypeString, host->aliases[i], NULL);
        FcResult result;
        FcChar8 *selected = NULL;
        FcPattern *match = NULL;
        if (query) {
            FcConfigSubstitute(config, query, FcMatchPattern);
            FcDefaultSubstitute(query);
            match = FcFontMatch(config, query, &result);
        }
        okay = match && FcPatternGetString(match, FC_FILE, 0, &selected) == FcResultMatch &&
               !strcmp((const char *)selected, view->fonts[i].path);
        if (query) FcPatternDestroy(query);
        if (match) FcPatternDestroy(match);
    }
    if (okay) {
        host->fontMap = pango_cairo_font_map_new_for_font_type(CAIRO_FONT_TYPE_FT);
        okay = host->fontMap && PANGO_IS_FC_FONT_MAP(host->fontMap);
        if (okay) pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(host->fontMap), config);
    }
    FcConfigDestroy(config);
    return okay;
}

static const char *font_family(const NativeGtk *host, const char *family) {
    if (!family || !*family) return NULL;
    for (int i = 0; i < host->view->fontCount; ++i)
        if (!strcmp(host->view->fonts[i].family, family)) return host->aliases[i];
    if (!g_ascii_strcasecmp(family, "system") || !g_ascii_strcasecmp(family, "system-ui")) return NULL;
    return family;
}

static gboolean generic_family(const char *family) {
    static const char *const names[] = {"system", "system-ui", "sans", "sans-serif", "serif", "monospace"};
    for (unsigned i = 0; i < G_N_ELEMENTS(names); ++i)
        if (!g_ascii_strcasecmp(family, names[i])) return TRUE;
    return FALSE;
}

static gboolean font_requests_fit(const NativeGtk *host) {
    GHashTable *available = NULL;
    gboolean okay = TRUE;
    for (int i = 0; i < host->view->count; ++i) {
        const UINativeControl *c = &host->view->controls[i];
        if (!c->fontFamily || c->kind == UI_NATIVE_SLIDER || c->kind == UI_NATIVE_IMAGE) continue;
        const char *family = font_family(host, c->fontFamily);
        if (family != c->fontFamily || generic_family(family)) continue;

        /* Pango normally substitutes an unknown family silently. Signal
         * unavailable instead, matching the other native hosts. */
        if (!available) {
            PangoFontFamily **families = NULL;
            int count = 0;
            pango_font_map_list_families(pango_cairo_font_map_get_default(), &families, &count);
            available = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
            for (int j = 0; j < count; ++j)
                g_hash_table_add(available, g_utf8_casefold(pango_font_family_get_name(families[j]), -1));
            g_free(families);
        }
        char *key = g_utf8_casefold(family, -1);
        okay = g_hash_table_contains(available, key);
        g_free(key);
        if (!okay) break;
    }
    if (available) g_hash_table_unref(available);
    return okay;
}

static void release_assets(NativeGtk *host) {
    if (host->images) g_hash_table_unref(host->images);
    if (host->fontMap) g_object_unref(host->fontMap);
    if (host->aliases)
        for (int i = 0; i < host->view->fontCount; ++i) g_free(host->aliases[i]);
    g_free(host->aliases);
}

/* Provider belongs to this form only. User themes/high contrast remain
 * authoritative when system appearance is requested. */
static GtkCssProvider *make_skin(const NativeGtk *host) {
    if (host->highContrast || UIAppearance_UsesSystem()) return NULL;
    UIAppearancePalette p = host->palette;
    char *css = g_strdup_printf(
        "@define-color mocida_surface #%06x; @define-color mocida_ink #%06x;"
        "@define-color mocida_accent #%06x; @define-color mocida_on_accent #%06x;"
        "@define-color mocida_accent_hover #%06x; @define-color mocida_accent_pressed #%06x;"
        "@define-color mocida_border #%06x; @define-color mocida_track #%06x;"
        "@define-color mocida_knob #%06x; @define-color mocida_focus #%06x;"
        "@define-color mocida_off #%06x; @define-color mocida_disabled_bg #%06x;"
        "@define-color mocida_disabled_fg #%06x;"
        "button.mocida-native, entry.mocida-native, switch.mocida-native,"
        "scale.mocida-native trough, scale.mocida-native slider {"
        "background-image:none; box-shadow:none; text-shadow:none; border:none; }"
        "button.mocida-native { min-height:0; min-width:0; padding:0 %dpx;"
        "border-radius:%dpx; background-color:@mocida_accent; color:@mocida_on_accent; }"
        "button.mocida-native:hover { background-color:@mocida_accent_hover; }"
        "button.mocida-native:active { background-color:@mocida_accent_pressed; }"
        "button.mocida-native:disabled, entry.mocida-native:disabled {"
        "background-color:@mocida_disabled_bg; color:@mocida_disabled_fg; }"
        "entry.mocida-native { min-height:0; min-width:0; padding:0 %dpx;"
        "border:1px solid @mocida_border; border-radius:%dpx;"
        "background-color:@mocida_surface; color:@mocida_ink; caret-color:@mocida_ink; }"
        "entry.mocida-native selection { background-color:@mocida_accent; color:@mocida_on_accent; }"
        "button.mocida-native:focus, entry.mocida-native:focus, switch.mocida-native:focus,"
        "scale.mocida-native:focus, checkbutton.mocida-native:focus {"
        "outline:%dpx solid @mocida_focus; outline-offset:-2px; }"
        "checkbutton.mocida-native { color:@mocida_ink; }"
        "checkbutton.mocida-native check:checked { color:@mocida_on_accent;"
        "background-image:none; background-color:@mocida_accent; border-color:@mocida_accent; }"
        "progressbar.mocida-native trough, progressbar.mocida-native progress {"
        "min-width:0; min-height:4px; border:none; border-radius:2px; background-image:none; }"
        "radiobutton.mocida-segment { border:1px solid @mocida_border; padding:0 8px;"
        "color:@mocida_ink; background-color:@mocida_surface; }"
        "radiobutton.mocida-segment:first-child { border-radius:10px 0 0 10px; }"
        "radiobutton.mocida-segment:last-child { border-radius:0 10px 10px 0; }"
        "radiobutton.mocida-segment:checked { background-color:@mocida_accent; color:@mocida_on_accent; }"
        "radiobutton.mocida-segment:focus { outline:2px solid @mocida_focus; outline-offset:-2px; }"
        "radiobutton.mocida-segment radio { min-width:0; min-height:0; margin:0; padding:0;"
        "border:none; opacity:0; -gtk-icon-source:none; }"
        "progressbar.mocida-native trough { background-color:@mocida_track; }"
        "progressbar.mocida-native progress { background-color:@mocida_accent; }"
        "scale.mocida-native { padding:0 9px; }"
        "scale.mocida-native trough { min-height:%dpx; border-radius:2px; background-color:@mocida_track; }"
        "scale.mocida-native highlight { background-color:@mocida_accent; border-radius:2px; }"
        "scale.mocida-native slider { min-width:%dpx; min-height:%dpx; margin:-7px;"
        "border-radius:99px; background-color:@mocida_knob; }"
        "switch.mocida-native { min-width:%dpx; min-height:%dpx; padding:0;"
        "border-radius:99px; background-color:@mocida_off; color:transparent; }"
        "switch.mocida-native:checked { background-color:@mocida_accent; }"
        "switch.mocida-native slider { min-width:%dpx; min-height:%dpx; margin:%dpx %dpx;"
        "border:none; background-image:none; box-shadow:none;"
        "border-radius:99px; background-color:@mocida_knob; }"
        "window.mocida-native, textview.mocida-native, notebook.mocida-native header,"
        "radiobutton.mocida-link {background-color: @mocida_surface; color:@mocida_ink; }"
        "textview.mocida-native text {background-color:transparent; color:@mocida_ink; }"
        "textview.mocida-native text selection, radiobutton.mocida-link:checked,"
        "notebook.mocida-native tab:checked {background-color:@mocida_accent; color:@mocida_on_accent; }"
        "textview.mocida-native, radiobutton.mocida-link, notebook.mocida-native header,"
        "notebook.mocida-native tab {border-radius:10px; }"
        ".mocida-panel {border-radius:16px; }"
        "button.mocida-native, entry.mocida-native, switch.mocida-native slider,"
        "scale.mocida-native slider, checkbutton.mocida-native check, radiobutton.mocida-native radio,"
        "progressbar.mocida-native progress, radiobutton.mocida-segment, radiobutton.mocida-link,"
        "textview.mocida-native, window.mocida-native, .mocida-panel, notebook.mocida-native header,"
        "notebook.mocida-native tab:checked {"
        "background-image:linear-gradient(to bottom,rgba(255,255,255,0.21),transparent 40%%,"
        "rgba(70,114,177,0.12)); box-shadow:inset 0 1px rgba(255,255,255,0.48),"
        "inset 0 0 0 1px alpha(@mocida_border,0.52),inset 0 -2px 6px rgba(49,91,170,0.14); }",
        p.surface, p.ink, p.accent, p.onAccent, p.accentHover, p.accentPressed,
        p.border, p.track, p.knob, p.focus, p.switchOff, p.disabledBackground, p.disabledText,
        UI_APPEARANCE_INPUT_INSET, UI_APPEARANCE_CONTROL_RADIUS,
        UI_APPEARANCE_INPUT_INSET, UI_APPEARANCE_CONTROL_RADIUS,
        UI_APPEARANCE_FOCUS_WIDTH, UI_APPEARANCE_SLIDER_TRACK,
        UI_APPEARANCE_SLIDER_THUMB, UI_APPEARANCE_SLIDER_THUMB,
        UI_APPEARANCE_SWITCH_WIDTH, UI_APPEARANCE_SWITCH_HEIGHT,
        UI_APPEARANCE_SLIDER_THUMB, UI_APPEARANCE_SLIDER_THUMB, UI_APPEARANCE_SWITCH_INSET,
        (UI_APPEARANCE_SWITCH_WIDTH - 2 * UI_APPEARANCE_SLIDER_THUMB) / 4);
    GtkCssProvider *provider = gtk_css_provider_new();
    GError *error = NULL;
    if (!gtk_css_provider_load_from_data(provider, css, -1, &error)) {
        g_clear_error(&error);
        g_clear_object(&provider);
    }
    g_free(css);
    return provider;
}

static void apply_skin(const NativeGtk *host, GtkWidget *widget) {
    if (!host->skin) return;
    GtkStyleContext *style = gtk_widget_get_style_context(widget);
    gtk_style_context_add_class(style, "mocida-native");
    gtk_style_context_add_provider(style, GTK_STYLE_PROVIDER(host->skin),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

/* A text field with a colour of its own: its text and its caret, over the theme's. */
static void apply_input_ink(GtkSlot *slot, const UINativeControl *c) {
    const uint32_t ink = slot->host->highContrast ? 0 : c->textColor;
    if (!GTK_IS_ENTRY(slot->widget) || ink == slot->inkColor) return;
    slot->inkColor = ink;
    if (!slot->ink) {
        slot->ink = gtk_css_provider_new();
        gtk_style_context_add_provider(gtk_widget_get_style_context(slot->widget),
            GTK_STYLE_PROVIDER(slot->ink), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
        g_object_unref(slot->ink);
    }
    char css[80] = "";
    if (ink) g_snprintf(css, sizeof(css), "entry { color:#%06x; caret-color:#%06x; }", ink & 0xffffffu, ink & 0xffffffu);
    gtk_css_provider_load_from_data(slot->ink, css, -1, NULL);
}

static void apply_text_style(GtkSlot *slot, const UINativeControl *c) {
    GtkWidget *w = slot->caption ? slot->caption : slot->widget;
    if (GTK_IS_BUTTON(w)) {
        w = gtk_bin_get_child(GTK_BIN(w));
        if (GTK_IS_LABEL(w)) gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_END);
    }
    if (!GTK_IS_LABEL(w) && !GTK_IS_ENTRY(w)) return;

    PangoAttrList *attrs = pango_attr_list_new();
    int size = c->fontSize;
    if (!size && slot->host->skin)
        size = c->kind == UI_NATIVE_BUTTON ? UI_APPEARANCE_BUTTON_SIZE : UI_APPEARANCE_LABEL_SIZE;
    if (size > 0) pango_attr_list_insert(attrs, pango_attr_size_new_absolute(size * PANGO_SCALE));
    if (c->kind == UI_NATIVE_LINK) {
        gtk_label_set_xalign(GTK_LABEL(w), 0);
        pango_attr_list_insert(attrs, pango_attr_underline_new(PANGO_UNDERLINE_SINGLE));
    }
    if (c->bold) pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    if (c->italic) pango_attr_list_insert(attrs, pango_attr_style_new(PANGO_STYLE_ITALIC));
    const char *family = font_family(slot->host, c->fontFamily);
    if (family) pango_attr_list_insert(attrs, pango_attr_family_new(family));

    /* Only text directly on the shared surface needs a contrasting foreground.
     * Buttons and text fields retain their GTK theme's own foreground. */
    if (c->kind == UI_NATIVE_TEXT || c->kind == UI_NATIVE_TOGGLE) {
        const gboolean dark = (slot->host->view->flags & UI_NATIVE_DARK) != 0;
        uint32_t rgb = slot->host->skin ? slot->host->palette.ink : (dark ? 0xf2f5fau : 0x172130u);
        if (c->kind == UI_NATIVE_TEXT && c->textColor && !slot->host->highContrast)
            rgb = c->textColor;
        pango_attr_list_insert(attrs, pango_attr_foreground_new(((rgb >> 16) & 255) * 257,
                                                               ((rgb >> 8) & 255) * 257,
                                                               (rgb & 255) * 257));
    }
    if (GTK_IS_ENTRY(w)) gtk_entry_set_attributes(GTK_ENTRY(w), attrs);
    else gtk_label_set_attributes(GTK_LABEL(w), attrs);
    pango_attr_list_unref(attrs);
}

static GtkWidget *slot_parent(const NativeGtk *host, int index) {
    const int parent = host->tree ? host->tree[index].parent : -1;
    return parent < 0 ? host->fixed : host->slots[parent].document;
}

static char *buffer_text(GtkTextBuffer *buffer) {
    GtkTextIter begin, end;
    gtk_text_buffer_get_bounds(buffer, &begin, &end);
    return gtk_text_buffer_get_text(buffer, &begin, &end, TRUE);
}

static void append_tab(GtkNotebook *tabs, const char *title) {
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *label = gtk_label_new(title);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 24);
    gtk_notebook_append_page(tabs, page, label);
    gtk_widget_show(page);
    gtk_widget_show(label);
}

static void sync_tab_items(GtkNotebook *tabs, const UINativeContainerInfo *info) {
    int current = gtk_notebook_get_n_pages(tabs);
    while (current > info->itemCount) gtk_notebook_remove_page(tabs, --current);
    for (int i = 0; i < info->itemCount; ++i) {
        if (i < current) {
            GtkWidget *page = gtk_notebook_get_nth_page(tabs, i);
            GtkLabel *label = GTK_LABEL(gtk_notebook_get_tab_label(tabs, page));
            if (g_strcmp0(gtk_label_get_text(label), info->items[i]))
                gtk_label_set_text(label, info->items[i]);
        } else {
            append_tab(tabs, info->items[i]);
        }
    }
}

static int dialog_open(const NativeGtk *host) {
    return host->dialogIndex >= 0 && host->view->controls[host->dialogIndex].value != 0;
}

static int accepts_input(const NativeGtk *host, int index) {
    if (host->view->controls[index].kind == UI_NATIVE_BUTTON && host->view->controls[index].value) return 0;
    if (mocida_native_hidden_popup(host->view, host->tree, index)) return 0;
    return host->dialogIndex < 0 ||
           (host->tree[index].parent == host->dialogIndex) == dialog_open(host);
}

static void stop_gesture_timer(GtkSlot *slot);

static void sync_modal(NativeGtk *host) {
    if (host->dialogIndex < 0) return;
    GtkWidget *dialog = host->slots[host->dialogIndex].widget;
    if (dialog_open(host) && gtk_widget_get_visible(host->window)) {
        if (!gtk_widget_get_visible(dialog)) {
            for (int i = 0; i < host->view->count; ++i) {
                GtkSlot *slot = &host->slots[i];
                if (!slot->gesture || !slot->gesture->pressed) continue;
                stop_gesture_timer(slot);
                mocida_gesture_cancel(slot->gesture);
                if (gtk_widget_has_grab(slot->widget)) gtk_grab_remove(slot->widget);
            }
            gtk_window_present(GTK_WINDOW(dialog));
        }
    } else if (gtk_widget_get_visible(dialog)) {
        gtk_widget_hide(dialog);
    }
}

static void sync_controls(NativeGtk *host) {
    host->syncing = TRUE;
    for (int i = 0; i < host->view->count; ++i) {
        const UINativeControl *c = &host->view->controls[i];
        GtkSlot *slot = &host->slots[i];
        GtkWidget *w = slot->widget;
        if (c->kind == UI_NATIVE_DIALOG) continue;
        if (c->kind == UI_NATIVE_BUTTON) gtk_widget_set_sensitive(w, !c->value);

        if (slot->x != c->x || slot->y != c->y) {
            gtk_fixed_move(GTK_FIXED(slot_parent(host, i)), w, c->x, c->y);
            slot->x = c->x;
            slot->y = c->y;
        }
        if (slot->w != c->width || slot->h != c->height) {
            gtk_widget_set_size_request(w, c->width, c->height);
            /* The viewport expands the document to its available width.
             * Keep its minimum smaller when persistent scrollbars use space. */
            if (c->kind == UI_NATIVE_SCROLL)
                gtk_widget_set_size_request(slot->document, mocida_native_scroll_document_width(c),
                                            host->tree[i].contentHeight);
            slot->w = c->width;
            slot->h = c->height;
        }

        if (c->kind == UI_NATIVE_POPUP) {
            gtk_widget_set_visible(w, c->value != 0);
            continue;
        }
        if (c->kind == UI_NATIVE_SPINNER) continue;
        if (c->kind == UI_NATIVE_CANVAS) {
            gtk_widget_queue_draw(w);
            continue;
        }
        if (mocida_native_is_segmented(c->kind)) {
            const int index = CLAMP(c->value, 0, host->tree[i].itemCount - 1);
            if (!gtk_toggle_button_get_active(slot->segments[index]))
                gtk_toggle_button_set_active(slot->segments[index], TRUE);
        } else if (mocida_native_is_tabs(c->kind)) {
            GtkNotebook *tabs = GTK_NOTEBOOK(w);
            if (c->kind == UI_NATIVE_TABS_DYNAMIC) {
                if (!mocida_native_valid_tabs(c, &host->tree[i])) {
                    host->failed = TRUE;
                    break;
                }
                sync_tab_items(tabs, &host->tree[i]);
            }
            const int page = CLAMP(c->value, 0, host->tree[i].itemCount - 1);
            if (gtk_notebook_get_current_page(tabs) != page) gtk_notebook_set_current_page(tabs, page);
        } else if (c->kind == UI_NATIVE_SLIDER) {
            GtkRange *range = GTK_RANGE(w);
            GtkAdjustment *a = gtk_range_get_adjustment(range);
            if (gtk_adjustment_get_lower(a) != c->minimum || gtk_adjustment_get_upper(a) != c->maximum)
                gtk_range_set_range(range, c->minimum, c->maximum);
            if (gtk_range_get_value(range) != c->value) gtk_range_set_value(range, c->value);
        } else if (c->kind == UI_NATIVE_TOGGLE) {
            GtkSwitch *toggle = GTK_SWITCH(slot->switchControl);
            if (gtk_switch_get_active(toggle) != !!c->value)
                gtk_switch_set_active(toggle, !!c->value);
        } else if (c->kind == UI_NATIVE_RADIO) {
            /* Selecting its peer clears this native group's old member. */
            if (c->value && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w)))
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w), TRUE);
        } else if (c->kind == UI_NATIVE_CHECKBOX) {
            GtkToggleButton *button = GTK_TOGGLE_BUTTON(w);
            if (gtk_toggle_button_get_active(button) != !!c->value)
                gtk_toggle_button_set_active(button, !!c->value);
        } else if (c->kind == UI_NATIVE_PROGRESS) {
            GtkProgressBar *progress = GTK_PROGRESS_BAR(w);
            const double fraction = CLAMP(((double)c->value - c->minimum) /
                                          ((double)c->maximum - c->minimum), 0.0, 1.0);
            if (gtk_progress_bar_get_fraction(progress) != fraction)
                gtk_progress_bar_set_fraction(progress, fraction);
        }
        if (c->kind == UI_NATIVE_INPUT) apply_input_ink(slot, c);
        /* Text pointers may reference a buffer updated in place. Keep a copy
         * so unrelated callbacks don't discard unbound input or move its caret. */
        const char *s = label_text(c);
        if (g_strcmp0(slot->modelText, s) == 0) continue;
        g_free(slot->modelText);
        slot->modelText = g_strdup(s);
        if (slot->caption) {
            // An unlabelled Switch has no caption gap in its intrinsic width.
            gtk_widget_set_no_show_all(slot->caption, !*s);
            gtk_widget_set_visible(slot->caption, *s != 0);
            gtk_label_set_text(GTK_LABEL(slot->caption), s);
            atk_object_set_name(gtk_widget_get_accessible(slot->switchControl), s);
        } else if (slot->dropLabel) {
            gtk_label_set_text(GTK_LABEL(slot->dropLabel), *s ? s : "Drop files here");
        } else if (GTK_IS_LABEL(w)) gtk_label_set_text(GTK_LABEL(w), s);
        else if (GTK_IS_BUTTON(w)) gtk_button_set_label(GTK_BUTTON(w), s);
        else if (GTK_IS_ENTRY(w)) {
            if (strcmp(gtk_entry_get_text(GTK_ENTRY(w)), s) != 0)
                gtk_entry_set_text(GTK_ENTRY(w), s);
        } else if (slot->textArea) {
            GtkTextBuffer *buffer = gtk_text_view_get_buffer(slot->textArea);
            char *previous = buffer_text(buffer);
            if (strcmp(previous, s) != 0) gtk_text_buffer_set_text(buffer, s, -1);
            g_free(previous);
        } else if (GTK_IS_SCALE(w) || c->kind == UI_NATIVE_IMAGE ||
                   c->kind == UI_NATIVE_PROGRESS) {
            atk_object_set_name(gtk_widget_get_accessible(w), s);
        }
        apply_text_style(slot, c);
    }
    if (!host->failed) sync_modal(host);
    host->syncing = FALSE;
}

/* GtkFixed treats size requests as minima. An impossible request would
 * overlap the next row on themes with larger controls or accessibility fonts.
 * Validate a complete offscreen tree before invoking any client callback. */
static gboolean controls_fit(NativeGtk *host) {
    /* The form already chose each control's rectangle. GTK's own minimum
     * (a button's padding, a switch) can be larger than a compact chrome
     * button; the window still opens and the control keeps that rectangle. */
    for (int i = 0; i < host->view->count; ++i) {
        const GtkSlot *slot = &host->slots[i];
        if (host->view->controls[i].kind == UI_NATIVE_DIALOG) continue;
        if (!slot->widget || slot->w < 1 || slot->h < 1) return FALSE;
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

static void detach_surface(NativeGtk *host) {
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
    if (host->waylandIdle) g_source_remove(host->waylandIdle);
    if (host->waylandFrame) wl_callback_destroy(host->waylandFrame);
    host->waylandIdle = 0;
    host->waylandFrame = NULL;
#endif
    if (host->surfaceAttached) {
        host->surfaceAttached = FALSE;
        host->surface->onDetach(host->surface->userData);
    }
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
    /* Vulkan releases the swapchain before removing its role and surface. */
    if (host->waylandRole) wl_subsurface_destroy(host->waylandRole);
    if (host->waylandSurface) wl_surface_destroy(host->waylandSurface);
    host->waylandRole = NULL;
    host->waylandSurface = NULL;
#endif
}

#ifdef MOCIDA_GTK_SURFACE
static void surface_unrealize(GtkWidget *widget, gpointer data) {
    (void)widget;
    detach_surface(data);
}

#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
static gboolean update_wayland_position(NativeGtk *host, GtkWidget *viewport, int scale) {
    if (!host->waylandRole) return TRUE;
    int x, y;
    if (gtk_widget_translate_coordinates(viewport, host->window, 0, 0, &x, &y) &&
        (x != host->waylandX || y != host->waylandY)) {
        wl_subsurface_set_position(host->waylandRole, x, y);
        host->waylandX = x;
        host->waylandY = y;
    }
    if (scale != host->waylandScale) {
        if (wl_surface_get_version(host->waylandSurface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
            wl_surface_set_buffer_scale(host->waylandSurface, scale);
        else if (scale != 1)
            return FALSE;
        host->waylandScale = scale;
    }
    return TRUE;
}
#endif

static int present_surface(NativeGtk *host) {
    if (!host->surfaceAttached) return TRUE;
    GtkWidget *widget = host->slots[host->surface->index].widget;
    uint32_t scale = (uint32_t)gtk_widget_get_scale_factor(widget);
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
    if (!update_wayland_position(host, widget, (int)scale)) return FALSE;
#endif
    uint32_t width = (uint32_t)gtk_widget_get_allocated_width(widget) * scale;
    uint32_t height = (uint32_t)gtk_widget_get_allocated_height(widget) * scale;
    return host->surface->onSize(host->surface->userData, width, height);
}

#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
static void queue_wayland_draw(NativeGtk *host);

static void wayland_frame_done(void *data, struct wl_callback *frame, uint32_t time) {
    (void)time;
    NativeGtk *host = data;
    wl_callback_destroy(frame);
    host->waylandFrame = NULL;
    if (host->waylandDirty) queue_wayland_draw(host);
}

static gboolean submit_wayland_frame(gpointer data) {
    static const struct wl_callback_listener listener = {wayland_frame_done};
    NativeGtk *host = data;
    host->waylandIdle = 0;
    GtkWidget *widget = host->slots[host->surface->index].widget;
    if (!host->surfaceAttached || host->closing || !gtk_widget_get_mapped(widget)) return G_SOURCE_REMOVE;
    host->waylandDirty = FALSE;
    /* Wait for the compositor to acknowledge this child before another FIFO
     * present. A GDK draw may still be preparing the parent's first commit. */
    host->waylandFrame = wl_surface_frame(host->waylandSurface);
    if (!host->waylandFrame) {
        host->surfaceFailed = TRUE;
        request_close(host);
        return G_SOURCE_REMOVE;
    }
    wl_callback_add_listener(host->waylandFrame, &listener, host);
    const int result = present_surface(host);
    if (result != UI_NATIVE_SURFACE_PRESENTED) {
        wl_callback_destroy(host->waylandFrame);
        host->waylandFrame = NULL;
    }
    if (!result) {
        host->surfaceFailed = TRUE;
        request_close(host);
    }
    return G_SOURCE_REMOVE;
}

static void queue_wayland_draw(NativeGtk *host) {
    if (host->closing || !host->surfaceAttached) return;
    host->waylandDirty = TRUE;
    if (!host->waylandIdle && !host->waylandFrame)
        host->waylandIdle = g_idle_add(submit_wayland_frame, host);
}
#endif

static void map_surface(GtkWidget *widget, gpointer data) {
    NativeGtk *host = data;
    if (!host->surfaceAttached || host->closing) return;
    /* The first submission can happen while the child is not mapped.
     * X11 needn't retain those pixels when the window is first mapped. */
    if (!host->surface->onSize(host->surface->userData, 0, 0)) {
        host->surfaceFailed = TRUE;
        request_close(host);
        return;
    }
    gtk_widget_queue_draw(widget);
}

static gboolean draw_surface(GtkWidget *widget, cairo_t *cr, gpointer data) {
    (void)widget;
    (void)cr;
    NativeGtk *host = data;
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
    if (host->waylandRole && !host->closing) {
        if (update_wayland_position(host, widget, gtk_widget_get_scale_factor(widget))) {
            queue_wayland_draw(host);
        } else {
            host->surfaceFailed = TRUE;
            request_close(host);
        }
        return TRUE;
    }
#endif
    if (!host->closing && !present_surface(host)) {
        host->surfaceFailed = TRUE;
        request_close(host);
    }
    return TRUE; /* Vulkan, not Cairo, owns this child's pixels. */
}

#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
static void wayland_global(void *data, struct wl_registry *registry, uint32_t name,
                           const char *interface, uint32_t version) {
    struct wl_subcompositor **subcompositor = data;
    if (!*subcompositor && version >= 1 && !strcmp(interface, "wl_subcompositor"))
        *subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
}

static void wayland_global_gone(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static struct wl_subcompositor *get_subcompositor(struct wl_display *display) {
    /* Dispatch only this short-lived queue while GDK owns its own objects.
     * Never perform a round trip on GDK's event queue. */
    static const struct wl_registry_listener listener = {wayland_global, wayland_global_gone};
    struct wl_subcompositor *subcompositor = NULL;
    struct wl_event_queue *queue = wl_display_create_queue(display);
    if (!queue) return NULL;
    struct wl_display *wrapped = wl_proxy_create_wrapper(display);
    if (wrapped) {
        wl_proxy_set_queue((struct wl_proxy *)wrapped, queue);
        struct wl_registry *registry = wl_display_get_registry(wrapped);
        wl_proxy_wrapper_destroy(wrapped);
        if (registry) {
            wl_registry_add_listener(registry, &listener, &subcompositor);
            if (wl_display_roundtrip_queue(display, queue) < 0 && subcompositor) {
                wl_subcompositor_destroy(subcompositor);
                subcompositor = NULL;
            }
            wl_registry_destroy(registry);
        }
    }
    /* A wl_subcompositor carries no events; move it to the default queue
     * before removing the registry discovery queue. */
    if (subcompositor) wl_proxy_set_queue((struct wl_proxy *)subcompositor, NULL);
    wl_event_queue_destroy(queue);
    return subcompositor;
}

static gboolean attach_wayland_surface(NativeGtk *host, GdkDisplay *gdkDisplay) {
    GdkWindow *gdkWindow = gtk_widget_get_window(host->window);
    struct wl_surface *parent = gdk_wayland_window_get_wl_surface(gdkWindow);
    struct wl_compositor *compositor = gdk_wayland_display_get_wl_compositor(gdkDisplay);
    struct wl_display *display = gdk_wayland_display_get_wl_display(gdkDisplay);
    if (!parent || !compositor || !display) return FALSE;
    struct wl_subcompositor *subcompositor = get_subcompositor(display);
    if (!subcompositor) return FALSE;
    host->waylandSurface = wl_compositor_create_surface(compositor);
    if (host->waylandSurface)
        host->waylandRole = wl_subcompositor_get_subsurface(subcompositor, host->waylandSurface, parent);
    wl_subcompositor_destroy(subcompositor);
    if (!host->waylandRole) return FALSE;
    /* GDK continues to own parent commits; only GPU-owned child buffers are
     * committed independently. Keep native GTK input on the parent. */
    wl_subsurface_set_desync(host->waylandRole);
    struct wl_region *input = wl_compositor_create_region(compositor);
    if (!input) return FALSE;
    wl_surface_set_input_region(host->waylandSurface, input);
    wl_region_destroy(input);
    UINative3DWaylandWindow handle = {display, host->waylandSurface};
    return host->surface->onAttach(host->surface->userData, UI_NATIVE_SURFACE_WAYLAND, &handle) != 0;
}
#endif

static gboolean attach_surface(NativeGtk *host, GtkWidget *overlay) {
    GtkWidget *widget = host->slots[host->surface->index].widget;
    GtkAllocation allocation = {0, 0, host->view->width, host->view->height};
    gtk_widget_realize(host->window);
    gtk_widget_size_allocate(overlay, &allocation);
    gtk_widget_realize(widget);
    GdkDisplay *display = gtk_widget_get_display(widget);
#ifdef MOCIDA_NATIVE_SURFACE_X11
    if (GDK_IS_X11_DISPLAY(display)) {
        GdkWindow *window = gtk_widget_get_window(widget);
        if (!window || !gdk_window_ensure_native(window)) return FALSE;
        UINative3DXlibWindow handle = {
            GDK_WINDOW_XDISPLAY(window), (uintptr_t)GDK_WINDOW_XID(window)
        };
        host->surfaceAttached =
            host->surface->onAttach(host->surface->userData, UI_NATIVE_SURFACE_XLIB, &handle) != 0;
        return host->surfaceAttached && present_surface(host);
    }
#endif
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
    if (GDK_IS_WAYLAND_DISPLAY(display)) {
        host->surfaceAttached = attach_wayland_surface(host, display);
        if (!host->surfaceAttached ||
            !update_wayland_position(host, widget, gtk_widget_get_scale_factor(widget)))
            return FALSE;
        /* An unmapped hidden probe can prove WSI with one submission. A real
         * app waits for the buffer of its GTK parent to become visible first. */
        return !(host->view->flags & UI_NATIVE_PROBE) || present_surface(host);
    }
#endif
    return FALSE;
}
#endif

static gboolean closeHides;
static NativeGtk *runningHost;

void UINative_CloseHides(int32_t on) { closeHides = on != 0; }

void UINative_Quit(void) {
    if (runningHost) request_close(runningHost);
}

static gboolean window_delete(GtkWidget *window, GdkEvent *event, gpointer data) {
    (void)event;
    if (closeHides) {
        gtk_widget_hide(window);
        return TRUE;
    }
    request_close(data);
    return TRUE; /* Dispose the GPU surface before destroying the GTK tree. */
}

static void window_destroyed(GtkWidget *window, gpointer data) {
    if (runningWindow == window) runningWindow = NULL;
    NativeGtk *host = data;
    if (runningHost == host) runningHost = NULL;
    host->window = NULL;
    request_close(host);
}

static void dispatch(NativeGtk *host, int index, int value, const char *text) {
    if (host->view->onEvent && host->view->onEvent(host->view->userData, index, value, text))
        request_close(host);
    else if (!host->closing) {
        /* The program hears of what the person did now, not at the next look. */
        if (host->view->onPoll && value != 10) UINative_RequestPoll();
        sync_controls(host);
        if (host->failed) {
            request_close(host);
            return;
        }
#ifdef MOCIDA_GTK_SURFACE
        if (host->surfaceAttached) {
            if (host->view->flags & UI_NATIVE_PROBE) {
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
                /* The compositor may not release frames for this unmapped parent. */
                if (host->waylandRole) return;
#endif
                if (!present_surface(host)) {
                    host->surfaceFailed = TRUE;
                    request_close(host);
                }
            } else {
                /* Coalesce input while GTK is scheduling a single paint. */
                gtk_widget_queue_draw(host->slots[host->surface->index].widget);
            }
        }
#endif
    }
}

static void selected_segment(GtkToggleButton *button, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (host->syncing || host->closing || !accepts_input(host, slot->index) ||
        !gtk_toggle_button_get_active(button)) return;
    UINativeControl *control = &host->view->controls[slot->index];
    for (int i = 0; i < host->tree[slot->index].itemCount; ++i) {
        if (slot->segments[i] != button) continue;
        if (control->value != i) {
            control->value = i;
            dispatch(host, slot->index, i, NULL);
        }
        return;
    }
}

static void selected_tab(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data) {
    (void)notebook;
    (void)page;
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (host->syncing || host->closing || !accepts_input(host, slot->index)) return;
    UINativeControl *c = &host->view->controls[slot->index];
    if (index >= (guint)host->tree[slot->index].itemCount || c->value == (int32_t)index) return;
    c->value = (int32_t)index;
    dispatch(host, slot->index, c->value, NULL);
}

static void activated(GtkWidget *widget, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (host->syncing || host->closing || !accepts_input(host, slot->index)) return;
    UINativeControl *c = &host->view->controls[slot->index];
    int value = 0;
    const char *text = NULL;
    if (c->kind == UI_NATIVE_TOGGLE)
        value = c->value = gtk_switch_get_active(GTK_SWITCH(widget));
    else if (c->kind == UI_NATIVE_RADIO) {
        if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) ||
            !mocida_native_select_radio(host->view, slot->index)) return;
        value = 1;
    } else if (c->kind == UI_NATIVE_CHECKBOX)
        value = c->value = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget));
    else if (c->kind == UI_NATIVE_SLIDER)
        value = c->value = (int32_t)gtk_range_get_value(GTK_RANGE(widget));
    else if (c->kind == UI_NATIVE_INPUT) text = gtk_entry_get_text(GTK_ENTRY(widget));
    else value = 1;

    dispatch(host, slot->index, value, text);
}

static gboolean activate_link(GtkLinkButton *button, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (host->syncing || host->closing || !accepts_input(host, slot->index)) return TRUE;
    const UINativeControl *c = &host->view->controls[slot->index];
    if (c->assetPath && !(host->view->flags & (UI_NATIVE_PROBE | UI_NATIVE_HIDDEN)))
        g_app_info_launch_default_for_uri(gtk_link_button_get_uri(button), NULL, NULL);
    activated(GTK_WIDGET(button), data);
    return TRUE; /* never let GTK launch the placeholder URI or open the link twice */
}

static void submit_input(GtkWidget *widget, gpointer data) {
    (void)widget;
    GtkSlot *slot = data;
    dispatch(slot->host, slot->index, 1, NULL);
}

static gboolean save_text_area(GtkWidget *widget, GdkEventKey *event, gpointer data) {
    if ((event->state & gtk_accelerator_get_default_mod_mask()) != GDK_CONTROL_MASK ||
        gdk_keyval_to_lower(event->keyval) != GDK_KEY_s) return FALSE;
    submit_input(widget, data);
    return TRUE;
}

static void text_area_edited(GtkTextBuffer *buffer, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (host->syncing || host->closing || !accepts_input(host, slot->index)) return;
    char *text = buffer_text(buffer);
    /* Normalize line endings for a string pasted from a different OS. */
    char *out = text;
    for (const char *in = text; *in; ++in) {
        if (*in == '\r') {
            if (in[1] != '\n') *out++ = '\n';
        } else {
            *out++ = *in;
        }
    }
    *out = 0;
    dispatch(host, slot->index, 0, text);
    g_free(text);
}

static void gesture_event(void *context, int kind, const char *text) {
    GtkSlot *slot = context;
    NativeGtk *host = slot->host;
    if (!host->syncing && !host->closing && accepts_input(host, slot->index))
        dispatch(host, slot->index, kind, text);
}

static void stop_gesture_timer(GtkSlot *slot) {
    if (slot->gestureTimer) g_source_remove(slot->gestureTimer);
    slot->gestureTimer = 0;
}

static gboolean gesture_timeout(gpointer data) {
    GtkSlot *slot = data;
    slot->gestureTimer = 0;
    mocida_gesture_hold(slot->gesture, (uint64_t)(g_get_monotonic_time() / 1000), gesture_event, slot);
    return G_SOURCE_REMOVE;
}

static void gesture_cursor(GtkWidget *widget, gpointer data) {
    (void)data;
    GdkWindow *w = gtk_widget_get_window(widget);
    if (!w) return;
    GdkCursor *cursor = gdk_cursor_new_from_name(gdk_window_get_display(w), "pointer");
    if (cursor) {
        gdk_window_set_cursor(w, cursor);
        g_object_unref(cursor);
    }
}

static gboolean gesture_pointer(GtkWidget *widget, GdkEvent *event, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    MocidaGesture *gesture = slot->gesture;
    if (host->syncing || host->closing || !accepts_input(host, slot->index)) return FALSE;
    if (event->type == GDK_GRAB_BROKEN) {
        stop_gesture_timer(slot);
        mocida_gesture_cancel(gesture);
        if (gtk_widget_has_grab(widget)) gtk_grab_remove(widget);
        return FALSE;
    }
    if (event->type == GDK_2BUTTON_PRESS || event->type == GDK_3BUTTON_PRESS) return TRUE;
    if (event->type != GDK_BUTTON_PRESS && event->type != GDK_BUTTON_RELEASE &&
        event->type != GDK_MOTION_NOTIFY && event->type != GDK_ENTER_NOTIFY &&
        event->type != GDK_LEAVE_NOTIFY) return FALSE;
    double localX, localY;
    if (!gdk_event_get_coords(event, &localX, &localY)) return FALSE;
    const UINativeControl *c = &host->view->controls[slot->index];
    const int x = c->x + (int)localX, y = c->y + (int)localY;
    const int inside = localX >= 0 && localY >= 0 && localX < c->width && localY < c->height;
    const uint64_t now = (uint64_t)(g_get_monotonic_time() / 1000);
    switch (event->type) {
    case GDK_BUTTON_PRESS:
        if (event->button.button != 1 || !inside) return FALSE;
        gtk_grab_add(widget);
        mocida_gesture_down(gesture, x, y, now);
        stop_gesture_timer(slot);
        if (mocida_gesture_has(gesture, UI_NATIVE_LONG_PRESS))
            slot->gestureTimer = g_timeout_add((guint)gesture->longMs, gesture_timeout, slot);
        break;
    case GDK_BUTTON_RELEASE:
        if (event->button.button != 1) return FALSE;
        stop_gesture_timer(slot);
        mocida_gesture_up(gesture, x, y, inside, now, gesture_event, slot);
        if (gtk_widget_has_grab(widget)) gtk_grab_remove(widget);
        break;
    case GDK_ENTER_NOTIFY:
    case GDK_LEAVE_NOTIFY:
        mocida_gesture_sample(gesture, x, y, now);
        mocida_gesture_enter(gesture, event->type == GDK_ENTER_NOTIFY, gesture_event, slot);
        break;
    case GDK_MOTION_NOTIFY:
        mocida_gesture_move(gesture, x, y, inside, now, gesture_event, slot);
        break;
    default:
        return FALSE;
    }
    return TRUE;
}

static void activated_switch(GObject *widget, GParamSpec *property, gpointer data) {
    (void)property;
    activated(GTK_WIDGET(widget), data);
}

static gboolean poll_watcher(gpointer data) {
    NativeGtk *host = data;
    if (!host->closing) {
        int result = host->view->onPoll(host->view->userData);
        if (result == UI_NATIVE_SIGNAL_REDRAW || result == UI_NATIVE_CANVAS_REDRAW) sync_controls(host);
        else if (result) request_close(host);
    }
    return G_SOURCE_CONTINUE; /* unregistered synchronously after the loop */
}

/* The view whose loop is running, touched on the UI thread only. */
static NativeGtk *pollingHost;
static gint pollQueued;

static gboolean poll_requested(gpointer data) {
    (void)data;
    g_atomic_int_set(&pollQueued, 0);
    if (pollingHost) poll_watcher(pollingHost);
    return G_SOURCE_REMOVE;
}

void UINative_RequestPoll(void) {
    if (g_atomic_int_compare_and_exchange(&pollQueued, 0, 1)) g_idle_add(poll_requested, NULL);
}

uintptr_t UINative_WindowHandle(void) {
#ifdef GDK_WINDOWING_X11
    GdkWindow *gdk = runningWindow ? gtk_widget_get_window(runningWindow) : NULL;
    if (gdk && GDK_IS_X11_WINDOW(gdk)) return (uintptr_t)gdk_x11_window_get_xid(gdk);
#endif
    return 0;
}

int UINative_WindowContentRect(UINativeRect *rect) {
    GtkWidget *child = runningWindow ? gtk_bin_get_child(GTK_BIN(runningWindow)) : NULL;
    int x = 0, y = 0;
    if (!rect || !child || !gtk_widget_translate_coordinates(child, runningWindow, 0, 0, &x, &y)) return 0;
    const int scale = MAX(1, gtk_widget_get_scale_factor(runningWindow));
    *rect = (UINativeRect){x * scale, y * scale, gtk_widget_get_allocated_width(child) * scale,
                           gtk_widget_get_allocated_height(child) * scale};
    return rect->width > 0 && rect->height > 0;
}

static void dropped_files(GtkWidget *widget, GdkDragContext *drag, gint x, gint y,
                          GtkSelectionData *selection, guint target, guint time, gpointer data) {
    (void)widget;
    (void)x;
    (void)y;
    (void)target;
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    gboolean accepted = FALSE;
    const gint bytes = gtk_selection_data_get_length(selection);
    if (!host->syncing && !host->closing && accepts_input(host, slot->index) &&
        bytes > 0 && bytes <= 1024 * 1024) {
        gchar **uris = gtk_selection_data_get_uris(selection);
        for (int i = 0; uris && i < MOCIDA_FILE_DROP_LIMIT && uris[i] && !host->closing &&
                        accepts_input(host, slot->index); ++i) {
            gchar *path = mocida_gtk_drop_path(uris[i]);
            if (path) {
                accepted = TRUE;
                dispatch(host, slot->index, 1, path);
                g_free(path);
            }
        }
        g_strfreev(uris);
    }
    gtk_drag_finish(drag, accepted, FALSE, time); /* never move or delete a source file */
}
#ifdef MOCIDA_NATIVE_WEBVIEW_GTK
static void webview_ready(void *data, int value, const char *text) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (!(host->view->flags & UI_NATIVE_PROBE) && !host->syncing && !host->closing)
        dispatch(host, slot->index, value, text);
}
#endif

static gboolean keep_modal(GtkWidget *widget, GdkEvent *event, gpointer data) {
    (void)widget;
    (void)event;
    (void)data;
    return TRUE; /* only an authored action closes this modal */
}

static gboolean draw_rectangle(GtkWidget *widget, cairo_t *cr, gpointer data) {
    GtkSlot *slot = data;
    const UINativeControl *c = &slot->host->view->controls[slot->index];
    const double w = gtk_widget_get_allocated_width(widget);
    const double h = gtk_widget_get_allocated_height(widget);
    if (c->imageFit) {
        int tw, th;
        uint32_t *data32 = mocida_native_shape_pixels(c, gtk_widget_get_scale_factor(widget), &tw, &th);
        if (!data32) return FALSE;
        cairo_surface_t *image = cairo_image_surface_create_for_data((unsigned char *)data32,
            CAIRO_FORMAT_ARGB32, tw, th, 4 * tw);
        cairo_save(cr);
        cairo_scale(cr, w / tw, h / th);
        cairo_set_source_surface(cr, image, 0, 0);
        cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(image);
        free(data32);
        return TRUE;
    }
    const double r = MIN(c->minimum, MIN(w, h) * 0.5);
    if (r == 0) cairo_rectangle(cr, 0, 0, w, h);
    else {
        cairo_new_sub_path(cr);
        cairo_arc(cr, w - r, r, r, -G_PI_2, 0);
        cairo_arc(cr, w - r, h - r, r, 0, G_PI_2);
        cairo_arc(cr, r, h - r, r, G_PI_2, G_PI);
        cairo_arc(cr, r, r, r, G_PI, 3 * G_PI_2);
        cairo_close_path(cr);
    }
    cairo_set_source_rgb(cr, ((c->textColor >> 16) & 255) / 255.0,
                         ((c->textColor >> 8) & 255) / 255.0, (c->textColor & 255) / 255.0);
    cairo_fill(cr);
    return FALSE;
}

static void mouse_notify(GtkSlot *slot, unsigned events, double x, double y) {
    NativeGtk *host = slot->host;
    const UINativeControl *c = &host->view->controls[slot->index];
    events &= mocida_mouse_mask(c);
    if (!events) return;
    const int coordinates = c->value == UI_NATIVE_MOUSE_COORDINATES;
    int left = 0, top = 0;
    if (coordinates)
        gtk_widget_translate_coordinates(slot->widget, host->fixed, 0, 0, &left, &top);
    char data[MOCIDA_MOUSE_PAYLOAD_BYTES];
    const char *payload = mocida_mouse_payload(coordinates, (float)(x + left), (float)(y + top), data);
    for (int e = UI_NATIVE_MOUSE_CLICK; e <= UI_NATIVE_MOUSE_DRAG_END; ++e)
        if ((events & (1u << e)) && !host->closing && !host->syncing &&
            accepts_input(host, slot->index)) dispatch(host, slot->index, e, payload);
}

static gboolean mouse_area_press(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    (void)widget;
    GtkSlot *slot = data;
    if (event->button != 1) return FALSE;
    if (event->type == GDK_BUTTON_PRESS && accepts_input(slot->host, slot->index))
        mouse_notify(slot, mocida_mouse_press(&slot->pointer, (float)event->x, (float)event->y), event->x, event->y);
    return TRUE;
}

static gboolean mouse_area_cancel(GtkWidget *widget, GdkEventGrabBroken *event, gpointer data) {
    (void)widget;
    (void)event;
    GtkSlot *slot = data;
    mouse_notify(slot, mocida_mouse_release(&slot->pointer, 0), 0, 0);
    return FALSE;
}

static int mouse_inside(GtkWidget *widget, double x, double y) {
    return x >= 0 && y >= 0 && x < gtk_widget_get_allocated_width(widget) &&
           y < gtk_widget_get_allocated_height(widget);
}

static gboolean mouse_area_release(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    GtkSlot *slot = data;
    if (event->button != 1) return FALSE;
    mouse_notify(slot, mocida_mouse_release(&slot->pointer, mouse_inside(widget, event->x, event->y)), event->x, event->y);
    return TRUE;
}

static gboolean mouse_area_motion(GtkWidget *widget, GdkEventMotion *event, gpointer data) {
    GtkSlot *slot = data;
    const unsigned mask = mocida_mouse_mask(&slot->host->view->controls[slot->index]);
    mouse_notify(slot, mocida_mouse_motion(&slot->pointer, (float)event->x, (float)event->y,
                                           mouse_inside(widget, event->x, event->y), mask), event->x, event->y);
    return TRUE;
}

static gboolean mouse_area_crossing(GtkWidget *widget, GdkEventCrossing *event, gpointer data) {
    (void)widget;
    GtkSlot *slot = data;
    if (event->detail != GDK_NOTIFY_INFERIOR)
        mouse_notify(slot, mocida_mouse_hover(&slot->pointer, event->type == GDK_ENTER_NOTIFY), event->x, event->y);
    return FALSE;
}

static gboolean next_frame(gpointer data) {
    NativeGtk *host = data;
    host->frameTimer = 0;
    /* The frame it paints asks for the one after it. */
    if (!host->closing && !host->failed && gtk_widget_get_mapped(host->window)) dispatch(host, 0, 10, NULL);
    return G_SOURCE_REMOVE;
}

/* Request just one update before the next paint. draw_canvas renews the
 * request only if the view still has motion, including after remapping. */
static gboolean motion_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
    (void)clock;
    NativeGtk *host = data;
    host->frameTick = 0;
    if (!host->closing && !host->failed && gtk_widget_get_mapped(widget))
        dispatch(host, 0, 10, NULL);
    return G_SOURCE_REMOVE;
}

static gboolean draw_canvas(GtkWidget *widget, cairo_t *cr, gpointer data) {
    GtkSlot *slot = data;
    NativeGtk *host = slot->host;
    if (mocida_capture_see_through()) {
        cairo_save(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0, 0, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    if (!host->failed && !mocida_canvas_cairo(cr, gtk_widget_get_allocated_width(widget),
            gtk_widget_get_allocated_height(widget), host->view, &host->canvases[slot->index])) {
        host->failed = TRUE;
        request_close(host);
    }
    const UINativeControl *c = &host->view->controls[slot->index];
    /* 1 animates the whole frame; 2 only advances moving pictures, at their slower pace. */
    if (slot->index == 0 && c->minimum == 1 && !host->closing) {
        if (c->value != 2 && host->frameTimer) {
            g_source_remove(host->frameTimer);
            host->frameTimer = 0;
        }
        if (c->value != 1 && host->frameTick) {
            gtk_widget_remove_tick_callback(host->window, host->frameTick);
            host->frameTick = 0;
        }
        if (c->value == 1 && !host->frameTick)
            host->frameTick = gtk_widget_add_tick_callback(host->window, motion_tick, host, NULL);
        if (c->value == 2 && !host->frameTimer)
            host->frameTimer = g_timeout_add(40, next_frame, host);
    }
    return FALSE;
}

#ifdef MOCIDA_NATIVE_GTK_VIDEO
static void video_failed(void *data) {
    NativeGtk *host = data;
    host->failed = TRUE;
    host->closing = TRUE;
    g_main_loop_quit(host->loop);
}
#endif

static gboolean add_control(NativeGtk *host, int index) {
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
        gtk_label_set_xalign(GTK_LABEL(slot->widget), c->value & UI_NATIVE_TEXT_CENTER ? .5f :
                             c->value & UI_NATIVE_TEXT_RIGHT ? 1.f : 0.f);
        gtk_label_set_justify(GTK_LABEL(slot->widget), c->value & UI_NATIVE_TEXT_CENTER ? GTK_JUSTIFY_CENTER :
                              c->value & UI_NATIVE_TEXT_RIGHT ? GTK_JUSTIFY_RIGHT : GTK_JUSTIFY_LEFT);
        gtk_label_set_line_wrap(GTK_LABEL(slot->widget), !!(c->value & UI_NATIVE_TEXT_WORD_WRAP));
        gtk_label_set_ellipsize(GTK_LABEL(slot->widget), PANGO_ELLIPSIZE_END);
        break;
    case UI_NATIVE_LINK:
        slot->widget = gtk_link_button_new_with_label(c->assetPath ? c->assetPath : "about:blank", c->text);
        g_signal_connect(slot->widget, "activate-link", G_CALLBACK(activate_link), slot);
        break;
    case UI_NATIVE_BUTTON:
        slot->widget = gtk_button_new_with_label("");
        signal = "clicked";
        break;
    case UI_NATIVE_TOGGLE:
        slot->widget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, UI_APPEARANCE_GAP);
        slot->caption = gtk_label_new(NULL);
        gtk_label_set_xalign(GTK_LABEL(slot->caption), 0);
        gtk_label_set_ellipsize(GTK_LABEL(slot->caption), PANGO_ELLIPSIZE_END);
        slot->switchControl = gtk_switch_new();
        gtk_widget_set_valign(slot->caption, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(slot->switchControl, GTK_ALIGN_CENTER);
        gtk_label_set_mnemonic_widget(GTK_LABEL(slot->caption), slot->switchControl);
        gtk_box_pack_start(GTK_BOX(slot->widget), slot->caption, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(slot->widget), slot->switchControl, FALSE, FALSE, 0);
        apply_skin(host, slot->switchControl);
        if (host->skin) gtk_widget_set_size_request(slot->switchControl,
            UI_APPEARANCE_SWITCH_WIDTH, UI_APPEARANCE_SWITCH_HEIGHT);
        g_signal_connect(slot->switchControl, "notify::active", G_CALLBACK(activated_switch), slot);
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
        if (c->value) gtk_entry_set_visibility(GTK_ENTRY(slot->widget), FALSE);
        if (c->assetPath) gtk_entry_set_placeholder_text(GTK_ENTRY(slot->widget), c->assetPath);
        if (c->maximum) g_signal_connect(slot->widget, "activate", G_CALLBACK(submit_input), slot);
        gtk_entry_set_width_chars(GTK_ENTRY(slot->widget), 1);
        signal = "changed";
        break;
    case UI_NATIVE_FILE_DROP: {
        slot->widget = gtk_event_box_new();
        GtkWidget *frame = gtk_frame_new(NULL);
        gtk_frame_set_shadow_type(GTK_FRAME(frame), GTK_SHADOW_ETCHED_IN);
        slot->dropLabel = gtk_label_new(NULL);
        gtk_label_set_ellipsize(GTK_LABEL(slot->dropLabel), PANGO_ELLIPSIZE_END);
        gtk_container_add(GTK_CONTAINER(frame), slot->dropLabel);
        gtk_container_add(GTK_CONTAINER(slot->widget), frame);
        gtk_drag_dest_set(slot->widget, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
        gtk_drag_dest_add_uri_targets(slot->widget);
        g_signal_connect(slot->widget, "drag-data-received", G_CALLBACK(dropped_files), slot);
        break;
    }
#ifdef MOCIDA_NATIVE_WEBVIEW_GTK
    case UI_NATIVE_WEBVIEW:
        slot->widget = mocida_gtk_webview_create(c->text, webview_ready, slot);
        break;
#endif
    case UI_NATIVE_GESTURE:
        slot->widget = gtk_drawing_area_new();
        slot->gesture = g_new0(MocidaGesture, 1);
        mocida_gesture_init(slot->gesture, c);
        gtk_widget_add_events(slot->widget, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
            GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
        g_signal_connect(slot->widget, "realize", G_CALLBACK(gesture_cursor), NULL);
        g_signal_connect(slot->widget, "event", G_CALLBACK(gesture_pointer), slot);
        break;
    case UI_NATIVE_DIALOG: {
        slot->widget = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        apply_skin(host, slot->widget);
        GtkWindow *dialog = GTK_WINDOW(slot->widget);
        host->dialogIndex = index;
        gtk_window_set_title(dialog, label_text(c));
        gtk_window_set_transient_for(dialog, GTK_WINDOW(host->window));
        gtk_window_set_modal(dialog, TRUE);
        gtk_window_set_deletable(dialog, FALSE);
        gtk_window_set_resizable(dialog, FALSE);
        gtk_window_set_skip_taskbar_hint(dialog, TRUE);
        gtk_window_set_position(dialog, GTK_WIN_POS_CENTER_ON_PARENT);
        g_signal_connect(dialog, "delete-event", G_CALLBACK(keep_modal), NULL);
        slot->document = gtk_fixed_new();
        if (host->fontMap) gtk_widget_set_font_map(slot->document, host->fontMap);
        gtk_widget_set_size_request(slot->document, c->width, c->height);
        gtk_container_add(GTK_CONTAINER(dialog), slot->document);
        return TRUE; /* separate owned top-level; not a child of the form's GtkFixed */
    }
    case UI_NATIVE_TEXTAREA: {
        slot->widget = gtk_scrolled_window_new(NULL, NULL);
        const gboolean wrap = c->value == UI_NATIVE_TEXTAREA_WRAP;
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(slot->widget),
            wrap ? GTK_POLICY_NEVER : GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(slot->widget), GTK_SHADOW_IN);
        slot->textArea = GTK_TEXT_VIEW(gtk_text_view_new());
        if (host->skin) {
            gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(slot->widget), GTK_SHADOW_NONE);
            apply_skin(host, GTK_WIDGET(slot->textArea));
            gtk_text_view_set_top_margin(slot->textArea, 6);
            gtk_text_view_set_bottom_margin(slot->textArea, 6);
        }
        if (c->maximum) g_signal_connect(slot->textArea, "key-press-event", G_CALLBACK(save_text_area), slot);
        gtk_text_view_set_wrap_mode(slot->textArea, wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
        gtk_text_view_set_accepts_tab(slot->textArea, FALSE);
        gtk_text_view_set_left_margin(slot->textArea, 6);
        gtk_text_view_set_right_margin(slot->textArea, 6);
        gtk_container_add(GTK_CONTAINER(slot->widget), GTK_WIDGET(slot->textArea));
        g_signal_connect(gtk_text_view_get_buffer(slot->textArea), "changed",
                         G_CALLBACK(text_area_edited), slot);
        break;
    }
    case UI_NATIVE_SCROLL: {
        slot->widget = gtk_scrolled_window_new(NULL, NULL);
        GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(slot->widget);
        const int axes = mocida_native_scroll_axes(c);
        gtk_scrolled_window_set_policy(scroll,
            axes & UI_NATIVE_SCROLL_HORIZONTAL ? GTK_POLICY_AUTOMATIC : GTK_POLICY_EXTERNAL,
            axes & UI_NATIVE_SCROLL_VERTICAL ? GTK_POLICY_AUTOMATIC : GTK_POLICY_EXTERNAL);
        gtk_scrolled_window_set_overlay_scrolling(scroll, TRUE);
        gtk_scrolled_window_set_propagate_natural_width(scroll, FALSE);
        gtk_scrolled_window_set_propagate_natural_height(scroll, FALSE);
        slot->document = gtk_fixed_new();
        if (host->fontMap) gtk_widget_set_font_map(slot->document, host->fontMap);
        gtk_container_add(GTK_CONTAINER(scroll), slot->document);
        if (axes & UI_NATIVE_SCROLL_VERTICAL)
            gtk_container_set_focus_vadjustment(GTK_CONTAINER(slot->document),
                                                gtk_scrolled_window_get_vadjustment(scroll));
        if (axes & UI_NATIVE_SCROLL_HORIZONTAL)
            gtk_container_set_focus_hadjustment(GTK_CONTAINER(slot->document),
                                                gtk_scrolled_window_get_hadjustment(scroll));
        break;
    }
    case UI_NATIVE_SEGMENTED_SYSTEM_GLASS:
    case UI_NATIVE_SEGMENTED: {
        slot->widget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_box_set_homogeneous(GTK_BOX(slot->widget), TRUE);
        atk_object_set_role(gtk_widget_get_accessible(slot->widget), ATK_ROLE_GROUPING);
        GtkRadioButton *first = NULL;
        slot->segments = g_new(GtkToggleButton *, host->tree[index].itemCount);
        for (int j = 0; j < host->tree[index].itemCount; ++j) {
            GtkWidget *radio = gtk_radio_button_new_with_label_from_widget(first, host->tree[index].items[j]);
            if (!first) first = GTK_RADIO_BUTTON(radio);
            /* Keep GTK's radio focus/arrow semantics, even when skin hides the mark. */
            GtkWidget *name = gtk_bin_get_child(GTK_BIN(radio));
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            if (host->skin) {
                gtk_style_context_add_class(gtk_widget_get_style_context(radio), "mocida-segment");
                gtk_widget_set_halign(name, GTK_ALIGN_CENTER);
                apply_skin(host, radio);
            }
            slot->segments[j] = GTK_TOGGLE_BUTTON(radio);
            gtk_box_pack_start(GTK_BOX(slot->widget), radio, TRUE, TRUE, 0);
            g_signal_connect(radio, "toggled", G_CALLBACK(selected_segment), slot);
        }
        break;
    }
    case UI_NATIVE_TABS:
    case UI_NATIVE_TABS_DYNAMIC: {
        slot->widget = gtk_notebook_new();
        GtkNotebook *tabs = GTK_NOTEBOOK(slot->widget);
        gtk_notebook_set_show_border(tabs, FALSE);
        /* Use the host's overflow arrows, keyboard paths, and accessible tabs. */
        gtk_notebook_set_scrollable(tabs, TRUE);
        sync_tab_items(tabs, &host->tree[index]);
        g_signal_connect_after(tabs, "switch-page", G_CALLBACK(selected_tab), slot);
        break;
    }
    case UI_NATIVE_POPUP: {
        slot->widget = gtk_event_box_new();
        apply_skin(host, slot->widget);
        gtk_style_context_add_class(gtk_widget_get_style_context(slot->widget), "mocida-panel");
        gtk_widget_set_no_show_all(slot->widget, TRUE);
        slot->document = gtk_fixed_new();
        gtk_container_add(GTK_CONTAINER(slot->widget), slot->document);
        GtkCssProvider *provider = gtk_css_provider_new();
        char css[80];
        g_snprintf(css, sizeof(css), "* { background-color: #%06x; }", c->textColor & 0xffffffu);
        gtk_css_provider_load_from_data(provider, css, -1, NULL);
        gtk_style_context_add_provider(gtk_widget_get_style_context(slot->widget),
            GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(provider);
        break;
    }
    case UI_NATIVE_SPINNER:
        slot->widget = gtk_spinner_new();
        gtk_spinner_start(GTK_SPINNER(slot->widget));
        break;
    case UI_NATIVE_PROGRESS:
        slot->widget = gtk_progress_bar_new();
        break;
    case UI_NATIVE_RADIO: {
        GtkRadioButton *peer = NULL;
        for (int i = 0; i < index; ++i) {
            if (mocida_native_same_radio(c, &host->view->controls[i])) {
                peer = GTK_RADIO_BUTTON(host->slots[i].widget);
                break;
            }
        }
        slot->widget = gtk_radio_button_new_with_label_from_widget(peer, "");
        if (c->maximum & UI_NATIVE_RADIO_LINK)
            gtk_style_context_add_class(gtk_widget_get_style_context(slot->widget), "mocida-link");
        gtk_widget_set_sensitive(slot->widget, !(c->maximum & UI_NATIVE_RADIO_DISABLED));
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(slot->widget), !(c->maximum & UI_NATIVE_RADIO_LINK));
        signal = "toggled";
        break;
    }
    case UI_NATIVE_CHECKBOX:
        slot->widget = gtk_check_button_new_with_label("");
        signal = "toggled";
        break;
#ifdef MOCIDA_GTK_SURFACE
    case UI_NATIVE_SURFACE:
        slot->widget = gtk_drawing_area_new();
        gtk_widget_set_has_window(slot->widget, TRUE);
        gtk_widget_set_app_paintable(slot->widget, TRUE);
        g_signal_connect(slot->widget, "draw", G_CALLBACK(draw_surface), host);
        g_signal_connect(slot->widget, "map", G_CALLBACK(map_surface), host);
        g_signal_connect(slot->widget, "unrealize", G_CALLBACK(surface_unrealize), host);
        break;
#endif
    case UI_NATIVE_CANVAS:
        slot->widget = gtk_drawing_area_new();
        gtk_widget_set_has_window(slot->widget, FALSE);
        g_signal_connect(slot->widget, "draw", G_CALLBACK(draw_canvas), slot);
        break;
    case UI_NATIVE_RECTANGLE:
        slot->widget = gtk_drawing_area_new();
        gtk_widget_set_has_window(slot->widget, FALSE);
        g_signal_connect(slot->widget, "draw", G_CALLBACK(draw_rectangle), slot);
        break;
    case UI_NATIVE_MOUSE_AREA:
        slot->widget = gtk_event_box_new();
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(slot->widget), FALSE);
        gtk_event_box_set_above_child(GTK_EVENT_BOX(slot->widget), TRUE);
        gtk_widget_add_events(slot->widget, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                              GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
        g_signal_connect(slot->widget, "button-press-event", G_CALLBACK(mouse_area_press), slot);
        g_signal_connect(slot->widget, "button-release-event", G_CALLBACK(mouse_area_release), slot);
        g_signal_connect(slot->widget, "grab-broken-event", G_CALLBACK(mouse_area_cancel), slot);
        g_signal_connect(slot->widget, "motion-notify-event", G_CALLBACK(mouse_area_motion), slot);
        g_signal_connect(slot->widget, "enter-notify-event", G_CALLBACK(mouse_area_crossing), slot);
        g_signal_connect(slot->widget, "leave-notify-event", G_CALLBACK(mouse_area_crossing), slot);
        break;
    case UI_NATIVE_MATERIAL_REGION:
        slot->widget = gtk_event_box_new();
        slot->region = g_new0(GtkRegion, 1);
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(slot->widget), FALSE);
        gtk_widget_set_can_focus(slot->widget, FALSE);
        gtk_widget_set_app_paintable(slot->widget, TRUE);
        g_signal_connect(slot->widget, "draw", G_CALLBACK(draw_region), slot);
        if (c->bold) {
            gtk_widget_add_events(slot->widget, GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK |
                GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
            g_signal_connect(slot->widget, "event", G_CALLBACK(region_event), slot);
        }
        break;
#ifdef MOCIDA_NATIVE_GTK_VIDEO
    case UI_NATIVE_VIDEO:
        slot->widget = mocida_gtk_video_new(c, video_failed, host);
        if (!slot->widget) return FALSE;
        break;
#endif
    case UI_NATIVE_IMAGE:
        slot->widget = gtk_drawing_area_new();
        slot->image = g_hash_table_lookup(host->images, c->assetPath);
        atk_object_set_role(gtk_widget_get_accessible(slot->widget), ATK_ROLE_IMAGE);
        g_signal_connect(slot->widget, "draw", G_CALLBACK(draw_image), slot);
        break;
    }
    gtk_fixed_put(GTK_FIXED(slot_parent(host, index)), slot->widget, c->x, c->y);
    if (c->kind == UI_NATIVE_BUTTON || c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_SLIDER ||
        c->kind == UI_NATIVE_CHECKBOX || c->kind == UI_NATIVE_PROGRESS || c->kind == UI_NATIVE_RADIO ||
        c->kind == UI_NATIVE_TABS || c->kind == UI_NATIVE_TABS_DYNAMIC)
        apply_skin(host, slot->widget);
    /* A composed view draws any field box itself, as on Windows: only the text is native. */
    if (c->kind == UI_NATIVE_INPUT && host->view->controls[0].kind == UI_NATIVE_CANVAS &&
        host->view->controls[0].minimum == 1) {
        GtkCssProvider *bare = gtk_css_provider_new();
        gtk_css_provider_load_from_data(bare,
            "entry, entry:focus { background: none; border: none; outline: none; box-shadow: none; }",
            -1, NULL);
        gtk_style_context_add_provider(gtk_widget_get_style_context(slot->widget),
            GTK_STYLE_PROVIDER(bare), GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
        g_object_unref(bare);
    }
    if (signal) g_signal_connect(slot->widget, signal, G_CALLBACK(activated), slot);
    return TRUE;
}

int mocida_native_check_assets(const UINativeView *view) {
    NativeGtk host = {0};
    host.view = view;
#ifdef MOCIDA_NATIVE_GTK_VIDEO
    for (int i = 0; i < view->count; ++i)
        if (view->controls[i].kind == UI_NATIVE_VIDEO && !mocida_gtk_video_check(&view->controls[i]))
            return 0;
#endif
    const int valid = prepare_images(&host, FALSE) && prepare_fonts(&host) && font_requests_fit(&host);
    release_assets(&host);
    return valid;
}

static gboolean wayland_display(GdkDisplay *display) {
    return display && strcmp(G_OBJECT_TYPE_NAME(display), "GdkWaylandDisplay") == 0;
}

/* Decoration size: outer frame minus the client area GTK sizes. */
static void window_decoration(GtkWindow *window, int *dw, int *dh) {
    *dw = *dh = 0;
    GdkWindow *gdk = gtk_widget_get_window(GTK_WIDGET(window));
    if (!gdk) return;
    GdkRectangle outer;
    gdk_window_get_frame_extents(gdk, &outer);
    int w = 0, h = 0;
    gtk_window_get_size(window, &w, &h);
    *dw = MAX(0, outer.width - w);
    *dh = MAX(0, outer.height - h);
}

static UINativeRect placedFrame;
static int placedKnown;

int UINative_WindowFrame(UINativeRect *frame) {
    if (!frame || !runningWindow) return 0;
    GtkWindow *window = GTK_WINDOW(runningWindow);
    GdkWindow *gdk = gtk_widget_get_window(runningWindow);
    if (gdk && gtk_widget_get_visible(runningWindow)) {
        GdkRectangle outer;
        gdk_window_get_frame_extents(gdk, &outer);
        /* Wayland often reports the origin as 0,0. The frame the app asked for
         * is the position the glass capture has to crop. */
        if (wayland_display(gtk_widget_get_display(runningWindow))) {
            UINativeRect live;
            if (mocida_wsl_session() && mocida_wsl_window_frame(&live)) {
                *frame = live;
                return 1;
            }
            /* Other Wayland compositors report the origin as 0,0. The frame the
             * app asked for is the position the glass capture has to crop. */
            if (placedKnown && outer.x == 0 && outer.y == 0 && (placedFrame.x || placedFrame.y)) {
                outer.x = placedFrame.x;
                outer.y = placedFrame.y;
            }
        }
        *frame = (UINativeRect){outer.x, outer.y, outer.width, outer.height};
    } else {
        int x = 0, y = 0, w = 0, h = 0;
        gtk_window_get_position(window, &x, &y);
        gtk_window_get_size(window, &w, &h);
        *frame = (UINativeRect){x, y, w, h};
    }
    return 1;
}

int UINative_WindowSetFrame(const UINativeRect *frame) {
    if (!frame || !runningWindow || frame->width < 1 || frame->height < 1) return 0;
    GtkWindow *window = GTK_WINDOW(runningWindow);
    int dw = 0, dh = 0;
    window_decoration(window, &dw, &dh);
    /* The view's minimum must not keep a compact overlay from shrinking. */
    gtk_widget_set_size_request(runningWindow, 1, 1);
    gtk_window_resize(window, MAX(1, frame->width - dw), MAX(1, frame->height - dh));
    placedFrame = *frame;
    placedKnown = 1;
    if (wayland_display(gtk_widget_get_display(runningWindow))) {
        /* WSLg owns the Windows window behind this surface, and that window can move.
         * The helper finds it by size, so the resize has to reach Windows first. */
        if (mocida_wsl_session()) {
            for (int attempt = 0; attempt < 25; attempt++) {
                while (gtk_events_pending()) gtk_main_iteration();
                if (mocida_wsl_window_move(frame)) return 1;
                g_usleep(10000);
            }
        }
        return 0;
    }
    gtk_window_move(window, frame->x, frame->y);
    return 1;
}

void UINative_WindowOptions(int32_t custom, int32_t width, int32_t height) {
    customTitlebar = custom != 0;
    maxWidth = width > 0 && width <= 32767 ? width : 0;
    maxHeight = height > 0 && height <= 32767 ? height : 0;
}

void UINative_WindowCommand(int32_t command) {
    if (!runningWindow) return;
    GtkWindow *window = GTK_WINDOW(runningWindow);
    if (command == UI_NATIVE_WINDOW_MINIMIZE) gtk_window_iconify(window);
    else if (command == UI_NATIVE_WINDOW_MAXIMIZE) {
        if (gtk_window_is_maximized(window)) gtk_window_unmaximize(window);
        else gtk_window_maximize(window);
    } else if (command == UI_NATIVE_WINDOW_CLOSE) gtk_window_close(window);
}

/* The app paints its own title bar: empty space in the top strip drags the
 * window, the edges resize it, and a double click toggles maximize. */
static gboolean custom_chrome_press(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    (void)data;
    if (!customTitlebar || event->button != 1 || mocida_capture_see_through()) return FALSE;
    GtkAllocation box;
    gtk_widget_get_allocation(widget, &box);
    const int edge = 6;
    const int x = (int)event->x, y = (int)event->y;
    GdkWindowEdge side = GDK_WINDOW_EDGE_SOUTH_EAST;
    int resize = 0;
    if (y < edge && x < edge) { side = GDK_WINDOW_EDGE_NORTH_WEST; resize = 1; }
    else if (y < edge && x >= box.width - edge) { side = GDK_WINDOW_EDGE_NORTH_EAST; resize = 1; }
    else if (y >= box.height - edge && x < edge) { side = GDK_WINDOW_EDGE_SOUTH_WEST; resize = 1; }
    else if (y >= box.height - edge && x >= box.width - edge) { side = GDK_WINDOW_EDGE_SOUTH_EAST; resize = 1; }
    else if (x < edge) { side = GDK_WINDOW_EDGE_WEST; resize = 1; }
    else if (x >= box.width - edge) { side = GDK_WINDOW_EDGE_EAST; resize = 1; }
    else if (y < edge) { side = GDK_WINDOW_EDGE_NORTH; resize = 1; }
    else if (y >= box.height - edge) { side = GDK_WINDOW_EDGE_SOUTH; resize = 1; }
    if (resize && !gtk_window_is_maximized(GTK_WINDOW(widget))) {
        gtk_window_begin_resize_drag(GTK_WINDOW(widget), side, event->button, (int)event->x_root, (int)event->y_root, event->time);
        return TRUE;
    }
    if (y >= 32) return FALSE;
    if (event->type == GDK_2BUTTON_PRESS) {
        UINative_WindowCommand(UI_NATIVE_WINDOW_MAXIMIZE);
        return TRUE;
    }
    gtk_window_begin_move_drag(GTK_WINDOW(widget), event->button, (int)event->x_root, (int)event->y_root, event->time);
    return TRUE;
}

int UINative_WindowSetStyle(uint32_t flags) {
    if (!runningWindow || (flags & ~UI_NATIVE_WINDOW_STYLE_MASK)) return 0;
    GtkWindow *window = GTK_WINDOW(runningWindow);
    gtk_window_set_keep_above(window, (flags & UI_NATIVE_WINDOW_TOPMOST) != 0);
    /* A custom title bar stays undecorated after the pill gives the frame back. */
    gtk_window_set_decorated(window, !customTitlebar && (flags & UI_NATIVE_WINDOW_UNDECORATED) == 0);
    const gboolean skip = (flags & UI_NATIVE_WINDOW_NO_TASKBAR) != 0;
    gtk_window_set_skip_taskbar_hint(window, skip);
    gtk_window_set_skip_pager_hint(window, skip);
    return 1;
}

#ifdef GDK_WINDOWING_X11
/* A window that shows again is a new one to some window managers: they look for a place for it
 * themselves, and leave it behind when its last use was long ago. */
static gboolean place_again(gpointer data) {
    (void)data;
    if (runningWindow && placedKnown && gtk_widget_get_mapped(runningWindow))
        gtk_window_move(GTK_WINDOW(runningWindow), placedFrame.x, placedFrame.y);
    return G_SOURCE_REMOVE;
}

static guint32 used_now(void) {
    GdkWindow *surface = gtk_widget_get_window(runningWindow);
    if (!surface || !GDK_IS_X11_WINDOW(surface)) return GDK_CURRENT_TIME;
    const guint32 now = gdk_x11_get_server_time(surface);
    gdk_x11_window_set_user_time(surface, now);
    return now;
}
#endif

int UINative_WindowShow(int32_t visible, int32_t activate) {
    if (!runningWindow) return 0;
    GtkWindow *window = GTK_WINDOW(runningWindow);
    if (!visible) {
        gtk_widget_hide(runningWindow);
        return 1;
    }
    gtk_window_set_focus_on_map(window, activate != 0);
    gtk_window_set_accept_focus(window, TRUE);
    const gboolean again = !gtk_widget_get_visible(runningWindow);
    if (!activate) gtk_widget_show(runningWindow);
#ifdef GDK_WINDOWING_X11
    else gtk_window_present_with_time(window, used_now());
    if (again && placedKnown && !wayland_display(gtk_widget_get_display(runningWindow))) {
        place_again(NULL);
        g_timeout_add(30, place_again, NULL);
    }
#else
    else gtk_window_present(window);
    (void)again;
#endif
    return 1;
}

int UINative_WindowVisible(void) {
    return runningWindow && gtk_widget_get_visible(runningWindow);
}

int UINative_WindowActive(void) {
    return runningWindow && gtk_window_is_active(GTK_WINDOW(runningWindow));
}

int UINative_CursorPosition(int32_t *x, int32_t *y) {
    GdkDisplay *display = gdk_display_get_default();
    if (!x || !y || !display) return 0;
    GdkSeat *seat = gdk_display_get_default_seat(display);
    GdkDevice *pointer = seat ? gdk_seat_get_pointer(seat) : NULL;
    if (!pointer) return 0;
    gint px = 0, py = 0;
    gdk_device_get_position(pointer, NULL, &px, &py);
    if (mocida_wayland_desktop() && !mocida_wsl_session() && mocida_portal_pointer(x, y)) return 1;
    /* Wayland does not give a client the global pointer. XWayland and the
     * WSLg host still know where it is, in the same coordinates as the monitors. */
    if (wayland_display(display) && px == 0 && py == 0) {
        if (mocida_wsl_session() && mocida_wsl_cursor(x, y)) return 1;
        if (mocida_x11_cursor(x, y)) return 1;
    }
    *x = px;
    *y = py;
    return 1;
}

int32_t UINative_MonitorCount(void) {
    GdkDisplay *display = gdk_display_get_default();
    return display ? gdk_display_get_n_monitors(display) : 0;
}

int UINative_Monitor(int32_t index, UINativeRect *work, UINativeRect *bounds, int32_t *primary) {
    GdkDisplay *display = gdk_display_get_default();
    GdkMonitor *monitor = display && index >= 0 ? gdk_display_get_monitor(display, index) : NULL;
    if (!monitor) return 0;
    GdkRectangle r;
    if (work) {
        gdk_monitor_get_workarea(monitor, &r);
        *work = (UINativeRect){r.x, r.y, r.width, r.height};
    }
    if (bounds) {
        gdk_monitor_get_geometry(monitor, &r);
        *bounds = (UINativeRect){r.x, r.y, r.width, r.height};
    }
    if (primary) *primary = gdk_monitor_is_primary(monitor);
    return 1;
}

int32_t UINative_MonitorAt(int32_t x, int32_t y) {
    GdkDisplay *display = gdk_display_get_default();
    GdkMonitor *target = display ? gdk_display_get_monitor_at_point(display, x, y) : NULL;
    if (!target) return -1;
    const int count = gdk_display_get_n_monitors(display);
    for (int i = 0; i < count; ++i)
        if (gdk_display_get_monitor(display, i) == target) return i;
    return -1;
}

uint32_t UINative_ContentScalePercent(void) {
    int scale = 1;
    if (runningWindow) {
        scale = gtk_widget_get_scale_factor(runningWindow);
    } else {
        GdkDisplay *display = gdk_display_get_default();
        GdkMonitor *monitor = display ? gdk_display_get_primary_monitor(display) : NULL;
        if (!monitor && display && gdk_display_get_n_monitors(display) > 0)
            monitor = gdk_display_get_monitor(display, 0);
        if (monitor) scale = gdk_monitor_get_scale_factor(monitor);
    }
    return 100u * (uint32_t)MAX(1, scale);
}

int mocida_native_platform_run(const UINativeView *view, const UINativeContainerInfo *tree,
                               const UINativeSurface *surface,
                               const UINativeCanvasBinding *canvases) {
#ifdef MOCIDA_NATIVE_SURFACE_X11
    /* See the native 3D Xlib handle contract. GDK itself also uses Xlib. */
    const int xlibReady = XInitThreads();
#endif
    if (!gtk_init_check(NULL, NULL) || !gdk_display_get_default()) return UI_NATIVE_UNAVAILABLE;
    if (surface) {
        gboolean supported = FALSE;
#ifdef MOCIDA_NATIVE_SURFACE_X11
        supported = xlibReady && GDK_IS_X11_DISPLAY(gdk_display_get_default());
#endif
#ifdef MOCIDA_NATIVE_SURFACE_WAYLAND
        supported |= GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default());
#endif
        if (!supported) return UI_NATIVE_UNAVAILABLE;
    }
    NativeGtk host = {0};
    host.view = view;
    host.tree = tree;
    host.surface = surface;
    host.dialogIndex = -1;
    host.canvases = canvases;
    host.highContrast = high_contrast();
    if (!prepare_images(&host, TRUE) || !prepare_fonts(&host) || !font_requests_fit(&host)) {
        release_assets(&host);
        return UI_NATIVE_UNAVAILABLE;
    }
    host.tile = make_tile(view, host.highContrast);
    if (!host.tile) {
        release_assets(&host);
        return UI_NATIVE_UNAVAILABLE;
    }
    host.palette = UIAppearance_GetPalette((view->flags & UI_NATIVE_DARK) != 0);
    host.skin = make_skin(&host);
    host.loop = g_main_loop_new(NULL, FALSE);
    host.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    /* An RGBA visual lets a later see-through pill keep per-pixel alpha. Opaque
     * frames still paint every pixel, so ordinary windows look the same. */
    GdkScreen *screen = gtk_widget_get_screen(host.window);
    GdkVisual *rgba = screen ? gdk_screen_get_rgba_visual(screen) : NULL;
    if (rgba) gtk_widget_set_visual(host.window, rgba);
    gtk_widget_set_app_paintable(host.window, TRUE);
    gtk_window_set_title(GTK_WINDOW(host.window), view->title ? view->title : "");
    gtk_window_set_default_size(GTK_WINDOW(host.window), view->width, view->height);
    gtk_widget_set_size_request(host.window, MAX(1, view->minWidth), MAX(1, view->minHeight));
    if (customTitlebar) {
        gtk_window_set_decorated(GTK_WINDOW(host.window), FALSE);
        gtk_widget_add_events(host.window, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(host.window, "button-press-event", G_CALLBACK(custom_chrome_press), NULL);
    }
    if (maxWidth || maxHeight) {
        GdkGeometry hints = {0};
        hints.max_width = maxWidth ? maxWidth : 32767;
        hints.max_height = maxHeight ? maxHeight : 32767;
        gtk_window_set_geometry_hints(GTK_WINDOW(host.window), NULL, &hints, GDK_HINT_MAX_SIZE);
    }
    g_signal_connect(host.window, "delete-event", G_CALLBACK(window_delete), &host);
    g_signal_connect(host.window, "destroy", G_CALLBACK(window_destroyed), &host);
    g_signal_connect(host.window, "draw", G_CALLBACK(draw_window_glass), NULL);
    static WindowShape windowShape;
    free_shape(&windowShape);
    g_signal_connect_after(host.window, "draw", G_CALLBACK(draw_window_shape), &windowShape);
    runningWindow = host.window;
    runningHost = &host;
    mocida_capture_bind_window(host.window);

    /* The overlay keeps fixed control requisitions out of the top-level
     * minimum: a responsive view must be able to shrink after it grows. */
    GtkWidget *overlay = gtk_overlay_new();
    GtkWidget *area = gtk_drawing_area_new();
    host.fixed = gtk_fixed_new();
    if (host.fontMap) gtk_widget_set_font_map(host.fixed, host.fontMap);
    gtk_container_add(GTK_CONTAINER(host.window), overlay);
    gtk_container_add(GTK_CONTAINER(overlay), area);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), host.fixed);
    gtk_widget_set_app_paintable(area, TRUE);
    g_signal_connect(area, "draw", G_CALLBACK(draw_material), &host);
    host.slots = g_new0(GtkSlot, view->count);
    /* The validated sidecar always puts scroll parents before their leaves. */
    host.syncing = TRUE;
    int status = UI_NATIVE_UNAVAILABLE;
    for (int i = 0; i < view->count; ++i)
        if (!add_control(&host, i)) goto cleanup;
    sync_controls(&host);
    gtk_widget_show_all(overlay);
    for (int i = 0; i < view->count; ++i)
        if (view->controls[i].kind == UI_NATIVE_POPUP)
            gtk_widget_show_all(host.slots[i].document);
    if (host.dialogIndex >= 0) gtk_widget_show_all(host.slots[host.dialogIndex].document);
    if (!controls_fit(&host)) goto cleanup;
#ifdef MOCIDA_GTK_SURFACE
    if (surface && !attach_surface(&host, overlay)) goto cleanup;
#endif
    status = UI_NATIVE_COMPLETE;
    resize_controls(&host, view->width, view->height);
    g_signal_connect(area, "size-allocate", G_CALLBACK(size_changed), &host);
    if (view->flags & UI_NATIVE_PROBE) {
        gtk_widget_realize(host.window);
        for (int i = 0; i < view->count; ++i) {
            if (view->controls[i].kind != UI_NATIVE_BUTTON || !accepts_input(&host, i)) continue;
            gtk_button_clicked(GTK_BUTTON(host.slots[i].widget));
            break;
        }
    } else {
        if (view->flags & UI_NATIVE_HIDDEN) gtk_widget_realize(host.window);
        else {
            gtk_widget_show(host.window);
            sync_modal(&host);
        }
        guint timer = view->onPoll ? g_timeout_add(200, poll_watcher, &host) : 0;
        NativeGtk *outerPolling = pollingHost;
        if (view->onPoll) pollingHost = &host;
        if (!host.closing) g_main_loop_run(host.loop);
        pollingHost = outerPolling;
        if (host.frameTick) gtk_widget_remove_tick_callback(host.window, host.frameTick);
        host.frameTick = 0;
        if (host.frameTimer) g_source_remove(host.frameTimer);
        host.frameTimer = 0;
        if (timer) g_source_remove(timer);
    }
cleanup:
    runningWindow = NULL;
    mocida_capture_bind_window(NULL);
    if (host.surfaceFailed) status = UI_NATIVE_ERROR;
    detach_surface(&host);
    if (host.dialogIndex >= 0) gtk_widget_destroy(host.slots[host.dialogIndex].widget);
    if (host.window) gtk_widget_destroy(host.window);
    for (int i = 0; i < view->count; ++i) {
        g_free(host.slots[i].modelText);
        g_free(host.slots[i].segments);
        if (host.slots[i].region) {
            mocida_native_region_drop(&host.slots[i].region->tile);
            g_free(host.slots[i].region);
        }
        stop_gesture_timer(&host.slots[i]);
        g_free(host.slots[i].gesture);
    }
    g_free(host.slots);
    if (host.skin) g_object_unref(host.skin);
    cairo_surface_destroy(host.tile);
    g_main_loop_unref(host.loop);
    release_assets(&host);
    return host.failed ? UI_NATIVE_ERROR : status;
}
