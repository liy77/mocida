#include "material_region.h"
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
    if (region->value == UI_NATIVE_MATERIAL_METAL) return key; /* no backdrop samples */
    const float pad = region_padding(region);
    for (int i = 0; i < index && source->shapeCount < MOCIDA_REGION_MAX_SHAPES; ++i) {
        const UINativeControl *c = &view->controls[i];
        if (c->kind != UI_NATIVE_RECTANGLE || !intersects(region, c, pad)) continue;
        source->shapes[source->shapeCount++] = (MocidaRegionShape){
            (float)c->x, (float)c->y, (float)c->width, (float)c->height,
            fminf((float)c->minimum, fminf(c->width, c->height) * 0.5f),
            c->textColor & 0xffffffu, (uint32_t)c->maximum, c->value};
        key = region_hash(key, (uint32_t)c->x);
        key = region_hash(key, (uint32_t)c->y);
        key = region_hash(key, (uint32_t)c->width);
        key = region_hash(key, (uint32_t)c->height);
        key = region_hash(key, (uint32_t)c->minimum);
        key = region_hash(key, c->textColor);
        if (c->value) {
            key = region_hash(key, (uint32_t)c->value);
            key = region_hash(key, (uint32_t)c->maximum);
        }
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

static uint32_t shape_fill(int mode, uint32_t from, uint32_t to, float u, float v) {
    float t;
    switch (mode) {
        case UI_NATIVE_SHAPE_VERTICAL: t = v; break;
        case UI_NATIVE_SHAPE_HORIZONTAL: t = u; break;
        case UI_NATIVE_SHAPE_DIAGONAL: t = (u + v) * 0.5f; break;
        case UI_NATIVE_SHAPE_DIAGONAL_ALT: t = (u + 1.f - v) * 0.5f; break;
        default: return from;
    }
    return UIMaterial_MixRGB(from, to, t);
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
        float nx, ny;
        const float coverage = rounded_depth(px, py, shape->width, shape->height, shape->radius, &nx, &ny) + 0.5f;
        if (coverage > 0.f) {
            const uint32_t ink = shape_fill(shape->gradient, shape->rgb, shape->end,
                px / shape->width, py / shape->height);
            rgb = coverage >= 1.f ? ink : UIMaterial_MixRGB(rgb, ink, coverage);
        }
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

int mocida_native_region_tile(MocidaRegionCache *cache, const UINativeControl *c,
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
    const int lu = unit_byte(light.u), lv = unit_byte(light.v), ls = unit_byte(light.strength);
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
    const float interaction = ((light.u - 0.5f) * 2.8f + (light.v - 0.5f) * 1.7f) * light.strength;
    const float pose = 1.2f + roundf(interaction * 48.f) / 48.f;
    const UIMetalState metal = UIMetal_Make(roundf(x * 4.f) * .25f, roundf(y * 4.f) * .25f,
        width, height, radius, tint, pose, 0.f, alloy);
    UIMetalNoiseCache noise = {0};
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
            if (!reduced && c->value == UI_NATIVE_MATERIAL_METAL) {
                rgb = UIMetal_Sample(&metal, &noise, px, py);
                alpha *= opacity;
            } else if (!reduced && c->value == UI_NATIVE_MATERIAL_GLASS) {
                const float shift = UIMaterial_GlassEdgeShift(depth, band, refraction);
                const float bx = fminf(fmaxf(px - nx * shift, 0.f), width);
                const float by = fminf(fmaxf(py - ny * shift, 0.f), height);
                const uint32_t behind = soften(source, sourceData, x + bx, y + by, blur);
                const uint32_t glaze = UIMaterial_SurfacePointerRGB(UIMATERIAL_LIQUID_GLASS, u, v, tint, &light);
                rgb = UIMaterial_MixRGB(behind, glaze, opacity);
                if (light.strength > 0.f) {
                    const float glint = UIMaterial_Glint((u - light.u) * 3.f) *
                        UIMaterial_Glint((v - light.v) * 3.f) *
                        UIMaterial_Unit(1.f - depth / fmaxf(band, 1.f));
                    rgb = UIMaterial_MixRGB(rgb, 0xe9f7ffu, 0.16f * glint * light.strength);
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
        c->italic, c->imageFit, lu, lv, ls, reduced, 0};
    return 1;
}

int mocida_native_gradient_tile(MocidaRegionCache *cache, const UINativeControl *c,
        float width, float height, float scale) {
    if (!cache || !c || c->kind != UI_NATIVE_RECTANGLE ||
        c->value < UI_NATIVE_SHAPE_VERTICAL || c->value > UI_NATIVE_SHAPE_DIAGONAL_ALT ||
        !(width > 0.f && width <= 32767.f && height > 0.f && height <= 32767.f)) return 0;
    const int kind = UI_NATIVE_RECTANGLE + c->value;
    const uint32_t first = c->textColor & 0xffffffu, second = (uint32_t)c->maximum;
    scale = fminf(fmaxf(scale, .25f), 2.f);
    scale = fminf(scale, fminf(MAX_REGION_SIDE / width, MAX_REGION_SIDE / height));
    scale = fminf(scale, sqrtf(MAX_REGION_PIXELS / (width * height)));
    const int tw = (int)fmaxf(1.f, floorf(width * scale));
    const int th = (int)fmaxf(1.f, floorf(height * scale));
    if (cache->pixels && cache->material == kind && cache->radius == c->minimum &&
        cache->tint == first && cache->gradientEnd == second &&
        cache->logicalWidth == width && cache->logicalHeight == height && cache->density == scale) return 1;
    uint32_t *pixels = cache->pixels;
    if (!pixels || (size_t)tw * th != (size_t)cache->width * cache->height) {
        pixels = (uint32_t *)realloc(cache->pixels, (size_t)tw * th * sizeof(*pixels));
        if (!pixels) return 0;
    }
    const float r = fminf((float)c->minimum, fminf(width, height) * 0.5f);
    for (int j = 0; j < th; ++j) {
        for (int i = 0; i < tw; ++i) {
            const float u = (i + 0.5f) / tw, v = (j + 0.5f) / th;
            float nx, ny;
            const float depth = rounded_depth(u * width, v * height, width, height, r, &nx, &ny);
            const int alpha = unit_byte(depth * scale + .5f);
            pixels[j * tw + i] = alpha ? premultiply(shape_fill(c->value, first, second, u, v), alpha) : 0;
        }
    }
    const uint64_t revision = cache->revision + 1;
    *cache = (MocidaRegionCache){ .pixels = pixels, .width = tw, .height = th,
        .logicalWidth = width, .logicalHeight = height, .density = scale, .revision = revision,
        .material = kind, .radius = c->minimum, .tint = first, .gradientEnd = second };
    return 1;
}

void mocida_native_region_drop(MocidaRegionCache *cache) {
    if (!cache) return;
    free(cache->pixels);
    *cache = (MocidaRegionCache){0};
}
