/* A private loopback page verifies a real embedded browser, not a placeholder. */
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <webkit2/webkit2.h>
#include <uikit/native.h>
#include <string.h>

typedef struct Test {
    int requests, launches, verified, polls;
} Test;

#define REQUIRE(x) do { if (!(x)) { g_printerr("%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static gboolean request(GSocketService *service, GSocketConnection *connection,
                        GObject *source, gpointer data) {
    (void)service;
    (void)source;
    Test *test = data;
    GSocket *socket = g_socket_connection_get_socket(connection);
    g_socket_set_timeout(socket, 2);
    GInputStream *input = g_io_stream_get_input_stream(G_IO_STREAM(connection));
    GOutputStream *output = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    static const char html[] =
        "<!doctype html><meta charset=utf-8><title>Mocida native browser fixture</title>"
        "<div id=verified>Native WebView</div>";
    char buffer[4096];
    if (g_input_stream_read(input, buffer, sizeof(buffer), NULL, NULL) > 0) {
        char headers[256];
        int length = g_snprintf(headers, sizeof(headers),
            "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
            "Content-Length: %zu\r\nConnection: close\r\n\r\n", strlen(html));
        g_output_stream_write_all(output, headers, (gsize)length, NULL, NULL, NULL);
        g_output_stream_write_all(output, html, strlen(html), NULL, NULL, NULL);
        g_output_stream_flush(output, NULL, NULL);
        ++test->requests;
    }
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    return TRUE;
}

static int on_page(void *data, int32_t index, int32_t value, const char *text) {
    Test *test = data;
    (void)text;
    if (index == 0 && value == 1) ++test->launches;
    return 0;
}

static WebKitWebView *actual_webview(GtkWidget *widget) {
    if (WEBKIT_IS_WEB_VIEW(widget)) return WEBKIT_WEB_VIEW(widget);
    if (!GTK_IS_CONTAINER(widget)) return NULL;
    WebKitWebView *web = NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
    for (GList *it = children; it && !web; it = it->next) web = actual_webview(GTK_WIDGET(it->data));
    g_list_free(children);
    return web;
}

static int poll(void *data) {
    Test *test = data;
    GList *windows = gtk_window_list_toplevels();
    for (GList *it = windows; it && !test->verified; it = it->next) {
        if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(it->data)), "Mocida isolated GTK web probe")) continue;
        WebKitWebView *web = actual_webview(GTK_WIDGET(it->data));
        if (web && !g_strcmp0(webkit_web_view_get_title(web), "Mocida native browser fixture"))
            test->verified = 1;
    }
    g_list_free(windows);
    return (test->verified && test->launches > 0) || ++test->polls > 90;
}

int main(void) {
    GSocketService *service = g_socket_service_new();
    GInetAddress *ip = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress *address = g_inet_socket_address_new(ip, 0);
    GSocketAddress *bound = NULL;
    REQUIRE(g_socket_listener_add_address(G_SOCKET_LISTENER(service), address,
        G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL, &bound, NULL));
    g_object_unref(address);
    g_object_unref(ip);
    const int port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(bound));
    g_object_unref(bound);
    Test test = {0};
    g_signal_connect(service, "incoming", G_CALLBACK(request), &test);
    g_socket_service_start(service);
    char url[96];
    g_snprintf(url, sizeof(url), "http://127.0.0.1:%d/", port);
    UINativeControl browser = {.kind = UI_NATIVE_WEBVIEW, .text = url, .width = 340, .height = 220};
    UINativeView view = {
        .title = "Mocida isolated GTK web probe", .width = 340, .height = 220,
        .flags = UI_NATIVE_HIDDEN, .controls = &browser, .count = 1,
        .userData = &test, .onEvent = on_page, .onPoll = poll,
    };
    const int result = UINative_Run(&view);
    g_socket_service_stop(service);
    g_object_unref(service);
    REQUIRE(result == UI_NATIVE_COMPLETE);
    g_printerr("fixture requests=%d polls=%d launches=%d result=%d\n", test.requests, test.polls, test.launches, result);
    REQUIRE(test.requests > 0 && test.launches == 1 && test.verified);
    g_print("GTK3: actual WebKit browser fetched and read the loopback fixture\n");
    return 0;
}
