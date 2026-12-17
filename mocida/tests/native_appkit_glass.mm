#import <Cocoa/Cocoa.h>
#if __has_include(<AppKit/NSGlassEffectView.h>)
#import <AppKit/NSGlassEffectView.h>
#define MOCIDA_TEST_APPKIT_GLASS 1
#endif

#include <uikit/appearance.h>
#include <uikit/native.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr char title[] = "Mocida AppKit material control probe";
struct Probe {
    bool expectSystem;
    int actions = 0, buttons = 0;
    bool verified = false;
};

bool check(bool condition, const char *description) {
    if (!condition) std::fprintf(stderr, "AppKit Glass probe: %s\n", description);
    return condition;
}

NSView *findControl(NSView *node, Class kind, NSInteger tag) {
    if ([node isKindOfClass:kind] && [(NSControl *)node tag] == tag) return node;
    for (NSView *child in node.subviews)
        if (auto result = findControl(child, kind, tag)) return result;
    return nil;
}

NSView *findAncestor(NSView *view, Class kind) {
    if (!kind) return nil;
    for (NSView *ancestor = view.superview; ancestor; ancestor = ancestor.superview)
        if ([ancestor isKindOfClass:kind]) return ancestor;
    return nil;
}

bool nativeProperties(NSView *effect, NSSegmentedControl *segments) {
#if MOCIDA_TEST_APPKIT_GLASS
    if (@available(macOS 26.0, *)) {
        if (![effect isKindOfClass:NSGlassEffectView.class]) return false;
        NSGlassEffectView *glass = (NSGlassEffectView *)effect;
        auto tint = [glass.tintColor colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        return glass.contentView && [segments isDescendantOf:glass.contentView] &&
               glass.style == NSGlassEffectViewStyleRegular &&
               std::abs(glass.cornerRadius - UI_APPEARANCE_PANEL_RADIUS) < 0.05 &&
               tint && std::abs(tint.alphaComponent - 0.14) < 0.01;
    }
#endif
    (void)effect;
    (void)segments;
    return false;
}

int event(void *opaque, int32_t index, int32_t value, const char *) {
    auto& state = *static_cast<Probe *>(opaque);
    if (index == 0) {
        if (value == 2) ++state.actions;
        return 0;
    }
    if (index != 3 || value != 1) return 1;
    ++state.buttons;
    NSWindow *window = nil;
    for (NSWindow *candidate in NSApp.windows)
        if ([candidate.title isEqualToString:[NSString stringWithUTF8String:title]]) window = candidate;
    if (!check(window != nil, "native window was not found")) return 1;
    NSView *root = window.contentView;
    NSSegmentedControl *accented = (NSSegmentedControl *)findControl(root, NSSegmentedControl.class, 0);
    NSSegmentedControl *ordinary = (NSSegmentedControl *)findControl(root, NSSegmentedControl.class, 1);
    NSTextField *input = (NSTextField *)findControl(root, NSTextField.class, 2);
    if (!check(accented && ordinary && input, "stock native controls were not mounted")) return 1;

    Class glassClass = NSClassFromString(@"NSGlassEffectView");
    Class portableClass = NSClassFromString(@"MocidaRoundedMaterialView");
    NSView *glass = findAncestor(accented, glassClass);
    NSView *portable = findAncestor(accented, portableClass);
    if (state.expectSystem) {
        if (!check(glass && !portable && nativeProperties(glass, accented),
                   "expected native NSGlassEffectView with its contentView, regular style, radius and tint")) return 1;
    } else if (!check(!glass && portable && !portable.hidden &&
                      NSWidth(portable.bounds) > 0 && NSHeight(portable.bounds) > 0,
                      "expected a bounded portable fallback plate, not an Apple glass view")) return 1;
    if (!check(ordinary.superview == root && !findAncestor(ordinary, glassClass) &&
               !findAncestor(ordinary, portableClass),
               "an ordinary sibling was restyled")) return 1;
    if (!check(accented.segmentCount == 3 && accented.selectedSegment == 1 &&
               ordinary.selectedSegment == 0 && [accented labelForSegment:2].length > 0 &&
               accented.frame.size.width > 0 && accented.frame.size.height > 0,
               "segment count, label, layout or initial selection changed")) return 1;

    // Traverse the real native responder chain, not a mock control focus.
    if (!check(input.acceptsFirstResponder && [window makeFirstResponder:input] && window.firstResponder &&
               (window.firstResponder == input || window.firstResponder == input.currentEditor),
               "AppKit input did not receive focus")) return 1;
    if (!check(accented.acceptsFirstResponder == ordinary.acceptsFirstResponder,
               "glass wrapper changed the system segmented-control focus policy")) return 1;
    if (accented.acceptsFirstResponder &&
        !check([window makeFirstResponder:accented] && window.firstResponder == accented,
               "glass wrapper blocked segmented-control focus")) return 1;
    accented.selectedSegment = 2;
    if (!check([NSApp sendAction:accented.action to:accented.target from:accented] && state.actions == 1 &&
               ordinary.selectedSegment == 0, "native selection action did not arrive exactly once")) return 1;

    state.verified = true;
    std::printf("AppKit surface probe: %s, radius/payload/focus checked; selection action=%d\n",
                state.expectSystem ? "NSGlassEffectView" : "portable-fallback", state.actions);
    return 1;
}
} // namespace

int main() {
    @autoreleasepool {
        const char *forced = std::getenv("MOCIDA_REDUCE_TRANSPARENCY");
        const bool forceReduced = forced && !std::strcmp(forced, "1");
        const char *requested = std::getenv("MOCIDA_EXPECT_SYSTEM_GLASS");
        bool expectSystem = false;
        if (!forceReduced && requested && *requested) {
            if (std::strcmp(requested, "system") && std::strcmp(requested, "portable")) return 2;
            expectSystem = !std::strcmp(requested, "system");
        }
#if MOCIDA_TEST_APPKIT_GLASS
        else if (!forceReduced) {
            if (@available(macOS 26.0, *)) {
                NSWorkspace *workspace = NSWorkspace.sharedWorkspace;
                expectSystem = !workspace.accessibilityDisplayShouldReduceTransparency &&
                               !workspace.accessibilityDisplayShouldIncreaseContrast;
            }
        }
#endif

        Probe state{expectSystem};
        UINativeControl controls[4]{};
        controls[0] = {UI_NATIVE_SEGMENTED_SYSTEM_GLASS, nullptr, 24, 24, 278, 48, 1, 0, 2};
        controls[1] = {UI_NATIVE_SEGMENTED, nullptr, 24, 84, 278, 36, 0, 0, 2};
        controls[2] = {UI_NATIVE_INPUT, "AppKit input", 24, 132, 278, 36};
        controls[3] = {UI_NATIVE_BUTTON, "Probe", 24, 180, 278, 36};
        const char *items[] = {"Draft", "Review", "Delivery"};
        const UINativeContainerInfo info[] = {
            {-1, 0, items, 3}, {-1, 0, items, 3}, {-1, 0, nullptr, 0}, {-1, 0, nullptr, 0}
        };
        UINativeView view{
            title, 326, 240, 326, 240, UI_NATIVE_PROBE | UI_NATIVE_DARK,
            UI_NATIVE_MATERIAL_VIBRANCY, controls, 4, &state, event, nullptr, nullptr, nullptr, 0
        };
        const auto result = UINative_RunTree(&view, info);
        return check(result == UI_NATIVE_COMPLETE && state.verified && state.buttons == 1,
                     "C API did not finish one verified probe") ? 0 : 1;
    }
}
