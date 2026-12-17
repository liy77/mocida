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

struct MocidaPresentationCounts { uint32_t acquired, callbacks, zeroTimestamps, timestamped; };

@interface MocidaPresentProbeLayer : CAMetalLayer {
    std::atomic<uint64_t> _shown;
    std::atomic<uint32_t> _acquired, _callbacks, _zeroTimestamps, _timestamped;
}
@property(nonatomic) BOOL observesPresentation;
- (BOOL)showedWidth:(uint32_t)width height:(uint32_t)height;
- (MocidaPresentationCounts)counters;
@end

@implementation MocidaPresentProbeLayer
- (instancetype)init {
    if ((self = [super init])) {
        _shown.store(0);
        _acquired.store(0);
        _callbacks.store(0);
        _zeroTimestamps.store(0);
        _timestamped.store(0);
    }
    return self;
}
- (BOOL)showedWidth:(uint32_t)width height:(uint32_t)height {
    return _shown.load(std::memory_order_relaxed) == ((uint64_t(width) << 32) | height);
}
- (MocidaPresentationCounts)counters {
    const auto callbacks = _callbacks.load(std::memory_order_acquire);
    return {_acquired.load(), callbacks, _zeroTimestamps.load(), _timestamped.load()};
}
- (id<CAMetalDrawable>)nextDrawable {
    auto drawable = [super nextDrawable];
    if (drawable && self.observesPresentation) {
        _acquired.fetch_add(1, std::memory_order_relaxed);
        const uint64_t size = (uint64_t(drawable.texture.width) << 32) | drawable.texture.height;
        __weak MocidaPresentProbeLayer* observer = self;
        if (@available(macOS 10.15.4, *)) {
            [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
                MocidaPresentProbeLayer* layer = observer;
                if (!layer) return;
                // A zero timestamp means the frame wasn't displayed.
                const auto timestamp = shown.presentedTime;
                if (timestamp > 0) {
                    layer->_timestamped.fetch_add(1, std::memory_order_relaxed);
                    layer->_shown.store(size, std::memory_order_relaxed);
                } else if (timestamp == 0) {
                    layer->_zeroTimestamps.fetch_add(1, std::memory_order_relaxed);
                }
                layer->_callbacks.fetch_add(1, std::memory_order_acq_rel);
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

struct NoMetalDevice {};
struct NoVerifiedVirtualScanout {};
struct Size { uint32_t width, height; };
enum class Phase { initial, resized, retire, reopened };

void check(bool result, const char* operation) {
    if (!result)
        throw std::runtime_error(std::string(operation) + " [" + UINative3D_Error() + "]");
}

Size backingSize(NSView* view) {
    const NSRect pixels = [view convertRectToBacking:view.bounds];
    return {uint32_t(std::lround(pixels.size.width)), uint32_t(std::lround(pixels.size.height))};
}

bool differentExtent(Size a, Size b) {
    return a.width != b.width && a.height != b.height;
}

class Viewport {
    bool preview;
    MocidaPresentView* view = nil;
    MocidaPresentProbeLayer* layer = nil;
    NSWindow* window = nil;
    MocidaPresentWindowDelegate* delegate = nil;
    Context target{nullptr, UINative3D_Destroy};
    Mesh cube = cubeFixture();
    Phase phase = Phase::initial;
    Size initial{}, resized{};
    double phaseStart = 0;
    uint32_t preferred = 1;
    unsigned submitted = 0, skipped = 0;

    void attach() {
        target.reset(UINative3D_CreateForWindow(UI_NATIVE_3D_METAL, UI_NATIVE_3D_WINDOW_METAL_LAYER,
                                               (__bridge void*)layer));
        if (!target && !std::strcmp(UINative3D_Error(), "Metal: no system default device"))
            throw NoMetalDevice{};
        check(target != nullptr, "Creating Metal presenter");
        check(layer.framebufferOnly && layer.pixelFormat == MTLPixelFormatBGRA8Unorm,
              "Checking layer configuration");
        auto mesh = cube.texturedView();
        check(UINative3D_Upload(target.get(), &mesh), "Uploading the mesh fixture");
    }

    void resize(double width, double height, Phase next, double now) {
        [window setContentSize:NSMakeSize(width, height)];
        [view layoutSubtreeIfNeeded];
        phase = next;
        phaseStart = now;
    }

    UINative3DPresentResult submit(const UINative3DCamera& eye, Size size) {
        auto status = UINative3D_Present(target.get(), &eye, size.width, size.height, sky);
        check(status != UI_NATIVE_3D_PRESENT_ERROR, "Presenting the mesh");
        if (status == UI_NATIVE_3D_PRESENT_SUBMITTED) ++submitted;
        else ++skipped;
        return status;
    }

    bool hostedVirtualCandidate(Size size) const {
        const char* allow = std::getenv("MOCIDA_ALLOW_UNVERIFIED_VIRTUAL_DISPLAY");
        const auto drawable = layer.drawableSize;
        return allow && !std::strcmp(allow, "1") && phase == Phase::initial &&
            !std::strcmp(UINative3D_Adapter(target.get()), "Apple Paravirtual device") &&
            !NSApp.active && window.visible && (window.occlusionState & NSWindowOcclusionStateVisible) &&
            view.window == window && size.width && size.height &&
            drawable.width == size.width && drawable.height == size.height && submitted > 0;
    }

    void reportTimeout(Size size) {
        const auto drawable = layer.drawableSize;
        std::fprintf(stderr, "Metal viewport phase=%d active=%d visible=%d occlusion=%lu attached=%d "
                     "backing=%ux%u drawable=%.0fx%.0f submitted=%u skipped=%u\n",
                     int(phase), int(NSApp.active), int(window.visible), (unsigned long)window.occlusionState,
                     int(view.window == window), size.width, size.height, drawable.width, drawable.height,
                     submitted, skipped);
        const auto counts = [layer counters];
        std::fprintf(stderr, "Metal callbacks: drawable=%u handler=%u zero timestamp=%u positive timestamp=%u\n",
                     counts.acquired, counts.callbacks, counts.zeroTimestamps, counts.timestamped);
        // Hosted exception only for the observed virtual adapter, an attached
        // visible window in an inactive app, matching dimensions and proof
        // that every submission's callback reports zero. A successful GPU
        // submission is never counted as a displayed frame.
        if (hostedVirtualCandidate(size) &&
            counts.acquired == submitted && counts.callbacks == submitted &&
            counts.zeroTimestamps == submitted && !counts.timestamped) {
            auto mesh = cube.texturedView();
            check(UINative3D_Upload(target.get(), &mesh), "Checking pending GPU errors before reporting scanout");
            throw NoVerifiedVirtualScanout{};
        }
        throw std::runtime_error("No CAMetalDrawable presentedTime within the viewport deadline");
    }

public:
    explicit Viewport(bool showsPreview) : preview(showsPreview) {
        view = [[MocidaPresentView alloc] initWithFrame:NSMakeRect(0, 0, 480, 300)];
        view.wantsLayer = YES;
        layer = (MocidaPresentProbeLayer*)view.layer;
        check([layer isKindOfClass:[MocidaPresentProbeLayer class]], "Creating the Metal layer");
        layer.observesPresentation = !preview;
        attach();
        std::printf("Metal window device: %s\n", UINative3D_Adapter(target.get()));
        check(UINative3D_Present(target.get(), &cubeEye, 0, 0, sky) == UI_NATIVE_3D_PRESENT_SKIPPED,
              "Skipping zero extent");
        uint8_t pixel[4]{};
        check(!UINative3D_Render(target.get(), &cubeEye, 1, 1, sky, pixel, sizeof pixel),
              "Separating presentation from readback");
        for (uint32_t count : {4u, 2u}) {
            if (UINative3D_SupportsSampleCount(target.get(), count)) {
                preferred = count;
                break;
            }
        }
        if (preview)
            check(UINative3D_SetSampleCount(target.get(), preferred), "Enabling viewport MSAA");
        else if (std::getenv("MOCIDA_REQUIRE_MSAA"))
            check(preferred > 1, "Checking drawable MSAA support");

        window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 300)
                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                          backing:NSBackingStoreBuffered defer:NO];
        delegate = [MocidaPresentWindowDelegate new];
        window.releasedWhenClosed = NO;
        window.delegate = delegate;
        window.title = @"Mocida Metal Scene3D viewport";
        window.contentView = view;
        window.minSize = NSMakeSize(200, 150);
        [window center];
    }

    ~Viewport() {
        target.reset();
        if (!delegate.closed) [window close];
    }

    bool tick() {
        const double now = CACurrentMediaTime();
        if (!phaseStart) {
            [window makeKeyAndOrderFront:nil];
            if (@available(macOS 14.0, *)) [NSApp activate];
            else [NSApp activateIgnoringOtherApps:YES];
            phaseStart = now;
            return true; // Let AppKit commit the window before acquiring.
        }
        if (delegate.closed) {
            check(preview, "Window closed before verifying presentation");
            return false;
        }

        const Size size = backingSize(view);
        if (preview) {
            const bool visible = !window.miniaturized && (window.occlusionState & NSWindowOcclusionStateVisible);
            if (visible) {
                auto eye = cubeEye;
                eye.yaw += 5 * std::sin(now - phaseStart);
                submit(eye, size);
            }
            return true;
        }

        const bool expectedExtent = size.width && size.height &&
            (phase == Phase::initial || differentExtent(size, initial)) &&
            (phase != Phase::reopened || differentExtent(size, resized));
        if (now - phaseStart > 7 &&
            (phase == Phase::retire || !expectedExtent || ![layer showedWidth:size.width height:size.height])) {
            // Stop submitting briefly so the final callback(s) can settle.
            // Never classify outstanding responses as zero timestamps.
            const auto counts = [layer counters];
            if (now - phaseStart < 8.5 && hostedVirtualCandidate(size) && counts.callbacks < submitted)
                return true;
            reportTimeout(size);
        }
        if (phase == Phase::retire) {
            if (submit(cubeEye, size) == UI_NATIVE_3D_PRESENT_SUBMITTED) {
                // Destroy with a just-submitted frame. The new extent is
                // distinct, so a stale callback cannot pass the reopen test.
                target.reset();
                attach();
                resize(525, 267, Phase::reopened, now);
            }
            return true;
        }
        if (!expectedExtent) return true;
        submit(cubeEye, size);
        if (![layer showedWidth:size.width height:size.height]) return true;
        std::printf("Metal presented: %ux%u backing pixels, %ux MSAA\n",
                    size.width, size.height, phase == Phase::resized ? preferred : 1);
        switch (phase) {
        case Phase::initial:
            initial = size;
            check(UINative3D_SetSampleCount(target.get(), preferred), "Changing viewport sample count");
            resize(623, 349, Phase::resized, now);
            return true;
        case Phase::resized:
            resized = size;
            phase = Phase::retire;
            phaseStart = now;
            return true;
        case Phase::reopened:
            return false;
        case Phase::retire:
            break;
        }
        throw std::logic_error("Unexpected Metal viewport phase");
    }
};

void stopApp() {
    [NSApp stop:nil];
    // stop: sets a flag, but Cocoa observes it only after an NSEvent.
    auto event = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                        modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0];
    [NSApp postEvent:event atStart:NO];
}

int run(bool preview) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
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

    Viewport viewport(preview);
    auto* session = &viewport;
    __block int result = 1;
    auto timer = [NSTimer timerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer* tick) {
        @autoreleasepool {
            try {
                if (session->tick()) return;
                result = 0;
            } catch (const NoVerifiedVirtualScanout&) {
                std::fprintf(stderr, "Metal viewport: hosted virtual scanout unverified\n");
                result = 77;
            } catch (const NoMetalDevice&) {
                // A missing device on startup may skip; losing it mid-test
                // must fail instead of appearing to validate a presentation.
                std::fprintf(stderr, "Metal device disappeared during viewport restart\n");
            } catch (const std::exception& error) {
                std::fprintf(stderr, "%s\n", error.what());
            }
            [tick invalidate];
            stopApp();
        }
    }];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
    [NSApp run];
    [timer invalidate];
    return result;
}
} // namespace

int main(int argc, char** argv) {
    const bool preview = argc == 2 && !std::strcmp(argv[1], "--preview");
    if (argc != 1 && !preview) return 2;
    @autoreleasepool {
        try {
            return run(preview);
        } catch (const NoMetalDevice&) {
            std::fprintf(stderr, "Metal: no system default device\n");
            return preview ? 1 : 77;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 1;
        }
    }
}
