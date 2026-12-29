# Mocida Temporal for D3D12

This optional x64 plug-in works with the synchronous RGBA path of Native Scene3D. Build the host library from the same commit. The default build does not require either SDK.

Use [NVIDIA DLSS](https://github.com/NVIDIA/DLSS/tree/9981c6350dc58c0ce21f024fd65e31e851c31689) and the signed Windows binaries from [AMD FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v2.4.0). Fetch the full binaries when using Git LFS. Keep both SDKs outside this repository and review the vendors' distribution terms. Do not commit SDK files.

Run these commands from the root of Mocida with MSVC, CMake and the Windows SDK installed. Adjust the two checkout paths.

```powershell
cmake -S mocida/src/native/scene3d -B build/scene3d -A x64
cmake --build build/scene3d --config Release
cmake -S mocida/src/native/scene3d/temporal -B build/temporal -A x64 -DNGX_ROOT=C:/SDK/DLSS -DFSR_ROOT=C:/SDK/FidelityFX-SDK "-DMOCIDA_SCENE_LIBRARY=$PWD/build/scene3d/Release/mocida_native_scene3d.lib"
cmake --build build/temporal --config Release
cmake --install build/temporal --config Release --prefix build/temporal/Release
$env:MOCIDA_UPSCALE='fsr'
$env:MOCIDA_FRAME_GENERATION='1'
./build/temporal/Release/temporal_smoke.exe fg
$env:MOCIDA_UPSCALE='dlss'
./build/temporal/Release/temporal_smoke.exe fg
```

The last test needs an RTX card with DLSS Super Resolution. Frame interpolation is performed by AMD's SDK in both tests. The test changes the viewport size, uses a non-aligned width, checks the output boundary, resets history on a camera cut and verifies that each intermediate image can only be read once. For the ordinary native test unset both variables and omit the argument.

## Runtime contract

Install into the directory of the executable. Keep `nvngx_dlss.dll` next to the program and `MocidaTemporal.dll` with the AMD runtimes in its `mocida-gpu` subdirectory. Set `MOCIDA_UPSCALE` before starting the process to `auto`, `dlss`, `fsr` or `off` (default). Automatic mode checks NGX availability first. The AMD loader selects a supported version at runtime and reports it through stderr. Check for the dispatch success line as a provider name alone does not prove a successful frame.

Only perspective scenes using a post chain at 640 × 360 or larger are eligible. Quality mode renders each dimension at two thirds, retaining the requested MSAA. The physical camera remains unjittered. A subpixel viewport offset is applied during rasterization and removed before the full-screen passes. Projection history and depth sample zero generate camera motion in pixels. Independently moving objects and transparencies may show temporal artifacts. The output image remains at the requested dimensions.

To interpolate, set `MOCIDA_FRAME_GENERATION=1`. Before rendering, call `UINative3D_BeginTemporalFrame(reset)` on the render thread with a nonzero argument on a cut or scene change. After a successful render, call `UINative3D_TakeIntermediate(argb, width * height)` on the same thread. A return value of 1 supplies an optional opaque ARGB midpoint for display before the new original frame. The main output is still RGBA. Reset frames have no midpoint. Compose UI after this step. Never advance the simulation for interpolated frames. The native HWND swap chain does not use this plug-in.

The automatic default on a new installation remains native resolution. Generated images add latency and readback traffic. Compare real frame rate, generated throughput and latency separately before opting into either feature.
