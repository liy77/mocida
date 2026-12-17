/* Raster regression without opening a window or requiring a display driver.
 * Exercise the same clipped mesh as the SDL host. The CPU renderer can
 * truncate textured quad edges into separate blits and leave visible gaps. */
#include <SDL3/SDL.h>
#include <uikit/color.h>
#include <stdio.h>
#include <stdlib.h>

/* No application draw batch in this standalone software renderer. */
static void FlushRenderBatch(SDL_Renderer* r) { (void)r; }
#include "../src/uikit/window_material.inc"

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "line %d: %s: %s\n", __LINE__, #x, SDL_GetError()); \
        goto done; \
    } \
} while (0)

static uint32_t pixel(SDL_Surface* s, int x, int y) {
    Uint8 r, g, b, a;
    if (!SDL_ReadSurfacePixel(s, x, y, &r, &g, &b, &a)) return 0;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

int main(void) {
    int result = EXIT_FAILURE;
    SDL_Renderer* r = NULL;
    SDL_Texture* tex = NULL;
    SDL_Surface* surf = SDL_CreateSurface(256, 190, SDL_PIXELFORMAT_RGBA32);
    CHECK(surf);
    r = SDL_CreateSoftwareRenderer(surf);
    CHECK(r);
    SDL_FRect lens = { 16, 13, 216, 120 };
    tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 128, 128);
    CHECK(tex);
    CHECK(SDL_SetRenderTarget(r, tex));
    CHECK(SDL_SetRenderDrawColor(r, 30, 99, 141, 255));
    CHECK(SDL_RenderClear(r));
    CHECK(SDL_SetRenderTarget(r, NULL));
    for (int mode = 0; mode < 4; ++mode) {
        CHECK(SDL_SetRenderDrawColor(r, 17, 19, 25, 255));
        CHECK(SDL_RenderClear(r));
        if (mode == 0) {
            CHECK(DrawMaterialMesh(r, lens, 38, NULL, 0, UIMATERIAL_LIQUID_GLASS,
                                   (UIColor){ 28, 52, 76, 0.8f }));
        } else if (mode == 1) {
            CHECK(DrawMaterialMesh(r, lens, 56, NULL, 0, UIMATERIAL_LIQUID_METAL,
                                   (UIColor){ 131, 186, 215, 1.0f }));
        } else if (mode == 2) {
            CHECK(DrawMaterialMesh(r, lens, 35, tex, 0.9f, 0, UI_COLOR_WHITE));
        } else {
            SDL_FColor stops[] = { { 0.25f, 0.5f, 0.55f, 1.0f }, { 0.97f, 0.5f, 0.2f, 1.0f } };
            CHECK(DrawSurfaceMesh(r, lens, 60, NULL, 0, 0, UI_COLOR_WHITE, stops, 2));
        }
        CHECK(SDL_RenderPresent(r));
        CHECK(pixel(surf, 17, 14) == 0x111319u);
        CHECK(pixel(surf, 230, 131) == 0x111319u);
        CHECK(pixel(surf, 80, 18) != 0x111319u);
        for (int y = 22; y < 124; ++y) {
            for (int x = 72; x < 167; ++x) {
                const uint32_t rgb = pixel(surf, x, y);
                CHECK(rgb != 0 && rgb != 0x111319u);
            }
        }
    }
    result = EXIT_SUCCESS;
done:
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(r);
    SDL_DestroySurface(surf);
    return result;
}
