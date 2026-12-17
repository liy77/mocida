/* SDL rounded primitives: vertex-coverage fringe on accelerated renderers,
 * bounded area-coverage masks on SDL's integer-coordinate software renderer.
 * Included by window_draw.inc; no shader, framebuffer readback, or frame blur. */
#ifndef MOCIDA_ROUND_COVERAGE_INC
#define MOCIDA_ROUND_COVERAGE_INC

#include <math.h>

typedef struct UIRoundShape {
    SDL_FRect box;
    /* Clockwise: top-left, top-right, bottom-right, bottom-left. */
    float radius[4];
} UIRoundShape;

static UIRoundShape RoundShape(SDL_FRect box, float tl, float tr, float br, float bl) {
    const float max = SDL_min(box.w, box.h) * 0.5f;
    UIRoundShape s = {box, {tl, tr, br, bl}};
    for (int i = 0; i < 4; ++i)
        s.radius[i] = isfinite(s.radius[i]) ? SDL_clamp(s.radius[i], 0.0f, SDL_max(0.0f, max)) : 0.0f;
    return s;
}

static bool RoundValidBox(SDL_FRect b) {
    return isfinite(b.x) && isfinite(b.y) && isfinite(b.x + b.w) && isfinite(b.y + b.h)
        && b.w > 0.0f && b.h > 0.0f;
}

/* SDL_GetRenderScale returns the explicit scale, not logical presentation's
 * additional scale. Both affect the device-pixel width of the coverage ramp. */
static SDL_FPoint RoundTargetScale(SDL_Renderer* r) {
    SDL_FPoint p = {1.0f, 1.0f};
    SDL_GetRenderScale(r, &p.x, &p.y);
    SDL_RendererLogicalPresentation mode;
    int w = 0, h = 0;
    SDL_FRect dst;
    if (SDL_GetRenderLogicalPresentation(r, &w, &h, &mode) &&
        mode != SDL_LOGICAL_PRESENTATION_DISABLED && w > 0 && h > 0 &&
        SDL_GetRenderLogicalPresentationRect(r, &dst)) {
        p.x *= dst.w / (float)w;
        p.y *= dst.h / (float)h;
    }
    if (!isfinite(p.x) || p.x <= 0.0f) p.x = 1.0f;
    if (!isfinite(p.y) || p.y <= 0.0f) p.y = 1.0f;
    return p;
}

static bool RoundSoftware(SDL_Renderer* r) {
    const char* driver = SDL_GetRendererName(r);
    return driver && SDL_strcmp(driver, "software") == 0;
}

enum { ROUND_ARC_STEPS = 64, ROUND_MAX_POINTS = 4 * (ROUND_ARC_STEPS + 1) };
static const float roundSin[ROUND_ARC_STEPS + 1] = {
    0.0f, 0.02454123f, 0.04906767f, 0.07356456f, 0.09801714f, 0.12241068f, 0.14673047f, 0.17096189f,
    0.19509032f, 0.21910124f, 0.24298018f, 0.26671276f, 0.29028468f, 0.31368174f, 0.33688985f, 0.35989504f,
    0.38268343f, 0.40524131f, 0.42755509f, 0.44961133f, 0.47139674f, 0.49289819f, 0.51410274f, 0.53499762f,
    0.55557023f, 0.57580819f, 0.59569930f, 0.61523159f, 0.63439328f, 0.65317284f, 0.67155895f, 0.68954054f,
    0.70710678f, 0.72424708f, 0.74095113f, 0.75720885f, 0.77301045f, 0.78834643f, 0.80320753f, 0.81758481f,
    0.83146961f, 0.84485357f, 0.85772861f, 0.87008699f, 0.88192126f, 0.89322430f, 0.90398929f, 0.91420976f,
    0.92387953f, 0.93299280f, 0.94154407f, 0.94952818f, 0.95694034f, 0.96377607f, 0.97003125f, 0.97570213f,
    0.98078528f, 0.98527764f, 0.98917651f, 0.99247953f, 0.99518473f, 0.99729046f, 0.99879546f, 0.99969882f,
    1.0f
};

static int RoundArcSteps(UIRoundShape s, SDL_FPoint scale) {
    const float logical = SDL_max(SDL_max(s.radius[0], s.radius[1]),
                                 SDL_max(s.radius[2], s.radius[3]));
    const float r = logical * SDL_max(scale.x, scale.y);
    /* The polygon's sagitta stays below approximately 0.2 device pixel
     * through the normal UI range. No trig in the draw path. */
    return r <= 1.0f ? 2 : r <= 10.0f ? 4 : r <= 40.0f ? 8
                        : r <= 160.0f ? 16 : r <= 640.0f ? 32 : 64;
}

static void RoundContour(SDL_Vertex* out, UIRoundShape s, int steps,
                         float insetX, float insetY, SDL_FColor color) {
    const SDL_FRect b = s.box;
    const float l = b.x + insetX, t = b.y + insetY;
    const float r = b.x + b.w - insetX, d = b.y + b.h - insetY;
    for (int c = 0; c < 4; ++c) {
        const float rx = SDL_max(0.0f, s.radius[c] - insetX);
        const float ry = SDL_max(0.0f, s.radius[c] - insetY);
        for (int i = 0; i <= steps; ++i) {
            const int j = i * (ROUND_ARC_STEPS / steps);
            const float a = roundSin[j], z = roundSin[ROUND_ARC_STEPS - j];
            SDL_FPoint p;
            switch (c) {
            case 0: p = (SDL_FPoint){l + rx * (1.0f - z), t + ry * (1.0f - a)}; break;
            case 1: p = (SDL_FPoint){r - rx * (1.0f - a), t + ry * (1.0f - z)}; break;
            case 2: p = (SDL_FPoint){r - rx * (1.0f - z), d - ry * (1.0f - a)}; break;
            default:p = (SDL_FPoint){l + rx * (1.0f - a), d - ry * (1.0f - z)}; break;
            }
            *out++ = (SDL_Vertex){p, color, {0.0f, 0.0f}};
        }
    }
}

static void RoundLinkContours(int* indices, int* count, int outer, int inner, int n) {
    for (int i = 0; i < n; ++i) {
        const int j = i + 1 < n ? i + 1 : 0;
        indices[(*count)++] = outer + i;
        indices[(*count)++] = outer + j;
        indices[(*count)++] = inner + j;
        indices[(*count)++] = outer + i;
        indices[(*count)++] = inner + j;
        indices[(*count)++] = inner + i;
    }
}

static bool RoundCoverageMesh(SDL_Renderer* r, UIRoundShape shape, SDL_FColor c,
                              SDL_FPoint scale, float border, bool aa) {
    const float halfW = shape.box.w * 0.5f, halfH = shape.box.h * 0.5f;
    const int steps = RoundArcSteps(shape, scale), n = 4 * (steps + 1);
    if (border >= SDL_min(halfW, halfH)) border = 0.0f;
    const bool ring = border > 0.0f;
    float ax = aa ? SDL_min(0.5f / scale.x, halfW) : 0.0f;
    float ay = aa ? SDL_min(0.5f / scale.y, halfH) : 0.0f;
    if (ring) {
        ax = SDL_min(ax, SDL_min(border * 0.5f, halfW - border));
        ay = SDL_min(ay, SDL_min(border * 0.5f, halfH - border));
    }
    SDL_Vertex v[4 * ROUND_MAX_POINTS];
    int idx[18 * ROUND_MAX_POINTS];
    int count = 0;
    SDL_FColor clear = c;
    clear.a = 0.0f;
    RoundContour(v, shape, steps, -ax, -ay, aa ? clear : c);
    RoundContour(v + n, shape, steps, ax, ay, c);
    int total = 2 * n;
    if (aa) RoundLinkContours(idx, &count, 0, n, n);
    if (ring) {
        RoundContour(v + 2 * n, shape, steps, border - ax, border - ay, c);
        RoundContour(v + 3 * n, shape, steps, border + ax, border + ay, clear);
        RoundLinkContours(idx, &count, n, 2 * n, n);
        if (aa) RoundLinkContours(idx, &count, 2 * n, 3 * n, n);
        total = 4 * n;
    } else {
        /* Convex contour; the doubled anchor is not needed. The interior and
         * fringe share exact indices and never double-blend on a seam. */
        for (int i = 1; i < n - 1; ++i) {
            idx[count++] = n;
            idx[count++] = n + i;
            idx[count++] = n + i + 1;
        }
    }
    return SDL_RenderGeometry(r, NULL, v, total, idx, count);
}

/* Software SDL rounds vertex positions to whole pixels even in geometry.
 * Resolve an exact horizontal interval per sub-row to coverage in a single
 * reusable white mask. Cost is proportional to the boundary rather than
 * doing a root per interior pixel. Cache is limited to 8 MiB and is never
 * used on GPU backends. */
enum { ROUND_SW_SLOTS = 4, ROUND_SW_MAX_PIXELS = 512 * 1024 };
typedef struct RoundMaskKey {
    float phaseX, phaseY, w, h, sx, sy, radii[4], border;
    int pixelW, pixelH, samples;
    Uint32 fillArgb, borderArgb; /* zero fillArgb is a plain coverage mask */
} RoundMaskKey;
typedef struct RoundMask {
    SDL_Renderer* owner;
    SDL_Texture* mask;
    RoundMaskKey key;
} RoundMask;

static RoundMask roundMasks[ROUND_SW_SLOTS];
static unsigned roundMaskNext;

static void CleanupRoundedCoverageCache(void) {
    for (int i = 0; i < ROUND_SW_SLOTS; ++i) {
        SDL_DestroyTexture(roundMasks[i].mask);
        SDL_zero(roundMasks[i]);
    }
    roundMaskNext = 0;
}

/* Calculate the shape's horizontal interval at one device sub-row. */
static void RoundMaskInterval(const RoundMaskKey* k, float y, float b, float out[2]) {
    const float left = k->phaseX + b * k->sx;
    const float top = k->phaseY + b * k->sy;
    const float right = k->phaseX + k->w - b * k->sx;
    const float bottom = k->phaseY + k->h - b * k->sy;
    out[0] = out[1] = left;
    if (y < top || y >= bottom || left >= right) return;
    out[1] = right;
    for (int side = 0; side < 2; ++side) {
        const int topIndex = side, botIndex = 3 - side;
        const float rt = SDL_max(0.0f, k->radii[topIndex] - b);
        const float rb = SDL_max(0.0f, k->radii[botIndex] - b);
        float rad, dy;
        if (y < top + rt * k->sy) {
            rad = rt; dy = top + rt * k->sy - y;
        } else if (y > bottom - rb * k->sy) {
            rad = rb; dy = y - (bottom - rb * k->sy);
        } else continue;
        const float q = dy / (rad * k->sy);
        const float trim = rad * k->sx * (1.0f - sqrtf(SDL_max(0.0f, 1.0f - q * q)));
        out[side] += side ? -trim : trim;
    }
}

static float RoundSpanCoverage(const float interval[2], int x) {
    return SDL_max(0.0f, SDL_min((float)x + 1.0f, interval[1]) -
                         SDL_max((float)x, interval[0]));
}

static SDL_Texture* BuildRoundMask(SDL_Renderer* r, const RoundMaskKey* k) {
    const size_t total = (size_t)k->pixelW * (size_t)k->pixelH;
    Uint32* buf = SDL_malloc(total * sizeof(Uint32));
    if (!buf) return NULL;
    for (int y = 0; y < k->pixelH; ++y) {
        float span[8][2], hole[8][2];
        float fillL = 0.0f, fillR = (float)k->pixelW;
        int hasHole = 0;
        for (int j = 0; j < k->samples; ++j) {
            const float row = (float)y + ((float)j + 0.5f) / (float)k->samples;
            RoundMaskInterval(k, row, 0.0f, span[j]);
            fillL = SDL_max(fillL, span[j][0]);
            fillR = SDL_min(fillR, span[j][1]);
            if (k->border > 0.0f) {
                RoundMaskInterval(k, row, k->border, hole[j]);
                hasHole |= hole[j][0] < hole[j][1];
            }
        }
        const int insideL = SDL_min(k->pixelW, (int)ceilf(fillL));
        const int insideR = SDL_max(0, (int)floorf(fillR));
        Uint32* dst = buf + (size_t)y * (size_t)k->pixelW;
        if (!hasHole && insideL < insideR)
            SDL_memset4(dst + insideL, k->fillArgb ? k->borderArgb : 0xffffffffu,
                        (size_t)(insideR - insideL));
        for (int x = 0; x < k->pixelW; ++x) {
            if (!hasHole && x >= insideL && x < insideR) { x = insideR - 1; continue; }
            float cov = 0.0f, inner = 0.0f;
            for (int j = 0; j < k->samples; ++j) {
                cov += RoundSpanCoverage(span[j], x);
                if (hasHole) inner += RoundSpanCoverage(hole[j], x);
            }
            const float border = SDL_max(0.0f, cov - inner);
            if (!k->fillArgb) {
                const Uint32 a = (Uint32)SDL_clamp((int)(border * (255.0f / (float)k->samples) + 0.5f),
                                                  0, 255);
                dst[x] = (a << 24) | 0x00ffffffu;
            } else {
                /* Disjoint subpixel areas, blended once onto the destination.
                 * Store straight alpha for SDL's software texture blit. */
                const float wf = inner * (float)(k->fillArgb >> 24);
                const float wb = border * (float)(k->borderArgb >> 24);
                const float weight = wf + wb;
                const Uint32 alpha = (Uint32)SDL_clamp(
                    (int)(weight / (float)k->samples + 0.5f), 0, 255);
                Uint32 pixel = alpha << 24;
                if (alpha) for (int shift = 0; shift < 24; shift += 8) {
                    const float f = (float)((k->fillArgb >> shift) & 255);
                    const float b = (float)((k->borderArgb >> shift) & 255);
                    const Uint32 c = (Uint32)SDL_clamp((int)((f * wf + b * wb) / weight + 0.5f), 0, 255);
                    pixel |= c << shift;
                }
                dst[x] = pixel;
            }
        }
    }
    SDL_Texture* mask = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888,
                                          SDL_TEXTUREACCESS_STATIC, k->pixelW, k->pixelH);
    if (mask && (!SDL_UpdateTexture(mask, NULL, buf, k->pixelW * (int)sizeof(Uint32)) ||
                 !SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND) ||
                 !SDL_SetTextureScaleMode(mask, SDL_SCALEMODE_NEAREST))) {
        SDL_DestroyTexture(mask);
        mask = NULL;
    }
    SDL_free(buf);
    return mask;
}

static Uint32 RoundArgb(SDL_Color c) {
    return ((Uint32)c.a << 24) | ((Uint32)c.r << 16) | ((Uint32)c.g << 8) | c.b;
}

static bool RoundMaskSoftware(SDL_Renderer* r, UIRoundShape shape, SDL_Color c,
                              SDL_FPoint scale, float border, int samples,
                              const SDL_Color* fill) {
    const float x = shape.box.x * scale.x, y = shape.box.y * scale.y;
    const float w = shape.box.w * scale.x, h = shape.box.h * scale.y;
    if (!isfinite(x) || !isfinite(y) || !(w > 0.0f) || !(h > 0.0f) ||
        w > 8192.0f || h > 8192.0f) return false;
    const float x0 = floorf(x), y0 = floorf(y);
    RoundMaskKey key;
    SDL_zero(key);
    key.phaseX = x - x0; key.phaseY = y - y0;
    key.w = w; key.h = h; key.sx = scale.x; key.sy = scale.y;
    for (int i = 0; i < 4; ++i) key.radii[i] = shape.radius[i];
    key.border = border;
    if (fill) {
        key.fillArgb = RoundArgb(*fill);
        key.borderArgb = RoundArgb(c);
    }
    key.pixelW = (int)ceilf(w + key.phaseX);
    key.pixelH = (int)ceilf(h + key.phaseY);
    key.samples = SDL_clamp(samples, 2, 8);
    if ((size_t)key.pixelW * (size_t)key.pixelH > ROUND_SW_MAX_PIXELS) return false;
    RoundMask* entry = NULL;
    for (int i = 0; i < ROUND_SW_SLOTS; ++i) {
        if (roundMasks[i].mask && roundMasks[i].owner == r &&
            !SDL_memcmp(&roundMasks[i].key, &key, sizeof(key))) {
            entry = &roundMasks[i];
            break;
        }
    }
    if (!entry) {
        entry = &roundMasks[roundMaskNext++ % ROUND_SW_SLOTS];
        SDL_DestroyTexture(entry->mask);
        entry->mask = BuildRoundMask(r, &key);
        entry->key = key;
        entry->owner = r;
    }
    if (!entry->mask) return false;
    SDL_SetTextureColorMod(entry->mask, fill ? 255 : c.r, fill ? 255 : c.g, fill ? 255 : c.b);
    SDL_SetTextureAlphaMod(entry->mask, fill ? 255 : c.a);
    /* Cache target is already resolved at device density. A tiny same-side
     * epsilon avoids float roundoff just below the software integer grid. */
    const SDL_FRect dst = {(x0 + (x0 < 0.0f ? -0.001f : 0.001f)) / scale.x,
                           (y0 + (y0 < 0.0f ? -0.001f : 0.001f)) / scale.y,
                           ((float)key.pixelW + 0.001f) / scale.x,
                           ((float)key.pixelH + 0.001f) / scale.y};
    return SDL_RenderTexture(r, entry->mask, NULL, &dst);
}

static void RoundDraw(SDL_Renderer* r, UIRoundShape shape, UIColor color,
                      float border, int samples) {
    if (!r || !RoundValidBox(shape.box) || !(color.a > 0.0f)) return;
    const SDL_Color sc = { (Uint8)color.r, (Uint8)color.g, (Uint8)color.b,
                           (Uint8)SDL_clamp((int)(color.a * 255.0f), 0, 255) };
    const SDL_FPoint scale = RoundTargetScale(r);
    if (RoundSoftware(r) && samples > 1 &&
        RoundMaskSoftware(r, shape, sc, scale, border, samples, NULL)) return;
    const SDL_FColor fc = {sc.r / 255.0f, sc.g / 255.0f, sc.b / 255.0f, sc.a / 255.0f};
    RoundCoverageMesh(r, shape, fc, scale, border, samples > 1);
}
/* Compose the inside of a translucent stroke with its fill in one coverage
 * operation. Independent source-over draws leave a dark inner stripe where
 * two half-covered pixels are meant to add to one full pixel. */
static bool RoundDrawFilledBorder(SDL_Renderer* r, UIRoundShape shape, UIColor fillColor,
                                  UIColor borderColor, float border, int samples) {
    const float halfW = shape.box.w * 0.5f, halfH = shape.box.h * 0.5f;
    SDL_BlendMode saved;
    if (!(border > 0.0f && border < SDL_min(halfW, halfH)) ||
        !SDL_GetRenderDrawBlendMode(r, &saved) || saved != SDL_BLENDMODE_BLEND)
        return false;
    const SDL_Color fill = {(Uint8)fillColor.r, (Uint8)fillColor.g, (Uint8)fillColor.b,
        (Uint8)SDL_clamp((int)(fillColor.a * 255.0f), 0, 255)};
    const SDL_Color stroke = {(Uint8)borderColor.r, (Uint8)borderColor.g, (Uint8)borderColor.b,
        (Uint8)SDL_clamp((int)(borderColor.a * 255.0f), 0, 255)};
    if (!fill.a || !stroke.a) return false;
    const SDL_FPoint scale = RoundTargetScale(r);
    if (RoundArgb(fill) == RoundArgb(stroke)) {
        /* Same brush on both sides of the boundary is simply a fill. */
        RoundDraw(r, shape, fillColor, 0.0f, samples);
        return true;
    }
    if (RoundSoftware(r))
        return samples > 1 && RoundMaskSoftware(r, shape, stroke, scale, border, samples, &fill);
    if (!SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND_PREMULTIPLIED)) return false;

    const int steps = RoundArcSteps(shape, scale), n = 4 * (steps + 1);
    const float insetX = samples > 1 ? SDL_min(0.5f / scale.x,
                                 SDL_min(border * 0.5f, halfW - border)) : 0.0f;
    const float insetY = samples > 1 ? SDL_min(0.5f / scale.y,
                                 SDL_min(border * 0.5f, halfH - border)) : 0.0f;
    const float fA = fill.a / 255.0f, sA = stroke.a / 255.0f;
    const SDL_FColor clear = {0.0f, 0.0f, 0.0f, 0.0f};
    const SDL_FColor cFill = {fill.r * fA / 255.0f, fill.g * fA / 255.0f, fill.b * fA / 255.0f, fA};
    const SDL_FColor cStroke = {stroke.r * sA / 255.0f, stroke.g * sA / 255.0f,
                                  stroke.b * sA / 255.0f, sA};
    SDL_Vertex vertices[4 * ROUND_MAX_POINTS];
    int idx[21 * ROUND_MAX_POINTS], count = 0;
    RoundContour(vertices, shape, steps, -insetX, -insetY, clear);
    RoundContour(vertices + n, shape, steps, insetX, insetY, cStroke);
    RoundContour(vertices + 2 * n, shape, steps, border - insetX, border - insetY, cStroke);
    RoundContour(vertices + 3 * n, shape, steps, border + insetX, border + insetY, cFill);
    if (samples > 1) RoundLinkContours(idx, &count, 0, n, n);
    RoundLinkContours(idx, &count, n, 2 * n, n);
    if (samples > 1) RoundLinkContours(idx, &count, 2 * n, 3 * n, n);
    for (int i = 1; i < n - 1; ++i) {
        idx[count++] = 3 * n;
        idx[count++] = 3 * n + i;
        idx[count++] = 3 * n + i + 1;
    }
    const bool ok = SDL_RenderGeometry(r, NULL, vertices, 4 * n, idx, count);
    SDL_SetRenderDrawBlendMode(r, saved);
    return ok;
}
#endif
