# Material optics

Mocida has two distinct ways to put glass on a surface. The Apple control
uses the system's actual Liquid Glass API. The full SDL renderer uses
Mocida's own optics, sampling the application's rendered content.

| Where | Material |
| --- | --- |
| A top-level native segmented control on macOS 26, built with the macOS 26 SDK | Apple [`NSGlassEffectView`](https://developer.apple.com/documentation/appkit/nsglasseffectview), with AppKit's real segmented control as its content. |
| AppKit without that API | Portable material on the opted-in control. Reduced transparency or high contrast can use a solid plate instead. |
| A native form on Windows or Linux | Platform controls with the shared Mocida palette. Opting in to Apple glass does not install Apple's effect; the window backdrop remains the one the app requested. |
| A custom MUI region on SDL | Portable in-app glass and studio-reflection metal. Neither samples other desktop windows. |

Apple recommends using glass in the control and navigation layer, where it
can separate controls from content without obscuring it. See the
[Materials guidelines](https://developer.apple.com/design/human-interface-guidelines/materials),
[Liquid Glass visual explanation](https://developer.apple.com/videos/play/wwdc2025/219/), and
[AppKit implementation guidance](https://developer.apple.com/videos/play/wwdc2025/310/?time=1050).

## Surface Lab

[Open the full MUI app](../../mui/examples/material_workbench.mui) to select
Chrome, Gold, Gunmetal or Rose in the alloy library. Each button updates
the large reflection preview. Hover over the preview to move its reflections,
or drag the Liquid Glass lens across the chart to see its rim bend the bars
and grid while the center stays clear.

![Surface Lab switches among four metals and drags a refracting glass lens across a chart](images/materials/material-workbench.gif)

Recorded in the real app using SDL and Direct3D 12 on Windows. The small
pointer marker follows recorded inputs; its ring shows the button held down.
The lens uses Mocida’s portable glass on content drawn in the same app, not
Apple’s AppKit material or an operating system backdrop.

## Chrome and alloy swatches

[Chrome optics](../../mui/examples/metal_optics.mui) shows neutral chrome,
gold, rose and gunmetal. The liquid-metal shader uses curved normals and
studio reflections, producing distinct bright glints and dark reflected
pools. Move the pointer to change the reflection, or use
[Material optics](../../mui/examples/material_interaction.mui) to drag the
surfaces across the scene.

The shader is a C adaptation of the MIT-licensed
[Rune FX fill shader](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/crates/rune-fx/src/shaders/fill.wgsl)
and its [shared functions](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/crates/rune-fx/src/shaders/common.wgsl).
See the [original Rune swatches](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/demo/fx/liquid-metal.png)
and the [retained MIT notice](../licenses/Rune-MIT.txt).
The sample draws its own pixels; it does not use Rune's screenshot, texture,
or shader binary.

| Before: diffuse bands | After: studio reflections and dark pools |
| --- | --- |
| ![Previous Mocida renderer on the neutral Chrome optics scene](images/materials/chrome-before.png) | ![The revised Mocida renderer on the same Chrome optics scene](images/materials/chrome-after.png) |

Both 640 × 360 images use the same MUI file, desktop session, Windows SDL
Direct3D 12 launcher and resting pointer. We compared the central 208 × 128
pixels of the 260 × 160 neutral chrome card to the matching crop of Rune's
pinned 2× swatch. Box downsampling brought the 2× reference to the captured
size. Mean absolute RGB error fell from **84.08 to 2.33** on the 0–255 scale.
This checks one preset and still pose, not the whole effect, all other
alloys, or pixel identity across renderers.

## Portable glass rim and center

[Portable glass optics](../../mui/examples/portable_glass_optics.mui) draws
the same stripe field three times: without glass, under a clear lens and
under a frosted lens. A zero-blur lens preserves the central detail and still
refracts the rounded rim; frost softens that detail. In the Windows GPU capture,
all 7,200 sampled clear-center pixels match the uncoated stripe field;
73 of 803 sampled rim pixels change stripe phase, versus none in the
previous renderer. This makes the optical
effect visible without tint. The material works on content drawn by the same
SDL app, not on the operating system's desktop backdrop.

![Actual portable glass test: straight reference stripes, rounded lens with warped rim, and frosted lens](images/materials/portable-glass-optics.png)

## Apple's system material

For a compatible AppKit build, opt in on a native segmented control:

```mui
SegmentedControl(selected: mode, material: "system-liquid-glass") {
  Segment("Draft")
  Segment("Review")
  Segment("Delivery")
}
```

[System glass](../../mui/examples/native_system_glass.mui) exercises the
control in a working form. It keeps native selection and keyboard handling.
The [AppKit test notes](appkit-liquid-glass.md) document the host and fallback checks.
This opt-in is scoped to the control; it does not turn every `Glass` region
or window backdrop into Apple's material.

## Run the examples

From the repository root after the [full build](../../README.md#quick-start):

```sh
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/material_workbench.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/metal_optics.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/portable_glass_optics.mui
./mocida-rs/target/release/mui-dev --ui-backend native mui/examples/native_system_glass.mui
```

Check `ui-backend=` before comparing results. The last command needs
eligible AppKit and the proper SDK/runtime to mount Apple's view.
