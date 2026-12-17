/* Force a fixed scene through UIWindow_Render. Times include present.
 * Run MOCIDA_WINDOW_HIDDEN=1 MOCIDA_VSYNC=0 with the same SDL driver,
 * app dimensions and hardware on both revisions. Do not compare samples
 * across runs on different systems or with different renderers. */
#include <uikit/app.h>
#include <stdlib.h>
#include <stdio.h>

enum { WARMUP = 16, SAMPLES = 160 };
static int by_duration(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

int main(void) {
    UIApp* app = UIApp_Create("Mocida materials benchmark", 800, 500);
    if (!app) return 1;
    UIChildren* children = UIChildren_Create(20);
    if (!children) {
        UIApp_Destroy(app);
        return 2;
    }
    for (int i = 0; i < 6; ++i) {
        UIRectangle* disk = UIRectangle_Create();
        UIRectangle_SetColor(disk, (UIColor){ 110, 80 + i * 25, 220, 1.0f });
        UIRectangle_SetRadius(disk, 50.0f);
        UIWidget* color = widgcs(disk, 100.0f, 100.0f);
        UIWidget_SetPosition(color, 58.0f + (i % 3) * 250.0f, 62.0f + (i / 3) * 220.0f);
        UIChildren_Add(children, color);
        UIGlass* glass = UIGlass_Create(UI_BACKDROP_LIQUID_GLASS);
        UIGlass_SetBlur(glass, 12.0f);
        UIGlass_SetRadius(glass, 22.0f);
        UIWidget* card = widgcs(glass, 232.0f, 160.0f);
        UIWidget_SetPosition(card, 30.0f + (i % 3) * 250.0f, 32.0f + (i / 3) * 220.0f);
        UIChildren_Add(children, card);
    }
    UIApp_SetChildren(app, children);
    UIApp_ShowWindow(app);
    double ms[SAMPLES];
    const double factor = 1000.0 / (double)SDL_GetPerformanceFrequency();
    for (int i = -WARMUP; i < SAMPLES; ++i) {
        SDL_PumpEvents();
        const Uint64 t = SDL_GetPerformanceCounter();
        if (UIWindow_Render(app->window) != 0) {
            UIApp_Destroy(app);
            return 3;
        }
        if (i >= 0) ms[i] = (double)(SDL_GetPerformanceCounter() - t) * factor;
    }
    qsort(ms, SAMPLES, sizeof(ms[0]), by_duration);
    printf("renderer=%s samples=%d p50=%.4f p95=%.4f ms\n",
           SDL_GetRendererName(app->window->sdlRenderer), SAMPLES,
           ms[SAMPLES / 2], ms[SAMPLES * 95 / 100]);
    UIApp_Destroy(app);
    return 0;
}
