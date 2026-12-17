# Scene3D in the native desktop host (experimental)

The opt-in MUI host can place an opaque `Scene3D` in the same desktop form as a
native button, label or other supported control. The graphics context presents
directly to a compositor child (Win32 HWND/Direct3D 12, AppKit CAMetalLayer/Metal,
or GTK 3/Vulkan). The GTK host can bind either an X11 child (including XWayland)
or a real Wayland subsurface, depending on the active GDK display and build
options. The scene does not load SDL, read pixels back to the CPU, replace the
event loop, or open another top-level window. This is distinct from the
standalone mesh-window demo and from single-surface layered UI. GTK retains
ownership of its toplevel surface, configure cycle and ordinary input.

Native forms accept one `Scene3D(mode: "3d", shader: "unlit", background: #RRGGBB)`
per form in a column. Built-in `Mesh3D` primitives, local OBJ geometry (including simple planar polygons), bounded glTF/GLB assets and PNG sprites use depth testing,
model transforms (scale, roll, pitch, yaw and position), static `zoom`, and
camera position (`camX`, `camY`, `camZ`) or angles (`yaw`, `pitch`) as
literals or integer signals. Angles are in degrees; position updates outside
±1,000,000 leave the last valid value in place. Connect camera fields to a
native button or slider (see `native_scene3d_camera.mui`). Planar shadows
still require a static camera height (`camY`) above the receiver.
Width defaults to the available space; height defaults to 240 DIPs. Resizing or
changing camera signals redraws without uploading the same geometry again.
By default, MSAA selects the first supported count from 4×, 2×, and 1×.
Set `msaa: 1` to avoid multisample resources and resolves, or request
exactly 2 or 4 on hardware that supports it. An unsupported explicit count
fails instead of silently downgrading. Optional finite `nearZ` and `farZ`
values let authors fit the depth range to the scene (defaults: 52 and
10,000,000; require `0.001 <= nearZ < farZ <= 10000000`).
There is no continuously running renderer for a static viewport.

[Scene25D](../../mui/examples/native_scene25d.mui) uses the same mesh and
camera controls. Set `mode: "25d"` on either spelling, or omit the mode on
`Scene25D`. After camera rotation, horizontal position is proportional to X
and vertical position to Y + 0.35 Z. Zoom is in logical points per world
unit. The GPU uses constant projected size, a symmetric depth range about
the camera and opaque depth testing. Intersecting surfaces can differ
from SDL painter ordering. The same affine projection supports billboards.
The C API selects this projection with `UINative3D_Set25DScale` in physical
pixels per unit. Pass zero to restore perspective without uploading again.

![Real 480×360 Mocida form: three Vulkan meshes in a dark viewport, with GTK text and button below](images/native-scene3d/gtk-wayland.png)

This is a compositor capture of `native_scene3d.mui` using GTK 3, a direct
Wayland subsurface, and Vulkan with 4× MSAA on Mesa llvmpipe. Weston 14's
private headless desktop provided the screenshot; this is not a physical
display/driver measurement or an offscreen renderer image.

Textured OBJ meshes can author `albedo` PNG/JPEG images and, under
`shader: "pbr"`, an OBJ `normal` PNG/JPEG map. Use `textureWrap: "repeat"`
for tiled UVs; the repeat path preserves periodic edges without sampling
other materials in the atlas. Explicit MUI albedo overrides OBJ `mtllib` and
`usemtl`; the native importer never opens MTL files. Without an explicit
override those directives are rejected. Simple concave planar faces and
relative indices are supported; strongly nonplanar or intersecting faces
must be triangulated before export. Authored normals are parsed and
validated, but smoothing-group shading is not implemented.

The renderer caches OBJ geometry and decoded texture variants within the
scene. The deterministic atlas supports up to 128 tiles subject to a
16,777,216-pixel atlas budget, including PBR planes. Use a scene-level
`textureCeiling` (64..512) to cap authored `textureDetail` and allow bounded
downsampling of larger PNG sources. JPEG albedo can also be downsampled; it
does not have alpha. `alphaCutout: true` is accepted as an alternative to
`alphaMode: "mask"` for foliage. Higher atlas mipmaps and cross-scene texture
streaming are not implemented.

![The authored PNG on an OBJ, overlapping a color-only cube; native GTK Wayland form](images/native-scene3d/gtk-wayland-albedo.png)

The four colored texels regions are the decoded PNG, not authored mesh
vertex colors. This is another visible Weston/Vulkan capture at 4× MSAA.

For opaque color-only primitives, `shader: "hd2d"` accepts one static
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

## Materials, sprites and shaders

[The combined material example](../../mui/examples/native_scene3d_materials.mui)
mounts real external `.gltf`, embedded `.glb`, an alpha PNG billboard and an
overlapping translucent mesh. Use `--materials` to probe the native launcher.

- **glTF/GLB:** triangle primitives and node transforms, base textures and
  OPAQUE/MASK/BLEND. [Skeletal clips](../../mui/examples/native_scene3d_skinned.mui)
  support multiple skins, four weights, and STEP/LINEAR channels including
  quaternion rotation. Drive a clip by an integer `timeMs` signal or use
  [`play: true, looping: true`](../../mui/examples/native_scene3d_skinned_play.mui)
  on a visible native window. The CPU sampler keeps decoded assets and buffers
  in memory; animated poses currently upload geometry again, so this is not
  GPU skinning. CUBICSPLINE, morphs, secondary weight sets and arbitrary glTF
  extensions are not supported. The renderer displays both faces.
- **PBR:** on Direct3D 12 and Vulkan, `shader: "pbr"` uses a metallic-roughness
  BRDF (GGX, Smith visibility and Schlick Fresnel), with sRGB transfer and a
  fixed directional light plus approximate ambient. Standard glTF [base color,
  metallic/roughness, normal, occlusion and emissive maps](../../mui/examples/native_scene3d_pbr_maps.mui)
  can be sampled from five padded atlas planes. Texture PNGs share one UV set,
  use normalized nonrepeating coordinates and are resized to a common tile
  extent when needed. The shared atlas budget includes both PBR and non-PBR textures. Normal tangent space uses screen derivatives; there is
  no environment IBL, clearcoat/transmission, or PBR shadow-map pass. Metal
  currently rejects this shading mode explicitly.
- **Transparency:** mesh `color` may carry alpha; `opacity` and PNG alpha
  multiply for blended draws. `alphaMode: "mask"` writes depth for pixels
  at or above `alphaCutoff` (default 0.5). Blended draws test opaque depth
  but do not write depth. Sorting defaults to object anchor; request
  `transparencySort: "triangle"` to sort up to 16,384 blended triangles
  back-to-front by centroid across objects. Billboards keep their object
  anchors. Intersecting triangles are not split, and there is no
  order-independent per-pixel transparency.
- **Sprites:** a static PNG `Sprite3D`/`Sprite` uses a world-space bottom-center
  anchor and `billboard: none`, `yAxis`, or `spherical`; the latter two
  turn on the GPU without uploading geometry as the camera moves.
  Sprite shadows and animated sprite sheets are not supported.
- **Shaders:** Windows can load trusted document-local [HLSL vertex and pixel
  programs](NATIVE_SCENE3D_PIXEL_SHADER.md), with full function bodies, helpers
  and loops for clip position and RGB. The old single RGB expression remains
  available. Custom code cannot replace pipeline resources, alpha, blend or
  depth state, and cannot be reused unchanged from arbitrary SDL shaders.
- **Dynamic planar shadows:** the HD2D directional light can bind integer
  direction signals. A changed light recomputes clipped shadows on the static
  receiver using cached geometry; see the [interactive shadow
  example](../../mui/examples/native_scene3d_dynamic_shadows.mui). Multiple
  receivers and generalized GPU shadow maps are not implemented.

General lighting and multi-surface shadow maps, MTL, simulation, overlapping UI,
and camera capture remain outside this native subset. Unsupported MUI input
must fail rather than quietly drop content. This is not full SDL 3D parity.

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
python mocida/tools/verify-native-scene3d-host.py build/rust/native/mui-native.exe --materials --advanced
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
