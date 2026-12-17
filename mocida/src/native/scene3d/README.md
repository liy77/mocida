# Experimental native 3D: opaque meshes and window presentation

These **opt-in** raster targets are not a replacement for `UIScene3D_Render`.
The existing SDL scene renderer remains available and unchanged on all three
desktop platforms. Choosing native UI does **not** select a different 3D API.

| Backend | Tested configuration | What ran |
| --- | --- | --- |
| Direct3D 12 | Windows, GeForce RTX 3060 | Hardware draw, D32 depth, RGBA8 readback and native Win32 flip-swapchain submissions |
| Vulkan 1.1 | Windows, same GPU | Same scene, plus cross-API pixel checks |
| Vulkan 1.1 | Linux, Mesa 25.0.7 Lavapipe (LLVM 19.1.7) | Headless software Vulkan, not a physical Linux GPU |
| Metal | macOS hosted runner; AppKit viewport experimental | Offscreen pixels, depth, textures and MSAA. Also offers direct presentation to a caller's `CAMetalLayer`. The renderer links neither SDL, MoltenVK nor AppKit. |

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

### Open the native Windows viewport

```powershell
ctest --test-dir build/scene3d -C Release -V -R '^scene3d-present-d3d12$'
./build/scene3d/Release/test_native_scene3d_win32.exe --show
```

The first command creates a hidden HWND, uploads the same textured indexed
cube and floor as the MSAA fixture, and requires actual DXGI submissions.
It tests camera updates, resize to 317 × 199, stale/zero size handling,
validation errors, MSAA when supported and replacement of the uploaded mesh.
An accepted submission on a hidden window is not proof of visible scanout.
The `--show` sample opens a resizable Win32 preview, picks 4× when available
and closes after 480 render attempts or on window close.

In your own Win32 app, create a presenter with
`UINative3D_CreateForWindow(UI_NATIVE_3D_D3D12, UI_NATIVE_3D_WINDOW_WIN32, hwnd)`.
The HWND must belong to your process and outlive the context; the host keeps
its usual message loop. Set up DPI awareness and pass the current physical
client pixel size to `UINative3D_Present`. The flip-discard swapchain uses
two backbuffers and VSync. At 1× it draws directly to a backbuffer; at 2×/4×
it resolves to that backbuffer on the GPU. It has no staging readback buffer
and does not wait for the just-submitted frame to return pixels. Present
and fence-controlled allocator reuse can still throttle; resizing and mesh
replacement wait before releasing resources referenced by pending frames.

Window and offscreen contexts use the same upload, camera and MSAA APIs but
are deliberately separate. For an uploaded window context,
`UINative3D_Present` returns `UI_NATIVE_3D_PRESENT_SUBMITTED`,
`UI_NATIVE_3D_PRESENT_SKIPPED` (e.g. minimized or stale extent) or
`UI_NATIVE_3D_PRESENT_ERROR`. Ignore a skipped frame and retry after the
next successful resize/window tick. Check `UINative3D_Error()` on errors;
recreate the context after a device or surface failure. Do not call the
CPU readback `UINative3D_Render` API on a window context.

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

**macOS**, full Xcode with the macOS SDK, `metal` and `metallib`, and
CMake 3.21+ for the preset. This target is opt-in (`MOCIDA_NATIVE_METAL=ON`).
If a tool is missing, select the Xcode installation with the Metal toolchain
in Xcode Settings. Nothing is downloaded by the build. From the repo root:

```sh
xcrun -sdk macosx --find metal
xcrun -sdk macosx --find metallib
(
  cd mocida/src/native/scene3d &&
  cmake --preset scene3d-metal &&
  cmake --build --preset scene3d-metal --parallel 2 &&
  MOCIDA_REQUIRE_MSAA=1 ctest --preset scene3d-metal -V -R '^scene3d-(aa-)?metal$'
)
```

Both `scene3d-metal` and `scene3d-aa-metal` must **pass** on a GPU to
validate rendering. The first logs the adapter and checks the projected
receiver (>18,000 pixels) and raised quad (>35 pixels), occlusion, clipping,
orientation, non-aligned widths and upload ownership. The second checks
resolved edges, mode switches and readback invalidation. A VM returning no
system Metal device exits with 77 (`Skipped`), **not** a successful pixel
test. Missing tools, invalid shaders and command failures are errors.

Capture actual pixels and timings on a Mac with a Metal device:

```sh
out=build/scene3d-metal
"$out/test_native_scene3d" metal "$out/cube.ppm"
MOCIDA_REQUIRE_MSAA=1 "$out/test_native_scene3d" aa-metal "$out/aa.ppm"
"$out/test_native_scene3d" bench-metal
```

`cube.ppm` should show a cyan cube above a slate floor as in the reference.
Compare the **same** silhouette at 1× and the highest supported sample count
(2× or 4×). With Python 3 and Pillow, convert the pair for Preview:

```sh
python3 mocida/tools/verify-scene3d-aa.py "$out/aa.ppm.1x.ppm" "$out/aa.ppm" --output-prefix "$out/aa"
open "$out/aa-1x.png" "$out/aa-msaa.png"
```

[Metal's shader](metal/mesh.metal) mirrors the HLSL. CMake compiles and
embeds the library before linking, including on GPU-less CI machines.
The [renderer](metal/renderer.mm) reuses pipelines, geometry and targets.
Depth and discarded MSAA samples use tile memory on supported Apple GPUs,
private textures otherwise. An offscreen frame that changes uses one
submission for the draw, resolve and readback.

### Open the native Mac viewport

After building the same preset, run this from the repository root:

```sh
./build/scene3d-metal/test_native_scene3d_metal_present --preview
```

The AppKit window shows the same textured indexed cube and floor as the
MSAA fixture. Drag the window edges to resize it. The preview picks 4×,
then 2×, then 1×, depending on the GPU. Close the window to exit.

The app supplies a dedicated `CAMetalLayer*` on its main thread, calls
`UINative3D_CreateForWindow(UI_NATIVE_3D_METAL, UI_NATIVE_3D_WINDOW_METAL_LAYER, layer)`
using a bridged pointer, uploads a mesh and calls `UINative3D_Present`
with the view's pixel dimensions from `convertRectToBacking:`. The renderer
sets the layer's device, framebuffer-only BGRA8 format and drawable size.
Keep the layer alive and don't change those properties while attached.
When minimized, avoid submissions or pass zero dimensions. If acquisition
times out, resize is in progress, or two GPU command buffers are pending,
the function can return `UI_NATIVE_3D_PRESENT_SKIPPED`; retry on the next
window tick. The queue renders (and, at MSAA, resolves) into the drawable
without a CPU copy or a synchronous GPU wait. The OS manages display sync.
Destroy the presenter before closing or reusing the layer: destruction
retires the presenter's remaining command buffers.

Run `MOCIDA_REQUIRE_MSAA=1 ctest --preset scene3d-metal -V -R '^scene3d-metal-present$'`
from `mocida/src/native/scene3d` to exercise real presentation. The probe
requires three nonzero `CAMetalDrawable` presentation timestamps: before
resize, at the new backing size with MSAA, and after reusing the layer with
an independent context. A genuine absence of Metal
or a WindowServer screen is reported as a skip, not a displayed frame.
The hosted Apple Paravirtual run returned zero in all 165 presentation
timestamps despite matching drawable extents (the probe window was visible
but inactive). CI can report that specific state as skipped, not as
validated window scanout. The local probe remains strict: no zero
timestamp is counted as a displayed frame. This is not an FPS test.
Presenters still draw opaque meshes only; they are not the full SDL scene
renderer or a native port of a particular game.

## Contract

Link `mocida_native_scene3d` and include [native_scene3d.h](../../headers/uikit/native_scene3d.h).
The C API uses one thread per context, with explicit driver selection and no
automatic fallback. See [the standalone regression](../../../tests/test_native_scene3d.cpp)
for a complete example.

1. `UINative3D_Create` takes `UI_NATIVE_3D_D3D12`, `UI_NATIVE_3D_VULKAN` or `UI_NATIVE_3D_METAL`.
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

A changed frame uses one GPU submission to render an opaque indexed batch with perspective
clipping, D32 depth and the white/photographic albedo treatment from
[mesh.frag](../../../assets/shaders/mesh.frag). **Readback is synchronous**:
new draws wait for the GPU; unchanged frames only copy the last valid output.
This is useful for thumbnails
and deterministic checks, not a zero-copy swapchain or a frame-rate benchmark.
The offscreen API does not present. Neither path implements editor picking, a sprite pass, PBR, per-light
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

## Optional MSAA and readback reuse

Existing callers still get 1×. To request a smoother silhouette, call
`UINative3D_SupportsSampleCount(scene, 4)` and
`UINative3D_SetSampleCount(scene, 4)`. Try 2× or keep 1× if 4× is unsupported.
The query checks device support for the requested count; the setter does
not silently fall back. Changing the count does not re-upload the mesh.
Each mode uses a matching pipeline and targets, created as needed.

D3D12, Vulkan and Metal rasterize multisampled color **and depth**, then resolve on
the GPU to the same packed RGBA8 output. MSAA smooths geometry coverage, not
texture minification or transparency; it costs extra render-target memory
and resolve work. For performance-sensitive previews choose 1×; for a still
thumbnail 4× is a good first choice when the device reports support.

`aa-d3d12 [output.ppm]`, `aa-vulkan [output.ppm]` and `aa-metal [output.ppm]` verify transparent
coverage, crisp interiors, a textured silhouette, camera/clear changes,
non-aligned resize, invalid sample requests and texture re-upload with the
same harness. Optional capture writes the highest supported count to
`output.ppm` and the same 1× scene to `output.ppm.1x.ppm`.
`compare-aa` compares D3D12 and Vulkan at shared counts without assuming universal sample
locations. Set `MOCIDA_REQUIRE_MSAA=1` when the test machine must expose an
optional MSAA count.

| Same textured scene at 1× | Same textured scene at 4× |
| --- | --- |
| ![Native 1× scene](aa-1x.png) | ![Native 4× MSAA scene](aa-4x.png) |

These actual 480 × 300 RTX 3060 readbacks matched byte-for-byte across D3D12
and Vulkan at each count. At 1×, no alpha pixels were partly covered; at 2×
there were 280 and at 4× there were 451. A separate RGB comparison found 810
pixels changed by more than 2/255 at 4× versus 1×, all within a 3 × 3
neighborhood of an original edge. The two coverage metrics measure different
things; neither is a full-scene SDL-versus-native comparison.

D3D12, Vulkan and Metal reuse their resolved readback when the uploaded geometry and
atlas, projection transform, clear color, dimensions and sample count are
unchanged. A matched frame still copies its complete output to the caller's
buffer, but does not record commands, submit GPU work, or wait for a fence.
Changes miss the cache; the render contract remains synchronous. D3D12 maps
the readback once per allocation and uses a single copy for aligned rows.
Vulkan prefers CPU-cached readback memory and invalidates noncoherent mappings
after the GPU fence before the CPU reads them. Metal uses a shared buffer,
copying rows individually only when the blit has padding. Metal runtime
behavior still requires verification on a Mac with a GPU.

To measure this path, run `test_native_scene3d bench-d3d12 1`,
`test_native_scene3d bench-vulkan 1` or `test_native_scene3d bench-metal 1`
(substitute a supported 2 or 4 to include MSAA cost).
The benchmark uses the same preuploaded indexed cuboid and floor at
1280 × 720, 24 warm-up calls and 240 recorded calls per mode. It reports
median and 95th-percentile elapsed time for synchronous `UINative3D_Render`
including the CPU copy, excluding upload and context startup. The moving
mode changes yaw on every call; unchanged mode measures frame reuse, not
new GPU work. Neither is an interactive editor FPS benchmark. Compare
the same hardware, resolution and sample count and alternate runs of the
two builds while the machine is otherwise idle.

One headless Linux check using Mesa Lavapipe (llvmpipe, LLVM 19.1.7)
illustrates why the quality knob stays explicit. These are milliseconds
per synchronous call, not a before/after comparison or GPU measurements:

| Samples | Unchanged p50 / p95 | Moving p50 / p95 |
| --- | ---: | ---: |
| 1× | 0.077 / 0.104 ms | 1.344 / 1.489 ms |
| 4× | 0.080 / 0.105 ms | 4.186 / 4.671 ms |

### Direct3D 12 index storage

The upload API still accepts `uint32_t` indices. The Windows backend stores
indices in 16 bits for triangle lists with up to 65,536 vertices and retains
32-bit indices for larger lists. This halves the index payload for eligible
meshes in the upload and GPU buffers; vertex/texture bytes and the number of
draws are unchanged. It is not a frame-rate measurement. The D3D12 GPU pixel
test checks the 65,535 and 65,536 index boundary and switches back to 16 bits.


Hosted Windows CI explicitly builds with `MOCIDA_D3D12_TEST_WARP=ON` and runs
the offscreen pixel regressions using the D3D12 software device. That flag
requires tests enabled and is off by default. Shipping builds still require
a hardware adapter; the CI lane does not validate HWND presentation, GPU
frame times, or a physical display.


Direct3D 12 uploads copy caller data into staging memory before returning,
then enqueue the transfer on the same direct queue as rendering. Two upload
slots bound in-flight staging. Their fences retain each replaced mesh and
its SRV until previous draws can no longer use them. The normal upload path
no longer drains the whole queue; sustained replacement may wait to reuse
an upload slot. Synchronous offscreen readback and window resize still
synchronize as required. This is not a renderer frame-rate benchmark.
