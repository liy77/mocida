/* AppKit host for the desktop control ABI. Windows, controls, text editing,
 * accessibility, and event delivery are all native; no SDL event bridge. */
#import <Cocoa/Cocoa.h>

#include "platform.h"

static NSString *nativeString(const char *text) {
    return text ? ([NSString stringWithUTF8String:text] ?: @"") : @"";
}

@interface MocidaMaterialView : NSView
- (instancetype)initWithSpec:(const UINativeView *)spec;
@end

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
    NSWorkspace *workspace = NSWorkspace.sharedWorkspace;
    if (!spec->material || mocida_native_reduce() ||
        workspace.accessibilityDisplayShouldReduceTransparency ||
        workspace.accessibilityDisplayShouldIncreaseContrast) return self;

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

/* A CLI host may have no NSMenu. Leave the application's menu and delegate
 * alone, but keep the usual editing shortcuts in its text fields. */
@interface MocidaControlWindow : NSWindow
@end
@implementation MocidaControlWindow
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

@interface MocidaControlHost : NSObject <NSWindowDelegate, NSTextFieldDelegate>
- (int)runView:(const UINativeView *)spec;
@end

@implementation MocidaControlHost {
    const UINativeView *_spec;
    NSWindow *_window;
    NSMutableArray<NSControl *> *_controls;
    NSMutableArray<NSString *> *_modelText;
    NSSize _lastSize;
    BOOL _syncing;
    BOOL _closing;
}

- (NSControl *)createControl:(const UINativeControl *)control {
    switch (control->kind) {
    case UI_NATIVE_TEXT: {
        NSTextField *label = [NSTextField labelWithString:@""];
        label.lineBreakMode = NSLineBreakByTruncatingTail;
        label.textColor = (_spec->flags & UI_NATIVE_DARK) ? NSColor.whiteColor : NSColor.blackColor;
        return label;
    }
    case UI_NATIVE_BUTTON:
        return [NSButton buttonWithTitle:@"" target:self action:@selector(activate:)];
    case UI_NATIVE_TOGGLE:
        return [NSButton checkboxWithTitle:@"" target:self action:@selector(activate:)];
    case UI_NATIVE_SLIDER: {
        NSSlider *slider = [NSSlider sliderWithValue:control->value minValue:control->minimum
                                           maxValue:control->maximum target:self action:@selector(activate:)];
        slider.continuous = YES;
        return slider;
    }
    case UI_NATIVE_INPUT: {
        NSTextField *input = [[NSTextField alloc] initWithFrame:NSZeroRect];
        input.delegate = self;
        [(NSCell *)input.cell setUsesSingleLineMode:YES];
        return input;
    }
    default:
        return nil;
    }
}

- (void)syncControls {
    _syncing = YES;
    for (int i = 0; i < _spec->count; ++i) {
        const UINativeControl *c = &_spec->controls[i];
        NSControl *widget = _controls[i];
        NSRect rect = NSMakeRect(c->x, c->y, c->width, c->height);
        if (!NSEqualRects(rect, widget.frame)) widget.frame = rect;
        if (c->kind == UI_NATIVE_TOGGLE) {
            NSButton *toggle = (NSButton *)widget;
            toggle.state = c->value ? NSControlStateValueOn : NSControlStateValueOff;
        } else if (c->kind == UI_NATIVE_SLIDER) {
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
        if (c->kind == UI_NATIVE_BUTTON || c->kind == UI_NATIVE_TOGGLE)
            ((NSButton *)widget).title = text;
        else if (c->kind == UI_NATIVE_SLIDER)
            widget.accessibilityLabel = text;
        else if (![widget.stringValue isEqualToString:text])
            widget.stringValue = text;
    }
    _syncing = NO;
}

- (void)layoutContent {
    NSSize size = _window.contentView.bounds.size;
    if (_closing || NSEqualSizes(size, _lastSize)) return;
    _lastSize = size;
    if (_spec->onLayout)
        _spec->onLayout(_spec->userData, (int32_t)size.width, (int32_t)size.height);
    [self syncControls];
}

- (void)windowDidResize:(NSNotification *)notification {
    (void)notification;
    [self layoutContent];
}

- (void)stop {
    _closing = YES;
    if (_spec->flags & UI_NATIVE_PROBE) return;
    if (_spec->flags & UI_NATIVE_HIDDEN) CFRunLoopStop(CFRunLoopGetMain());
    else if (NSApp.modalWindow == _window) [NSApp stopModal];
}

- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    [self stop];
}

- (void)poll:(NSTimer *)timer {
    (void)timer;
    if (!_closing && _spec->onPoll(_spec->userData)) [self stop];
}

- (void)activate:(NSControl *)widget {
    if (_closing || _syncing) return;
    const int32_t index = (int32_t)widget.tag;
    UINativeControl *c = &_spec->controls[index];
    int32_t value = 0;
    const char *text = NULL;
    if (c->kind == UI_NATIVE_TOGGLE)
        value = c->value = (((NSButton *)widget).state == NSControlStateValueOn);
    else if (c->kind == UI_NATIVE_SLIDER)
        value = c->value = (int32_t)widget.integerValue;
    else if (c->kind == UI_NATIVE_INPUT)
        text = widget.stringValue.UTF8String;
    else value = 1;

    if (_spec->onEvent && _spec->onEvent(_spec->userData, index, value, text))
        [self stop];
    else if (!_closing)
        [self syncControls];
}

- (void)controlTextDidChange:(NSNotification *)notification {
    [self activate:(NSTextField *)notification.object];
}

- (int)runView:(const UINativeView *)spec {
    _spec = spec;
    _window = [[MocidaControlWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, spec->width, spec->height)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                  NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
        backing:NSBackingStoreBuffered defer:NO];
    if (!_window) return UI_NATIVE_UNAVAILABLE;
    _window.releasedWhenClosed = NO;
    _window.contentMinSize = NSMakeSize(spec->minWidth, spec->minHeight);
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
        NSControl *widget = [self createControl:c];
        if (!widget) {
            [_window close];
            return UI_NATIVE_UNAVAILABLE;
        }
        widget.tag = i;
        if ([widget isKindOfClass:NSButton.class])
            widget.lineBreakMode = NSLineBreakByTruncatingTail;
        if (c->fontSize || c->bold) {
            widget.font = [NSFont systemFontOfSize:(c->fontSize ? c->fontSize : NSFont.systemFontSize)
                                           weight:(c->bold ? NSFontWeightSemibold : NSFontWeightRegular)];
        }
        [_window.contentView addSubview:widget];
        [_controls addObject:widget];
        [_modelText addObject:@""];
        if (!firstButton && c->kind == UI_NATIVE_BUTTON) firstButton = (NSButton *)widget;
    }
    /* Reject a clipped native control before notifying the caller. Long
     * labels truncate within their assigned width; vertical clipping loses
     * entire text rows or the clickable bezel. */
    [self syncControls];
    for (int i = 0; i < spec->count; ++i) {
        if (_controls[i].intrinsicContentSize.height > spec->controls[i].height) {
            [_window close];
            return UI_NATIVE_UNAVAILABLE;
        }
    }
    [self layoutContent];
    if (spec->flags & UI_NATIVE_PROBE) {
        [firstButton performClick:nil];
    } else {
        _window.delegate = self;
        const BOOL hidden = (spec->flags & UI_NATIVE_HIDDEN) != 0;
        if (!hidden) [_window center];
        NSTimer *watcher = nil;
        if (spec->onPoll) {
            watcher = [NSTimer timerWithTimeInterval:0.2 target:self selector:@selector(poll:)
                                           userInfo:nil repeats:YES];
            [NSRunLoop.currentRunLoop addTimer:watcher
                                        forMode:(hidden ? NSDefaultRunLoopMode : NSModalPanelRunLoopMode)];
        }
        if (hidden) CFRunLoopRun();
        else [NSApp runModalForWindow:_window];
        [watcher invalidate];
    }
    _closing = YES;
    _window.delegate = nil;
    [_window close];
    return UI_NATIVE_COMPLETE;
}
@end

extern "C" int mocida_native_platform_run(const UINativeView *view) {
    if (![NSThread isMainThread]) return UI_NATIVE_UNAVAILABLE;
    @autoreleasepool {
        static BOOL needsLaunch;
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
        return [host runView:view];
    }
}
