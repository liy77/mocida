#ifndef MOCIDA_NATIVE_WEBVIEW_GTK_H
#define MOCIDA_NATIVE_WEBVIEW_GTK_H
#include <gtk/gtk.h>
#include "web_input.h"
GtkWidget *mocida_gtk_webview_create(const char *url, MocidaWebViewResult result, void *data);
#endif
