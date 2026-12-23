# Native composition (experimental)

The standalone MUI host covers two kinds of static composition without SDL:

- Full-window stretch columns, fixed-width horizontal rows, and their legacy `Stack` forms. `ZStack` layers use a fixed height, equal insets, and a shared alignment. The native launcher repositions centered/trailing layers on resize.
- Solid and gradient `Rectangle` (`Rect`, `Box`) layers, plus a transparent `MouseArea` for primary clicks, hover and drag. Mouse areas deliver a click only after a press and an in-bounds release; a drag starts after four logical points and cancels the click. They take one optional fixed-width decorative Text/Rectangle; inside a layered stack the rectangle is specified before the target.

See [native_layers.mui](../../mui/examples/native_layers.mui) and [native_mouse_events.mui](../../mui/examples/native_mouse_events.mui). Use an actual button instead of a MouseArea if the interaction needs keyboard or accessibility activation. Complex nested stacking, arbitrary offsets, dynamic stops, coordinate callback arguments and non-primary buttons still need the SDL implementation.

## Gradients and icons

[The color proof example](../../mui/examples/native_artwork.mui) combines two
linear gradients, a local image, a tinted glyph and an ordinary button.

- `Gradient(gradientFrom: #194d7e, gradientTo: #6dd6cf, gradientDir: horizontal, height: 66)`
  uses the same native paint path as Rectangle, Rect and Box. Supported
  directions are vertical (default), horizontal, diagonal, diagonalAlt,
  radial and conic. Both stops accept literal RGBA colors. Set radius in
  whole points up to 512. An optional borderColor enables an inside stroke
  with borderWidth in sixteenths of a point (default 1 point). Shape order,
  coverage and alpha also apply when a later Glass samples the backdrop.
- `Icon("assets/native-studio/orbit.png", size: 60)` uses the same bounded
  document-relative PNG/JPEG decoder as Image and preserves aspect ratio.
  A single size defaults to 18 logical points. Explicit width and height can
  override either axis. Symbol names, fallback maps and raster tint require SDL.
- `Icon(glyph: "★", size: 20, tint: #ffc05b)` uses a native text label with
  one literal Unicode scalar, an optional font family and an opaque tint
  (default white). Glyph coverage depends on the platform and chosen font.

## Native Canvas

In C, give `UINative_RunCanvasTree` a `UINativeCanvasBinding` array with one entry per control, non-NULL functions only for `UI_NATIVE_CANVAS` slots. The callback gets the existing `UICanvasPainter`: fill a rectangle, circle, simple polygon, or draw one line of UTF-8 text. Origin/size use logical local points. Windows uses Direct2D/DirectWrite, GTK uses Cairo/Pango, and AppKit uses Core Graphics/AppKit. The frame starts with theme paper and is clipped to the Canvas. Callbacks stay on the UI thread, never receive SDL/native handles, and repaint when the host invalidates them, not continuously.

A Rust painter can read a numeric binding with `p.signal("heading")` and draw
a line with `p.line((x1,y1),(x2,y2),width,rgba)`. The desktop studio example
registers its painter in mui-native. For JavaScript registration see
[WebGPU](MUI_WEBGPU.md).

For Rust MUI, register a backend-neutral closure with `mui_runtime::native::set_canvas_painter` and declare `Canvas(id: "...")`. This is separate from the SDL-native `mui_runtime::set_canvas_painter` registration, which still works without modification. Use a standalone Canvas or layer it above shapes and beneath a transparent MouseArea. The composed path in [Lagoa](../../mui/examples/native_composition.mui) also supports transparent Canvas geometry over a scene and glass. General Canvas/text overlap and scroll-nested Canvas remain unsupported.

[TabBarCanvas](../../mui/examples/native_tab_canvas.mui) uses the same newline-separated tab rows as SDL and paints a decorative strip only. It handles the active silhouette, optional accent, dividers, dirty/close marks and a numeric horizontal offset. No tab navigation, hover styling, label widgets or editable tabs are synthesized. For keyboard navigation use `TabBar`. Native operations do not yet implement SDL's general path/stroke/image/text-layout API.

## Verification

- A hidden Win32 form verifies actual stacked rectangle pixels, pointer targeting and cancellation, Canvas drawing, clipping and repaint across a resize. Run the native CMake preset and `ctest --preset native -R native-win32-layers` from `mocida/src/native`.
- The GTK Cairo test runs without a visible window and checks clipped, scaled shape and Pango pixels, separately from the GTK hosted form smoke.
