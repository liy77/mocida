/* Public pointer lifetime + brute-force oracle for the private light index. */
#include <uikit/scene3d.h>
#include "../src/uikit/scene_light_pool.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>

enum { MANY = 4097 };
static void compare(UILightPool *pool, int count) {
    PrepareLights(pool, count);
    if (count > UI_LIGHT_PAGE) assert(pool->indexed == count);
    for (int k = 0; k < 100; ++k) {
        unsigned char seen[MANY] = {0};
        size_t cursor = 0;
        int id, candidates = 0;
        float x = (float)((k * 113) % 1700), y = (float)(k % 43), z = (float)((k * 413) % 2300);
        float r = k % 2 ? 0.0f : 96.0f;
        while ((id = NextLight(pool, count, &cursor, x, y, z, r)) >= 0) {
            assert(id < count && !seen[id]);
            seen[id] = 1;
            ++candidates;
        }
        if (count == MANY) assert(candidates < count / 4);
        for (int i = 0; i < count; ++i) {
            const UIPointLight *l = ReadLight(pool, i);
            float dx = x-l->x, dy = y-l->y, dz = z-l->z, reach = l->radius+r;
            if (l->enabled && dx*dx+dy*dy+dz*dz < reach*reach) assert(seen[i]);
        }
    }
}

int main(void) {
    UIScene3D *scene = UIScene3D_Create(800, 450);
    assert(scene);
    UILightPool pool = {0};
    UIColor rgb = {233,184,134,255};
    UIPointLight *saved[MANY];
    for (int i = 0; i < MANY; ++i) {
        saved[i] = UIScene3D_AddPointLight(scene, (float)(i*37%1700), (float)(i%43),
            (float)(i*811%2300), (float)(20+i%105), 1.25f, rgb);
        assert(saved[i] && UIScene3D_LightCount(scene) == i+1);
        UIPointLight *slot = ReserveLight(&pool, i);
        assert(slot);
        *slot = *saved[i];
        if (i == 31 || i == 32 || i == 63 || i == 256) compare(&pool, i+1);
    }
    assert(!UIScene3D_LightAt(scene, -1) && !UIScene3D_LightAt(scene, MANY));
    compare(&pool, MANY);
    for (int i = 0; i < MANY; ++i) {
        assert(UIScene3D_LightAt(scene, i) == saved[i]);
        assert(saved[i]->z == (float)(i*811%2300));
        LightSlot(&pool, i)->enabled = i % 3 != 0;
        LightSlot(&pool, i)->x = (float)(i*83%1700);
    }
    compare(&pool, MANY);
#ifndef MOCIDA_LEGACY_SCENE
    UIScene3D_ClearLights(scene);
    assert(UIScene3D_LightCount(scene) == 0);
    for (int i = 0; i < 97; ++i)
        assert(UIScene3D_AddPointLight(scene, 1, 2, 3, 4, 5, rgb));
    assert(UIScene3D_LightCount(scene) == 97);
#endif
    UIScene3D_Destroy(scene);
    FreeLightPool(&pool);
    puts("4097 stable light pointers, 600 spatial queries passed");
    return 0;
}
