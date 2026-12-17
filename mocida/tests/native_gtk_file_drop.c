/* Verify the native Gtk destination plus the real URI decoder used by its callback. */
#include <gtk/gtk.h>
#include "file_drop_gtk.h"
#include <uikit/native.h>

#define REQUIRE(x) do { if (!(x)) { g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static GtkWidget *find_target(GtkWidget *root) {
    GtkTargetList *list = gtk_drag_dest_get_target_list(root);
    if (list && gtk_target_list_find(list, gdk_atom_intern_static_string("text/uri-list"), NULL))
        return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GtkWidget *target = NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    for (GList *it = children; it && !target; it = it->next) target = find_target(GTK_WIDGET(it->data));
    g_list_free(children);
    return target;
}

static int poll(void *state) {
    int *found = state;
    GList *windows = gtk_window_list_toplevels();
    for (GList *it = windows; it; it = it->next)
        if (!g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), "Mocida GTK local drop"))
            *found = !gtk_widget_get_visible(GTK_WIDGET(it->data)) && find_target(GTK_WIDGET(it->data)) != NULL;
    g_list_free(windows);
    return 1;
}

int main(void) {
    char *path = mocida_gtk_drop_path("file:///tmp/Caf%C3%A9%2001.png");
    REQUIRE(path && !g_strcmp0(path, "/tmp/Caf\303\251 01.png"));
    g_free(path);
    path = mocida_gtk_drop_path("file://localhost/tmp/local.txt");
    REQUIRE(path && !g_strcmp0(path, "/tmp/local.txt"));
    g_free(path);
    REQUIRE(!mocida_gtk_drop_path("file://not-local.example/tmp/remote.txt"));
    REQUIRE(!mocida_gtk_drop_path("https://not-local.example/remote.txt"));
    REQUIRE(!mocida_gtk_drop_path("file:///tmp/new%0Aline"));
    UINativeControl c = { .kind = UI_NATIVE_FILE_DROP, .x = 8, .y = 8, .width = 220, .height = 90 };
    int found = 0;
    UINativeView view = {
        .title = "Mocida GTK local drop", .width = 240, .height = 110, .flags = UI_NATIVE_HIDDEN,
        .controls = &c, .count = 1, .userData = &found, .onPoll = poll,
    };
    REQUIRE(UINative_Run(&view) == UI_NATIVE_COMPLETE && found);
    g_print("GTK3: native text/uri-list destination, local Unicode paths and remote refusal verified\n");
    return 0;
}
