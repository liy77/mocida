# Experimental Vulkan presentation on X11

This opt-in presenter draws the existing native Scene3D mesh pass into a borrowed Xlib window. The rendered color or MSAA resolve stays in Vulkan images and is blitted into the swapchain. Present does not transfer pixels to the CPU. The current implementation uses one fence-paced frame at a time; it is not a multi-frame pipeline or a performance benchmark.

## Build and test

On Linux, install a Vulkan SDK or the distribution Vulkan headers, loader and `glslc`, a Vulkan ICD, and the Xlib development headers. No SDL is needed.

```bash
cmake -S mocida/src/native/scene3d -B build/scene3d-xlib \
  -DMOCIDA_NATIVE_VULKAN=ON -DMOCIDA_NATIVE_VULKAN_XLIB=ON -DMOCIDA_BUILD_TESTS=ON
cmake --build build/scene3d-xlib
ctest --test-dir build/scene3d-xlib --output-on-failure
```

Run the Xlib test on an isolated X server or an XWayland session. The test skips if there is no X11 display. A software Vulkan ICD such as Lavapipe can validate swapchain behavior without measuring hardware speed. Offscreen Vulkan does not require Xlib; leave `MOCIDA_NATIVE_VULKAN_XLIB` off.

The smoke test submits the same asymmetric-textured cube and floor as the native mesh regression. It compares the actual X11 drawable against the independent offscreen Vulkan result, checks a synthetic button event sent only to the test window, and resizes with a moved camera and 4× MSAA when available. In WSLg XWayland with Lavapipe, all 43,200 initial pixels and all 62,449 resized pixels matched within two 8-bit values per RGB channel. The Linux suite passed 3/3. The same Xlib test also matched all pixels through Mesa Dozen on the host GeForce RTX 3060. That is Vulkan translated to Windows D3D12 in WSLg, not validation of a native Linux hardware driver.

## Host contract

- Pass `UINative3DXlibWindow` to `UINative3D_CreateForWindow(UI_NATIVE_3D_VULKAN, UI_NATIVE_3D_WINDOW_XLIB, ...)`. Keep the underlying Display and Window alive until after scene destruction. Call `XInitThreads` before the first Xlib call, even in a single-threaded host: the Vulkan implementation may use Xlib on internal threads.
- Pass the current drawable size in physical pixels to `UINative3D_Present`. A temporarily unavailable image, old drawable size or zero-sized drawable may skip submission; pump X11 events and retry with the current drawable size. Rebuilds drain only when retiring a swapchain. Base KHR WSI does not expose present-retirement fences; shutdown and resize timing beyond the tested drivers remain experimental. See the [Vulkan guide to swapchain semaphore reuse](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html).
- Presentation requires one graphics queue that also supports the X11 surface, transfer-destination swapchain images, and a blit-compatible RGBA or BGRA UNORM format. Unsupported configurations report an error rather than substituting a different renderer.

This is a standalone X11/XWayland presenter for the experimental indexed-mesh subset. It does not yet embed into GTK or MUI, target Wayland directly (see the [separate Wayland presenter](VULKAN_WAYLAND.md)), or bring the full Scene3D material, lighting, shadow or effects pipeline to native presentation.
