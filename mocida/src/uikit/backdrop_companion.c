// backdrop_companion.c — attaches the Windows.UI.Composition acrylic backdrop to
// the MAIN window. (Named "companion" historically — an earlier design used a
// separate helper window; that hit DWM occlusion + foreground-only host-backdrop
// walls, so we now compose on the main window directly.)
//
// The window must be transparent: SDL then renders into a COMPOSITION swap chain
// (D3D11 renderer patch), which backdrop_composition.cpp hosts in a
// Windows.UI.Composition visual tree WITH a host-backdrop acrylic visual behind
// it. Because the main window is the foreground window, the host-backdrop samples
// + blurs the real desktop; the app's alpha-0 holes reveal it. Windows only.

#include <uikit/backdrop.h>

#ifdef _WIN32

#include <windows.h>
#include <SDL3/SDL.h>

// Implemented in backdrop_composition.cpp (C++/WinRT).
// d3d12Queue: optional ID3D12CommandQueue* that owns the composition swap chain
// (required for D3D11On12 + CreateCompositionSurfaceForSwapChain).
extern void* UIBackdropComposition_AttachToWindow(HWND hwnd, void* swapchain,
                                                  void* d3d12Queue,
                                                  unsigned int tintRGB, float tintOpacity,
                                                  int wantBlur);
extern void  UIBackdropComposition_Resize(void* handle, int w, int h);
extern void  UIBackdropComposition_Destroy(void* handle);
extern void  UIBackdropComposition_Update(void* handle, unsigned int tintRGB,
                                            float tintOpacity, int wantBlur);

static void* g_comp = NULL; // single instance (Mocidad is single-window)
static SDL_Window* g_owner = NULL;

static HWND sdl_hwnd(SDL_Window* w) {
    if (!w) return NULL;
    return (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(w),
                                        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
}

int UIBackdropCompanion_Enable(SDL_Window* owner, UIBackdropMaterial material,
                               UIColor tint, float tintOpacity) {
    if (!owner) return 0;
    if (g_comp && g_owner != owner) UIBackdropCompanion_Disable();
    unsigned int tintRGB = (((unsigned)tint.r & 0xFF) << 16) |
                           (((unsigned)tint.g & 0xFF) << 8) |
                           ((unsigned)tint.b & 0xFF);
    int wantBlur = material != UI_BACKDROP_NONE;
    if (g_comp) {
        UIBackdropComposition_Update(g_comp, tintRGB, tintOpacity, wantBlur);
        return 1;
    }
    HWND hwnd = sdl_hwnd(owner);
    if (!hwnd) return 0;

    // SDL exposes the (composition) swap chain via a renderer property.
    SDL_Renderer* r = SDL_GetRenderer(owner);
    if (!r) return 0;
    SDL_PropertiesID props = SDL_GetRendererProperties(r);
    void* swapchain = SDL_GetPointerProperty(props, SDL_PROP_RENDERER_D3D11_SWAPCHAIN_POINTER, NULL);
    void* d3d12Queue = NULL;
    if (!swapchain) {
        swapchain = SDL_GetPointerProperty(props, SDL_PROP_RENDERER_D3D12_SWAPCHAIN_POINTER, NULL);
        d3d12Queue = SDL_GetPointerProperty(props,
                                            SDL_PROP_RENDERER_D3D12_COMMAND_QUEUE_POINTER, NULL);
    }
    if (!swapchain) return 0; // renderer has no DXGI swap chain — no acrylic

    g_comp = UIBackdropComposition_AttachToWindow(hwnd, swapchain, d3d12Queue,
                                                  tintRGB, tintOpacity, wantBlur);
    if (g_comp) {
        g_owner = owner;
        UIBackdropCompanion_Sync(owner);
    }
    return g_comp ? 1 : 0;
}

void UIBackdropCompanion_Sync(SDL_Window* owner) {
    if (!g_comp || owner != g_owner) return;
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(owner, &w, &h);
    UIBackdropComposition_Resize(g_comp, w, h);
}

void UIBackdropCompanion_Disable(void) {
    if (g_comp) {
        UIBackdropComposition_Destroy(g_comp);
        g_comp = NULL;
        g_owner = NULL;
    }
}

void UIBackdropCompanion_Detach(SDL_Window* owner) {
    if (owner && owner == g_owner) UIBackdropCompanion_Disable();
}

#else // !_WIN32 — no-op everywhere else

int  UIBackdropCompanion_Enable(SDL_Window* owner, UIBackdropMaterial material,
                                UIColor tint, float tintOpacity) {
    (void)owner; (void)material; (void)tint; (void)tintOpacity; return 0;
}
void UIBackdropCompanion_Sync(SDL_Window* owner) { (void)owner; }
void UIBackdropCompanion_Detach(SDL_Window* owner) { (void)owner; }
void UIBackdropCompanion_Disable(void) {}

#endif // _WIN32
