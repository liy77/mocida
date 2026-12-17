#ifndef MOCIDA_WIN32_ASSETS_H
#define MOCIDA_WIN32_ASSETS_H

#include <windows.h>
#include <uikit/native.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NativeAssets NativeAssets;
NativeAssets *mocida_win_load_assets(const UINativeView *view);
void mocida_win_drop_assets(NativeAssets *assets);
const wchar_t *mocida_win_family(NativeAssets *assets, int index);
int mocida_win_draw_image(NativeAssets *assets, int index, HDC dc, const RECT *area, UINT dpi);

#ifdef __cplusplus
}
#endif
#endif
