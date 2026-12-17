/* Verify real WIC+GDI compositing in memory, not a desktop capture.
 * Includes different fits for one source and repeated draws after resize. */
#include "../src/native/win32_assets.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    return EXIT_FAILURE; \
} } while (0)

int main(int argc, char **argv) {
    CHECK(argc == 2);
    UINativeControl items[5] = {0};
    for (int i = 0; i < 5; ++i) {
        items[i].kind = UI_NATIVE_IMAGE;
        items[i].assetPath = argv[1]; /* 12x8 RGBA, transparent first pixel */
        items[i].imageFit = i;
    }
    UINativeView view = {0};
    view.count = 5;
    view.controls = items;
    NativeAssets *assets = mocida_win_load_assets(&view);
    CHECK(assets);
    HDC dc = CreateCompatibleDC(NULL);
    CHECK(dc);
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 32;
    info.bmiHeader.biHeight = -32;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    CHECK(dib && bits);
    HGDIOBJ previous = SelectObject(dc, dib);
    CHECK(previous);
    RECT box = {2, 2, 26, 26};
    const COLORREF black = RGB(0, 0, 0);
    for (int fit = 0; fit < 5; ++fit) {
        CHECK(PatBlt(dc, 0, 0, 32, 32, BLACKNESS));
        CHECK(mocida_win_draw_image(assets, fit, dc, &box, 96));
        CHECK(GetPixel(dc, 1, 1) == black && GetPixel(dc, 26, 26) == black);
        switch (fit) {
        case UI_NATIVE_FIT_INTRINSIC:
            CHECK(GetPixel(dc, 2, 2) == black); /* alpha = 0 */
            CHECK(GetPixel(dc, 13, 2) == RGB(85, 86, 5));
            CHECK(GetPixel(dc, 14, 2) == black);
            break;
        case UI_NATIVE_FIT_CENTER:
            CHECK(GetPixel(dc, 19, 10) == RGB(85, 86, 5));
            CHECK(GetPixel(dc, 19, 9) == black);
            break;
        case UI_NATIVE_FIT_CONTAIN:
            CHECK(GetPixel(dc, 25, 5) == black && GetPixel(dc, 25, 6) != black);
            CHECK(GetPixel(dc, 25, 21) != black && GetPixel(dc, 25, 22) == black);
            break;
        case UI_NATIVE_FIT_COVER:
            CHECK(GetPixel(dc, 2, 2) != black && GetPixel(dc, 25, 25) != black);
            break;
        case UI_NATIVE_FIT_STRETCH:
            CHECK(GetPixel(dc, 2, 2) == black && GetPixel(dc, 25, 25) != black);
            break;
        }
    }
    /* Alternate two genuinely different downsampling keys, then simulate a
     * DPI change. No GDI handle is allowed to leak between iterations. */
    DWORD baseline = 0;
    for (int i = 0; i < 100; ++i) {
        RECT a = {2, 2, 11, 10}, b = {4, 4, 9, 8};
        CHECK(mocida_win_draw_image(assets, UI_NATIVE_FIT_CONTAIN, dc, &a, 96));
        CHECK(mocida_win_draw_image(assets, UI_NATIVE_FIT_COVER, dc, &b, 96));
        CHECK(mocida_win_draw_image(assets, UI_NATIVE_FIT_CENTER, dc, &box, 192));
        if (!i) baseline = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    }
    CHECK(baseline && GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) == baseline);
    SelectObject(dc, previous);
    DeleteObject(dib);
    DeleteDC(dc);
    mocida_win_drop_assets(assets);
    puts("Win32 image bounds, alpha, crop, DPI and handle stability passed");
    return EXIT_SUCCESS;
}
