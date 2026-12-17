# Native material regions

The SDL-free host can mount simple, independent rectangular material regions
on Win32, GTK3 and AppKit. The window, controls and event loop are still
provided by the platform. Material pixels are sampled only from an authored
app backdrop; the native host never captures the desktop or another app.

```mui
Glass(effect: "liquid",
      radius: 24, blur: 0, refraction: 1,
      tint: #c0d9ff, tintOpacity: 0.12,
      pointerLight: true, width: 180, height: 100)
Glass(effect: "liquid-metal", metalPreset: "gunmetal",
      radius: 20, pointerLight: true, width: 140, height: 90)
Glass(effect: "vibrancy-sidebar", tint: #a5b9fd,
      radius: 20, pointerLight: true, width: 180, height: 100)
```

Run the full [sample](../../mui/examples/native_material_regions.mui) using
the standalone native launcher:

```sh
mui-native mui/examples/native_material_regions.mui
mui-native --native-probe mui/examples/native_material_regions.mui
```

Hover and press-drag inside a swatch to change its glint. Releasing the
pointer returns to the hover pose; leaving restores the original pose.
This moves the reflection, not the swatch. These are non-focusable
decorations; keyboard focus stays with the regular native controls.
`MOCIDA_REDUCE_TRANSPARENCY=1` gives an opaque, non-interactive plate.
AppKit also honors the workspace's accessibility options, and Win32
retains the system high-contrast window surface.

## Move an authored lens

[Moving Glass](../../mui/examples/native_moving_glass.mui) places a
Glass inside a top-level MouseArea after the solid shapes in a bounded
ZStack. Bind MouseArea x/y and dragXSignal/dragYSignal to the same two
integer signals, and give the Glass and its MouseArea matching fixed
dimensions. The native stage moves the existing child and hit target
together while the pointer is captured. Their positions are clipped to
the stage; reversing after hitting an edge moves the lens immediately.
Unrelated mouse handlers still receive their previous coordinate-free
payload by default.

After building the standalone Windows launcher, verify the authored fixture
without a visible window or desktop-wide input:

~~~powershell
pwsh -NoProfile -File mocida/tools/check-native-moving-glass.ps1 -Executable ./build/mui-native/native/mui-native.exe
~~~

Pass the path of your standalone executable. The test uses only the
new process's own lens, hit target, and signal label. The label should move
from 14,38 to 149,60 to 290,82 (allowing one point for DPI snapping).
Releasing the pointer stops the updates.

## Two-stop rounded gradients

[Gradient Lab](../../mui/examples/native_gradients.mui) demonstrates
solid-to-solid blends on both Gradient and Rectangle, including a clear
lens over the actual gradient colors. Use two fixed opaque stops and
gradientDir: vertical, horizontal, diagonal or diagonalAlt. The stop
aliases gradientTop/Bottom and gradientStart/End are accepted, too.
A native form supports up to 16 gradient shapes; unsupported radial,
conic, multi-stop, translucent or reactive variants keep their SDL route.

The paint and the optical sampler share normalized coordinates and RGB
interpolation. Gradients reuse bounded premultiplied tiles and keep their
rounded clipping on every native host; they do not start an animation timer.

## How the material is painted

- The same [Rune mathematical port and MIT attribution](MATERIAL_OPTICS.md)
  used by SDL supplies the Chrome, Gold, Gunmetal and Rose optics. One cached
  tile uses at most 384 pixels on either side and 98,304 pixels total.
  Pointer positions are quantized; an unchanged frame requires no resampling.
- A clear portable lens preserves detail in the center and refracts
  the rounded rim. Frost adds bounded in-app backdrop sampling. Portable
  vibrancy mixes that sampled color with the shared legible palette.
- The native C bootstrap uses `UINative_InitMaterialRegion`. Only the tagged
  paint slots change; control geometry and the previous control ABI do not.
  Paints use premultiplied alpha, DPI-aware geometry and the receiving host.
- The material tile is rendered on the CPU, then composed by the host. No
  new GPU path or general desktop-compositor performance claim is made.

## Scope and verification

This is the top-level native form subset. Put a Glass or vibrancy region
after solid or two-stop linear Rectangles in a bounded ZStack to sample their real
authored colors, as in the [layered sample](../../mui/examples/native_material_backdrop.mui).
Samples are clipped to a region-local backdrop of at most 32 intersecting
rectangles. Live canvases, system child widgets and 3D surfaces are not
sampled. Layout containers inside
`Glass`, other float or live signal geometry, unsupported material options, and
full Surface Lab assembly still use SDL (or fail strict native preflight).
The Apple-only `NSGlassEffectView` opt-in remains independent; the portable
lens is not Apple's compositor.

The C suite includes exact Rune point samples for each alloy, transparent
rounded corners, 6,720 unchanged clear-center stripe samples with a changing
rim, tile cache key and pixel budget checks. Native Win32 and GTK tests
deliver pointer events through the real controls and compare their painted
pixels. In the matched 108 × 72 test with two authored rectangles, enabling
refraction changed 182 rim pixels on each host while preserving the sampled
center exactly. Reduced transparency disabled both refraction and pointer
changes. The GTK run used WSL with a private Weston compositor. Physical Mac
visual validation remains separate.
