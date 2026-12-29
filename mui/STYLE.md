# MUI — visual style & layout reference

Canonical props for making mocida UIs look polished. All of these are wired in
`mui-runtime` against the C toolkit (gradients, Gaussian blur, flex-wrap, etc.).

Run the demos:

```sh
cargo run -p mui-dev -- examples/visual_fx.mui    # gradients, sheen, reflection, fade
cargo run -p mui-dev -- examples/css_polish.mui   # blur, backdrop, conic, flexShrink
cargo run -p mui-dev -- examples/css_rest.mui     # wrap, %, sticky, grid fr, clip, animateIn
cargo run -p mui-dev -- examples/glass.mui        # Glass / backdrop materials
```

---

## Surface hierarchy

**No decorative top bars.** Begin with the content. Do not paint fake
title ribbons, horizontal gloss strips or a second heading above every
panel. Keep actual window controls, menu actions, focus and drag behavior.
Use type size, alignment and spacing to show what belongs together.

### Shared default appearance

`mui-dev` uses the shared Mocida desktop appearance on supported native hosts
and SDL. The light/dark colors, focus strokes, control radii, font sizes and
control dimensions come from [`uikit/appearance.h`](../mocida/src/headers/uikit/appearance.h).
Use the defaults unless a control needs a semantically meaningful override.
An authored window color selects the nearer SDL palette; native forms use
the supported light and dark papers. The built-in contrast checks apply to
those papers and surfaces; check contrast separately for authored colors. Text with a single line is centered
in its box; wrapping and explicit alignment remain available in SDL.

The styled Button, TextField and Slider use 36 logical points by default.
A labeled Toggle puts the label first and a 40 × 24 pill at the end of its
28-point row. Keep platform controls' native keyboard behavior, focus,
text editing and accessibility. Glyph rasterization, IME, and window
title controls still belong to the selected host; matching visual tokens
do not mean pixel-identical OS rendering. Use `MOCIDA_UI_APPEARANCE=system`
to opt out of styled native controls.

Try the default surface from `mocida-rs`:

```sh
../build/desktop/Release-3d/sdk/bin/mui-dev ../mui/examples/appearance.mui
```

### Liquid Glass and Liquid Metal

For the Windows and web compositor, try [glass capsules](examples/native_glass_capsules.mui).
See the [composed glass options](../mocida/docs/MUI_WEBGPU.md#composed-liquid-glass)
for adaptive appearance, shape unions, transitions and the `glass` and
`glassProminent` button variants. These options are specific to composed views.

From `mocida-rs`, run
`../build/desktop/Release-3d/sdk/bin/mui-dev ../mui/examples/materials.mui`. The interactive
scene combines rounded linear gradients, two metals and a live glass lens.

```mui
view Surfaces() {
  mut frost = signal(12)
  VStack(alignment: leading, spacing: 16) {
    Glass(width: 240, height: 96, radius: 24,
          effect: "liquid-glass", tint: #172236, tintOpacity: 0.80,
          blur: frost, refraction: 0.4, noise: 0, padding: 20) {
      Text("Preview", color: #f3f7ff)
    }
    Slider(width: 240, min: 0, max: 28, bind: frost)
    Glass(width: 120, height: 32, radius: 16,
          effect: "liquid-metal", tint: #b5c6d5) {}
  }
}
```

- **Glass** (`liquid`, `liquid-glass`) samples the content painted behind
  that panel, not the desktop. Put the backdrop earlier in the tree.
  `blur: 0` skips capture; `refraction: 0` and `noise: 0` disable those effects.
  A direct integer signal in `blur:` updates without rebuilding the panel.
- **Metal** (`metal`, `liquid-metal`) uses a curved reflection field with
  no capture or blur. It defaults to opaque. Tint the alloy instead of
  laying a translucent bar on top. Keep body text off highly reflective areas.
- `App() { backdrop: "liquid-glass" }` or `"liquid-metal"` uses the same
  portable **window background** in the styled native and opaque SDL paths.
  SDL uploads a 64 × 64 tile on material/color changes and draws one textured
  quad, not a backdrop capture or blur. These effects never sample the
  desktop. System appearance on SDL preserves the prior compositor path.
  Native controls do not imply support for arbitrary SDL scene widgets. See [native UI](../mocida/docs/NATIVE_UI.md).
- Set `MOCIDA_REDUCE_TRANSPARENCY=1` at launch for solid surfaces. The
  SDL C API can also switch this live with `UIGlass_SetGlobalEnabled(0)`.
  Verify text contrast, corners, keyboard focus and input at both settings.

Run `cargo test -p mui-runtime --test materials` to check material IDs and
bindings. With a graphics device, run
`cargo test -p mui-dev --test swift_stacks material_studio -- --ignored`
for scripted slider, switch and resize checks.

The QA loop takes inspiration from [Rune](https://github.com/anomalyco/rune):
inspect the element tree and a real rendered frame, then replay input.
For a visual check, copy `mui-runtime/tests/materials.smoke` to a writable
temporary location and insert `shot studio.png` after the first `tree`.
Set `MOCIDA_SCRIPT` to that copy's absolute path and `MOCIDA_WINDOW_HIDDEN=1`,
then launch the same scene with `mui-dev`. Inspect the PNG in the working
directory and check the log for `[mocida.script] bye` and no `FAIL` lines.
Hidden SDL windows still need a usable display driver.

For a local frame-time comparison, configure the full toolkit with
`-DMOCIDA_BUILD_TESTS=ON` and build `test_material_frames` in Release.
Set `MOCIDA_WINDOW_HIDDEN=1`, `MOCIDA_VSYNC=0` and unset
`MOCIDA_REDUCE_TRANSPARENCY`. The program renders six 232 x 160 glass
panels over colored circles at 800 x 500. It discards 16 warmup frames
and reports median and p95 wall time for 160 calls to `UIWindow_Render`
(including present). Keep the GPU, driver and settings fixed, alternate
revisions, and avoid competing builds. This is not a startup, memory
or whole-engine benchmark.

---

## 1. Colors & units

| Form | Example | Notes |
| ---- | ------- | ----- |
| Hex | `#0a84ff`, `#ffffff1a` | 6 or 8 digits |
| `rgba` | `rgba(0,0,0,0.35)` | alpha 0–1 or 0–255 |
| px (default) | `width: 120` | logical pixels |
| `%` | `width: "50%"` | of parent available box (`ctx.avail_*`) |
| `vw` / `vh` | `height: "40vh"` | of window size |
| `rem` | `size: "1.25rem"` | × 16 px |
| Expr | `width: Window.width - 40` | reactive window metrics |

Strings with units need quotes: `width: "50%"`. Bare numbers are always px.

---

## 2. Layout

### Swift-style composition in the native MUI runtime

From `mocida-rs`, run `../build/desktop/Release-3d/sdk/bin/mui-dev ../mui/examples/swift_stacks.mui`.
No additional renderer or dependency is required. These are runtime shorthands;
they do not change the separate Mikasa release code generator.

```mui
view Inspector() {
  mut snap = signal(true)
  mut brightness = signal(70)
  VStack(width: 340, alignment: stretch, spacing: 12, padding: 16) {
    HStack(spacing: 8) {
      Text("Snap to grid")
      Spacer(minLength: 8)
      Toggle(isOn: snap)
    }
    Divider()
    Slider(bind: brightness, min: 0, max: 100)
    Text("Light: ${brightness}%")
  }
}
```

- `HStack` and `VStack` lay out a row and a column. They center their
  children on the cross axis by default and hug their content. Use
  `alignment: leading`, `trailing`, `top`, `bottom`, `center` or `stretch`.
  With `stretch`, children fill the space inside the padding without any
  window-size arithmetic. Legacy `align` / `gap` take priority over
  `alignment` / `spacing`.
- `ZStack(alignment: topTrailing)` layers its children back to front in
  source order (last on top), sized to the largest occupied extents. The
  default is center; combine top/bottom with leading/trailing for corners.
  A child's explicit `anchor` or local `x` / `y` takes precedence.
- A direct `Spacer()` shares available space along the stack axis, respecting
  `minLength`. Use an explicit main-axis width/height for a fixed gap.
  `Divider(color: #384357, thickness: 1)` stretches across the other axis
  unless its length is given. Both allow pointer events through.
- `Toggle(isOn: flag)` writes 0/1 to a boolean or integer signal.
  Add a caption inline with `Toggle("Snap to grid", isOn: flag)`.
  `Slider(bind: level)` writes the rounded value to an integer signal.
  Changes from the host also update the native controls. Use one writer:
  for explicit event handling, use `value:` with `onChange:` instead.
- A component registered under a new shorthand name still wins over the
  runtime fallback. Classic `Stack(orientation: ...)` remains available.

From `mocida-rs`, run `cargo test -p mui-dev --test swift_stacks -- --ignored`
to check input and resize in a hidden native window (graphics device needed).
The repeatable build/teardown benchmark
is `cargo test --release -p mui-runtime --test stack_layout -- --ignored --nocapture`.

### Stack

| Prop | Values | Meaning |
| ---- | ------ | ------- |
| `orientation` | `vertical` \| `horizontal` | Main axis |
| `gap` / `spacing` | px | Main-axis gap |
| `rowGap` | px | Cross-axis gap when wrapping (default = `gap`) |
| `columnGap` | px | Alias → spacing when horizontal |
| `wrap` | `true` \| `wrap` \| `nowrap` | Flex-wrap |
| `align` | `start` \| `center` \| `end` \| `stretch` | Cross-axis |
| `justify` | `start` \| `center` \| `end` \| `spaceBetween` | Main-axis |
| `padding` | px \| shorthand | Inner padding |
| `freeLayout` | bool | Absolute `x`/`y` children (auto if any child has both) |
| `flexGrow` / `flexShrink` | float | On **children** — grow/shrink along main axis |
| `background` / `bg` | color | Flat fill |
| `radius` | px | Corner radius of chrome |
| `border` / `borderWidth` + `borderColor` | | Stack chrome border |

### Grid

| Prop | Example | Meaning |
| ---- | ------- | ------- |
| `columns` | `3` or `"1fr 2fr 1fr"` | Column count or fr weights |
| `gap` | px | Cell gap |
| `cellHeight` | px | Row height |
| `colSpan` / `rowSpan` | int | On **children** (occupancy map) |

`minmax()` tracks are not implemented yet — use `fr` weights + fixed `cellHeight`.

### Position

| Prop | Values | Meaning |
| ---- | ------ | ------- |
| `position` | `absolute` \| `fixed` \| `sticky` | Positioning mode |
| `top` / `left` / `right` / `bottom` | px | Insets (sticky/fixed) |
| `x` / `y` | px \| unit | Local / free-layout coords |
| `anchor` | e.g. `bottomRight` | Align to parent edges |
| `z` / `zIndex` | int | Stacking order |

- **`fixed`** — pinned to the window (ignores scroll offset).
- **`sticky`** — currently **sticky-top** inside `Scroll` (`top:`). Bottom/left/right sticky are not wired yet.
- **`absolute`** — free-layout local coords (parent should be `freeLayout` or auto-detected).

### Size constraints (any widget)

`minWidth` · `minHeight` · `maxWidth` · `maxHeight` · `aspectRatio`

---

## 3. Fills & gradients

Works on `Rectangle` / `Gradient` / `Box` / `Rect`, on `Stack` background, on
`Text` glyphs, and as a **underpaint** on other widgets via universal props.

On the native host a color prop can also name a string signal holding
`#RRGGBB` or `#RRGGBBAA` (`mut acc = signal("#0a84ff")`, then `fill: acc`), so
a theme recolors every surface by setting a few signals.

| Prop | Meaning |
| ---- | ------- |
| `fill` / `background` / `bg` / `color` | Flat fill (widget-dependent) |
| `gradientFrom` / `gradientTo` | Two stops (aliases: `Top`/`Bottom`, `Start`/`End`) |
| `gradientMid` / `gradientMid2` | Optional 3rd / 4th stop |
| `gradientDir` | `vertical` (default) · `horizontal` · `diagonal` · `diagonalAlt` · `radial` · `conic` |
| `Gradient { … }` | Element alias of `Rectangle` |

```mui
Gradient(
  width: 140, height: 180, radius: 16,
  gradientFrom: #0a84ff, gradientTo: #5e5ce6,
  gradientDir: radial, sheen: 0.45, reflect: true
)
```

**Engine notes**

- Linear / diagonal / radial / conic are 2–4 stop fills.
- Radial = mode 4; conic = mode 5 (angle sweep from center).
- C API also has `UIWidget_SetFillGradientStops` for explicit stop arrays.

---

## 4. Borders & corners

| Prop | Meaning |
| ---- | ------- |
| `radius` | Uniform corner radius |
| `radiusTL` / `radiusTR` / `radiusBR` / `radiusBL` | Per-corner (Rectangle; SDF path when they differ) |
| `borderWidth` | Uniform stroke |
| `borderTop` / `Right` / `Bottom` / `Left` | Per-side widths |
| `borderColor` | Stroke color |
| `borderStyle` | `solid` (default) · `dashed` · `dotted` |

Dashed/dotted approximate on straight edges; rounded corners stay approximate.

---

## 5. Shadows

| Prop | Meaning |
| ---- | ------- |
| `shadow` | CSS-like `"dx dy blur [spread] color"` or `true` for default |
| `shadow2` | Second shadow on Rectangle |
| `textShadow` | Same string form on `Text` (glyph halo) |
| `inset` keyword | e.g. `"inset 0 2px 8px rgba(0,0,0,0.4)"` |

```mui
Rectangle(shadow: "0 8px 24px rgba(0,0,0,0.35)")
Text("Title", textShadow: "0 2px 8px rgba(0,0,0,0.45)")
```

---

## 6. Effects — blur, blend, glass polish

| Prop | Meaning |
| ---- | ------- |
| `filterBlur` / `blur` | **CSS `filter: blur(px)`** — desktop: true **separable Gaussian** (σ≈px/2) for regions ≤512²; larger/Web: mip dual-filter |
| `backdropBlur` | **CSS `backdrop-filter: blur(px)`** — blurs content already painted behind the widget (Glass mip path) |
| `blendMode` | `normal` · `add` · `multiply` · `screen` |
| `sheen` | bool or 0–1 — sweeping highlight |
| `reflect` / `reflectHeight` / `reflectOpacity` | Soft floor reflection strip |
| `opacity` | 0–1 subtree alpha |

```mui
Stack(backdropBlur: 16, background: #ffffff12, radius: 16, padding: 16) {
  Text("Frosted over content")
}
Rectangle(filterBlur: 12, gradientFrom: #30d158, gradientTo: #0a84ff)
```

Prefer `Glass { effect:, blur:, … }` for material recipes (acrylic / liquid / vibrancy). Use `backdropBlur` when you only need blur+tint on a normal Stack/Rectangle.

**Window-wide glass**: use one portable intent and keep the window/root transparent:

```mui
App() {
  background: #00000000
  backdrop: "glass"
  aa: "ssaa2x"
  renderQuality: "high"
  mainContent: Root
}
view Root() {
  Stack(width: Window.width, height: Window.height, background: #00000000) {
    Text("Hello", color: #F5F5F7)
  }
}
```

Call `mui_runtime::prefer_renderer(&cfg)` **before** `App::new` and `apply_backdrop(&cfg)` after creating the window. The runtime prepares transparency automatically. `glass` maps to Windows acrylic and macOS Liquid Glass / vibrancy; Linux uses KWin blur where available. Other compositors or systems without a native effect use an opaque fallback, so retain readable contrast and do not promise identical blur everywhere. Opaque child backgrounds cover the backdrop. Use `backdrop: "none"` for an opaque window. `aa: "ssaa2x"` smooths geometry and text but uses more GPU memory; `coverage` is cheaper for constrained devices. `msaa` controls edge-coverage samples and is not hardware MSAA on every renderer.

For SwiftUI-like hierarchy, prefer native system typography, restrained surface tints, semantic sizes and clear primary/secondary states. Use `Glass` for a region inside the app; it does not replace a window backdrop.

---

## 7. Transform & motion

| Prop | Meaning |
| ---- | ------- |
| `scale` / `scaleX` / `scaleY` | Scale around origin (default 1) |
| `translateX` / `translateY` | Pixel offset |
| `transformOrigin` | `"0.5 0.5"` or `%` / floats — fraction of box |
| `rotation` | Degrees around centre |
| `transition` | ms, or `"opacity 200, scale 200"` |
| `transitionEase` | UIEase int (0 linear, 2 OutQuad, …) |
| `fadeIn` / `fadeOut` | ms opacity tween on mount |
| `animateIn` | Preset: `fadeIn` · `popIn` · `slideUp` |
| `hoverBackground` | Color while hovered. On a container (`ZStack` with children) the native host paints it over the children, clipped to the container `radius`, so a button's opaque gradient still lightens |
| `hoverOpacity` / `hoverScale` | Hover targets (animated if `transition` set) |
| `focusRing` / `focusRingColor` + `focusRingWidth` | Focus outline |

```mui
Rectangle(
  scale: 1, hoverScale: 1.06, hoverBackground: #ffffff18,
  transition: 220, animateIn: popIn
)
```

Multi-property `@keyframes` timelines and stagger-on-children are not exposed in MUI yet — use `UIAnimTimeline` from Rust/C for custom choreography.

---

## 8. Overflow & clipping

| Prop | Meaning |
| ---- | ------- |
| `overflow` | `hidden` \| `clip` → clip paint + descendants |
| `clipRadius` | Rounded mask radius (Stack: offscreen RT + rounded alpha mask) |
| `clip: true` | Clip **anchored** children only (`clipChildren`) |

SDL scissor alone is AABB; Stack with `overflow` + `clipRadius`/`radius` uses a real rounded mask path.

---

## 9. Images

| Prop | Meaning |
| ---- | ------- |
| `source` / `src` | Path or `mocida://…` |
| `srcset` | `"a.png 1x, b.png 2x"` — picks by `UIApp_GetPixelDensityG` |
| `fillMode` | `stretch` · `fit` · `cover` · `tile` · `center` · … |
| `tint` | Multiply color |
| `radius` | Rounded image |

Width descriptors (`800w`) are not parsed yet — use `Nx` density.

---

## 10. Typography extras

| Prop | Meaning |
| ---- | ------- |
| `size` / `fontSize` | px |
| `color` | Glyph color |
| `weight` / `fontStyle` | bold / italic / … |
| `align` / `hAlign` / `vAlign` | left/center/right · top/center/bottom |
| `wrap` | `word` · `char` · `ellipsis` · … |
| `lineHeight` · `letterSpacing` | |
| `gradientFrom`/`To` | Glyph gradient |
| `textShadow` | See §5 |

---

## 11. Universal props (any element)

Applied in `build_element` via `apply_visual_fx` / style helpers after the typed builder:

`gradient*` · `reflect*` · `sheen` · `fadeIn`/`Out` · `scale*` · `translate*` ·
`transformOrigin` · `overflow`/`clipRadius` · `filterBlur`/`backdropBlur` ·
`blendMode` · `min*`/`max*`/`aspectRatio` · `flexGrow`/`flexShrink` ·
`hover*` · `focusRing*` · `transition*` · `animateIn` · `opacity` · `position`/`top`…

Typed owners (`Rectangle`, `Stack`, `Text`) keep their native gradient paths;
other widgets get fill-gradient underpaint when `gradientFrom`/`To` are set.

---

## 12. Known limits (honest)

| Gap | Status |
| --- | ------ |
| Grid `minmax()` / named areas | Not yet — `fr` + span only |
| Sticky bottom/left/right | Only sticky-top in Scroll |
| `srcset` `w` descriptors | `Nx` only |
| SVG as live DOM | Rasterized texture |
| Full CSS `@keyframes` | Presets + multi-prop `transition` only |
| Padding/gap as `%` | Prefer px; `%` on width/height/x/y |
| Per-corner radius on Stack chrome | Uniform `radius` |
| `filterBlur` on huge regions | Falls back to mip dual-filter |

---

## 13. C / Rust map (for contributors)

| MUI | C | Rust (`mocida`) |
| --- | - | ---------------- |
| `filterBlur` | `UIWidget_SetFilterBlur` → `DrawWidgetContentBlur` | `Widget::filter_blur` |
| `backdropBlur` | `UIWidget_SetBackdropBlur` → `DrawGlassBackdropBlur` | `Widget::backdrop_blur` |
| `gradientDir: radial` | mode 4 | `gradient_mode` / `fill_gradient` |
| `gradientDir: conic` | mode 5 `DrawConicGradientRect` | same |
| `wrap` | `UIStack_SetWrap` | `Stack` wrap API |
| `columns: "1fr…"` | `UIGrid_SetColumnWeights` | `Grid` |
| `position` / sticky | `UIWidget_SetPositionMode` / `SetStickyInsets` | `Widget` |
| `overflow` + radius | Stack offscreen + rounded mask | `overflow_clip` |

Headers live under `mocida/src/headers/uikit/`. Keep this file and the headers
in sync when behavior changes (see `.skills/code-doc-parity.md`).

## Default controls and themes

New buttons use `UITheme_GetGlobal()` for their primary fill, text color, and corner radius. Set a light or dark `UITheme` before constructing widgets; use explicit MUI properties for one-off overrides. Default light and dark surfaces use neutral grays with one blue accent. Choose one primary action per region, provide a readable text label, and avoid relying on color alone for state. Theme changes affect newly created widgets; existing widgets keep their styles.

Default `Input` / `TextField` controls inherit the theme's surface, text, border, accent, and radius. Set `value` and `onChange` for editable signals; use a short placeholder as a hint, not as the only label. Explicit colors and radius override the theme. For device selection, display the active device name, provide a clear action to change it, and keep the selection when reopening the app.
