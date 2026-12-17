/* Real SDL input-to-material regression. Usage: test_material_pointer_events direct3d12 */
#include <uikit/app.h>
#include <uikit/appearance.h>
#include <uikit/canvas.h>
#include <uikit/glass.h>
#include <stdio.h>
#include <string.h>

enum { WIDTH = 420, HEIGHT = 240 };
extern void HandleEvent(UIApp* app, SDL_Event* event);

static void read_frame(UICanvas* canvas, SDL_Renderer* renderer, void* ptr) {
    (void)canvas;
    SDL_Surface** frame = (SDL_Surface**)ptr;
    SDL_DestroySurface(*frame);
    *frame = SDL_RenderReadPixels(renderer, NULL);
}
static void pointer(UIApp* app, Uint32 kind, float x, float y) {
    SDL_Event event = {0};
    event.type = kind;
    if (kind == SDL_EVENT_MOUSE_MOTION) {
        event.motion.x = x;
        event.motion.y = y;
    } else {
        event.button.x = x;
        event.button.y = y;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.down = kind == SDL_EVENT_MOUSE_BUTTON_DOWN;
    }
    HandleEvent(app, &event);
}
static unsigned pixel(SDL_Surface* f, int x, int y) {
    Uint8 r = 0, g = 0, b = 0;
    SDL_ReadSurfacePixel(f, x * f->w / WIDTH, y * f->h / HEIGHT, &r, &g, &b, NULL);
    return (unsigned)r + g + b;
}
static unsigned energy(SDL_Surface* f, int x, int y) {
    unsigned result = 0;
    for (int j = -4; j <= 4; j += 2)
        for (int i = -4; i <= 4; i += 2) result += pixel(f, x + i, y + j);
    return result;
}
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "line %d: %s (%s)\n", __LINE__, #e, SDL_GetError()); goto done; } } while (0)

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_WINDOW_HIDDEN", "1", true);
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MOCIDA_REQUIRE_RENDERER", argv[1], true);
    UIApp* app = UIApp_Create("Pointer material regression", WIDTH, HEIGHT);
    if (!app || !app->window) return 1;
    SDL_Surface* pixels = NULL;
    int result = 1;
    const char* actual = SDL_GetRendererName(app->window->sdlRenderer);
    CHECK(actual && !strcmp(actual, argv[1]));
    CHECK(SDL_GetWindowFlags(app->window->sdlWindow) & SDL_WINDOW_HIDDEN);
    UIChildren* root = UIChildren_Create(3);
    UIGlass* metal = UIGlass_Create(UI_BACKDROP_LIQUID_METAL);
    UIGlass* glass = UIGlass_Create(UI_BACKDROP_LIQUID_GLASS);
    UICanvas* capture = UICanvas_Create(1, 1);
    CHECK(root && metal && glass && capture);
    UIGlass_SetPointerLight(metal, 1);
    UIGlass_SetPointerLight(glass, 1);
    UIGlass_SetRadius(metal, 21);
    UIGlass_SetRadius(glass, 21);
    UIGlass_SetTint(metal, (UIColor){90, 112, 136, 1.0f});
    UIGlass_SetTint(glass, (UIColor){55, 95, 118, 1.0f});
    UIGlass_SetTintOpacity(glass, 0.64f);
    UIGlass_SetBlur(glass, 0);
    UIGlass_SetNoise(glass, 0);
    UIWidget* a = widgcs(metal, 174, 114);
    UIWidget* b = widgcs(glass, 174, 114);
    UIWidget* c = UICanvas_ToWidget(capture);
    CHECK(a && b && c);
    UIWidget_SetPosition(a, 24, 44);
    UIWidget_SetPosition(b, 224, 44);
    UIWidget_SetZIndex(c, 99);
    UICanvas_OnFrame(capture, read_frame, &pixels);
    CHECK(UIChildren_Add(root, a) && UIChildren_Add(root, b) && UIChildren_Add(root, c));
    UIApp_SetChildren(app, root);
    UIApp_SetBackgroundColor(app, (UIColor){15, 23, 35, 1.0f});
    UIGlass_SetGlobalEnabled(1);
    CHECK(UIWindow_Render(app->window) == 0 && pixels);
    pointer(app, SDL_EVENT_MOUSE_MOTION, 56, 101);
    CHECK(UIWindow_Render(app->window) == 0 && pixels && metal->light.strength > 0.0f);
    const unsigned metalLeft = energy(pixels, 56, 101);
    pointer(app, SDL_EVENT_MOUSE_MOTION, 164, 101);
    CHECK(UIWindow_Render(app->window) == 0 && pixels && metal->light.u > 0.7f);
    const unsigned metalRight = energy(pixels, 56, 101);
    CHECK(metalLeft > metalRight + 100 || metalRight > metalLeft + 100);
    pointer(app, SDL_EVENT_MOUSE_MOTION, 252, 101);
    CHECK(UIWindow_Render(app->window) == 0 && pixels && glass->light.strength > 0.0f);
    const unsigned glassLeft = energy(pixels, 252, 101);
    pointer(app, SDL_EVENT_MOUSE_MOTION, 365, 101);
    CHECK(UIWindow_Render(app->window) == 0 && pixels && glass->light.u > 0.7f);
    CHECK(glassLeft > energy(pixels, 252, 101) + 250);

    pointer(app, SDL_EVENT_MOUSE_BUTTON_DOWN, 70, 101);
    pointer(app, SDL_EVENT_MOUSE_MOTION, 320, 115);
    CHECK(metal->lightCaptured && metal->light.u == 1.0f && glass->light.strength == 0.0f);
    pointer(app, SDL_EVENT_MOUSE_BUTTON_UP, 320, 115);
    CHECK(!metal->lightCaptured && metal->light.strength == 0.0f && glass->light.strength > 0.0f);
    pointer(app, SDL_EVENT_WINDOW_FOCUS_LOST, 0, 0);
    CHECK(metal->light.strength == 0.0f && glass->light.strength == 0.0f);

    UIGlass_SetGlobalEnabled(0);
    CHECK(UIWindow_Render(app->window) == 0 && pixels);
    const unsigned reduced = energy(pixels, 252, 101);
    pointer(app, SDL_EVENT_MOUSE_MOTION, 252, 101);
    CHECK(UIWindow_Render(app->window) == 0 && pixels);
    CHECK(energy(pixels, 252, 101) == reduced);
    /* The explicit portable backdrop never becomes the system material,
       even with authored alpha and the system-control appearance flag. */
    UIApp_SetBackgroundColor(app, (UIColor){15, 23, 35, 0.25f});
    UIWindow_SetBackdrop(app->window, UI_BACKDROP_PORTABLE_VIBRANCY, UI_COLOR_TRANSPARENT, 0.0f);
    CHECK(!app->window->backdropNative && app->window->backdrop == UI_BACKDROP_NONE);
    CHECK(app->window->appearanceBackdrop == UI_BACKDROP_PORTABLE_VIBRANCY);
    CHECK(!(SDL_GetWindowFlags(app->window->sdlWindow) & SDL_WINDOW_TRANSPARENT));
    if (UIAppearance_UsesSystem()) CHECK(!UIWindow_SetAppearanceBackdrop(app->window, UI_BACKDROP_LIQUID_GLASS));
    CHECK(UIWindow_Render(app->window) == 0 && pixels);
    Uint8 r = 0, g = 0, blue = 0, alpha = 0;
    CHECK(SDL_ReadSurfacePixel(pixels, 5, 5, &r, &g, &blue, &alpha));
    CHECK(r == 15 && g == 23 && blue == 35 && alpha == 255);
    UIGlass_SetGlobalEnabled(1);
    CHECK(UIWindow_Render(app->window) == 0 && pixels);
    CHECK(SDL_ReadSurfacePixel(pixels, 5, 5, &r, &g, &blue, &alpha));
    CHECK((r != 15 || g != 23 || blue != 35) && alpha == 255);
    printf("%s: both hover lights move; capture/release, focus and reduced pass; Vibrancy stays opaque (%s controls)\n",
           actual, UIAppearance_UsesSystem() ? "system" : "portable");
    result = 0;
done:
    SDL_DestroySurface(pixels);
    UIApp_Destroy(app);
    return result;
}
