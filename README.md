<p align="center">
  <img src="mocida/assets/banner.svg" alt="Mocida" width="100%">
</p>

<h1 align="center">Mocida</h1>

<p align="center"><strong>Native desktop controls and an SDL3 renderer, from one C toolkit.</strong><br>
Build a form with platform widgets, or use the full renderer for custom UI, Canvas and 2.5D scenes.</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#choose-a-host">Choose a host</a> ·
  <a href="#capabilities">Capabilities</a> ·
  <a href="#packages">Packages</a>
</p>

| Win32 controls | SDL3 compatibility renderer |
| --- | --- |
| ![Orbit Studio using real Windows desktop controls](mocida/docs/images/native-studio/win32.png) | ![The same Orbit Studio MUI file on SDL with Direct3D 12](mocida/docs/images/native-studio/sdl.png) |

The images show the same [Orbit Studio](mui/examples/native_studio.mui) file,
project font and local image on Windows. See the [capture method and measured comparisons](mocida/docs/NATIVE_UI.md#orbit-studio-on-both-hosts).

## Quick start

### Try a native form without SDL

From the repository root, use CMake 3.21+ to build the standalone C library and
run its platform tests. Install the [native build prerequisites](mocida/docs/NATIVE_UI.md#standalone-c-library)
for your operating system first. The tests need a desktop session or a virtual
display on Linux.

```sh
cd mocida/src/native
cmake --preset native
cmake --build --preset native --parallel 2
ctest --preset native
```

To open a `.mui` file without SDL, build the [standalone `mui-native` runner](mocida/docs/NATIVE_UI.md#standalone-mui-runner).
Its supported forms use Win32, AppKit or GTK 3. It reports unsupported views
instead of silently loading another host.

### Build the full toolkit and live preview

Install Rust, libclang and the C dependencies for your OS. Check out
[Mikasa](https://github.com/liy77/mikasa) beside this repository; the Rust
workspace uses its local parser crates. Run from the repository root:

```sh
python mocida/setup.py --skip-build
python build.py --config release
```

Use `python build.py c --tests --config release` for just the C library and
tests. See [mocida.rs](mocida-rs/README.md) for linking from Rust and running
examples. The Windows runner is `mui-dev.exe`.

## Choose a host

After the full build, try the same MUI file first with automatic selection,
then with SDL. Close each window before opening the next:

```sh
./mocida-rs/target/release/mui-dev mui/examples/native_studio.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/native_studio.mui
```

| Select | What happens |
| --- | --- |
| `auto` (default) | Prefer the platform host for an eligible form. Otherwise keep the whole view on SDL. |
| `native` | Require a native host. Unsupported controls or styles fail explicitly. |
| `sdl` | Use the full renderer for custom visuals, Canvas, games or automation. |

Check the `ui-backend=` line to see what actually ran. The hybrid `mui-dev`
binary links the full renderer even when a form uses native controls.
See [host selection and supported forms](mocida/docs/NATIVE_UI.md).

## Capabilities

| Layer | Windows | macOS | Linux |
| --- | --- | --- | --- |
| Native MUI forms · supported subset | Win32 | AppKit | GTK 3 |
| Full MUI widgets, Canvas and production `Scene3D` | SDL3 | SDL3 | SDL3 |
| Experimental SDL-free 3D mesh presentation | Direct3D 12 / Win32 | Metal / CAMetalLayer | Vulkan / X11 or XWayland |

The native host covers bounded stacks and anchors, common inputs, local still
images, project fonts, vertical scrolling, tab strips and plain segmented selection. The full
SDL toolkit adds composition, styled widgets, scripts, richer layout, animation,
Canvas and scene passes. The [checked MUI inventory](mocida/docs/PARITY.md)
lists both subsets and gaps; it does not imply full parity.

The [portable Canvas painter](mocida/docs/EXPERIMENTAL_GRAPHICS.md#canvas-painter-win32-no-sdl)
and [native 3D mesh targets](mocida/src/native/scene3d/README.md) are opt-in C
APIs. They do not replace the production MUI Canvas or Scene3D paths. The
graphics documentation distinguishes hardware tests from hosted or software
runs: Linux X11 pixels were verified with a Mesa CPU driver, not direct
Wayland or a physical Linux GPU.

### Materials in motion

[Watch Surface Lab](mocida/docs/MATERIAL_OPTICS.md#surface-lab) switch between
Chrome, Gold, Gunmetal and Rose and drag a live Liquid Glass lens across a chart.

Run the [Material optics](mui/examples/material_interaction.mui) view in the full renderer and
see the [recorded Liquid Glass and Liquid Metal demos](mocida/docs/NATIVE_UI.md#material-studio-demos).
The [material optics comparison](mocida/docs/MATERIAL_OPTICS.md) shows the
Chrome update, portable lens test, and the separate Apple-native control.

```sh
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/material_interaction.mui
```

Mocida can compose effects on individual SDL surfaces and use portable
Glass, Metal and Vibrancy for window backdrops on native hosts. `MOCIDA_REDUCE_TRANSPARENCY=1`
uses solid backdrops. See [MUI styling](mui/STYLE.md) for the documented
properties and which host accepts them.

## Packages

| Project | Start here |
| --- | --- |
| **Mocida C** | [Toolkit, headers and C examples](mocida/README.md) |
| **mocida.rs** | [Rust builders, FFI and MUI launchers](mocida-rs/README.md). The Cargo workspace remains at `mocida-rs/`. |
| **mocida.js** | [TypeScript authoring, host adapter and shared appearance](mocida.js/README.md). Rust-shaped builders, not the in-process Rust API. |
| **MUI** | [Language and examples](mui/README.md) · [Styling reference](mui/STYLE.md) |

## Contributing

- Start with the [architecture map](mocida/docs/EXPERIMENTAL_GRAPHICS.md#pick-the-layer-you-need)
  to find the relevant source and tests.
- Run the [native desktop CI](.github/workflows/native-ui.yml) locally with
  the CMake presets. Use the [parity gates](mocida/docs/PARITY.md) to validate
  the same app on both hosts.
- Run `cargo fmt` from `mocida-rs/` for Rust and `clang-format` on edited C
  files. `pre-commit` is optional and formats staged files.
