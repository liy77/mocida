# Experimental direct Vulkan presentation on Wayland

This is the SDL-free sibling of the [X11 presenter](VULKAN_XLIB.md).
It uses the caller's **real** `wl_display` and `wl_surface` via
`VK_KHR_wayland_surface`; no XWayland display or Xlib handles are needed.
The same indexed mesh pass and 1×/2×/4× MSAA options render into Vulkan
images and blit to the swapchain without a Mocida CPU readback. A software
driver still renders on the CPU; this is not a GPU performance benchmark.

## Build and test

With Vulkan development headers, a Vulkan ICD and `glslc` installed:

```sh
cmake -S mocida/src/native/scene3d -B build/scene3d-wayland \
  -DMOCIDA_NATIVE_VULKAN=ON -DMOCIDA_NATIVE_VULKAN_WAYLAND=ON \
  -DMOCIDA_BUILD_TESTS=ON
cmake --build build/scene3d-wayland
ctest --test-dir build/scene3d-wayland -V -R '^scene3d-vulkan-wayland$'
```

The regression additionally requires the Wayland client development
package, `wayland-scanner` and `wayland-protocols`. The presenter library
itself does not link the Wayland client library; the host and ICD own that
connection. Set both `MOCIDA_NATIVE_VULKAN_WAYLAND` and
`MOCIDA_NATIVE_VULKAN_XLIB` to build both window paths. With neither
enabled, offscreen Vulkan does not need either window system.

The regression opens a test window on the current Wayland compositor.
Use a private compositor to keep it off your desktop. For example, with
Weston and the Khronos validation layer installed, run after the build:

```sh
(
  set -eu
  export XDG_RUNTIME_DIR="$(mktemp -d)"
  export WAYLAND_DISPLAY=mocida-wsi-test
  unset DISPLAY WAYLAND_SOCKET
  weston --backend=headless --renderer=pixman --shell=kiosk --no-config \
    --socket="$WAYLAND_DISPLAY" --idle-time=0 --width=900 --height=650 \
    --log=build/scene3d-wayland/weston.log &
  compositor=$!
  trap 'kill "$compositor" 2>/dev/null || true; wait "$compositor" 2>/dev/null || true; rmdir "$XDG_RUNTIME_DIR" 2>/dev/null || true' EXIT
  for _ in $(seq 1 50); do
    test ! -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" || break
    sleep 0.1
  done
  test -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
  VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    ctest --test-dir build/scene3d-wayland -V -R '^scene3d-vulkan-wayland$'
)
```

The test waits for `xdg_surface.configure`, submits the asymmetric-textured
mesh at 240×180 then 317×197 with the camera moved, and checks four actual
Wayland compositor frame callbacks plus a zero-extent skip. It switches to
4× MSAA for the resized frames when available. It fails if a display is
available but the surface fails to configure, submit or complete callbacks.

Tested in WSL2 under private Weston 14.0.2 with Pixman and Mesa
Lavapipe/llvmpipe (LLVM 20.1.8) and Khronos validation: all three standalone
Vulkan CTests passed, four compositor callbacks completed with 4× MSAA at
the second extent, and the executable linked neither SDL nor X11.
These results are direct Wayland protocol coverage on a software stack,
not native Linux GPU driver or physical display validation. Frame
callbacks alone are not pixel comparisons.

## Embed a viewport

1. Assign the window role, finish the protocol handshake, and retain both
   Wayland handles. For a GTK-style embedded viewport, supply a dedicated
   `wl_subsurface`, not the parent surface used by the UI toolkit.
2. Pass `UINative3DWaylandWindow{display, surface}` to
   `UINative3D_CreateForWindow(UI_NATIVE_3D_VULKAN,
   UI_NATIVE_3D_WINDOW_WAYLAND, &window)`. The descriptor may be temporary,
   but both Wayland objects must outlive the renderer. No other renderer
   may attach buffers to the target.
3. Pump the host event loop and pass the current **physical buffer** size.
   The host manages buffer scale and synchronized subsurface state.
   Submit the first frame once mapped, then use frame callbacks to pace
   presentation; do not wait indefinitely for a hidden/unmapped surface.
   FIFO may throttle inside the Vulkan implementation, even though
   Mocida does not request a blocking image acquire.
4. Destroy the renderer before the Wayland surface or display. The
   [Vulkan Wayland WSI rules](https://docs.vulkan.org/spec/latest/chapters/VK_KHR_surface/wsi.html#platformCreateSurface_wayland)
   describe the Vulkan-managed attach, damage and commit.

The low-level path still uses the experimental indexed-mesh feature set.
It does not imply parity with the legacy Scene3D material/effects pipeline
or with every compositor and driver.
