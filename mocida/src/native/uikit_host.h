#ifndef MOCIDA_NATIVE_UIKIT_HOST_H
#define MOCIDA_NATIVE_UIKIT_HOST_H

#include "platform.h"

/* On iOS the system's loop is the only one: a view cannot run and return. These let a
 * program that owns another thread show one view after another. */
#ifdef __cplusplus
extern "C" {
#endif
/* Starts the application and calls ready once there is a window. Does not return. */
void mocida_uikit_main(void (*ready)(void *), void *context);
/* Runs call on the main thread, later. Any thread. */
void mocida_uikit_later(void (*call)(void *), void *context);
/* Puts a view on screen in place of the previous one. done gets a UI_NATIVE_* result when
 * the view asks to close, not when another replaces it. Main thread. */
int mocida_uikit_present(const UINativeView *view, const UINativeContainerInfo *info,
                         void (*done)(void *, int), void *context);
/* Continues with the next state of the view on screen: see UINativeApp_Renew. */
int mocida_uikit_renew(const UINativeView *view, const UINativeContainerInfo *info,
                       void (*done)(void *, int), void *context);
/* How long the next change of the view on screen takes. Main thread. */
void mocida_uikit_animate(int32_t milliseconds);
/* The size of a control's text when it wraps at width. Any thread. */
void mocida_uikit_measure(const UINativeControl *control, int32_t width, int32_t *across, int32_t *down);
void mocida_uikit_size(int32_t *width, int32_t *height);
#ifdef __cplusplus
}
#endif
#endif
