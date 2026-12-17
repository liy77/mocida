#ifndef MOCIDA_NATIVE_FILE_DROP_GTK_H
#define MOCIDA_NATIVE_FILE_DROP_GTK_H
#include <glib.h>
#include "platform.h"

/* GTK DnD sends text/uri-list; decode only local absolute file URIs. */
static inline char *mocida_gtk_drop_path(const char *uri) {
    if (!uri || strlen(uri) > MOCIDA_FILE_DROP_MAX_BYTES) return NULL;
    gchar *hostname = NULL;
    gchar *filename = g_filename_from_uri(uri, &hostname, NULL);
    gchar *path = NULL;
    if (filename && g_path_is_absolute(filename) &&
        (!hostname || !*hostname || g_ascii_strcasecmp(hostname, "localhost") == 0)) {
        path = g_filename_to_utf8(filename, -1, NULL, NULL, NULL);
        if (!mocida_native_drop_text(path)) g_clear_pointer(&path, g_free);
    }
    g_free(filename);
    g_free(hostname);
    return path;
}
#endif
