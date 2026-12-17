#ifndef MOCIDA_NATIVE_VIDEO_GTK_H
#define MOCIDA_NATIVE_VIDEO_GTK_H
#include <gtk/gtk.h>
#include <uikit/native.h>

int mocida_gtk_video_check(const UINativeControl *control);
GtkWidget *mocida_gtk_video_new(const UINativeControl *control, void (*failed)(void *), void *data);
#endif
