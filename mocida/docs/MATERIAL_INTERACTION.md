# Pointer-reactive materials

Run the SDL MUI optics demo from the repository's `mocida-rs` directory:

```sh
cargo run -p mui-dev -- --ui-backend sdl ../mui/examples/material_interaction.mui
```

Move across either panel to shift its reflected light. Press and drag to move the panel over the painted substrate. The demo uses existing `MouseArea` position signals; `Glass(pointerLight: true)` controls only visual lighting, not layout or button behavior. Lighting follows panel-local pointer coordinates during hover or a visual drag capture and releases capture on button-up, window leave or focus loss. A button-up inside the panel returns to ordinary hover. Normal input routing and keyboard controls are unchanged. With reduced transparency enabled, Glass draws an opaque solid and drops the reflection without adding a redraw loop.

`App(backdrop: "portable-vibrancy")` uses the shared authored-color sampler in full SDL mode and for supported native Win32, GTK and AppKit forms. The material softens chroma and limits highlights so the existing light/dark palette can retain normal text contrast. The portable path does not capture the desktop or request an OS compositor backdrop, even with system control styling or an authored alpha. It takes the authored RGB as opaque paper and uses solid paper when transparency is reduced. `Glass(effect: "portable-vibrancy")` is the corresponding full SDL in-app region. Existing OS-backed `vibrancy-sidebar` and related effects remain opt-in and separate. The interactive region demo needs the full SDL renderer; it is not a claim of native region or input parity across Win32, GTK and AppKit.

The more detailed Liquid Metal fill now adapts Rune's MIT-licensed studio-reflection math rather than approximating it with color strips. See [Liquid Metal](LIQUID_METAL.md) for the pinned provenance, notice, and matched Chrome swatch. No upstream screenshots or textures are bundled.

The Windows Direct3D 12 smoke checks real application input followed by material pixels, capture outside the original target, release/focus cleanup, and unchanged reduced-transparency pixels. The SDL-free `test_material_pointer` also checks dark and light palette ink against extreme authored tints (4.5:1 text and 3:1 focus minimums). Those checks do not measure GPU frame time.
