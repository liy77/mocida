#include <stdio.h>
#include "../src/native/material_region.h"
#include <uikit/material_metal.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (0)

static uint32_t stripes(void *unused, float x, float y) {
    (void)unused; (void)y;
    return ((int)(x / 3) & 1) ? 0xf0f4f8u : 0x243448u;
}

int main(void) {
    UINativeView view = {0};
    UINativeControl box = {0};
    box.width = 160;
    box.height = 100;
    UINativeRegionStyle style = {UI_NATIVE_MATERIAL_GLASS, 0, 22, 0, 0, 1, 0, 0};
    MocidaRegionCache tile = {0};
    UIMaterialPointer pointer = {0};
    CHECK(UINative_InitMaterialRegion(&box, &style));
    CHECK(mocida_native_valid_region(&box));
    CHECK(!mocida_native_region_hit(&box, 0, 0));
    CHECK(mocida_native_region_hit(&box, 80, 50));
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.width == 160 && tile.height == 100);
    CHECK(tile.pixels[0] == 0);
    int rimChanges = 0;
    for (int y = 22; y < 78; ++y) {
        for (int x = 0; x < 160; ++x) {
            const uint32_t straight = 0xff000000u | stripes(NULL, 10 + x + 0.5f, 0);
            if (x >= 20 && x < 140) CHECK(tile.pixels[y * 160 + x] == straight);
            else if (tile.pixels[y * 160 + x] != straight) ++rimChanges;
        }
    }
    CHECK(rimChanges > 0);
    style.blur = 3;
    CHECK(UINative_InitMaterialRegion(&box, &style));
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.pixels[50 * 160 + 80] == tile.pixels[50 * 160 + 83]); /* frost softens alternating detail */
    CHECK(tile.pixels[50 * 160 + 80] != (0xff000000u | stripes(NULL, 90.5f, 0)));
    const uint64_t stable = tile.revision;
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.revision == stable);
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 1,
        pointer, stripes, NULL, 1));
    CHECK(tile.pixels[50 * 160 + 80] == (0xff000000u | UIAppearance_GetPalette(0).paper));
    CHECK(!UINative_InitMaterialRegion(&box, &(UINativeRegionStyle){
        UI_NATIVE_MATERIAL_METAL, 0, 20, 1, 1, 0, UI_NATIVE_ALLOY_CHROME, 1}));
    style = (UINativeRegionStyle){UI_NATIVE_MATERIAL_METAL, 0, 22, 0, 1, 0, 0, 1};
    uint32_t alloy[4];
    for (int i = 0; i < 4; ++i) {
        style.alloy = i;
        CHECK(UINative_InitMaterialRegion(&box, &style));
        CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
            pointer, stripes, NULL, 1));
        alloy[i] = tile.pixels[50 * 160 + 80];
        UIMetalNoiseCache noise = {0};
        UIMetalState metal = UIMetal_Make(10, 9, 160, 100, 22, UIMetal_Preset((UIMetalPreset)i).tint,
            1.2f, 0, (UIMetalPreset)i);
        CHECK(alloy[i] == (0xff000000u | UIMetal_Sample(&metal, &noise, 80.5f, 50.5f)));
        for (int j = 0; j < i; ++j) CHECK(alloy[j] != alloy[i]);
    }
    CHECK(mocida_native_region_light(&pointer, 0.125f, 0.25f, 0.75f));
    CHECK(!mocida_native_region_light(&pointer, 0.126f, 0.25f, 0.75f));
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.pixels[50 * 160 + 80] != alloy[3]);
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 800, 530, 2, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.width * tile.height <= 98304);
    mocida_native_region_drop(&tile);
    CHECK(tile.pixels == NULL);
    printf("clear glass keeps 6720 center pixels, warps %d rim pixels; four Rune presets and cached pointer verified\n", rimChanges);
    return 0;
}
