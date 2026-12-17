#ifndef MOCIDA_NATIVE_WEBVIEW_WIN32_H
#define MOCIDA_NATIVE_WEBVIEW_WIN32_H
#include <windows.h>
#include "web_input.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct MocidaWinWebView MocidaWinWebView;
int mocida_win_webview_available(void);
MocidaWinWebView *mocida_win_webview_create(HWND parent, const char *url,
                                          MocidaWebViewResult callback, void *data);
void mocida_win_webview_resize(MocidaWinWebView *web);
void mocida_win_webview_focus(MocidaWinWebView *web);
void mocida_win_webview_destroy(MocidaWinWebView *web);
#ifdef __cplusplus
}
#endif
#endif
