// Standalone CPU check for the shader's stackless traversal contract.
#include <assert.h>
#include <math.h>
#include <string.h>
#include "../src/uikit/ray_scene.inc"

static int check_node(int index, int limit) {
    assert(index >= 0 && index < limit);
    float *node = rayData + 4 + 8*index;
    for (int j=0; j<3; ++j) assert(node[j] < node[4+j]);
    if (node[3] != 0) return index+1;
    int next = (int)node[7];
    assert(next > index+2 && next <= limit);
    int right = check_node(index+1, next);
    int end = check_node(right, next);
    assert(end == next);
    return end;
}

int main(void) {
    float objects[240*8], frame[RAY_FLOATS];
    for (int i=0; i<240; ++i) {
        float x = (float)(i*71 % 239);
        float b[] = { x,-1,0,x+1,1,1,42,(float)(i%2) };
        memcpy(objects+8*i, b, sizeof(b));
    }
    assert(UIGpuMesh_SetRayScene(objects,240));
    assert(rayData[0]==479 && check_node(0,479)==479);
    RayWrite(frame);
    assert(!frame[0]);
    UIGpuMesh_SetRayTracing(1);
    RayWrite(frame);
    assert(frame[0]==479);
    objects[3] = NAN;
    assert(!UIGpuMesh_SetRayScene(objects,1));
    assert(!UIGpuMesh_SetRayScene(objects,241));
    assert(!UIGpuMesh_SetRayScene(NULL,1));
    assert(rayData[0]==479);
    assert(UIGpuMesh_SetRayScene(NULL,0));
    assert(!rayData[0]);
    return 0;
}
