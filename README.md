<div align="center">

<img src="mocida/assets/banner.svg" alt="Mocida" width="100%"/>

<p>
  <img alt="C11" src="https://img.shields.io/badge/C-11-3949ab?style=flat-square">
  <img alt="Rust" src="https://img.shields.io/badge/Rust-bindings-ce422b?style=flat-square&logo=rust">
  <img alt="SDL3" src="https://img.shields.io/badge/SDL-3-2c5f9e?style=flat-square">
  <img alt="Platforms" src="https://img.shields.io/badge/platform-Windows%20%C2%B7%20macOS%20%C2%B7%20Linux%20%C2%B7%20Web-0078d4?style=flat-square">
  <img alt="License" src="https://img.shields.io/badge/license-MIT-22c55e?style=flat-square">
</p>

<p><b>Mocida</b> — native desktop controls and an SDL3 renderer for custom UI.<br/>
One C core, idiomatic Rust bindings, and a declarative MUI runtime for apps and 2.5D games.</p>

</div>

---

## Why Mocida

Open a form with the controls people know from their desktop. Switch to SDL3 for a custom interface, a canvas, or an entire game. Both paths can start from the same declarative MUI file.

**Experimental native desktop host, preferred by default for supported forms in `mui-dev`.** The host uses Win32 on Windows, AppKit on macOS, and GTK 3 on Linux. If the host or view is unsupported, automatic mode keeps the full scene on SDL. Existing `UIApp` and game render loops still use SDL.

| Layer | Role |
| ----- | ---- |
| **Native controls** ([C ABI](mocida/docs/NATIVE_UI.md)) | Desktop forms, OS events and a standalone C library without SDL |
| **C toolkit** (`mocida/`) | Widgets, layout, render, GPU/shaders, 2.5D scene, animation |
| **Rust** (`mocida-rs/`) | Safe FFI (`mocida-sys`) + builders (`mocida`) |
| **MUI** (`mui-runtime`, `mui-dev`) | Declarative `.mui` → live window; hot-reload; signals |

```
┌─────────────┐     FFI      ┌──────────────────┐
│  mocida (C) │ ───────────► │ mocida-rs        │
│  UIWidget   │  headers +   │  mocida-sys      │
│  UIScene3D  │  libmocida   │  mocida          │
│  UIAnim     │              │  mui-runtime     │
└─────────────┘              └──────────────────┘
        ▲                            ▲
        └──────── build.py ──────────┘
```

---

## Try the two interfaces

After the [full build](#quick-start), run these commands from the repository root. Close each window to try the next one.

```sh
# Orbit Studio: the same project font, image and controls on both hosts
./mocida-rs/target/release/mui-dev mui/examples/native_studio.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/native_studio.mui

# Per-panel glass and metal, with a live blur slider and finish toggle
./mocida-rs/target/release/mui-dev mui/examples/materials.mui
```

For forms without an SDL runtime, use the [standalone C library](mocida/docs/NATIVE_UI.md#standalone-c-library) or [`mui-native`](mocida/docs/NATIVE_UI.md#standalone-mui-runner). The full `mui-dev` build still links the SDL toolkit for compatibility. See the [feature matrix](mocida/docs/NATIVE_UI.md#current-coverage) and [Windows screenshots and comparison](mocida/docs/NATIVE_UI.md#orbit-studio-on-both-hosts).

The `ui-backend=` line identifies the host. Use `--ui-backend native` to require native controls instead of falling back. See [backend selection, prerequisites and probes](mocida/docs/NATIVE_UI.md) or inspect the [Orbit Studio demo](mui/examples/native_studio.mui), [minimal form](mui/examples/native_controls.mui) and [material studio](mui/examples/materials.mui).

See [how the project is organized](mocida/docs/EXPERIMENTAL_GRAPHICS.md#pick-the-layer-you-need): platform controls, the portable Canvas painter, and the experimental offscreen 3D API are separate layers. The graphics experiments do not replace the SDL game renderer.

[Native MUI coverage and release gates](mocida/docs/PARITY.md) tracks the remaining SDL-only components, properties and graphics paths.

[Shared appearance and anchors](mocida/docs/NATIVE_UI.md#shared-appearance-and-responsive-layout) shows which controls share visual defaults and how to verify their positions on both hosts.

## Capabilities

### UI

- Native controls: text, buttons, toggles, checkboxes, sliders, determinate progress bars, single-line inputs and local PNG/JPEG images. Add a project font without installing it system-wide. Layout and events use a small [C interface](mocida/src/headers/uikit/native.h); the full renderer is not required for C-only forms.
- Portable Liquid Glass and Liquid Metal: a lightweight window backdrop on native hosts, or composited `Glass` regions on SDL. No extra decorative bars across panel tops. Set `MOCIDA_REDUCE_TRANSPARENCY=1` to use solid surfaces.

- Component model on one `UIWidget` envelope: stacks (flex wrap / grow / shrink / stretch), text, buttons, inputs, dialogs, tabs, scroll/grid (`fr` + span), image (`srcset`), video, glass/backdrop, file drop, WebView.
- Visual polish: multi-stop / radial / conic gradients, separable Gaussian `filterBlur`, `backdropBlur`, sheen/reflection, inset shadows, dashed borders, per-corner radii, scale/translate, hover/focus transitions, sticky/fixed, `%`/`vw`/`vh`/`rem` in MUI.
- Analytic-coverage anti-aliasing, SDF shadows, MSAA / SSAA / FXAA / TAA.
- Hardware render drivers when available; software + light profile on weak or headless machines.
- Docs: [`mui/STYLE.md`](mui/STYLE.md) (MUI props) · [`mocida/docs/VISUAL.md`](mocida/docs/VISUAL.md) (C APIs).

### Graphics — shaders & 2.5D / 3D

Built for Mocidad-style **2D with native 2.5D** (and 3D-aux props), exposed to C, Rust, and MUI:

| API | Purpose |
| --- | ------- |
| `UIGpu` | Soft SDL_GPU device — never hard-fails; reports driver & shader support |
| `UIShader` | Library with built-ins `unlit`, `lit_sprite`, `hd2d` + custom Metal/HLSL/GLSL/WGSL/SPIR-V passes |
| `UIScene3D` | Depth-sorted sprites, point lights, camera, meshes; paints via GPU path or CPU lighting fallback |

```c
UIScene3D* scene = UIScene3D_Create(960, 540);
UIScene3D_UseShader(scene, "hd2d");
UIScene3D_AddSprite(scene, "hero.png", 120, 80, 12, 64, 64);
UIScene3D_AddPointLight(scene, 200, 100, 0, 220, 1.4f, UI_COLOR_ORANGE);
```

```mui
Scene3D(width: 960, height: 540, shader: "hd2d") {
  Sprite3D("hero.png", x: 120, y: 80, z: 12, width: 64, height: 64, billboard: "yAxis", castsShadow: true)
  PointLight(x: 200, y: 100, radius: 220, intensity: 1.4, color: #ff9900)
  ShaderPass("water", vertex: "shaders/water.vert", fragment: "shaders/water.frag")
}
```

Modes: `Mode2D` · `Mode25D` (HD-2D) · `Mode3DAux`. Custom `ShaderPass` registrations stay selectable even when a device falls back to software — the scene approximates lighting instead of aborting the frame.

### Animation

Tween and timeline system shared by UI and scenes:

- Float tweens (`UIAnim_To` / `FromTo`) with Penner easings, sine/expo/bounce/back
- Timelines: delayed tracks, stagger, loop, per-timeline pause, callbacks
- Global pause / time scale (256 concurrent tweens)

```c
UIAnimTimeline* intro = UIAnimTimeline_Create();
UIAnimTimeline_AddFromTo(intro, &opacity, 0.f, 1.f, 0, 400, UI_EASE_OUT_CUBIC);
UIAnimTimeline_Stagger(intro, targets, n, 1.f, 300, 0, 40, UI_EASE_OUT_BACK);
UIAnimTimeline_Play(intro);
```

### Debug & quality

Logger (terminal / file / TCP), Chrome-Trace profiler, bounds/FPS/overdraw overlays (F8–F12), crash dumps, optional mimalloc and sanitizers.

---

## Quick start

**Native controls only** (C11, CMake 3.20+ for these commands; no Rust or SDL checkout). Install GTK 3.22+ development files and `pkg-config` on Linux to enable the GTK host; [headless instructions](mocida/docs/NATIVE_UI.md#test-the-native-host) cover test machines without a display.

```sh
cmake -S mocida/src/native -B build/native -DMOCIDA_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/native --config Release
ctest --test-dir build/native -C Release --output-on-failure
```

**Full build** (including `mui-dev`, SDL, Rust and C). Install Rust and libclang, and check out [Mikasa](https://github.com/liy77/mikasa) alongside this repository. The [MUI runtime](mocida-rs/mui-runtime/Cargo.toml) reads its parser crates from `../mikasa/crates/`.

```sh
python mocida/setup.py --skip-build  # bootstrap C dependencies on a new machine
python build.py --config release
```

| Command | Effect |
| ------- | ------ |
| `python build.py` | Full graph, Debug |
| `python build.py c` / `rust` | C only / C followed by Rust |
| `python build.py --force` | Clean rebuild |
| `python build.py --verbose` | Full compiler / cargo log |
| `python mocida/docs.py --serve` | Doxygen locally |

Environment set for Cargo by `build.py`: `MOCIDA_INCLUDE_DIR`, `MOCIDA_LIB_DIR`, optional `MOCIDA_LIB_NAME` / `MOCIDA_STATIC`.

---

## Rust

```rust
use mocida::{Button, FontStyle, Scene3D, ShaderLibrary, Ease, Timeline};

let button = Button::new("Play", 18.0)?
    .on_click(|_| { /* … */ })
    .into_widget()?;

let mut scene = Scene3D::new(960.0, 540.0)?
    .own_shader_library(ShaderLibrary::new(None)?)
    .use_shader("hd2d")?;
scene.add_sprite("hero.png", 120.0, 80.0, 12.0, 64.0, 64.0)?;
```

Docs: [`mocida-rs/README.md`](mocida-rs/README.md) · [`mocida-rs/EXAMPLES.md`](mocida-rs/EXAMPLES.md)

---

## Repository layout

| Path | Contents |
| ---- | -------- |
| [`mocida/`](mocida/README.md) | C toolkit (native + SDL3, headers under `src/headers/uikit/`) |
| [`mocida/docs/`](mocida/docs/mainpage.md) | Doxygen main page + [`VISUAL.md`](mocida/docs/VISUAL.md) polish APIs |
| [`mocida-rs/`](mocida-rs/README.md) | `mocida-sys`, `mocida`, `mui-runtime`, `mui-dev` |
| [`mui/`](mui/README.md) | Language + [`STYLE.md`](mui/STYLE.md) + examples |
| `build.py` · `setup.py` | Cross-platform orchestrator and bootstrap |
| `.github/` | CI |

---

## Status

**Shipped**

- [x] Widget model, layout, AA / shadows / post-AA, debug stack
- [x] Canvas 2D, fonts, assets, video/audio (platform backends)
- [x] `UIGpu` / `UIShader` / `UIScene3D` foundations + MUI `Scene3D`
- [x] Tween + timeline animation (`UIAnim` / `UIAnimTimeline`)
- [x] Rust FFI + builders; MUI reactive views & hot-reload
- [x] CSS-parity polish: gradients (incl. radial/conic), Gaussian/backdrop blur, flex-wrap, `%`/vw/vh/rem, sticky/fixed, grid `fr`/span, rounded overflow clip, srcset, animateIn

**Next**

- [ ] Full GPU shader compile/upload for custom passes (Metal/DXIL/SPIR-V)
- [ ] Soft/RT shadow maps and GPU particles on the Scene3D path
- [ ] MUI richer hot-reload reconcile + handler interpreter
- [ ] Grid `minmax()` / areas; sticky insets beyond top; multi-track keyframes from MUI
- [ ] SVG as live vector DOM (today: raster)

---

## Contributing hygiene

Pre-commit formats **staged files only**:

```sh
pipx install pre-commit && pre-commit install
```

- **C** — `clang-format` on `mocida/src` (vendored SDL trees excluded)
- **Rust** — `cargo fmt` on `mocida-rs/` (`rust-toolchain.toml` pins `rustfmt`)

WSL sync helper: [`sync-from-windows.sh`](sync-from-windows.sh).

---

<div align="center"><sub>MIT · C11 + Rust · SDL3 · UI · shaders · 2.5D · animation</sub></div>
