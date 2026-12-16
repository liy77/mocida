# Experimental native graphics

These APIs are opt-in experiments. The current MUI Canvas, Scene3D and SDL app
paths remain the default for the features they support. There is no claim of a
complete SDL-free editor, shader stack, or cross-platform 3D backend.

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
