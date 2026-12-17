#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>
#include <uikit/native.h>

static const char title[] = "Mocida GTK stock action fixture";
static const char url[] = "https://example.test/stock";
typedef struct { int presses, poll, failed; } Test;
typedef struct { GtkWidget *link, *running, *stopped; } Widgets;

static int event(void *data, int32_t index, int32_t value, const char *text) {
    Test *test = data;
    if (index != 0 || value != 1 || !text || strcmp(text, url)) test->failed = 1;
    ++test->presses;
    return 0; /* Observe activation; do not launch anything. */
}

static void walk(GtkWidget *widget, void *data) {
    Widgets *w = data;
    if (GTK_IS_LINK_BUTTON(widget)) w->link = widget;
    if (GTK_IS_SPINNER(widget)) {
        if (gtk_widget_get_visible(widget)) w->running = widget;
        else w->stopped = widget;
    }
    if (GTK_IS_CONTAINER(widget))
        gtk_container_foreach(GTK_CONTAINER(widget), walk, data);
}

static gboolean active(GtkWidget *spinner) {
    gboolean running = FALSE;
    g_object_get(spinner, "active", &running, NULL);
    return running;
}

static int poll(void *data) {
    Test *test = data;
    GList *top = gtk_window_list_toplevels();
    Widgets w = {0};
    for (GList *it = top; it; it = it->next)
        if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), title) == 0)
            walk(GTK_WIDGET(it->data), &w);
    g_list_free(top);
    ++test->poll;
    if (!w.link || !w.running || !w.stopped || test->presses != 0) {
        fputs("missing stock widget or unexpected mount activation\n", stderr);
        test->failed = 1;
        return 1;
    }
    const AtkRole role = atk_object_get_role(gtk_widget_get_accessible(w.link));
    if (role != ATK_ROLE_LINK || !active(w.running) || active(w.stopped)) {
        fprintf(stderr, "widget roles or animation states unexpected (%s)\n", atk_role_get_name(role));
        test->failed = 1;
        return 1;
    }
    gtk_widget_hide(w.running);
    if (active(w.running)) test->failed = 1;
    gtk_widget_show(w.running);
    if (!active(w.running)) test->failed = 1;

    gtk_button_clicked(GTK_BUTTON(w.link));
    return 1;
}

int main(void) {
    Test test = {0};
    UINativeControl controls[] = {
        {.kind = UI_NATIVE_LINK, .text = "Documentation", .assetPath = url,
         .x = 10, .y = 10, .width = 180, .height = 42},
        {.kind = UI_NATIVE_SPINNER, .x = 10, .y = 60, .width = 32, .height = 32, .value = 1},
        {.kind = UI_NATIVE_SPINNER, .x = 55, .y = 60, .width = 32, .height = 32, .value = 0},
    };
    UINativeView view = {.title = title, .width = 200, .height = 110,
        .controls = controls, .count = 3, .userData = &test, .onEvent = event, .onPoll = poll};
    const int status = UINative_Run(&view);
    if (status == UI_NATIVE_UNAVAILABLE) return 77;
    if (status != UI_NATIVE_COMPLETE || test.failed || test.poll != 1 || test.presses != 1) {
        fprintf(stderr, "GTK stock actions: status=%d failed=%d poll=%d presses=%d\n",
                status, test.failed, test.poll, test.presses);
        return 1;
    }
    return 0;
}
