/* Real GTK native radio groups on a hidden application-owned window. */
#include <gtk/gtk.h>
#include <uikit/native.h>
#include <stdio.h>
#include <string.h>

typedef struct { UINativeControl *items; int events; int last; int fail; } Probe;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d %s\n", __FILE__, __LINE__, #x); p->fail = 1; return 1; } } while (0)

static GtkWidget *find(GtkWidget *root, const char *label) {
    if (GTK_IS_RADIO_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), label) == 0) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *hit = NULL;
    for (GList *it = children; it && !hit; it = it->next) hit = find(it->data, label);
    g_list_free(children);
    return hit;
}

static int action(void *data, int32_t index, int32_t value, const char *text) {
    Probe *p = data;
    CHECK(index >= 0 && index < 4 && value == 1 && !text);
    CHECK(p->items[index].value == 1);
    p->last = index;
    ++p->events;
    return 0;
}

static int poll(void *data) {
    Probe *p = data;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = NULL;
    for (GList *it = windows; it && !window; it = it->next)
        if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), "GTK native radio probe") == 0)
            window = it->data;
    g_list_free(windows);
    CHECK(window && !gtk_widget_get_visible(window));
    GtkWidget *buttons[4];
    for (int i = 0; i < 4; ++i) {
        buttons[i] = find(window, p->items[i].text);
        CHECK(buttons[i] && atk_object_get_role(gtk_widget_get_accessible(buttons[i])) == ATK_ROLE_RADIO_BUTTON);
        CHECK(g_slist_length(gtk_radio_button_get_group(GTK_RADIO_BUTTON(buttons[i]))) == 2);
    }
    CHECK(!gtk_toggle_button_get_mode(GTK_TOGGLE_BUTTON(buttons[3])));
    CHECK(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[0])) &&
          gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(buttons[2])));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[1]), TRUE);
    CHECK(p->events == 1 && p->last == 1 && p->items[2].value == 1 && p->items[0].value == 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[3]), TRUE);
    CHECK(p->events == 2 && p->last == 3 && p->items[1].value == 1 && p->items[2].value == 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(buttons[3]), TRUE);
    CHECK(p->events == 2);
    return 1;
}

int main(void) {
    UINativeControl items[4] = {
        {.kind = UI_NATIVE_RADIO, .text = "Local", .value = 1, .minimum = 1},
        {.kind = UI_NATIVE_RADIO, .text = "Remote", .minimum = 1},
        {.kind = UI_NATIVE_RADIO, .text = "Overview", .value = 1, .minimum = 2, .maximum = UI_NATIVE_RADIO_LINK},
        {.kind = UI_NATIVE_RADIO, .text = "Settings", .minimum = 2, .maximum = UI_NATIVE_RADIO_LINK},
    };
    for (int i = 0; i < 4; ++i) {
        items[i].x = 8; items[i].y = 8 + i * 44;
        items[i].width = 190; items[i].height = 40;
    }
    Probe test = {.items = items};
    Probe *p = &test;
    UINativeView view = {.title = "GTK native radio probe", .flags = UI_NATIVE_HIDDEN, .width = 216,
                         .height = 192, .controls = items, .count = 4, .userData = p,
                         .onPoll = poll, .onEvent = action};
    CHECK(UINative_CheckAssets(&view));
    const int result = UINative_Run(&view);
    if (result != UI_NATIVE_COMPLETE) fprintf(stderr, "GTK native status %d\n", result);
    CHECK(result == UI_NATIVE_COMPLETE);
    CHECK(!p->fail && p->events == 2);
    puts("GTK: stock radio accessibility, native group membership and radio-like navigation checked");
    return 0;
}
