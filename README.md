# Mocida

**Build native desktop controls, liquid surfaces and interactive 3D scenes with one C toolkit.** Write a view in MocidaUI (`.mui`), bind controls to signals, then run it in a supported desktop host or in a browser with WebAssembly and WebGPU.

[**Launch the playground**](https://liy77.github.io/mocida/play/?example=native_liquid_controls) · [Watch the 20-second film](https://liy77.github.io/mocida/#film) · [Explore 64 examples](https://liy77.github.io/mocida/play/examples.html) · [Quick start](#quick-start) · [API reference](https://liy77.github.io/mocida/en/api.html)

[![Mocida — a live chrome monogram built with the MocidaUI renderer](site/showcase/media/cover.png)](https://liy77.github.io/mocida/)

The [interactive cover](https://liy77.github.io/mocida/) is a real [MocidaUI view](site/showcase/mark.mui). Press the **M** to send a wave across the surface. Switch to **Glass** to see the same contours refract the artwork behind them.

## Try the materials

| [LiquidMetal ↗](https://liy77.github.io/mocida/play/?example=native_liquid_controls) | [LiquidGlass ↗](https://liy77.github.io/mocida/play/?example=native_surface_lab) |
| --- | --- |
| [![Metal changing from chrome to gold as ripples travel across the surface](site/showcase/media/metal.gif)](https://liy77.github.io/mocida/play/?example=native_liquid_controls) | [![A glass lens bending the chart as it moves](site/showcase/media/glass.gif)](https://liy77.github.io/mocida/play/?example=native_surface_lab) |
| **Órbita** · Choose chrome, gold, gunmetal or rose. Adjust reflection, flow and iridescence. Set motion to zero to isolate the waves made by the pointer. [Read the view](mui/examples/native_liquid_controls.mui). | **Surface Lab** · Drag the lens towards the circle to merge their edges. Tune the tint, blur and refraction while the chart stays live. [Read the view](mui/examples/native_surface_lab.mui). |

Start with [this complete file](site/showcase/drop.mui). The surface moves on its own and reacts to the pointer.

```mui
App() {
  title: "Drop"
  width: 440
  height: 300
  background: #10141e
  entry: Drop
}

view Drop() {
  Stack(freeLayout: true, width: 440, height: 300) {
    Glass(x: 40, y: 40, width: 360, height: 220,
          radius: 56, effect: "liquid-metal",
          interactive: true, metalPreset: "chrome",
          flow: 0.85, flowSpeed: 0.5) {}
  }
}
```

In a composed layout, the same material system paints buttons, slider thumbs, switches, checkboxes, radio buttons, segmented controls, progress bars and field frames. Glass is the default for these controls. Set `material: "liquid-metal"` on a button to give it a moving finish.

[Try the glass menu and editors](https://liy77.github.io/mocida/play/?example=native_menu)
or [open the modal dialog](https://liy77.github.io/mocida/play/?example=native_dialog).
The [menu example](mui/examples/native_menu.mui) keeps text editing in the platform
controls and binds each menu item to a signal.

## Go from a slider to a scene

[![Moving the point light in the Prisma 3D example](site/showcase/media/prism.gif)](https://liy77.github.io/mocida/play/?example=native_prism)

| Open a live example | What to try | Source |
| --- | --- | --- |
| [Prisma](https://liy77.github.io/mocida/play/?example=native_prism) | Move a light past intersecting objects. Adjust opacity, bloom and depth of field. | [View](mui/examples/native_prism.mui) |
| [Nácar](https://liy77.github.io/mocida/play/?example=native_nacre) | Blend morph targets and tune a custom post-processing pass. | [View](mui/examples/native_nacre.mui) |
| [Glide](https://liy77.github.io/mocida/play/?example=native_rig) | Scrub the animation of a skinned GLB mesh. | [View](mui/examples/native_rig.mui) |
| [Lagoa](https://liy77.github.io/mocida/play/?example=native_composition) | Combine Canvas, glass and a live 3D viewport. | [View](mui/examples/native_composition.mui) |
| [ShaderPass](https://liy77.github.io/mocida/play/?example=native_shader) | Compare custom WGSL and HLSL shaders. | [View](mui/examples/native_shader.mui) |

[Watch all five studies](https://liy77.github.io/mocida/media/mocida.mp4) · [WebGPU setup](mocida/docs/MUI_WEBGPU.md) · [Platform coverage and limits](mocida/docs/PARITY.md)

The 3D examples need an active WebGPU adapter. If the browser cannot provide one, check graphics acceleration and restart the browser. The Windows native 3D runner uses Direct3D 12.

## Quick start

### Run a native desktop view

Clone [Mikasa](https://github.com/liy77/mikasa) beside this checkout so Cargo can find the language crates. Install Python 3.10+, CMake, Rust, libclang and the platform development tools listed in the [C SDK guide](mocida/README.md). From the repository root run

```sh
python build.py package
build/desktop/Release-3d/sdk/bin/mui-dev mui/examples/native_studio.mui
```

On Windows use `.\build.ps1 package` and the corresponding `mui-dev.exe`. The script prints the SDK directory. Use `python build.py test` to include the C regressions. Pass `--ui-only` to omit 3D or set `MOCIDA_NATIVE_WEBVIEW=1` to include the platform browser.

| Desktop | Controls | 3D | Optional browser |
| --- | --- | --- | --- |
| Windows | Win32 | Direct3D 12 | WebView2 |
| macOS | AppKit | Metal | WebKit |
| Linux | GTK 3 | Vulkan on X11 and Wayland | WebKitGTK |

`mui-dev` watches the source and preserves compatible signal values on reload. `mui-native` runs a view without a watcher. Add `--native-probe` before the path for a hidden smoke test. Unsupported views fail with a diagnostic. See the [coverage matrix](mocida/docs/PARITY.md) for platform limits.

### Run MocidaUI in a browser

With the adjacent Mikasa checkout, Rust, libclang, Emscripten, CMake and Ninja,
run from the repository root after activating emsdk.

```sh
rustup target add wasm32-unknown-emscripten
python build.py mui-web
python build.py serve
```

Open [localhost](http://localhost:8765). Only this computer is served until
`--allow lan` admits the local network or `--tunnel` opens a temporary
Cloudflare link; see [sharing a build](mocida/docs/MUI_WEBGPU.md#share-a-build). To publish renderer changes, use
`python build.py mui-web --update-site` and commit the matching JavaScript
and WebAssembly files in `site/runtime/` together. The [WebGPU host](mocida/docs/MUI_WEBGPU.md)
uses the same form model and runs in a browser.
The [3D studio](http://localhost:8765/?studio) connects a WebGPU scene and
a custom Canvas to the same slider. The Windows launcher can open
[the same document](mui/examples/native_gpu_studio.mui) with Direct3D 12.

### Materials in motion

[Watch Surface Lab](mocida/docs/MATERIAL_OPTICS.md#surface-lab) switch between
Chrome, Gold, Gunmetal and Rose and drag a live Liquid Glass lens across a chart.

Run the [Material optics](mui/examples/material_interaction.mui) view in the native host and
see the [recorded Liquid Glass and Liquid Metal demos](mocida/docs/NATIVE_UI.md#material-studio-demos).
The [material optics comparison](mocida/docs/MATERIAL_OPTICS.md) shows the
Chrome update, portable lens test, and the separate Apple-native control.

```sh
build/desktop/Release-3d/sdk/bin/mui-dev mui/examples/material_interaction.mui
```

Mocida can compose effects on individual surfaces and use portable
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

## License

Mocida is source-available under [MIT + NO CLAUDE (MITNC-1.0)](LICENSE.md),
using [The Shop’s template](https://github.com/the-shop/mitnc/blob/5230ebdd3ca877695d18482a0c079fd1074df595/LICENSE).
Section 2 defines the excluded parties and the terms for independent users.
This custom license applies to original Mocida work to the extent the authors hold the rights.
Third-party code and assets keep their own licenses, including
[the Rune-derived LiquidMetal reflection code](mocida/licenses/Rune-MIT.txt).

## Contributing

- Start with the [architecture map](mocida/docs/EXPERIMENTAL_GRAPHICS.md#pick-the-layer-you-need)
  to find the relevant source and tests.
- Run the [native desktop CI](.github/workflows/native-ui.yml) locally with
  the CMake presets. Use the [parity gates](mocida/docs/PARITY.md) to validate
  the same view on each platform.
- Run `cargo fmt` from `mocida-rs/` for Rust and `clang-format` on edited C
  files. `pre-commit` is optional and formats staged files.
