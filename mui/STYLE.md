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
| `hoverBackground` | Color while hovered |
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
