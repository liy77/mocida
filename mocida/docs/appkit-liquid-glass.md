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

## Physical Mac: Glass and Metal together

From the repository root, in a signed-in, local GUI session on macOS 26
with an SDK from Xcode 26, build and launch the standalone MUI sample:

```sh
xcrun --sdk macosx --show-sdk-version
(cd mocida/src/native && cmake --preset native && cmake --build --preset native --parallel 2)
export LIBCLANG_PATH="$(xcode-select -p)/Toolchains/XcodeDefault.xctoolchain/usr/lib"
export BINDGEN_EXTRA_CLANG_ARGS="-isysroot $(xcrun --sdk macosx --show-sdk-path)"
MOCIDA_INCLUDE_DIR="$PWD/mocida/src/headers" MOCIDA_LIB_DIR="$PWD/build/native" \
  MOCIDA_LIB_NAME=mocida_native \
  cargo build --manifest-path mocida-rs/Cargo.toml --target-dir build/mui-native \
    --profile native -p mui-dev --features standalone-native --bin mui-native
runner=./build/mui-native/native/mui-native
"$runner" --native-probe mui/examples/native_system_glass.mui
"$runner" mui/examples/native_system_glass.mui
```

Select and keyboard-navigate each segment; check that only the opted-in
group has system glass. If the user's existing Accessibility settings
require Reduce Transparency or Increase Contrast, expect a solid plate.
Do not change those settings just to pass the test. The same launch with
`MOCIDA_REDUCE_TRANSPARENCY=1` should intentionally show the solid version.

For the Metal viewport, use a recent Xcode with its Metal compiler installed:

```sh
(
  cd mocida/src/native/scene3d &&
  cmake --preset scene3d-metal &&
  cmake --build --preset scene3d-metal --parallel 2 &&
  ctest --preset scene3d-metal -V -R '^scene3d-metal-present$'
)
./build/scene3d-metal/test_native_scene3d_metal_present --preview
```

The non-preview test must report three `Metal presented:` sizes rather than
skip; the interactive preview should show the mesh clearly through resize,
and can be closed with its window controls. Record macOS and SDK versions,
GPU and display scale with any screenshots. These are physical-machine
validation steps, not evidence that such a test has already run.
