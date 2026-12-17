/* An anchored child of a rounded Stack must paint once, through the mask.
 * Run behind an actual hidden SDL renderer: test_rounded_anchor direct3d12. */
#include <uikit/app.h>
#include <uikit/canvas.h>
#include <stdio.h>
#include <string.h>

enum { WIDTH = 320, HEIGHT = 220 };

typedef struct Probe {
    int frames, ruleVisible;
    UIWidget* item;
    SDL_Surface* pixels;
} Probe;

static void drawAnchor(UICanvas* canvas, SDL_Renderer* renderer, void* context) {
    (void)renderer;
    Probe* probe = context;
    ++probe->frames;
    probe->ruleVisible += probe->item && probe->item->alignment != NULL;
    UICanvas_SetFillColor(canvas, UI_COLOR_RED);
    UICanvas_FillRect(canvas, 0, 0, 24, 24);
}

static void readFrame(UICanvas* canvas, SDL_Renderer* renderer, void* context) {
    (void)canvas;
    Probe* probe = context;
    SDL_DestroySurface(probe->pixels);
    probe->pixels = SDL_RenderReadPixels(renderer, NULL);
}

static int rgb(SDL_Surface* surface, int x, int y) {
    Uint8 r, g, b;
    if (!SDL_ReadSurfacePixel(surface, x * surface->w / WIDTH, y * surface->h / HEIGHT,
                              &r, &g, &b, NULL)) return -1;
    return ((int)r << 16) | ((int)g << 8) | b;
}

int main(int argc, char** argv) {
    const char* required = argc == 2 ? argv[1] : NULL;
    if (argc > 2) return 2;
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_WINDOW_HIDDEN", "1", true);
    if (required) SDL_SetHint(SDL_HINT_RENDER_DRIVER, required);
    UIApp* app = UIApp_Create("Rounded anchored-child regression", WIDTH, HEIGHT);
    if (!app || !app->window || !app->window->sdlRenderer) return 1;
    int result = 1;
    const char* backend = SDL_GetRendererName(app->window->sdlRenderer);
    Probe probe = {0};
    if (!backend || (required && strcmp(required, backend))) goto done;
    if (!(SDL_GetWindowFlags(app->window->sdlWindow) & SDL_WINDOW_HIDDEN)) goto done;

    UIStack* stack = UIStack_Create(UI_STACK_VERTICAL);
    UICanvas* red = UICanvas_Create(24, 24);
    UICanvas* capture = UICanvas_Create(1, 1);
    UIChildren* root = UIChildren_Create(2);
    if (!stack || !red || !capture || !root) goto done;
    UICanvas_OnFrame(red, drawAnchor, &probe);
    UICanvas_OnFrame(capture, readFrame, &probe);
    UIWidget* item = UICanvas_ToWidget(red);
    UIWidget* panel = widgcs(stack, 120, 90);
    UIWidget* sentinel = UICanvas_ToWidget(capture);
    if (!item || !panel || !sentinel) goto done;
    probe.item = item;
    UIStack_AddItem(stack, item);
    UIWidget_SetParent(item, panel);
    UIWidget_SetPosition(panel, 100, 90);
    UIWidget_SetAlignmentByParent(item, UI_ALIGN_V_TOP, UI_ALIGN_H_LEFT);
    UIWidget_SetOverflowClip(panel, 1, 24);
    UIChildren_Add(root, panel);
    UIWidget_SetZIndex(sentinel, 99);
    UIChildren_Add(root, sentinel);
    UIApp_SetChildren(app, root);
    UIApp_SetBackgroundColor(app, (UIColor){15, 23, 35, 1.0f});
    UIApp_SetAAMode(app, UI_AA_COVERAGE);
    if (UIWindow_Render(app->window) != 0) goto done;
    if (!probe.pixels) goto done;

    const int outside = rgb(probe.pixels, 101, 91);
    const int inside = rgb(probe.pixels, 120, 110);
    const int expected = probe.frames == 1 && probe.ruleVisible == 1 &&
                         outside == 0x0f1723 && inside == 0xff0000
                         && item->x == 100.0f && item->y == 90.0f && item->alignment != NULL;
    printf("%s: anchor paints=%d outside=#%06x inside=#%06x x=%.2f y=%.2f\n",
           backend, probe.frames, outside, inside, item->x, item->y);
    result = !expected;
done:
    SDL_DestroySurface(probe.pixels);
    UIApp_Destroy(app);
    return result;
}
