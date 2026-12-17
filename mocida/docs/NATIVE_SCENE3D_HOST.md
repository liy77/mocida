# Scene3D in the native desktop host (experimental)

The opt-in MUI host can place an opaque `Scene3D` in the same desktop form as a
native button, label or other supported control. The graphics context presents
directly to a compositor child (Win32 HWND/Direct3D 12, AppKit CAMetalLayer/Metal,
or GTK 3 X11 child/Vulkan). It does not load SDL, read scene pixels back to the
CPU, replace the event loop, or open another top-level window. This is distinct
from the standalone mesh-window demo and from single-surface layered UI.
The GTK viewport requires X11 or XWayland; it does not negotiate a Wayland
subsurface. Other GTK controls still work on Wayland independently.

The first native subset accepts one static `Scene3D(mode: "3d", shader: "unlit",
background: #RRGGBB)` per form in a column. Inside it, opaque built-in
`Mesh3D` primitives and local, triangle-only OBJ geometry use depth testing, model transforms (scale, roll, pitch,
yaw and position), a static origin and zoom (`camX`, `camY`, `camZ`, `zoom`),
and literal or integer-signal `yaw` and `pitch`. Connect these angles to an
OS-native button or slider (see `native_scene3d_camera.mui`), measured in degrees.
Width defaults to the available space; height defaults to 240 DIPs. Resizing or
changing camera signals redraws without uploading the same geometry again. Supported hardware MSAA is selected from 4×, 2×, then 1×.
There is no continuously running renderer for a static viewport.

The backend deliberately does **not** accept textures, GLB/glTF, OBJ materials, lights,
shadows, sprites, simulation, blending, overlapping UI, camera capture, or
custom shaders. These remain on SDL; explicit native mode must reject them
rather than quietly dropping scene content. This experimental subset does
not establish pixel parity with the SDL renderer.

## Build and probe

### Windows

Use the same Visual Studio target architecture for both CMake builds and Rust.
From the repository root, in PowerShell:

```powershell
cmake -S mocida/src/native -B build/host
cmake --build build/host --config Release
cmake -S mocida/src/native/scene3d -B build/scene3d -DMOCIDA_NATIVE_D3D12=ON
cmake --build build/scene3d --config Release
$env:MOCIDA_INCLUDE_DIR = (Resolve-Path mocida/src/headers).Path
$env:MOCIDA_LIB_DIR = (Resolve-Path build/host/Release).Path
$env:MOCIDA_LIB_NAME = 'mocida_native'
$env:MOCIDA_NATIVE_SCENE3D_LIB_DIR = (Resolve-Path build/scene3d/Release).Path
$env:LIBCLANG_PATH = 'C:\Program Files\LLVM\bin'
cargo build --manifest-path mocida-rs/Cargo.toml --target-dir build/rust --profile native -p mui-dev --features standalone-native,native-scene3d --bin mui-native
build/rust/native/mui-native.exe mui/examples/native_scene3d.mui
python mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native.exe
```

### macOS and Linux

Use an active macOS display with a usable Metal device, or a GTK 3 development
environment with Vulkan headers/loader, glslc, and X11 development headers on
Linux. Build both CMake projects with the same architecture as Rust:

```sh
# macOS
cmake -S mocida/src/native -B build/host -DCMAKE_BUILD_TYPE=Release
cmake -S mocida/src/native/scene3d -B build/scene3d -DCMAKE_BUILD_TYPE=Release -DMOCIDA_NATIVE_METAL=ON

# Linux (X11/XWayland; the two additional CMake options enable WSI)
cmake -S mocida/src/native -B build/host -DCMAKE_BUILD_TYPE=Release -DMOCIDA_NATIVE_SURFACE_X11=ON
cmake -S mocida/src/native/scene3d -B build/scene3d -DCMAKE_BUILD_TYPE=Release -DMOCIDA_NATIVE_VULKAN=ON -DMOCIDA_NATIVE_VULKAN_XLIB=ON

# Both
cmake --build build/host
cmake --build build/scene3d
export MOCIDA_INCLUDE_DIR="$PWD/mocida/src/headers" MOCIDA_LIB_DIR="$PWD/build/host"
export MOCIDA_LIB_NAME=mocida_native MOCIDA_NATIVE_SCENE3D_LIB_DIR="$PWD/build/scene3d"
cargo build --manifest-path mocida-rs/Cargo.toml --target-dir build/rust --profile native -p mui-dev --features standalone-native,native-scene3d --bin mui-native

# Probe for the matching desktop host
python3 mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native --host appkit
GDK_BACKEND=x11 python3 mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native --host gtk3
```

Add `--camera` to check an additional GPU submission after a native button
changes an authored camera angle, or `--model` to exercise a local OBJ and
reject an attempted parent-directory reference. OBJ files are document-relative,
limited to 2 MiB each, and use the authored opaque MUI color (no external
materials). See `native_scene3d_model.mui`.

On Linux, the additional (optional) visible-frame regression inspects a private
X11 desktop, not Vulkan readback. It checks the three geometry colors, scene
background and real GTK button on the first visible frame and again after
resizing. Use an isolated 24-bit Xvfb display:

```sh
cc mocida/tools/verify-native-scene3d-x11.c -O2 -lX11 -o build/scene-visible-x11
GDK_BACKEND=x11 xvfb-run -a sh -c '
  build/rust/native/mui-native mui/examples/native_scene3d.mui &
  pid=$!
  trap "kill $pid 2>/dev/null || true" EXIT
  build/scene-visible-x11
'
```

The automated probe requires a real GPU submission and one native button event
from the same declarative form; it does not claim visible scanout. Use the
ordinary visible launch for a screen inspection. `dumpbin /DEPENDENTS` checks
the actual launcher's import table. Omitting the Cargo feature preserves
the previous host behavior and avoids the experimental renderer archive.
