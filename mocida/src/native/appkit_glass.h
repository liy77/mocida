#pragma once

// Private ObjC++ construction shared by the AppKit host and its probe.
// It never changes OS preferences. The host calls this only when its
// currently observed accessibility policy permits the material.
#import <AppKit/AppKit.h>
#if __has_include(<AppKit/NSGlassEffectView.h>)
#import <AppKit/NSGlassEffectView.h>
#define MOCIDA_HAS_APPKIT_GLASS 1
#endif

static inline bool mocida_appkit_glass_available() {
#if MOCIDA_HAS_APPKIT_GLASS
    if (@available(macOS 26.0, *)) return NSGlassEffectView.class != Nil;
#endif
    return false;
}

static inline NSView *mocida_appkit_make_glass(NSRect bounds, NSView *inside,
                                               CGFloat radius, NSColor *tint) {
#if MOCIDA_HAS_APPKIT_GLASS
    if (@available(macOS 26.0, *)) {
        NSGlassEffectView *glass = [[NSGlassEffectView alloc] initWithFrame:bounds];
        glass.style = NSGlassEffectViewStyleRegular;
        glass.cornerRadius = radius;
        glass.tintColor = [tint colorWithAlphaComponent:0.14];
        glass.contentView = inside;
        return glass;
    }
#else
    (void)bounds;
    (void)inside;
    (void)radius;
    (void)tint;
#endif
    return nil;
}
