/* HiDPI intermediate for a rounded Stack/Image. GPU masking uses one
 * cached DST_IN pass, with premultiplied output (no alpha applied twice).
 * SDL software does not implement DST_IN; resolve only its local CPU
 * target. No GPU readback. */
enum { ROUND_CLIP_SLOTS = 3, ROUND_CLIP_KEEP_PIXELS = 512 * 1024 };

typedef struct RoundClipTarget {
    SDL_Renderer* renderer;
    SDL_Texture* tex;
    bool active;
    float w, h, radius;
} RoundClipTarget;

static RoundClipTarget roundClipScratch[ROUND_CLIP_SLOTS];
static RoundClipTarget roundClipMasks[ROUND_CLIP_SLOTS];
static unsigned roundClipAge;

typedef struct RoundClipState {
    SDL_FColor color;
    SDL_BlendMode blend;
} RoundClipState;

static RoundClipState RoundClipSave(SDL_Renderer* r) {
    RoundClipState state = {{0.0f, 0.0f, 0.0f, 0.0f}, SDL_BLENDMODE_BLEND};
    SDL_GetRenderDrawColorFloat(r, &state.color.r, &state.color.g, &state.color.b, &state.color.a);
    SDL_GetRenderDrawBlendMode(r, &state.blend);
    return state;
}

static void RoundClipRestore(SDL_Renderer* r, RoundClipState state) {
    SDL_SetRenderDrawColorFloat(r, state.color.r, state.color.g, state.color.b, state.color.a);
    SDL_SetRenderDrawBlendMode(r, state.blend);
}

static void CleanupRoundClipTargets(void) {
    for (int i = 0; i < ROUND_CLIP_SLOTS; ++i) {
        if (!roundClipScratch[i].active) {
            SDL_DestroyTexture(roundClipScratch[i].tex);
            SDL_zero(roundClipScratch[i]);
        }
        SDL_DestroyTexture(roundClipMasks[i].tex);
        SDL_zero(roundClipMasks[i]);
    }
    roundClipAge = 0;
}

static bool RoundClipSize(SDL_Renderer* r, SDL_FRect rect, int* tw, int* th,
                           SDL_FPoint* scale) {
    if (!RoundValidBox(rect)) return false;
    *scale = RoundTargetScale(r);
    const float w = ceilf(rect.w * scale->x), h = ceilf(rect.h * scale->y);
    if (!(w >= 1.0f && h >= 1.0f && w <= 8192.0f && h <= 8192.0f) ||
        (uint64_t)w * (uint64_t)h > 16777216u) return false;
    *tw = (int)w;
    *th = (int)h;
    /* Map both edges of the exact logical clip to the allocated target. */
    scale->x = w / rect.w;
    scale->y = h / rect.h;
    return true;
}

static SDL_Texture* RoundClipAcquire(SDL_Renderer* r, int w, int h) {
    RoundClipTarget* spare = NULL;
    if ((uint64_t)w * h <= ROUND_CLIP_KEEP_PIXELS) {
        for (int i = 0; i < ROUND_CLIP_SLOTS; ++i) {
            RoundClipTarget* slot = &roundClipScratch[i];
            if (slot->active) continue;
            if (slot->tex && slot->renderer == r && slot->tex->w == w && slot->tex->h == h) {
                slot->active = true;
                return slot->tex;
            }
            if (!spare || !slot->tex) spare = slot;
        }
    }
    SDL_Texture* tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_TARGET, w, h);
    if (spare && tex) {
        SDL_DestroyTexture(spare->tex);
        *spare = (RoundClipTarget){ .renderer = r, .tex = tex, .active = true };
    }
    return tex;
}

static void RoundClipRelease(SDL_Texture* tex) {
    for (int i = 0; i < ROUND_CLIP_SLOTS; ++i) {
        if (roundClipScratch[i].tex == tex) {
            roundClipScratch[i].active = false;
            return;
        }
    }
    SDL_DestroyTexture(tex);
}

static SDL_Texture* RoundClipSoftware(SDL_Renderer* r, SDL_Texture* src,
                                       SDL_FRect box, SDL_FPoint scale, float radius) {
    SDL_Surface* surface = SDL_RenderReadPixels(r, NULL);
    if (!surface) return NULL;
    if (surface->format != SDL_PIXELFORMAT_RGBA32) {
        SDL_Surface* converted = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(surface);
        surface = converted;
    }
    if (!surface) return NULL;
    if (surface->w != src->w || surface->h != src->h || !SDL_LockSurface(surface)) {
        SDL_DestroySurface(surface);
        return NULL;
    }
    const UIRoundShape shape = RoundShape(box, radius, radius, radius, radius);
    const RoundMaskKey key = { .w = (float)src->w, .h = (float)src->h,
                              .sx = scale.x, .sy = scale.y,
                              .radii = {shape.radius[0], shape.radius[1],
                                        shape.radius[2], shape.radius[3]} };
    /* SDL blend on a zero-alpha target produced premultiplied RGB. Convert
     * back to straight RGB once for software's standard-alpha texture blit. */
    for (int y = 0; y < surface->h; ++y) {
        float spans[4][2];
        for (int sy = 0; sy < 4; ++sy)
            RoundMaskInterval(&key, (float)y + ((float)sy + 0.5f) * 0.25f, 0.0f, spans[sy]);
        Uint8* row = (Uint8*)surface->pixels + (size_t)y * (size_t)surface->pitch;
        for (int x = 0; x < surface->w; ++x, row += 4) {
            const unsigned a = row[3];
            if (a == 0) continue;
            float cov = 0.0f;
            for (int sy = 0; sy < 4; ++sy) cov += RoundSpanCoverage(spans[sy], x);
            const unsigned masked = (unsigned)((float)a * cov * 0.25f + 0.5f);
            row[3] = (Uint8)masked;
            if (!masked) {
                row[0] = row[1] = row[2] = 0;
            } else if (a < 255) {
                for (int b = 0; b < 3; ++b)
                    row[b] = (Uint8)SDL_min(255u, ((unsigned)row[b] * 255u + a / 2u) / a);
            }
        }
    }
    SDL_UnlockSurface(surface);
    SDL_Texture* finished = SDL_CreateTextureFromSurface(r, surface);
    SDL_DestroySurface(surface);
    if (finished) {
        SDL_SetTextureBlendMode(finished, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(finished, SDL_SCALEMODE_LINEAR);
    }
    return finished;
}

static SDL_Texture* RoundClipFinish(SDL_Renderer* r, SDL_Texture* src,
                                    SDL_FRect box, SDL_FPoint scale, float radius) {
    if (RoundSoftware(r)) return RoundClipSoftware(r, src, box, scale, radius);

    SDL_Texture* mask = NULL;
    for (int i = 0; i < ROUND_CLIP_SLOTS; ++i) {
        const RoundClipTarget* slot = &roundClipMasks[i];
        if (slot->tex && slot->renderer == r && slot->tex->w == src->w &&
            slot->tex->h == src->h && slot->radius == radius &&
            slot->w == box.w && slot->h == box.h) {
            mask = slot->tex;
            break;
        }
    }
    bool temporary = false;
    if (!mask) {
        mask = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                                  src->w, src->h);
        if (!mask) return NULL;
        if (!SDL_SetRenderTarget(r, mask)) {
            SDL_DestroyTexture(mask);
            return NULL;
        }
        const RoundClipState prior = RoundClipSave(r);
        SDL_SetRenderScale(r, scale.x, scale.y);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 0);
        SDL_RenderClear(r);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        const UIRoundShape shape = RoundShape(box, radius, radius, radius, radius);
        const SDL_FColor white = {1.0f, 1.0f, 1.0f, 1.0f};
        const bool ok = RoundCoverageMesh(r, shape, white, scale, 0.0f, true);
        const bool reset = SDL_SetRenderTarget(r, src);
        RoundClipRestore(r, prior);
        if (!ok || !reset) { SDL_DestroyTexture(mask); return NULL; }
        temporary = (uint64_t)src->w * src->h > ROUND_CLIP_KEEP_PIXELS;
        if (!temporary) {
            RoundClipTarget* slot = &roundClipMasks[roundClipAge++ % ROUND_CLIP_SLOTS];
            SDL_DestroyTexture(slot->tex);
            *slot = (RoundClipTarget){ .renderer = r, .tex = mask,
                                       .w = box.w, .h = box.h, .radius = radius };
        }
    }
    const SDL_BlendMode dstIn = SDL_ComposeCustomBlendMode(
        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
    const bool ok = SDL_SetTextureBlendMode(mask, dstIn) &&
                    SDL_SetTextureBlendMode(src, SDL_BLENDMODE_BLEND_PREMULTIPLIED) &&
                    SDL_RenderTexture(r, mask, NULL, &box);
    if (temporary) SDL_DestroyTexture(mask);
    if (!ok) return NULL;
    SDL_SetTextureScaleMode(src, SDL_SCALEMODE_LINEAR);
    return src;
}
