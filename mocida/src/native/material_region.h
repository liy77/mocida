#ifndef MOCIDA_NATIVE_MATERIAL_REGION_H
#define MOCIDA_NATIVE_MATERIAL_REGION_H

#include "platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A logical-color source. Receives top-left client logical coordinates;
 * generation changes if the caller changes the backdrop contents. */
typedef uint32_t (*MocidaRegionSource)(void *, float, float);

enum { MOCIDA_REGION_MAX_SHAPES = 32 };
typedef struct {
    float x, y, width, height, radius;
    float border;
    uint32_t fill, stop, stroke;
    int mode;
} MocidaRegionShape;
/* Premultiplied native-endian ARGB. Caller owns the returned allocation. */
uint32_t *mocida_native_shape_pixels(const UINativeControl *control, float scale, int *w, int *h);
typedef struct {
    const UINativeView *view;
    float width, height;
    int shapeCount;
    MocidaRegionShape shapes[MOCIDA_REGION_MAX_SHAPES];
} MocidaRegionWindowSource;

typedef struct {
    uint32_t *pixels; /* native-endian premultiplied ARGB8888 */
    int width, height;
    float x, y, logicalWidth, logicalHeight, density;
    uint64_t sourceGeneration, revision;
    uint32_t tint;
    int material, radius, blur, opacity, refraction, alloy;
    int lightU, lightV, lightStrength, reduced;
} MocidaRegionCache;

int mocida_native_valid_region(const UINativeControl *control);
/* Reject out-of-order overlap or unbounded backdrop geometry before mounting.
 * Only authored native Rectangles are sampled. */
int mocida_native_valid_region_underlay(const UINativeView *view, int regionIndex);
uint64_t mocida_native_region_window_source(MocidaRegionWindowSource *source,
    const UINativeView *view, int regionIndex, float width, float height);
uint32_t mocida_native_region_window(void *source, float x, float y);
/* Quantized, input-driven pointer pose. False means no paint is necessary. */
int mocida_native_region_light(UIMaterialPointer *pointer, float u, float v, float strength);
/* Rounded hit region in local points. */
int mocida_native_region_hit(const UINativeControl *control, float x, float y);
/* Static controls retain device pixel dimensions, independent of animated tiles. */
int mocida_native_control_glass(MocidaRegionCache *cache, const UINativeControl *control,
    int width, int height, float scale, int focused, MocidaRegionWindowSource *source,
    uint64_t generation);
/* Bounded to 98,304 pixels/region. The source remains caller-owned. */
/* Reference samples before display filtering. */
int mocida_native_region_raw_tile(MocidaRegionCache *cache, const UINativeControl *c,
    const UINativeView *view, float x, float y, float width, float height, float scale,
    int reduced, UIMaterialPointer light, MocidaRegionSource source, void *sourceData,
    uint64_t sourceGeneration);
int mocida_native_region_tile(MocidaRegionCache *cache, const UINativeControl *control,
    const UINativeView *view, float x, float y, float width, float height, float scale,
    int reduced, UIMaterialPointer pointer, MocidaRegionSource source, void *sourceData,
    uint64_t sourceGeneration);
void mocida_native_region_drop(MocidaRegionCache *cache);

#ifdef __cplusplus
}
#endif
#endif
