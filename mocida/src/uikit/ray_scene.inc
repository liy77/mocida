/* Render thread only. Preorder traversal uses escape indices, no GPU stack.
 * Each node fits two std140 vec4s. A positive tag is a leaf material.
 * At 240 leaves even the extended frame fits in a 16 KiB uniform block. */
enum { RAY_CAP = 240, RAY_FLOATS = 4 + 8 * (2 * RAY_CAP - 1) };
static float rayData[RAY_FLOATS];
static int rayEnabled;
typedef struct { float lo[3], hi[3], tag, shape; } RayBox;

static int RayBuild(RayBox *boxes, int count, int index) {
    float *node = rayData + 4 + 8 * index;
    int axis = 0;
    for (int k = 0; k < 3; ++k) {
        node[k] = boxes[0].lo[k];
        node[4+k] = boxes[0].hi[k];
        for (int i = 1; i < count; ++i) {
            node[k] = fminf(node[k], boxes[i].lo[k]);
            node[4+k] = fmaxf(node[4+k], boxes[i].hi[k]);
        }
        if (node[4+k]-node[k] > node[4+axis]-node[axis]) axis = k;
    }
    node[3] = count == 1 ? boxes->tag : 0;
    node[7] = count == 1 ? boxes->shape : (float)(index + 2 * count - 1);
    if (count == 1) return index + 1;
    /* Stable median split. Built only when a scene is registered. */
    for (int i = 1; i < count; ++i) {
        RayBox box = boxes[i];
        int j = i;
        while (j && boxes[j-1].lo[axis]+boxes[j-1].hi[axis] > box.lo[axis]+box.hi[axis]) {
            boxes[j] = boxes[j-1];
            --j;
        }
        boxes[j] = box;
    }
    int mid = count / 2;
    int right = RayBuild(boxes, mid, index+1);
    return RayBuild(boxes+mid, count-mid, right);
}

int UIGpuMesh_SetRayScene(const float *items, int count) {
    if (count < 0 || count > RAY_CAP || (count && !items)) return 0;
    RayBox boxes[RAY_CAP];
    for (int i = 0; i < count; ++i) {
        const float *b = items + 8*i;
        for (int j = 0; j < 8; ++j) if (!isfinite(b[j])) return 0;
        if (!(b[6] > 0) || (b[7] != 0 && b[7] != 1)) return 0;
        for (int j = 0; j < 3; ++j) {
            if (b[j] >= b[j+3]) return 0;
            boxes[i].lo[j] = b[j];
            boxes[i].hi[j] = b[j+3];
        }
        boxes[i].tag = b[6];
        boxes[i].shape = b[7];
    }
    memset(rayData, 0, sizeof(rayData));
    if (count) rayData[0] = (float)RayBuild(boxes, count, 0);
    return 1;
}

void UIGpuMesh_SetRayTracing(int enabled) {
    rayEnabled = enabled != 0;
}

static void RayWrite(float *dst) {
    memcpy(dst, rayData, sizeof(rayData));
    if (!rayEnabled) dst[0] = 0;
}
