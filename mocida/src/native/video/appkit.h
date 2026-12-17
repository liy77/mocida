#ifndef MOCIDA_NATIVE_VIDEO_APPKIT_H
#define MOCIDA_NATIVE_VIDEO_APPKIT_H
#import <Cocoa/Cocoa.h>
#import <AVFoundation/AVFoundation.h>
#include <uikit/native.h>

AVURLAsset *mocida_appkit_video_asset(const char *path);
NSView *mocida_appkit_video_new(AVURLAsset *asset, const UINativeControl *control, BOOL autoplay);
#endif
