/* CPU coverage only for the physical-pixel corners. Central strips are
 * opaque GDI fills. The view owns the atlas; repaints use four tiny blits
 * and do not create font, path, bitmap or brush objects. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "win32_appearance.h"
#include <stdlib.h>
#include <string.h>

enum { MAX_CORNER = 64, COLS = 4, ROWS = 3, SLOTS = COLS * ROWS };

typedef struct {
    uint32_t color;
    int radius;
} Corner;

struct MocidaWinPaint {
    HDC source;
    HGDIOBJ previous;
    HBITMAP atlas;
    uint32_t *pixels;
    int cell, pitch;
    unsigned next;
    Corner corners[SLOTS];
};

COLORREF mocida_win_color(uint32_t rgb) {
    return RGB(rgb >> 16, rgb >> 8, rgb);
}

void mocida_win_paint_destroy(MocidaWinPaint *p) {
    if (!p) return;
    if (p->previous) SelectObject(p->source, p->previous);
    if (p->atlas) DeleteObject(p->atlas);
    if (p->source) DeleteDC(p->source);
    free(p);
}

MocidaWinPaint *mocida_win_paint_create(void) {
    MocidaWinPaint *p = (MocidaWinPaint *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->source = CreateCompatibleDC(NULL);
    if (!p->source) {
        free(p);
        return NULL;
    }
    return p;
}

static int atlas_reserve(MocidaWinPaint *p, int radius) {
    if (p->cell >= 2 * radius) return 1;
    /* No atlas until first paint. A 96-DPI view normally needs 48 KiB.
     * Grow only when crossing a scale tier, with a hard 768 KiB cap. */
    int cap = 16;
    while (cap < radius) cap *= 2;
    const int cell = cap * 2;
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = cell * COLS;
    info.bmiHeader.biHeight = -cell * ROWS;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP atlas = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!atlas || !bits) {
        if (atlas) DeleteObject(atlas);
        return 0;
    }
    HGDIOBJ previous = SelectObject(p->source, atlas);
    if (!previous || previous == HGDI_ERROR) {
        DeleteObject(atlas);
        return 0;
    }
    if (!p->previous) p->previous = previous;
    if (p->atlas) DeleteObject(p->atlas);
    p->atlas = atlas;
    p->pixels = (uint32_t *)bits;
    p->cell = cell;
    p->pitch = cell * COLS;
    p->next = 0;
    memset(p->corners, 0, sizeof(p->corners));
    return 1;
}

static uint32_t covered(uint32_t rgb, int samples) {
    uint32_t a = (uint32_t)((samples * 255 + 8) / 16);
    uint32_t r = ((((rgb >> 16) & 255) * a + 127) / 255) << 16;
    uint32_t g = ((((rgb >> 8) & 255) * a + 127) / 255) << 8;
    uint32_t b = (((rgb & 255) * a + 127) / 255);
    return (a << 24) | r | g | b;
}

static unsigned corner(MocidaWinPaint *p, int radius, uint32_t rgb) {
    for (unsigned i = 0; i < SLOTS; ++i)
        if (p->corners[i].radius == radius && p->corners[i].color == rgb) return i;
    unsigned slot = p->next++ % SLOTS;
    p->corners[slot].color = rgb;
    p->corners[slot].radius = radius;
    /* An evicted slot may still be referenced by a batched GDI call. */
    GdiFlush();
    const unsigned x0 = (slot % COLS) * p->cell, y0 = (slot / COLS) * p->cell;
    const int extent = radius * 8;
    for (int y = 0; y < radius; ++y) {
        for (int x = 0; x < radius; ++x) {
            int hits = 0;
            for (int sy = 1; sy < 8; sy += 2) {
                for (int sx = 1; sx < 8; sx += 2) {
                    int dx = extent - x * 8 - sx, dy = extent - y * 8 - sy;
                    hits += dx * dx + dy * dy <= extent * extent;
                }
            }
            uint32_t px = covered(rgb, hits);
            size_t row = (y0 + y) * p->pitch + x0;
            size_t mirror = (y0 + 2 * radius - 1 - y) * p->pitch + x0;
            p->pixels[row + x] = px;
            p->pixels[row + 2 * radius - 1 - x] = px;
            p->pixels[mirror + x] = px;
            p->pixels[mirror + 2 * radius - 1 - x] = px;
        }
    }
    return slot;
}

static void solid(HDC dc, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    RECT fill = {x, y, x + w, y + h};
    FillRect(dc, &fill, GetStockObject(DC_BRUSH));
}

void mocida_win_round_fill(MocidaWinPaint *p, HDC dc, RECT box, int radius, uint32_t rgb) {
    const int width = box.right - box.left, height = box.bottom - box.top;
    if (width <= 0 || height <= 0) return;
    if (radius > width / 2) radius = width / 2;
    if (radius > height / 2) radius = height / 2;
    if (radius > MAX_CORNER) radius = MAX_CORNER;
    const COLORREF before = SetDCBrushColor(dc, mocida_win_color(rgb));
    if (!p || radius <= 0 || !atlas_reserve(p, radius)) {
        solid(dc, box.left, box.top, width, height);
    } else {
        unsigned slot = corner(p, radius, rgb);
        int sx = (slot % COLS) * p->cell, sy = (slot / COLS) * p->cell;
        const BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        solid(dc, box.left + radius, box.top, width - radius * 2, height);
        solid(dc, box.left, box.top + radius, radius, height - radius * 2);
        solid(dc, box.right - radius, box.top + radius, radius, height - radius * 2);
        AlphaBlend(dc, box.left, box.top, radius, radius, p->source, sx, sy, radius, radius, blend);
        AlphaBlend(dc, box.right - radius, box.top, radius, radius, p->source, sx + radius, sy, radius, radius, blend);
        AlphaBlend(dc, box.left, box.bottom - radius, radius, radius, p->source, sx, sy + radius, radius, radius, blend);
        AlphaBlend(dc, box.right - radius, box.bottom - radius, radius, radius,
                   p->source, sx + radius, sy + radius, radius, radius, blend);
    }
    SetDCBrushColor(dc, before);
}
