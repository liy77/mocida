// Run from mocida/ with the matching SPIR-V or DXIL assets in assets/shaders.
// Set MOCIDA_MSAA and MOCIDA_RENDER_QUALITY before launch to test a preset.
#include <uikit/gpu_mesh.h>
#include <SDL3/SDL.h>
#include <stdio.h>

int main(void) {
    if (!SDL_Init(SDL_INIT_VIDEO)) return 1;
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_GPU_MESH", "2", true);
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    int result = 1;
    if (!pass || !UIGpuMesh_IsReady(pass) || !UIGpuMesh_FsrAvailable()) goto cleanup;

    // The diagnostic triangle spans x=80..320 and y=80..220. Check both
    // sides to catch cropped post-process UVs, then switch back to native.
    static uint32_t pixels[300][400];
    const float frame[12] = {0};
    for (int i = 0; i < 3; ++i) {
        UIGpuMesh_SetFsrMode(i == 1 ? 1 : 0);
        if (!UIGpuMesh_RasterScreenTris(pass, &pixels[0][0], 400, 300, NULL, 0, 100.f, frame)) goto cleanup;
        if (pixels[100][120] == pixels[100][10] || pixels[100][280] == pixels[100][390] ||
            pixels[100][120] == pixels[100][280]) goto cleanup;
    }
    result = 0;
cleanup:
    if (result) fprintf(stderr, "Scene AA smoke test failed: %s\n", SDL_GetError());
    UIGpuMesh_Shutdown();
    UIGpu_ShutdownDefault();
    SDL_Quit();
    return result;
}
