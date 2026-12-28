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
| [`mui-runtime`](mui-runtime/) | Builds declarative views using the native platform host. |
| [`mui-dev`](mui-dev/) | Live preview, packaged application launcher and signal host. |

## Quick start

Follow the [desktop build](../README.md#quick-start) with the Mikasa checkout beside this repository. From the repository root run

```sh
python build.py package
build/desktop/Release-3d/sdk/bin/mui-dev mui/examples/native_controls.mui
build/desktop/Release-3d/sdk/bin/mui-native --native-probe mui/examples/materials.mui
```

Use the SDK path printed by the build if you enable WebView or omit the scene library. Platform features vary. See the [coverage guide](../mocida/docs/PARITY.md).

## Building

For a manual UI-only build from the repository root after `python build.py all --ui-only` use

```powershell
$env:MOCIDA_INCLUDE_DIR = (Resolve-Path 'mocida/src/headers').Path
$env:MOCIDA_LIB_DIR = (Resolve-Path 'build/desktop/Release/sdk/lib').Path
cargo build --locked --manifest-path mocida-rs/Cargo.toml --profile native -p mui-dev --bin mui-native
cargo test --locked --manifest-path mocida-rs/Cargo.toml --profile native -p mui-dev --test native_controls -- --include-ignored
```

The native profile enables link-time optimization. The SDK links the static `mocida_native` archive. `MOCIDA_LIB_NAME` may be omitted. Add `native-scene3d` with `MOCIDA_NATIVE_SCENE3D_LIB_DIR` set to the scene archive directory for 3D.

## Migration from the widget renderer

Move preview files to native MUI views. The device simulator, script driver and old Rust widget builders depend on the retired renderer. Their source remains for migration. The following table records those historical bindings and does not describe symbols exported by the new SDK.

| Header              | Module                | Highlights                                                                |
| ------------------- | --------------------- | ------------------------------------------------------------------------- |
| `app.h`             | `app`                 | `App` (background, FPS, AA, render driver, AppId, callbacks).             |
| `window.h`          | `window`              | `Window` view + global MSAA / TAA / cache knobs.                          |
| `widget.h`          | `widget`              | `Widget` with RAII + builders + focus helpers.                            |
| `alignment.h`       | `alignment`           | `Align`, `Alignment`, `Widget::align` / `align_to_parent`.                |
| `color.h`           | `color`               | `Color` with `repr(C)` layout match, predefined constants.                |
| `rect.h`            | `rect`                | `Rectangle` builder.                                                      |
| `text.h`            | `text`                | `Text`, `WrapMode`, `TextHAlign`/`VAlign`, `load_font` / `get_font` ([font stacks and MUI components](MUI_COMPONENTS.md)).   |
| `button.h`          | `button`              | `Button` + state-style table + `on_click` closure trampoline.             |
| `shadow.h`          | `shadow`              | `Shadow` (matches `UI_SHADOW_DEFAULT` exactly).                           |
| `children.h`        | `children`            | `Children` collection + `get_by_id` / `sort_by_z` / `relayout`.           |
| `event.h`           | `event`               | `Event::FramerateChanged` + `EventData::fps`.                             |
| `reactive.h`        | `reactive`            | Generic `Signal<T>` (`i32`/`f32`/`bool`/`String`/`Opaque`) + `Subscription`. |
| `bind.h`            | `bind`                | `Binding` — declarative signal → widget hookups.                          |
| `popup.h`           | `popup`               | `Tooltip`, `Menu`, `Dropdown` with callback trampolines.                  |
| `mouse_area.h`      | `mouse_area`          | `MouseArea` + all nine `MouseAreaEvent` slots, drag bounds.               |
| `cursor.h`          | `cursor`              | `Cursor` enum + `apply` / `shutdown`.                                     |
| `image.h`           | `image`               | `Image` + `FillMode` + `ImageLoadState`.                                  |
| `container.h`       | `container`           | `Grid`, `Scroll`, `ListView`, `GridView`.                                 |
| `stack.h`           | `stack`               | `Stack` (vertical / horizontal) with spacing + padding.                   |
| `controls.h`        | `controls`            | `Checkbox`, `Slider`, `ProgressBar`, `Spinner`, `Switch`, `RadioButton`.  |
| `textfield.h`       | `textfield`           | `TextField` + `on_change` / `on_submit` + placeholder + caret blink.      |
| `textarea.h`        | `textarea`            | `TextArea` + `on_change` + wrap modes.                                    |
| `dialog.h`          | `dialog`              | `Dialog` + `on_dismiss` + backdrop dismissal.                             |
| `tab.h`             | `tab`                 | `TabView` + `on_change`.                                                  |
| `theme.h`           | `theme`               | `Theme::light` / `dark` / `global` + `install`.                           |
| `clipboard.h`       | `clipboard`           | `get_text` / `set_text` / `clear` / `has_text`.                           |
| `file_dialog.h`     | `file_dialog`         | `open` / `save` with `FnOnce` outcome callback.                           |
| `file_drop.h`       | `file_drop`           | `FileDrop` widget + `on_drop` callback.                                   |
| `anim.h`            | `anim`                | `anim::to` + `Ease` curves + on-done callback.                            |
| `sound.h`           | `sound`               | `Sound` (WAV load, play, stop, gain).                                     |
| `video.h`           | `video`               | `Video` (play, pause, seek, volume, fill mode, on-ended).                 |
| `webview.h`         | `webview`             | `WebView` (nav, scripting, isolated env, request interception).           |
| `webview_dcomp.h`   | `webview_dcomp`       | Windows-only DComp + D2D overlay wrappers, `WebViewOptions`.              |
| `debug.h`           | `debug`               | `LogLevel`, sinks (terminal / file / TCP / custom), `log` / leak tracker. |
| `profile.h`         | `profile`             | `FrameStats`, trace start / stop / save, RAII `Scope`.                    |
| `overlay.h`         | `overlay`             | `OverlayFlag` + `set_enabled` / `set_flags` / `toggle_flag` / `handle_scancode` (opt-in; F9·F10·F8·F12). |
| `crash.h`           | `crash`               | `install` / `uninstall` + custom callback + manual `dump_report`.         |
| `walker.h`          | `walker`              | `walk_tree(root, |widget, depth| WalkResult)`.                            |
| `arena.h`           | `arena`               | Bump allocator with `alloc` / `alloc_zero` / `strdup` / `reset`.          |
| `asset.h`           | `asset`               | `load_surface` / `load_texture` (with CWD/exe-dir fallback).              |
| `extra.h`           | `extra`               | `is_valid_url`.                                                           |
| `mocida_alloc.h`    | —                     | Internal mimalloc override macros; no Rust API.                           |

Anything you still want to call below the safe layer is reachable via
`mocida::sys::*` (raw FFI).

Everything not in the safe-wrapper table above is still callable
through `mocida::sys::*` — the raw bindings are re-exported so nothing
in the C API is locked out, you just pay an `unsafe` block.

## Ownership

Move widgets into their parent through the Rust builders. The owning C tree
releases the widgets; do not retain raw pointers after that tree is destroyed.
A moved button transfers the registered click closure to the widget lifetime.
Raw pointers passed through `mocida::sys` still require manual care.

Mocida and its Rust bindings use the [Mocida MIT + NO CLAUDE license](../LICENSE.md) (MITNC-1.0). Third-party components retain their original licenses.
