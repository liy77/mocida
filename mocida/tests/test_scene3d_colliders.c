/* Regression: growth must preserve bindings held by moving doors. */
#include <uikit/scene3d.h>
#include <assert.h>
#include <stdio.h>

int main(void) {
    UIScene3D* scene = UIScene3D_Create(320, 200);
    assert(scene);
    UICollider3D* first = UIScene3D_AddCollider(scene, 10, -170, 10, 30, 0, 30);
    assert(first);
    UICollider3D* overflow = NULL;
    for (int i = 0; i < 5000; ++i) {
        UICollider3D* c = UIScene3D_AddCollider(scene, 1000 + i * 40, -170, 0,
                                                1020 + i * 40, 0, 20);
        assert(c);
        if (i == 512) overflow = c;
    }
    assert(UIScene3D_ColliderCount(scene) == 5001);
    assert(first->minX == 10 && overflow && overflow->minX == 1000 + 512 * 40);
    first->solid = 0;
    overflow->solid = 0;
    assert(!UIScene3D_CapsuleBlocked(scene, 20, -165, 20, 5, 165));
    assert(!UIScene3D_CapsuleBlocked(scene, 1010 + 512 * 40, -165, 10, 5, 165));
    assert(UIScene3D_CapsuleBlocked(scene, 1010 + 4999 * 40, -165, 10, 5, 165));
    UIScene3D_ClearColliders(scene);
    assert(UIScene3D_ColliderCount(scene) == 0);
    assert(UIScene3D_AddCollider(scene, 0, -100, 0, 10, 0, 10));
    UIScene3D_Destroy(scene);
    puts("Dynamic collider growth and stable pointers passed");
    return 0;
}
