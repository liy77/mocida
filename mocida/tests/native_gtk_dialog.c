/* Exercise a real hidden GTK modal's host action gate and model transitions. */
#include <gtk/gtk.h>
#include <uikit/native.h>
#include <string.h>

enum { SHOW, OTHER, DIALOG, ACCEPT, COUNT };
static const char title[] = "Mocida GTK modal verification";
static const char prompt[] = "Confirm deployment";
typedef struct {
    UINativeControl *controls;
    int show, other, accepted, error;
} Test;

#define REQUIRE(t, condition) do { if (!(condition)) { \
    g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static GtkWidget *button(GtkWidget *root, const char *label) {
    if (GTK_IS_BUTTON(root) && !g_strcmp0(label, gtk_button_get_label(GTK_BUTTON(root)))) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *match = NULL;
    for (GList *child = children; child && !match; child = child->next)
        match = button(GTK_WIDGET(child->data), label);
    g_list_free(children);
    return match;
}

static int edited(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = context;
    (void)text;
    REQUIRE(t, value == 1);
    if (index == SHOW) {
        ++t->show;
        t->controls[DIALOG].value = 1;
    } else if (index == OTHER) {
        ++t->other;
    } else if (index == ACCEPT) {
        ++t->accepted;
        t->controls[DIALOG].value = 0;
    } else {
        REQUIRE(t, 0 && "unknown control");
    }
    return 0;
}

static int poll(void *context) {
    Test *t = context;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = NULL, *modal = NULL;
    for (GList *it = windows; it; it = it->next) {
        const char *name = gtk_window_get_title(GTK_WINDOW(it->data));
        if (!g_strcmp0(name, title)) window = GTK_WIDGET(it->data);
        if (!g_strcmp0(name, prompt)) modal = GTK_WIDGET(it->data);
    }
    g_list_free(windows);
    REQUIRE(t, window && modal && !gtk_widget_get_visible(window) && !gtk_widget_get_visible(modal));
    REQUIRE(t, gtk_window_get_transient_for(GTK_WINDOW(modal)) == GTK_WINDOW(window));
    REQUIRE(t, gtk_window_get_modal(GTK_WINDOW(modal)));
    GtkWidget *show = button(window, "Open modal");
    GtkWidget *other = button(window, "Other action");
    GtkWidget *accept = button(modal, "Confirm");
    REQUIRE(t, show && other && accept);

    gtk_button_clicked(GTK_BUTTON(accept));
    REQUIRE(t, !t->accepted);
    gtk_button_clicked(GTK_BUTTON(show));
    REQUIRE(t, t->show == 1);
    gtk_button_clicked(GTK_BUTTON(other));
    REQUIRE(t, !t->other);
    gtk_button_clicked(GTK_BUTTON(accept));
    REQUIRE(t, t->accepted == 1);
    gtk_button_clicked(GTK_BUTTON(other));
    REQUIRE(t, t->other == 1);
    return 1;
}

int main(void) {
    UINativeControl controls[COUNT] = {
        [SHOW] = { .kind = UI_NATIVE_BUTTON, .text = "Open modal", .x = 8, .y = 8,
                   .width = 180, .height = 36 },
        [OTHER] = { .kind = UI_NATIVE_BUTTON, .text = "Other action", .x = 8, .y = 54,
                    .width = 180, .height = 36 },
        [DIALOG] = { .kind = UI_NATIVE_DIALOG, .text = prompt, .x = 26, .y = 16,
                     .width = 216, .height = 160 },
        [ACCEPT] = { .kind = UI_NATIVE_BUTTON, .text = "Confirm", .x = 8, .y = 92,
                     .width = 170, .height = 36 },
    };
    const UINativeContainerInfo tree[COUNT] = {
        { .parent = -1 }, { .parent = -1 }, { .parent = -1 }, { .parent = DIALOG },
    };
    Test t = { .controls = controls };
    UINativeView view = {
        .title = title, .width = 268, .height = 192, .flags = UI_NATIVE_HIDDEN,
        .controls = controls, .count = COUNT, .userData = &t, .onEvent = edited, .onPoll = poll,
    };
    REQUIRE(&t, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
    REQUIRE(&t, !t.error && t.show == 1 && t.other == 1 && t.accepted == 1);
    g_print("GTK3: transient modal, action gating and parent restoration verified\n");
    return 0;
}
