# Native desktop UI

The native desktop host is **experimental**. Automatic mode prefers it for supported forms, but SDL remains available and handles unsupported views.

A settings panel can use platform widgets without running an SDL render loop. A game viewport, a simulated phone, or a custom glass card still needs a renderer. Mocida selects a host **for the entire view**, rather than dropping unsupported controls.

On Windows the [composed layout](PARITY.md#composed-layouts-on-windows-and-the-web)
also supports the material workbench, nested CSS scroll demo and scene inspector.
Use the mouse wheel or drag the scroll area. The custom slider responds to
arrow keys, Home and End. Press Space on the focused switch to toggle it.

## Choose a host in MUI

Build [the full workspace](../../README.md#quick-start) and run from the repository root. Use the same [Studio controls form](../../mui/examples/native_controls.mui) for both paths.

```sh
./mocida-rs/target/release/mui-dev mui/examples/native_controls.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/native_controls.mui
./mocida-rs/target/release/mui-dev --native-probe mui/examples/native_controls.mui
```

On Windows, the binary is `mui-dev.exe`. The desktop Rust build links the full library for fallback. Keep the matching DLLs beside the executable, or make the shared library discoverable by the dynamic loader on Unix.

| `--ui-backend` or `MOCIDA_UI_BACKEND` | Behavior |
| --- | --- |
| `auto` (default) | Use native controls when the view and host support them. Otherwise use SDL. |
| `native` | Require the desktop host. If unavailable or the view cannot be represented, report the problem rather than rendering a different UI. |
| `sdl` | Use the full renderer, even for a simple form. |

The command-line setting overrides the environment. Check the `ui-backend=` diagnostic rather than guessing from the operating system. Use `--native-probe` on a **test form**: the hidden window activates the first button, including its handler, then exits. It is an interaction test, not a screenshot or a performance measurement.

### What qualifies as a native form?

Start with [Studio controls](../../mui/examples/native_controls.mui). [Orbit Studio](../../mui/examples/native_studio.mui) uses the same image, project font and controls in both hosts. The [adapter](../../mocida-rs/mui-runtime/src/native.rs) accepts one self-contained view with optional literal parameter defaults. Declare integer and string signals before a vertical root such as `VStack(width: Window.width, height: Window.height, alignment: stretch)`. Use numeric padding, spacing and sizes. [Publish scene](../../mui/examples/native_rows.mui) shows a nested column and a responsive row.

- Stretch columns use automatic leaf widths and can nest up to eight levels. An `HStack` takes leaf controls with explicit or inferred widths. Use top, center or bottom alignment, or stretch with equal heights. Each row and the outer column can have one flexible `Spacer(minLength: 12)` on their respective axes; spacers in nested columns stay fixed.
- `Text` supports simple labels, interpolation, size, opaque text colors, bold and italic. Declare an alias with `fonts: [FontFace("Studio", "assets/example.ttf")]` in `App` and use `Text("Title", font: "Studio")`. Bind `TextField` with `value: name, onChange: { |v| name = v }`.
- Plain `Image` nodes can load a local PNG/JPEG still image with `fillMode: fit` (contain), `cover`, `stretch`/`scale`, `none` (intrinsic size, top left), or `center`. Keep assets inside the view directory and use relative paths. The file must be a complete PNG or JPEG ending at its standard IEND or EOI marker. Per-image limits are 8192 pixels per side, 16,777,216 total pixels, and 64 MiB of encoded data; unique decoded images share a 33,554,432-pixel budget per form. Project font files are capped at 16 MiB and there can be at most 16 per form. Unsupported assets or styles are rejected during native preflight, rather than dropped from the view.
- Use `Toggle(isOn: snap)` and `Slider(min: 0, max: 100, bind: exposure)` with integer signals; use a separate label for the slider. A button can increment or assign an integer signal.
- [Switch](../../mui/examples/native_switch.mui) reads a literal boolean from `checked` or `value`, or observes an integer signal via `value`. A parameterless `onClick` or `onChange` can update an integer signal. Supply a separate label. For two-way binding use `Toggle`.
- Text accepts align or hAlign (left, center, right) and wrap: word with
  explicit height. Button enabled accepts a Boolean literal or an integer
  signal. An Input can have a literal placeholder, password: true and an
  onSubmit action on Enter. TextArea supports onSave on Ctrl+S (Cmd+S in
  AppKit). Both keyboard actions accept a single integer assignment or increment. See [the shared form](../../mui/examples/native_webgpu.mui)
  and [the browser host](MUI_WEBGPU.md).
- See [artwork](NATIVE_COMPOSITION.md) for gradients and icons, [navigation](NATIVE_NAVIGATION.md) for links and [export status](../../mui/examples/native_popup.mui) for a non-modal popup and activity spinner.
- [Export queue](../../mui/examples/native_progress.mui) adds a checkbox with a plain caption and determinate progress. Set `ProgressBar(value: progress, max: 100)` with a numeric literal or direct integer signal and a positive literal maximum. A `Checkbox` can start from a Boolean or track an integer signal via `value:`; an optional parameterless `onChange` or `onClick` can update an integer signal. Custom-painted checkboxes, indeterminate progress and animated progress styles remain on SDL.
- Keep controls inside the window. Allow at least 36 logical units of height for buttons, text fields and sliders, 28 for toggles, and the font size plus two for text. Omit the background or use `#f5f7fa` (light) or `#0f1723` (dark).
- A button can run up to 64 ordered assignments. Use integer literals, increments, live numeric operands and string literals. A conditional in a column can select between two Text nodes with matching metrics. See [counter](../../mui/examples/counter.mui).
- A fixed Stack with freeLayout enabled accepts absolute x/y on Text, rectangles, Gradient, Glass, registered Canvas, Button, Image and Divider. [Metal optics](../../mui/examples/metal_optics.mui) and [portable glass](../../mui/examples/portable_glass_optics.mui) exercise pointer light and refraction over authored shapes.
- Rows support implicit widths for short plain labels and buttons. Use explicit widths for longer translations. Divider follows the parent orientation and accepts RGBA colors.
- Other styling, unsupported nesting, general dynamic content, imports, external bundles, device simulation, custom window placement and SDL automation (`MOCIDA_SCRIPT`, `MOCIDA_CONTROL`) require the full renderer. In auto mode, the diagnostic explains why native controls were skipped.

Native `mui-dev` watches the MUI source file, not every image or font. It checks proposed assets before reopening a supported form. A malformed source or unreadable proposed resource keeps the last good form. Compatible named signals survive a native-to-native reload. In `auto`, a structurally unsupported edit may switch to SDL; strict `native` will not switch. Existing C `UIApp` applications, game hosts and the web renderer have not been switched to OS controls.

## Shared appearance and responsive layout

The built-in Mocida appearance uses shared light and dark colors, control metrics, corner radii and focus colors on SDL and native forms. [Appearance](../../mui/examples/appearance.mui) exercises unstyled labels, image, slider, text field, toggle and action. [Orbit Studio](../../mui/examples/native_studio.mui) shows the same appearance with a project font. Explicit MUI styling is still possible where supported. Use `MOCIDA_UI_APPEARANCE=system` to use the native desktop look instead on supported hosts. System accessibility preferences can also select system drawing. Shared native styling repaints on demand rather than running a constant render loop. It still does additional work per styled paint; the system theme is an option if you want the OS treatment.

The content area, not system title bars or text pixels, is the layout contract. Eligible stacks position controls in logical units; platform scaling maps their edges into physical pixels. [Anchors](../../mui/examples/native_anchors.mui) tests horizontal and vertical spacers, trailing and bottom anchoring, and a bottom-aligned row. The layout comparison below covers text, buttons, toggles, sliders, single-line inputs and images. Checkbox and determinate progress support have separate behavioral probes, not a pixel-equivalence promise. Styled containers, arbitrary SDL drawing callbacks, shaders and other unsupported widgets still need SDL. Effects and glyph rasterization are not identical across presentation backends.

To compare actual mounted Win32 controls against SDL widget geometry at each fixture's initial, narrow and wide dimensions:

```powershell
py -3.14 mocida/tools/verify-ui-layout.py mocida-rs/target/release/mui-dev.exe
```

The test launches only its own hidden windows. It reads both sets of outer widget rectangles, converting Win32 physical pixels to logical client coordinates, then checks positions, sizes and anchors to within 1 logical unit. It also checks expanded/collapsed heights in the Anchors form. Pass `--scene native_anchors` to focus on anchors. This desktop test measures the current display scale without changing system settings; platform unit tests exercise additional synthetic scales. In the final run at 100% Windows DPI, Win32 and SDL matched all **124 outer control rectangles** exactly across 16 viewports and five fixtures. This does not imply pixel-identical glyphs or internal slider tracks.

### Checkbox and progress interaction

Run [Export queue](../../mui/examples/native_progress.mui) with strict native
selection, then with SDL. The form opens at 25%; activate **Include project
assets** to reach 50%, then **Advance export** to reach 75%. The progress
indicator follows the same signal as the caption. The hidden native probe
checks mounting and button dispatch; the platform control tests check native
checkbox callbacks and progress state. SDL's compatibility smoke checks both
actions and the updated captions.

```sh
./mocida-rs/target/release/mui-dev --ui-backend native mui/examples/native_progress.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/native_progress.mui
cd mocida-rs
cargo test --release -p mui-dev --test native_controls -- --ignored --nocapture
```

The integration test requires a usable native desktop and SDL renderer.
Native checkbox and progress drawing is platform-owned; a matched state does
not mean its graphics are pixel-identical to SDL.

### Bounded scroll, tabs and segmented selection

[Activity log](../../mui/examples/native_scroll_tabs.mui) demonstrates a
vertical `Scroll` and a plain-text selection strip in the same file on both
hosts. Give `Scroll` explicit numeric width and height, use `dragScroll: false`,
and keep the native scrollbar. The enclosing stretch stack sizes the outer
viewport on resize; the authored width constrains its fixed-width children.
Direct child controls cannot contain other containers and must leave room for
a 24-point scrollbar gutter. Horizontal scroll, nested content, styled bars, drag-to-pan
and programmatic offset bindings stay on SDL.

`TabBar(selected: channel)` takes two to eight static single-line labels and a
zero-based integer signal. An optional `onChange: { |v| channel = v }` can only
write that signal. This is a selection strip, not a tab page container.
Canvas tabs, icons, and custom tab styles still require the full renderer.
[Preview mode](../../mui/examples/native_segmented.mui) uses the same integer
selection pattern with `SegmentedControl` and plain `Segment` children. This is
a group of mutually exclusive choices, separate from the tab strip.

```sh
./mocida-rs/target/release/mui-dev --ui-backend native mui/examples/native_scroll_tabs.mui
./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/native_scroll_tabs.mui
```

The compatibility script checks that the first and last entries respond only
when reachable, tab selection updates the caption, and scroll position and
selection survive a resize. Win32 has a separate hidden test for its keyboard
tab selection, wheel, clipped child hit path and focus reveal. The
[layout verifier](../tools/verify-ui-layout.py) accepts
`--scene native_scroll_tabs` and compares both hosts across three client sizes:
the tabs and viewport stretch together, while viewport height stays at 132.
See
[the inventory](PARITY.md) for gaps beyond this fixture.

## Current coverage

**Native controls are not the same as an SDL-free scene renderer.** The native host asks the OS to create desktop controls. It does not translate arbitrary SDL draw calls, shaders or game scenes to a platform GPU API. The full `mui-dev` executable still links the SDL-capable toolkit, including when it chooses native controls at runtime. A strict native selection prohibits fallback; it does not remove linked libraries.

| Feature | Native desktop host | SDL path |
| --- | --- | --- |
| Window, resizing, keyboard focus, single-line editing | OS window and controls, logical coordinates | SDL window and widget handling |
| Text, button, toggle, slider, input | Real OS controls with the shared default appearance | `UIWidget` controls using the same display tokens |
| Checkbox and determinate progress | Platform check state and read-only progress indicator, with MUI signal updates | Styled controls, animations and richer layouts |
| Local images and fonts | PNG/JPEG still images and scoped single-face TTF/OTF font aliases; installed families | Full asset system, including `srcset` and styled containers |
| MUI forms | Signals, stretch columns, fixed-width rows and spacers in [supported forms](#what-qualifies-as-a-native-form) | Full MUI runtime |
| Scroll and selection strips | Native vertical viewport with fixed leaf children, static tab strip, and a segmented single-selection group | Two-axis scroll, custom styles, drag/programmatic offsets, dynamic/tab-page and Canvas composition |
| Glass and metal | Cached material background behind controls | Rounded, per-region effects including glass refraction |
| Custom painting, overlapping layers, rich layout and animation | No general-purpose native scene renderer | [Material studio](../../mui/examples/materials.mui), [stack inspector](../../mui/examples/swift_stacks.mui) |
| Canvas and 3D | Registered Rust painters, TabBarCanvas and optional GPU mesh viewports | Existing graphics and game APIs including custom shaders and sprites |
| Automation | Hidden control probe, callback and layout checks | `MOCIDA_SCRIPT` input, assertions and resize |
| Distribution | Standalone C library and [native MUI runner](#standalone-mui-runner) do not need the SDL runtime | Full toolkit and hybrid `mui-dev` still require SDL |

### Road to renderer parity

These are **remaining milestones**, not features in the native controls ABI. [Rune](https://github.com/anomalyco/rune) separates platform integration from a custom renderer and supports headless checks. [GPUI](https://github.com/zed-industries/gpui) illustrates direct platform graphics backends. Neither project is a dependency or a performance baseline here.

1. **Broaden MUI coverage without silent changes.** Share layout, state, text measurement, input and accessibility semantics. For every newly supported view, run the same actions on both hosts and compare state, geometry and keyboard behavior.
2. **Remove the renderer dependency for custom views.** Separate Canvas vertices, clipping and text from the SDL paint path, keeping an SDL adapter. Verify `test_canvas_basic` and `TabBarCanvas` pixels, hit testing and resize on a native GPU surface without SDL. `ShaderPass` belongs to `Scene3D`; it is not a UI backend selector. Compare compositing, materials and animation at multiple scale factors, including reduced transparency.
3. **Prove game and editor parity before making SDL optional everywhere.** Port resource uploads, shaders, viewport rendering and scripted input. Build and launch the full examples without SDL headers, libraries or runtime files. Check startup, memory, idle CPU and frame-time distributions on each OS; keep the SDL option for compatibility.

## Materials

- **Window backdrop:** the desktop host uses the portable material sampler for a subtle background behind real OS controls. For example, the form uses `backdrop: "liquid-glass"` in `App`. This is not a live capture of other windows, nor a promise of the same compositor effect on every desktop.
- **Inside the scene:** SDL can draw rounded `Glass(effect: "liquid-glass")` regions with blur and refraction, or `Glass(effect: "liquid-metal")` with a reflective finish. Open [Material studio](../../mui/examples/materials.mui) and adjust the slider and toggle. See [MUI styling](../../mui/STYLE.md) for parameters.
- **Reduced transparency:** set `MOCIDA_REDUCE_TRANSPARENCY=1` before launch. Keep panel tops free of added decorative bars; the operating system still owns its window title bar and controls.

Opted-in AppKit controls on macOS 26 can mount Apple's real
`NSGlassEffectView`. See [material routes, matched captures and the system
glass sample](MATERIAL_OPTICS.md) for how that differs from portable
window backdrops and SDL regions.

### Material studio demos

These 5-second loops capture the actual 880 × 504 [Material optics](../../mui/examples/material_interaction.mui)
view in Windows SDL Direct3D 12. The cards stay still on hover while the light
moves, then follow real held-button drag input. The cursor annotation uses the
replayed pointer coordinates; its ring marks a held button. Card motion,
reflection, refraction and the Vibrancy surface come from the renderer.

| Liquid Metal: directional sheen | Liquid Glass: light and refraction |
| --- | --- |
| ![Pointer moves the reflection, then drags the Liquid Metal card down and right](images/materials/liquid-metal.gif) | ![Pointer moves the Glass highlight, then drags the card across the colored pattern](images/materials/liquid-glass.gif) |

The full SDL renderer supports these pointer-driven regions. Native Win32,
AppKit and GTK share the portable window-backdrop recipe, including Vibrancy,
without sampling other desktop windows. These GIFs are Windows captures,
not recordings of native per-panel effects on all three systems. The
[Material studio](../../mui/examples/materials.mui) still provides the
interactive blur and metal-finish controls.

## Standalone C library

This build does not need SDL, Cargo, the MUI parser, or the full toolkit's asset dependencies. For CMake 3.21+, the [standalone `native` and `native-stub` presets](EXPERIMENTAL_GRAPHICS.md#common-standalone-build-and-test-recipe) run the same build and test configuration as CI. Both the standalone and full CMake projects enable `MOCIDA_NATIVE_UI` by default. Configure with `-DMOCIDA_NATIVE_UI=OFF` to keep the C symbols but compile only the unavailable-host implementation. In the full build this leaves SDL available.

| Platform | `UINative_Backend()` | Build and runtime requirements |
| --- | --- | --- |
| Windows desktop | `win32` | Windows 10/11, a recent Windows SDK and a C++17 toolchain; Win32 controls, GDI, WIC and DirectWrite |
| macOS desktop | `appkit` | Apple Clang with Objective-C++ and ARC, Cocoa, CoreText and ImageIO, a graphical login session |
| Linux desktop | `gtk3` | `pkg-config`, GTK 3.22+, PangoFT2 1.38+, Fontconfig 2.12.5+, and a reachable GTK display (Wayland or X11) |
| Disabled, unsupported or missing GTK development files | `none` | No native window; valid views return `UI_NATIVE_UNAVAILABLE` |

The backend string identifies the **compiled** host. On Debian/Ubuntu, install `libgtk-3-dev` and `pkg-config` before configuring. Reconfigure CMake if the headers were added later.

A GTK-enabled build **links GTK at load time**, even if you choose SDL at launch. A missing GTK runtime can prevent the binary from starting; it cannot trigger fallback. Use `-DMOCIDA_NATIVE_UI=OFF` for packages that must not require GTK. A working GTK installation without a reachable display is different: `UINative_Run` can return `UI_NATIVE_UNAVAILABLE`, and automatic mode may try SDL if a usable SDL video driver exists.

For a CMake consumer, point `add_subdirectory` to the native project and link its target:

```cmake
add_subdirectory(path/to/mocida/mocida/src/native mocida-native)
target_link_libraries(my_app PRIVATE mocida_native)
```

Here is a complete C11 view. The button closes the window. An application with a second renderer may choose to fall back **only** on `UI_NATIVE_UNAVAILABLE`.

```c
#include <uikit/native.h>
#include <stdio.h>

static int close_view(void *data, int32_t index, int32_t value, const char *text) {
    (void)data;
    (void)value;
    (void)text;
    return index == 1;
}

int main(void) {
    UINativeControl controls[] = {
        { .kind = UI_NATIVE_TEXT, .text = "Ready", .x = 24, .y = 24,
          .width = 240, .height = 28, .fontSize = 18, .bold = 1 },
        { .kind = UI_NATIVE_BUTTON, .text = "Done", .x = 24, .y = 72,
          .width = 112, .height = 40 },
    };
    UINativeView view = {
        .title = "Mocida", .width = 288, .height = 128,
        .minWidth = 288, .minHeight = 128,
        .material = UI_NATIVE_MATERIAL_GLASS,
        .controls = controls, .count = 2, .onEvent = close_view,
    };
    const int status = UINative_Run(&view);
    if (status == UI_NATIVE_UNAVAILABLE)
        fprintf(stderr, "No desktop host (%s)\n", UINative_Backend());
    return status == UI_NATIVE_COMPLETE ? 0 : 1;
}
```

### Contract

- Call [`UINative_Run`](../src/headers/uikit/native.h) synchronously on the application UI thread. One window at a time. The caller owns the view, the control array, and UTF-8 strings until return. Keep the count and control kinds fixed.
- Positions are nonnegative logical units from the content area's top left. Dimensions are 1 to 32767; minimum window sizes cannot exceed the initial size. A view accepts 1 to 1024 controls. Windows, AppKit and GTK use different font and widget metrics: allow room for each theme's minimum control size, especially text fields and buttons. Sliders require `minimum < maximum` and an in-range value.
- `onLayout` can update control rectangles at startup and on resize. `onEvent` receives a zero-based control index and a value: button 1, toggle 0/1, slider position, or input text. Input text is borrowed only for the call: copy it to persistent storage before assigning it to a control. Change label text or values in place; return nonzero to close.
- For images, provide a local file path and choose `UI_NATIVE_FIT_CONTAIN`, `UI_NATIVE_FIT_COVER` or `UI_NATIVE_FIT_STRETCH`. `UINative_ImageSize` reports intrinsic dimensions with no window; invalid or unsupported assets return zero. `UINative_CheckAssets` checks image decoding and font availability before opening a window, without reserving the files or invoking callbacks. Font aliases in `UINativeView.fonts` are scoped to the run, not installed globally. Keep asset paths and font definitions immutable during that run.
- Leave `onPoll` null unless a file watcher or background updates are needed. On a composed canvas, returning `UI_NATIVE_CANVAS_REDRAW` repaints the view; any other nonzero return closes the host. `UI_NATIVE_HIDDEN` runs the normal event loop without showing the window; `UI_NATIVE_PROBE` runs the one-shot button check instead.
- Compare status explicitly: `UI_NATIVE_COMPLETE` is success, `UI_NATIVE_UNAVAILABLE` allows fallback, `UI_NATIVE_INVALID` signals bad input, and `UI_NATIVE_ERROR` must not replay callbacks. A Boolean test would treat negative errors as success.

## Standalone MUI runner

Use `mui-native` for a supported form that must launch **without the SDL runtime**. It runs the same native adapter and has no SDL fallback or reload watcher. It does not replace the full renderer for other scenes.

First build the [native C archive](#test-the-native-host) with native support enabled. Install Rust and libclang and check out the same [Mikasa parser crates](../../README.md#quick-start) as for the full build. No SDL SDK is needed for the default Rust bindings. Run the following from the repository root, using an isolated Cargo target directory. `cmake -E env` scopes the library settings to this build.

**Windows / PowerShell** (Visual Studio generator):

```powershell
cmake -E env "MOCIDA_INCLUDE_DIR=$PWD/mocida/src/headers" `
  "MOCIDA_LIB_DIR=$PWD/build/native/Release" MOCIDA_LIB_NAME=mocida_native `
  cargo build --manifest-path mocida-rs/Cargo.toml --target-dir build/mui-native `
  --profile native -p mui-dev --features standalone-native --bin mui-native
./build/mui-native/native/mui-native.exe --native-probe mui/examples/native_controls.mui
```

**Linux / macOS** (single-config generator):

```sh
cmake -E env "MOCIDA_INCLUDE_DIR=$PWD/mocida/src/headers" \
  "MOCIDA_LIB_DIR=$PWD/build/native" MOCIDA_LIB_NAME=mocida_native \
  cargo build --manifest-path mocida-rs/Cargo.toml --target-dir build/mui-native \
  --profile native -p mui-dev --features standalone-native --bin mui-native
./build/mui-native/native/mui-native --native-probe mui/examples/native_controls.mui
```

Set `MOCIDA_LIB_DIR` to the directory that actually contains `mocida_native.lib` or `libmocida_native.a`. The Cargo feature enables the binary, the library name selects the SDL-free archive, and the `native` profile removes unused renderer code at link time. Drop `--native-probe` to run interactively. An incompatible form must exit with an error, not open an SDL window. Use the full build for `mui-dev` and other SDL targets.

### Background jobs (`.sidecar`)

`mui-native` can run slow work (network logins, image processing) in a child process, so the window stays responsive. Put a `<view>.sidecar` file next to the view (`app.mika` → `app.sidecar`). Each line binds a trigger signal to a command:

```text
# signal(inputs): command
go_wa!: mikasa run --services wa_qr.mika
go_wall(wall_src, wall_blur): mikasa run --services wall.mika
save: theme, lang, wall_src, t_*
```

- The value a trigger has at startup is the baseline. Each later change starts the command, stopping a run that is still active. Increment a counter signal in `onClick` to trigger a run. A `!` after the trigger name (`go_wa!`) also runs the command once at launch, for example to resume a saved login.
- A `save:` line lists signals to keep across restarts. A trailing `*` matches a name prefix (`t_*`). Their values are written to `.data/<view>.saved` when they change and restored at launch, before any command reads its inputs. Keep secrets you must not commit inside `.data/`, and add that folder to `.gitignore`.
- The child runs in the view folder with no console window. `MUI_DATA` points to `<view folder>/.data`, `MUI_SIGNAL` names the trigger, and each listed input is passed as `MUI_<INPUT>` (`MUI_WALL_SRC`). Stderr is written to `.data/<signal>.log`.
- Each stdout line `SET <signal> <value>` sets that signal, and the view repaints without an input event. Other lines are ignored, and lines from a stopped run are dropped.
- Images set this way are decoded when drawn: pass an absolute path, or one relative to the working directory.

## Test the native host

Use CMake 3.20+ for these commands. From the repository root:

```sh
cmake -S mocida/src/native -B build/native -DMOCIDA_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/native --config Release
ctest --test-dir build/native -C Release --no-tests=error --output-on-failure
```

Set `MOCIDA_EXPECT_BACKEND` to `win32`, `appkit` or `gtk3` to fail when an expected host was not built. The windows are hidden, but GTK still needs a display. For Linux CI without one, install `xvfb` and `xauth` and run:

```sh
MOCIDA_EXPECT_BACKEND=gtk3 GDK_BACKEND=x11 xvfb-run -a ctest --test-dir build/native -C Release --output-on-failure
```

Check the disabled-host build independently:

```sh
cmake -S mocida/src/native -B build/stub -DMOCIDA_NATIVE_UI=OFF -DMOCIDA_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/stub --config Release
MOCIDA_EXPECT_BACKEND=none ctest --test-dir build/stub -C Release --no-tests=error --output-on-failure
```

The [native PR workflow](../../.github/workflows/native-ui.yml) checks the [C probe](../tests/test_native_ui.c), [asset tests](../tests/test_native_assets.c), and [material tests](../tests/test_material.c) on each desktop, then rebuilds with native support disabled and expects `none`. The macOS job also builds the SDL-free `mui-native` binary using a pinned public Mikasa parser revision, checks dynamic dependencies, probes the controls, nested-row and asset-backed forms and verifies that a renderer-only view is refused. The workflow does not build the hybrid host, test SDL, or verify visual quality.

### Reproduce the backend split

Run the following after a full Release build on a desktop with a display. Start with `MOCIDA_SCRIPT` and `MOCIDA_UI_BACKEND` unset. The first command should pass; the second **must exit nonzero** because per-panel `Glass` requires the renderer. The third should select SDL automatically.

```sh
./mocida-rs/target/release/mui-dev --native-probe mui/examples/native_controls.mui
./mocida-rs/target/release/mui-dev --ui-backend native mui/examples/materials.mui
./mocida-rs/target/release/mui-dev mui/examples/materials.mui
```

For the Rust end-to-end selector test, run inside `mocida-rs` with the same C library, header paths and libclang as the full build. It is ignored by default because it needs a graphical session, the native desktop controls, and an SDL driver.

```sh
cargo test --release -p mui-dev --test native_controls -- --ignored --nocapture
```

For a deterministic SDL interaction check in a POSIX shell:

```sh
MOCIDA_WINDOW_HIDDEN=1 MOCIDA_SCRIPT="$PWD/mocida-rs/mui-runtime/tests/swift_stacks.smoke" \
  ./mocida-rs/target/release/mui-dev --ui-backend sdl mui/examples/swift_stacks.mui
```

To check the dependency boundary, inspect the **built programs**, not the UI log. Examples for the default generators:

```text
# Developer PowerShell / Visual Studio multi-config generator
dumpbin /DEPENDENTS build/native/Release/test_native_ui.exe
dumpbin /DEPENDENTS build/mui-native/native/mui-native.exe
dumpbin /DEPENDENTS mocida-rs/target/release/mui-dev.exe
dumpbin /DEPENDENTS mocida-rs/target/release/mocida.dll

# Linux, single-config generator
ldd build/native/test_native_ui
ldd build/mui-native/native/mui-native
ldd mocida-rs/target/release/mui-dev

# macOS, single-config generator
otool -L build/native/test_native_ui
otool -L build/mui-native/native/mui-native
otool -L mocida-rs/target/release/mui-dev
```

The standalone native test and the separately linked `mui-native` must have no SDL dependency. Also inspect linked toolkit libraries for transitive imports: a full Windows `mocida.dll`, for example, depends on SDL3, SDL3_image and SDL3_ttf. An import list alone cannot exclude statically embedded code: the [standalone project](../src/native/CMakeLists.txt) uses only the native sources and platform libraries.

### Check the same form on both hosts

1. Open the form in automatic mode, check its reported host, change the project name, move the slider, toggle snapping and click **Record take** twice. Verify the label updates and controls remain usable when resizing.
2. Repeat with `--ui-backend sdl`. Compare behavior, not pixel identity: desktop controls follow OS metrics and focus conventions.
3. For performance, use the same Release executable, input, display scale and idle interval. Warm both paths, alternate the order and compare multiple runs. Report the actual backend, working set and process CPU time. Hidden windows do not measure visible rendering speed.

### Appearance on both hosts

| Windows native (Win32) | SDL3 (Direct3D 12) |
| --- | --- |
| ![Default Appearance form using Win32 native controls](images/appearance/win32.png) | ![Default Appearance form using the SDL renderer](images/appearance/sdl.png) |

These are the same unscaled 520 × 590 [Appearance form](../../mui/examples/appearance.mui), including the same image and toggle. The shared appearance aligns the control colors and logical positions. System and renderer typography can produce different glyph shapes, and the slider track and native hit-area insets are not pixel-identical.

### Orbit Studio on both hosts

<!-- orbit-studio-comparison -->

| Windows native (Win32) | SDL3 (Direct3D 12) |
| --- | --- |
| ![Orbit Studio using Win32 native controls](images/native-studio/win32.png) | ![Orbit Studio using the SDL renderer](images/native-studio/sdl.png) |

Both are unscaled 592 × 620 captures of the same [Orbit Studio view](../../mui/examples/native_studio.mui) at the same initial state. They use the same project font and image. A capture helper linked to the same native MUI adapter and toolkit DLL paints only the app's client area with in-process Win32 print messages. The SDL capture uses `mui-dev`'s screenshot command. Window chrome and the desktop are not included.

### Compare idle resource use on Windows

Run the [Windows harness](../tools/measure-ui-hosts.ps1) with the full Release build on a quiet machine. Use `-MuiDev <path-to-mui-dev.exe>` for a different output directory.

```powershell
./mocida/tools/measure-ui-hosts.ps1 -Rounds 3
```

The harness launches only its own hidden copies of `mui-dev.exe`. Its default fixture is [Orbit Studio](../../mui/examples/native_studio.mui), including the same MUI file, image and font in both modes. Use `-Fixture Controls` for the earlier controls-only baseline. It checks that default selection reports `win32` and forced SDL reports `sdl`. Both use the **same SDL-linked executable**, not the smaller standalone build. After one warm-up per backend, each round runs Win32, SDL, SDL, Win32; three rounds give six samples per backend.

<!-- orbit-studio-measurement -->

Local test on Windows x64 26H2 (26300.10251), with SDL 3.2.10 and the Direct3D 12 renderer. Both paths ran the same Release hybrid executable and the same form (6 measured launches each).

| Backend | Median working set | Median CPU time per ~1 s idle |
| --- | ---: | ---: |
| Win32 native | 22.11 MiB | 0.00 ms |
| SDL3 (Direct3D 12) | 111.62 MiB | 70.31 ms |

After the backend reports the form is mounted, it waits two seconds, measures process CPU time over about one second, then samples the working set in MiB and stops the test process. The output shows medians. CPU counters have limited resolution, so a zero sample is not proof of zero work. Working set includes shared resident pages. Driver choice, system load and caches affect results. This does not measure FPS, first paint or visible rendering cost.

### Compare rounded SDL frames

| Before | Device-pixel coverage |
| --- | --- |
| ![Previous SDL corner and clip rasterization](images/rounded-coverage/before.png) | ![SDL local antialiasing after the change](images/rounded-coverage/after.png) |

These are unscaled captures of the same 800 × 500 scene using SDL Direct3D 12 on an RTX 3060. The middle card extends beyond 512 logical units and specifies a different radius at each corner. The previous path applied an average radius there. Mean normalized coverage error across its four corner regions fell from 0.253 to 0.0012 against a subpixel reference. That metric is specific to these corners, not the whole screen.

Build the C suite in Release with tests enabled (`python build.py c --tests --config release`). Run `test_rounded_frame_bench direct3d12 240 rounded.png` with the matching toolkit libraries. The optional PNG records the same 800 × 500 fixture after the measured interval; it includes fractional origins, a translucent rectangle with different radii at each corner, an oversized mixed-radius rectangle, a rounded clip and glass/metal.

The program checks the actual SDL renderer and output size. It warms 48 frames, then records median and 95th-percentile elapsed frame time inside `UIWindow_Render`, including present and without VSync. This is CPU-side elapsed time with a hardware renderer, **not** a GPU timestamp or an interactive FPS guarantee. Compare at the same drawable size, renderer and physical display, alternating old/new builds; retain raw PNGs and test against the same source.

<!-- rounded-frame-measurement -->

On Windows x64 26H2 and an RTX 3060 with SDL 3.2.10 Direct3D 12, the same benchmark executable and SDL DLLs ran six separate launches per toolkit version. Each launch recorded 240 frames after 48 warm-up frames. The figures are the medians of the per-launch percentiles, not a pooled sample.

| Release toolkit | Median run p50 | Median run p95 |
| --- | ---: | ---: |
| Previous | 7.00 ms | 11.28 ms |
| Rounded coverage | 0.47 ms | 4.14 ms |

Only the toolkit DLL changed. The order alternated old/new/new/old; observed aggregate CPU busy varied 38–69% during launches. These elapsed timings include present with VSync off. They are specific to this hidden rounded-shape stress case, not GPU timestamps, an FPS guarantee, or proof that every app is faster.

Run `python mocida/tools/verify-rounded-frames.py before.png after.png` (requires Pillow) to check partial edge coverage against a subpixel circle reference and verify the material corners stay within their bounds. The separate `test_rounded_coverage` C suite checks 1×, 1.25× and non-square 1.25×/1.5× renderer scales, translucent shared edges, and clip state restoration. It uses SDL software by default; pass `--d3d12` for the actual Windows GPU renderer check.
