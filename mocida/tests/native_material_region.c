#include <stdio.h>
#include "../src/native/material_region.h"
#include <uikit/material_metal.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; } } while (0)

static uint32_t stripes(void *unused, float x, float y) {
    (void)unused; (void)y;
    return ((int)(x / 3) & 1) ? 0xf0f4f8u : 0x243448u;
}

int main(void) {
    UINativeControl gradient = {0};
    gradient.kind = UI_NATIVE_RECTANGLE;
    gradient.width = 100;
    gradient.height = 40;
    gradient.textColor = 0x80ff0000u;
    gradient.value = (int32_t)0xff0000ffu;
    gradient.imageFit = UI_NATIVE_FILL_HORIZONTAL;
    gradient.minimum = 8;
    gradient.maximum = 16;
    gradient.bold = (int32_t)0xff00ff00u;
    int w, h;
    uint32_t *pixels = mocida_native_shape_pixels(&gradient, 1, &w, &h);
    CHECK(pixels && w == 100 && h == 40);
    CHECK(!pixels[0] && pixels[50] == 0xff00ff00u);
    CHECK((pixels[2010] >> 24) < (pixels[2090] >> 24));
    CHECK((pixels[2010] & 255) < (pixels[2090] & 255));
    CHECK(((pixels[2010] >> 16) & 255) <= (pixels[2010] >> 24));
    free(pixels);
    for (int mode = UI_NATIVE_FILL_VERTICAL; mode <= UI_NATIVE_FILL_CONIC; ++mode) {
        gradient.imageFit = mode;
        pixels = mocida_native_shape_pixels(&gradient, 2, &w, &h);
        CHECK(pixels && w == 200 && h == 80 && !pixels[0]);
        CHECK(pixels[12 * w + 30] != pixels[40 * w + 120]);
        free(pixels);
    }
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
        CHECK(mocida_native_region_raw_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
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
    CHECK(mocida_native_region_raw_tile(&tile, &box, &view, 10, 9, 160, 100, 1, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.pixels[50 * 160 + 80] != alloy[3]);
    const float motion=((pointer.u-.5f)*2.8f+(pointer.v-.5f)*1.7f)*pointer.strength;
    UIMetalState moved=UIMetal_Make(10,9,160,100,22,UIMetal_Preset(UI_METAL_ROSE).tint,
                                    1.2f+roundf(motion*48.f)/48.f,0,UI_METAL_ROSE);
    UIMetalNoiseCache reference={0};
    for (int y=6; y<96; y+=7) for (int x=23;x<137;x+=5) {
        CHECK(tile.pixels[y*160+x]==(0xff000000u|UIMetal_Sample(&moved,&reference,x+.5f,y+.5f)));
    }
    MocidaRegionCache smooth = {0};
    CHECK(mocida_native_region_tile(&smooth, &box, &view, 10,9,160,100,1,0,pointer,stripes,NULL,1));
    int changed=0;
    for (int i=0;i<16000;i++) {
        CHECK((smooth.pixels[i]>>24)==(tile.pixels[i]>>24));
        changed+=smooth.pixels[i]!=tile.pixels[i];
    }
    CHECK(changed>0 && changed<8000);
    mocida_native_region_drop(&smooth);
    uint64_t samePose=tile.revision;
    CHECK(mocida_native_region_raw_tile(&tile, &box, &view, 10,9,160,100,1,0,pointer,stripes,NULL,1));
    CHECK(tile.revision==samePose);
    CHECK(mocida_native_region_tile(&tile, &box, &view, 10, 9, 800, 530, 2, 0,
        pointer, stripes, NULL, 1));
    CHECK(tile.width * tile.height <= 98304);
    mocida_native_region_drop(&tile);
    CHECK(tile.pixels == NULL);
    /* The renderer hashes only relevant authored geometry and color. */
    UINativeControl authored[3] = {
        {.kind = UI_NATIVE_RECTANGLE, .x = 20, .y = 10, .width = 110, .height = 70, .textColor = 0xff24528cu},
        {.kind = UI_NATIVE_RECTANGLE, .x = 33, .y = 15, .width = 12, .height = 60, .textColor = 0xfff5c577u},
        {.x = 30, .y = 20, .width = 80, .height = 60},
    };
    style = (UINativeRegionStyle){UI_NATIVE_MATERIAL_GLASS, 0, 14, 0, 0, 1, 0, 0};
    CHECK(UINative_InitMaterialRegion(&authored[2], &style));
    view.controls = authored;
    view.count = 3;
    MocidaRegionWindowSource backdrop;
    CHECK(mocida_native_valid_region_underlay(&view, 2));
    uint64_t key = mocida_native_region_window_source(&backdrop, &view, 2, 200, 130);
    CHECK(backdrop.shapeCount == 2);
    CHECK(mocida_native_region_window(&backdrop, 40, 40) == 0xf5c577u);
    CHECK(mocida_native_region_window(&backdrop, 50, 40) == 0x24528cu);
    authored[1].textColor = 0xffabc0ddu;
    CHECK(key != mocida_native_region_window_source(&backdrop, &view, 2, 200, 130));
    CHECK(mocida_native_region_window(&backdrop, 40, 40) == 0xabc0ddu);
    /* A wide editor must never stretch a small preview tile at fractional DPI. */
    UINativeControl editor = {.kind = UI_NATIVE_INPUT, .width = 492, .height = 40};
    for (int quarter = 4; quarter <= 8; ++quarter) {
        int w = 123 * quarter, h = 10 * quarter, fractional = 0;
        CHECK(mocida_native_control_glass(&tile, &editor, w, h, quarter / 4.f, 0, &backdrop, key));
        CHECK(tile.width == w && tile.height == h);
        for (int y = 0; y < h / 2; ++y) for (int x = 0; x < h / 2; ++x) {
            unsigned a = tile.pixels[y*w+x] >> 24;
            CHECK(a == (tile.pixels[y*w + w-1-x] >> 24));
            fractional += a > 0 && a < 255;
        }
        CHECK(fractional >= 8);
        const uint64_t rev = tile.revision;
        CHECK(mocida_native_control_glass(&tile, &editor, w, h, quarter / 4.f, 0, &backdrop, key));
        CHECK(tile.revision == rev);
        CHECK(mocida_native_control_glass(&tile, &editor, w, h, quarter / 4.f, 1, &backdrop, key));
        CHECK(tile.revision == rev + 1 && tile.pixels[w/2] == 0xff519effu);
    }
    mocida_native_region_drop(&tile);
    const UINativeControl glass = authored[2];
    authored[2] = authored[1];
    authored[1] = glass;
    CHECK(!mocida_native_valid_region_underlay(&view, 1));
    printf("clear glass keeps 6720 center pixels, warps %d rim pixels; four Rune presets and cached pointer verified\n", rimChanges);
    return 0;
}
