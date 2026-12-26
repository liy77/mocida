#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#include "material_region.h"
#include <string.h>
#include <uikit/material_glass.h>
#include <uikit/material_metal.h>

enum { MAX_REGION_SIDE = 384, MAX_REGION_PIXELS = 98304 };

/* The NativeControl ABI is also used by the shared SDL library. The
 * material kind interprets existing, otherwise unused fields:
 * value = recipe; minimum/maximum = radius/blur in sixteenths of a DIP;
 * fontSize/italic = opacity/refraction bytes; bold = pointer light;
 * imageFit = alloy; textColor = tint. Leave geometry and text intact. */
int UINative_InitMaterialRegion(UINativeControl *c, const UINativeRegionStyle *s) {
    if (!c || !s ||
        s->material < UI_NATIVE_MATERIAL_GLASS || s->material > UI_NATIVE_MATERIAL_VIBRANCY ||
        (s->tint && s->tint >> 24 != 255) ||
        !(s->radius >= 0 && s->radius <= 512) ||
        !(s->blur >= 0 && s->blur <= 32) ||
        !(s->opacity >= 0 && s->opacity <= 1) ||
        !(s->refraction >= 0 && s->refraction <= 1) ||
        s->alloy < UI_NATIVE_ALLOY_CHROME || s->alloy > UI_NATIVE_ALLOY_ROSE ||
        (s->material != UI_NATIVE_MATERIAL_METAL && s->alloy) ||
        (s->material != UI_NATIVE_MATERIAL_GLASS && (s->blur != 0 || s->refraction != 0)) ||
        (s->pointerLight != 0 && s->pointerLight != 1))
        return 0;
    c->kind = UI_NATIVE_MATERIAL_REGION;
    c->value = s->material;
    c->minimum = (int)(s->radius * 16.f + 0.5f);
    c->maximum = (int)(s->blur * 16.f + 0.5f);
    c->fontSize = (int)(s->opacity * 255.f + 0.5f);
    c->italic = (int)(s->refraction * 255.f + 0.5f);
    c->bold = s->pointerLight;
    c->imageFit = s->alloy;
    c->textColor = s->tint;
    c->fontFamily = NULL;
    c->assetPath = NULL;
    return 1;
}

int mocida_native_valid_region(const UINativeControl *c) {
    return c->kind == UI_NATIVE_MATERIAL_REGION &&
        c->value >= UI_NATIVE_MATERIAL_GLASS && c->value <= UI_NATIVE_MATERIAL_VIBRANCY &&
        c->minimum >= 0 && c->minimum <= 8192 && c->maximum >= 0 && c->maximum <= 512 &&
        c->fontSize >= 0 && c->fontSize <= 255 && c->italic >= 0 && c->italic <= 255 &&
        (c->bold == 0 || c->bold == 1) && c->imageFit >= 0 && c->imageFit <= UI_NATIVE_ALLOY_ROSE &&
        (c->value == UI_NATIVE_MATERIAL_METAL || c->imageFit == 0) &&
        (c->value == UI_NATIVE_MATERIAL_GLASS || (!c->maximum && !c->italic)) &&
        (!c->textColor || c->textColor >> 24 == 255) && !c->fontFamily && !c->assetPath;
}

static int intersects(const UINativeControl *first, const UINativeControl *second, float pad) {
    const float ax = (float)first->x, ay = (float)first->y;
    const float bx = (float)second->x, by = (float)second->y;
    return ax + first->width + pad > bx && ax - pad < bx + second->width &&
           ay + first->height + pad > by && ay - pad < by + second->height;
}

static float region_padding(const UINativeControl *region) {
    if (region->value == UI_NATIVE_MATERIAL_GLASS) return region->maximum / 16.f + 1.f;
    if (region->value == UI_NATIVE_MATERIAL_VIBRANCY) return 5.f;
    return 0.f;
}

int mocida_native_valid_region_underlay(const UINativeView *view, int index) {
    const UINativeControl *region = &view->controls[index];
    const float pad = region_padding(region);
    int count = 0;
    for (int i = 0; i < view->count; ++i) {
        const UINativeControl *shape = &view->controls[i];
        if (shape->kind != UI_NATIVE_RECTANGLE) continue;
        if (i > index && intersects(region, shape, 0.f)) return 0;
        if (i < index && intersects(region, shape, pad) && ++count > MOCIDA_REGION_MAX_SHAPES) return 0;
    }
    return 1;
}

static uint64_t region_hash(uint64_t key, uint32_t word) {
    return (key ^ word) * UINT64_C(1099511628211);
}

static MocidaRegionShape shape_style(const UINativeControl *c) {
    return (MocidaRegionShape){
        (float)c->x, (float)c->y, (float)c->width, (float)c->height,
        fminf((float)c->minimum, fminf(c->width, c->height) * 0.5f),
        c->maximum / 16.f, c->textColor, (uint32_t)c->value, (uint32_t)c->bold, c->imageFit};
}

uint64_t mocida_native_region_window_source(MocidaRegionWindowSource *source,
        const UINativeView *view, int index, float width, float height) {
    source->view = view;
    source->width = width;
    source->height = height;
    source->shapeCount = 0;
    uint64_t key = UINT64_C(14695981039346656037);
    key = region_hash(key, (uint32_t)(width * 4.f));
    key = region_hash(key, (uint32_t)(height * 4.f));
    key = region_hash(key, (uint32_t)view->material);
    key = region_hash(key, (uint32_t)view->flags);
    const UINativeControl *region = &view->controls[index];
    const int material = region->kind == UI_NATIVE_MATERIAL_REGION;
    if (material && region->value == UI_NATIVE_MATERIAL_METAL) return key;
    /* An editor's value is a password flag and a popup's is visibility. */
    const float pad = material ? region_padding(region) : 13.f;
    for (int i = 0; i < index && source->shapeCount < MOCIDA_REGION_MAX_SHAPES; ++i) {
        const UINativeControl *c = &view->controls[i];
        if (c->kind != UI_NATIVE_RECTANGLE || !intersects(region, c, pad)) continue;
        source->shapes[source->shapeCount++] = shape_style(c);
        key = region_hash(key, (uint32_t)c->value);
        key = region_hash(key, (uint32_t)c->bold);
        key = region_hash(key, (uint32_t)c->imageFit);
        key = region_hash(key, (uint32_t)c->maximum);
        key = region_hash(key, (uint32_t)c->x);
        key = region_hash(key, (uint32_t)c->y);
        key = region_hash(key, (uint32_t)c->width);
        key = region_hash(key, (uint32_t)c->height);
        key = region_hash(key, (uint32_t)c->minimum);
        key = region_hash(key, c->textColor);
    }
    return key;
}

static int unit_byte(float x) {
    return (int)(UIMaterial_Unit(x) * 255.f + 0.5f);
}

int mocida_native_region_light(UIMaterialPointer *p, float u, float v, float strength) {
    UIMaterialPointer next = {0};
    next.strength = unit_byte(strength) / 255.f;
    if (next.strength > 0.f) {
        /* Normalize before comparing, including when pointer events are HiDPI. */
        next.u = floorf(UIMaterial_Unit(u) * 32.f + 0.5f) / 32.f;
        next.v = floorf(UIMaterial_Unit(v) * 32.f + 0.5f) / 32.f;
    }
    if (p->u == next.u && p->v == next.v && p->strength == next.strength) return 0;
    *p = next;
    return 1;
}

/* Nearest rounded shape normal. It matches the direction and edge band
 * from the SDL mesh: displace inward at the rim, leave clear center intact. */
static float rounded_depth(float x, float y, float width, float height, float rad,
                           float *nx, float *ny) {
    const float dx = x - width * 0.5f, dy = y - height * 0.5f;
    const float qx = fabsf(dx) - (width * 0.5f - rad);
    const float qy = fabsf(dy) - (height * 0.5f - rad);
    *nx = *ny = 0.f;
    if (qx > 0.f && qy > 0.f) {
        const float d = sqrtf(qx * qx + qy * qy);
        *nx = copysignf(qx / d, dx);
        *ny = copysignf(qy / d, dy);
        return rad - d;
    }
    if (qx > qy) {
        *nx = copysignf(1.f, dx);
        return rad - qx;
    }
    *ny = copysignf(1.f, dy);
    return rad - qy;
}

/* Use the very same sample for desktop drawing and Glass refraction.
 * Return straight ARGB, applying edge coverage once at the output. */
static uint32_t sample_shape(const MocidaRegionShape *s, float x, float y, float density) {
    float nx, ny;
    const float d = rounded_depth(x, y, s->width, s->height, s->radius, &nx, &ny);
    const float coverage = UIMaterial_Unit(d * density + .5f);
    if (coverage == 0) return 0;
    float u = x / s->width, v = y / s->height, t = 0.f;
    switch (s->mode) {
    case UI_NATIVE_FILL_VERTICAL: t = v; break;
    case UI_NATIVE_FILL_HORIZONTAL: t = u; break;
    case UI_NATIVE_FILL_DIAGONAL: t = (u + v) * .5f; break;
    case UI_NATIVE_FILL_DIAGONAL_ALT: t = (1.f - u + v) * .5f; break;
    case UI_NATIVE_FILL_RADIAL: t = fminf(1.f, 2.f * hypotf(u - .5f, v - .5f)); break;
    case UI_NATIVE_FILL_CONIC: t = .5f + atan2f(v - .5f, u - .5f) / 6.28318530718f; break;
    }
    t = UIMaterial_Unit(t);
    float a = ((1.f - t) * (s->fill >> 24) + t * (s->stop >> 24)) / 255.f;
    uint32_t rgb = UIMaterial_MixRGB(s->fill, s->stop, t) & 0xffffffu;
    if (s->border > 0.f) {
        float b = UIMaterial_Unit((s->border - d) * density + .5f) * (s->stroke >> 24) / 255.f;
        a = b + a * (1.f - b);
        if (a > 0.f) rgb = UIMaterial_MixRGB(rgb, s->stroke & 0xffffffu, b / a);
    }
    return (uint32_t)unit_byte(coverage * a) << 24 | rgb;
}

uint32_t mocida_native_region_window(void *source, float x, float y) {
    const MocidaRegionWindowSource *w = (const MocidaRegionWindowSource *)source;
    uint32_t rgb = mocida_native_sample(w->view, UIMaterial_Unit(x / w->width),
        UIMaterial_Unit(y / w->height), 0);
    for (int i = 0; i < w->shapeCount; ++i) {
        const MocidaRegionShape *shape = &w->shapes[i];
        const float px = x - shape->x, py = y - shape->y;
        if (px < -0.5f || px > shape->width + 0.5f || py < -0.5f || py > shape->height + 0.5f)
            continue;
        const uint32_t sample = sample_shape(shape, px, py, 1.f);
        rgb = UIMaterial_MixRGB(rgb, sample & 0xffffffu, (sample >> 24) / 255.f);
    }
    return rgb;
}

int mocida_native_region_hit(const UINativeControl *c, float x, float y) {
    float nx, ny;
    const float radius = fminf(c->minimum / 16.f, fminf(c->width, c->height) * 0.5f);
    return rounded_depth(x, y, (float)c->width, (float)c->height, radius, &nx, &ny) >= 0;
}

static uint32_t premultiply(uint32_t rgb, int alpha) {
    const uint32_t a = (uint32_t)alpha;
    const uint32_t r = (((rgb >> 16) & 255u) * a + 127u) / 255u;
    const uint32_t g = (((rgb >> 8) & 255u) * a + 127u) / 255u;
    const uint32_t b = ((rgb & 255u) * a + 127u) / 255u;
    return a << 24 | r << 16 | g << 8 | b;
}

uint32_t *mocida_native_shape_pixels(const UINativeControl *c, float scale, int *w, int *h) {
    if (!c || !w || !h || c->width < 1 || c->height < 1 || !(scale > 0)) return NULL;
    const MocidaRegionShape s = shape_style(c);
    /* Bound temporary memory to 16 MiB, even for extreme window sizes. */
    scale = fminf(scale, fminf(8192.f / s.width, 8192.f / s.height));
    scale = fminf(scale, sqrtf(4194304.f / (s.width * s.height)));
    *w = (int)fmaxf(1.f, floorf(s.width * scale));
    *h = (int)fmaxf(1.f, floorf(s.height * scale));
    uint32_t *pixels = malloc((size_t)*w * *h * sizeof(*pixels));
    if (!pixels) return NULL;
    for (int y = 0; y < *h; ++y) {
        for (int x = 0; x < *w; ++x) {
            uint32_t argb = sample_shape(&s, (x + .5f) * s.width / *w,
                                         (y + .5f) * s.height / *h, scale);
            pixels[y * *w + x] = premultiply(argb, argb >> 24);
        }
    }
    return pixels;
}

static uint32_t soften(MocidaRegionSource source, void *data, float x, float y, float blur) {
    if (blur <= 0.f) return source(data, x, y);
    /* Separable 1/2/1 binomial weights evaluated together for a single
     * material-sized tile. The authored source is never a screen grab. */
    unsigned r = 0, g = 0, b = 0;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            const unsigned weight = (i ? 1u : 2u) * (j ? 1u : 2u);
            const uint32_t rgb = source(data, x + i * blur, y + j * blur);
            r += weight * ((rgb >> 16) & 255u);
            g += weight * ((rgb >> 8) & 255u);
            b += weight * (rgb & 255u);
        }
    }
    return ((r + 8u) / 16u) << 16 | ((g + 8u) / 16u) << 8 | ((b + 8u) / 16u);
}

/* Integrate the outer curve and its inner highlight separately. Straight
 * edges have exact area coverage. Only curved edge pixels need extra taps. */
static float pane_coverage(float x, float y, float w, float h, float radius,
                           float depth, float inset, float scale) {
    float d = (depth - inset) * scale;
    if (fabsf(d) >= .72f || fminf(x, w - x) >= radius || fminf(y, h - y) >= radius)
        return UIMaterial_Unit(d + .5f);
    int count = 0;
    for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) {
        float nx, ny;
        count += rounded_depth(x + (i - 1.5f) / (4.f * scale),
                               y + (j - 1.5f) / (4.f * scale),
                               w, h, radius, &nx, &ny) >= inset;
    }
    return count / 16.f;
}

int mocida_native_control_glass(MocidaRegionCache *cache, const UINativeControl *c,
    int width, int height, float scale, int focused, MocidaRegionWindowSource *source,
    uint64_t generation) {
    if (!cache || !c || !source || !source->view || !(scale > 0.f) ||
        width < 2 || height < 2 || (int64_t)width * height > 2097152) return 0;
    const int field = c->kind == UI_NATIVE_INPUT || c->kind == UI_NATIVE_TEXTAREA;
    const int dark = !!(source->view->flags & UI_NATIVE_DARK);
    const uint32_t tint = c->kind == UI_NATIVE_POPUP ? c->textColor & 0xffffffu :
        field ? (dark ? 0x243852u : 0xf6faffu) : (dark ? 0x24354eu : 0xe1edfcu);
    if (cache->pixels && cache->width == width && cache->height == height &&
        cache->x == c->x && cache->y == c->y && cache->density == scale &&
        cache->sourceGeneration == generation && cache->material == c->kind &&
        cache->tint == tint && cache->lightStrength == focused) return 1;
    uint32_t *pixels = realloc(cache->pixels, (size_t)width * height * sizeof(*pixels));
    if (!pixels) return 0;
    const float w = width / scale, h = height / scale;
    const float radius = fminf(.5f * fminf(w, h), field ? UI_APPEARANCE_CONTROL_RADIUS :
                                                       UI_APPEARANCE_PANEL_RADIUS);
    const float stroke = focused ? UI_APPEARANCE_FOCUS_WIDTH : 1.f;
    const int flat = !source->shapeCount && !source->view->material;
    const uint32_t paper = UIAppearance_GetPalette(dark).paper;
    for (int j = 0; j < height; ++j) for (int i = 0; i < width; ++i) {
        const float x = (i + .5f) / scale, y = (j + .5f) / scale;
        float nx, ny;
        const float d = rounded_depth(x, y, w, h, radius, &nx, &ny);
        const float a = pane_coverage(x, y, w, h, radius, d, 0, scale);
        uint32_t *dst = pixels + j * width + i;
        if (a == 0.f) { *dst = 0; continue; }
        const float core = pane_coverage(x, y, w, h, radius, d, stroke, scale);
        const float edge = UIMaterial_Unit(1.f - d / 8.f);
        const float bend = edge * edge * 3.f;
        const uint32_t behind = flat ? paper : soften(mocida_native_region_window, source,
            c->x + x - nx * bend, c->y + y - ny * bend, field ? 5.f : 10.f);
        uint32_t body = UIMaterial_MixRGB(behind, tint, field ? .68f : .84f);
        const float gleam = UIMaterial_Unit(1.f - (x + y) / (.34f * w + .4f * h));
        const float light = UIMaterial_Unit(.5f - .38f * ny - .22f * nx);
        body = UIMaterial_MixRGB(body, 0xd3e8ffu, .09f * gleam * gleam + .10f * edge * edge * light);
        body = UIMaterial_MixRGB(body, 0x102344u, .09f * edge * (1.f - light));
        uint32_t rim = focused ? 0x519effu : UIMaterial_MixRGB(body,
            dark ? 0xc1dcffu : 0x6987b3u, .22f + .27f * (dark ? light : 1.f - light));
        *dst = premultiply(UIMaterial_MixRGB(rim, body, core / a), unit_byte(a));
    }
    *cache = (MocidaRegionCache){.pixels = pixels, .width = width, .height = height,
        .x = (float)c->x, .y = (float)c->y, .logicalWidth = w, .logicalHeight = h,
        .density = scale, .sourceGeneration = generation, .revision = cache->revision + 1,
        .tint = tint, .material = c->kind, .lightStrength = focused};
    return 1;
}

/* Keep SDL's full-resolution normal field. Independent scanline batches
 * share only the immutable pose and disjoint rows of the destination. */
typedef struct {
    const UIMetalState *state;
    uint32_t *pixels;
    int width, height;
    float scale, opacity;
#ifdef _WIN32
    volatile LONG next;
#else
    int next;
    pthread_mutex_t lock;
#endif
} MetalRows;

static void metal_rows(MetalRows *job) {
    const UIMetalState *s = job->state;
    UIMetalNoiseCache noise = {0};
    for (;;) {
#ifdef _WIN32
        const int begin = InterlockedExchangeAdd(&job->next, 6);
#else
        pthread_mutex_lock(&job->lock);
        const int begin = job->next;
        job->next = begin + 6;
        pthread_mutex_unlock(&job->lock);
#endif
        if (begin >= job->height) break;
        const int end = begin+6 < job->height ? begin+6 : job->height;
        for (int j = begin; j < end; ++j) {
            float y = (j+.5f)*(s->height/job->height);
            for (int i = 0; i < job->width; ++i) {
                float x = (i+.5f)*(s->width/job->width);
                float depth = -UIMetalSD(x-s->width*.5f,y-s->height*.5f,s->width*.5f,s->height*.5f,s->radius);
                float a = UIMaterial_Unit(depth * job->scale + .5f) * job->opacity;
                job->pixels[j*job->width+i] = a > 0.f ?
                    premultiply(UIMetal_Sample(s, &noise, x, y), unit_byte(a)) : 0;
            }
        }
    }
}
#ifdef _WIN32
static void CALLBACK metal_worker(PTP_CALLBACK_INSTANCE instance, void *arg, PTP_WORK work) {
    (void)instance; (void)work;
    metal_rows((MetalRows*)arg);
}
#else
static void *metal_worker_posix(void *arg) {
    metal_rows((MetalRows*)arg);
    return NULL;
}
#endif

int mocida_native_region_raw_tile(MocidaRegionCache *cache, const UINativeControl *c,
    const UINativeView *view, float x, float y, float width, float height, float scale,
    int reduced, UIMaterialPointer light, MocidaRegionSource source, void *sourceData,
    uint64_t sourceGeneration) {
    if (!cache || !c || !view || !source ||
        !(width > 0.f && width <= 32767.f && height > 0.f && height <= 32767.f) ||
        !isfinite(x) || !isfinite(y)) return 0;
    reduced = !!reduced;
    const UIAppearancePalette palette = UIAppearance_GetPalette((view->flags & UI_NATIVE_DARK) != 0);
    const UIMetalPreset alloy = (UIMetalPreset)c->imageFit;
    const uint32_t tint = reduced ? palette.paper : c->textColor ? c->textColor & 0xffffffu :
        c->value == UI_NATIVE_MATERIAL_METAL ? UIMetal_Preset(alloy).tint : palette.materialTint;
    if (reduced || !c->bold) light = (UIMaterialPointer){0};
    const float interaction = ((light.u - .5f)*2.8f + (light.v - .5f)*1.7f)*light.strength;
    const int step = (int)roundf(interaction*48.f);
    const int isMetal = c->value == UI_NATIVE_MATERIAL_METAL;
    const int lu = isMetal ? step : unit_byte(light.u);
    const int lv = isMetal ? 0 : unit_byte(light.v), ls = isMetal ? 0 : unit_byte(light.strength);
    scale = fminf(fmaxf(scale, .25f), 2.f);
    scale = fminf(scale, fminf(MAX_REGION_SIDE / width, MAX_REGION_SIDE / height));
    scale = fminf(scale, sqrtf(MAX_REGION_PIXELS / (width * height)));
    const int tw = (int)fmaxf(1.f, floorf(width * scale));
    const int th = (int)fmaxf(1.f, floorf(height * scale));
    if (cache->pixels && cache->x == x && cache->y == y && cache->width == tw && cache->height == th &&
        cache->logicalWidth == width && cache->logicalHeight == height && cache->density == scale &&
        cache->sourceGeneration == sourceGeneration && cache->tint == tint && cache->material == c->value &&
        cache->radius == c->minimum && cache->blur == c->maximum && cache->opacity == c->fontSize &&
        cache->refraction == c->italic && cache->alloy == c->imageFit && cache->reduced == reduced &&
        cache->lightU == lu && cache->lightV == lv && cache->lightStrength == ls)
        return 1;

    uint32_t *pixels = cache->pixels;
    if (!pixels || (size_t)tw * th != (size_t)cache->width * cache->height) {
        pixels = (uint32_t *)realloc(cache->pixels, (size_t)tw * th * sizeof(*pixels));
        if (!pixels) return 0;
    }
    const float radius = fminf(c->minimum / 16.f, fminf(width, height) * 0.5f);
    const float blur = c->maximum / 16.f;
    const float opacity = c->fontSize / 255.f;
    const float refraction = c->italic / 255.f;
    const float band = UIMaterial_GlassEdgeBand(width, height);
    if (!reduced && isMetal) {
        UIMetalState metal = UIMetal_Make(roundf(x * 4.f) * .25f, roundf(y * 4.f) * .25f,
            width, height, radius, tint, 1.2f + step / 48.f, 0.f, alloy);
        MetalRows job = {0};
        job.state = &metal;
        job.pixels = pixels;
        job.width = tw;
        job.height = th;
        job.scale = scale;
        job.opacity = opacity;
#ifdef _WIN32
        PTP_WORK work = tw*th >= 8192 ? CreateThreadpoolWork(metal_worker, &job, NULL) : NULL;
        if (work) {
            DWORD workers = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
            for (DWORD i=1; i<workers && i<12; ++i) SubmitThreadpoolWork(work);
        }
        metal_rows(&job);
        if (work) {
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
        }
#else
        /* Same scanline batches as Windows, so the sampled metal matches. */
        pthread_mutex_init(&job.lock, NULL);
        pthread_t workers[12];
        int started = 0;
        if (tw * th >= 8192) {
            long cpus = sysconf(_SC_NPROCESSORS_ONLN);
            if (cpus < 1) cpus = 1;
            if (cpus > 12) cpus = 12;
            for (long i = 1; i < cpus; ++i) {
                if (pthread_create(&workers[started], NULL, metal_worker_posix, &job) == 0) started++;
            }
        }
        metal_rows(&job);
        for (int i = 0; i < started; ++i) pthread_join(workers[i], NULL);
        pthread_mutex_destroy(&job.lock);
#endif
    } else
    for (int j = 0; j < th; ++j) {
        const float v = (j + 0.5f) / th, py = v * height;
        for (int i = 0; i < tw; ++i) {
            const float u = (i + 0.5f) / tw, px = u * width;
            float nx, ny;
            const float depth = rounded_depth(px, py, width, height, radius, &nx, &ny);
            const float cover = UIMaterial_Unit(depth * scale + .5f);
            uint32_t *dst = &pixels[j * tw + i];
            *dst = 0;
            if (cover == 0.f) continue;
            uint32_t rgb = tint;
            float alpha = cover;
            if (!reduced && c->value == UI_NATIVE_MATERIAL_GLASS) {
                /* A rounded meniscus bends the background most just inside
                 * the rim. The central plateau remains optically flat. */
                const float edge = UIMaterial_Unit(1.f-depth/fmaxf(.01f,band));
                const float slope = edge*edge*(3.f-2.f*edge);
                const float shift = band*refraction*slope*(1.22f-.65f*edge*edge);
                const float bx = x+px-nx*shift, by = y+py-ny*shift;
                uint32_t behind = soften(source,sourceData,bx,by,blur);
                if (shift>.1f) {
                    const float fringe = fminf(.95f,shift*.083f);
                    const uint32_t red=source(sourceData,bx-nx*fringe,by-ny*fringe);
                    const uint32_t blue=source(sourceData,bx+nx*fringe,by+ny*fringe);
                    uint32_t prism=(red&0xff0000u)|(behind&0xff00u)|(blue&0xffu);
                    behind=UIMaterial_MixRGB(behind,prism,.46f*slope);
                }
                rgb = behind;
                if (opacity > 0.f) {
                    const uint32_t glaze=UIMaterial_SurfacePointerRGB(UIMATERIAL_LIQUID_GLASS,u,v,tint,&light);
                    rgb=UIMaterial_MixRGB(behind,glaze,opacity*(.55f+.45f*slope));
                    /* Light from the top left: a soft sheen falls across the upper body. */
                    const float sheen=UIMaterial_Unit(1.f-py/fmaxf(1.f,fminf(height*.55f,90.f)));
                    rgb=UIMaterial_MixRGB(rgb,0xffffffu,.07f*sheen*sheen);
                }
                if (edge>0.f) {
                    /* The lit (top left) and opposite (bottom right) rims catch the specular;
                     * every rim keeps a thin bright line, and the inner meniscus glows. */
                    float side=nx*.57f+ny*.82f;
                    float grazing=side*side;
                    float rim=UIMaterial_Unit(1.45f-depth*scale);
                    float inner=UIMaterial_Unit(1.f-fabsf(depth-2.6f)*.38f);
                    float focus=UIMaterial_Glint((u-light.u)*2.2f)*UIMaterial_Glint((v-light.v)*2.2f)*light.strength;
                    float glint=rim*(.34f+.58f*grazing)+slope*(.06f+.14f*grazing+.32f*focus);
                    rgb=UIMaterial_MixRGB(rgb,0xffffffu,inner*(.05f+.07f*grazing));
                    rgb=UIMaterial_MixRGB(rgb,0xf8fcffu,UIMaterial_Unit(glint));
                }
            } else if (!reduced && c->value == UI_NATIVE_MATERIAL_VIBRANCY) {
                const uint32_t behind = soften(source, sourceData, x + px, y + py, 4.f);
                const uint32_t plate = UIAppearance_SampleVibrancy(palette.paper, tint, u, v, 0);
                rgb = UIMaterial_MixRGB(behind, plate, opacity);
                const float focus = UIMaterial_Glint((u - light.u) * 2.4f) *
                    UIMaterial_Glint((v - light.v) * 2.4f) * light.strength;
                rgb = UIMaterial_MixRGB(rgb, palette.materialTint, .08f * focus);
            }
            *dst = premultiply(rgb, unit_byte(alpha));
        }
    }
    const uint64_t revision = cache->revision + 1;
    *cache = (MocidaRegionCache){pixels, tw, th, x, y, width, height, scale,
        sourceGeneration, revision, tint, c->value, c->minimum, c->maximum, c->fontSize,
        c->italic, c->imageFit, lu, lv, ls, reduced};
    return 1;
}

/* Contrast-selective edge resolve. Sample the unmodified neighborhood
 * and never blur across the coverage boundary of a premultiplied tile. */
static int luminance(uint32_t c) {
    return (int)(54*((c>>16)&255)+183*((c>>8)&255)+19*(c&255))>>8;
}
static void resolve_metal(MocidaRegionCache *cache) {
    int w=cache->width,h=cache->height;
    if(w<3 || h<3) return;
    uint32_t *src=malloc((size_t)w*h*sizeof(*src));
    if(!src) return;
    memcpy(src,cache->pixels,(size_t)w*h*sizeof(*src));
    for(int y=1;y<h-1;y++) for(int x=1;x<w-1;x++) {
        const int i=y*w+x;
        uint32_t a=src[i-w],b=src[i+w],c=src[i-1],d=src[i+1],m=src[i];
        if((m>>24)==0 || (a>>24)!=(m>>24) || (b>>24)!=(m>>24) ||
           (c>>24)!=(m>>24) || (d>>24)!=(m>>24)) continue;
        int gx=abs(luminance(c)-luminance(d)), gy=abs(luminance(a)-luminance(b));
        int laplace=abs(4*luminance(m)-luminance(a)-luminance(b)-luminance(c)-luminance(d));
        if(laplace<55 || gx+gy+laplace<136) continue;
        float diagonal=(float)(gx<gy?gx:gy)/(1.f+(gx>gy?gx:gy));
        float k=UIMaterial_Unit((laplace-55)*.006f)*(.28f+.42f*diagonal);
        uint32_t along=UIMaterial_MixRGB(a,b,.5f);
        uint32_t across=UIMaterial_MixRGB(c,d,.5f);
        uint32_t avg=UIMaterial_MixRGB(along,across,.5f);
        cache->pixels[i]=(m&0xff000000u)|UIMaterial_MixRGB(m,avg,k);
    }
    free(src);
}

int mocida_native_region_tile(MocidaRegionCache *cache, const UINativeControl *c,
    const UINativeView *view, float x, float y, float width, float height, float scale,
    int reduced, UIMaterialPointer light, MocidaRegionSource source, void *sourceData,
    uint64_t sourceGeneration) {
    if (!cache) return 0;
    uint64_t before=cache->revision;
    if (!mocida_native_region_raw_tile(cache,c,view,x,y,width,height,scale,reduced,light,
                                      source,sourceData,sourceGeneration)) return 0;
    if (before!=cache->revision && c->value==UI_NATIVE_MATERIAL_METAL && !reduced)
        resolve_metal(cache);
    return 1;
}

void mocida_native_region_drop(MocidaRegionCache *cache) {
    if (!cache) return;
    free(cache->pixels);
    *cache = (MocidaRegionCache){0};
}

#ifdef __EMSCRIPTEN__
/* One isolated module per form. Return a short-lived RGBA tile descriptor
 * (width, height, pointer) that the browser copies before its next call. */
const uint32_t *mocida_web_material(const UINativeView *view, int index,
                                    float u, float v, float scale, int reduced) {
    static uint32_t descriptor[3];
    static uint32_t rgba[MAX_REGION_PIXELS];
    static MocidaRegionCache cache;
    int w, h;
    if (index == -1) {
        w = h = 128;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            uint32_t rgb = mocida_native_sample(view, (x+.5f)/w, (y+.5f)/h, reduced);
            rgba[y*w+x] = 0xff000000u | (rgb & 0xff00u) | ((rgb >> 16) & 255u) | ((rgb & 255u) << 16);
        }
    } else {
        if (index < 0 || index >= view->count) return NULL;
        const UINativeControl *c = &view->controls[index];
        if (c->kind != UI_NATIVE_MATERIAL_REGION) return NULL;
        MocidaRegionWindowSource source;
        uint64_t generation = mocida_native_region_window_source(&source, view, index, view->width, view->height);
        UIMaterialPointer light = {0};
        if (u >= 0 && v >= 0) mocida_native_region_light(&light, u, v, 1.f);
        if (!mocida_native_region_tile(&cache, c, view, c->x, c->y, c->width, c->height,
            scale, reduced, light, mocida_native_region_window, &source, generation)) return NULL;
        w = cache.width;
        h = cache.height;
        for (int i = 0; i < w*h; ++i) {
            uint32_t argb = cache.pixels[i], a = argb >> 24;
            rgba[i] = a ? a << 24 | (((argb & 255u) * 255u / a) << 16) |
                ((((argb >> 8) & 255u) * 255u / a) << 8) | (((argb >> 16) & 255u) * 255u / a) : 0;
        }
    }
    descriptor[0] = w;
    descriptor[1] = h;
    descriptor[2] = (uint32_t)(uintptr_t)rgba;
    return descriptor;
}
#endif
