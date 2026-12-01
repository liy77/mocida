# Mocida C — visual polish & layout APIs {#visual}

Companion to the Doxygen main page. Documents the **CSS-parity** surface added
to `UIWidget` / `UIStack` / `UIRectangle` / `UIGrid` / `UIText`. MUI maps these
1:1 — see [`../../mui/STYLE.md`](../../mui/STYLE.md).

---

## Gradients

| API | Modes |
| --- | ----- |
| `UIRectangle_SetGradient` / `SetGradientMode` | 0=V, 1=H, 2=diag TL→BR, 3=diag TR→BL, 4=radial, 5=conic |
| `UIRectangle_SetGradientRadial` | shorthand mode 4 |
| `UIStack_SetBackgroundGradient` / `SetBackgroundGradientRadial` | stack chrome |
| `UIWidget_SetFillGradient` / `SetFillGradientStops` | underpaint on **any** widget (2–4 stops) |
| `UIText_SetGradient` | glyph fill |

Drawn via colored geometry (`DrawLinearGradientRect`, `DrawRadialGradientRect`,
`DrawConicGradientRect`, multi-stop helpers in `window_widgets.inc`).

---

## Blur

| API | Behavior |
| --- | -------- |
| `UIWidget_SetFilterBlur(w, px)` | CSS **`filter: blur`**. Desktop: **separable Gaussian** (σ≈px/2) for regions ≤512²; else mip dual-filter. Implemented in `DrawWidgetContentBlur`. |
| `UIWidget_SetBackdropBlur(w, px)` | CSS **`backdrop-filter: blur`**. Reuses `DrawGlassBackdropBlur` (mip dual-filter / Kawase-style) on the framebuffer behind the widget. |
| `UIGlass` + `UIGlass_SetBlur` | Material recipes (acrylic, liquid, vibrancy, …) |

Both blur paths set `g_glassBlurSeen` so the next frame uses an offscreen target
(required for reliable GPU capture). Frost-veil overlays were removed.

---

## Transform & motion

| API | Fields |
| --- | ------ |
| `UIWidget_SetScale` | `scaleX`, `scaleY` |
| `UIWidget_SetTranslate` | `translateX`, `translateY` |
| `UIWidget_SetTransformOrigin` | `originX`, `originY` (0–1) |
| `UIWidget_FadeTo` / `FadeFromTo` | tween `opacity` via `UIAnim` |
| `UIWidget_SetTransition` | default duration/ease for hover style changes |
| `UIWidget_SetHoverStyle` | hover bg / opacity / scale |
| `UIWidget_SetFocusRing` | focus outline |
| `UIWidget_DispatchPointerState` | engine hover/press from hit-test |

`rotation` (degrees) remains the classic field on `UIWidget`.

---

## Layout

| API | Meaning |
| --- | ------- |
| `UIStack_SetWrap` / `SetRowGap` | flex-wrap + cross-axis gap |
| `UI_STACK_ALIGN_STRETCH` | stretch cross-axis |
| `UIWidget_SetFlex` | `flexGrow` / `flexShrink` |
| `UIWidget_SetMinSize` / `SetMaxSize` / `SetAspectRatio` | constraints + clamps |
| `UIGrid_SetColumnWeights` | `fr`-style column weights |
| `UIWidget_SetGridSpan` | `gridColumnSpan` / `gridRowSpan` |
| `UIWidget_SetPositionMode` | 0 flow · 1 absolute · 2 fixed · 3 sticky |
| `UIWidget_SetStickyInsets` | sticky/fixed insets (`stickyTop` used in scroll) |

---

## Borders, corners, shadows, clip

| API | Notes |
| --- | ----- |
| `UIRectangle_SetCornerRadii` | TL/TR/BR/BL; SDF multi-radius when they differ |
| `UIRectangle_SetBorderStyle` | 0 solid · 1 dashed · 2 dotted |
| `UIRectangle_SetBorderWidths` | per-side |
| `UIRectangle_SetShadow` / `SetShadow2` | drop shadows; `UIShadow.inset` |
| `UIText_SetShadow` | text-shadow |
| `UIWidget_SetOverflowClip` | AABB scissor + `clipChildren`; Stack + radius uses offscreen rounded mask |
| `UIWidget_SetBlendMode` | 0 normal · 1 add · 2 multiply · 3 screen (custom blend) |
| `UIWidget_SetReflection` / `SetSheen` | polish highlights |

---

## Density / images

`UIApp_GetPixelDensityG()` — used by MUI `srcset` selection (`"a.png 1x, b.png 2x"`).

---

## Limits

- Sticky: **top** in scroll viewports first.
- Grid: `fr` + span; no `minmax()` / named areas yet.
- Rounded overflow mask: Stack path; generic AABB elsewhere.
- Huge `filterBlur` regions may use mip fallback instead of Gaussian.
- No SVG DOM — SVG assets rasterize through SDL_image / nanosvg.

Keep this file aligned with headers under `src/headers/uikit/`
(`.skills/code-doc-parity.md`).
