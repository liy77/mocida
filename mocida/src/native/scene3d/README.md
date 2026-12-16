# Experimental native 3D: offscreen opaque meshes

This is an **opt-in** raster target, not a replacement for `UIScene3D_Render`.
The existing SDL scene renderer remains available and unchanged on all three
desktop platforms. Choosing native UI does **not** select a different 3D API.

| Backend | Tested configuration | What ran |
| --- | --- | --- |
| Direct3D 12 | Windows, GeForce RTX 3060 | Hardware draw, D32 depth, RGBA8 readback |
| Vulkan 1.1 | Windows, same GPU | Same scene, plus cross-API pixel checks |
| Vulkan 1.1 | Linux, Mesa 25.0.7 Lavapipe (LLVM 19.1.7) | Headless software Vulkan, not a physical Linux GPU |
| Metal | macOS | **Not implemented.** AppKit windows do not provide a Metal renderer. A native Metal pipeline, shader translation and on-device pixel checks are still required. No MoltenVK path is assumed. |

![Actual native offscreen test: cyan mesh above a slate floor](fixture.png)

This 480 × 300 image is a lossless encoding of the final test readback, not a
window screenshot. The two Windows runs produced **byte-identical RGB PPMs**
(SHA-256 `1860417ebf0cca9fd681b543d45595570d3f065d03c569861c5224cf7580e4c1`).
It is not an SDL comparison, a performance result or a promise about other
drivers. All geometry and colors are procedural in the repository.

## Reproduce from the repository root

CMake 3.16+, a C++17 compiler and the relevant graphics SDK are required.
Build only the drivers you ship: a dual executable imports both runtimes.

**Windows, Visual Studio + Windows SDK**, D3D12 only:

```powershell
cmake -S mocida/src/native/scene3d -B build/scene3d -DMOCIDA_BUILD_TESTS=ON
cmake --build build/scene3d --config Release --parallel 2
ctest --test-dir build/scene3d -C Release -V
./build/scene3d/Release/test_native_scene3d.exe d3d12 d3d12.ppm
```

D3D12 requires a hardware adapter (feature level 11_0+); WARP is not chosen.
The Windows shader compiler compiles the embedded HLSL at context creation.
For **both** APIs install the Vulkan SDK with `glslc`, add
`-DMOCIDA_NATIVE_VULKAN=ON` at configure time, rebuild and rerun CTest.
Run the executable with `vulkan vulkan.ppm` to save the other capture or
`compare` to check three complete RGBA images. When the Vulkan validation
layer is installed, set `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`
before running to get diagnostics.

**Linux**, Vulkan loader + development headers, `glslc` and a Vulkan ICD
(e.g. Ubuntu packages `libvulkan-dev glslc mesa-vulkan-drivers`):

```sh
cmake -S mocida/src/native/scene3d -B build/scene3d -DCMAKE_BUILD_TYPE=Release \
  -DMOCIDA_NATIVE_VULKAN=ON -DMOCIDA_BUILD_TESTS=ON
cmake --build build/scene3d --parallel 2
ctest --test-dir build/scene3d -V
./build/scene3d/test_native_scene3d vulkan vulkan.ppm
```

No display server or SDL checkout is required. Vulkan prefers a discrete
adapter, then other non-CPU devices, then a CPU ICD. Check the adapter printed
by the test rather than assuming acceleration. The shared HLSL is compiled to
embedded SPIR-V during the Vulkan build.

## Contract

Link `mocida_native_scene3d` and include [native_scene3d.h](../../headers/uikit/native_scene3d.h).
The C API uses one thread per context, with explicit driver selection and no
automatic fallback. See [the standalone regression](../../../tests/test_native_scene3d.cpp)
for a complete example.

1. `UINative3D_Create` takes `UI_NATIVE_3D_D3D12` or `UI_NATIVE_3D_VULKAN`.
   Check for null and report `UINative3D_Error()`. Use `UINative3D_Adapter` to
   inspect the device.
2. `UINative3D_Upload` copies one indexed triangle batch into GPU resources.
   Vertices are world-space XYZ, prelit RGB and UV, **not** the legacy
   preprojected vertex stream. The single optional albedo is tightly packed
   RGBA8 (linear filtering, clamp, alpha ignored); null selects white.
   Index range, topology, buffer lengths and finite values are checked.
3. `UINative3D_Render` takes an FPS camera (+Y down, forward −Z, angles in
   degrees), clear color and caller-owned top-down RGBA8 output. A different
   camera reuses the upload. Color/depth targets and readback storage are
   reused until a resize. Each dimension is at most 8,192 and each image is
   at most 16,777,216 pixels, subject to device limits and memory.
4. Destroy with `UINative3D_Destroy`. After a GPU error, destroy and recreate
   the context. CPU-side validation errors leave the prior upload usable.
   Unsupported device limits count as a driver failure.

A single GPU submission renders an opaque indexed batch with perspective
clipping, D32 depth and the white/photographic albedo treatment from
[mesh.frag](../../../assets/shaders/mesh.frag). **Readback is synchronous**:
a fence and CPU copy are part of each render. This is useful for thumbnails
and deterministic checks, not a zero-copy swapchain or a frame-rate benchmark.
There is no window presentation, editor picking, sprite pass, PBR, per-light
shading, VSM, blending, deformation, post-processing or custom shader support.

## Regression coverage

The FPS camera and receiver/raised quad geometry come from
[`verifyFlatReceiver`](../../../tests/test_virtual_shadows.c); this checks
projection and coverage **without computing shadows**. Both tested Windows
APIs and Linux software Vulkan returned 43,676 receiver and 116 raised-quad
pixels. Additional checks exercise occlusion in both submission orders, near
and far clipping, camera reversal, resize to a non-aligned 317 × 199 target,
asymmetric texture sampling, invalid inputs, output bounds and reuse after
upload. The Windows cross-API run found 0 of 432,000 pixels outside a per-channel
tolerance of 2/255 over the cube, texture and receiver captures; the regression
allows fewer than 0.1% outliers for raster edge differences.

## Optional integration with an existing SDL host

[native_scene3d_mesh.h](../../headers/uikit/native_scene3d_mesh.h) is a
header-only bridge for selected **flat, opaque** `UIMesh3D` objects. It
does not inspect a full scene or select a renderer. Only pass geometry for
which prelit mesh color is the intended output. For scene-wide shaders, light
or post effects, editor transforms, or any unsupported mesh, keep the existing
SDL path. In particular, `UIScene3D_AddMesh` enables shadows by default.
The bridge rejects these meshes unless the host explicitly requests unshadowed
geometry. It also rejects alpha, map slots, material overrides, deformation,
normals, tangents and culling instead of silently discarding them.

Allocate a `UINative3DFlatBatch` with reusable vertex and index buffers, reset
both counts, and call `UINative3D_AppendFlatMesh` for each selected mesh.
It applies the game's scale, roll, pitch, yaw and translation, then rebases
indices. If any append fails, do not submit a partial frame. Otherwise call
`UINative3D_UploadFlatBatch` whenever geometry changes.

To run the [integration test](../../../tests/native_scene3d_mesh.c), use a
checkout with SDL headers and an existing matching Mocida library. For example,
in PowerShell (adjust the library path):

```powershell
$lib = (Resolve-Path 'mocida/build/Release/mocida.lib').Path
cmake -S mocida/src/native/scene3d -B build/scene3d-host -DMOCIDA_BUILD_TESTS=ON -DMOCIDA_NATIVE_VULKAN=ON "-DMOCIDA_LEGACY_LIBRARY=$lib"
cmake --build build/scene3d-host --config Release --parallel 2
ctest --test-dir build/scene3d-host -C Release -V
```

Keep the matching `mocida.dll` and its runtime DLLs alongside the import
library. The optional host test loads that SDL-linked library, unlike the
standalone executable. On the tested Windows GPU, both adapters rendered the
same two-mesh coverage counts above, then removed the raised quad from view
after a live translation. Five tests passed: two standalone drivers, one
cross-API comparison and two host integrations. The headless Linux CI job
covers only the standalone Vulkan path using a Mesa CPU driver.
