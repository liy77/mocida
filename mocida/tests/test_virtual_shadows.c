/* Run from mocida/ so the SPIR-V assets are visible. No window is needed. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include "../src/uikit/gpu_vsm.h"
#include "../src/uikit/mocida_vsm.h"
#include <uikit/gpu.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s failed (%s)\n", __FILE__, __LINE__, #expr, SDL_GetError()); \
    return 1; } } while (0)

static int verifyPlan(int tile) {
    float frame[12] = {0};
    float projection[6] = {1, 0, 1, 0, 1, 1};
    VsmFrame plan;
    VsmPlan(&plan, frame, projection, tile, 1080, .48f, -.36f, 2960.f, -1450.f, 2500.f);
    CHECK(plan.count <= 17 && plan.count > 1 && plan.fine > 0);
    CHECK(plan.pages[0].size == tile * 3);
    int seen[17] = {0};
    for (int i = 0; i < 320; ++i) {
        unsigned id = (plan.gpu.table[i / 4] >> (8 * (i % 4))) & 255u;
        if (!id) continue;
        CHECK(id < (unsigned)plan.count && !seen[id]);
        seen[id] = 1;
        const VsmPage* page = &plan.pages[id];
        const int n = i < 64 ? 8 : 16;
        const int cell = i < 64 ? i : i-64;
        CHECK(page->x == (cell % n + .5f - n * .5f) * (2960.f / n));
        CHECK(page->z == (cell / n + .5f - n * .5f) * (2960.f / n));
        float bounds[] = {page->x, 0, page->z, page->x, 0, page->z};
        CHECK(VsmOverlap(&plan, page, bounds));
        bounds[0] = bounds[3] = 100000.f;
        CHECK(!VsmOverlap(&plan, page, bounds));
    }
    for (int i = 1; i < plan.count; ++i) {
        const VsmPage* p = &plan.pages[i];
        CHECK(seen[i] && p->size == tile && p->left >= 0 && p->top >= 0);
        CHECK(p->left + tile <= tile * 5 && p->top + tile <= tile * 5);
        for (int j = 0; j < i; ++j) {
            const VsmPage* q = &plan.pages[j];
            CHECK(p->left >= q->left + q->size || p->top >= q->top + q->size ||
                  p->left + tile <= q->left || p->top + tile <= q->top);
        }
    }
    VsmFrame turned;
    projection[0] = -1;
    VsmPlan(&turned, frame, projection, tile, 1080, .48f, -.36f, 2960.f, -1450.f, 2500.f);
    CHECK(memcmp(plan.gpu.table, turned.gpu.table, sizeof(plan.gpu.table)) != 0);
    return 0;
}

static int verifyPixels(const char* mode) {
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_VSM", mode, true);
    UIGpuMeshPass* pass = UIGpuMesh_Ensure();
    CHECK(UIGpuMesh_IsReady(pass) && UIGpuMesh_UsesMaterialPipeline(pass));
    CHECK(UIGpuMesh_VsmEnabled(pass) == (*mode != '0'));
    /* Only a receiver is in the screen stream. Its caster at y=0 is present
       solely in the world stream. Moving it out of view must clear the atlas. */
    float xyz[] = {-55,0,-55, 55,0,-55, 0,0,55};
    UIMesh3D mesh = { .positions=xyz, .vertexCount=3, .visible=1, .castsShadow=1 };
    UIMeshPose pose = { .geometry=xyz, .x=138, .z=-126, .scale=1, .cy=1, .cp=1, .cr=1 };
    UIGpuShadowScene scene = { &mesh, &pose, 1, {1, 0, 1, 0, 1, 1} };
    float frame[12] = {0,0,0,2,1};
    float verts[3][UI_GPU_MATERIAL_VERTEX_FLOATS] = {{0}};
    for (int i=0; i<3; ++i) {
        float* v = verts[i];
        v[0] = i == 1 ? 128 : 0;
        v[1] = i == 2 ? 128 : 0;
        v[2] = .5f;
        v[16] = 90; v[17] = 100; v[18] = -90;
        v[23] = -1;
        v[28] = 1;
    }
    uint32_t pixels[64*64];
    unsigned red[3];
    for (int k=0; k<3; ++k) {
        pose.x = k == 1 ? 138 : 20000;
        CHECK(UIGpuMesh_RasterScene(pass, pixels, 64, 64, verts[0], 3, 2000, frame, &scene));
        red[k] = pixels[32*64 + 32] & 255u;
    }
    printf("MOCIDA_VSM=%s red: %u -> %u -> %u\n", mode, red[0], red[1], red[2]);
    CHECK(red[0] == red[2]);
    CHECK(*mode == '0' ? red[0] == red[1] : red[0] > red[1] + 5);
    if (*mode != '0') {
        /* Turn away so the receiver is served by the coarse root only.
           Switch to indexed geometry and clear the caster without moving it. */
        uint32_t indices[] = {0, 1, 2};
        mesh.indices = indices;
        mesh.indexCount = 3;
        pose.x = 138;
        pose.z = -950;
        scene.projection[0] = -1;
        for (int i = 0; i < 3; ++i) verts[i][18] = -914;
        CHECK(UIGpuMesh_RasterScene(pass, pixels, 64, 64, verts[0], 3, 2000, frame, &scene));
        unsigned root = pixels[32*64 + 32] & 255u;
        mesh.castsShadow = 0;
        CHECK(UIGpuMesh_RasterScene(pass, pixels, 64, 64, verts[0], 3, 2000, frame, &scene));
        unsigned clear = pixels[32*64 + 32] & 255u;
        CHECK(clear > root + 5);
    }
    UIGpuMesh_Shutdown();
    return 0;
}

/* Exercise Scene3D's public mesh path. Both quads lack authored normals.
   The receiver spans a large depth interval, so affine interpolation would
   put the shadow outside the probe pixel. */
static int verifyFlatReceiver(void) {
    SDL_Surface* surface = SDL_CreateSurface(480, 300, SDL_PIXELFORMAT_RGBA32);
    CHECK(surface);
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(surface);
    CHECK(renderer);
    UIScene3D* scene = UIScene3D_Create(480, 300);
    CHECK(scene);
    UIScene3D_SetMode(scene, UI_GFX_MODE_3D_AUX);
    UIScene3D_EnableFps(scene, 0, 0, 0);
    UICamera3D* eye = UIScene3D_Camera(scene);
    eye->y = 0;
    eye->pitch = -15;
    eye->zoom = 1;
    const float floor[] = {-260,120,-120, 260,120,-120, 260,120,-520, -260,120,-520};
    const float top[] = {-45,10,-275, 45,10,-275, 45,10,-365, -45,10,-365};
    const uint32_t indices[] = {0,1,2, 0,2,3};
    UIMesh3D* receiver = UIScene3D_AddMesh(scene, floor, 4, indices, 6);
    CHECK(receiver);
    receiver->castsShadow = 0;
    UIMesh3D* caster = UIScene3D_AddMesh(scene, top, 4, indices, 6);
    CHECK(caster);
    UIScene3D_AddDirectionalLight(scene, .48f, -1, -.36f, 1.3f, (UIColor){255,255,255,1});
    Uint8 red[2];
    for (int i = 0; i < 2; ++i) {
        caster->castsShadow = i;
        UIScene3D_Render(scene, renderer, 0, 0, 1);
        SDL_RenderPresent(renderer);
        red[i] = ((const Uint8*)surface->pixels)[120 * surface->pitch + 205 * 4];
    }
    printf("Scene3D flat receiver: %u -> %u\n", red[0], red[1]);
    UIScene3D_Destroy(scene);
    UIScene3D_ClearProcessCaches();
    UIGpuMesh_Shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    CHECK(red[0] > red[1] + 5);
    return 0;
}

int main(int argc, char** argv) {
    CHECK(!verifyPlan(512) && !verifyPlan(768));
    if (argc > 1 && !strcmp(argv[1], "--plan-only")) return 0;
    CHECK(SDL_Init(SDL_INIT_VIDEO));
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_REQUIRE_RENDERER", "vulkan", true);
    CHECK(!verifyPixels("0") && !verifyPixels("1") && !verifyPixels("2"));
    CHECK(!verifyFlatReceiver());
    UIGpu_ShutdownDefault();
    SDL_Quit();
    return 0;
}
