#ifndef UIKIT_MATERIAL_METAL_H
#define UIKIT_MATERIAL_METAL_H

/* CPU port of the mathematical Liquid Metal fill in anomalyco/rune
 * commit 3e9501e8a2153635e32535eeb63f75ba7a620b14:
 * crates/rune-fx/src/shaders/{common,fill}.wgsl and src/fill/styles.rs.
 * Copyright (c) 2026 Anomaly. MIT, see mocida/licenses/Rune-MIT.txt.
 * Mocida uses authored point coordinates and cached tiles, not Rune assets.
 */
#include <math.h>
#include <stdint.h>

typedef struct {
    int x, y;
    uint32_t seed;
    float gx, gy;
    int valid;
} UIMetalGradient;
typedef struct { UIMetalGradient cells[256]; } UIMetalNoiseCache;
typedef enum { UI_METAL_CHROME, UI_METAL_GOLD, UI_METAL_GUNMETAL, UI_METAL_ROSE } UIMetalPreset;
typedef struct { uint32_t tint, light; float contrast, iridescence; } UIMetalOptics;
static inline UIMetalOptics UIMetal_Preset(UIMetalPreset preset) {
    switch (preset) {
        case UI_METAL_GOLD:     return (UIMetalOptics){0xf3c56bu,0xfff4dcu,1.f,0.f};
        case UI_METAL_GUNMETAL: return (UIMetalOptics){0x8d949eu,0xe8f0ffu,1.35f,.12f};
        case UI_METAL_ROSE:     return (UIMetalOptics){0xf2b7a2u,0xfff0eau,1.f,.05f};
        case UI_METAL_CHROME:
        default:                return (UIMetalOptics){0xe9ecf0u,0xffffffu,1.f,.08f};
    }
}
typedef struct {
    float x, y, width, height, radius, time, border;
    float tint[3], light[3], contrast, iridescence;
    uint32_t seed;
} UIMetalState;

static inline float UIMetalClamp(float x, float lo, float hi) {
    return x < lo ? lo : x > hi ? hi : x;
}
static inline float UIMetalMix(float a, float b, float t) {
    return a + (b-a)*t;
}
static inline float UIMetalSmooth(float a, float b, float x) {
    float t = UIMetalClamp((x-a)/(b-a), 0.f, 1.f);
    return t*t*(3.f-2.f*t);
}
static inline uint32_t UIMetalHash(uint32_t v) {
    uint32_t s = v*747796405u+2891336453u;
    uint32_t w = ((s >> ((s >> 28u)+4u)) ^ s)*277803737u;
    return (w >> 22u) ^ w;
}
static inline float UIMetalDot(UIMetalNoiseCache* cache, int x, int y, uint32_t seed, float fx, float fy) {
    /* Neighboring samples use the same lattice cells across all four
     * noise bands. Compute the procedural hash only on a cache miss. */
    const uint32_t bucket = ((uint32_t)x + 13u*(uint32_t)y + 37u*seed) & 255u;
    UIMetalGradient* g = &cache->cells[bucket];
    if (!g->valid || g->x != x || g->y != y || g->seed != seed) {
        const uint32_t hash = UIMetalHash((uint32_t)x ^ UIMetalHash((uint32_t)y ^ UIMetalHash(seed)));
        const float a = (float)(hash >> 8u) * (6.2831853f / 16777216.f);
        *g = (UIMetalGradient){x,y,seed,cosf(a),sinf(a),1};
    }
    return g->gx*fx+g->gy*fy;
}
static inline float UIMetalNoise(UIMetalNoiseCache* cache,float x,float y,uint32_t seed) {
    const int ix=(int)floorf(x), iy=(int)floorf(y);
    const float u=x-(float)ix,v=y-(float)iy;
    const float p=u*u*u*(u*(u*6.f-15.f)+10.f),q=v*v*v*(v*(v*6.f-15.f)+10.f);
    const float a=UIMetalDot(cache,ix,iy,seed,u,v);
    const float b=UIMetalDot(cache,ix+1,iy,seed,u-1.f,v);
    const float c=UIMetalDot(cache,ix,iy+1,seed,u,v-1.f);
    const float d=UIMetalDot(cache,ix+1,iy+1,seed,u-1.f,v-1.f);
    return 1.41421f*UIMetalMix(UIMetalMix(a,b,p),UIMetalMix(c,d,p),q);
}
static inline float UIMetalFlow(UIMetalNoiseCache* cache,float x,float y,float t,uint32_t seed) {
    return UIMetalNoise(cache,x,y+t*.11f,seed+3u)+
        .5f*UIMetalNoise(cache,(.8f*x-.6f*y)*2.03f-t*.07f,(.6f*x+.8f*y)*2.03f,seed+17u);
}
static inline float UIMetalSD(float x,float y,float halfw,float halfh,float radius) {
    const float a=fabsf(x)-halfw+radius,b=fabsf(y)-halfh+radius;
    const float u=fmaxf(a,0.f),v=fmaxf(b,0.f);
    return sqrtf(u*u+v*v)+fminf(fmaxf(a,b),0.f)-radius;
}
static inline float UIMetalGauss(float x,float w) {
    return expf(-(x*x)/(w*w));
}
static inline float UIMetalLinear(unsigned byte) {
    const float x=(float)byte/255.f;
    return x<=.04045f?x/12.92f:powf((x+.055f)/1.055f,2.4f);
}
static inline unsigned UIMetalSRGB(float x) {
    x=UIMetalClamp(x,0.f,1.f);
    return (unsigned)(255.f*(x<=.0031308f?x*12.92f:1.055f*powf(x,1.f/2.4f)-.055f)+.5f);
}
static inline UIMetalState UIMetal_Make(float x,float y,float w,float h,float radius,
                                       uint32_t rgb,float time,float border,UIMetalPreset preset) {
    const UIMetalOptics optics=UIMetal_Preset(preset);
    const uint32_t light=optics.light;
    UIMetalState c={x,y,w,h,radius,time,border,
        {UIMetalLinear(rgb>>16),UIMetalLinear((rgb>>8)&255u),UIMetalLinear(rgb&255u)},
        {UIMetalLinear(light>>16),UIMetalLinear((light>>8)&255u),UIMetalLinear(light&255u)},
        optics.contrast,optics.iridescence,1u};
    return c;
}
/* The host clips shape coverage independently. Alpha is not in this color. */
static inline uint32_t UIMetal_Sample(const UIMetalState* c,UIMetalNoiseCache* cache,float x,float y) {
    const float hw=c->width*.5f,hh=c->height*.5f;
    const float qx=x-hw,qy=y-hh;
    const float rr=UIMetalClamp(c->radius,0.f,fminf(hw,hh));
    const float depth=-UIMetalSD(qx,qy,hw,hh,rr);
    const float band=c->border;
    const float bevel=band>0.f ? UIMetalClamp((depth-band*.5f)/fmaxf(band*.5f,.001f),-.97f,.97f)
                               : UIMetalClamp(1.f-depth/14.f,0.f,.92f);
    const float rim=fabsf(bevel);
    float tx=qx/fmaxf(hw,1.f)*.55f*.55f*(band>0.f?.25f:.8f);
    float ty=qy/fmaxf(hh,1.f)*.55f*(band>0.f?.25f:.8f);
    if(rim>0.f) {
        const float dx=UIMetalSD(qx+.35f,qy,hw,hh,rr)-UIMetalSD(qx-.35f,qy,hw,hh,rr);
        const float dy=UIMetalSD(qx,qy+.35f,hw,hh,rr)-UIMetalSD(qx,qy-.35f,hw,hh,rr);
        const float g=(band>0.f?-bevel:bevel)/(sqrtf(1.f-bevel*bevel)*fmaxf(sqrtf(dx*dx+dy*dy),.00001f));
        tx+=dx*g;
        ty+=dy*g;
    }
    const float t=c->time*.35f;
    const float u=(c->x+x)*.01f,v=(c->y+y)*.01f;
    const float wx=UIMetalNoise(cache,u*.6f+t*.05f,v*.6f+1.7f,c->seed+7u)*.9f;
    const float wy=UIMetalNoise(cache,u*.6f+4.3f,v*.6f-t*.06f,c->seed+11u)*.9f;
    const float h=UIMetalFlow(cache,u+wx,v+wy,t,c->seed);
    const float dx=(UIMetalFlow(cache,u+wx+.04f,v+wy,t,c->seed)-h)*25.f;
    const float dy=(UIMetalFlow(cache,u+wx,v+wy+.04f,t,c->seed)-h)*25.f;
    const float k=.6f*.42f*(1.f-.6f*rim*rim);
    tx-=dx*k; ty-=dy*k;
    const float z2=1.f/(tx*tx+ty*ty+1.f), nz=sqrtf(z2);
    const float rx=2.f*z2*(.9928086359f*tx+.1197122073f*ty);
    const float ry=2.f*z2*(-.1197122073f*tx+.9928086359f*ty);
    const float rz=2.f*z2-1.f;
    const float up=-ry,e=up+.1f,skyHeight=fmaxf(e,0.f);
    const float floorRamp=UIMetalSmooth(.05f,1.f,-e);
    const float pool=.16f*UIMetalGauss(rx+.25f,.35f)*UIMetalSmooth(.25f,.9f,-e);
    const float ground=(.014f+.3f*floorRamp*floorRamp+pool+.05f*UIMetalGauss(e+.06f,.04f))/(c->contrast*c->contrast);
    const float horizon=UIMetalSmooth(-.014f,.014f,e);
    // Below the transition the sky contribution is exactly zero.
    float above=0.f;
    if (horizon>0.f) {
        const float sky=.2f+.6f*expf(-3.2f*skyHeight)+.45f*expf(-24.f*skyHeight);
        const float key=2.4f*UIMetalSmooth(.8f,.95f,(-.3f*rx-.82f*ry+.5f*rz)*.993857f);
        const float strip=UIMetalGauss(rx-.6f,.075f)*UIMetalSmooth(-.05f,.2f,e)*(1.f-UIMetalSmooth(.55f,.9f,up))*1.7f;
        const float fill=UIMetalGauss(rx+.72f,.045f)*UIMetalSmooth(0.f,.25f,e)*(1.f-UIMetalSmooth(.4f,.8f,up))*.55f;
        const float lights=(key+strip+fill)*c->contrast;
        above=sky*UIMetalMix(1.f,.82f,UIMetalClamp(c->contrast-1.f,0.f,1.f))+lights;
    }
    const float cz=1.f-nz,cz2=cz*cz,fresnel=cz2*cz2*cz;
    const float phase=1.6f*cz+.35f*h;
    const float filmStrength=c->iridescence==0.f?0.f:c->iridescence*UIMetalClamp(
        UIMetalSmooth(.04f,.45f,cz)+sqrtf(dx*dx+dy*dy)*k*.8f,0.f,1.f);
    const float skyTint[]={.97f,.99f,1.03f},floorTint[]={1.04f,1.f,.95f};
    const float filmShift[]={0.f,.33f,.67f};
    uint32_t rgb=0;
    for(unsigned channel=0; channel<3; ++channel) {
        const float env=UIMetalMix(ground*floorTint[channel],above*skyTint[channel],horizon)*c->light[channel];
        const float film=filmStrength==0.f?0.f:.5f+.5f*cosf(6.2831853f*(phase+filmShift[channel]));
        float response=UIMetalMix(c->tint[channel],1.f,fresnel)*UIMetalMix(1.f,.55f+.9f*film,filmStrength)*env;
        if(response>.78f) response=.78f+.22f*(1.f-expf(-(response-.78f)/.22f));
        rgb=(rgb<<8)|UIMetalSRGB(response);
    }
    return rgb;
}
#endif
