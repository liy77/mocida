#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <uikit/native.h>

static AVPlayerLayer *find_movie(NSView *view) {
    if ([view.layer isKindOfClass:AVPlayerLayer.class]) return (AVPlayerLayer *)view.layer;
    for (NSView *child in view.subviews) {
        if (AVPlayerLayer *found = find_movie(child)) return found;
    }
    return nil;
}

struct Observed {
    CFAbsoluteTime start = 0;
    double previous = -1;
    unsigned frames = 0, looped = 0;
};

static int observe(void *data) {
    auto& state = *static_cast<Observed *>(data);
    if (!state.start) state.start = CFAbsoluteTimeGetCurrent();
    for (NSWindow *window in NSApp.windows) {
        if (!window.isVisible || ![window.title isEqualToString:@"Mocida native movie verification"]) continue;
        AVPlayerLayer *movie = find_movie(window.contentView);
        if (!movie.isReadyForDisplay) continue;
        if (![movie.videoGravity isEqualToString:AVLayerVideoGravityResizeAspectFill] ||
            movie.cornerRadius != 14 || !movie.player.isMuted ||
            std::abs(movie.player.volume - 0.64f) > 0.01f) return 1;
        const double time = CMTimeGetSeconds(movie.player.currentTime);
        if (!std::isfinite(time)) continue;
        if (state.previous >= 0 && time + 0.12 < state.previous) ++state.looped;
        if (std::abs(time - state.previous) > 0.035) ++state.frames;
        state.previous = time;
    }
    return (state.frames >= 6 && state.looped) || CFAbsoluteTimeGetCurrent() - state.start > 5.0;
}

int main(int argc, const char **argv) {
    const bool visible = argc == 3 && std::strcmp(argv[2], "--visible") == 0;
    if ((argc != 2 && !visible) || !UINative_VideoAvailable()) return 1;
    @autoreleasepool {
        UINativeControl c{};
        c.kind = UI_NATIVE_VIDEO;
        c.assetPath = argv[1];
        c.x = c.y = 10;
        c.width = 240;
        c.height = 144;
        c.minimum = 14;
        c.maximum = 640;
        c.imageFit = UI_NATIVE_FIT_COVER;
        c.value = UI_NATIVE_VIDEO_MUTED | UI_NATIVE_VIDEO_REPEAT | UI_NATIVE_VIDEO_AUTOPLAY;
        UINativeView view{};
        view.title = "Mocida native movie verification";
        view.width = 260;
        view.height = 164;
        view.controls = &c;
        view.count = 1;
        if (!UINative_CheckAssets(&view)) {
            std::fputs("AppKit Video: H.264/AAC asset did not decode\n", stderr);
            return 2;
        }
        c.assetPath = "https://invalid.example/native-movie.mp4";
        if (UINative_CheckAssets(&view)) return 3;
        c.assetPath = argv[1];
        std::puts("AppKit Video: first local decoded frame verified; remote source rejected.");
        if (!visible) return 0;

        [NSApplication sharedApplication];
        if (!NSScreen.mainScreen) {
            std::fputs("SKIP: no WindowServer screen; visible playback not verified\n", stderr);
            return 77;
        }
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        Observed watched;
        view.userData = &watched;
        view.onPoll = observe;
        if (UINative_Run(&view) != UI_NATIVE_COMPLETE || watched.frames < 6 || !watched.looped)
            return 4;
        std::printf("AppKit Video: native layer ready, %u changed playback times and %u loops.\n",
                    watched.frames, watched.looped);
        return 0;
    }
}
