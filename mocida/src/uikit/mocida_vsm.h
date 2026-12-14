// Directional virtual shadows for the SDL GPU mesh pass. No GPU readback.
// Sizes and table packing are shared with virtual_shadow.glsl.
#ifndef MOCIDA_VSM_H
#define MOCIDA_VSM_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

enum { VSM_SLOTS = 16, VSM_GUARD = 8, VSM_WORDS = (64 + 256) / 4 };
typedef struct {
    float light[4];   // origin in projected world cm, slope per cm of height
    float volume[4];  // extent, ceiling, depth range, physical tile edge
    uint32_t table[VSM_WORDS]; // R8 addresses, 0 = not resident
} VsmUniforms;
typedef struct {
    float x, z, span;
    int left, top, size;
} VsmPage;
typedef struct {
    VsmUniforms gpu;
    VsmPage pages[1 + VSM_SLOTS];
    int count, fine;
} VsmFrame;

// Anchor the virtual grid in world space so sub-page camera motion never
// changes the quantization of a receiver. The coarse level covers all misses.
static void VsmPlan(VsmFrame* plan, const float* frame, const float* projection, int tile, int height,
                    float sx, float sz, float width, float ceiling, float depthRange) {
    memset(plan, 0, sizeof(*plan));
    const float x=frame[0], y=frame[1], z=frame[2];
    const float step=width/8.f;
    const float eyeX=x+y*sx, eyeZ=z+y*sz;
    const float ox=floorf(eyeX/step+.5f)*step, oz=floorf(eyeZ/step+.5f)*step;
    VsmUniforms* gpu=&plan->gpu;
    gpu->light[0]=ox; gpu->light[1]=oz; gpu->light[2]=sx; gpu->light[3]=sz;
    gpu->volume[0]=width; gpu->volume[1]=ceiling; gpu->volume[2]=depthRange;
    gpu->volume[3]=(float)tile;
    plan->pages[0]=(VsmPage){ox,oz,width,0,0,3*tile};
    plan->count=1;

    // Estimate visible receivers from the camera footprint at eye and floor
    // height. Rank by projected size, reserving some capacity for the mid field.
    const float cy=projection[0], sy=projection[1], pitch=fabsf(projection[3]);
    const float spread=1.f/fmaxf(.35f,fabsf(projection[4])) + pitch;
    const float focus=fminf(1.55f,fmaxf(.55f,height*fabsf(projection[5])/1120.f));
    for (int n=16; n>=8; n/=2) {
        const float cell=width/n;
        const int budget=n==16 ? 10 : VSM_SLOTS+1-plan->count;
        float scores[VSM_SLOTS]={0};
        int ids[VSM_SLOTS]={0};
        for (int id=0; id<n*n; ++id) {
            float score=0.f;
            for (int floor=0; floor<2; ++floor) {
                const float dx=ox+((id%n)+.5f-n*.5f)*cell-eyeX-floor*150.f*sx;
                const float dz=oz+((id/n)+.5f-n*.5f)*cell-eyeZ-floor*150.f*sz;
                const float forward=dx*sy-dz*cy, side=fabsf(dx*cy+dz*sy);
                const float radius=.72f*cell;
                if (forward < -radius-190.f*pitch || side > fmaxf(0,forward)*spread+radius*(1+spread)) continue;
                const float distance=sqrtf(dx*dx+dz*dz);
                const float reach=width*focus*(n==16?.18f:.42f);
                if (distance > reach+radius) continue;
                float importance=1.f/(1.f+(distance+.55f*side-.25f*forward)/cell);
                if (n==8 && distance < reach*.32f) importance*=.35f;
                score=fmaxf(score,importance);
            }
            if (score<=scores[budget-1]) continue;
            int at=budget-1;
            while (at && score>scores[at-1]) {
                scores[at]=scores[at-1]; ids[at]=ids[at-1]; --at;
            }
            scores[at]=score; ids[at]=id;
        }
        for (int j=0; j<budget && scores[j]>0; ++j) {
            const int slot=plan->count-1, id=ids[j], entry=(n==8 ? 0 : 64)+id;
            gpu->table[entry/4] |= (uint32_t)(slot+1) << (8*(entry%4));
            // The root occupies the first 3x3 tiles in a 5x5 atlas.
            const int col=slot<6 ? 3+slot%2 : (slot-6)%5;
            const int row=slot<6 ? slot/2 : 3+(slot-6)/5;
            plan->pages[plan->count++]=(VsmPage){
                ox+(id%n+.5f-n*.5f)*cell,oz+(id/n+.5f-n*.5f)*cell,
                cell*tile/(tile-2*VSM_GUARD),col*tile,row*tile,tile};
        }
        if (n==16) plan->fine=plan->count-1;
    }
}

// Project an AABB once per virtual page. The padding covers shader sway.
static bool VsmOverlap(const VsmFrame* plan, const VsmPage* page, const float* bounds) {
    const float* light=plan->gpu.light;
    const float half=page->span*.5f+16.f;
    for (int k=0; k<2; ++k) {
        const float slope=light[2+k], center=k?page->z:page->x;
        const float lo=bounds[k*2]+slope*bounds[slope<0?4:1];
        const float hi=bounds[3+k*2]+slope*bounds[slope<0?1:4];
        if (hi<center-half || lo>center+half) return false;
    }
    return true;
}
#endif
