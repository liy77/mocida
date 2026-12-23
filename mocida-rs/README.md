<p align="center">
  <img src="assets/banner.svg" alt="mocida.rs Rust bindings" width="100%">
</p>

# mocida.rs

Rust bindings and declarative MUI tools for [Mocida](../README.md). The C
toolkit owns rendering and platform event handling. Rust provides typed
builders, managed handles and reactive views. The workspace path stays
`mocida-rs/`; existing Cargo package names are unchanged.

| Package | Role |
| --- | --- |
| [`mocida-sys`](mocida-sys/) | Raw C bindings and native library linking. |
| [`mocida`](mocida/) | High-level Rust API for widgets, events, signals, assets and scenes. |
| [`mui-runtime`](mui-runtime/) | Builds declarative `.mui` views and selects a supported native or SDL host. |
| [`mui-dev`](mui-dev/) | Live preview, hot reload and desktop device-frame simulation. Also builds the strict native-only `mui-native` binary with an opt-in feature. |

## Quick start

From the repository root, follow the [full build](../README.md#build-the-full-toolkit-and-live-preview).
Then open an example with the build's launcher:

```sh
./mocida-rs/target/release/mui-dev --ui-backend native mui/examples/native_controls.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/materials.mui
```

The same program can select native forms automatically. Strict native mode
rejects unsupported views; the hybrid binary still links SDL. For an executable
that doesn't link SDL, follow the [`mui-native` build and probe](../mocida/docs/NATIVE_UI.md#standalone-mui-runner).
[Device-frame simulation](#device-simulator) and the production Canvas and 3D
paths use the SDL renderer.

## Building

Use the workspace's [stable Rust toolchain](rust-toolchain.toml), libclang
for bindgen and a built C library with matching headers. Take the runtime
libraries from that same build; don't mix the header or DLL versions. The
full build invokes Cargo with these settings for you.

For a manual build, set paths to the correct headers and library directory.
For example, from `mocida-rs/` on Windows:

```powershell
$env:MOCIDA_INCLUDE_DIR = (Resolve-Path '../mocida/src/headers').Path
$env:MOCIDA_LIB_DIR = 'C:\path\to\your\mocida-build'
cargo build --release -p mocida
cargo run --release -p mocida --example hello_world
```

Put the matching DLLs beside the executable, or make the matching shared
libraries discoverable by your Unix loader. The full MUI tool build also needs
[Mikasa](https://github.com/liy77/mikasa) in a sibling checkout.

| Setting | Use |
| --- | --- |
| `MOCIDA_INCLUDE_DIR` / `MOCIDA_LIB_DIR` | Bindgen headers and the library to link. |
| `MOCIDA_LIB_NAME` | Override the link name, normally `mocida`. |
| `MOCIDA_STATIC=1` | Select static linking when the library and its dependencies support it. |
| `SDL3_INCLUDE_DIR` | SDL SDK headers when enabling `mocida-sys/sdl3-headers`; the default bindings have type shims. |

## Hello world

This application uses the SDL-backed Rust `App` interface. For an ordinary
native desktop form, use the [native MUI example](../mui/examples/native_controls.mui).

```rust
use mocida::{App, Children, Color, Text};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut app = App::new("Hello, mocida.rs", 640, 360)?;
    app.set_background_color(Color::rgb(245, 247, 250));

    mocida::text::search_fonts();
    let title = Text::new("Hello, Rust!", 28.0)?
        .color(Color::rgb(24, 36, 54))
        .into_widget_sized(580.0, 64.0)?
        .position(28.0, 24.0);

    let mut children = Children::new(1)?;
    children.add(title)?;
    app.set_children(children);
    app.show().run();
    Ok(())
}
```

The bundled [`hello_world`](mocida/examples/hello_world.rs) goes further with
event callbacks, styled controls and frame limits. More launches are in
[EXAMPLES.md](EXAMPLES.md).

## API coverage

- **UI and input:** [widget builders](mocida/src/), reusable children, text,
  images, events and signals. Keep UI calls on the UI thread.
- **Graphics and animation:** Canvas, built-in 2.5D passes and animations
  through the full toolkit. See the [coverage matrix](../mocida/docs/PARITY.md)
  before treating an experimental native C API as an available MUI feature.
- **Raw FFI:** `mocida::sys` exposes generated bindings when the high-level
  API does not cover a C function. Calls through it have the C API's lifetime
  and thread requirements.

## Device simulator

```sh
mui-dev --list-devices
mui-dev --device iphone-17-pro app.mui
mui-dev --device pixel-9-pro --device-color hazel --landscape app.mui
```

This is an SDL desktop preview at the chosen device's dimensions and safe
area. It does not produce an iOS or Android binary. Device art comes from
[device-frames-media](https://github.com/jonnyjackson26/device-frames-media)
and is cached when first used.

## Ownership

Move widgets into their parent through the Rust builders. The owning C tree
releases the widgets; do not retain raw pointers after that tree is destroyed.
A moved button transfers the registered click closure to the widget lifetime.
Raw pointers passed through `mocida::sys` still require manual care.

Mocida and its Rust bindings use the [Mocida MIT + NO CLAUDE license](../LICENSE.md) (MITNC-1.0). Third-party components retain their original licenses.
