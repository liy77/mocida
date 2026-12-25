# Scene3D in the native desktop host (experimental)

The opt-in MUI host can place an opaque `Scene3D` in the same desktop form as a
native button, label or other supported control. The graphics context presents
directly to a compositor child (Win32 HWND/Direct3D 12, AppKit CAMetalLayer/Metal,
or GTK 3/Vulkan). The GTK host can bind either an X11 child (including XWayland)
or a real Wayland subsurface, depending on the active GDK display and build
options. The first direct surface avoids SDL and CPU readback. It does not replace the
event loop, or open another top-level window. This is distinct from the
standalone mesh-window demo and from single-surface layered UI. GTK retains
ownership of its toplevel surface, configure cycle and ordinary input.

A form can use up to eight independent viewports. The first standalone
scene uses the direct GPU surface. Further views and captioned scenes use
offscreen rendering with readback into a native Canvas. See
[the two-camera example](../../mui/examples/native_multi_scene.mui).
The [browser](MUI_WEBGPU.md) uses a WebGPU context per viewport.

Use explicit mode "3d" for perspective. Omitted mode follows the SDL
parallax default. Mesh transforms are static. Camera position (camX, camY,
camZ or cameraX, cameraY, cameraZ), yaw, pitch and zoom accept numeric
literals and integer signals. Interactive zoom is clamped to 1 through 10.
Angles use degrees. The [studio example](../../mui/examples/native_gpu_studio.mui)
shares a numeric signal between a custom painter and a camera.
Width defaults to the available space; height defaults to 240 DIPs. Resizing or
changing camera signals redraws without uploading the same geometry again.
Supported hardware MSAA is selected from 4×, 2×, then 1×.
There is no continuously running renderer for a static viewport.

[Scene25D](../../mui/examples/native_scene25d.mui) uses the same mesh and
camera controls. Set `mode: "25d"` on either spelling, or omit the mode on
`Scene25D`. After camera rotation, horizontal position is proportional to X
and vertical position to Y + 0.35 Z. Zoom is in logical points per world
unit. The GPU uses constant projected size, a symmetric depth range about
the camera and opaque depth testing. Intersecting surfaces can differ
from SDL painter ordering. Sprite billboards remain unsupported.
The C API selects this projection with `UINative3D_Set25DScale` in physical
pixels per unit. Pass zero to restore perspective without uploading again.

![Real 480×360 Mocida form: three Vulkan meshes in a dark viewport, with GTK text and button below](images/native-scene3d/gtk-wayland.png)

This is a compositor capture of `native_scene3d.mui` using GTK 3, a direct
Wayland subsurface, and Vulkan with 4× MSAA on Mesa llvmpipe. Weston 14's
private headless desktop provided the screenshot; this is not a physical
display/driver measurement or an offscreen renderer image.

Textured OBJ geometry may author its own `albedo: "assets/example.png"`
per mesh (8-bit RGB/RGBA, max 512×512 and 2 MiB). Each corner needs a
valid normalized UV. Color-only meshes still work in the same GPU batch.
Assets are decoded once before mount, kept local to the document, and uploaded
with the mesh. The renderer uses the authored OBJ texture coordinates.

![The authored PNG on an OBJ, overlapping a color-only cube; native GTK Wayland form](images/native-scene3d/gtk-wayland-albedo.png)

The four colored texels regions are the decoded PNG, not authored mesh
vertex colors. This is another visible Weston/Vulkan capture at 4× MSAA.

Static GLB files up to 8 MiB can supply node transforms, optional named
parts, base color and embedded PNGs. The reader uses the same
scene graph as the SDL importer. Meshes use the bind pose and default morph
weights unless driven by a clip or signal. GLB UVs are clamped. Geometry is limited to
250,000 vertices per scene, including duplicated vertices for lighting.

The original opaque path for `shader: "hd2d"` accepts one static
`DirectionalLight`. Face normals receive colored diffuse light. With
`castsShadow: true`, a downward light projects real occluder triangles onto
one static, unrotated horizontal plane; each shadow is clipped to that plane,
drawn at ambient color, and depth-tested on the GPU. This is a bounded
planar shadow, not a general shadow-map renderer or the SDL HD2D appearance.
The same visible form with only `DirectionalLight.castsShadow` changed:

| Shadows on | Shadows off |
| --- | --- |
| ![Projected shadows under the box and pyramid](images/native-scene3d/gtk-wayland-shadow-on.png) | ![The same lit primitives without shadows](images/native-scene3d/gtk-wayland-shadow-off.png) |

Private Weston/Vulkan captures at 4× MSAA show 2,507 pixels darkened across
all three channels and zero changed pixels outside the viewport.
`native_scene3d_lighting.mui` shows the result; use `--lighting` to probe it.
For visible capture pairs, run the separate pixel comparison with libpng:

```sh
cc mocida/tools/verify-native-scene3d-shadow.c $(pkg-config --cflags --libs libpng) -O2 -o build/verify-native-shadow
build/verify-native-shadow with-shadow.png without-shadow.png
```

## Explicit directional shadow maps (Win32 / D3D12)

The [native shadow-map example](../../mui/examples/native_scene3d_shadow_map.mui)
requests a depth map instead of the older planar/BVH shadow paths:

```mui
DirectionalLight(dx: 0.55, dy: 1, dz: 0.35, intensity: 0.75,
  color: #fff8e8, castsShadow: true, shadowMap: true,
  shadowMapSize: 512, shadowMapBias: 0.001,
  shadowMapRadius: 1, shadowMapStrength: 1)
```

- `shadowMap: true` is explicit and must be on the first directional light.
  Later lights may illuminate but cannot also cast shadows. A map is distinct
  from `castsShadow: true` on its own (which keeps the existing paths).
- `shadowMapSize` permits 256, 512 (default), 1024, or 2048. `shadowMapBias`
  is normalized depth (0–0.02, default 0.001); `shadowMapRadius` is integer
  tent-PCF radius 0–3 (default 1); strength is 0–1 (default 1).
- The **CPU rasterizes an orthographic light-space nearest-depth map** fitted
  to both scene casters and receivers; the existing Direct3D 12 pixel shader
  samples it with slope-scaled bias and tent PCF. This is a real depth-map
  algorithm, not a GPU depth-raster render pass, cascaded maps or point-light
  cubemaps. It rebuilds when geometry, caster opacity or light direction changes,
  not merely camera motion. Existing effects upload remains responsible for
  transferring the packet to the graphics device.
- Limits per map: at most 250,000 source vertices, 32,768 caster triangles,
  and 33,554,432 candidate raster pixels per rebuild; oversize/invalid data
  is rejected rather than truncated. A 2048 map carries 16 MiB of packed
  f32 depth plus its four-row transform/filter header. Alpha-cutout and
  translucent casters are unsupported by a single nearest-depth layer; set
  their mesh `castsShadow: false` or use the existing BVH path instead.
- The first direct native Scene3D viewport and built-in D3D12 shader are required.
  Extra/composed/captioned viewports, a custom ShaderPass, WebGPU, Metal,
  Vulkan and SDL cannot serve this declaration; there is no silent fallback.
  Native readiness is emitted only after a real initial D3D12 submission;
  a failed or skipped initial frame is not acknowledged.

Use the strict native route on a Windows host built with `native-scene3d`:

```sh
mui-dev --ui-backend native mui/examples/native_scene3d_shadow_map.mui
```

CPU raster tests exercise actual nearest-depth/occluder semantics, validation,
work limits and animated light-direction rebuilds. The Rust source and parser
regressions can be typechecked without linking the native graphics archive.
These checks alone do **not** demonstrate a Windows GPU presentation or a
visible pixel comparison; perform that validation on the real D3D12 host.

## Animated meshes and custom stages

[Motion](../../mui/examples/native_rig.mui) selects the embedded Glide clip.
Mesh3D accepts `clip` and either `time` or `animTime` in milliseconds.
Without explicit time, `speed`, `playing` and `repeat` control playback.
Signals can drive playback and scrubbing. The shared sampler prepares
translation, rotation and scale tracks, interpolates STEP, LINEAR and
CUBICSPLINE channels and applies up to four joint influences per vertex.
The renderer refreshes mesh data as the pose changes.

[ShaderPass](../../mui/examples/native_shader.mui) selects a named pair of
vertex and fragment stages inside Scene3D. Supply UTF-8 source files up to
64 KiB per stage. The D3D12 driver resolves the .hlsl sibling and compiles
vertMain and fragMain. WebGPU resolves the .wgsl sibling and uses vert and
frag. Match the vertex layout and projection bindings of the lagoon files
in mui/examples/assets. Write each dialect explicitly.

[Composition](../../mui/examples/native_composition.mui) draws a scene
into a backing store below the draggable glass lens. The Windows host uses
synchronous readback. The WebGPU host reads asynchronously and may present
the previous complete scene while a new frame is pending.

## Dynamic scene effects

[Prism](../../mui/examples/native_prism.mui) uses the built-in D3D12 and
WebGPU pipelines. The camera and material parameters are shared between
the two implementations. These extensions have no Metal or Vulkan pipeline.

* Mesh3D combines the alpha channel of #RRGGBBAA with GLB material alpha,
  RGBA albedo and `opacity` (0 to 1). An integer `opacitySignal` represents
  percent. Use `alphaCutout: true` for a depth-writing alpha test. Its
  `alphaCutoff` defaults to 0.5. The ordinary blended pass tests against
  opaque depth and disables depth writes. A binary space partition splits
  intersecting triangles and interpolates attributes before traversal from
  back to front. The partition follows camera, opacity and pose changes.
  Coplanar faces retain submission order. Excessive fragmentation or work
  can exceed the scene budget and cause a render error.
  A custom ShaderPass supplies its own fragment color and alpha.
* DirectionalLight, PointLight and SpotLight support up to eight lights in
  total. Positions, directions, radius, angle in degrees and intensity can
  subscribe to numeric signals. Use `intensitySignal` for percentages.
  The built-in stages calculate face normals from position derivatives,
  distance attenuation, spotlight cones and specular response using
  `roughness` and `metallic` between zero and one.
* Set `castsShadow: true` on a dynamic light to trace shadow rays through a
  bounding volume hierarchy of at most 32,768 caster triangles. The tree
  follows animated vertices. Set `castsShadow: false` on a mesh to exclude
  it. Planes receive shadows. Shadow rays use the mesh opacity, without
  resolving per-texel alpha masks. The single static directional light
  path with a horizontal floor retains its planar shadow implementation.
* Add up to 64 PostProcess or PostFX children to Scene3D or Scene25D.
  Each child reads the previous color in declaration order, starting from
  the MSAA resolve. Depth remains that of the original opaque pass. Bloom samples a 16-tap
  neighborhood above `threshold`. `ssao` estimates local occlusion from depth,
  `ssr` traces screen-space reflections and `dof` controls blur in pixels
  around the world-space `focus` distance. Color controls include
  `exposure`, `toneMap` (0 to 1), `contrast`, `saturation`, `vignette` and
  `aberration`. Use `bloomSignal`, `exposureSignal` or `dofSignal` for
  percentage input. The source is a normalized 8-bit target. Offscreen
  geometry and translucent depths are unavailable to depth effects.

### Material maps, morph targets and custom passes

[Nacre](../../mui/examples/native_nacre.mui) combines a deforming GLB,
two intersecting translucent boxes and three post-processing passes.

* Use `albedo`, `normalMap`, `metallicRoughnessMap`, `occlusionMap` and
  `emissiveMap` for document-relative PNGs on UV-mapped OBJ or GLB meshes.
  Embedded GLB maps use their own UV sets. The shared atlas allows 256 charts
  and 8,388,608 decoded pixels including padding. Tangent space comes from
  screen derivatives. Only base color alpha participates in alpha blending.
* Use `morphIndex: 0, morphSignal: amount` with a percentage signal to override
  one position target. The other weights follow the GLB clip or defaults.
  Position deltas are applied before skinning. Normal and tangent deltas
  are not applied.
* A `PostProcess(fragment: "assets/nacre.wgsl", exposureSignal: grade)` uses
  [WGSL](../../mui/examples/assets/nacre.wgsl) on WebGPU and its sibling
  [HLSL](../../mui/examples/assets/nacre.hlsl) on D3D12. Both export
  `finish`. WebGPU group 0 uses bindings 0 through 3 for parameters, input
  color, sampler and multisampled depth. D3D12 uses b1, t0, s0 and t1.
  The parameter block holds 30 float4 vectors. The example reads the
  exposure parameter at `fx[1].z` as its custom blend amount.

External glTF buffers, MTL, sprites, general simulation, branched post
graphs and arbitrary overlapping UI remain outside this subset.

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
environment with Vulkan headers/loader and glslc on Linux. Use X11 development
headers for X11/XWayland, and GTK's Wayland development package and
`wayland-client` for direct Wayland. Build both CMake projects with the same
architecture as Rust:

```sh
# macOS
cmake -S mocida/src/native -B build/host -DCMAKE_BUILD_TYPE=Release
cmake -S mocida/src/native/scene3d -B build/scene3d -DCMAKE_BUILD_TYPE=Release -DMOCIDA_NATIVE_METAL=ON

# Linux (both protocol backends; omit the Wayland switches/env for X11 only)
cmake -S mocida/src/native -B build/host -DCMAKE_BUILD_TYPE=Release -DMOCIDA_NATIVE_SURFACE_X11=ON -DMOCIDA_NATIVE_SURFACE_WAYLAND=ON
cmake -S mocida/src/native/scene3d -B build/scene3d -DCMAKE_BUILD_TYPE=Release -DMOCIDA_NATIVE_VULKAN=ON -DMOCIDA_NATIVE_VULKAN_XLIB=ON -DMOCIDA_NATIVE_VULKAN_WAYLAND=ON
export MOCIDA_NATIVE_SCENE3D_WAYLAND=1

# Both
cmake --build build/host
cmake --build build/scene3d
export MOCIDA_INCLUDE_DIR="$PWD/mocida/src/headers" MOCIDA_LIB_DIR="$PWD/build/host"
export MOCIDA_LIB_NAME=mocida_native MOCIDA_NATIVE_SCENE3D_LIB_DIR="$PWD/build/scene3d"
cargo build --manifest-path mocida-rs/Cargo.toml --target-dir build/rust --profile native -p mui-dev --features standalone-native,native-scene3d --bin mui-native

# Probe for the matching desktop host
python3 mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native --host appkit
GDK_BACKEND=x11 python3 mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native --host gtk3 --surface xlib
GDK_BACKEND=wayland python3 mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native --host gtk3 --surface wayland
```

Add `--camera` to check an additional GPU submission after a native button
changes an authored camera angle, or `--model` to exercise a local OBJ and
reject an attempted parent-directory reference. OBJ files are document-relative,
limited to 2 MiB each, and use the authored opaque MUI color (no external
materials). Use `--texture` for the albedo variation and the alpha,
pixel-size, UV and path-rejection checks. See `native_scene3d_model.mui`
and `native_scene3d_albedo.mui`. On Wayland, run the camera example
as a visible window: the hidden probe submits only once, as an unmapped parent
does not advance compositor frame callbacks. Visible redraws wait for the
child's frame callback and are submitted after the GTK parent paint.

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

## A caption over the GPU viewport

[Scene overlay](../../mui/examples/native_scene_overlay.mui) shows a
topLeading ZStack with exactly one Scene3D or Scene25D, then one Text
caption. Use matching explicit heights, a stretch width, a single line
of text with optional signal interpolation, opaque color and size.
The desktop host renders into an offscreen GPU target, caches the
readback by camera and size and composites text on the same native
Canvas. This path is synchronous and bounded to 4096 points per axis.
A standalone scene still presents directly to its child surface.

Rebuild the C archive and Rust host together for the new optional
drawPixels painter operation. Test the example with native-scene3d enabled.
