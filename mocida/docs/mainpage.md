# Mocida {#mainpage}

> Modular UI toolkit in C, built on top of
> [SDL3](https://github.com/libsdl-org/SDL). Focused on visual quality
> (analytic-coverage anti-aliasing, SDF-based drop shadows, configurable
> MSAA) and a simple, typed API.

---

## Overview

A Mocida program is built around these pieces:

| Concept                     | Header                | What it does                                                                                |
|-----------------------------|-----------------------|---------------------------------------------------------------------------------------------|
| `UIApp`                     | @ref app.h            | Application lifecycle, window, event loop, FPS target, render quality, pixel density.     |
| `UIWindow`                  | @ref window.h         | SDL window + renderer; owns the per-frame render pass; OS backdrops.                        |
| `UIWidget`                  | @ref widget.h         | Envelope: size, z, opacity, transform, flex, blur, gradients, hover/focus, clip.            |
| `UIStack`                   | @ref stack.h          | Flex row/column: align/justify/stretch, wrap, rowGap, bg gradient.                          |
| `UIGrid`                    | @ref container.h      | Fixed or `fr`-weighted columns; cell spans.                                                 |
| `UIScroll`                  | @ref container.h      | Scroll viewport; sticky-top descendants.                                                    |
| `UIRectangle`               | @ref rect.h           | Rounded rect: per-corner radii, dashed borders, multi/inset shadows, gradients.             |
| `UIText`                    | @ref text.h           | TTF text: glyph gradient, text-shadow, wrap modes.                                          |
| `UIImage`                   | @ref image.h          | PNG/JPG/BMP/SVG (raster), fill modes, tint, rounded.                                        |
| `UIGlass`                   | @ref glass.h          | Region backdrop-filter materials (acrylic / liquid / vibrancy / …).                         |
| `UIButton`                  | @ref button.h         | NORMAL/HOVER/PRESSED/DISABLED + `onClick`.                                                  |
| `UIShadow`                  | @ref shadow.h         | CSS-like drop shadow (offset, blur, spread, color, inset).                                  |
| `UIAnim`                    | @ref anim.h           | Float tweens + timelines (ease, stagger, loop).                                             |
| `UIChildren`                | @ref children.h       | Z-ordered widget list.                                                                      |
| `UIAlignment`               | @ref alignment.h      | Align one widget relative to another (V/H + target).                                        |

**Visual polish (gradients, Gaussian blur, flex-wrap, position, …):** see
[VISUAL.md](VISUAL.md). MUI prop catalogue: [`../../mui/STYLE.md`](../../mui/STYLE.md).

---

## Building

First time on a fresh PC:

```sh
# from the project root (same command on Windows / Linux / macOS)
python setup.py
```

That will install (if missing) Git, CMake, LLVM/clang, Ninja, and Make
via winget; bootstrap a local vcpkg + libcurl; clone SDL/SDL_image/SDL_ttf
at pinned commits; and run the first build.

After that, incremental builds are just:

```sh
python build.py            # Debug
python release.py          # Release + distribution zip
python build.py --clean    # force CMake reconfiguration
```

Each file in `tests/` becomes its own executable:

```bat
.\build\win32\demo.exe              :: original demo
.\build\win32\test_image.exe        :: fill-mode gallery + tint
.\build\win32\test_shadows.exe      :: drop shadows + icon
.\build\win32\test_quality.exe      :: cycles MSAA LOW/MEDIUM/HIGH/ULTRA
.\build\win32\test_button.exe       :: interactive buttons
.\build\win32\test_fps.exe          :: FPS cap cycle
```

---

## Hello World

```c
#include <uikit/app.h>

int main(void) {
    UIApp* app = UIApp_Create("My app", 800, 600);

    UIApp_SetWindowIcon(app, "assets/logo.svg");
    UISearchFonts();

    UIChildren* children = UIChildren_Create(8);

    UIButton* btn = UIButton_Create("Click me", 22.0f);
    UIButton_SetFontFamily(btn, UIGetFont("Arial"));
    UIButton_SetRadius(btn, 8.0f);
    UIButton_SetShadow(btn, UI_SHADOW_DEFAULT);

    UIWidget* w = widgcs(btn, 220.0f, 56.0f);
    UIWidget_SetPosition(w, 290.0f, 270.0f);
    UIChildren_Add(children, w);

    UIApp_SetChildren(app, children);
    UIApp_SetBackgroundColor(app, (UIColor){ 248, 250, 252, 1.0f });

    UIApp_ShowWindow(app);
    UIApp_Run(app);
    UIApp_Destroy(app);
    return 0;
}
```

---

## Visual quality pipeline

- **Analytic-coverage AA on the CPU.** For circles and rounded corners,
  the renderer computes `coverage = samples_inside / N^2` per pixel of
  the cached texture. N is tunable via `UIApp_SetRenderQuality`. The
  result matches what 16x or 64x MSAA would produce, but is
  mathematically exact and consistent across backends (D3D11/12,
  Vulkan, OpenGL, Metal).
- **SDF-based drop shadows.** `RasterizeShadowMask` uses the signed-distance
  function of a rounded rect with a smoothstep falloff. Soft edges in one
  pass — no multi-pass blur needed for shadows.
- **Gradients.** Linear, diagonal, radial, and conic fills on rectangles,
  stacks, text glyphs, and any widget underpaint.
- **Blur.** `filterBlur` = separable Gaussian on the painted rect (mip
  fallback for huge/Web regions). `backdropBlur` / `UIGlass` = mip dual-filter
  over the framebuffer behind the widget (same family as CSS backdrop-filter).
- **Texture cache.** Circles cached by display size; shadows cached by
  `(w, h, radius, blur, spread)`. Color via `SDL_SetTextureColorMod`.

Details and API tables: [VISUAL.md](VISUAL.md).

---

## Generating these docs

If `doxygen` is on the PATH:

```bat
python docs.py                           :: from the repo root
:: or, from a configured build dir:
cmake --build build --target docs
```

The site lands in `docs/generated/html/index.html`.

To install Doxygen on Windows:

```bat
winget install --id DimitriVanHeesch.Doxygen
```
