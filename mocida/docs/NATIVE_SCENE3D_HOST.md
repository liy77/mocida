# Scene3D in the native desktop host (experimental)

On Windows, the opt-in MUI host can place an opaque `Scene3D` in the same
Win32 form as a native button, label or other supported control. The graphics
context presents directly to the viewport's dedicated child HWND with
Direct3D 12. It does not load SDL, copy scene pixels back to the CPU, replace
the UI message loop, or open another top-level window. The OS compositor
combines the child swapchain with the actual controls. This is distinct
from the standalone mesh-window demo and from single-surface layered UI.

The first native subset accepts one static `Scene3D(mode: "3d", shader: "unlit",
background: #RRGGBB)` per form in a column. Inside it, opaque built-in
`Mesh3D` primitives use depth testing, model transforms (scale, roll, pitch,
yaw and position) and a static camera (`camX`, `camY`, `camZ`, `yaw`,
`pitch`, `zoom`). Width defaults to the available space; height defaults to
240 DIPs. Resizing updates physical drawable size without uploading the same
geometry again. Supported hardware MSAA is selected from 4×, 2×, then 1×.
There is no continuously running renderer for a static viewport.

The backend deliberately does **not** accept textures, imported assets, lights,
shadows, sprites, simulation, blending, overlapping UI, camera controls, or
custom shaders. These remain on SDL; explicit native mode must reject them
rather than quietly dropping scene content. This experimental subset does
not establish pixel parity with the SDL renderer.

## Build and probe on Windows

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

The automated probe requires a real GPU submission and one native button event
from the same declarative form; it does not claim visible scanout. Use the
ordinary visible launch for a screen inspection. `dumpbin /DEPENDENTS` checks
the actual launcher's import table. Omitting the Cargo feature preserves
the previous host behavior and avoids the experimental renderer archive.
