#include <uikit/app.h>
#include <uikit/canvas_painter_sdl.h>

#include <string.h>
#include "canvas_basic_scene.h"

typedef struct { int probe, painted; } CanvasProbe;

static int ProbePixel(SDL_Surface *shot, int x, int y, Uint8 r, Uint8 g, Uint8 b) {
    Uint8 actualR, actualG, actualB, a;
    return SDL_ReadSurfacePixel(shot, x * shot->w / 800, y * shot->h / 600,
                                &actualR, &actualG, &actualB, &a) &&
           actualR == r && actualG == g && actualB == b;
}

static int ProbeRenderer(SDL_Renderer *renderer) {
    SDL_Surface *shot = SDL_RenderReadPixels(renderer, NULL);
    if (!shot) return 0;
    int bright = 0;
    for (int y = 400; y < 450; ++y)
        for (int x = 50; x < 288; ++x)
            bright += ProbePixel(shot, x, y, 255, 255, 255);
    const int ok = ProbePixel(shot, 15, 15, 0, 0, 128) &&
                   ProbePixel(shot, 100, 100, 255, 0, 0) &&
                   ProbePixel(shot, 400, 250, 0, 255, 0) &&
                   ProbePixel(shot, 601, 270, 255, 255, 0) && bright > 100;
    const char *capture = SDL_getenv("MOCIDA_CANVAS_BASIC_PROBE_BMP");
    const int saved = !capture || SDL_SaveBMP(shot, capture);
    SDL_DestroySurface(shot);
    return ok && saved;
}

static void OnFrame(UICanvas* canvas, SDL_Renderer* renderer, void* userdata) {
    CanvasProbe *probe = (CanvasProbe *)userdata;
    const int painted = UICanvas_PaintSDL(canvas, CanvasBasicScene, NULL);
    if (probe->probe) {
        probe->painted = painted && ProbeRenderer(renderer);
        UIApp_CloseG();
    }
}

int main(int argc, char **argv) {
    const int probe = argc == 2 && strcmp(argv[1], "--probe") == 0;
    if (probe && !SDL_SetEnvironmentVariable(SDL_GetEnvironment(),
                                             "MOCIDA_WINDOW_HIDDEN", "1", true))
        return 1;
    UIApp* app = UIApp_Create("test_canvas_basic", 800, 600);
    if (!app) return 1;

    UICanvas* canvas = UICanvas_Create(800, 600);
    if (!canvas) { UIApp_Destroy(app); return 1; }
    CanvasProbe context = {probe, 0};
    UICanvas_OnFrame(canvas, OnFrame, &context);

    UIChildren* children = UIChildren_Create(1);
    if (!children) {
        UICanvas_Destroy(canvas);
        UIApp_Destroy(app);
        return 1;
    }
    UIChildren_Add(children, widgcs(canvas, 800.0f, 600.0f));
    UIApp_SetChildren(app, children);

    UIApp_ShowWindow(app);
    UIApp_Run(app);
    UIApp_Destroy(app);
    return probe && !context.painted;
}
