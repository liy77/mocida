#ifndef MOCIDA_WIN32_APPEARANCE_H
#define MOCIDA_WIN32_APPEARANCE_H

#include <windows.h>
#include <stdint.h>

typedef struct MocidaWinPaint MocidaWinPaint;

/* One bounded corner atlas for the entire view. Rounded fill may omit the
 * atlas (square GDI fill) if the system temporarily runs out of GDI memory. */
MocidaWinPaint *mocida_win_paint_create(void);
void mocida_win_paint_destroy(MocidaWinPaint *paint);
void mocida_win_round_fill(MocidaWinPaint *paint, HDC dc, RECT box, int radius, uint32_t rgb);
COLORREF mocida_win_color(uint32_t rgb);

#endif
