#ifndef MOCIDA_NATIVE_WEBVIEW_APPKIT_H
#define MOCIDA_NATIVE_WEBVIEW_APPKIT_H
#import <AppKit/AppKit.h>
NSView *mocida_appkit_webview_create(const char *url, void (^finished)(const char *));
#endif
