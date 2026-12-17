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
#ifdef __cplusplus
}
#endif
#endif
