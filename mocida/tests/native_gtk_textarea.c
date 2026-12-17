/* Hidden GTK3 text interaction with the same state synchronization used by MUI. */
#include <gtk/gtk.h>
#include <uikit/native.h>
#include <string.h>

static const char title[] = "Mocida native multiline probe";
typedef struct {
    UINativeControl *area;
    int events, error;
} Test;

#define REQUIRE(t, condition) do { if (!(condition)) { \
    g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static GtkWidget *find_editor(GtkWidget *root) {
    if (GTK_IS_TEXT_VIEW(root)) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *editor = NULL;
    for (GList *child = children; child && !editor; child = child->next)
        editor = find_editor(GTK_WIDGET(child->data));
    g_list_free(children);
    return editor;
}

static int edited(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = context;
    REQUIRE(t, index == 0 && value == 0 && text);
    REQUIRE(t, !strcmp(text, "Caf\303\251\nsecond line!"));
    t->area->text = "Caf\303\251\nsecond line!";
    ++t->events;
    return 0;
}

static int poll(void *context) {
    Test *t = context;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = NULL;
    for (GList *it = windows; it && !window; it = it->next)
        if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), title) == 0)
            window = GTK_WIDGET(it->data);
    g_list_free(windows);
    REQUIRE(t, window && !gtk_widget_get_visible(window));
    GtkWidget *editor = find_editor(window);
    REQUIRE(t, editor && gtk_text_view_get_wrap_mode(GTK_TEXT_VIEW(editor)) == GTK_WRAP_NONE);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
    REQUIRE(t, gtk_text_buffer_get_line_count(buffer) == 2);
    GtkTextIter end, caret;
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_place_cursor(buffer, &end);
    const int length = gtk_text_iter_get_offset(&end);
    gtk_text_buffer_insert_at_cursor(buffer, "!", 1);
    REQUIRE(t, t->events == 1);
    gtk_text_buffer_get_iter_at_mark(buffer, &caret, gtk_text_buffer_get_insert(buffer));
    REQUIRE(t, gtk_text_iter_get_offset(&caret) == length + 1);
    return 1;
}

int main(void) {
    UINativeControl area = {
        .kind = UI_NATIVE_TEXTAREA, .value = UI_NATIVE_TEXTAREA_NOWRAP,
        .text = "Caf\303\251\nsecond line", .width = 240, .height = 108,
    };
    Test t = { .area = &area };
    UINativeView view = {
        .title = title, .width = 260, .height = 128, .flags = UI_NATIVE_HIDDEN,
        .controls = &area, .count = 1, .onEvent = edited, .onPoll = poll, .userData = &t,
    };
    REQUIRE(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE);
    REQUIRE(&t, t.events == 1 && !t.error);
    g_print("GTK3: native multiline Unicode, LF model, wrap mode, callback and caret verified\n");
    return 0;
}
