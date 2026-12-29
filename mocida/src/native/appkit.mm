/* AppKit host for the desktop control ABI. Windows, controls, text editing,
 * accessibility, and event delivery are all native; no SDL event bridge. */
#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#endif
#include "appkit_glass.h"
#import "video/appkit.h"
#ifdef MOCIDA_NATIVE_WEBVIEW_APPKIT
#include "webview_appkit.h"
#endif

#include "platform.h"
#include "mouse_events.h"
#include "canvas/painter.h"
#include "material_region.h"
#include "gesture_input.h"
#include "assets_posix.h"
#include <uikit/appearance.h>
#include <math.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static int customTitlebar;

static size_t read_asset_bytes(void *info, void *buffer, off_t position, size_t count) {
    FILE *file = (FILE *)info;
    size_t done = 0;
    while (done < count) {
        ssize_t n = pread(fileno(file), (unsigned char *)buffer + done,
                          count - done, position + (off_t)done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += (size_t)n;
    }
    return done;
}

static void close_asset(void *info) {
    fclose((FILE *)info);
}

static CGDataProviderRef asset_provider(const char *path, bool font, int *kind) {
    size_t bytes = 0;
    FILE *file = mocida_asset_open(path, font ? MOCIDA_FONT_MAX_BYTES : MOCIDA_IMAGE_MAX_BYTES, &bytes);
    if (!file) return NULL;
    const int type = mocida_asset_type(file);
    if ((font && type != MOCIDA_ASSET_FONT) ||
        (!font && type != MOCIDA_ASSET_PNG && type != MOCIDA_ASSET_JPEG)) {
        fclose(file);
        return NULL;
    }
    /* ImageIO can seek for metadata without copying the encoded file. */
    const CGDataProviderDirectCallbacks callbacks = {
        0, NULL, NULL, read_asset_bytes, close_asset
    };
    CGDataProviderRef provider = CGDataProviderCreateDirect(file, (off_t)bytes, &callbacks);
    if (!provider) fclose(file);
    if (kind) *kind = type;
    return provider;
}

static CGImageSourceRef image_source(const char *path) {
    int type = 0;
    CGDataProviderRef provider = asset_provider(path, false, &type);
    if (!provider) return NULL;
    CGImageSourceRef source = CGImageSourceCreateWithDataProvider(provider, NULL);
    CGDataProviderRelease(provider);
    if (!source) return NULL;
    CFStringRef actual = CGImageSourceGetType(source);
    CFStringRef expected = type == MOCIDA_ASSET_PNG ? CFSTR("public.png") : CFSTR("public.jpeg");
    if (!actual || !CFEqual(actual, expected) || CGImageSourceGetCount(source) < 1) {
        CFRelease(source);
        return NULL;
    }
    return source;
}

static bool image_dimensions(CGImageSourceRef source, uint64_t pixelsLeft,
                             int32_t *width, int32_t *height) {
    CFDictionaryRef properties = CGImageSourceCopyPropertiesAtIndex(source, 0, NULL);
    if (!properties) return false;
    CFNumberRef w = (CFNumberRef)CFDictionaryGetValue(properties, kCGImagePropertyPixelWidth);
    CFNumberRef h = (CFNumberRef)CFDictionaryGetValue(properties, kCGImagePropertyPixelHeight);
    int32_t iw = 0, ih = 0;
    const bool valid = w && h && CFGetTypeID(w) == CFNumberGetTypeID() &&
        CFGetTypeID(h) == CFNumberGetTypeID() &&
        CFNumberGetValue(w, kCFNumberSInt32Type, &iw) && CFNumberGetValue(h, kCFNumberSInt32Type, &ih) &&
        iw > 0 && ih > 0 && iw <= MOCIDA_IMAGE_MAX_SIDE && ih <= MOCIDA_IMAGE_MAX_SIDE &&
        (uint64_t)iw * ih <= MOCIDA_IMAGE_MAX_PIXELS && (uint64_t)iw * ih <= pixelsLeft;
    CFRelease(properties);
    if (!valid) return false;
    *width = iw;
    *height = ih;
    return true;
}

extern "C" int mocida_native_image_size(const char *path, int32_t *width, int32_t *height) {
    if (!width || !height) return 0;
    *width = *height = 0;
    CGImageSourceRef source = image_source(path);
    if (!source) return 0;
    const bool valid = image_dimensions(source, MOCIDA_IMAGE_MAX_PIXELS, width, height);
    CFRelease(source);
    return valid;
}

static NSImage *load_native_image(const char *path, uint64_t *pixelsLeft) {
    CGImageSourceRef source = image_source(path);
    if (!source) return nil;
    NSImage *image = nil;
    int32_t width = 0, height = 0;
    if (image_dimensions(source, *pixelsLeft, &width, &height)) {
        NSDictionary *options = @{ (__bridge NSString *)kCGImageSourceShouldCacheImmediately: @YES };
        CGImageRef bitmap = CGImageSourceCreateImageAtIndex(source, 0, (__bridge CFDictionaryRef)options);
        if (bitmap && CGImageSourceGetStatusAtIndex(source, 0) == kCGImageStatusComplete &&
            CGImageGetWidth(bitmap) == (size_t)width && CGImageGetHeight(bitmap) == (size_t)height) {
            image = [[NSImage alloc] initWithCGImage:bitmap size:NSMakeSize(width, height)];
            if (image) *pixelsLeft -= (uint64_t)width * height;
        }
        if (bitmap) CGImageRelease(bitmap);
    }
    CFRelease(source);
    return image;
}

static CGFontRef load_native_font(const char *path) {
    CGDataProviderRef provider = asset_provider(path, true, NULL);
    if (!provider) return NULL;
    CGFontRef font = CGFontCreateWithDataProvider(provider);
    CGDataProviderRelease(provider);
    if (font && !CGFontGetNumberOfGlyphs(font)) {
        CGFontRelease(font);
        return NULL;
    }
    return font;
}

@interface MocidaImageView : NSView
- (instancetype)initWithImage:(NSImage *)image fit:(int32_t)fit;
@end

@implementation MocidaImageView {
    NSImage *_image;
    int32_t _fit;
}
- (instancetype)initWithImage:(NSImage *)image fit:(int32_t)fit {
    self = [super initWithFrame:NSZeroRect];
    if (self) {
        _image = image;
        _fit = fit;
        self.accessibilityElement = YES;
        self.accessibilityRole = NSAccessibilityImageRole;
    }
    return self;
}
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect bounds = self.bounds;
    const NSSize intrinsic = _image.size;
    if (NSIsEmptyRect(bounds)) return;
    MocidaAssetRect rect = mocida_asset_rect(_fit, bounds.size.width, bounds.size.height,
                                           intrinsic.width, intrinsic.height);
    const NSRect draw = NSMakeRect(NSMinX(bounds) + rect.x, NSMinY(bounds) + rect.y,
                                   rect.width, rect.height);
    [NSGraphicsContext saveGraphicsState];
    NSRectClip(bounds);
    [_image drawInRect:draw fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
              fraction:1.0 respectFlipped:YES hints:@{ NSImageHintInterpolation: @(NSImageInterpolationHigh) }];
    [NSGraphicsContext restoreGraphicsState];
}
@end

static NSString *nativeString(const char *text) {
    return text ? ([NSString stringWithUTF8String:text] ?: @"") : @"";
}

/* Keep the stock indicator (including its accessibility role and value)
 * when MUI uses a shorter track than AppKit's natural height. A taller
 * drawing bounds scales it inside the exact authored frame. */
@interface MocidaProgressIndicator : NSProgressIndicator
- (void)applyAuthoredFrame:(NSRect)frame;
@end

@implementation MocidaProgressIndicator {
    CGFloat _naturalHeight;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    self.style = NSProgressIndicatorStyleBar;
    self.controlSize = NSControlSizeMini;
    self.indeterminate = NO;
    CGFloat height = self.intrinsicContentSize.height;
    if (!isfinite(height) || height <= 0.0) height = self.fittingSize.height;
    if (!isfinite(height) || height <= 0.0) {
        [self sizeToFit];
        height = NSHeight(self.frame);
    }
    _naturalHeight = isfinite(height) && height > 0.0 ? height : 0.0;
    return self;
}

- (void)applyAuthoredFrame:(NSRect)frame {
    if (!NSEqualRects(frame, self.frame)) self.frame = frame;
    const NSRect bounds = NSMakeRect(0, 0, NSWidth(frame), fmax(NSHeight(frame), _naturalHeight));
    if (!NSEqualRects(bounds, self.bounds)) self.bounds = bounds;
}
@end

@interface MocidaMaterialView : NSView
- (instancetype)initWithSpec:(const UINativeView *)spec;
@end

static BOOL appkitReducesTransparency(void) {
    NSWorkspace *workspace = NSWorkspace.sharedWorkspace;
    return mocida_native_reduce() || workspace.accessibilityDisplayShouldReduceTransparency ||
           workspace.accessibilityDisplayShouldIncreaseContrast;
}

@implementation MocidaMaterialView {
    NSImage *_tile;
    NSColor *_base;
}

- (instancetype)initWithSpec:(const UINativeView *)spec {
    self = [super initWithFrame:NSMakeRect(0, 0, spec->width, spec->height)];
    if (!self) return nil;
    const uint32_t base = mocida_native_sample(spec, 0, 0, 1);
    _base = [NSColor colorWithSRGBRed:((base >> 16) & 255) / 255.0
                                green:((base >> 8) & 255) / 255.0
                                 blue:(base & 255) / 255.0 alpha:1.0];
    if (!spec->material || appkitReducesTransparency()) return self;

    /* Cached material swatch, not a per-frame desktop readback. */
    const NSInteger n = 64;
    NSBitmapImageRep *image = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL pixelsWide:n pixelsHigh:n bitsPerSample:8
        samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
        bytesPerRow:n * 4 bitsPerPixel:32];
    if (!image.bitmapData) return self;
    for (NSInteger y = 0; y < n; ++y) {
        unsigned char *pixel = image.bitmapData + y * image.bytesPerRow;
        for (NSInteger x = 0; x < n; ++x) {
            const uint32_t rgb = mocida_native_sample(spec, (x + 0.5f) / n, (y + 0.5f) / n, 0);
            *pixel++ = (rgb >> 16) & 255;
            *pixel++ = (rgb >> 8) & 255;
            *pixel++ = rgb & 255;
            *pixel++ = 255;
        }
    }
    _tile = [[NSImage alloc] initWithSize:NSMakeSize(n, n)];
    [_tile addRepresentation:image];
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }

- (void)mouseDown:(NSEvent *)event {
    if (!customTitlebar) {
        [super mouseDown:event];
        return;
    }
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    if (point.y >= 32) {
        [super mouseDown:event];
        return;
    }
    if (event.clickCount == 2) {
        [self.window zoom:nil];
        return;
    }
    [self.window performWindowDragWithEvent:event];
}

- (void)drawRect:(NSRect)dirtyRect {
    if (!_tile) {
        [_base setFill];
        NSRectFill(dirtyRect);
        return;
    }
    [_tile drawInRect:self.bounds fromRect:NSZeroRect operation:NSCompositingOperationCopy
             fraction:1.0 respectFlipped:YES hints:@{ NSImageHintInterpolation: @(NSImageInterpolationHigh) }];
}
@end

/* Independent region raster: AppKit owns window, events and final compositing. */
@interface MocidaPortableRegionView : NSView
- (instancetype)initWithView:(const UINativeView *)view control:(const UINativeControl *)control;
@end

@implementation MocidaPortableRegionView {
    const UINativeView *_spec;
    const UINativeControl *_control;
    MocidaRegionCache _tile;
    UIMaterialPointer _light;
    NSTrackingArea *_tracking;
    BOOL _dragging;
    NSImage *_surface;
    uint64_t _uploaded;
}

- (instancetype)initWithView:(const UINativeView *)view control:(const UINativeControl *)control {
    self = [super initWithFrame:NSZeroRect];
    if (!self) return nil;
    _spec = view;
    _control = control;
    [NSWorkspace.sharedWorkspace.notificationCenter addObserver:self
        selector:@selector(accessibilityChanged:)
        name:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification object:nil];
    return self;
}

- (void)dealloc {
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
    mocida_native_region_drop(&_tile);
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isAccessibilityElement { return NO; }
- (void)accessibilityChanged:(NSNotification *)notification {
    (void)notification;
    _dragging = NO;
    _light = {};
    self.needsDisplay = YES;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    const NSRect bounds = self.bounds;
    const NSRect client = self.window.contentView.bounds;
    if (NSWidth(client) <= 0 || NSHeight(client) <= 0) return;
    MocidaRegionWindowSource source;
    const uint64_t generation = mocida_native_region_window_source(&source, _spec,
        static_cast<int>(_control - _spec->controls), NSWidth(client), NSHeight(client));
    if (!mocida_native_region_tile(&_tile, _control, _spec, _control->x, _control->y,
        NSWidth(bounds), NSHeight(bounds), self.window.backingScaleFactor,
        appkitReducesTransparency(), _light, mocida_native_region_window, &source, generation)) return;
    if (!_surface || _uploaded != _tile.revision) {
        CFDataRef bytes = CFDataCreate(kCFAllocatorDefault, (const UInt8 *)_tile.pixels,
                                      (CFIndex)_tile.width * _tile.height * 4);
        if (!bytes) return;
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(bytes);
        CGColorSpaceRef colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef bitmap = provider && colorSpace ? CGImageCreate(_tile.width, _tile.height,
            8, 32, _tile.width * 4, colorSpace,
            static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst),
            provider, NULL, true, kCGRenderingIntentDefault) : NULL;
        if (bitmap) {
            _surface = [[NSImage alloc] initWithCGImage:bitmap size:NSMakeSize(_tile.width, _tile.height)];
            _uploaded = _tile.revision;
            CGImageRelease(bitmap);
        }
        if (colorSpace) CGColorSpaceRelease(colorSpace);
        if (provider) CGDataProviderRelease(provider);
        CFRelease(bytes);
    }
    [_surface drawInRect:bounds fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
                fraction:1 respectFlipped:YES hints:nil];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = nil;
    if (_control->bold) {
        _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
            options:NSTrackingInVisibleRect | NSTrackingActiveInKeyWindow |
                    NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved
            owner:self userInfo:nil];
        [self addTrackingArea:_tracking];
    }
}

- (NSView *)hitTest:(NSPoint)point {
    if (!_control->bold || appkitReducesTransparency()) return nil;
    const NSPoint local = [self convertPoint:point fromView:self.superview];
    return mocida_native_region_hit(_control, local.x, local.y) ? [super hitTest:point] : nil;
}

- (void)applyPointer:(NSEvent *)event strength:(float)strength {
    const NSSize size = self.bounds.size;
    if (size.width <= 0 || size.height <= 0) return;
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (strength < 1.f && !mocida_native_region_hit(_control, p.x, p.y)) strength = 0.f;
    if (mocida_native_region_light(&_light, p.x / size.width, p.y / size.height, strength))
        self.needsDisplay = YES;
}
- (void)mouseEntered:(NSEvent *)event { [self applyPointer:event strength:.75f]; }
- (void)mouseMoved:(NSEvent *)event { [self applyPointer:event strength:_dragging ? 1.f : .75f]; }
- (void)mouseExited:(NSEvent *)event { if (!_dragging) [self applyPointer:event strength:0.f]; }
- (void)mouseDown:(NSEvent *)event { _dragging = YES; [self applyPointer:event strength:1.f]; }
- (void)mouseDragged:(NSEvent *)event { [self applyPointer:event strength:1.f]; }
- (void)mouseUp:(NSEvent *)event { _dragging = NO; [self applyPointer:event strength:.75f]; }
- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    self.needsDisplay = YES;
}
@end

/* A CLI host may have no NSMenu. Leave the application's menu and delegate
 * alone, but keep the usual editing shortcuts in its text fields. */
@interface MocidaShapeView : NSView
@property(nonatomic) const UINativeControl *control;
@property(nonatomic, strong) NSColor *fill;
@property(nonatomic) CGFloat radius;
@end

@implementation MocidaShapeView
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (BOOL)wantsUpdateLayer { return NO; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    if (_control->imageFit) {
        int w, h;
        uint32_t *data = mocida_native_shape_pixels(_control, self.window.backingScaleFactor, &w, &h);
        if (!data) return;
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef context = space ? CGBitmapContextCreate(data, w, h, 8, 4 * w, space,
            kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst) : NULL;
        CGImageRef image = context ? CGBitmapContextCreateImage(context) : NULL;
        if (image) {
            CGContextDrawImage(NSGraphicsContext.currentContext.CGContext, self.bounds, image);
            CGImageRelease(image);
        }
        if (context) CGContextRelease(context);
        if (space) CGColorSpaceRelease(space);
        free(data);
        return;
    }
    const CGFloat r = fmin(self.radius, fmin(NSWidth(self.bounds), NSHeight(self.bounds)) / 2);
    [self.fill setFill];
    if (r > 0) [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:r yRadius:r] fill];
    else NSRectFill(self.bounds);
}
@end

@interface MocidaCanvasView : NSView
@property(nonatomic) const UINativeView *spec;
@property(nonatomic) const UINativeCanvasBinding *binding;
@property(nonatomic, copy) void (^onFailure)(void);
@end

@implementation MocidaCanvasView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    if (!mocida_canvas_appkit(NSGraphicsContext.currentContext.CGContext, NSWidth(self.bounds),
                              NSHeight(self.bounds), self.spec, self.binding) && self.onFailure)
        self.onFailure();
}
@end

@interface MocidaMouseTarget : NSView
@property(nonatomic, copy) void (^notify)(int32_t, const char *);
@property(nonatomic) unsigned eventsMask;
@property(nonatomic) BOOL sendsCoordinates;
- (void)cancelPointer;
@end

@implementation MocidaMouseTarget {
    MocidaPointer _pointer;
    NSTrackingArea *_tracking;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
                NSTrackingEnabledDuringMouseDrag | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
          owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)sendEvents:(unsigned)events point:(NSPoint)windowPoint {
    events &= self.eventsMask;
    if (!events) return;
    NSPoint root = self.sendsCoordinates
        ? [self.window.contentView convertPoint:windowPoint fromView:nil] : NSZeroPoint;
    char data[MOCIDA_MOUSE_PAYLOAD_BYTES];
    const char *payload = mocida_mouse_payload(self.sendsCoordinates, (float)root.x, (float)root.y, data);
    for (int e = UI_NATIVE_MOUSE_CLICK; e <= UI_NATIVE_MOUSE_DRAG_END; ++e)
        if ((events & (1u << e)) && self.notify) self.notify(e, payload);
}

- (void)mouseDown:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (NSPointInRect(p, self.bounds))
        [self sendEvents:mocida_mouse_press(&_pointer, (float)p.x, (float)p.y) point:event.locationInWindow];
}

- (void)mouseUp:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [self sendEvents:mocida_mouse_release(&_pointer, NSPointInRect(p, self.bounds)) point:event.locationInWindow];
}

- (void)mouseMoved:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [self sendEvents:mocida_mouse_motion(&_pointer, (float)p.x, (float)p.y,
                                         NSPointInRect(p, self.bounds), self.eventsMask) point:event.locationInWindow];
}

- (void)cancelPointer {
    [self sendEvents:mocida_mouse_hover(&_pointer, 0) | mocida_mouse_release(&_pointer, 0) point:NSZeroPoint];
}

- (void)mouseDragged:(NSEvent *)event { [self mouseMoved:event]; }
- (void)mouseEntered:(NSEvent *)event { [self sendEvents:mocida_mouse_hover(&_pointer, 1) point:event.locationInWindow]; }
- (void)mouseExited:(NSEvent *)event { [self sendEvents:mocida_mouse_hover(&_pointer, 0) point:event.locationInWindow]; }
@end

@interface MocidaScrollDocument : NSView
@end
@implementation MocidaScrollDocument
- (BOOL)isFlipped { return YES; }
@end

@interface MocidaControlWindow : NSWindow
@end
/* The window of the view running on the main thread, for UINative_Window*. */
static __weak NSWindow *runningWindow;
/* Custom title bar and maximum size for the view about to run. */
static int maxWidth, maxHeight;
/* The running host with an onPoll callback, for UINative_RequestPoll. */
static __weak id runningPoller;
@implementation MocidaControlWindow
/* A borderless overlay (UINative_WindowSetStyle) still takes typing. */
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
- (BOOL)makeFirstResponder:(NSResponder *)responder {
    const BOOL accepted = [super makeFirstResponder:responder];
    if (accepted && [responder isKindOfClass:NSView.class]) {
        NSView *view = (NSView *)responder;
        if (view.enclosingScrollView) [view scrollRectToVisible:view.bounds];
    }
    return accepted;
}

- (BOOL)performKeyEquivalent:(NSEvent *)event {
    if (NSApp.mainMenu || !(event.modifierFlags & NSEventModifierFlagCommand) ||
        (event.modifierFlags & (NSEventModifierFlagOption | NSEventModifierFlagControl)))
        return [super performKeyEquivalent:event];
    NSString *key = event.charactersIgnoringModifiers.lowercaseString;
    if ([key isEqualToString:@"w"]) {
        [self performClose:nil];
        return YES;
    }
    SEL action = NULL;
    if ([key isEqualToString:@"a"]) action = @selector(selectAll:);
    else if ([key isEqualToString:@"x"]) action = @selector(cut:);
    else if ([key isEqualToString:@"c"]) action = @selector(copy:);
    else if ([key isEqualToString:@"v"]) action = @selector(paste:);
    if (action && [NSApp sendAction:action to:nil from:self]) return YES;
    return [super performKeyEquivalent:event];
}
@end

static NSColor *nativeColor(uint32_t rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                                green:((rgb >> 8) & 255) / 255.0
                                 blue:(rgb & 255) / 255.0 alpha:1.0];
}

/* Keep the real editors and their field editor / input method. Only panels
 * get a visual effect subview, behind all of their interactive children. */
static void styleGlassView(NSView *view, NSColor *tint, CGFloat radius, BOOL panel) {
    BOOL reduced = appkitReducesTransparency();
    view.wantsLayer = YES;
    view.layer.cornerRadius = radius;
    view.layer.masksToBounds = YES;
    view.layer.borderWidth = 1;
    view.layer.borderColor = [NSColor colorWithCalibratedWhite:1 alpha:0.38].CGColor;
    view.layer.backgroundColor = [tint colorWithAlphaComponent:reduced ? 1 : 0.78].CGColor;
    if (panel && !reduced) {
        NSVisualEffectView *glass = [[NSVisualEffectView alloc] initWithFrame:view.bounds];
        glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        glass.blendingMode = NSVisualEffectBlendingModeWithinWindow;
        glass.material = NSVisualEffectMaterialPopover;
        glass.state = NSVisualEffectStateActive;
        glass.alphaValue = 0.42;
        [view addSubview:glass positioned:NSWindowBelow relativeTo:nil];
    }
}

/* Resolve both backing edges from the same logical frame. Never scale the
 * width independently (that loses one pixel when adjacent edges round apart). */
static NSRect nativeFrame(NSView *parent, NSRect logical) {
    if (!parent.window) return logical;
    NSRect pixels = [parent convertRectToBacking:logical];
    CGFloat x = round(NSMinX(pixels)), y = round(NSMinY(pixels));
    NSRect aligned = NSMakeRect(x, y, round(NSMaxX(pixels)) - x, round(NSMaxY(pixels)) - y);
    return [parent convertRectFromBacking:aligned];
}

static constexpr CGFloat glassInsetX = 8.0, glassInsetY = 5.0;

/* A rounded fallback isn't opaque at its corners, unlike the root paint. */
@interface MocidaRoundedMaterialView : MocidaMaterialView
@end
@implementation MocidaRoundedMaterialView
- (BOOL)isOpaque { return NO; }
@end

/* The plate owns only the bounded material. The existing NSSegmentedControl
 * still owns its captions, hit targets, responder chain and accessibility. */
@interface MocidaSegmentPlate : NSView
@property(nonatomic, readonly) const char *materialName;
- (instancetype)initForControl:(NSSegmentedControl *)segments
                          spec:(const UINativeControl *)control view:(const UINativeView *)view
                          tint:(NSColor *)tint;
@end

@implementation MocidaSegmentPlate {
    NSSegmentedControl *_segments;
    NSView *_effect;
    NSView *_inside;
}

- (instancetype)initForControl:(NSSegmentedControl *)segments
                          spec:(const UINativeControl *)control view:(const UINativeView *)view
                          tint:(NSColor *)tint {
    const NSRect bounds = NSMakeRect(0, 0, control->width, control->height);
    self = [super initWithFrame:bounds];
    if (!self) return nil;
    _segments = segments;
    const BOOL reduced = appkitReducesTransparency();
    const CGFloat radius = MIN(UI_APPEARANCE_PANEL_RADIUS, NSHeight(bounds) * 0.5);
    if (!reduced && mocida_appkit_glass_available()) {
        NSView *inside = [[NSView alloc] initWithFrame:bounds];
        inside.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        _effect = mocida_appkit_make_glass(bounds, inside, radius, tint);
        if (_effect) {
            _inside = inside;
            _materialName = "NSGlassEffectView";
        }
    }
    if (!_effect) {
        UINativeView material = *view;
        material.width = control->width;
        material.height = control->height;
        material.material = UI_NATIVE_MATERIAL_GLASS;
        _effect = [[MocidaRoundedMaterialView alloc] initWithSpec:&material];
        if (!_effect) return nil;
        _effect.wantsLayer = YES;
        _effect.layer.cornerRadius = radius;
        _effect.layer.masksToBounds = YES;
        _inside = _effect;
        _materialName = reduced ? "solid-accessible" : "portable-rounded";
    }
    _effect.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [self addSubview:_effect];
    [_inside addSubview:_segments];
    [self setNeedsLayout:YES];
    return self;
}

- (void)layout {
    [super layout];
    if (!NSEqualRects(_effect.frame, self.bounds)) _effect.frame = self.bounds;
    const NSRect inset = NSInsetRect(_inside.bounds,
        MIN(glassInsetX, NSWidth(_inside.bounds) * 0.5),
        MIN(glassInsetY, NSHeight(_inside.bounds) * 0.5));
    const NSRect next = nativeFrame(_inside, inset);
    if (!NSEqualRects(next, _segments.frame)) _segments.frame = next;
}
@end

/* The AppKit switch still owns hit-testing, focus, accessibility and its
 * keyboard action. The wrapper only positions its caption and track. */
@interface MocidaToggleRow : NSView
@property(nonatomic, readonly) NSControl *toggle;
@property(nonatomic, readonly) NSTextField *caption;
- (instancetype)initWithTarget:(id)target action:(SEL)action color:(NSColor *)color;
- (void)setOn:(BOOL)on;
- (void)setCaptionText:(NSString *)text;
@end

@implementation MocidaToggleRow
- (instancetype)initWithTarget:(id)target action:(SEL)action color:(NSColor *)color {
    self = [super initWithFrame:NSZeroRect];
    if (!self) return nil;
    _caption = [NSTextField labelWithString:@""];
    _caption.lineBreakMode = NSLineBreakByTruncatingTail;
    _caption.textColor = color;
    _caption.accessibilityElement = NO;
    if (@available(macOS 10.15, *)) {
        NSSwitch *toggle = [[NSSwitch alloc] initWithFrame:NSZeroRect];
        toggle.target = target;
        toggle.action = action;
        _toggle = toggle;
    } else {
        _toggle = [NSButton checkboxWithTitle:@"" target:target action:action];
    }
    [self addSubview:_caption];
    [self addSubview:_toggle];
    return self;
}

- (NSSize)intrinsicContentSize {
    return NSMakeSize(NSViewNoIntrinsicMetric,
        MAX(_caption.intrinsicContentSize.height, _toggle.intrinsicContentSize.height));
}

- (void)layout {
    [super layout];
    const NSRect b = self.bounds;
    const CGFloat trackWidth = MIN(b.size.width, UI_APPEARANCE_SWITCH_WIDTH);
    const CGFloat trackHeight = MIN(b.size.height, MAX(UI_APPEARANCE_SWITCH_HEIGHT,
                                                     _toggle.intrinsicContentSize.height));
    const CGFloat captionHeight = MIN(b.size.height, _caption.intrinsicContentSize.height);
    _caption.frame = nativeFrame(self, NSMakeRect(0, (b.size.height - captionHeight) / 2,
        MAX(0, b.size.width - trackWidth - UI_APPEARANCE_GAP), captionHeight));
    _toggle.frame = nativeFrame(self, NSMakeRect(b.size.width - trackWidth,
        (b.size.height - trackHeight) / 2, trackWidth, trackHeight));
}

- (void)setOn:(BOOL)on {
    const NSControlStateValue state = on ? NSControlStateValueOn : NSControlStateValueOff;
    if (@available(macOS 10.15, *)) {
        ((NSSwitch *)_toggle).state = state;
    } else {
        ((NSButton *)_toggle).state = state;
    }
}

- (void)setCaptionText:(NSString *)text {
    _caption.stringValue = text;
    _toggle.accessibilityLabel = text;
}
@end

/* A retained, opaque layer composites the GPU viewport with AppKit controls.
 * It does not draw NSView contents over the swapchain or acquire the drawable. */
@interface MocidaSceneView : NSView
@end
@implementation MocidaSceneView
- (CALayer *)makeBackingLayer { return [CAMetalLayer layer]; }
- (BOOL)isOpaque { return YES; }
@end

@interface MocidaFileDropView : NSBox
@property(nonatomic, copy) BOOL (^fileDropped)(const char *);
@property(nonatomic, readonly) NSTextField *prompt;
@end

@implementation MocidaFileDropView
- (instancetype)initWithFrame:(NSRect)rect {
    self = [super initWithFrame:rect];
    if (self) {
        self.titlePosition = NSNoTitle;
        _prompt = [NSTextField labelWithString:@"Drop files here"];
        _prompt.alignment = NSTextAlignmentCenter;
        _prompt.lineBreakMode = NSLineBreakByTruncatingTail;
        _prompt.frame = self.contentView.bounds;
        _prompt.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [self.contentView addSubview:_prompt];
        [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    }
    return self;
}

- (NSArray<NSURL *> *)pathsFrom:(id<NSDraggingInfo>)drag {
    return (NSArray<NSURL *> *)[drag.draggingPasteboard readObjectsForClasses:@[NSURL.class]
        options:@{NSPasteboardURLReadingFileURLsOnlyKey:@YES}];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)drag {
    return [self pathsFrom:drag].count && (drag.draggingSourceOperationMask & NSDragOperationCopy)
        ? NSDragOperationCopy : NSDragOperationNone;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)drag {
    int processed = 0;
    BOOL accepted = NO;
    for (NSURL *url in [self pathsFrom:drag]) {
        if (++processed > MOCIDA_FILE_DROP_LIMIT) break;
        if (!url.fileURL || (url.host.length && [url.host caseInsensitiveCompare:@"localhost"] != NSOrderedSame)
            || !url.path.isAbsolutePath) continue;
        const char *path = url.path.UTF8String;
        if (!mocida_native_drop_text(path) || !self.fileDropped) continue;
        if (!self.fileDropped(path)) break;
        accepted = YES;
    }
    return accepted;
}
@end

@interface MocidaGestureView : NSView
@property(nonatomic, copy) void (^gestureEvent)(int, const char *);
- (instancetype)initWithControl:(const UINativeControl *)control;
- (void)cancelGesture;
@end

static void appkit_gesture_event(void *context, int kind, const char *text) {
    MocidaGestureView *view = (__bridge MocidaGestureView *)context;
    if (view.gestureEvent) view.gestureEvent(kind, text);
}

@implementation MocidaGestureView {
    MocidaGesture _gesture;
    const UINativeControl *_control;
    NSTimer *_holdTimer;
    NSTrackingArea *_tracking;
}

- (instancetype)initWithControl:(const UINativeControl *)control {
    self = [super initWithFrame:NSZeroRect];
    if (self) {
        _control = control;
        mocida_gesture_init(&_gesture, control);
    }
    return self;
}

- (BOOL)isFlipped { return YES; }

- (void)cancelGesture {
    [_holdTimer invalidate];
    _holdTimer = nil;
    mocida_gesture_cancel(&_gesture);
}

- (void)viewWillMoveToWindow:(NSWindow *)window {
    if (!window) [self cancelGesture];
    [super viewWillMoveToWindow:window];
}

- (void)updateTrackingAreas {
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
        owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
    [super updateTrackingAreas];
}

- (void)resetCursorRects {
    [self addCursorRect:self.bounds cursor:NSCursor.pointingHandCursor];
}

- (void)mouseDown:(NSEvent *)event {
    const NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    if (!NSPointInRect(pt, self.bounds)) return;
    [self cancelGesture];
    const uint64_t now = (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000);
    mocida_gesture_down(&_gesture, _control->x + (int)pt.x, _control->y + (int)pt.y, now);
    if (!mocida_gesture_has(&_gesture, UI_NATIVE_LONG_PRESS)) return;
    __weak MocidaGestureView *weak = self;
    _holdTimer = [NSTimer timerWithTimeInterval:_gesture.longMs / 1000.0 repeats:NO
        block:^(NSTimer *timer) {
            (void)timer;
            MocidaGestureView *view = weak;
            if (!view) return;
            view->_holdTimer = nil;
            const uint64_t due = (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000);
            mocida_gesture_hold(&view->_gesture, due, appkit_gesture_event, (__bridge void *)view);
        }];
    [NSRunLoop.currentRunLoop addTimer:_holdTimer forMode:NSModalPanelRunLoopMode];
    [NSRunLoop.currentRunLoop addTimer:_holdTimer forMode:NSDefaultRunLoopMode];
}

- (void)mouseDragged:(NSEvent *)event {
    const NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    const uint64_t now = (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000);
    mocida_gesture_move(&_gesture, _control->x + (int)pt.x, _control->y + (int)pt.y,
        NSPointInRect(pt, self.bounds), now, appkit_gesture_event, (__bridge void *)self);
}

- (void)mouseUp:(NSEvent *)event {
    [_holdTimer invalidate];
    _holdTimer = nil;
    const NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    const uint64_t now = (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000);
    mocida_gesture_up(&_gesture, _control->x + (int)pt.x, _control->y + (int)pt.y,
        NSPointInRect(pt, self.bounds), now, appkit_gesture_event, (__bridge void *)self);
}

- (void)hover:(NSEvent *)event inside:(BOOL)inside {
    const NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    const uint64_t now = (uint64_t)(NSProcessInfo.processInfo.systemUptime * 1000);
    mocida_gesture_sample(&_gesture, _control->x + (int)pt.x, _control->y + (int)pt.y, now);
    mocida_gesture_enter(&_gesture, inside, appkit_gesture_event, (__bridge void *)self);
}

- (void)mouseEntered:(NSEvent *)event { [self hover:event inside:YES]; }
- (void)mouseExited:(NSEvent *)event { [self hover:event inside:NO]; }
@end

@interface MocidaDialogPanel : NSPanel
@end
@implementation MocidaDialogPanel
- (BOOL)canBecomeKeyWindow { return YES; }
@end

@interface MocidaTextArea : NSTextView
@property(nonatomic) int32_t mocidaIndex;
@property(nonatomic, copy) void (^saveAction)(void);
@end
@implementation MocidaTextArea
- (BOOL)performKeyEquivalent:(NSEvent *)event {
    NSEventModifierFlags mask = NSEventModifierFlagCommand | NSEventModifierFlagControl |
                                NSEventModifierFlagOption | NSEventModifierFlagShift;
    NSEventModifierFlags flags = event.modifierFlags & mask;
    if (self.saveAction && self.window.firstResponder == self &&
        (flags == NSEventModifierFlagCommand || flags == NSEventModifierFlagControl) &&
        [event.charactersIgnoringModifiers.lowercaseString isEqualToString:@"s"]) {
        self.saveAction();
        return YES;
    }
    return [super performKeyEquivalent:event];
}
@end

@interface MocidaRadioOption : NSButton
@property(nonatomic, copy) void (^moveSelection)(int);
@end

@implementation MocidaRadioOption
- (void)keyDown:(NSEvent *)event {
    NSString *key = event.charactersIgnoringModifiers;
    const unichar ch = key.length == 1 ? [key characterAtIndex:0] : 0;
    if (self.moveSelection && (ch == NSLeftArrowFunctionKey || ch == NSUpArrowFunctionKey ||
                               ch == NSRightArrowFunctionKey || ch == NSDownArrowFunctionKey)) {
        self.moveSelection(ch == NSLeftArrowFunctionKey || ch == NSUpArrowFunctionKey ? -1 : 1);
        return;
    }
    [super keyDown:event];
}
@end

@interface MocidaControlHost : NSObject <NSWindowDelegate, NSTextFieldDelegate, NSTextViewDelegate, NSTabViewDelegate>
- (void)dispatchIndex:(int32_t)index value:(int32_t)value text:(const char *)text;
- (BOOL)acceptsInput:(int32_t)index;
- (BOOL)checkAssetsForView:(const UINativeView *)spec;
- (void)stop;
- (int)runView:(const UINativeView *)spec tree:(const UINativeContainerInfo *)tree
       surface:(const UINativeSurface *)surface
       canvases:(const UINativeCanvasBinding *)canvases;
- (void)canvasFailed;
- (void)moveRadioFrom:(int32_t)index step:(int)step;
@end

@implementation MocidaControlHost {
    const UINativeView *_spec;
    const UINativeContainerInfo *_tree;
    const UINativeSurface *_surface;
    BOOL _surfaceAttached, _surfaceFailed;
    const UINativeCanvasBinding *_canvases;
    BOOL _canvasFailed;
    NSWindow *_window;
    MocidaDialogPanel *_dialog;
    NSResponder *_priorModalFocus;
    int _dialogIndex;
    NSMutableArray<NSView *> *_controls;
    NSMutableDictionary<NSNumber *, MocidaSegmentPlate *> *_glassPlates;
    NSMutableDictionary<NSString *, NSImage *> *_images;
    AVURLAsset *_videoAsset;
    NSMutableDictionary<NSString *, id> *_fonts;
    BOOL _highContrast;
    BOOL _styled;
    UIAppearancePalette _palette;
    NSMutableArray<NSString *> *_modelText;
    NSSize _lastSize;
    BOOL _syncing;
    BOOL _closing, _failed;
    NSTimer *_frameTimer;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    CADisplayLink *_motionLink API_AVAILABLE(macos(14.0));
#endif
}

- (BOOL)prepareAssets {
    if (_spec->fontCount) _fonts = [NSMutableDictionary dictionaryWithCapacity:_spec->fontCount];
    for (int i = 0; i < _spec->fontCount; ++i) {
        const UINativeFont *spec = &_spec->fonts[i];
        CGFontRef face = load_native_font(spec->path);
        if (!face) return NO;
        _fonts[nativeString(spec->family)] = CFBridgingRelease(face);
    }
    uint64_t pixelsLeft = MOCIDA_IMAGE_TOTAL_PIXELS;
    for (int i = 0; i < _spec->count; ++i) {
        const UINativeControl *control = &_spec->controls[i];
        if (control->kind == UI_NATIVE_VIDEO) {
            _videoAsset = mocida_appkit_video_asset(control->assetPath);
            if (!_videoAsset) return NO;
            continue;
        }
        if (control->kind != UI_NATIVE_IMAGE) continue;
        if (!_images) _images = [NSMutableDictionary dictionary];
        NSString *key = nativeString(control->assetPath);
        if (_images[key]) continue;
        NSImage *image = load_native_image(control->assetPath, &pixelsLeft);
        if (!image) return NO;
        _images[key] = image;
    }
    return YES;
}

- (NSFont *)fontForControl:(const UINativeControl *)c widget:(NSControl *)widget {
    const CGFloat standardSize = _styled
        ? (c->kind == UI_NATIVE_BUTTON ? UI_APPEARANCE_BUTTON_SIZE : UI_APPEARANCE_LABEL_SIZE)
        : (widget.font ? widget.font.pointSize : NSFont.systemFontSize);
    const CGFloat size = c->fontSize ? c->fontSize : standardSize;
    NSString *family = nativeString(c->fontFamily);
    CGFontRef face = (__bridge CGFontRef)_fonts[family];
    if (face) {
        /* Keep the local file's actual weight and don't register it system-
         * wide or replace it with an installed font of the same family. */
        CTFontRef font = CTFontCreateWithGraphicsFont(face, size, NULL, NULL);
        if (font && c->italic && !(CTFontGetSymbolicTraits(font) & kCTFontItalicTrait)) {
            const CGAffineTransform slant = CGAffineTransformMake(1, 0, 0.21, 1, 0, 0);
            CTFontRef tilted = CTFontCreateWithGraphicsFont(face, size, &slant, NULL);
            if (tilted) {
                CFRelease(font);
                font = tilted;
            }
        }
        return CFBridgingRelease(font);
    }

    NSFont *font = nil;
    const NSFontWeight weight = c->bold ? NSFontWeightBold : NSFontWeightRegular;
    NSFontTraitMask traits = (c->bold ? NSBoldFontMask : 0) | (c->italic ? NSItalicFontMask : 0);
    NSFontManager *manager = NSFontManager.sharedFontManager;
    NSString *lower = family.lowercaseString;
    if ([lower isEqualToString:@"monospace"]) {
        if (@available(macOS 10.15, *)) font = [NSFont monospacedSystemFontOfSize:size weight:weight];
        else font = [NSFont userFixedPitchFontOfSize:size];
    } else if (family.length && ![lower isEqualToString:@"system"] && ![lower isEqualToString:@"system-ui"]) {
        if ([lower isEqualToString:@"sans-serif"] || [lower isEqualToString:@"sans"]) family = @"Helvetica";
        else if ([lower isEqualToString:@"serif"]) family = @"Times";
        font = [manager fontWithFamily:family traits:traits weight:(c->bold ? 9 : 5) size:size]
               ?: [NSFont fontWithName:family size:size];
        if (!font) return nil;
    }
    if (!font) font = [NSFont systemFontOfSize:size weight:weight];
    if (c->italic) font = [manager convertFont:font toHaveTrait:NSItalicFontMask] ?: font;
    return font;
}

- (NSView *)createControl:(const UINativeControl *)control index:(int)index {
    switch (control->kind) {
    case UI_NATIVE_SURFACE: {
        MocidaSceneView *view = [[MocidaSceneView alloc] initWithFrame:NSZeroRect];
        view.wantsLayer = YES;
        return view;
    }
    case UI_NATIVE_TEXT: {
        NSTextField *label = [NSTextField labelWithString:@""];
        label.alignment = control->value & UI_NATIVE_TEXT_CENTER ? NSTextAlignmentCenter :
            control->value & UI_NATIVE_TEXT_RIGHT ? NSTextAlignmentRight : NSTextAlignmentLeft;
        BOOL wrap = (control->value & UI_NATIVE_TEXT_WORD_WRAP) != 0;
        [(NSCell *)label.cell setUsesSingleLineMode:!wrap];
        label.maximumNumberOfLines = wrap ? 0 : 1;
        label.lineBreakMode = wrap ? NSLineBreakByWordWrapping : NSLineBreakByTruncatingTail;
        uint32_t rgb = _styled ? _palette.ink :
            ((_spec->flags & UI_NATIVE_DARK) ? 0xf2f5fau : 0x172130u);
        if (control->textColor && !_highContrast) rgb = control->textColor;
        label.textColor = nativeColor(rgb);
        return label;
    }
    case UI_NATIVE_LINK: {
        NSButton *link = [NSButton buttonWithTitle:@"" target:self action:@selector(activate:)];
        link.bordered = NO;
        link.alignment = NSTextAlignmentLeft;
        link.accessibilityRole = NSAccessibilityLinkRole;
        return link;
    }
    case UI_NATIVE_BUTTON: {
        NSButton *button = [NSButton buttonWithTitle:@"" target:self action:@selector(activate:)];
        if (@available(macOS 10.12, *)) {
            if (_styled) button.bezelColor = nativeColor(_palette.accent);
        }
        return button;
    }
    case UI_NATIVE_TOGGLE: {
        uint32_t rgb = _styled ? _palette.ink :
            ((_spec->flags & UI_NATIVE_DARK) ? 0xf2f5fau : 0x172130u);
        return [[MocidaToggleRow alloc] initWithTarget:self action:@selector(activate:)
                                              color:nativeColor(rgb)];
    }
    case UI_NATIVE_SCROLL: {
        NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
        scroll.borderType = NSNoBorder;
        scroll.drawsBackground = NO;
        const int axes = mocida_native_scroll_axes(control);
        scroll.hasVerticalScroller = (axes & UI_NATIVE_SCROLL_VERTICAL) != 0;
        scroll.hasHorizontalScroller = (axes & UI_NATIVE_SCROLL_HORIZONTAL) != 0;
        scroll.autohidesScrollers = YES;
        scroll.scrollerStyle = NSScrollerStyleOverlay;
        scroll.documentView = [[MocidaScrollDocument alloc] initWithFrame:NSZeroRect];
        return scroll;
    }
    case UI_NATIVE_SEGMENTED:
    case UI_NATIVE_SEGMENTED_SYSTEM_GLASS: {
        NSSegmentedControl *segments = [[NSSegmentedControl alloc] initWithFrame:NSZeroRect];
        segments.segmentCount = _tree[index].itemCount;
        segments.trackingMode = NSSegmentSwitchTrackingSelectOne;
        if (@available(macOS 10.13, *))
            segments.segmentDistribution = NSSegmentDistributionFillEqually;
        for (int j = 0; j < _tree[index].itemCount; ++j)
            [segments setLabel:nativeString(_tree[index].items[j]) forSegment:j];
        segments.target = self;
        segments.action = @selector(activate:);
        return segments;
    }
    case UI_NATIVE_TABS:
    case UI_NATIVE_TABS_DYNAMIC: {
        NSTabView *tabs = [[NSTabView alloc] initWithFrame:NSZeroRect];
        tabs.tabViewType = NSTopTabsBezelBorder;
        tabs.allowsTruncatedLabels = YES;
        for (int j = 0; j < _tree[index].itemCount; ++j) {
            NSTabViewItem *item = [[NSTabViewItem alloc] initWithIdentifier:@(j)];
            item.label = nativeString(_tree[index].items[j]);
            item.view = [[NSView alloc] initWithFrame:NSZeroRect];
            [tabs addTabViewItem:item];
        }
        tabs.delegate = self;
        return tabs;
    }
    case UI_NATIVE_POPUP: {
        MocidaScrollDocument *card = [[MocidaScrollDocument alloc] initWithFrame:NSZeroRect];
        card.wantsLayer = YES;
        if (_styled) styleGlassView(card, nativeColor(control->textColor), UI_APPEARANCE_PANEL_RADIUS, YES);
        else card.layer.backgroundColor = nativeColor(control->textColor).CGColor;
        return card;
    }
    case UI_NATIVE_SPINNER: {
        NSProgressIndicator *spinner = [[NSProgressIndicator alloc]
            initWithFrame:NSMakeRect(0, 0, control->width, control->height)];
        spinner.style = NSProgressIndicatorStyleSpinning;
        spinner.indeterminate = YES;
        spinner.controlSize = control->height < 32 ? NSControlSizeSmall : NSControlSizeRegular;
        [spinner startAnimation:nil];
        return spinner;
    }
    case UI_NATIVE_PROGRESS:
        return [[MocidaProgressIndicator alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
    case UI_NATIVE_RADIO: {
        MocidaRadioOption *radio = [[MocidaRadioOption alloc] initWithFrame:NSZeroRect];
        const BOOL link = (control->maximum & UI_NATIVE_RADIO_LINK) != 0;
        [radio setButtonType:link ? NSButtonTypePushOnPushOff : NSButtonTypeRadio];
        if (link) radio.accessibilityRole = NSAccessibilityRadioButtonRole;
        radio.target = self;
        radio.action = @selector(activate:);
        radio.allowsMixedState = NO;
        radio.enabled = !(control->maximum & UI_NATIVE_RADIO_DISABLED);
        __weak MocidaControlHost *owner = self;
        radio.moveSelection = ^(int step) { [owner moveRadioFrom:index step:step]; };
        return radio;
    }
    case UI_NATIVE_CHECKBOX: {
        NSButton *checkbox = [NSButton checkboxWithTitle:@"" target:self action:@selector(activate:)];
        checkbox.allowsMixedState = NO;
        return checkbox;
    }
    case UI_NATIVE_CANVAS: {
        MocidaCanvasView *canvas = [[MocidaCanvasView alloc] initWithFrame:NSZeroRect];
        canvas.spec = _spec;
        canvas.binding = &_canvases[index];
        __weak MocidaControlHost *host = self;
        canvas.onFailure = ^{ [host canvasFailed]; };
        return canvas;
    }
    case UI_NATIVE_RECTANGLE: {
        MocidaShapeView *shape = [[MocidaShapeView alloc] initWithFrame:NSZeroRect];
        shape.control = control;
        shape.fill = nativeColor(control->textColor);
        shape.radius = control->minimum;
        return shape;
    }
    case UI_NATIVE_MOUSE_AREA: {
        MocidaMouseTarget *area = [[MocidaMouseTarget alloc] initWithFrame:NSZeroRect];
        __weak MocidaControlHost *host = self;
        area.eventsMask = mocida_mouse_mask(control);
        area.sendsCoordinates = control->value == UI_NATIVE_MOUSE_COORDINATES;
        area.notify = ^(int32_t event, const char *payload) { [host dispatchIndex:index value:event text:payload]; };
        return area;
    }
    case UI_NATIVE_MATERIAL_REGION:
        return [[MocidaPortableRegionView alloc] initWithView:_spec control:control];
    case UI_NATIVE_VIDEO:
        return mocida_appkit_video_new(_videoAsset, control,
            !(_spec->flags & (UI_NATIVE_PROBE | UI_NATIVE_HIDDEN)));
    case UI_NATIVE_IMAGE:
        return [[MocidaImageView alloc] initWithImage:_images[nativeString(control->assetPath)]
                                                 fit:control->imageFit];
    case UI_NATIVE_SLIDER: {
        NSSlider *slider = [NSSlider sliderWithValue:control->value minValue:control->minimum
                                           maxValue:control->maximum target:self action:@selector(activate:)];
        slider.continuous = YES;
        if (@available(macOS 12.0, *)) {
            if (_styled) slider.trackFillColor = nativeColor(_palette.accent);
        }
        return slider;
    }
    case UI_NATIVE_FILE_DROP: {
        MocidaFileDropView *view = [[MocidaFileDropView alloc] initWithFrame:NSZeroRect];
        __weak MocidaControlHost *weak = self;
        view.fileDropped = ^BOOL(const char *text) {
            MocidaControlHost *host = weak;
            if (!host || host->_closing || host->_syncing || ![host acceptsInput:index]) return NO;
            [host dispatchIndex:index value:1 text:text];
            return YES;
        };
        return view;
    }
#ifdef MOCIDA_NATIVE_WEBVIEW_APPKIT
    case UI_NATIVE_WEBVIEW: {
        __weak MocidaControlHost *weak = self;
        return mocida_appkit_webview_create(control->text, ^(const char *title) {
            MocidaControlHost *host = weak;
            if (host && !(host->_spec->flags & UI_NATIVE_PROBE) && !host->_syncing && !host->_closing)
                [host dispatchIndex:index value:1 text:title];
        });
    }
#endif
    case UI_NATIVE_GESTURE: {
        MocidaGestureView *view = [[MocidaGestureView alloc] initWithControl:control];
        __weak MocidaControlHost *weak = self;
        view.gestureEvent = ^(int kind, const char *text) {
            MocidaControlHost *host = weak;
            if (host && !host->_syncing && !host->_closing)
                [host dispatchIndex:index value:kind text:text];
        };
        return view;
    }
    case UI_NATIVE_DIALOG: {
        const NSRect rect = NSMakeRect(0, 0, control->width, control->height);
        _dialog = [[MocidaDialogPanel alloc]
            initWithContentRect:rect
            styleMask:NSWindowStyleMaskTitled
            backing:NSBackingStoreBuffered
            defer:NO];
        if (!_dialog) return nil;
        _dialog.title = nativeString(control->text);
        _dialog.releasedWhenClosed = NO;
        _dialog.worksWhenModal = YES;
        _dialog.contentView = [[MocidaScrollDocument alloc] initWithFrame:rect];
        if (_styled) styleGlassView(_dialog.contentView, nativeColor(_palette.surface), 0, YES);
        _dialog.autorecalculatesKeyViewLoop = YES;
        return _dialog.contentView;
    }
    case UI_NATIVE_TEXTAREA: {
        const BOOL wrap = control->value == UI_NATIVE_TEXTAREA_WRAP;
        const NSRect box = NSMakeRect(0, 0, control->width, control->height);
        NSScrollView *area = [[NSScrollView alloc] initWithFrame:box];
        area.borderType = NSBezelBorder;
        area.hasVerticalScroller = YES;
        area.hasHorizontalScroller = !wrap;
        area.autohidesScrollers = YES;
        MocidaTextArea *input = [[MocidaTextArea alloc] initWithFrame:box];
        input.mocidaIndex = index;
        if (control->maximum) {
            __weak MocidaControlHost *host = self;
            input.saveAction = ^{ [host dispatchIndex:index value:1 text:NULL]; };
        }
        input.richText = NO;
        input.importsGraphics = NO;
        input.allowsUndo = YES;
        input.automaticQuoteSubstitutionEnabled = NO;
        input.automaticDashSubstitutionEnabled = NO;
        input.automaticTextReplacementEnabled = NO;
        input.verticallyResizable = YES;
        input.horizontallyResizable = !wrap;
        input.autoresizingMask = wrap ? NSViewWidthSizable : NSViewNotSizable;
        input.maxSize = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
        input.textContainer.containerSize = NSMakeSize(wrap ? control->width : CGFLOAT_MAX, CGFLOAT_MAX);
        input.textContainer.widthTracksTextView = wrap;
        input.font = [NSFont systemFontOfSize:NSFont.systemFontSize];
        input.delegate = self;
        if (_styled) {
            area.borderType = NSNoBorder;
            area.drawsBackground = NO;
            area.contentView.drawsBackground = NO;
            input.drawsBackground = NO;
            input.textColor = nativeColor(_palette.ink);
            input.insertionPointColor = input.textColor;
            input.textContainerInset = NSMakeSize(5, 6);
            styleGlassView(area, nativeColor(_palette.surface), UI_APPEARANCE_CONTROL_RADIUS, NO);
        }
        area.documentView = input;
        return area;
    }
    case UI_NATIVE_INPUT: {
        NSTextField *input = control->value ? [[NSSecureTextField alloc] initWithFrame:NSZeroRect]
                                            : [[NSTextField alloc] initWithFrame:NSZeroRect];
        if (control->assetPath) input.placeholderString = nativeString(control->assetPath);
        input.delegate = self;
        [(NSCell *)input.cell setUsesSingleLineMode:YES];
        if (_styled) {
            input.bezeled = NO;
            input.bordered = NO;
            input.drawsBackground = NO;
            input.textColor = nativeColor(_palette.ink);
            styleGlassView(input, nativeColor(_palette.surface), UI_APPEARANCE_CONTROL_RADIUS, NO);
        }
        return input;
    }
    default:
        return nil;
    }
}

- (NSView *)parentForControl:(int)index {
    const int parent = _tree ? _tree[index].parent : -1;
    if (parent < 0) return _window.contentView;
    if (parent == _dialogIndex) return _dialog.contentView;
    if (_spec->controls[parent].kind == UI_NATIVE_POPUP) return _controls[parent];
    return ((NSScrollView *)_controls[parent]).documentView;
}

- (BOOL)dialogOpen {
    return _dialogIndex >= 0 && _spec->controls[_dialogIndex].value != 0;
}

- (BOOL)acceptsInput:(int32_t)index {
    if (_spec->controls[index].kind == UI_NATIVE_BUTTON && _spec->controls[index].value) return NO;
    if (mocida_native_hidden_popup(_spec, _tree, index)) return NO;
    return _dialogIndex < 0 || (_tree[index].parent == _dialogIndex) == [self dialogOpen];
}

- (void)positionModal {
    if (!_dialog) return;
    const UINativeControl *c = &_spec->controls[_dialogIndex];
    const NSRect content = [_window contentRectForFrameRect:_window.frame];
    const NSRect frame = [_dialog frameRectForContentRect:NSMakeRect(
        NSMinX(content) + c->x, NSMaxY(content) - c->y - c->height, c->width, c->height)];
    if (!NSEqualRects(frame, _dialog.frame)) [_dialog setFrame:frame display:_dialog.visible];
}

- (void)syncModal {
    if (!_dialog || _closing) return;
    const BOOL showing = [self dialogOpen] && _window.visible;
    if (showing && !_dialog.visible) {
        _priorModalFocus = _window.firstResponder;
        _window.ignoresMouseEvents = YES;
        [self positionModal];
        [_window addChildWindow:_dialog ordered:NSWindowAbove];
        [_dialog makeKeyAndOrderFront:nil];
        [_dialog selectNextKeyView:nil];
    } else if (!showing && _dialog.visible) {
        [_window removeChildWindow:_dialog];
        [_dialog orderOut:nil];
        _window.ignoresMouseEvents = NO;
        [_window makeKeyWindow];
        if (_priorModalFocus) [_window makeFirstResponder:_priorModalFocus];
        _priorModalFocus = nil;
    }
}

- (void)syncControls {
    _syncing = YES;
    for (int i = 0; i < _spec->count; ++i) {
        const UINativeControl *c = &_spec->controls[i];
        NSView *view = _controls[i];
        if (c->kind == UI_NATIVE_DIALOG) {
            [self positionModal];
            continue;
        }
        NSRect rect = nativeFrame([self parentForControl:i], NSMakeRect(c->x, c->y, c->width, c->height));
        if (c->kind == UI_NATIVE_MATERIAL_REGION) {
            if (!NSEqualRects(rect, view.frame)) view.frame = rect;
            view.needsDisplay = YES;
            continue;
        }
        if (c->kind == UI_NATIVE_SEGMENTED_SYSTEM_GLASS) {
            MocidaSegmentPlate *plate = _glassPlates[@(i)];
            if (!NSEqualRects(rect, plate.frame)) {
                plate.frame = rect;
                [plate setNeedsLayout:YES];
            }
            [plate layoutSubtreeIfNeeded];
        }
        if (c->kind == UI_NATIVE_SCROLL) {
            NSScrollView *scroll = (NSScrollView *)view;
            if (!NSEqualRects(rect, scroll.frame)) scroll.frame = rect;
            NSClipView *clip = scroll.contentView;
            const int axes = mocida_native_scroll_axes(c);
            const NSRect document = NSMakeRect(0, 0,
                fmax(NSWidth(clip.bounds), axes & UI_NATIVE_SCROLL_HORIZONTAL ? c->minimum : 0),
                fmax(NSHeight(clip.bounds), axes & UI_NATIVE_SCROLL_VERTICAL ? _tree[i].contentHeight : 0));
            if (!NSEqualRects(document, scroll.documentView.frame)) {
                scroll.documentView.frame = document;
                const NSPoint offset = [clip constrainBoundsRect:clip.bounds].origin;
                [clip scrollToPoint:offset];
                [scroll reflectScrolledClipView:clip];
            }
            continue;
        }
        if (mocida_native_is_tabs(c->kind)) {
            NSTabView *tabs = (NSTabView *)view;
            if (c->kind == UI_NATIVE_TABS_DYNAMIC) {
                const UINativeContainerInfo *info = &_tree[i];
                if (!mocida_native_valid_tabs(c, info)) {
                    _failed = YES;
                    break;
                }
                while (tabs.numberOfTabViewItems > info->itemCount)
                    [tabs removeTabViewItem:[tabs tabViewItemAtIndex:tabs.numberOfTabViewItems - 1]];
                for (int j = 0; j < info->itemCount; ++j) {
                    NSTabViewItem *item = j < tabs.numberOfTabViewItems ? [tabs tabViewItemAtIndex:j] : nil;
                    if (item) {
                        NSString *name = nativeString(info->items[j]);
                        if (![item.label isEqualToString:name]) item.label = name;
                    } else {
                        item = [[NSTabViewItem alloc] initWithIdentifier:@(j)];
                        item.label = nativeString(info->items[j]);
                        item.view = [[NSView alloc] initWithFrame:NSZeroRect];
                        [tabs addTabViewItem:item];
                    }
                }
            }
            if (!NSEqualRects(rect, tabs.frame)) tabs.frame = rect;
            const NSInteger selected = [tabs indexOfTabViewItem:tabs.selectedTabViewItem];
            if (c->value >= 0 && c->value < _tree[i].itemCount && selected != c->value)
                [tabs selectTabViewItemAtIndex:c->value];
            continue;
        }
        if (c->kind == UI_NATIVE_PROGRESS) {
            MocidaProgressIndicator *progress = (MocidaProgressIndicator *)view;
            [progress applyAuthoredFrame:rect];
            const double fraction = fmax(0.0, fmin(1.0, ((double)c->value - c->minimum) /
                                                  ((double)c->maximum - c->minimum)));
            if (progress.minValue != 0.0) progress.minValue = 0.0;
            if (progress.maxValue != 1.0) progress.maxValue = 1.0;
            if (progress.doubleValue != fraction) progress.doubleValue = fraction;
        } else if (c->kind != UI_NATIVE_SEGMENTED_SYSTEM_GLASS && !NSEqualRects(rect, view.frame)) {
            view.frame = rect;
        }
        if (c->kind == UI_NATIVE_POPUP) {
            view.hidden = c->value == 0;
            continue;
        }
        if (c->kind == UI_NATIVE_SPINNER || c->kind == UI_NATIVE_SURFACE) continue;
        if (c->kind == UI_NATIVE_CANVAS) {
            [view setNeedsDisplay:YES];
            continue;
        }
        if (c->kind == UI_NATIVE_RECTANGLE || c->kind == UI_NATIVE_MOUSE_AREA) continue;
        if (c->kind == UI_NATIVE_IMAGE || c->kind == UI_NATIVE_PROGRESS) {
            NSString *label = nativeString(c->text);
            if (![_modelText[i] isEqualToString:label]) {
                _modelText[i] = label;
                view.accessibilityLabel = label;
            }
            continue;
        }
        if (c->kind == UI_NATIVE_TOGGLE) {
            MocidaToggleRow *row = (MocidaToggleRow *)view;
            [row setOn:c->value != 0];
            NSString *text = nativeString(c->text);
            if (![_modelText[i] isEqualToString:text]) {
                _modelText[i] = text;
                [row setCaptionText:text];
            }
            [row setNeedsLayout:YES];
            continue;
        }
        if (c->kind == UI_NATIVE_TEXTAREA) {
            MocidaTextArea *input = (MocidaTextArea *)((NSScrollView *)view).documentView;
            NSString *text = nativeString(c->text);
            if (![_modelText[i] isEqualToString:text]) {
                _modelText[i] = text;
                if (![input.string isEqualToString:text]) input.string = text;
            }
            continue;
        }
        if (c->kind == UI_NATIVE_FILE_DROP) {
            NSString *label = nativeString(c->text);
            ((MocidaFileDropView *)view).prompt.stringValue = label.length ? label : @"Drop files here";
            continue;
        }
        if (c->kind == UI_NATIVE_GESTURE || c->kind == UI_NATIVE_WEBVIEW) continue;
        NSControl *widget = (NSControl *)view;
        if (c->kind == UI_NATIVE_BUTTON) widget.enabled = !c->value;
        if (mocida_native_is_segmented(c->kind)) {
            NSSegmentedControl *segments = (NSSegmentedControl *)widget;
            if (c->value >= 0 && c->value < segments.segmentCount && segments.selectedSegment != c->value)
                segments.selectedSegment = c->value;
            continue;
        }
        if (c->kind == UI_NATIVE_CHECKBOX || c->kind == UI_NATIVE_RADIO)
            ((NSButton *)widget).state = c->value ? NSControlStateValueOn : NSControlStateValueOff;
        if (c->kind == UI_NATIVE_SLIDER) {
            NSSlider *slider = (NSSlider *)widget;
            if (slider.minValue != c->minimum) slider.minValue = c->minimum;
            if (slider.maxValue != c->maximum) slider.maxValue = c->maximum;
            if (slider.integerValue != c->value) slider.integerValue = c->value;
        }

        /* A caller may reuse its UTF-8 buffer. Compare the copied string,
         * not its address, and leave an unmodified field's caret alone. */
        NSString *text = nativeString(c->text);
        if ([_modelText[i] isEqualToString:text]) continue;
        _modelText[i] = text;
        if (c->kind == UI_NATIVE_LINK) {
            NSButton *link = (NSButton *)widget;
            link.attributedTitle = [[NSAttributedString alloc] initWithString:text attributes:@{
                NSForegroundColorAttributeName: NSColor.linkColor,
                NSFontAttributeName: link.font ?: [NSFont systemFontOfSize:UI_APPEARANCE_LABEL_SIZE],
                NSUnderlineStyleAttributeName: @(NSUnderlineStyleSingle)
            }];
            link.accessibilityLabel = text;
        } else if (c->kind == UI_NATIVE_BUTTON) {
            NSButton *button = (NSButton *)widget;
            button.title = text;
            if (_styled) {
                NSMutableParagraphStyle *paragraph = [[NSMutableParagraphStyle alloc] init];
                paragraph.alignment = NSTextAlignmentCenter;
                paragraph.lineBreakMode = NSLineBreakByTruncatingTail;
                button.attributedTitle = [[NSAttributedString alloc] initWithString:text attributes:@{
                    NSForegroundColorAttributeName: nativeColor(_palette.onAccent),
                    NSFontAttributeName: button.font ?: [NSFont systemFontOfSize:UI_APPEARANCE_BUTTON_SIZE],
                    NSParagraphStyleAttributeName: paragraph
                }];
            }
        } else if (c->kind == UI_NATIVE_CHECKBOX || c->kind == UI_NATIVE_RADIO) {
            ((NSButton *)widget).title = text;
        } else if (c->kind == UI_NATIVE_SLIDER)
            widget.accessibilityLabel = text;
        else if (![widget.stringValue isEqualToString:text])
            widget.stringValue = text;
    }
    if (!_failed) [self syncModal];
    _syncing = NO;
}

- (BOOL)resizeSurface {
    if (!_surfaceAttached) return YES;
    NSView *viewport = _controls[_surface->index];
    NSSize pixels = [viewport convertRectToBacking:viewport.bounds].size;
    return _surface->onSize(_surface->userData, (uint32_t)llround(pixels.width),
                                              (uint32_t)llround(pixels.height));
}

- (void)refreshSurface {
    if (!_closing && ![self resizeSurface]) {
        _surfaceFailed = YES;
        [self stop];
    }
}

- (void)layoutContent {
    NSSize size = _window.contentView.bounds.size;
    if (_closing || NSEqualSizes(size, _lastSize)) return;
    _lastSize = size;
    if (_spec->onLayout)
        _spec->onLayout(_spec->userData, (int32_t)size.width, (int32_t)size.height);
    [self syncControls];
    [self refreshSurface];
}

- (void)windowDidResize:(NSNotification *)notification {
    (void)notification;
    [self layoutContent];
}

- (void)windowDidChangeBackingProperties:(NSNotification *)notification {
    (void)notification;
    if (!_closing) [self syncControls];
    [self refreshSurface];
}

- (void)windowDidChangeOcclusionState:(NSNotification *)notification {
    (void)notification;
    if (_window.occlusionState & NSWindowOcclusionStateVisible) [self refreshSurface];
}

- (void)stop {
    _closing = YES;
    if (_spec->flags & UI_NATIVE_PROBE) return;
    if (_spec->flags & UI_NATIVE_HIDDEN) {
        NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                                      modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                                            subtype:0 data1:0 data2:0];
        [NSApp postEvent:wake atStart:YES];
    } else if (NSApp.modalWindow == _window) [NSApp stopModal];
}

- (void)windowDidResignKey:(NSNotification *)notification {
    if (_closing) return;
    for (NSView *view in _controls) {
        if (notification.object == _window && [view isKindOfClass:MocidaMouseTarget.class])
            [(MocidaMouseTarget *)view cancelPointer];
        if ([view isKindOfClass:MocidaGestureView.class])
            [(MocidaGestureView *)view cancelGesture];
    }
}

- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    [self stop];
}

- (void)poll:(NSTimer *)timer {
    (void)timer;
    if (_closing) return;
    int result = _spec->onPoll(_spec->userData);
    if (result == UI_NATIVE_SIGNAL_REDRAW || result == UI_NATIVE_CANVAS_REDRAW) [self syncControls];
    else if (result) [self stop];
    [self keepMoving];
}

/* Asks for the next frame while a composed view is in motion: 1 animates the whole frame;
 * 2 only advances moving pictures, at their slower pace. */
- (void)keepMoving {
    if (_closing || _spec->count < 1 || !_spec->onEvent) return;
    const UINativeControl *c = &_spec->controls[0];
    if (c->kind != UI_NATIVE_CANVAS || c->minimum != 1) return;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    if (@available(macOS 14.0, *)) {
        // The view's display link follows it across screens and refresh rates.
        if (c->value == 1 && !_motionLink) {
            _motionLink = [_window.contentView displayLinkWithTarget:self selector:@selector(nextFrame:)];
            [_motionLink addToRunLoop:NSRunLoop.currentRunLoop forMode:NSRunLoopCommonModes];
            [_motionLink addToRunLoop:NSRunLoop.currentRunLoop forMode:NSModalPanelRunLoopMode];
        }
        if (_motionLink) {
            _motionLink.paused = c->value != 1;
            if (c->value == 1) {
                [_frameTimer invalidate];
                _frameTimer = nil;
                return;
            }
        }
    }
#endif
    if (!c->value || _frameTimer) return;
    _frameTimer = [NSTimer timerWithTimeInterval:(c->value == 2 ? 0.04 : 0.016) target:self
                                        selector:@selector(nextFrame:) userInfo:nil repeats:NO];
    [NSRunLoop.currentRunLoop addTimer:_frameTimer forMode:NSRunLoopCommonModes];
    [NSRunLoop.currentRunLoop addTimer:_frameTimer forMode:NSModalPanelRunLoopMode];
}

- (void)nextFrame:(id)sender {
    if (sender == _frameTimer) _frameTimer = nil;
    if (_closing || _syncing || !_window.visible) return;
    if (_spec->onEvent(_spec->userData, 0, 10, NULL)) {
        [self stop];
        return;
    }
    if (_closing) return;
    [self syncControls];
    if (_failed) [self stop];
    else [self keepMoving];
}

- (void)windowDidBecomeKey:(NSNotification *)notification {
    (void)notification;
    [self syncModal];
}

- (void)windowDidMove:(NSNotification *)notification {
    (void)notification;
    [self positionModal];
}

- (void)dispatchIndex:(int32_t)index value:(int32_t)value text:(const char *)text {
    if (_closing || _syncing || ![self acceptsInput:index]) return;
    if (_spec->onEvent && _spec->onEvent(_spec->userData, index, value, text))
        [self stop];
    else if (!_closing) {
        [self syncControls];
        if (_failed) [self stop];
        else [self refreshSurface];
        [self keepMoving];
    }
}

- (void)tabView:(NSTabView *)tabs didSelectTabViewItem:(NSTabViewItem *)item {
    if (_closing || _syncing || !item) return;
    const NSUInteger index = [_controls indexOfObjectIdenticalTo:tabs];
    if (index == NSNotFound || ![self acceptsInput:(int32_t)index]) return;
    const NSInteger selected = [tabs indexOfTabViewItem:item];
    UINativeControl *control = &_spec->controls[index];
    if (selected < 0 || selected >= _tree[index].itemCount || control->value == selected) return;
    control->value = (int32_t)selected;
    [self dispatchIndex:(int32_t)index value:control->value text:NULL];
}

- (void)moveRadioFrom:(int32_t)index step:(int)step {
    if (_closing || _syncing || ![self acceptsInput:index]) return;
    const int next = mocida_native_step_radio(_spec, index, step);
    if (next == index || !mocida_native_select_radio(_spec, next)) return;
    [self dispatchIndex:next value:1 text:NULL];
    if (!_closing && _spec->controls[next].value)
        [_window makeFirstResponder:_controls[next]];
}

- (void)activate:(NSControl *)widget {
    if (_closing || _syncing) return;
    const int32_t index = (int32_t)widget.tag;
    if (![self acceptsInput:index]) return;
    UINativeControl *c = &_spec->controls[index];
    int32_t value = 0;
    const char *text = NULL;
    if (c->kind == UI_NATIVE_TOGGLE) {
        NSControlStateValue state;
        if (@available(macOS 10.15, *)) state = ((NSSwitch *)widget).state;
        else state = ((NSButton *)widget).state;
        value = c->value = (state == NSControlStateValueOn);
    } else if (mocida_native_is_segmented(c->kind)) {
        NSSegmentedControl *segments = (NSSegmentedControl *)widget;
        const NSInteger selected = segments.selectedSegment;
        if (selected < 0 || selected >= segments.segmentCount || c->value == selected) return;
        value = c->value = (int32_t)selected;
    } else if (c->kind == UI_NATIVE_LINK) {
        if (c->assetPath && !(_spec->flags & (UI_NATIVE_PROBE | UI_NATIVE_HIDDEN))) {
            NSURL *url = [NSURL URLWithString:nativeString(c->assetPath)];
            if (url) [NSWorkspace.sharedWorkspace openURL:url];
        }
        value = 1;
    } else if (c->kind == UI_NATIVE_RADIO) {
        if (!mocida_native_select_radio(_spec, index)) {
            [self syncControls];
            return;
        }
        value = 1;
    } else if (c->kind == UI_NATIVE_CHECKBOX) {
        value = c->value = (((NSButton *)widget).state == NSControlStateValueOn);
    } else if (c->kind == UI_NATIVE_SLIDER)
        value = c->value = (int32_t)widget.integerValue;
    else if (c->kind == UI_NATIVE_INPUT)
        text = widget.stringValue.UTF8String;
    else value = 1;

    [self dispatchIndex:index value:value text:text];
}

- (BOOL)control:(NSControl *)control textView:(NSTextView *)view doCommandBySelector:(SEL)selector {
    (void)view;
    int32_t i = (int32_t)control.tag;
    if (selector != @selector(insertNewline:) || i < 0 || i >= _spec->count ||
        _spec->controls[i].kind != UI_NATIVE_INPUT || !_spec->controls[i].maximum) return NO;
    [self dispatchIndex:i value:1 text:NULL];
    return YES;
}

- (void)textDidChange:(NSNotification *)notification {
    if (_closing || _syncing || ![notification.object isKindOfClass:MocidaTextArea.class]) return;
    MocidaTextArea *input = (MocidaTextArea *)notification.object;
    NSString *text = input.string;
    if ([text containsString:@"\r"]) {
        text = [[text stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"]
            stringByReplacingOccurrencesOfString:@"\r" withString:@"\n"];
    }
    [self dispatchIndex:input.mocidaIndex value:0 text:text.UTF8String];
}

- (void)controlTextDidChange:(NSNotification *)notification {
    [self activate:(NSTextField *)notification.object];
}

- (BOOL)checkAssetsForView:(const UINativeView *)spec {
    _spec = spec;
    if (![self prepareAssets]) return NO;
    for (int i = 0; i < spec->count; ++i) {
        const UINativeControl *control = &spec->controls[i];
        if (control->fontFamily && control->kind != UI_NATIVE_SLIDER && control->kind != UI_NATIVE_IMAGE &&
            ![self fontForControl:control widget:nil]) return NO;
    }
    return YES;
}

- (void)canvasFailed {
    if (_canvasFailed) return;
    _canvasFailed = YES;
    // Stop the loop; the caller closes the window after drawRect unwinds.
    [self stop];
}

- (int)runView:(const UINativeView *)spec tree:(const UINativeContainerInfo *)tree
       surface:(const UINativeSurface *)surface
       canvases:(const UINativeCanvasBinding *)canvases {
    _spec = spec;
    _tree = tree;
    _surface = surface;
    _canvases = canvases;
    _dialogIndex = -1;
    for (int i = 0; i < spec->count; ++i)
        if (spec->controls[i].kind == UI_NATIVE_DIALOG) _dialogIndex = i;
    _syncing = YES;
    if (![self prepareAssets]) return UI_NATIVE_UNAVAILABLE;
    _highContrast = NSWorkspace.sharedWorkspace.accessibilityDisplayShouldIncreaseContrast;
    _styled = !_highContrast && !UIAppearance_UsesSystem();
    _palette = UIAppearance_GetPalette((spec->flags & UI_NATIVE_DARK) != 0);
    NSWindowStyleMask mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable;
    if (customTitlebar) mask |= NSWindowStyleMaskFullSizeContentView;
    _window = [[MocidaControlWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, spec->width, spec->height)
        styleMask:mask
        backing:NSBackingStoreBuffered defer:NO];
    if (!_window) return UI_NATIVE_UNAVAILABLE;
    runningWindow = _window;
    _window.releasedWhenClosed = NO;
    _window.contentMinSize = NSMakeSize(spec->minWidth, spec->minHeight);
    if (maxWidth || maxHeight)
        _window.contentMaxSize = NSMakeSize(maxWidth ? maxWidth : 100000, maxHeight ? maxHeight : 100000);
    if (customTitlebar) {
        _window.titlebarAppearsTransparent = YES;
        _window.titleVisibility = NSWindowTitleHidden;
        _window.movableByWindowBackground = NO;
        [[_window standardWindowButton:NSWindowCloseButton] setHidden:YES];
        [[_window standardWindowButton:NSWindowMiniaturizeButton] setHidden:YES];
        [[_window standardWindowButton:NSWindowZoomButton] setHidden:YES];
    }
    _window.title = nativeString(spec->title);
    if (@available(macOS 10.14, *)) {
        _window.appearance = [NSAppearance appearanceNamed:
            (spec->flags & UI_NATIVE_DARK) ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    }
    _window.contentView = [[MocidaMaterialView alloc] initWithSpec:spec];
    _controls = [NSMutableArray arrayWithCapacity:spec->count];
    _modelText = [NSMutableArray arrayWithCapacity:spec->count];
    NSButton *firstButton = nil;
    for (int i = 0; i < spec->count; ++i) {
        const UINativeControl *c = &spec->controls[i];
        NSView *widget = [self createControl:c index:i];
        if (!widget) {
            [_window close];
            return UI_NATIVE_UNAVAILABLE;
        }
        if (c->kind == UI_NATIVE_TOGGLE) {
            MocidaToggleRow *row = (MocidaToggleRow *)widget;
            row.toggle.tag = i;
            if (_styled) row.caption.font = [NSFont systemFontOfSize:UI_APPEARANCE_LABEL_SIZE];
        } else if (c->kind != UI_NATIVE_IMAGE && c->kind != UI_NATIVE_VIDEO && c->kind != UI_NATIVE_PROGRESS &&
                   c->kind != UI_NATIVE_POPUP && c->kind != UI_NATIVE_SPINNER &&
                   c->kind != UI_NATIVE_MATERIAL_REGION &&
                   c->kind != UI_NATIVE_SCROLL && !mocida_native_is_tabs(c->kind) &&
                   c->kind != UI_NATIVE_SURFACE && c->kind != UI_NATIVE_TEXTAREA && c->kind != UI_NATIVE_DIALOG &&
                   c->kind != UI_NATIVE_RECTANGLE && c->kind != UI_NATIVE_MOUSE_AREA &&
                   c->kind != UI_NATIVE_CANVAS && c->kind != UI_NATIVE_GESTURE &&
                   c->kind != UI_NATIVE_FILE_DROP && c->kind != UI_NATIVE_WEBVIEW) {
            NSControl *control = (NSControl *)widget;
            control.tag = i;
            if ([control isKindOfClass:NSButton.class])
                control.lineBreakMode = NSLineBreakByTruncatingTail;
            if (c->kind != UI_NATIVE_SLIDER && (_styled || c->fontSize || c->bold || c->italic || c->fontFamily)) {
                NSFont *font = [self fontForControl:c widget:control];
                if (!font) {
                    [_window close];
                    return UI_NATIVE_UNAVAILABLE;
                }
                control.font = font;
            }
        }
        [_controls addObject:widget];
        [_modelText addObject:@""];
        if (!firstButton && c->kind == UI_NATIVE_BUTTON && [self acceptsInput:i])
            firstButton = (NSButton *)widget;
    }
    /* Preserve the caller's stable indices and sibling order in the key loop. */
    for (int i = 0; i < spec->count; ++i) {
        NSView *child = _controls[i];
        const UINativeControl *control = &spec->controls[i];
        if (control->kind == UI_NATIVE_SEGMENTED_SYSTEM_GLASS) {
            MocidaSegmentPlate *plate = [[MocidaSegmentPlate alloc]
                initForControl:(NSSegmentedControl *)child spec:control view:spec
                tint:nativeColor(_palette.accent)];
            if (!plate) {
                [_window close];
                return UI_NATIVE_UNAVAILABLE;
            }
            if (!_glassPlates) _glassPlates = [NSMutableDictionary dictionary];
            _glassPlates[@(i)] = plate;
            child = plate;
            if (spec->flags & UI_NATIVE_PROBE)
                fprintf(stderr, "Mocida AppKit surface %d: %s\n", i, plate.materialName);
        }
        if (control->kind != UI_NATIVE_DIALOG)
            [[self parentForControl:i] addSubview:child];
    }
    _window.autorecalculatesKeyViewLoop = YES;

    /* Reject a clipped native control before notifying the caller. Long
     * labels truncate within their assigned width; vertical clipping loses
     * entire text rows or the clickable bezel. */
    [self syncControls];
    for (int i = 0; i < spec->count; ++i) {
        const UINativeControl *control = &spec->controls[i];
        if (control->kind == UI_NATIVE_PROGRESS) continue; /* fitted above */
        if (mocida_native_is_tabs(control->kind)) {
            const NSSize minimum = ((NSTabView *)_controls[i]).minimumSize;
            if (minimum.width > control->width || minimum.height > control->height) {
                if (spec->flags & UI_NATIVE_PROBE)
                    fprintf(stderr, "Mocida AppKit: tabs %d require %.1f × %.1f DIP; supplied %d × %d DIP\n",
                            i, (double)minimum.width, (double)minimum.height,
                            (int)control->width, (int)control->height);
                [_window close];
                return UI_NATIVE_UNAVAILABLE;
            }
        }
        const CGFloat needed = _controls[i].intrinsicContentSize.height +
            (control->kind == UI_NATIVE_SEGMENTED_SYSTEM_GLASS ? 2 * glassInsetY : 0);
        if (needed > control->height) {
            if (spec->flags & UI_NATIVE_PROBE)
                fprintf(stderr, "Mocida AppKit: control %d kind %d requires %.1f DIP; supplied %d DIP\n",
                        i, (int)control->kind, (double)needed, (int)control->height);
            [_window close];
            return UI_NATIVE_UNAVAILABLE;
        }
    }
    if (_surface) {
        NSView *viewport = _controls[_surface->index];
        CALayer *layer = viewport.layer;
        if (![layer isKindOfClass:CAMetalLayer.class] ||
            !_surface->onAttach(_surface->userData, UI_NATIVE_SURFACE_METAL_LAYER, (__bridge void *)layer)) {
            [_window close];
            return UI_NATIVE_UNAVAILABLE;
        }
        _surfaceAttached = YES;
        if (![self resizeSurface]) {
            _surface->onDetach(_surface->userData);
            _surfaceAttached = NO;
            [_window close];
            return UI_NATIVE_UNAVAILABLE;
        }
    }
    [self layoutContent];
    if (spec->flags & UI_NATIVE_PROBE) {
        [firstButton performClick:nil];
    } else if (!_closing) {
        _window.delegate = self;
        const BOOL hidden = (spec->flags & UI_NATIVE_HIDDEN) != 0;
        if (!hidden) [_window center];
        NSTimer *watcher = nil;
        if (spec->onPoll) {
            watcher = [NSTimer timerWithTimeInterval:0.2 target:self selector:@selector(poll:)
                                           userInfo:nil repeats:YES];
            [NSRunLoop.currentRunLoop addTimer:watcher
                                        forMode:(hidden ? NSDefaultRunLoopMode : NSModalPanelRunLoopMode)];
            runningPoller = self;
        }
        if (hidden) {
            /* Dispatch real events, so the window takes input once the app shows it. */
            while (!_closing) {
                @autoreleasepool {
                    NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                        untilDate:NSDate.distantFuture
                                                           inMode:NSDefaultRunLoopMode
                                                          dequeue:YES];
                    if (event) [NSApp sendEvent:event];
                }
            }
        } else {
            [NSApp runModalForWindow:_window];
        }
        [watcher invalidate];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
        if (@available(macOS 14.0, *)) {
            [_motionLink invalidate];
            _motionLink = nil;
        }
#endif
        [_frameTimer invalidate];
        _frameTimer = nil;
    }
    _closing = YES;
    if (runningWindow == _window) runningWindow = nil;
    if (runningPoller == self) runningPoller = nil;
    if (_dialog) {
        if (_dialog.parentWindow) [_window removeChildWindow:_dialog];
        [_dialog close];
    }
    _window.delegate = nil;
    if (_surfaceAttached) {
        _surface->onDetach(_surface->userData);
        _surfaceAttached = NO;
    }
    [_window close];
    return (_surfaceFailed || _failed || _canvasFailed) ? UI_NATIVE_ERROR : UI_NATIVE_COMPLETE;
}
@end

extern "C" int mocida_native_check_assets(const UINativeView *view) {
    if (![NSThread isMainThread]) return 0;
    @autoreleasepool {
        MocidaControlHost *host = [[MocidaControlHost alloc] init];
        return [host checkAssetsForView:view];
    }
}

static BOOL needsLaunch;
static BOOL accessoryApp;

/* Desktop coordinates put the origin at the top-left of the primary screen
 * (the one with the menu bar); Cocoa puts it at the bottom-left. */
static CGFloat primaryTop(void) {
    NSArray<NSScreen *> *screens = NSScreen.screens;
    return screens.count ? NSMaxY(screens[0].frame) : 0;
}

static UINativeRect desktopRect(NSRect r) {
    return (UINativeRect){(int32_t)lround(NSMinX(r)), (int32_t)lround(primaryTop() - NSMaxY(r)),
                          (int32_t)lround(NSWidth(r)), (int32_t)lround(NSHeight(r))};
}

static NSRect cocoaRect(const UINativeRect *r) {
    return NSMakeRect(r->x, primaryTop() - r->y - r->height, r->width, r->height);
}

static NSWindow *activeWindow(void) {
    return [NSThread isMainThread] ? runningWindow : nil;
}

extern "C" uintptr_t UINative_WindowHandle(void) {
    return (uintptr_t)(__bridge void *)activeWindow();
}

extern "C" int UINative_WindowContentRect(UINativeRect *rect) {
    NSWindow *window = activeWindow();
    if (!rect || !window) return 0;
    const NSRect frame = window.frame;
    const NSRect content = [window contentRectForFrameRect:frame];
    const CGFloat s = window.backingScaleFactor;
    *rect = (UINativeRect){(int32_t)lround((NSMinX(content) - NSMinX(frame)) * s),
                           (int32_t)lround((NSMaxY(frame) - NSMaxY(content)) * s),
                           (int32_t)lround(NSWidth(content) * s), (int32_t)lround(NSHeight(content) * s)};
    return 1;
}

extern "C" void UINative_RequestPoll(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        id host = runningPoller;
        if (host) [host poll:nil];
    });
}

extern "C" int UINative_WindowFrame(UINativeRect *frame) {
    NSWindow *window = activeWindow();
    if (!frame || !window) return 0;
    *frame = desktopRect(window.frame);
    return 1;
}

extern "C" int UINative_WindowSetFrame(const UINativeRect *frame) {
    NSWindow *window = activeWindow();
    if (!frame || !window || frame->width < 1 || frame->height < 1) return 0;
    window.contentMinSize = NSMakeSize(1, 1);
    [window setFrame:cocoaRect(frame) display:YES];
    return 1;
}

extern "C" void UINative_WindowOptions(int32_t custom, int32_t width, int32_t height) {
    customTitlebar = custom != 0;
    maxWidth = width > 0 && width <= 32767 ? width : 0;
    maxHeight = height > 0 && height <= 32767 ? height : 0;
}

extern "C" void UINative_WindowCommand(int32_t command) {
    NSWindow *window = activeWindow();
    if (!window) return;
    if (command == UI_NATIVE_WINDOW_MINIMIZE) [window miniaturize:nil];
    else if (command == UI_NATIVE_WINDOW_MAXIMIZE) [window zoom:nil];
    else if (command == UI_NATIVE_WINDOW_CLOSE) [window performClose:nil];
}

extern "C" int UINative_WindowSetStyle(uint32_t flags) {
    NSWindow *window = activeWindow();
    if (!window || (flags & ~UI_NATIVE_WINDOW_STYLE_MASK)) return 0;
    const NSRect frame = window.frame;
    if (flags & UI_NATIVE_WINDOW_UNDECORATED) {
        window.styleMask = NSWindowStyleMaskBorderless | NSWindowStyleMaskResizable;
    } else if (customTitlebar) {
        window.styleMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                           NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable |
                           NSWindowStyleMaskFullSizeContentView;
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
    } else {
        window.styleMask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                           NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable;
    }
    [window setFrame:frame display:YES];
    const BOOL topmost = (flags & UI_NATIVE_WINDOW_TOPMOST) != 0;
    window.level = topmost ? NSStatusWindowLevel : NSNormalWindowLevel;
    window.collectionBehavior = topmost
        ? NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
          NSWindowCollectionBehaviorIgnoresCycle
        : NSWindowCollectionBehaviorDefault;
    window.hidesOnDeactivate = NO;
    accessoryApp = (flags & UI_NATIVE_WINDOW_NO_TASKBAR) != 0;
    if (NSApp.activationPolicy != NSApplicationActivationPolicyProhibited)
        [NSApp setActivationPolicy:accessoryApp ? NSApplicationActivationPolicyAccessory
                                                : NSApplicationActivationPolicyRegular];
    return 1;
}

static int glassSeeThrough;
static int glassFollow, glassNeed;
static int glassX, glassY, glassW, glassH;
static uint64_t glassGen;
static uint32_t *glassPixels;
static int deskX, deskY, deskW, deskH;
static void (*glassNotify)(void);
static pthread_mutex_t glassLock = PTHREAD_MUTEX_INITIALIZER;

extern "C" int UINative_HotkeyPressed(void) { return 0; }

extern "C" int UINative_WindowSeeThrough(int32_t on) {
    NSWindow *window = activeWindow();
    if (!window) return 0;
    glassSeeThrough = on != 0;
    window.opaque = on == 0;
    window.backgroundColor = on ? NSColor.clearColor : NSColor.windowBackgroundColor;
    window.hasShadow = on == 0;
    [window.contentView setNeedsDisplay:YES];
    return 1;
}

// Consumes a retained image on the UI thread. Never publish an old capture
// after the window moved, or after desktop following stopped.
static uint64_t glassRequest;
static bool glassPending;

static void glass_publish(CGImageRef image, CGRect rect, uint64_t request) {
    if (request != glassRequest) {
        if (image) CGImageRelease(image);
        return;
    }
    glassPending = false;
    if (!glassFollow || !CGRectEqualToRect(rect, CGRectMake(deskX, deskY, deskW, deskH))) {
        if (image) CGImageRelease(image);
        if (glassFollow) UINative_RequestPoll();
        return;
    }
    glassNeed = 0;
    if (!image) return;
    const size_t width = CGImageGetWidth(image);
    const size_t height = CGImageGetHeight(image);
    if (width < 1 || height < 1 || width > 8192 || height > 8192) {
        CGImageRelease(image);
        return;
    }
    uint32_t *raw = (uint32_t *)calloc(width * height, sizeof(uint32_t));
    uint32_t *packed = (uint32_t *)malloc(width * height * sizeof(uint32_t));
    if (!raw || !packed) {
        free(raw);
        free(packed);
        CGImageRelease(image);
        return;
    }
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(raw, width, height, 8, width * 4, space,
        kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGColorSpaceRelease(space);
    if (!ctx) {
        free(raw);
        free(packed);
        CGImageRelease(image);
        return;
    }
    CGContextDrawImage(ctx, CGRectMake(0, 0, width, height), image);
    CGContextRelease(ctx);
    CGImageRelease(image);
    for (size_t i = 0; i < width * height; i++) {
        const unsigned char *p = (const unsigned char *)&raw[i];
        packed[i] = ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
    }
    free(raw);
    pthread_mutex_lock(&glassLock);
    free(glassPixels);
    glassPixels = packed;
    glassX = deskX;
    glassY = deskY;
    glassW = (int)width;
    glassH = (int)height;
    glassGen++;
    glassNeed = 0;
    pthread_mutex_unlock(&glassLock);
    if (glassNotify) glassNotify();
    UINative_RequestPoll();
}

// ScreenCaptureKit delivers its callbacks on a private queue. Do not wait
// for a screenshot in the AppKit event loop, or capture the glass itself.
static void glass_capture(void) {
    if (glassPending || !glassFollow || deskW < 1 || deskH < 1 || deskW > 8192 || deskH > 8192) return;
    if (@available(macOS 10.15, *)) {
        if (!CGPreflightScreenCaptureAccess() && !CGRequestScreenCaptureAccess()) {
            glassNeed = 0;
            return;
        }
    }
    const CGRect rect = CGRectMake(deskX, deskY, deskW, deskH);
    const uint64_t request = ++glassRequest;
    const CGWindowID selfID = runningWindow ? (CGWindowID)runningWindow.windowNumber : kCGNullWindowID;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    if (@available(macOS 14.0, *)) {
        glassPending = true;
        void (^finish)(CGImageRef) = ^(CGImageRef image) {
            CGImageRef owned = image ? CGImageRetain(image) : NULL;
            dispatch_async(dispatch_get_main_queue(), ^{
                glass_publish(owned, rect, request);
            });
        };
        [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:YES
            completionHandler:^(SCShareableContent *content, NSError *error) {
                if (!content || error) { finish(NULL); return; }
                SCDisplay *screen = nil;
                CGFloat largest = 0;
                for (SCDisplay *candidate in content.displays) {
                    const CGRect overlap = CGRectIntersection(candidate.frame, rect);
                    if (CGRectIsEmpty(overlap)) continue;
                    const CGFloat area = overlap.size.width * overlap.size.height;
                    if (area > largest) {
                        screen = candidate;
                        largest = area;
                    }
                }
                if (!screen) { finish(NULL); return; }
                NSMutableArray<SCWindow *> *exclude = [NSMutableArray array];
                for (SCWindow *window in content.windows) {
                    if (window.windowID == selfID) [exclude addObject:window];
                }
                SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:screen excludingWindows:exclude];
                SCStreamConfiguration *config = [SCStreamConfiguration new];
                config.showsCursor = NO;
                config.width = (size_t)rect.size.width;
                config.height = (size_t)rect.size.height;
                config.sourceRect = CGRectOffset(rect, -screen.frame.origin.x, -screen.frame.origin.y);
                [SCScreenshotManager captureImageWithFilter:filter configuration:config
                    completionHandler:^(CGImageRef image, NSError *failure) {
                        finish(failure ? NULL : image);
                    }];
            }];
        return;
    }
#endif
#if __MAC_OS_X_VERSION_MAX_ALLOWED < 150000
    glass_publish(CGWindowListCreateImage(rect,
        selfID ? kCGWindowListOptionOnScreenBelowWindow : kCGWindowListOptionOnScreenOnly,
        selfID, kCGWindowImageNominalResolution), rect, request);
#else
    // On an older runtime with a modern SDK, keep the system visual effect.
    glassNeed = 0;
#endif
}

extern "C" void UINative_DesktopFollow(void) {
    glassFollow = 1;
    glassNeed = 1;
    glass_capture();
}
extern "C" void UINative_DesktopStop(void) {
    ++glassRequest;
    glassPending = false;
    glassFollow = 0;
    glassNeed = 0;
    pthread_mutex_lock(&glassLock);
    free(glassPixels);
    glassPixels = NULL;
    glassW = glassH = 0;
    pthread_mutex_unlock(&glassLock);
}
extern "C" void UINative_DesktopNotify(void (*changed)(void)) { glassNotify = changed; }
extern "C" void UINative_DesktopSetWindow(int32_t x, int32_t y, int32_t width, int32_t height) {
    if (x != deskX || y != deskY || width != deskW || height != deskH) glassNeed = 1;
    deskX = x;
    deskY = y;
    deskW = width;
    deskH = height;
}
extern "C" void UINative_DesktopPump(void) {
    if (glassFollow && glassNeed) glass_capture();
}
extern "C" int UINative_DesktopNeedBehind(void) { return glassSeeThrough && glassNeed; }
extern "C" int UINative_DesktopCopy(int32_t *x, int32_t *y, int32_t *width, int32_t *height,
                                    uint64_t *generation, uint32_t *pixels, int32_t capacity) {
    pthread_mutex_lock(&glassLock);
    int ok = glassPixels && glassW > 0 && glassH > 0;
    if (x) *x = glassX;
    if (y) *y = glassY;
    if (width) *width = glassW;
    if (height) *height = glassH;
    if (generation) *generation = glassGen;
    if (ok && pixels) {
        if (capacity < glassW * glassH) ok = 0;
        else memcpy(pixels, glassPixels, (size_t)glassW * (size_t)glassH * sizeof(uint32_t));
    }
    pthread_mutex_unlock(&glassLock);
    return ok;
}

extern "C" int UINative_WindowShow(int32_t visible, int32_t activate) {
    NSWindow *window = activeWindow();
    if (!window) return 0;
    if (!visible) {
        [window orderOut:nil];
        return 1;
    }
    /* A view started hidden runs without a launched, UI-capable application. */
    if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited)
        [NSApp setActivationPolicy:accessoryApp ? NSApplicationActivationPolicyAccessory
                                                : NSApplicationActivationPolicyRegular];
    if (needsLaunch) {
        [NSApp finishLaunching];
        needsLaunch = NO;
    }
    if (activate) {
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyAndOrderFront:nil];
    } else {
        [window orderFrontRegardless];
    }
    return 1;
}

extern "C" int UINative_WindowVisible(void) {
    NSWindow *window = activeWindow();
    return window && window.visible;
}

extern "C" int UINative_WindowActive(void) {
    NSWindow *window = activeWindow();
    return window && window.keyWindow && NSApp.active;
}

extern "C" int UINative_CursorPosition(int32_t *x, int32_t *y) {
    if (!x || !y || !NSScreen.screens.count) return 0;
    const NSPoint p = NSEvent.mouseLocation;
    *x = (int32_t)lround(p.x);
    *y = (int32_t)lround(primaryTop() - p.y);
    return 1;
}

extern "C" int32_t UINative_MonitorCount(void) {
    return (int32_t)NSScreen.screens.count;
}

extern "C" int UINative_Monitor(int32_t index, UINativeRect *work, UINativeRect *bounds, int32_t *primary) {
    NSArray<NSScreen *> *screens = NSScreen.screens;
    if (index < 0 || (NSUInteger)index >= screens.count) return 0;
    NSScreen *screen = screens[(NSUInteger)index];
    if (work) *work = desktopRect(screen.visibleFrame);
    if (bounds) *bounds = desktopRect(screen.frame);
    if (primary) *primary = index == 0;
    return 1;
}

extern "C" int32_t UINative_MonitorAt(int32_t x, int32_t y) {
    NSArray<NSScreen *> *screens = NSScreen.screens;
    const NSPoint p = NSMakePoint(x, primaryTop() - y);
    int32_t nearest = -1;
    CGFloat best = CGFLOAT_MAX;
    for (NSUInteger i = 0; i < screens.count; ++i) {
        const NSRect f = screens[i].frame;
        if (NSPointInRect(p, f)) return (int32_t)i;
        const CGFloat dx = MAX(0, MAX(NSMinX(f) - p.x, p.x - NSMaxX(f)));
        const CGFloat dy = MAX(0, MAX(NSMinY(f) - p.y, p.y - NSMaxY(f)));
        if (dx * dx + dy * dy < best) {
            best = dx * dx + dy * dy;
            nearest = (int32_t)i;
        }
    }
    return nearest;
}

extern "C" uint32_t UINative_ContentScalePercent(void) {
    NSWindow *window = activeWindow();
    NSScreen *screen = window.screen ?: NSScreen.mainScreen;
    const CGFloat scale = window ? window.backingScaleFactor : (screen ? screen.backingScaleFactor : 1.0);
    return (uint32_t)lround(MAX(1.0, scale) * 100.0);
}

extern "C" int mocida_native_platform_run(const UINativeView *view, const UINativeContainerInfo *tree,
                               const UINativeSurface *surface,
                               const UINativeCanvasBinding *canvases) {
    if (![NSThread isMainThread]) return UI_NATIVE_UNAVAILABLE;
    @autoreleasepool {
        if (!NSApp) {
            [NSApplication sharedApplication];
            needsLaunch = YES;
        }
        if (!NSApp) return UI_NATIVE_UNAVAILABLE;
        if (!(view->flags & (UI_NATIVE_PROBE | UI_NATIVE_HIDDEN))) {
            if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited)
                [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
            if (needsLaunch) {
                [NSApp finishLaunching];
                needsLaunch = NO;
            }
        }
        MocidaControlHost *host = [[MocidaControlHost alloc] init];
        return [host runView:view tree:tree surface:surface canvases:canvases];
    }
}
