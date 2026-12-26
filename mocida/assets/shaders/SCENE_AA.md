# Scene3D antialiasing

Set `MOCIDA_MSAA` before the first mesh pass. The default preserves the previous reverse-depth policy. Use `0` for off, `2` for 2x, or `4` for 4x. The legacy value `1` still requests 4x.
With `auto`, set `MOCIDA_RENDER_QUALITY` to 1 for FXAA, 2 for 2x (default), or 3–4 for 4x.

The mesh pass checks all attachments and retries lower sample counts. When AA is enabled, FXAA filters single-sample output and FSR 1 output before UI composition. The filter uses edge contrast and subpixel smoothing, informed by [Godot's tonemap shader](https://github.com/godotengine/godot/blob/master/servers/rendering/renderer_rd/shaders/effects/tonemap.glsl).

Run `compile_post.ps1` to rebuild SPIR-V, then `compile_dxil.ps1` with SPIRV-Cross and DXC on PATH for Direct3D 12. Deploy matching shaders together. The loader checks `MOCIDA_SHADER_DIR` and then the relative assets/shaders directories.

Build with MOCIDA_BUILD_TESTS enabled and run test_scene_aa from the mocida directory. On Windows use SDL_GPU_DRIVER=direct3d12. Check the Scene AA log and test at each quality level.
