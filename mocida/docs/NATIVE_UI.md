# Native desktop UI

A settings panel can use platform widgets without running an SDL render loop. A game viewport, a simulated phone, or a custom glass card still needs a renderer. Mocida selects a host **for the entire view**, rather than dropping unsupported controls.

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

Start with [Studio controls](../../mui/examples/native_controls.mui). The [adapter](../../mocida-rs/mui-runtime/src/native.rs) accepts one self-contained, parameterless view. Declare literal integer and string signals before a full-window `VStack(width: Window.width, height: Window.height, alignment: stretch)`. Use numeric padding, spacing and sizes. [Publish scene](../../mui/examples/native_rows.mui) shows a nested column and a responsive row.

- Stretch columns use automatic leaf widths and can nest up to eight levels. An `HStack` takes explicitly sized leaf controls, not nested containers. Use top, center or bottom alignment, or stretch with equal heights. Keep vertical spacers fixed; a row may have one flexible `Spacer(minLength: 12)` in addition to fixed spacers.
- `Text` supports simple labels, interpolation, size and normal or bold weight. Bind `TextField` with `value: name, onChange: { |v| name = v }`.
- Use `Toggle(isOn: snap)` and `Slider(min: 0, max: 100, bind: exposure)` with integer signals; use a separate label for the slider. A button can increment or assign an integer signal.
- Keep controls inside the window. Allow at least 36 logical units of height for buttons, text fields and sliders, 28 for toggles, and the font size plus two for text. Omit the background or use `#f5f7fa` (light) or `#0f1723` (dark).
- Other styling, unsupported nesting, conditional content, imports, external bundles, device simulation, custom window placement and SDL automation (`MOCIDA_SCRIPT`, `MOCIDA_CONTROL`) require the full renderer. In auto mode, the diagnostic explains why native controls were skipped.

Native `mui-dev` watches the file and reopens the form on a valid edit. Compatible named signals survive a native-to-native reload. An edit can also change the selected host. An invalid parse keeps the last good form. Existing C `UIApp` applications, game hosts and the web renderer have not been switched to OS controls.

## Current coverage

**Native controls are not the same as an SDL-free scene renderer.** The native host asks the OS to create desktop controls. It does not translate arbitrary SDL draw calls, shaders or game scenes to a platform GPU API. The full `mui-dev` executable still links the SDL-capable toolkit, including when it chooses native controls at runtime. A strict native selection prohibits fallback; it does not remove linked libraries.

| Feature | Native desktop host | SDL path |
| --- | --- | --- |
| Window, resizing, keyboard focus, single-line editing | OS window and controls, logical coordinates | SDL window and widget handling |
| Text, button, toggle, slider, input | Five native control kinds | `UIWidget` controls with renderer-specific styling |
| MUI forms | Signals, stretch columns, fixed-width rows and spacers in [supported forms](#what-qualifies-as-a-native-form) | Full MUI runtime |
| Glass and metal | Cached material background behind controls | Rounded, per-region effects including glass refraction |
| Custom painting, overlapping layers, rich layout and animation | No general-purpose native scene renderer | [Material studio](../../mui/examples/materials.mui), [stack inspector](../../mui/examples/swift_stacks.mui) |
| Canvas, shaders, sprites, 2.5D and editor viewports | Not provided by the native control ABI | Existing graphics and game APIs |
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

## Standalone C library

This build does not need SDL, Cargo, the MUI parser, or the full toolkit's asset dependencies. Both the standalone and full CMake projects enable `MOCIDA_NATIVE_UI` by default. Configure with `-DMOCIDA_NATIVE_UI=OFF` to keep the C symbols but compile only the unavailable-host implementation. In the full build this leaves SDL available.

| Platform | `UINative_Backend()` | Build and runtime requirements |
| --- | --- | --- |
| Windows desktop | `win32` | Windows 10/11 with a recent Windows SDK; Win32 common controls and GDI |
| macOS desktop | `appkit` | Apple Clang with Objective-C++ and ARC, Cocoa, a graphical login session |
| Linux desktop | `gtk3` | `pkg-config`, GTK 3.22+ development headers and a reachable GTK display (Wayland or X11) |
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
- Leave `onPoll` null unless a file watcher is needed. A nonzero return closes the host. `UI_NATIVE_HIDDEN` runs the normal event loop without showing the window; `UI_NATIVE_PROBE` runs the one-shot button check instead.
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

The [native PR workflow](../../.github/workflows/native-ui.yml) checks the [C probe](../tests/test_native_ui.c) and [material tests](../tests/test_material.c) on each desktop, then rebuilds with native support disabled and expects `none`. The macOS job also builds the SDL-free `mui-native` binary using a pinned public Mikasa parser revision, checks dynamic dependencies, probes both forms and verifies that a renderer-only view is refused. The workflow does not build the hybrid host, test SDL, or verify visual quality.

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

### Compare idle resource use on Windows

Run the [Windows harness](../tools/measure-ui-hosts.ps1) with the full Release build on a quiet machine. Use `-MuiDev <path-to-mui-dev.exe>` for a different output directory.

```powershell
./mocida/tools/measure-ui-hosts.ps1 -Rounds 3
```

The harness launches only its own hidden copies of `mui-dev.exe`, using the same [Studio controls form](../../mui/examples/native_controls.mui). It checks that default selection reports `win32` and forced SDL reports `sdl`. Both use the **same SDL-linked executable**, not the smaller standalone build. After one warm-up per backend, each round runs Win32, SDL, SDL, Win32; three rounds give six samples per backend.

After the backend reports the form is mounted, it waits two seconds, measures process CPU time over about one second, then samples the working set in MiB and stops the test process. The output shows medians. CPU counters have limited resolution, so a zero sample is not proof of zero work. Working set includes shared resident pages. Driver choice, system load and caches affect results. This does not measure FPS, first paint or visible rendering cost.
