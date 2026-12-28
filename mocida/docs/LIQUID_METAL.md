# Liquid Metal reflections

See [Rune's upstream Liquid Metal gallery still](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/demo/fx/liquid-metal.png) for the comparison reference. The Mocida fixture is `mui/examples/metal_optics.mui`:

```sh
../build/desktop/Release-3d/sdk/bin/mui-dev ../mui/examples/metal_optics.mui
```

Run from `mocida-rs`. The Chrome hero intentionally uses the reference's 260×160 points, 40-point radius, chrome tint, and fixed 1.2-second pose. The reflections come from a curved normal field, warped surface slopes, the studio's hard light/dark horizon, rounded bevel and controlled highlight rolloff. The four named presets inherit Rune’s separate tint, key light, contrast and iridescence values; Rose is not a variant of a copper tint. Move the pointer over a swatch to shift the flow; the idle surface is still.

The full SDL MUI renderer generates a bounded sRGB material tile on the CPU only when shape, tint or pointer pose changes. SDL samples it on the GPU through the anti-aliased rounded mesh using the existing renderer. There is no desktop capture, scene readback, or separate idle animation loop. Cache misses do incur CPU work; this is not yet a hardware fragment-shader path. Native form-wide appearance still uses its simpler shared backdrop sampler, not this full region material.

## Windows and WebGPU motion

In a composed MocidaUI view the Rune environment supplies the reflection
sampled by the new dynamic surface. The example `native_liquid_controls.mui`
starts with ambient motion. Drag across the metal to create a wake and press
to disturb it in place. Set `flowSpeed: 0` on a Glass element for a fixed
idle pose. See [MUI_WEBGPU.md](MUI_WEBGPU.md) for the full parameter list.

## Use the four presets

```mui
Glass(width: 260, height: 160, radius: 40, effect: "liquid-metal",
      metalPreset: "gold", pointerLight: true) {}
```

Use `chrome` (the default), `gold`, `gunmetal`, or `rose`. To customize the reflectance color without replacing the preset’s lighting setup, add `tint:`. The native C setter is `UIGlass_SetMetalPreset`; call it before setting a custom tint.

Run `../build/desktop/Release-3d/sdk/bin/mui-dev ../mui/examples/material_workbench.mui` from `mocida-rs` for **Surface Lab**. The four buttons select the large, pointer-reactive alloy preview while all four swatches stay visible. Drag the Liquid Glass lens across the chart to see the actual plotted bars bend at its edges.

## Matched Chrome check

In the Windows Direct3D 12 fixture, the new 260×160 Chrome swatch matches the pinned gallery's characteristic bright islands, irregular dark horizon, and rolled rim. Comparing only its central 208×128 pixels, the mean RGB error to the official 2× still reduced to 1× went from 84.08/255 for the previous Mocida rendering to 2.33/255. 95.14% of pixels were within ten levels in every RGB channel. This measures the named still on one renderer, not frame speed or a general pixel-equivalence guarantee.

Two actual hover points changed 26,344 of those central pixels. Moving outside returned to the same idle image. The original Rune frame is linked above, not redistributed here.

The same Direct3D 12 path was also checked for all four presets. With the gallery's original positions, shapes, and idle pose, the central 70% of each swatch’s bounding box had these mean RGB errors against the 2× reference reduced to 1× (0–255 scale): Chrome 2.27, Gold 3.64, Gunmetal 2.34, Rose 5.34. Absolute errors count each RGB channel separately. In the separate Surface Lab run, selecting all four buttons produced distinct live previews, returning to Chrome restored the original preview, and mouse dragging moved the chart lens and returned it to its initial position.

## Provenance

The reflection and surface implementation in `mocida/src/headers/uikit/material_metal.h` is a C adaptation of Rune (`Copyright (c) 2026 Anomaly`), with Mocida's renderer-owned clipping/cache and input-driven pose.

- [Pinned WGSL fill at `3e9501e8`](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/crates/rune-fx/src/shaders/fill.wgsl)
- [Pinned shared WGSL helpers](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/crates/rune-fx/src/shaders/common.wgsl)
- [Pinned material presets](https://github.com/anomalyco/rune/blob/3e9501e8a2153635e32535eeb63f75ba7a620b14/crates/rune-fx/src/fill/styles.rs)
- [Rune's MIT notice](../licenses/Rune-MIT.txt)

No Rune screenshot, texture, or binary shader is part of the implementation or bundled demo.
