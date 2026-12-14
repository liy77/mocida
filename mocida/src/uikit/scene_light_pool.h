#ifndef MOCIDA_SCENE_LIGHT_POOL_H
#define MOCIDA_SCENE_LIGHT_POOL_H

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <math.h>

/* Public light pointers remain valid across additions. Only the directory of
 * pages grows. Small scenes keep their lights inline and use a direct scan. */
enum { UI_LIGHT_PAGE = 32 };
typedef struct {
    float lo[3], hi[3];
    size_t skip;
    int id;
} UILightNode;
typedef struct {
    UIPointLight first[UI_LIGHT_PAGE];
    UIPointLight **pages;
    size_t count, capacity;
    UILightNode *nodes;
    int indexed;
} UILightPool;

static inline UIPointLight *LightSlot(UILightPool *pool, int i) {
    return i < UI_LIGHT_PAGE ? &pool->first[i]
        : &pool->pages[i / UI_LIGHT_PAGE - 1][i % UI_LIGHT_PAGE];
}

static inline const UIPointLight *ReadLight(const UILightPool *pool, int i) {
    return i < UI_LIGHT_PAGE ? &pool->first[i]
        : &pool->pages[i / UI_LIGHT_PAGE - 1][i % UI_LIGHT_PAGE];
}

static UIPointLight *ReserveLight(UILightPool *pool, int i) {
    if (i < 0 || i == INT_MAX) return NULL;
    if (i >= UI_LIGHT_PAGE && (size_t)i / UI_LIGHT_PAGE > pool->count) {
        if (pool->count == pool->capacity) {
            size_t capacity = pool->capacity ? pool->capacity * 2 : 4;
            if (capacity > SIZE_MAX / sizeof(*pool->pages)) return NULL;
            UIPointLight **p = (UIPointLight **)realloc(pool->pages, capacity * sizeof(*p));
            if (!p) return NULL;
            pool->pages = p;
            pool->capacity = capacity;
        }
        UIPointLight *page = (UIPointLight *)malloc(UI_LIGHT_PAGE * sizeof(*page));
        if (!page) return NULL;
        pool->pages[pool->count++] = page;
    }
    pool->indexed = 0;
    return LightSlot(pool, i);
}

static void FreeLightPool(UILightPool *pool) {
    for (size_t i = 0; i < pool->count; ++i) free(pool->pages[i]);
    free(pool->pages);
    free(pool->nodes);
}

/* Build a balanced tree once per change in membership. Tree order never
 * changes public indices (including reserved scene parameters). Each node
 * points past its subtree so a query requires no stack or temporary list. */
typedef struct { float xyz[3]; int id; } UILightSplit;
static int CompareLight(const UILightSplit *a, const UILightSplit *b, int axis) {
    if (a->xyz[axis] < b->xyz[axis]) return -1;
    if (a->xyz[axis] > b->xyz[axis]) return 1;
    return (a->id > b->id) - (a->id < b->id);
}
static int LightX(const void *a, const void *b) { return CompareLight(a,b,0); }
static int LightY(const void *a, const void *b) { return CompareLight(a,b,1); }
static int LightZ(const void *a, const void *b) { return CompareLight(a,b,2); }

static size_t SplitLights(UILightNode *nodes, size_t index, UILightSplit *lights, int n) {
    UILightNode *node = &nodes[index];
    if (n == 1) {
        node->id = lights->id;
        return node->skip = index + 1;
    }
    float span[3];
    for (int axis = 0; axis < 3; ++axis) {
        float lo = lights->xyz[axis], hi = lo;
        for (int i = 1; i < n; ++i) {
            float p = lights[i].xyz[axis];
            if (p < lo) lo = p;
            if (p > hi) hi = p;
        }
        span[axis] = hi - lo;
    }
    int axis = span[0] > span[2] ? 0 : 2;
    if (span[1] > span[axis]) axis = 1;
    qsort(lights, n, sizeof(*lights), axis == 0 ? LightX : axis == 1 ? LightY : LightZ);
    node->id = -1;
    size_t right = SplitLights(nodes, index + 1, lights, n / 2);
    return node->skip = SplitLights(nodes, right, lights + n / 2, n - n / 2);
}

static void PrepareLights(UILightPool *pool, int n) {
    if (n <= UI_LIGHT_PAGE) return;
    if (pool->indexed != n) {
        /* The index is optional. On memory pressure keep the exact linear path. */
        if ((size_t)n > SIZE_MAX / (2 * sizeof(UILightNode))) return;
        UILightSplit *order = (UILightSplit *)malloc((size_t)n * sizeof(*order));
        if (!order) return;
        UILightNode *nodes = (UILightNode *)realloc(pool->nodes, (2 * (size_t)n - 1) * sizeof(*nodes));
        if (!nodes) { free(order); return; }
        pool->nodes = nodes;
        for (int i = 0; i < n; ++i) {
            const UIPointLight *l = ReadLight(pool, i);
            order[i] = (UILightSplit){{l->x, l->y, l->z}, i};
        }
        SplitLights(nodes, 0, order, n);
        free(order);
        pool->indexed = n;
    }
    /* Callers may move a light through its returned pointer at any time
     * between frames. Refit leaves and parents in one bottom-up pass. */
    for (size_t i = pool->nodes[0].skip; i-- > 0;) {
        UILightNode *node = &pool->nodes[i];
        if (node->id >= 0) {
            const UIPointLight *l = ReadLight(pool, node->id);
            float p[] = {l->x, l->y, l->z};
            for (int axis = 0; axis < 3; ++axis) {
                node->lo[axis] = l->enabled ? p[axis] - l->radius : INFINITY;
                node->hi[axis] = l->enabled ? p[axis] + l->radius : -INFINITY;
            }
        } else {
            const UILightNode *a = node + 1, *b = &pool->nodes[a->skip];
            for (int axis = 0; axis < 3; ++axis) {
                node->lo[axis] = fminf(a->lo[axis], b->lo[axis]);
                node->hi[axis] = fmaxf(a->hi[axis], b->hi[axis]);
            }
        }
    }
}

static inline int NextLight(const UILightPool *pool, int count, size_t *cursor,
                            float x, float y, float z, float radius) {
    if (count <= UI_LIGHT_PAGE || pool->indexed != count)
        return *cursor < (size_t)count ? (int)(*cursor)++ : -1;
    while (*cursor < pool->nodes[0].skip) {
        const UILightNode *node = &pool->nodes[*cursor];
        if (x + radius < node->lo[0] || x - radius > node->hi[0] ||
            y + radius < node->lo[1] || y - radius > node->hi[1] ||
            z + radius < node->lo[2] || z - radius > node->hi[2]) {
            *cursor = node->skip;
        } else {
            ++*cursor;
            if (node->id >= 0) return node->id;
        }
    }
    return -1;
}
#endif
