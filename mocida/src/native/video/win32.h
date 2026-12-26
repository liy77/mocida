#ifndef MOCIDA_NATIVE_VIDEO_WIN32_H
#define MOCIDA_NATIVE_VIDEO_WIN32_H
#include <windows.h>
#include <uikit/native.h>

#ifdef __cplusplus
extern "C" {
#endif
int mocida_win_video_check(const UINativeControl *control);
int mocida_win_video_attach(HWND w, const UINativeControl *control, int visible,
                            void (*failure)(void *), void *data);
int mocida_win_video_observe(HWND w, int *ready, double *time);
/* What the view asks of a player. Only a change is applied, so the player's own buttons
 * keep working. `rate` is a percentage; `seek` is in thousandths, or negative. */
int mocida_win_video_control(HWND w, int paused, int muted, int rate, int seek);
/* Fills ready (0 or 1), seconds played, seconds in all, and ended (0 or 1). */
int mocida_win_video_state(HWND w, double state[4]);
int mocida_win_video_reload(HWND w, const UINativeControl *control, int visible);
#ifdef __cplusplus
}
#endif
#endif
