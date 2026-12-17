#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include "../../../../tests/native_scene3d_fixture.hpp"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

@interface MocidaPresentProbeLayer : CAMetalLayer {
    std::atomic<uint64_t> _shown;
}
@property(nonatomic) BOOL observesPresentation;
- (BOOL)showedWidth:(uint32_t)width height:(uint32_t)height;
@end

@implementation MocidaPresentProbeLayer
- (instancetype)init {
    if ((self = [super init])) _shown.store(0);
    return self;
}
- (BOOL)showedWidth:(uint32_t)width height:(uint32_t)height {
    return _shown.load(std::memory_order_relaxed) == ((uint64_t(width) << 32) | height);
}
- (id<CAMetalDrawable>)nextDrawable {
    auto drawable = [super nextDrawable];
    if (drawable && self.observesPresentation) {
        const uint64_t size = (uint64_t(drawable.texture.width) << 32) | drawable.texture.height;
        __weak MocidaPresentProbeLayer* observer = self;
        if (@available(macOS 10.15.4, *)) {
            [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
                MocidaPresentProbeLayer* layer = observer;
                // A zero timestamp means the frame wasn't displayed.
                if (layer && shown.presentedTime > 0)
                    layer->_shown.store(size, std::memory_order_relaxed);
            }];
        }
    }
    return drawable;
}
@end

@interface MocidaPresentView : NSView
@end

@implementation MocidaPresentView
- (CALayer*)makeBackingLayer {
    return [MocidaPresentProbeLayer layer];
}
@end

@interface MocidaPresentWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic) BOOL closed;
@end

@implementation MocidaPresentWindowDelegate
- (void)windowWillClose:(NSNotification*)event {
    (void)event;
    self.closed = YES;
}
@end

namespace {
using namespace mocida3d_test;
using Context = std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)>;

void check(bool result, const char* operation) {
    if (!result)
        throw std::runtime_error(std::string(operation) + " [" + UINative3D_Error() + "]");
}

void pumpEvents(double seconds) {
    auto deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
    for (int i = 0; i < 32; ++i) {
        auto event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:deadline
                            inMode:NSDefaultRunLoopMode dequeue:YES];
        if (!event) break;
        [NSApp sendEvent:event];
    }
    [NSApp updateWindows];
    [CATransaction flush];
}

struct Size { uint32_t width, height; };

Size backingSize(NSView* view) {
    const NSRect pixels = [view convertRectToBacking:view.bounds];
    return {uint32_t(std::lround(pixels.size.width)), uint32_t(std::lround(pixels.size.height))};
}

Size verifyPresentation(UINative3D* target, MocidaPresentView* view, uint32_t samples) {
    auto layer = (MocidaPresentProbeLayer*)view.layer;
    const auto timeout = CACurrentMediaTime() + 7;
    auto camera = cubeEye;
    while (CACurrentMediaTime() < timeout) {
        @autoreleasepool {
            auto [width, height] = backingSize(view);
            const int status = UINative3D_Present(target, &camera, width, height, sky);
            check(status != UI_NATIVE_3D_PRESENT_ERROR, "Presenting the mesh");
            pumpEvents(.025);
            if (width && height && [layer showedWidth:width height:height]) {
                std::printf("Metal presented: %ux%u backing pixels, %ux MSAA\n", width, height, samples);
                return {width, height};
            }
        }
    }
    throw std::runtime_error("No CAMetalDrawable presentedTime after seven seconds");
}

int run(bool preview) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
    if (!NSScreen.mainScreen) {
        std::fprintf(stderr, "Metal viewport: no WindowServer screen\n");
        return preview ? 1 : 77;
    }
    if (!preview) {
        if (@available(macOS 10.15.4, *)) {
            // Presented timestamp is required for the automated probe.
        } else {
            std::fprintf(stderr, "Metal viewport: operating system lacks a presented timestamp\n");
            return 77;
        }
    }

    auto view = [[MocidaPresentView alloc] initWithFrame:NSMakeRect(0, 0, 480, 300)];
    view.wantsLayer = YES;
    auto layer = (MocidaPresentProbeLayer*)view.layer;
    check([layer isKindOfClass:[MocidaPresentProbeLayer class]], "Creating the Metal layer");
    layer.observesPresentation = !preview;
    Context target(UINative3D_CreateForWindow(UI_NATIVE_3D_METAL, UI_NATIVE_3D_WINDOW_METAL_LAYER,
                                               (__bridge void*)layer), UINative3D_Destroy);
    if (!target && !std::strcmp(UINative3D_Error(), "Metal: no system default device")) {
        std::fprintf(stderr, "%s\n", UINative3D_Error());
        return preview ? 1 : 77;
    }
    check(target != nullptr, "Creating Metal presenter");
    check(layer.framebufferOnly && layer.pixelFormat == MTLPixelFormatBGRA8Unorm, "Checking layer configuration");

    auto cube = cubeFixture();
    auto mesh = cube.texturedView();
    check(UINative3D_Upload(target.get(), &mesh), "Uploading the mesh fixture");
    std::printf("Metal window device: %s\n", UINative3D_Adapter(target.get()));
    check(UINative3D_Present(target.get(), &cubeEye, 0, 0, sky) == UI_NATIVE_3D_PRESENT_SKIPPED,
          "Skipping zero extent");
    uint8_t pixel[4]{};
    check(!UINative3D_Render(target.get(), &cubeEye, 1, 1, sky, pixel, sizeof pixel),
          "Separating presentation from readback");

    auto window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 300)
                       styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                 NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                         backing:NSBackingStoreBuffered defer:NO];
    auto delegate = [MocidaPresentWindowDelegate new];
    window.releasedWhenClosed = NO;
    window.delegate = delegate;
    window.title = @"Mocida • Metal Scene3D viewport";
    window.contentView = view;
    window.minSize = NSMakeSize(200, 150);
    [window center];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [CATransaction flush];
    pumpEvents(.05);

    uint32_t preferred = 1;
    for (uint32_t count : {4u, 2u}) {
        if (UINative3D_SupportsSampleCount(target.get(), count)) {
            preferred = count;
            break;
        }
    }
    if (!preview) {
        const auto initial = verifyPresentation(target.get(), view, 1);
        if (std::getenv("MOCIDA_REQUIRE_MSAA")) check(preferred > 1, "Checking drawable MSAA support");
        // Resize between real present events. Both dimensions should change
        // even when the backing pixel scale differs from logical points.
        [window setContentSize:NSMakeSize(623, 349)];
        [view layoutSubtreeIfNeeded];
        pumpEvents(.05);
        check(UINative3D_SetSampleCount(target.get(), preferred), "Changing viewport sample count");
        const auto resized = verifyPresentation(target.get(), view, preferred);
        check(initial.width != resized.width && initial.height != resized.height,
              "Verifying presentation after AppKit resize");

        // Submit, destroy without an event-pump delay, then attach a fresh
        // context to the same layer. Use a different extent so a callback
        // from the old queue cannot satisfy the restart check.
        int status = UI_NATIVE_3D_PRESENT_SKIPPED;
        const auto giveUp = CACurrentMediaTime() + 4;
        while (status == UI_NATIVE_3D_PRESENT_SKIPPED && CACurrentMediaTime() < giveUp) {
            status = UINative3D_Present(target.get(), &cubeEye, resized.width, resized.height, sky);
            if (status == UI_NATIVE_3D_PRESENT_SKIPPED) pumpEvents(.025);
        }
        check(status == UI_NATIVE_3D_PRESENT_SUBMITTED, "Submitting before destroying the presenter");
        target.reset();
        target.reset(UINative3D_CreateForWindow(UI_NATIVE_3D_METAL, UI_NATIVE_3D_WINDOW_METAL_LAYER,
                                               (__bridge void*)layer));
        check(target != nullptr, "Recreating the presenter on the same layer");
        check(UINative3D_Upload(target.get(), &mesh), "Uploading the mesh to the replacement context");
        [window setContentSize:NSMakeSize(525, 267)];
        [view layoutSubtreeIfNeeded];
        pumpEvents(.05);
        const auto reopened = verifyPresentation(target.get(), view, 1);
        check(reopened.width != resized.width && reopened.height != resized.height &&
              reopened.width != initial.width && reopened.height != initial.height,
              "Verifying an independent context after layer reuse");
    } else {
        check(UINative3D_SetSampleCount(target.get(), preferred), "Enabling viewport MSAA");
        auto eye = cubeEye;
        const auto start = CACurrentMediaTime();
        while (!delegate.closed) {
            @autoreleasepool {
                const bool visible = !window.miniaturized && (window.occlusionState & NSWindowOcclusionStateVisible);
                if (visible) {
                    auto [width, height] = backingSize(view);
                    eye.yaw = cubeEye.yaw + 5 * std::sin(CACurrentMediaTime() - start);
                    const auto status = UINative3D_Present(target.get(), &eye, width, height, sky);
                    check(status != UI_NATIVE_3D_PRESENT_ERROR, "Presenting the preview");
                }
                pumpEvents(visible ? 1.0 / 60 : .2);
            }
        }
    }
    target.reset();
    if (!delegate.closed) [window close];
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    const bool preview = argc == 2 && !std::strcmp(argv[1], "--preview");
    if (argc != 1 && !preview) return 2;
    @autoreleasepool {
        try {
            return run(preview);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 1;
        }
    }
}
