# System Liquid Glass on macOS

Opt in on a **specific** native segmented control:

```mui
SegmentedControl(selected: navigation, height: 48, material: "system-liquid-glass") {
  Segment("Browse")
  Segment("Library")
  Segment("History")
}
```

The [sample form](../../mui/examples/native_system_glass.mui) puts this
control beside an untreated native group and text field. The setting
does not change the window backdrop, title bar, sibling controls or
the portable `liquid-glass` material.

With the macOS 26 SDK and runtime, the AppKit backend uses Apple's public
[`NSGlassEffectView`](https://developer.apple.com/documentation/appkit/nsglasseffectview)
in regular style, with a bounded corner radius and subtle theme tint.
The actual `NSSegmentedControl` sits inside its `contentView`: AppKit
still owns focus, accessibility, selection and keyboard interaction.
AppKit computes the appearance from the system and surrounding content.
It's not a copy of the iOS compositor or a cross-platform pixel match.

An older AppKit runtime or SDK uses a rounded local portable paint. Reduce
Transparency, Increase Contrast, or `MOCIDA_REDUCE_TRANSPARENCY=1` yields
a solid plate with the same control. Win32 and GTK keep their ordinary
segmented control; SDL keeps its existing selection and material rendering.
The separately authored window backdrop, if any, stays the same.

C callers select `UI_NATIVE_SEGMENTED_SYSTEM_GLASS` and use the same
fixed labels and selection callback as `UI_NATIVE_SEGMENTED`. No extra ABI
fields, external assets or private framework symbols are required.

## Verify

From the repository root, on macOS:

```sh
(
  cd mocida/src/native &&
  cmake --preset native &&
  cmake --build --preset native --parallel 2 &&
  ctest --preset native -V -R '^native-appkit-glass'
)
```

The macOS 26 lane directly exercises the shared native factory in an
isolated AppKit fixture, checking the real class, contentView, regular
style, radius, tint, focus and selection action without changing settings.
The production C and MUI probes independently use the host's reported
Accessibility settings and verify that an ordinary sibling is unchanged.
The macOS 15 lane tests the older SDK and both lanes test forced reduced
transparency. A host requiring the solid plate doesn't prove that the app
displayed translucent glass. These tests don't replace a visual check on
a physical Mac.
