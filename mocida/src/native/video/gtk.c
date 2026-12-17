/* GTK widget + local GStreamer decode. GTK remains the host and the only
 * thread that touches the widget. The appsink never runs a second window. */
#include "gtk.h"
#include <glib/gstdio.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <math.h>

typedef struct {
    GstElement *player, *sink, *pictures;
    double volume;
    gboolean muted, haveAudio;
    GtkWidget *area;
    GstSample *latest; /* UI thread only */
    guint bus, idle;
    GMutex redraw;
    gboolean closing, pausedAtEnd, playOnMap, repeat;
    int fit, radius;
    void (*failed)(void *);
    void *data;
} NativeVideo;

static void free_video(NativeVideo *v) {
    g_mutex_lock(&v->redraw);
    v->closing = TRUE;
    if (v->idle) g_source_remove(v->idle);
    v->idle = 0;
    g_mutex_unlock(&v->redraw);
    if (v->bus) g_source_remove(v->bus);
    /* NULL joins streaming work before the appsink's userdata is released. */
    if (v->player) {
        gst_element_set_state(v->player, GST_STATE_NULL);
        gst_object_unref(v->player);
    }
    if (v->sink) gst_object_unref(v->sink);
    if (v->latest) gst_sample_unref(v->latest);
    g_mutex_clear(&v->redraw);
    g_free(v);
}

static gboolean usable_frame(GstSample *sample) {
    GstVideoInfo info;
    return sample && gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) &&
        GST_VIDEO_INFO_WIDTH(&info) >= 1 && GST_VIDEO_INFO_WIDTH(&info) <= 4096 &&
        GST_VIDEO_INFO_HEIGHT(&info) >= 1 && GST_VIDEO_INFO_HEIGHT(&info) <= 2160;
}

static void audio_branch(NativeVideo *v, GstPad *source) {
    GstElement *nodes[5] = {
        gst_element_factory_make("queue", NULL),
        gst_element_factory_make("audioconvert", NULL),
        gst_element_factory_make("audioresample", NULL),
        gst_element_factory_make("volume", NULL),
        gst_element_factory_make(v->muted ? "fakesink" : "autoaudiosink", NULL)
    };
    for (unsigned i = 0; i < G_N_ELEMENTS(nodes); ++i)
        if (!nodes[i]) {
            for (unsigned j = 0; j < G_N_ELEMENTS(nodes); ++j)
                if (nodes[j]) gst_object_unref(nodes[j]);
            GST_ELEMENT_ERROR(v->player, CORE, MISSING_PLUGIN, ("Native audio sink unavailable"), (NULL));
            return;
        }
    g_object_set(nodes[3], "volume", v->volume, "mute", v->muted, NULL);
    if (v->muted) g_object_set(nodes[4], "sync", TRUE, NULL);
    gst_bin_add_many(GST_BIN(v->player), nodes[0], nodes[1], nodes[2], nodes[3], nodes[4], NULL);
    gboolean linked = gst_element_link_many(nodes[0], nodes[1], nodes[2], nodes[3], nodes[4], NULL);
    GstPad *target = gst_element_get_static_pad(nodes[0], "sink");
    linked = linked && gst_pad_link(source, target) == GST_PAD_LINK_OK;
    gst_object_unref(target);
    for (unsigned i = G_N_ELEMENTS(nodes); i-- > 0;)
        linked = gst_element_sync_state_with_parent(nodes[i]) && linked;
    if (!linked) GST_ELEMENT_ERROR(v->player, CORE, NEGOTIATION, ("Cannot link native audio"), (NULL));
}

static void decoded(GstElement *decoder, GstPad *source, gpointer data) {
    NativeVideo *v = data;
    (void)decoder;
    GstCaps *caps = gst_pad_get_current_caps(source);
    if (!caps || gst_caps_get_size(caps) == 0) {
        if (caps) gst_caps_unref(caps);
        return;
    }
    const gchar *name = gst_structure_get_name(gst_caps_get_structure(caps, 0));
    if (g_str_equal(name, "video/x-raw")) {
        GstPad *target = gst_element_get_static_pad(v->pictures, "sink");
        if (!gst_pad_is_linked(target) && gst_pad_link(source, target) != GST_PAD_LINK_OK)
            GST_ELEMENT_ERROR(v->player, CORE, NEGOTIATION, ("Cannot link native video"), (NULL));
        gst_object_unref(target);
    } else if (g_str_equal(name, "audio/x-raw") && !v->haveAudio) {
        v->haveAudio = TRUE;
        audio_branch(v, source);
    }
    gst_caps_unref(caps);
}

static NativeVideo *prepare_video(const UINativeControl *control) {
    GStatBuf fileInfo;
    if (!g_path_is_absolute(control->assetPath) || g_stat(control->assetPath, &fileInfo) ||
        !S_ISREG(fileInfo.st_mode) || fileInfo.st_size < 1 ||
        fileInfo.st_size > (256u << 20) || !gst_init_check(NULL, NULL, NULL))
        return NULL;
    NativeVideo *v = g_new0(NativeVideo, 1);
    g_mutex_init(&v->redraw);
    v->player = gst_pipeline_new(NULL);
    GstElement *file = gst_element_factory_make("filesrc", NULL);
    GstElement *decoder = gst_element_factory_make("decodebin", NULL);
    GstElement *convert = gst_element_factory_make("videoconvert", NULL);
    v->pictures = gst_element_factory_make("queue", NULL);
    v->sink = gst_element_factory_make("appsink", NULL);
    if (v->sink) gst_object_ref_sink(v->sink);
    if (!v->player || !file || !decoder || !convert || !v->pictures || !v->sink) {
        if (file) gst_object_unref(file);
        if (decoder) gst_object_unref(decoder);
        if (convert) gst_object_unref(convert);
        if (v->pictures) gst_object_unref(v->pictures);
        goto fail;
    }
    v->fit = control->imageFit;
    v->radius = control->minimum;
    v->playOnMap = !!(control->value & UI_NATIVE_VIDEO_AUTOPLAY);
    v->repeat = !!(control->value & UI_NATIVE_VIDEO_REPEAT);
    v->muted = !!(control->value & UI_NATIVE_VIDEO_MUTED);
    v->volume = control->maximum / 1000.0;
#if G_BYTE_ORDER == G_LITTLE_ENDIAN
    const char *format = "BGRx";
#else
    const char *format = "xRGB";
#endif
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, format,
        "width", GST_TYPE_INT_RANGE, 1, 4096, "height", GST_TYPE_INT_RANGE, 1, 2160, NULL);
    gst_app_sink_set_caps(GST_APP_SINK(v->sink), caps);
    gst_caps_unref(caps);
    g_object_set(file, "location", control->assetPath, NULL);
    g_object_set(v->pictures, "max-size-buffers", (guint)2, "max-size-bytes", (guint)0,
                 "max-size-time", (guint64)0, NULL);
    g_object_set(v->sink, "max-buffers", (guint)1, "drop", TRUE, "wait-on-eos", FALSE,
        "enable-last-sample", FALSE, NULL);
    gst_bin_add_many(GST_BIN(v->player), file, decoder, v->pictures, convert, v->sink, NULL);
    if (!gst_element_link(file, decoder) || !gst_element_link_many(v->pictures, convert, v->sink, NULL))
        goto fail;
    /* Unlike a URI player, this graph can only open the one local filesrc.
       It does not follow container reference/redirect bus messages. */
    g_signal_connect(decoder, "pad-added", G_CALLBACK(decoded), v);
    if (gst_element_set_state(v->player, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE ||
        gst_element_get_state(v->player, NULL, NULL, GST_SECOND * 2) != GST_STATE_CHANGE_SUCCESS)
        goto fail;
    v->latest = gst_app_sink_try_pull_preroll(GST_APP_SINK(v->sink), 0);
    if (!usable_frame(v->latest)) goto fail;
    return v;
fail:
    free_video(v);
    return NULL;
}

int mocida_gtk_video_check(const UINativeControl *control) {
    NativeVideo *v = prepare_video(control);
    if (!v) return 0;
    free_video(v);
    return 1;
}

static gboolean redraw(gpointer data) {
    NativeVideo *v = data;
    g_mutex_lock(&v->redraw);
    v->idle = 0;
    g_mutex_unlock(&v->redraw);
    if (gtk_widget_get_mapped(v->area)) gtk_widget_queue_draw(v->area);
    return G_SOURCE_REMOVE;
}

static GstFlowReturn new_sample(GstAppSink *sink, gpointer data) {
    NativeVideo *v = data;
    (void)sink;
    /* One coalesced main-loop source, even when the UI is busy; the appsink
       also drops old samples so an occluded window cannot accumulate frames. */
    g_mutex_lock(&v->redraw);
    if (!v->closing && !v->idle) v->idle = g_idle_add_full(G_PRIORITY_HIGH_IDLE, redraw, v, NULL);
    g_mutex_unlock(&v->redraw);
    return GST_FLOW_OK;
}

static void draw_frame(NativeVideo *v, cairo_t *cr, int w, int h) {
    GstVideoInfo info;
    GstVideoFrame frame;
    GstSample *next = gst_app_sink_try_pull_sample(GST_APP_SINK(v->sink), 0);
    if (next) {
        if (usable_frame(next)) {
            if (v->latest) gst_sample_unref(v->latest);
            v->latest = next;
        } else gst_sample_unref(next);
    }
    const double r = fmin(v->radius, fmin(w, h) * 0.5);
    cairo_new_path(cr);
    if (r > 0) {
        const double halfPi = G_PI / 2;
        cairo_arc(cr, w - r, r, r, -halfPi, 0);
        cairo_arc(cr, w - r, h - r, r, 0, halfPi);
        cairo_arc(cr, r, h - r, r, halfPi, G_PI);
        cairo_arc(cr, r, r, r, G_PI, G_PI + halfPi);
        cairo_close_path(cr);
    } else cairo_rectangle(cr, 0, 0, w, h);
    cairo_clip(cr);
    if (!gst_video_info_from_caps(&info, gst_sample_get_caps(v->latest)) ||
        !gst_video_frame_map(&frame, &info, gst_sample_get_buffer(v->latest), GST_MAP_READ)) return;
    const int sw = GST_VIDEO_FRAME_WIDTH(&frame), sh = GST_VIDEO_FRAME_HEIGHT(&frame);
    const double par = (double)MAX(1, GST_VIDEO_INFO_PAR_N(&info)) / MAX(1, GST_VIDEO_INFO_PAR_D(&info));
    double dw = w, dh = h;
    if (v->fit != UI_NATIVE_FIT_STRETCH) {
        const double aspectW = par * sw;
        const double scale = v->fit == UI_NATIVE_FIT_COVER ? fmax(w / aspectW, h / (double)sh)
                                                          : fmin(w / aspectW, h / (double)sh);
        dw = aspectW * scale;
        dh = sh * scale;
    }
    cairo_surface_t *image = cairo_image_surface_create_for_data(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0),
        CAIRO_FORMAT_RGB24, sw, sh, GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0));
    if (cairo_surface_status(image) == CAIRO_STATUS_SUCCESS) {
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_paint(cr);
        cairo_rectangle(cr, (w - dw) / 2, (h - dh) / 2, dw, dh);
        cairo_clip(cr);
        cairo_translate(cr, (w - dw) / 2, (h - dh) / 2);
        cairo_scale(cr, dw / sw, dh / sh);
        cairo_set_source_surface(cr, image, 0, 0);
        cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);
        cairo_set_source_rgb(cr, 0, 0, 0);
    }
    cairo_surface_destroy(image);
    gst_video_frame_unmap(&frame);
}

static gboolean draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
    cairo_save(cr);
    draw_frame(data, cr, gtk_widget_get_allocated_width(widget), gtk_widget_get_allocated_height(widget));
    cairo_restore(cr);
    return FALSE;
}

static void map(GtkWidget *widget, gpointer data) {
    NativeVideo *v = data;
    (void)widget;
    if (v->playOnMap && !v->pausedAtEnd &&
        gst_element_set_state(v->player, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        v->failed(v->data);
}

static void unmap(GtkWidget *widget, gpointer data) {
    NativeVideo *v = data;
    (void)widget;
    if (!v->closing) gst_element_set_state(v->player, GST_STATE_PAUSED);
}

static void destroy(GtkWidget *widget, gpointer data) {
    /* Destruction, not delayed GObject finalization, ends playback. */
    unmap(widget, data);
    g_signal_handlers_disconnect_by_data(widget, data);
    free_video(data);
}

static gboolean bus_message(GstBus *bus, GstMessage *msg, gpointer data) {
    NativeVideo *v = data;
    (void)bus;
    switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_EOS:
        if (v->repeat && gst_element_seek_simple(v->player, GST_FORMAT_TIME,
                GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0)) break;
        v->pausedAtEnd = TRUE;
        gst_element_set_state(v->player, GST_STATE_PAUSED);
        break;
    case GST_MESSAGE_ERROR:
        /* No fallback after playback starts: replaying the form may also
           replay application callbacks. Let the enclosing host close. */
        v->bus = 0;
        v->failed(v->data);
        return G_SOURCE_REMOVE;
    default:
        break;
    }
    return G_SOURCE_CONTINUE;
}

GtkWidget *mocida_gtk_video_new(const UINativeControl *control, void (*failed)(void *), void *data) {
    NativeVideo *v = prepare_video(control);
    if (!v) return NULL;
    v->failed = failed;
    v->data = data;
    v->area = gtk_drawing_area_new();
    gtk_widget_set_can_focus(v->area, FALSE);
    atk_object_set_role(gtk_widget_get_accessible(v->area), ATK_ROLE_VIDEO);
    g_signal_connect(v->area, "draw", G_CALLBACK(draw), v);
    g_signal_connect(v->area, "map", G_CALLBACK(map), v);
    g_signal_connect(v->area, "unmap", G_CALLBACK(unmap), v);
    g_signal_connect(v->area, "destroy", G_CALLBACK(destroy), v);
    GstAppSinkCallbacks callbacks = {0};
    callbacks.new_sample = new_sample;
    gst_app_sink_set_callbacks(GST_APP_SINK(v->sink), &callbacks, v, NULL);
    GstBus *bus = gst_element_get_bus(v->player);
    v->bus = gst_bus_add_watch(bus, bus_message, v);
    gst_object_unref(bus);
    return v->area;
}
