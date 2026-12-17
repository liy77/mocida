# Static native icons

`Icon` uses the real image, font glyph or system symbol you specify. It
does not substitute a stock button icon or draw a placeholder.

```mui
Icon("assets/icons/play.png", size: 40, tint: #48E2AC, radius: 8)
Icon("play.fill", fallback: "mocida://icons/play.png", width: 48, height: 40)
Icon(glyph: "★", fontFamily: "sans-serif", size: 25, width: 40, height: 40)
```

- **Local raster:** static PNG/JPEG is decoded by GTK, WIC or ImageIO.
  The source is document-relative and stays within the document folder.
  The existing RGB channels are multiplied by the literal ARGB tint;
  transparency, centered aspect fit, rounded clip and nearest scaling
  with `antialiasing: false` are supported. The ordinary Image widget
  remains unchanged.
- **Symbol:** on macOS 11+ the AppKit SF Symbol is used directly through
  the system catalog (matching SDL's symbol behavior on Apple). On
  Windows and Linux an explicit local `fallback:` wins. Otherwise the
  same alias table as SDL maps e.g. `play.fill` to
  `mocida://icons/play.png`, with `icons/<symbol>.png` for other names.
  An unregistered local `mocida://key.png` looks first for
  `<document>/key.png`, then `<document>/assets/key.png`. The app must
  supply that file. A missing key or symbol fails native preflight.
- **Glyph:** the literal glyph is drawn with the named system font or
  a private font alias declared by the document. Supply enough height
  for the native font line. Glyphs use an opaque tint and do not inherit
  bitmap rounding or bitmap interpolation.

One native form supports up to 32 raster/symbol icons. Source images are
limited to 512×512 pixels; decoded images are reused. The standalone
launcher does not interpret the full SDL `app.bundle` metadata/registry,
network URLs, SVG, animated images, dynamic asset expressions or custom
placement modifiers. They remain on the full host rather than being
silently opened from a different source.

The example is [`mui/examples/native_icons.mui`](../../mui/examples/native_icons.mui).
With the standalone runner, pass `--native-probe` to exercise the real
form route. The GTK test inspects actual native Cairo output for untinted,
green-modulated, translucent and clipped variants:

```sh
cmake -S mocida/src/native -B build/native -DMOCIDA_BUILD_TESTS=ON
cmake --build build/native
ctest --test-dir build/native -V -R '^native-gtk-icon$'
```

The included play triangle was created for this example. No SF Symbols
graphics or system font files are shipped.
