/* Actual GTK floating popup container and its input gating. */
#include <gtk/gtk.h>
#include <uikit/native.h>
#include <string.h>

enum { OPEN, BACKGROUND, CARD, ACTION, COUNT };
typedef struct Test {
    UINativeControl *controls;
    int events[COUNT], failed;
} Test;

#define CHECK(t, c) do { if (!(c)) { g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #c); (t)->failed=1; return 1; } } while (0)

static int action(void *data, int32_t index, int32_t value, const char *text) {
    (void)value;
    (void)text;
    Test *t = data;
    ++t->events[index];
    if (index == OPEN) t->controls[CARD].value = 1;
    if (index == ACTION) t->controls[CARD].value = 0;
    return 0;
}

static GtkWidget *find_button(GtkWidget *node, const char *label) {
    if (GTK_IS_BUTTON(node) && g_strcmp0(label, gtk_button_get_label(GTK_BUTTON(node))) == 0) return node;
    if (!GTK_IS_CONTAINER(node)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(node));
    GtkWidget *found = NULL;
    for (GList *it = children; it && !found; it = it->next) found = find_button(it->data, label);
    g_list_free(children);
    return found;
}

static int poll(void *data) {
    Test *t = data;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = NULL;
    for (GList *it = windows; it; it = it->next)
        if (!g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), "Mocida test GTK popup")) window = it->data;
    g_list_free(windows);
    CHECK(t, window && !gtk_widget_get_visible(window));
    GtkWidget *open = find_button(window, "Open popup");
    GtkWidget *background = find_button(window, "Background control");
    GtkWidget *item = find_button(window, "Dismiss");
    CHECK(t, open && background && item);
    GtkWidget *card = gtk_widget_get_parent(gtk_widget_get_parent(item));
    CHECK(t, GTK_IS_EVENT_BOX(card) && !gtk_widget_get_visible(card));
    gtk_button_clicked(GTK_BUTTON(item));
    CHECK(t, t->events[ACTION] == 0);
    gtk_button_clicked(GTK_BUTTON(open));
    CHECK(t, t->events[OPEN] == 1 && gtk_widget_get_visible(card));
    CHECK(t, gtk_widget_get_sensitive(background) && gtk_widget_get_sensitive(window));
    gtk_button_clicked(GTK_BUTTON(background));
    CHECK(t, t->events[BACKGROUND] == 1);
    gtk_button_clicked(GTK_BUTTON(item));
    CHECK(t, t->events[ACTION] == 1 && !gtk_widget_get_visible(card));
    return 1;
}

int main(void) {
    UINativeControl controls[COUNT] = {
        [OPEN] = {.kind = UI_NATIVE_BUTTON, .text = "Open popup", .x = 10, .y = 10, .width = 140, .height = 36},
        [BACKGROUND] = {.kind = UI_NATIVE_BUTTON, .text = "Background control", .x = 45, .y = 85, .width = 140, .height = 36},
        [CARD] = {.kind = UI_NATIVE_POPUP, .text = "Card", .x = 32, .y = 70, .width = 200, .height = 70},
        [ACTION] = {.kind = UI_NATIVE_BUTTON, .text = "Dismiss", .x = 16, .y = 13, .width = 130, .height = 36},
    };
    UINativeContainerInfo tree[COUNT] = {
        {.parent = -1}, {.parent = -1}, {.parent = -1}, {.parent = CARD},
    };
    Test t = {.controls = controls};
    UINativeView view = {.controls = controls, .count = COUNT, .width = 330, .height = 220,
        .title = "Mocida test GTK popup", .flags = UI_NATIVE_HIDDEN, .userData = &t,
        .onEvent = action, .onPoll = poll};
    tree[ACTION].parent = -1;
    CHECK(&t, UINative_RunTree(&view, tree) == UI_NATIVE_INVALID);
    tree[ACTION].parent = CARD;
    CHECK(&t, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
    CHECK(&t, !t.failed && t.events[ACTION] == 1);
    puts("GTK: stock popup children are gated when hidden and background controls remain nonmodal");
    return 0;
}
