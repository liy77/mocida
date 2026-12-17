/* Optional integration test: this host links the existing mocida / SDL runtime.
 * The separate test_native_scene3d target has no such dependency. */
#include <uikit/native_scene3d_mesh.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "Failed at line %d: %s [%s]\n", __LINE__, #expr, UINative3D_Error()); \
    goto done; \
} } while (0)

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    UINative3DBackend driver;
    if (!strcmp(argv[1], "d3d12")) driver = UI_NATIVE_3D_D3D12;
    else if (!strcmp(argv[1], "vulkan")) driver = UI_NATIVE_3D_VULKAN;
    else if (!strcmp(argv[1], "metal")) driver = UI_NATIVE_3D_METAL;
    else return 2;
    int result = 1;
    UINative3D* target = NULL;
    UIScene3D* scene = UIScene3D_Create(480, 300);
    CHECK(scene);
    UIScene3D_SetMode(scene, UI_GFX_MODE_3D_AUX);
    UIScene3D_EnableFps(scene, 0, 0, 0);
    UICamera3D* eye = UIScene3D_Camera(scene);
    CHECK(eye);
    eye->y = 0;
    eye->pitch = -15;
    eye->zoom = 1;

    /* The two meshes and FPS eye from test_virtual_shadows.c, without lights,
     * shadow flags or post-processing: checking geometry, not shading. */
    const float floor[] = {-260,120,-120, 260,120,-120, 260,120,-520, -260,120,-520};
    const float top[] = {-45,10,-275, 45,10,-275, 45,10,-365, -45,10,-365};
    const uint32_t indices[] = {0,1,2, 0,2,3};
    CHECK(UIScene3D_AddMesh(scene, floor, 4, indices, 6));
    CHECK(UIScene3D_AddMesh(scene, top, 4, indices, 6));
    CHECK(UIScene3D_MeshCount(scene) == 2);
    UIMesh3D* ground = UIScene3D_MeshAt(scene, 0);
    UIMesh3D* raised = UIScene3D_MeshAt(scene, 1);
    CHECK(ground && raised);
    UINative3DVertex vertices[8];
    uint32_t rebased[12];
    UINative3DFlatBatch batch = {vertices, 8, rebased, 12, 0, 0};
    CHECK(!UINative3D_AppendFlatMesh(&batch, ground)); /* shadows by default */
    CHECK(UIScene3D_SetMeshMaterial(scene, 0, 0, .5f, 0));
    CHECK(UIScene3D_SetMeshMaterial(scene, 1, 0, .5f, 0));
    ground->color = (UIColor){51,102,230,1};
    raised->color = (UIColor){230,51,26,1};
    CHECK(UINative3D_AppendFlatMesh(&batch, ground));
    UIMesh3D bad = *raised;
    bad.color.a = .5f;
    CHECK(!UINative3D_AppendFlatMesh(&batch, &bad));
    bad = *raised;
    bad.albedoPath = "not-loaded.png";
    CHECK(!UINative3D_AppendFlatMesh(&batch, &bad));
    bad = *raised;
    bad.metallic = 1;
    CHECK(!UINative3D_AppendFlatMesh(&batch, &bad));
    bad = *raised;
    bad.normalSlot = 1;
    CHECK(!UINative3D_AppendFlatMesh(&batch, &bad));
    bad = *raised;
    uint32_t invalid[] = {0,4,2,0,2,3};
    bad.indices = invalid;
    CHECK(!UINative3D_AppendFlatMesh(&batch, &bad));
    CHECK(batch.vertexCount == 4 && batch.indexCount == 6);
    CHECK(UINative3D_AppendFlatMesh(&batch, raised));
    CHECK(!UINative3D_AppendFlatMesh(&batch, raised)); /* no space */
    CHECK(batch.vertexCount == 8 && batch.indexCount == 12 && rebased[6] == 4 && rebased[11] == 7);
    target = UINative3D_Create(driver);
    if (!target && driver == UI_NATIVE_3D_METAL &&
        !strcmp(UINative3D_Error(), "Metal: no system default device")) {
        fprintf(stderr, "Skipped: %s\n", UINative3D_Error());
        result = 77;
        goto done;
    }
    CHECK(target);
    CHECK(UINative3D_UploadFlatBatch(target, &batch));
    UINative3DCamera camera = {eye->x, eye->y, eye->z, eye->yaw, eye->pitch, 78, 1, 2000};
    const uint8_t sky[] = {16,25,41,255};
    static uint8_t pixels[480 * 300 * 4];
    CHECK(UINative3D_Render(target, &camera, 480, 300, sky, pixels, sizeof pixels));
    unsigned blue = 0, red = 0;
    for (size_t i = 0; i < sizeof pixels; i += 4) {
        if (pixels[i+2] > 200 && pixels[i] < 90) ++blue;
        if (pixels[i] > 200 && pixels[i+2] < 90) ++red;
    }
    printf("Legacy UIMesh3D -> %s: %u receiver, %u raised pixels\n", argv[1], blue, red);
    CHECK(blue > 18000 && red > 35);

    /* Move the live second mesh behind the eye and re-use both buffers. */
    raised->z = 500;
    batch.vertexCount = batch.indexCount = 0;
    CHECK(UINative3D_AppendFlatMesh(&batch, ground));
    CHECK(UINative3D_AppendFlatMesh(&batch, raised));
    CHECK(UINative3D_UploadFlatBatch(target, &batch));
    CHECK(UINative3D_Render(target, &camera, 480, 300, sky, pixels, sizeof pixels));
    for (size_t i = 0; i < sizeof pixels; i += 4) CHECK(pixels[i] < 90);

    /* Local triangle, rolled, pitched and yawed; check the Rz/Rx/Ry order. */
    const float tri[] = {1,2,3, 2,1,3, 1,2,1};
    UIMesh3D* m = UIScene3D_AddMesh(scene, tri, 3, NULL, 0);
    CHECK(m);
    m->castsShadow = 0;
    m->scale = 2;
    m->yaw = m->pitch = m->roll = 90;
    m->x = 10; m->y = 20; m->z = 30;
    batch.vertexCount = batch.indexCount = 0;
    CHECK(UINative3D_AppendFlatMesh(&batch, m));
    CHECK(batch.indexCount == 3 && rebased[2] == 2);
    CHECK(fabsf(vertices[0].x - 12) < .0001f && fabsf(vertices[0].y - 14) < .0001f &&
          fabsf(vertices[0].z - 34) < .0001f && !memcmp(tri, m->positions, sizeof tri));
    result = 0;
done:
    UINative3D_Destroy(target);
    UIScene3D_Destroy(scene);
    return result;
}
