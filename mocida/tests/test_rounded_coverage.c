/* Hidden SDL software/D3D12 regression. Uses the same coverage, material,
 * and clip implementations as window.c, without a demo or virtual backdrop. */
#include <SDL3/SDL.h>
#include <uikit/color.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void FlushRenderBatch(SDL_Renderer* r) { (void)r; }
#include "../src/uikit/window_material.inc"
#include "../src/uikit/window_round_clip.inc"

#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "%d: %s (%s)\n", __LINE__, #expr, SDL_GetError()); \
    goto done; \
} } while (0)

static Uint8 red(SDL_Surface* pixels, int x, int y) {
    Uint8 value = 0;
    SDL_ReadSurfacePixel(pixels, x, y, &value, NULL, NULL, NULL);
    return value;
}

static bool clear(SDL_Renderer* r, Uint8 b) {
    return SDL_SetRenderDrawColor(r, 0, 0, b, 255) &&
           SDL_RenderClear(r) && SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
}

static bool check(SDL_Renderer* r, SDL_FPoint density) {
    bool result = false;
    SDL_Texture* old = SDL_GetRenderTarget(r);
    SDL_Texture* scratch = NULL;
    SDL_Texture* clipped = NULL;
    SDL_Texture* sample = NULL;
    SDL_Surface* pixels = NULL;
    REQUIRE(SDL_SetRenderScale(r, density.x, density.y));
    density = RoundTargetScale(r);
    const SDL_FRect rect = {7.3f, 9.7f, 557.0f, 230.0f};
    const UIColor paint = {201, 41, 19, 0.65f};
    REQUIRE(clear(r, 0));
    RoundDraw(r, RoundShape(rect, 38.0f, 0.0f, 18.0f, 64.0f), paint, 0.0f, 4);
    pixels = SDL_RenderReadPixels(r, NULL);
    REQUIRE(pixels);
    REQUIRE(red(pixels, (int)(10 * density.x), (int)(14 * density.y)) == 0);
    REQUIRE(red(pixels, (int)(550 * density.x), (int)(14 * density.y)) > 120);
    REQUIRE(red(pixels, (int)(300 * density.x), (int)(45 * density.y)) >= 126);
    int edge = 0;
    for (int y = (int)(9 * density.y); y < (int)(48 * density.y); ++y) {
        for (int x = (int)(7 * density.x); x < (int)(46 * density.x); ++x) {
            const Uint8 v = red(pixels, x, y);
            REQUIRE(v <= 132);
            edge += v > 3 && v < 124;
        }
    }
    REQUIRE(edge >= 20);
    SDL_DestroySurface(pixels);
    pixels = NULL;

    REQUIRE(clear(r, 0));
    RoundDraw(r, RoundShape(rect, 38, 38, 38, 38), paint, 3.4f, 4);
    pixels = SDL_RenderReadPixels(r, NULL);
    REQUIRE(pixels);
    REQUIRE(red(pixels, (int)(300 * density.x), (int)(50 * density.y)) == 0);
    REQUIRE(red(pixels, (int)(300 * density.x), (int)(11 * density.y)) > 100);
    SDL_DestroySurface(pixels);
    pixels = NULL;

    REQUIRE(clear(r, 0));
    const SDL_FRect lens = {16.25f, 13.5f, 216, 120};
    REQUIRE(DrawMaterialMesh(r, lens, 38.5f, NULL, 0.0f, UIMATERIAL_LIQUID_GLASS,
                             (UIColor){220, 200, 200, 0.7f}));
    pixels = SDL_RenderReadPixels(r, NULL);
    REQUIRE(pixels);
    REQUIRE(red(pixels, (int)(17 * density.x), (int)(14 * density.y)) == 0);
    REQUIRE(red(pixels, (int)(95 * density.x), (int)(40 * density.y)) > 90);
    edge = 0;
    for (int y = (int)(13 * density.y); y < (int)(51 * density.y); ++y)
        for (int x = (int)(16 * density.x); x < (int)(54 * density.x); ++x) {
            const Uint8 v = red(pixels, x, y);
            edge += v > 5 && v < 80;
        }
    REQUIRE(edge >= 20);
    SDL_DestroySurface(pixels);
    pixels = NULL;

    /* Two disjoint half-covered areas are one pixel, not two source-over
     * draws. Fractional edge gives the max 15% dark stripe in old code. */
    REQUIRE(clear(r, 0));
    const SDL_FRect card = {12.0f, 12.5f, 170.0f, 80.0f};
    const UIRoundShape roundedCard = RoundShape(card, 18, 18, 18, 18);
    const UIColor same = {235, 150, 30, 0.60f};
    REQUIRE(RoundDrawFilledBorder(r, roundedCard, same, same, 1.0f, 4));
    pixels = SDL_RenderReadPixels(r, NULL);
    REQUIRE(pixels);
    const Uint8 nearStroke = red(pixels, (int)(70 * density.x), (int)(13.5f * density.y));
    REQUIRE(nearStroke >= 139 && nearStroke <= 143);
    SDL_DestroySurface(pixels);
    pixels = NULL;
    if (density.x == 1.0f && density.y == 1.0f) {
        REQUIRE(clear(r, 0));
        const UIColor borderC = {32, 196, 223, 0.40f};
        REQUIRE(RoundDrawFilledBorder(r, roundedCard, same, borderC, 1.0f, 4));
        pixels = SDL_RenderReadPixels(r, NULL);
        REQUIRE(pixels);
        /* Half 235 at 60% + half 32 at 40% = 76.9 red on black. */
        const Uint8 shared = red(pixels, 70, 13);
        REQUIRE(shared >= 74 && shared <= 80);
        SDL_BlendMode afterBorder;
        REQUIRE(SDL_GetRenderDrawBlendMode(r, &afterBorder) && afterBorder == SDL_BLENDMODE_BLEND);
        SDL_DestroySurface(pixels);
        pixels = NULL;
    }

    /* Test the same geometric coverage with both samplers. A flat field
     * makes any extra intermediate color a coverage result, not filtering. */
    Uint8 textureData[64 * 64 * 4];
    for (int x = 0; x < (int)sizeof(textureData); x += 4) {
        textureData[x] = 190; textureData[x + 1] = 66;
        textureData[x + 2] = 108; textureData[x + 3] = 255;
    }
    sample = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 64, 64);
    REQUIRE(sample && SDL_UpdateTexture(sample, NULL, textureData, 64 * 4));
    const SDL_ScaleMode modes[2] = {SDL_SCALEMODE_NEAREST, SDL_SCALEMODE_LINEAR};
    for (int mode = 0; mode < 2; ++mode) {
        REQUIRE(clear(r, 0) && SDL_SetTextureScaleMode(sample, modes[mode]));
        REQUIRE(DrawMaterialMesh(r, lens, 38.5f, sample, 0.65f, 0, UI_COLOR_WHITE));
        pixels = SDL_RenderReadPixels(r, NULL);
        REQUIRE(pixels);
        REQUIRE(red(pixels, (int)(17 * density.x), (int)(14 * density.y)) == 0);
        REQUIRE(red(pixels, (int)(95 * density.x), (int)(40 * density.y)) >= 188);
        edge = 0;
        for (int y = (int)(13 * density.y); y < (int)(51 * density.y); ++y)
            for (int x = (int)(16 * density.x); x < (int)(54 * density.x); ++x) {
                const Uint8 v = red(pixels, x, y);
                edge += v > 4 && v < 185;
            }
        REQUIRE(edge >= 18);
        SDL_DestroySurface(pixels);
        pixels = NULL;
    }

    /* A transparent subtree on a coloured background: check alpha is
     * applied once to child color, and outside pixels stay unpainted. */
    REQUIRE(clear(r, 100));
    const SDL_Rect activeClip = {13, 15, 132, 105};
    REQUIRE(SDL_SetRenderClipRect(r, &activeClip));
    const SDL_FRect local = {0, 0, 104.75f, 80.25f};
    int w = 0, h = 0;
    SDL_FPoint localScale;
    REQUIRE(RoundClipSize(r, local, &w, &h, &localScale));
    REQUIRE(w == (int)ceilf(local.w * density.x) && h == (int)ceilf(local.h * density.y));
    scratch = RoundClipAcquire(r, w, h);
    REQUIRE(scratch && SDL_SetRenderTarget(r, scratch));
    REQUIRE(SDL_SetRenderScale(r, localScale.x, localScale.y));
    REQUIRE(SDL_SetRenderDrawColor(r, 0, 0, 0, 0) && SDL_RenderClear(r));
    REQUIRE(SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND));
    REQUIRE(SDL_SetRenderDrawColor(r, 200, 30, 0, 153));
    REQUIRE(SDL_RenderFillRect(r, &local));
    REQUIRE(SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_ADD));
    REQUIRE(SDL_SetRenderDrawColor(r, 44, 55, 66, 77));
    clipped = RoundClipFinish(r, scratch, local, localScale, 34.0f);
    SDL_BlendMode blend;
    Uint8 rr, gg, bb, aa;
    REQUIRE(SDL_GetRenderDrawBlendMode(r, &blend) && blend == SDL_BLENDMODE_ADD);
    REQUIRE(SDL_GetRenderDrawColor(r, &rr, &gg, &bb, &aa) &&
            rr == 44 && gg == 55 && bb == 66 && aa == 77);
    REQUIRE(clipped && SDL_SetRenderTarget(r, old));
    SDL_Rect afterClip;
    REQUIRE(SDL_RenderClipEnabled(r) && SDL_GetRenderClipRect(r, &afterClip) &&
            SDL_RectsEqual(&afterClip, &activeClip));
    const SDL_FRect dst = {17.25f, 17.5f, local.w, local.h};
    REQUIRE(SDL_RenderTexture(r, clipped, NULL, &dst));
    pixels = SDL_RenderReadPixels(r, NULL);
    REQUIRE(pixels);
    REQUIRE(red(pixels, (int)(20 * density.x), (int)(21 * density.y)) == 0);
    const Uint8 center = red(pixels, (int)(70 * density.x), (int)(65 * density.y));
    REQUIRE(center >= 116 && center <= 123);
    result = true;

done:
    SDL_SetRenderTarget(r, old);
    SDL_SetRenderClipRect(r, NULL);
    SDL_DestroySurface(pixels);
    SDL_DestroyTexture(sample);
    if (clipped && clipped != scratch) SDL_DestroyTexture(clipped);
    if (scratch) RoundClipRelease(scratch);
    return result;
}

int main(int argc, char** argv) {
    SDL_Window* window = NULL;
    SDL_Surface* mapped = NULL;
    SDL_Renderer* renderer = NULL;
    int result = EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--d3d12")) {
        REQUIRE(SDL_Init(SDL_INIT_VIDEO));
        window = SDL_CreateWindow("Rounded coverage regression", 960, 560, SDL_WINDOW_HIDDEN);
        REQUIRE(window);
        renderer = SDL_CreateRenderer(window, "direct3d12");
    } else {
        mapped = SDL_CreateSurface(960, 560, SDL_PIXELFORMAT_RGBA32);
        REQUIRE(mapped);
        renderer = SDL_CreateSoftwareRenderer(mapped);
    }
    REQUIRE(renderer);
    REQUIRE(check(renderer, (SDL_FPoint){1.0f, 1.0f}));
    REQUIRE(check(renderer, (SDL_FPoint){1.25f, 1.25f}));
    REQUIRE(check(renderer, (SDL_FPoint){1.25f, 1.5f}));
    REQUIRE(SDL_SetRenderLogicalPresentation(renderer, 768, 448, SDL_LOGICAL_PRESENTATION_STRETCH));
    REQUIRE(check(renderer, (SDL_FPoint){1.0f, 1.0f}));
    printf("%s: mixed radii, stroke, material, samplers, clipped alpha/state; 1 / 1.25 / 1.25x1.5 / logical OK\n",
           SDL_GetRendererName(renderer));
    result = EXIT_SUCCESS;

done:
    CleanupRoundClipTargets();
    CleanupRoundedCoverageCache();
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(mapped);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
