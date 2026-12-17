/* End-to-end SDL rounded-shape fixture with opt-in timing and PNG capture.
 * Build through the C toolkit's test target. Example:
 *   test_rounded_frame_bench direct3d12 240 rounded.png
 * The driver is required, not a preference result. Timing is elapsed CPU-side
 * time in UIWindow_Render, including present, not hardware GPU timestamps. */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <uikit/app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WIDTH = 800, HEIGHT = 500, WARMUP = 48, MAX_SAMPLES = 600 };

static UIWidget* rectangle(UIColor color, float x, float y, float width, float height, float radius) {
    UIRectangle* control = UIRectangle_Create();
    if (!control) return NULL;
    UIRectangle_SetColor(control, color);
    UIRectangle_SetRadius(control, radius);
    UIWidget* widget = widgcs(control, width, height);
    if (widget) UIWidget_SetPosition(widget, x, y);
    return widget;
}

static UIChildren* fixture(void) {
    UIChildren* children = UIChildren_Create(10);
    if (!children) return NULL;
    UIWidget* uniform = rectangle((UIColor){53, 201, 172, 0.60f}, 28.25f, 30.50f, 172, 112, 30);
    UIWidget* mixed = rectangle((UIColor){248, 119, 104, 0.60f}, 226.25f, 30.50f, 196, 112, 0);
    UIRectangle* large_control = UIRectangle_Create();
    if (!uniform || !mixed || !large_control) return NULL;
    UIRectangle_SetCornerRadii((UIRectangle*)mixed->data, 36, 6, 26, 16);
    UIRectangle_SetColor(large_control, (UIColor){127, 153, 250, 0.60f});
    UIRectangle_SetCornerRadii(large_control, 52, 6, 36, 14);
    UIWidget* large = widgcs(large_control, 744, 120);
    if (!large) return NULL;
    UIWidget_SetPosition(large, 28.25f, 172.50f);

    UIStack* clip = UIStack_Create(UI_STACK_VERTICAL);
    UIWidget* inside = rectangle((UIColor){209, 222, 240, 1}, 0, 0, 312, 40, 0);
    UIWidget* bar = rectangle((UIColor){38, 108, 181, 1}, 0, 0, 312, 42, 0);
    UIWidget* tail = rectangle((UIColor){209, 222, 240, 1}, 0, 0, 312, 52, 0);
    if (!clip || !inside || !bar || !tail) return NULL;
    UIStack_SetSpacing(clip, 0);
    UIStack_AddItem(clip, inside);
    UIStack_AddItem(clip, bar);
    UIStack_AddItem(clip, tail);
    UIWidget* clip_widget = widgcs(clip, 312, 112);
    if (!clip_widget) return NULL;
    UIWidget_SetPosition(clip_widget, 460.25f, 30.50f);
    UIWidget_SetOverflowClip(clip_widget, 1, 28);

    /* Give the glass edge something contrasting to sample. */
    UIWidget* beneath = rectangle((UIColor){204, 70, 144, 1}, 110, 352, 326, 18, 9);
    UIGlass* glass = UIGlass_Create(UI_BACKDROP_LIQUID_GLASS);
    UIGlass* metal = UIGlass_Create(UI_BACKDROP_LIQUID_METAL);
    if (!beneath || !glass || !metal) return NULL;
    UIGlass_SetRadius(glass, 29);
    UIGlass_SetTint(glass, (UIColor){56, 94, 173, 1});
    UIGlass_SetTintOpacity(glass, 0.55f);
    UIGlass_SetBlur(glass, 8);
    UIGlass_SetRefraction(glass, 0.66f);
    UIGlass_SetNoise(glass, 0);
    UIGlass_SetRadius(metal, 29);
    UIGlass_SetTint(metal, (UIColor){134, 160, 236, 1});
    UIGlass_SetTintOpacity(metal, 0.60f);
    UIWidget* glass_widget = widgcs(glass, 352, 118);
    UIWidget* metal_widget = widgcs(metal, 352, 118);
    if (!glass_widget || !metal_widget) return NULL;
    UIWidget_SetPosition(glass_widget, 28.25f, 326.50f);
    UIWidget_SetPosition(metal_widget, 420.25f, 326.50f);

    UIChildren_Add(children, uniform);
    UIChildren_Add(children, mixed);
    UIChildren_Add(children, clip_widget);
    UIChildren_Add(children, large);
    UIChildren_Add(children, beneath);
    UIChildren_Add(children, glass_widget);
    UIChildren_Add(children, metal_widget);
    return children;
}

static int by_duration(const void* a, const void* b) {
    const double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

int main(int argc, char** argv) {
    const char* requested = argc > 1 ? argv[1] : NULL;
    int samples = argc > 2 ? atoi(argv[2]) : 120;
    if (argc > 4 || samples < 4 || samples > MAX_SAMPLES) {
        fputs("usage: test_rounded_frame_bench [renderer] [4..600 frames] [output.png]\n", stderr);
        return EXIT_FAILURE;
    }
    /* Explicitly hidden and unthrottled; never capture unrelated windows. */
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_WINDOW_HIDDEN", "1", 1);
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_VSYNC", "0", 1);
    if (requested) SDL_SetHint(SDL_HINT_RENDER_DRIVER, requested);
    UIApp* app = UIApp_Create("Mocida rounded-frame benchmark", WIDTH, HEIGHT);
    if (!app || !app->window || !app->window->sdlRenderer) return EXIT_FAILURE;
    const char* actual = SDL_GetRendererName(app->window->sdlRenderer);
    int code = EXIT_FAILURE;
    if (!actual || (requested && strcmp(actual, requested) != 0)) {
        fprintf(stderr, "Expected renderer %s, got %s\n", requested ? requested : "(any)",
                actual ? actual : "(none)");
        goto done;
    }
    if (!(SDL_GetWindowFlags(app->window->sdlWindow) & SDL_WINDOW_HIDDEN)) {
        fputs("Benchmark expected a hidden fixture window.\n", stderr);
        goto done;
    }
    UIChildren* scene = fixture();
    if (!scene) goto done;
    UIApp_SetBackgroundColor(app, (UIColor){15, 23, 35, 1});
    UIApp_SetAAMode(app, UI_AA_COVERAGE);
    UIApp_SetChildren(app, scene);

    const double ms_per_tick = 1000.0 / (double)SDL_GetPerformanceFrequency();
    double msec[MAX_SAMPLES];
    for (int i = -WARMUP; i < samples; ++i) {
        SDL_PumpEvents();
        const Uint64 begin = SDL_GetPerformanceCounter();
        if (UIWindow_Render(app->window) != 0) goto done;
        if (i >= 0) msec[i] = (double)(SDL_GetPerformanceCounter() - begin) * ms_per_tick;
    }
    if (argc > 3) {
        UIWindow_RequestShot(argv[3]);
        if (UIWindow_Render(app->window) != 0) goto done;
        FILE* shot = fopen(argv[3], "rb");
        if (!shot) {
            fputs("Requested snapshot was not written.\n", stderr);
            goto done;
        }
        fclose(shot);
    }
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(app->window->sdlWindow, &pw, &ph);
    qsort(msec, samples, sizeof(double), by_duration);
    printf("renderer=%s logical=%dx%d drawable=%dx%d mode=coverage samples=%d p50=%.4f p95=%.4f ms\n",
           actual, WIDTH, HEIGHT, pw, ph, samples,
           0.5 * (msec[(samples - 1) / 2] + msec[samples / 2]), msec[(samples * 95 - 1) / 100]);
    code = EXIT_SUCCESS;
done:
    UIApp_Destroy(app);
    return code;
}
