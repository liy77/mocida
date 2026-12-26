/* Holds references as the scene crosses every page and both old limits. */
#include <uikit/scene3d.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int main(void) {
    UIScene3D* scene = UIScene3D_Create(320, 200);
    CHECK(scene);
    const float tri[] = {0,0,0, 1,0,0, 0,1,0};
    UIMesh3D* saved[8192];
    for (int i = 0; i < 8192; ++i) {
        saved[i] = UIScene3D_AddMesh(scene, tri, 3, NULL, 0);
        CHECK(saved[i]);
        saved[i]->x = (float)i;
    }
    CHECK(!UIScene3D_AddMesh(scene, tri, 3, NULL, 0));
    CHECK(UIScene3D_MeshCount(scene) == 8192);
    CHECK(!UIScene3D_MeshAt(scene, -1) && !UIScene3D_MeshAt(scene, 8192));
    for (int i = 0; i < 8192; ++i) {
        CHECK(UIScene3D_MeshAt(scene, i) == saved[i]);
        CHECK(saved[i]->x == (float)i && saved[i]->positions[3] == 1);
    }
    UIScene3D_Destroy(scene);
    puts("8192 meshes, stable bindings, clean rejection at 8193");
    return 0;
}
