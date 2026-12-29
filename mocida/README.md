# Mocida C SDK

The desktop library exposes [native.h](src/headers/uikit/native.h), a C API for platform windows, controls, events and drawing. The [desktop guide](docs/NATIVE_UI.md) covers interactions and the [coverage matrix](docs/PARITY.md) tracks differences across hosts. Older UIWidget renderer sources are retained for migration and excluded from the SDK.

## Building

Use CMake 3.16+ with the C and C++ toolchains for your desktop. Run from the repository root.

```sh
cmake -S mocida -B build/c-sdk -DMOCIDA_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/c-sdk --config Release --parallel
ctest --test-dir build/c-sdk -C Release --output-on-failure
cmake --install build/c-sdk --prefix build/sdk --config Release
```

To integrate from source, call `add_subdirectory(mocida)` and link `Mocida::Native`. Include `<uikit/native.h>`. Set `MOCIDA_SCENE3D=ON` for the separate `mocida_native_scene3d` archive. The [root build](../README.md#quick-start) includes the MUI tools and enables 3D by default.

- Windows requires Visual Studio with Desktop C++ and the Windows SDK. For WebView2 set `MOCIDA_WEBVIEW2_NUGET_DIR` to the extracted Microsoft.Web.WebView2 NuGet package.
- macOS requires Xcode and the macOS SDK. The Metal viewport uses the system Metal frameworks.
- Linux requires GTK 3.22+, Pango, Fontconfig and pkg-config. For 3D install Vulkan development files, glslc, X11 and Wayland development files. GStreamer enables video. WebKitGTK 4.1 or 4.0 enables a browser. Use a display or Xvfb for tests.

Enable the browser with `-DMOCIDA_NATIVE_WEBVIEW=ON` in CMake or the environment variable `MOCIDA_NATIVE_WEBVIEW=1` for Python builds. Missing required platform libraries stop configuration.

## Licensing

See [LICENSE.md](../LICENSE.md) and the [third-party notices](licenses).

## Cross compilation

Set a CMake toolchain file for the target and pass the matching Cargo target, SDK and pkg-config sysroot. The Windows loader follows the target architecture (x86, x64 or ARM64). Emscripten header discovery follows Cargo's host triple. Android builds skip desktop GTK linkage. iOS links UIKit and its graphics frameworks.

The GTK 3 backend can be selected on FreeBSD, NetBSD, OpenBSD and DragonFly BSD. These configurations are experimental. Desktop portals, capture, foreign windows and video depend on the local desktop services and need testing on each OS.

For a compile-only check, run `python mocida/tests/cross_core.py` with Zig 0.14 on PATH. This checks the five portable C sources for Linux x86, x86-64, Arm, Arm64, RISC-V 64, PowerPC64 LE and s390x. It does not link a graphical host or run native controls. Run `cmake -P mocida/tests/webview_arch.cmake` to check Windows SDK selection.
