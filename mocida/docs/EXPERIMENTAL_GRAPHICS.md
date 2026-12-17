# Experimental native graphics

These APIs are opt-in experiments. The current MUI Canvas, Scene3D and SDL app
paths remain the default for the features they support. There is no claim of a
complete SDL-free editor, shader stack, or cross-platform 3D backend.

## Pick the layer you need

| Goal | Start here | Build or exercise it |
| --- | --- | --- |
| Make a desktop form | ["Native desktop UI"](NATIVE_UI.md), [MUI host dispatch](../../mocida-rs/mui-runtime/src/native.rs), [host ABI](../src/headers/uikit/native.h), and [Win32/AppKit/GTK adapters](../src/native/) | `mui-dev --ui-backend native`, or the SDL-free `mui-native`; `native` CMake preset for controls and assets |
| Embed experimental graphics in a native form | [Backend-neutral Canvas](NATIVE_COMPOSITION.md) or [declarative Scene3D viewport](NATIVE_SCENE3D_HOST.md) | Use the SDL-free runner with the relevant registrations or opt-in GPU feature; Vulkan supports Xlib or direct Wayland when compiled |
| Share custom 2D drawing without changing the window host | [Canvas painter ABI](../src/headers/uikit/canvas_painter.h), [SDL adapter](../src/headers/uikit/canvas_painter_sdl.h), and [Win32 Direct2D implementation](../src/native/canvas/) | Same drawing callback in `test_canvas_basic` and `native_win32_canvas`; see [the Canvas proof](#canvas-painter-win32-no-sdl) |
| Build an app with the full styling, Canvas or game APIs | [SDL widgets](../src/uikit/), [Rust bindings](../../mocida-rs/) and [MUI syntax and examples](../../mui/) | [Full toolkit build](../../README.md#quick-start); `mui-dev --ui-backend sdl` |
| Experiment with SDL-free 3D on an offscreen target | [Scene API](../src/headers/uikit/native_scene3d.h), [shared frame contract and drivers](../src/native/scene3d/) | [Standalone 3D build and probes](../src/native/scene3d/README.md), no controls window or SDL required |

UI host and graphics API are separate choices. AppKit picks platform controls
on macOS; it does not pick a GPU API for your meshes. A native Canvas context
paints into a host-owned surface and does not own events or scene state. The
native mesh API consumes a scene batch and a camera; the editor's SDL renderer
still owns production composition. Rust calls the relevant C contracts rather
than moving platform drawing into the MUI parser.

### Common standalone build and test recipe

Use CMake 3.21+ for presets. From the repository root, enter the directory for
the target you want. Run the same preset name for configure, compile and test:

```sh
cd mocida/src/native
cmake --list-presets=all
cmake --preset native
cmake --build --preset native --parallel 2
ctest --preset native
```

For offscreen mesh drivers, enter `mocida/src/native/scene3d` from the root
instead and choose a `scene3d-*` preset available for your toolchain. Presets
put each Release build in its own repository-level `build/<preset>` directory
and fail if no tests run. Platform prerequisites still apply: GTK needs a
display (use `xvfb-run -a ctest --preset native` on Linux CI), and Vulkan needs a
driver/ICD. The manual `cmake -S ... -B ...` commands still work with older
CMake releases and for custom generators, SDKs and optional integrations.

The [native UI workflow](../../.github/workflows/native-ui.yml) runs the
standalone controls and disabled-host ABI tests, plus offscreen pixel tests
where its runners have the required backend. An SDK build, software-driver
run, physical GPU run, and integrated application are different levels of
verification. None substitutes for another. Standalone CMake targets are
developer/test entry points; they do not change which host or renderer the
[full build and release](../../README.md#quick-start) ships.

## Canvas painter: Win32, no SDL

`uikit/canvas_painter.h` is a C immediate drawing surface with no platform or SDL
header. It provides rectangles, circles, closed simple/concave polygons and
single-line UTF-8 text. Coordinates are logical points and colors are
`0xRRGGBBAA`. Use the context only during its paint callback.

- `uikit/native_canvas_win32.h` presents to an existing Win32 HWND with Direct2D
  and draws text through DirectWrite. An offscreen memory DC can be used for
  visual tests. The toolkit does not create a second window or change the
  Win32 message loop. The adapter reuses device resources, font format, and the
  most recent small polygon, resizes on demand, and discards a lost target so
  the caller can repaint. Input and invalidation remain the host's job.
- `uikit/canvas_painter_sdl.h` adapts the same callback to an existing
  `UICanvas_OnFrame` callback without changing the old Canvas API, renderer
  access, or default. Existing Canvas-only operations (transforms, arbitrary
  paths, images, clipping controls and blend modes) are not yet part of the
  portable painter. GTK and AppKit painter adapters are also not implemented.

The original `tests/test_canvas_basic.c` SDL example and the Windows native test
run the same drawing callback in `tests/canvas_basic_scene.h`. The Windows test
checks the background, rectangle, circle, triangle and text in rendered pixels,
plus concavity and UTF-8, and uses a private hidden HWND to exercise resize and
pointer-event repaint logic. `dumpbin /DEPENDENTS` on the native test should show
Direct2D/DirectWrite and system libraries, not SDL or Mocida's SDL DLL. To save
this frame, run `native_win32_canvas canvas-native.bmp` with a new filename.
Run `test_canvas_basic --probe` to check the same pixels on the SDL path in a
hidden window; optionally set `MOCIDA_CANVAS_BASIC_PROBE_BMP` to the destination
BMP path.

### Canvas Basic capture comparison

Both 800 × 600 images come from the same C painter callback. Win32 uses
Direct2D and DirectWrite; the compatibility run uses SDL with its Direct3D 12
renderer. The shape colors and placement match the pixel checks. Edge
antialiasing and glyph rasterization can differ. These are Canvas fixture
captures, not screenshots of the MUI editor.

| Native Win32 / Direct2D | SDL / Direct3D 12 |
| --- | --- |
| ![Canvas Basic in Win32: red rectangle, green circle, yellow triangle and white caption](images/canvas-basic/win32-direct2d.png) | ![The same Canvas Basic fixture in SDL](images/canvas-basic/sdl-direct3d12.png) |

## Existing Scene3D and the next parity seam

MUI creates a scene in `mui-runtime/src/lib.rs` (`build_scene3d`).
`src/uikit/window_widgets.inc` (`RenderWidget_Scene3D`) drives the existing
`UIScene3D_Render(scene, SDL_Renderer*, x, y, opacity)`. It has two distinct
GPU-facing paths, plus software fallbacks:

| Current path | Contract and responsibilities |
| --- | --- |
| Editor viewport in `scene3d.c` (`RenderViewportMeshes`) | Transforms imported geometry into depth vertices with logical viewport bounds and projection. Textures and opacity/no-depth-write grouping move through the private `SDL_PROP_RENDERER_MOCIDA_DEPTH_DRAW_POINTER` callback. SDL textures/surfaces and their material metadata are part of that existing contract. |
| Game/material pass in `scene3d.c` (`UIGpuMesh_RasterScene`) | Sends 8- or 29-float vertex layouts depending on pipeline, camera/light data, albedo and normal-map atlas references, and shadow data to the SDL_GPU pipeline in `src/uikit/gpu.c`. This handles depth and materials, optional shadows/post effects, and CPU RGBA readback for presentation/offscreen consumers. |

### Antialiasing and timing checks

The existing Scene3D material pass and the experimental native mesh API
control MSAA independently. The [native mesh regression](../src/native/scene3d/README.md)
checks 1× and any supported 2×/4× GPU sample counts using an identical textured
mesh and camera. Its optional bench includes synchronous GPU readback; a
repeated-frame cache hit is not a new GPU render. Read moving-camera and
unchanged-frame numbers separately. Metal is an offscreen target; neither an
AppKit window nor successful shader compilation proves hardware pixel output.

For the existing SDL-linked Scene3D, build the full C tests in Release
(`python build.py c --tests --config release`). On Windows, run the following
from `mocida/` with your test executable and matching toolkit DLLs. This
pins the Scene3D GPU driver for the receiver, caster and light test. The SDL
window renderer is selected separately. Check the effective sample count and
actual edge coverage; driver selection alone does not prove every frame used
the intended material pipeline:

```powershell
$probe = "path/to/test_virtual_shadows.exe" # from your Release build
$env:MOCIDA_REQUIRE_RENDERER = 'vulkan'  # Scene3D GPU, not the SDL window renderer
$env:MOCIDA_MSAA = '0'
& $probe --scene-probe direct3d12 120 scene-1x.bmp
$env:MOCIDA_MSAA = '4'
& $probe --scene-probe direct3d12 120 scene-4x.bmp
```

A device without all required material render-target formats can stay at 1×
to preserve the existing reduced feature path. Check the reported
driver and actual sample count. Use separate processes to compare settings,
and use the same scene, camera, drawable size, SDK, hardware, and matching
runtime libraries for timings. [The capture verifier](../tools/verify-scene3d-aa.py) can inspect
two matching captures and convert their original RGB pixels to PNG (Pillow
required). It checks edge-local changes rather than treating all image
differences as quality improvements. Do not compare the two 3D paths as if
their lighting, shadows, window composition and readback costs were identical.

### Existing Scene3D: actual coverage and staging memory

The captures are from the same 480 × 300 receiver/caster/light fixture on an
RTX 3060. The window uses SDL Direct3D 12 and the scene uses SDL GPU Vulkan.
Only the requested MSAA count changed. The renderer reported the requested
count in each run: 1×, 2× and 4×.

| 1×: single sample | 4×: multisample resolve |
| --- | --- |
| ![Scene3D receiver and caster, single sample](images/scene3d-legacy-aa/1x.png) | ![The same camera and Scene3D geometry resolved with 4× MSAA](images/scene3d-legacy-aa/4x.png) |

The edge probe found 0 intermediate-coverage pixels at 1×, 343 at 2× and
462 at 4×. The old explicit `MOCIDA_MSAA=4` incorrectly took the 1× path on
this machine; the old four-sample alias already produced the same coverage
distribution. Reloading the same material shader in the patched build
preserved the image bit for bit in all three modes. At matched 4× settings,
the old and new renders agree exactly at 140,565 of 144,000 pixels; the rest
differ by at most one channel level out of 255.

For the four-triangle fixture the projected-material vertex staging buffer
starts at **16 KiB**, versus a fixed **43.5 MiB** reservation previously. It
grows with actual geometry. This measures the buffer's CPU-side capacity, not
process RAM, graphics memory or frame time.

### Next integration seam

An SDL-free replacement should reuse scene evaluation, camera, and transform
logic, while replacing these renderer-specific boundaries. Start with an
immutable frame packet carrying typed indexed vertices, logical viewport
and clip, depth convention, opaque/transparent batches, materials, and explicit
asset handles. Put upload, cache invalidation, lifetime/fences, targets and
composition under the backend. Prefer GPU-to-GPU composition, with explicit
readback for screenshots and legacy consumers rather than making it the fast
path. Vulkan can reuse the project's checked-in mesh SPIR-V once the actual
vertex/resource layouts have been verified; a Metal path needs corresponding
MSL/metallib. The user-facing MUI `ShaderPass` source registration currently
records file paths; the real built-in material pipeline is separate. Do not
count source registration as executing a shader.

A device probe or isolated mesh fixture verifies substrate only. Before
routing a real Scene3D widget to a native backend, replay the same existing
scene in both paths: overlapping occluders and translucent surfaces, textured
materials, camera input, and repeated resize. Check retained depth and alpha
order, meaningful output pixels or image tolerances, clean teardown, and
tracking of the actual backend with no SDL load on the strict-native run.
Treat GPU vs software fallback, mismatched effects and platform verification as
separate results; do not claim renderer parity for features not run.
