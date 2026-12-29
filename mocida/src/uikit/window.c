#include <uikit/window.h>
#include <uikit/app.h>
#include <uikit/web.h>
#include <uikit/upscale.h>
#include <uikit/button.h>
#include <uikit/mouse_area.h>
#include <uikit/container.h>
#include <uikit/controls.h>
#include <uikit/text.h>
#include <uikit/textfield.h>
#include <uikit/textarea.h>
#include <uikit/webview.h>
#include <uikit/stack.h>
#include <uikit/glass.h>
#include <uikit/backdrop.h>
#include <uikit/dialog.h>
#include <uikit/tab.h>
#include <uikit/chrome.h>
#include <uikit/popup.h>
#include <uikit/video.h>
#include <uikit/file_drop.h>
#include <uikit/scene3d.h>
#include <uikit/walker.h>
#include "canvas_internal.h"
#include "font_internal.h"
#include "device_simulator_internal.h"
#include <uikit/asset.h>
#include <uikit/image.h>
#include <uikit/overlay.h>
#include <uikit/debug.h>
#include <uikit/perf.h>
#include <uikit/bundle.h>
#include <uikit/screen.h>
#include <math.h>
#include <SDL3_image/SDL_image.h>
#ifdef _WIN32
#include <windows.h>
#endif

/**
 * FontCacheEntry structure representing a cached font.
 * @private
 */
typedef struct FontCacheEntry {
    char *path;
    float size;
    TTF_Font *font;
    UIFontFallbacks fallbacks;
    struct FontCacheEntry *next;
} FontCacheEntry;

static FontCacheEntry *g_fontCache = NULL;

// Tracks the most recently created (or explicitly activated) window so
// widget-level focus helpers (UITextField_SetFocus, etc.) can reach
// SDL_StartTextInput without the caller having to pass it in. The
// framework is single-window in practice; multi-window apps should call
// UIWindow_SetActive() explicitly.
static UIWindow* g_activeWindow = NULL;

// Configuration for quality vs performance control
#define USE_ANTIALIASING 1       // (legacy - always on now via analytic coverage)
#define UPSCALE_FACTOR 1         // No full-frame upscaling (uses screen size)
#define MAX_CIRCLE_CACHE 64
#define MAX_BATCH_SIZE 1024      // Maximum rectangles in a batch

// Bounds for the AA samples-per-side count used by analytic coverage.
#define MOCIDA_MIN_AA_SAMPLES 1
#define MOCIDA_MAX_AA_SAMPLES 16

// MSAA / quality. g_aaSamplesPerSide is samples-per-side: 1 = no AA,
// 4 = 4x4 = 16 SPP (default), 8 = 64 SPP (ultra). Public setter below.
// g_aaHintsApplied prevents re-applying OpenGL hints at the wrong time.
static int g_aaSamplesPerSide = 4;
static int g_aaHintsApplied   = 0;

// Custom (client-side) window decorations. When set BEFORE UIWindow_Create
// (via UIWindow_RequestCustomTitlebar), the window is created BORDERLESS so the
// app paints its own title bar; the app then marks a draggable region + resize
// borders via SDL_SetWindowHitTest (wired in app.c). Default 0 = native chrome.
static int g_customTitlebar = 0;

void UIWindow_RequestCustomTitlebar(int on) { g_customTitlebar = on ? 1 : 0; }
int  UIWindow_WantsCustomTitlebar(void)     { return g_customTitlebar; }

// Transparent (per-pixel alpha) window. Required for an OS system backdrop
// (Mica/Acrylic) to composite through the app's transparent pixels: the window
// must be created with SDL_WINDOW_TRANSPARENT so SDL builds a composition
// swapchain (DirectComposition on the D3D11 renderer) that DWM can blend behind.
// Set BEFORE UIWindow_Create. NOTE: only the D3D11 renderer honors this on
// Windows — the Vulkan/GL SDL renderers create an opaque swapchain regardless.
// Default 0 = opaque window. Mirrors the custom-titlebar request flag.
static int g_wantTransparent = 0;

void UIWindow_RequestTransparent(int on) { g_wantTransparent = on ? 1 : 0; }
int  UIWindow_WantsTransparent(void)     { return g_wantTransparent; }

// Full-frame AA pipeline. Matches UIAAMode in app.h:
//   0 NONE, 1 COVERAGE (no postfx), 2 SSAA_2X (default), 3 SSAA_4X,
//   4 FXAA, 5 TAA.
//
// DEFAULT = SSAA_2X (2x2 = 4 samples per pixel — the supersampled
// equivalent of hardware "MSAA 4x"). Hardware MSAA (SDL_GL_MULTISAMPLE*)
// only applies on the OpenGL backend; on Metal/D3D it's a no-op, so the
// frame-supersampling path is the portable way to ship anti-aliasing on
// by default. The whole frame is rendered at 2x and box-downsampled, so
// edges (shapes, glyph coverage, rounded rects) come out smooth on every
// backend. The app can dial it down with `app { aa: "none" }` (or
// "coverage" for the cheap no-postfx path) when it wants the fillrate
// back. Cost: ~4x fragment work — fine for typical UI, opt-out for
// fillrate-bound scenes.
static int   g_aaMode   = 2;
static float g_taaBlend = 0.5f;

// Text supersampling factor. Glyphs are ALWAYS rasterized at g_textSS× the
// logical point size and drawn into a logical-sized destination rect. The
// caller lays out in logical units (it divides the rasterized texture size by
// g_textSS), never letting SDL upscale a small glyph texture - SDL's scaled
// blit shaves/crops glyph edge rows. Net effect:
//   * Coverage mode (frame drawn 1:1): the N× glyph is LINEAR-mapped through
//     logical presentation onto the HiDPI drawable. N must be >= device
//     density or the present step upscales soft glyphs (classic "blurry web
//     on a 3× phone" when N stayed at 2).
//   * SSAA / glass offscreen (SetRenderScale(N)): the logical box maps to N
//     physical px, so g_textSS == N lands ~1:1 in the offscreen target.
// Floor stays 2 on 1× displays (supersampled AA for synthetic bold). Synced
// per frame to draw density via SyncTextSupersample; glyph caches are busted
// when it changes.
static int   g_textSS   = 2;

// TAA state. The implementation history is in the GIT log:
//
//   v1: uniform lerp on a GPU history texture - ghosting on motion.
//   v2: CPU readback + per-pixel motion mask - correct but cost a full
//       GPU→CPU transfer (~5-20ms on Vulkan/D3D) and a CPU pixel loop.
//   v3 (current): back on GPU with a single history target, blended
//       via SDL_BLENDMODE_BLEND + alpha mod. No readback. Two GPU draw
//       calls per frame. Ghosting is bounded by g_taaBlend; for typical
//       UI values (0.05-0.2) it's invisible on the mostly-static content
//       that dominates a UI scene. Motion-mask logic would require
//       readback again and is intentionally dropped.
static SDL_Texture* g_taaHistory = NULL;  // persistent GPU history target
static int g_taaHistoryW = 0, g_taaHistoryH = 0;
static int g_taaHistoryReady = 0;
// Legacy CPU buffers - retained as NULL for ABI parity; CleanupTaaHistory
// still frees them if a prior code path ever allocated them.
static Uint8* g_taaHistoryCpu = NULL;
static Uint8* g_taaScratchCpu = NULL;
static int    g_taaCpuW = 0, g_taaCpuH = 0;
// Motion threshold is now a no-op (motion detection needs readback,
// which is what v3 was created to remove). The setter stays for API
// compatibility but has no effect on the render path.
static int    g_taaMotionThreshold = 24;

// Texture cache
static SDL_Texture *g_smoothTexture = NULL;
static int g_smoothW = 0, g_smoothH = 0;

// Circle cache, keyed by the texture's size in device pixels.
static SDL_Texture* g_circleCache[MAX_CIRCLE_CACHE] = {NULL};
static int g_circleCacheSizes[MAX_CIRCLE_CACHE] = {0};
static int g_circleCacheNext = 0;   // round-robin eviction slot

// Device pixels per logical point for the target being drawn this frame (2 on
// Retina, the SSAA factor when rendering offscreen). Coverage textures are
// rasterised at this density so their AA ramp is one *device* pixel wide —
// at logical size they'd be stretched 2× and the edges turn into stair steps.
static float g_drawDensity = 1.0f;

// Shadow cache. Entries are keyed by width/height/radius/blur/spread
// rounded to integers (granularity is fine enough for practical reuse -
// color is applied via SetTextureColorMod and is not part of the key).
// Implicit LRU: when the cache is full, the oldest slot is evicted.
#define MAX_SHADOW_CACHE 16
/** One slot in the rounded-rect drop-shadow texture cache. */
typedef struct {
    int w;             /**< Shape width without blur padding. */
    int h;             /**< Shape height without blur padding. */
    int radius;        /**< Corner radius the cached texture was generated for. */
    int blur;          /**< Blur radius (Gaussian sigma) baked into the texture. */
    int spread;        /**< Outward expansion in pixels applied before blur. */
    SDL_Texture* tex;  /**< ALPHA-only texture (RGB is always white). */
    int padding;       /**< Pixels added around the shape (= max(0, blur+spread)). */
    Uint64 lastUsed;   /**< Monotonic tick used for LRU eviction. */
} ShadowCacheEntry;
static ShadowCacheEntry g_shadowCache[MAX_SHADOW_CACHE] = {0};
static Uint64 g_shadowCacheTick = 0;

// Pre-allocated frequently used rectangles
static SDL_FRect g_tempRect1 = {0};
static SDL_FRect g_tempRect2 = {0};

// Logical-space clip stack (widget coordinates). GLES2/web has been seen
// ignoring SDL_SetRenderClipRect for textured glyph blits, so Text trims
// src/dst against this stack — same numbers Scroll/Stack push.
#define UI_LOGICAL_CLIP_MAX 16
static SDL_FRect g_logicalClip[UI_LOGICAL_CLIP_MAX];
static int       g_logicalClipDepth = 0;

static void UILogicalClip_Push(float x, float y, float w, float h) {
    if (g_logicalClipDepth >= UI_LOGICAL_CLIP_MAX) return;
    SDL_FRect r = { x, y, w, h };
    if (g_logicalClipDepth > 0) {
        const SDL_FRect* p = &g_logicalClip[g_logicalClipDepth - 1];
        const float x0 = SDL_max(r.x, p->x);
        const float y0 = SDL_max(r.y, p->y);
        const float x1 = SDL_min(r.x + r.w, p->x + p->w);
        const float y1 = SDL_min(r.y + r.h, p->y + p->h);
        r.x = x0; r.y = y0;
        r.w = (x1 > x0) ? (x1 - x0) : 0.0f;
        r.h = (y1 > y0) ? (y1 - y0) : 0.0f;
    }
    g_logicalClip[g_logicalClipDepth++] = r;
}

static void UILogicalClip_Pop(void) {
    if (g_logicalClipDepth > 0) g_logicalClipDepth--;
}

static int UILogicalClip_Active(SDL_FRect* out) {
    if (g_logicalClipDepth <= 0) return 0;
    if (out) *out = g_logicalClip[g_logicalClipDepth - 1];
    return 1;
}

// Forward declarations to fix compilation errors
static SDL_Texture* GetCachedCircleTexture(SDL_Renderer* renderer, float diameter);
void        CleanupCircleCache(void);
static void CleanupShadowCache(void);
static void CleanupTaaHistory(void);

/** One filled rectangle queued in the batched-rect render path. */
typedef struct {
    SDL_FRect rect;    /**< Destination rect in renderer space. */
    SDL_Color color;   /**< Fill color (premultiplied alpha respected). */
} RenderBatchItem;

static RenderBatchItem g_rectBatch[MAX_BATCH_SIZE];
static int g_batchSize = 0;

// Vertex / index scratch for the SDL_RenderGeometry flush below.
// One rect = 4 vertices + 6 indices (two triangles). At MAX_BATCH_SIZE
// = 1024 that's ~98 KB of vertices + 24 KB of indices in BSS - cheap
// and avoids any per-frame allocation.
static SDL_Vertex g_batchVerts[MAX_BATCH_SIZE * 4];
static int        g_batchIndices[MAX_BATCH_SIZE * 6];

// Helper function to flush the batch.
//
// The previous implementation did one SDL_SetRenderDrawColor +
// SDL_RenderFillRect per rect: 2*N SDL Render API calls, and on the
// D3D11 / Vulkan backends each call carries pipeline-state plumbing
// (constant buffer update, draw call, possible state-cache miss). For
// a typical UI scene that built up hundreds of "FillRect" requests per
// frame and turned into the dominant CPU-side render cost.
//
// SDL_RenderGeometry takes a vertex/index mesh and a single texture,
// and emits ONE GPU draw call regardless of how many primitives are
// in the mesh. By packing every batched rect into one big mesh we go
// from O(N) state changes + draw calls to O(1) per flush, with no
// behavioural difference - rectangles still draw in submission order,
// per-rect color is preserved via per-vertex SDL_FColor, and the
// renderer's active blend mode keeps applying as before.

#include "window_draw.inc"


// Best-effort WSLg detection on Linux. Reads /proc/version and looks
// for "microsoft" / "WSL" — both appear in the kernel string of any
// Microsoft-shipped WSL kernel. On native Linux returns 0.
//
// We only call this once (from OptimizeSDLForHighPerformance) so the
// per-startup file read is fine. Caching it as a static helps if any
// later code wants to branch on it without re-reading the file.
#if defined(__linux__)
static int DetectWSLg(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    cached = 0;
    FILE* f = fopen("/proc/version", "r");
    if (f) {
        char buf[512];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = '\0';
        fclose(f);
        // /proc/version on WSL2 contains "Microsoft" (Win11 builds) or
        // "microsoft-standard-WSL2". Match case-insensitively.
        for (size_t i = 0; i + 7 < n; i++) {
            if ((buf[i] == 'M' || buf[i] == 'm') &&
                (buf[i+1] == 'i' || buf[i+1] == 'I') &&
                (buf[i+2] == 'c' || buf[i+2] == 'C') &&
                (buf[i+3] == 'r' || buf[i+3] == 'R') &&
                (buf[i+4] == 'o' || buf[i+4] == 'O') &&
                (buf[i+5] == 's' || buf[i+5] == 'S')) {
                cached = 1;
                break;
            }
        }
    }
    return cached;
}
#endif

// Hints / config applied AFTER the renderer is created. SDL_HINT_RENDER_DRIVER
// has no effect at this point (it only affects renderer creation), so it
// was removed. VSync is controlled per-renderer via SDL_SetRenderVSync
// (the SDL_GL_* equivalents only work with the OpenGL backend, so they
// were a no-op when the user picked D3D12).
// Prefer whatever acceleration the machine actually has (Metal / D3D /
// GLES2 / …). The light profile is only for when those tools are missing
// (software blit) or the host forced `MOCIDA_LIGHT=1` — never strip a
// working GPU path just because the device "looks" weak.
static int s_lightProfile = 0;

static int RendererIsSoftware(SDL_Renderer* renderer) {
    const char* drv = renderer ? SDL_GetRendererName(renderer) : NULL;
    return drv && SDL_strcasecmp(drv, "software") == 0;
}

static void ApplyLightRenderProfile(SDL_Renderer* renderer, int force) {
    const char* env = SDL_getenv("MOCIDA_LIGHT");
    const int noAccel = RendererIsSoftware(renderer);
    const int want = force || noAccel || (env && env[0] == '1');
    if (!want) {
        s_lightProfile = 0;
        // Hardware path: keep the quality the GPU can pay for.
        if (g_textSS < 2) g_textSS = 2;
        UI_INFO(UI_CAT_RENDER,
                "accelerated renderer '%s' — using full quality path",
                renderer && SDL_GetRendererName(renderer)
                    ? SDL_GetRendererName(renderer)
                    : "?");
        return;
    }
    s_lightProfile = 1;
    // Coverage (1) or none (0) — never SSAA/FXAA/TAA (those multiply fill).
    if (g_aaMode >= 2) g_aaMode = 1;
    g_textSS = 2;
    UI_INFO(UI_CAT_RENDER,
            "light render profile on (%s): AA=%d textSS=2 — fallback without GPU accel",
            noAccel ? "software" : "forced",
            g_aaMode);
}

int UIWindow_IsLightProfile(void) { return s_lightProfile; }

void OptimizeSDLForHighPerformance(SDL_Renderer* renderer) {
    ApplyLightRenderProfile(renderer, 0);

    // 3 = SDL3's "geometry" line method — emits indexed triangles for
    // lines, which integrates with the same batching path as
    // SDL_RenderGeometry. The default ("polyline") issues per-segment
    // draw calls and breaks batching every time a line is rendered.
    SDL_SetHint(SDL_HINT_RENDER_LINE_METHOD, "3");

    // Disable Vulkan validation layers if anything in the runtime is
    // trying to enable them. They add 20-40 ns per call which shows up
    // when we issue hundreds of draws per frame. Production binaries
    // should never load the validation layer anyway, but this is belt
    // + suspenders for dev builds where VK_LOADER_DEBUG / similar
    // tooling could enable them implicitly.
    SDL_SetHint("SDL_RENDER_VULKAN_DEBUG", "0");

    // Allow the renderer to skip writing to the depth buffer (we don't
    // use depth) and to skip the screensaver inhibitor (UI apps already
    // have their own focus handling). Cheap, no behaviour change.
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");

    // Don't auto-capture the mouse on button down — saves a couple of
    // syscalls per click and avoids an OS-level grab we never wanted.
    SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE, "0");

    // VSync ON. The frame pacer (UIApp_SetTargetFPS) used to busy-spin the
    // last 0.5 ms of every frame with vsync off, which pegs a core even when
    // the UI is idle. Presenting on the display refresh lets the GPU wait in
    // the driver instead. The pacer still caps below the refresh rate.
    // MOCIDA_VSYNC=0 turns it off (benchmarks measuring raw frame cost).
    if (renderer) {
        const char* vs = SDL_getenv("MOCIDA_VSYNC");
        SDL_SetRenderVSync(renderer, (vs && vs[0] == '0') ? 0 : 1);
    }

    // Renderer diagnostic. Logs the active driver, vsync state, and —
    // on Vulkan specifically — the actual swapchain image count the
    // platform handed out. This last number matters for the "GPU is
    // idle but FPS is low" case under WSLg / DXVK: SDL requests
    // `surfaceCapabilities.minImageCount + 2` images and gets capped
    // at `maxImageCount`. If the host returns a swapchain of only 2
    // images, the CPU blocks on the present-fence every 2 frames
    // (vkAcquireNextImage waits for the compositor to release the
    // older image), which serialises render + present and leaves the
    // GPU at ~20-30% utilisation while throughput tanks. Reading this
    // log first is the fastest way to diagnose that case.
    if (renderer) {
        const char* drv = SDL_GetRendererName(renderer);
        SDL_PropertiesID props = SDL_GetRendererProperties(renderer);
        int vsync = 0;
        SDL_GetRenderVSync(renderer, &vsync);
        int swapImages = 0;
        if (drv && SDL_strcasecmp(drv, "vulkan") == 0) {
            swapImages = (int)SDL_GetNumberProperty(props,
                SDL_PROP_RENDERER_VULKAN_SWAPCHAIN_IMAGE_COUNT_NUMBER, 0);
        }
        if (swapImages > 0) {
            UI_INFO(UI_CAT_RENDER,
                    "Renderer: %s | VSync: %d | Vulkan swapchain images: %d",
                    drv ? drv : "(unknown)", vsync, swapImages);
        } else {
            UI_INFO(UI_CAT_RENDER,
                    "Renderer: %s | VSync: %d",
                    drv ? drv : "(unknown)", vsync);
        }
    }

#if defined(__linux__)
    // WSLg diagnostic. Going from a 1700+ FPS Windows native baseline
    // to a few hundred under WSLg windowed, and a few dozen at
    // a maximised window, is structural overhead of:
    //   App  -> DXVK -> Vulkan -> WSLg compositor -> RDP -> Windows DWM
    // The present-fence wait at the end of each frame stalls the CPU
    // until WSLg releases the previous swapchain image, which can take
    // 15-25 ms at 1080p depending on the compositor's RDP throughput.
    // Combined with a small swapchain image count (cap above), the GPU
    // ends up doing 5 ms of work then waiting 17 ms for the fence to
    // signal — exactly the "GPU at 25%, low FPS" symptom.
    if (DetectWSLg()) {
        const char* drv = renderer ? SDL_GetRendererName(renderer) : NULL;
        UI_INFO(UI_CAT_RENDER,
                "WSLg detected (kernel reports Microsoft). Renderer: %s. "
                "Expect a structural FPS cap that scales inversely with "
                "window pixel count: a maximised window will be much slower "
                "than a small one. The render itself is fast; the cap is "
                "the WSLg compositor's per-frame present latency.",
                drv ? drv : "(unknown)");
    }
#endif
}

// Note: the older `UICleanupAll` was removed - it was never called by
// anything and duplicated state that UIWindow_Destroy already cleans up.
// Public callers should use UIApp_TrimCaches when they want to free
// the renderer caches mid-flight.


#include "window_render.inc"


static char* g_shotRequest = NULL;

void UIWindow_RequestShot(const char* path) {
    if (!path) return;
    if (g_shotRequest) SDL_free(g_shotRequest);
    g_shotRequest = SDL_strdup(path);
}

float UIWindow__DrawDensity(void) {
    return g_drawDensity;
}

// Web: stretch so the logical canvas always fills the CSS box 1:1 (no
// letterbox bars from 1-px aspect rounding). Desktop keeps letterbox so
// fixed-aspect content can sit in a larger window without stretching.
static SDL_RendererLogicalPresentation UIWindow__PresentationMode(void) {
#if defined(MOCIDA_WEB)
    return SDL_LOGICAL_PRESENTATION_STRETCH;
#else
    return SDL_LOGICAL_PRESENTATION_LETTERBOX;
#endif
}

// Drop cached glyph textures so they re-raster at the new g_textSS.
static UIWalkResult UIWindow__InvalidateGlyphCaches(UIWidget* w, int depth, void* user) {
    (void)depth; (void)user;
    if (!w || !w->data) return UI_WALK_CONTINUE;
    const char* type = ((UIWidgetBase*)w->data)->__widget_type;
    if (UIWidget_TypeIs(type, UI_WIDGET_TEXT)) {
        UIText_DestroyTexture((UIText*)w->data);
    } else if (UIWidget_TypeIs(type, UI_WIDGET_BUTTON)) {
        UIButton* btn = (UIButton*)w->data;
        if (btn->label) UIText_DestroyTexture(btn->label);
    } else if (UIWidget_TypeIs(type, UI_WIDGET_TEXTFIELD)) {
        UITextField* tf = (UITextField*)w->data;
        if (tf->__SDL_textTexture) {
            SDL_DestroyTexture(tf->__SDL_textTexture);
            tf->__SDL_textTexture = NULL;
        }
        tf->__cachedTextLen = -1;
    } else if (UIWidget_TypeIs(type, UI_WIDGET_TEXTAREA)) {
        UITextArea* ta = (UITextArea*)w->data;
        // Force the virtualized line-cache rebuild path (frees old textures).
        ta->__cachedTextLen = -1;
    } else if (UIWidget_TypeIs(type, UI_WIDGET_TABVIEW)) {
        UITabView* tv = (UITabView*)w->data;
        tv->__titleSizeCached = -1.0f;
    } else if (UIWidget_TypeIs(type, UI_WIDGET_TOOLTIP)) {
        UITooltip* tt = (UITooltip*)w->data;
        if (tt->__SDL_textTexture) {
            SDL_DestroyTexture(tt->__SDL_textTexture);
            tt->__SDL_textTexture = NULL;
        }
    }
    return UI_WALK_CONTINUE;
}

// Match glyph raster density to the drawable so presentation never upscales
// soft text. Floor 2 keeps supersampled edges on 1× screens; cap 4 bounds
// VRAM on 3×/4× phones.
static void SyncTextSupersample(UIWindow* window, float density) {
    if (s_lightProfile) return;
    int want = (int)SDL_ceilf(density - 0.001f);
    if (want < 2) want = 2;
    if (want > 4) want = 4;
    if (want == g_textSS) return;
    g_textSS = want;
    if (window && window->children) {
        UIChildren_WalkTree(window->children, 0, UIWindow__InvalidateGlyphCaches, NULL);
    }
}

static void PaintAppearanceBackdrop(UIWindow* window, int width, int height) {
    if (!window->appearanceBackdrop || window->backdropNative || !UIGlass_GetGlobalEnabled()
        || (window->appearanceBackdrop != UI_BACKDROP_PORTABLE_VIBRANCY &&
            window->backgroundColor.a < 0.999f) || width <= 0 || height <= 0) return;
    const uint32_t paper = UITheme_PackRGB(window->backgroundColor);
    if (!window->__appearanceTile || window->__appearanceTilePaper != paper) {
        enum { TILE = 64 };
        uint32_t pixels[TILE * TILE];
        for (int y = 0; y < TILE; ++y) {
            for (int x = 0; x < TILE; ++x) {
                const float u = (x + 0.5f) / TILE, v = (y + 0.5f) / TILE;
                pixels[(size_t)y * TILE + x] = 0xff000000u |
                    UIAppearance_SampleBackdrop(paper, window->appearanceBackdrop, u, v, 0);
            }
        }
        if (window->__appearanceTile) SDL_DestroyTexture(window->__appearanceTile);
        window->__appearanceTile = SDL_CreateTexture(window->sdlRenderer, SDL_PIXELFORMAT_ARGB8888,
                                                      SDL_TEXTUREACCESS_STATIC, TILE, TILE);
        if (!window->__appearanceTile) return;
        if (!SDL_UpdateTexture(window->__appearanceTile, NULL, pixels, TILE * (int)sizeof(uint32_t))) {
            SDL_DestroyTexture(window->__appearanceTile);
            window->__appearanceTile = NULL;
            return;
        }
        window->__appearanceTilePaper = paper;
        SDL_SetTextureBlendMode(window->__appearanceTile, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(window->__appearanceTile, SDL_SCALEMODE_LINEAR);
    }
    const SDL_FRect box = { 0, 0, (float)width, (float)height };
    SDL_RenderTexture(window->sdlRenderer, window->__appearanceTile, NULL, &box);
}

// Main rendering function - optimized for high performance
int UIWindow_Render(UIWindow* window) {
    // SDL_RenderPresent can block on swapchain availability. Measure wall
    // time separately from recording work. Neither value is a GPU timestamp.
    static int measure = -1;
    if (measure < 0) {
        const char* setting = SDL_getenv("MOCIDA_FRAME_PHASES");
        measure = setting && !SDL_strcmp(setting, "1");
    }
    const Uint64 entered = measure ? SDL_GetTicksNS() : 0;
    if (!window || !window->sdlRenderer) return -1;
    
    // Query the live window size every frame. The previous 500ms
    // cache produced a visible black bar on the right edge during
    // resize whenever an AA mode that uses the offscreen target
    // (SSAA / FXAA / TAA) was active: the cached rw/rh kept the old
    // value, the offscreen texture was sized to that, and the blit
    // destination rect under-filled the new window backbuffer until
    // the cache refreshed. SDL_GetWindowSize just reads SDL's
    // already-cached value — there is no per-frame cost worth
    // tolerating that artifact for.
    int rw = 0, rh = 0;
    SDL_GetWindowSize(window->sdlWindow, &rw, &rh);
    int hostW = rw, hostH = rh;
    const int sim = UIWindow_IsDeviceSimulatorEnabled(window);
    if (sim) {
        UIWindow_DeviceSimulatorSyncDensity(window);
        UIWindow_DeviceSimulatorGetDeviceSize(window, &rw, &rh);
    }
    // The simulated screen renders at the window's pixel density, so it stays
    // as sharp as the rest of the window on a Retina / HiDPI display.
    const float simDensity = sim ? UIWindow_DeviceSimulatorGetDensity(window) : 1.0f;
    if (rw > 0 && rh > 0) {
        SDL_SetRenderLogicalPresentation(window->sdlRenderer, rw, rh,
                                         UIWindow__PresentationMode());
    }

    // Initialize TTF once
    static int ttfInited = 0;
    if (!ttfInited) {
        if (TTF_Init() != 1) {
            UI_ERROR(UI_CAT_FONT, "TTF_Init error: %s", SDL_GetError());
        }
        ttfInited = 1;
        
        // Configure global font quality
        TTF_SetFontHinting(NULL, TTF_HINTING_LIGHT_SUBPIXEL);
    }

    // FPS calculation
    static Uint64 lastCounter = 0, frameCount = 0, freq = 0;
    if (!freq) freq = SDL_GetPerformanceFrequency();
    frameCount++;
    Uint64 cur = SDL_GetPerformanceCounter();
    if (!lastCounter) lastCounter = cur;
    if (cur - lastCounter >= freq) {
        window->framerate = (float)frameCount / ((cur - lastCounter) / (float)freq);
        lastCounter = cur;
        frameCount = 0;
        if (window->events) {
            UIEventData ev = {0};
            ev.framerate.fps = window->framerate;
            ev.children = window->children;
            ev.type = UI_EVENT_FRAMERATE_CHANGED;
            UIWindow_EmitEvent(window, UI_EVENT_FRAMERATE_CHANGED, ev);
        }
    }

    // Full-frame AA pipeline. We render to an offscreen target only
    // when the active mode actually needs it (SSAA, FXAA or TAA);
    // otherwise we draw straight to the window.
    int aaScale = 1;
    if      (g_aaMode == 2) aaScale = 2; // SSAA_2X
    else if (g_aaMode == 3) aaScale = 4; // SSAA_4X
    // A UIGlass widget blurred last frame? Render offscreen so its blur can GPU-copy
    // the region instead of reading back the backbuffer. g_glassBlurSeen is re-set
    // during this frame's render if a glass widget blurs again (it stays on while a
    // glass surface is visible).
    //
    // Web: only when glass actually painted — forcing offscreen every frame at
    // phone DPR (3×) freezes scroll/input. First glass frame may skip blur;
    // the next frame is offscreen and frosts normally.
    const int glassWantsOffscreen = g_glassBlurSeen;
    g_glassBlurSeen = 0;
    const int needsOffscreen = (g_aaMode >= 2) || glassWantsOffscreen;

    // Resolve at the requested supersample size or the actual drawable
    // size, whichever is larger. Rounding a 125% / 150% display to an
    // integer density either blurred the whole UI or overspent fillrate.
    SDL_Texture* simTarget = sim ? UIWindow_DeviceSimulatorGetRenderTarget(window) : NULL;
    int pw = rw, ph = rh;
    if (sim) {
        pw = (int)ceilf((float)rw * simDensity);
        ph = (int)ceilf((float)rh * simDensity);
    } else {
        SDL_GetWindowSizeInPixels(window->sdlWindow, &pw, &ph);
    }
    const int offW = SDL_max(rw * aaScale, pw);
    const int offH = SDL_max(rh * aaScale, ph);
    const float offSX = rw > 0 ? (float)offW / (float)rw : 1.0f;
    const float offSY = rh > 0 ? (float)offH / (float)rh : 1.0f;

    // Device pixels per logical point. Glyph and legacy raster caches use
    // the higher axis; rounded geometry reads both target axes directly.
    if (needsOffscreen) {
        g_drawDensity = SDL_max(offSX, offSY);
    } else if (sim) {
        g_drawDensity = simDensity;
    } else if (rw <= 0 || rh <= 0) {
        g_drawDensity = 1.0f;
    } else {
        g_drawDensity = SDL_clamp(SDL_max((float)pw / (float)rw,
                                          (float)ph / (float)rh), 1.0f, 4.0f);
    }
    SyncTextSupersample(window, g_drawDensity);

    if (needsOffscreen) {
        const int tw = offW;
        const int th = offH;
        if (!g_smoothTexture || g_smoothW != tw || g_smoothH != th) {
            if (g_smoothTexture) SDL_DestroyTexture(g_smoothTexture);
            // RGBA32 = R,G,B,A in memory on any endian. Matches what
            // FxaaPass reads/writes via SDL_UpdateTexture - without
            // this the byte order disagrees with the texture's
            // declared format and we get channel-swapped + ghosted output.
            g_smoothTexture = SDL_CreateTexture(window->sdlRenderer,
                SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
            if (!g_smoothTexture) {
                UI_ERROR(UI_CAT_RENDER, "failed to create AA target texture: %s", SDL_GetError());
                return -1;
            }
            g_smoothW = tw;
            g_smoothH = th;
            SDL_SetTextureScaleMode(g_smoothTexture, SDL_SCALEMODE_LINEAR);
            g_taaHistoryReady = 0;
        }
        SDL_SetRenderTarget(window->sdlRenderer, g_smoothTexture);
        SDL_SetRenderScale(window->sdlRenderer, offSX, offSY);
    } else {
        SDL_SetRenderTarget(window->sdlRenderer, simTarget);
        SDL_SetRenderScale(window->sdlRenderer, simDensity, simDensity);
    }
    
    // Configure blending and clear buffer.
    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
    const Uint8 clearA = window->appearanceBackdrop == UI_BACKDROP_PORTABLE_VIBRANCY ? 255 :
        (Uint8)SDL_clamp((int)(window->backgroundColor.a * 255), 0, 255);
    // Premultiplied-correct transparent clear. When the window is
    // transparent (a native backdrop zeroed backgroundColor.a so the
    // OS vibrancy / liquid glass shows through), the clear MUST be
    // (0,0,0,0): the framebuffer holds premultiplied alpha (text is
    // drawn with BLEND_PREMULTIPLIED, the compositor expects premult),
    // and a (rgb, 0) clear is an INVALID premultiplied pixel — its
    // non-zero RGB leaks through the SSAA bilinear downscale and the
    // CAMetalLayer composite as a coloured fringe/ghost around every
    // glyph edge. Zeroing RGB when alpha is 0 removes the fringe.
    if (clearA == 0) {
        SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
    } else {
        SDL_SetRenderDrawColor(window->sdlRenderer,
            (Uint8)window->backgroundColor.r,
            (Uint8)window->backgroundColor.g,
            (Uint8)window->backgroundColor.b,
            clearA);
    }
    SDL_RenderClear(window->sdlRenderer);

    PaintAppearanceBackdrop(window, rw, rh);

    // Render all UI elements
    g_logicalClipDepth = 0;
#if defined(MOCIDA_WEB)
    UIImage_WebDecodeFrameBegin();
#endif
    if (window->children) {
        UIChildren_SortByZ(window->children);
        
        for (int i = 0; i < window->children->count; i++) {
            RenderSingleWidget(window, window->children->children[i]);
        }

        FlushRenderBatch(window->sdlRenderer);
    }
    g_logicalClipDepth = 0;


    if (needsOffscreen) {
        if (g_aaMode == 4) {
            FxaaPass(window->sdlRenderer, g_smoothTexture, g_smoothW, g_smoothH);
        } else if (g_aaMode == 5) {
            TaaPass(window->sdlRenderer, g_smoothTexture, g_smoothW, g_smoothH);
        }
        SDL_SetRenderTarget(window->sdlRenderer, simTarget);
        SDL_SetRenderScale(window->sdlRenderer, simDensity, simDensity);

        // Clear the resolve target before the blit. Without this, a freshly
        // resized backbuffer (which can happen mid-frame during the
        // Windows live-resize loop) can show black/uninitialised
        // pixels on the right/bottom edge. SSAA blits a 1:1 logical
        // pixel-for-pixel copy that fully covers the new backbuffer, so
        // it wasn't visible there — but FXAA/TAA spend 4-8 ms in CPU
        // post-process between the render and the blit, plenty of time
        // for the freshly enlarged backbuffer to be presented partly
        // empty. A single full-window clear (~0.05 ms on the GPU) costs
        // nothing and guarantees a clean canvas. Premultiplied-correct
        // transparent clear when the window is see-through (native backdrop
        // active): (0,0,0,0), so any area the SSAA/FXAA/TAA blit doesn't
        // cover stays transparent and the OS effect (macOS vibrancy / liquid
        // glass, Windows mica / acrylic via DWM) shows through instead of an
        // opaque background rectangle.
        if (clearA == 0) {
            SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
        } else {
            SDL_SetRenderDrawColor(window->sdlRenderer,
                (Uint8)window->backgroundColor.r,
                (Uint8)window->backgroundColor.g,
                (Uint8)window->backgroundColor.b,
                255);
        }
        SDL_RenderClear(window->sdlRenderer);
        SDL_SetTextureScaleMode(g_smoothTexture, SDL_SCALEMODE_LINEAR);

        // Force blend mode NONE so the texture's alpha doesn't blend with
        // whatever is in the backbuffer (TaaPass leaves the texture in BLEND
        // mode and a stray partial alpha would let the previous frame bleed
        // through, creating a ghost trail).
        SDL_SetTextureBlendMode(g_smoothTexture, SDL_BLENDMODE_NONE);
        g_tempRect1.x = 0; g_tempRect1.y = 0;
        g_tempRect1.w = (float)rw; g_tempRect1.h = (float)rh;
        SDL_RenderTexture(window->sdlRenderer, g_smoothTexture, NULL, &g_tempRect1);
    }

    if (sim) {
        SDL_SetRenderTarget(window->sdlRenderer, NULL);
        SDL_SetRenderScale(window->sdlRenderer, 1.0f, 1.0f);
        SDL_SetRenderLogicalPresentation(window->sdlRenderer, hostW, hostH,
                                         UIWindow__PresentationMode());
        SDL_SetRenderDrawColor(window->sdlRenderer, 30, 30, 30, 255);
        SDL_RenderClear(window->sdlRenderer);
        UIWindow_DeviceSimulatorPresentFrame(window, hostW, hostH);
    }

    // Debug overlay draws on top of everything else, before present. In
    // release builds (MOCIDA_DEBUG_ENABLED == 0) this is compiled away to
    // an immediate return inside UIDebugOverlay_Draw. When debug is on
    // but no flag is set, it is a single int test.
    UIDebugOverlay_Draw(window);

    // MOCIDA_SHOT_FRAME=N + MOCIDA_SHOT_PATH=file.png: save frame N as a PNG
    // (verifying a hidden-window run without putting anything on screen).
    // UIWindow_RequestShot does the same for the next rendered frame.
    {
        static long shotAt = -2, shotFrame = 0;
        if (shotAt == -2) {
            const char* v = SDL_getenv("MOCIDA_SHOT_FRAME");
            shotAt = (v && SDL_getenv("MOCIDA_SHOT_PATH")) ? SDL_atoi(v) : -1;
        }
        const char* path = NULL;
        if (shotAt >= 0 && shotFrame++ == shotAt) path = SDL_getenv("MOCIDA_SHOT_PATH");
        if (g_shotRequest) path = g_shotRequest;
        if (path) {
            SDL_Surface* shot = SDL_RenderReadPixels(window->sdlRenderer, NULL);
            if (shot) {
                IMG_SavePNG(shot, path);
                SDL_DestroySurface(shot);
            }
        }
        if (g_shotRequest) { SDL_free(g_shotRequest); g_shotRequest = NULL; }
    }

    // MetalFX spatial upscale, when the game selected that mode.
    UIUpscale_ApplyFrame(window->sdlRenderer);

    // Present final frame
    const Uint64 presenting = measure ? SDL_GetTicksNS() : 0;
    SDL_RenderPresent(window->sdlRenderer);
    if (measure) {
        static Uint64 completed, draw, present, outside, maxDraw, maxPresent;
        static unsigned samples;
        const Uint64 end = SDL_GetTicksNS();
        if (completed) {
            outside += entered - completed;
            draw += presenting - entered;
            present += end - presenting;
            maxDraw = SDL_max(maxDraw, presenting - entered);
            maxPresent = SDL_max(maxPresent, end - presenting);
            if (++samples >= 120) {
                UI_INFO(UI_CAT_RENDER, "Frame phases (120, ms): outside=%.3f render=%.3f present=%.3f maxRender=%.3f maxPresent=%.3f",
                        outside / 120e6, draw / 120e6, present / 120e6, maxDraw / 1e6, maxPresent / 1e6);
                samples = 0;
                draw = present = outside = maxDraw = maxPresent = 0;
            }
        }
        completed = end;
    }

    return 0;
}

// Function to emit events - minimal change from original
void UIWindow_EmitEvent(UIWindow* window, UI_EVENT event, UIEventData data) {
    if (!window || !window->events) return;

    const unsigned int* max_events_ptr = (unsigned int*)UIWindow_GetProperty(window, UI_PROP_MAX_EVENTS);
    const unsigned int MAX_EVENTS = max_events_ptr ? *max_events_ptr : 0;
    if (event >= MAX_EVENTS) return;

    UIEventCallbackData* callbackData = window->events[event];
    if (callbackData != NULL) {
        callbackData->cb(data);
    }
}

// Function to retrieve UI property value
void* UIWindow_GetProperty(UIWindow* window, const char* property) {
    if (!window || !property) return NULL;

    // Fast lookup for common properties
    if (strcmp(property, UI_PROP_MAX_EVENTS) == 0 && window->__ui_props.count > 0) {
        // Assuming MAX_EVENTS is usually the first property
        if (window->__ui_props.props[0] && strcmp(window->__ui_props.props[0]->key, UI_PROP_MAX_EVENTS) == 0) {
            return window->__ui_props.props[0]->value;
        }
    }

    // Default lookup for other properties
    for (unsigned int i = 0; i < window->__ui_props.count; i++) {
        if (window->__ui_props.props[i] && strcmp(window->__ui_props.props[i]->key, property) == 0) {
            return window->__ui_props.props[i]->value;
        }
    }
    return NULL;
}

// Function to set UI property
void UIWindow_SetProperty(UIWindow* window, const char* property, void* value) {
    if (!window || !property || !value) return;

    // Check if property already exists
    for (unsigned int i = 0; i < window->__ui_props.count; i++) {
        if (window->__ui_props.props[i] && strcmp(window->__ui_props.props[i]->key, property) == 0) {
            window->__ui_props.props[i]->value = value;
            return;
        }
    }
    
    // Expand properties array if needed
    if (window->__ui_props.count >= window->__ui_props.capacity) {
        unsigned int new_capacity = window->__ui_props.capacity * 2;
        UIProp** new_props = (UIProp**)realloc(window->__ui_props.props, new_capacity * sizeof(UIProp*));
        if (!new_props) {
            UI_ERROR(UI_CAT_WINDOW, "failed to reallocate UI properties");
            return;
        }
        window->__ui_props.props = new_props;
        window->__ui_props.capacity = new_capacity;
        
        // Initialize new properties as NULL
        for (unsigned int i = window->__ui_props.count; i < new_capacity; i++) {
            window->__ui_props.props[i] = NULL;
        }
    }
    
    // Add new property
    UIProp* new_prop = (UIProp*)malloc(sizeof(UIProp));
    if (!new_prop) return;
    
    char* key_copy = _strdup(property);
    if (!key_copy) {
        free(new_prop);
        return;
    }
    
    new_prop->key = key_copy;
    new_prop->value = value;
    window->__ui_props.props[window->__ui_props.count++] = new_prop;
}

// Create a new UI window with optimized settings
UIWindow* UIWindow_GetActive(void) {
    return g_activeWindow;
}

void UIWindow_SetActive(UIWindow* window) {
    g_activeWindow = window;
}

// Safe-area insets of the active window. Lives here (not screen.c) because
// SDL_GetWindowSafeArea needs the SDL_Window, which only the active
// UIWindow holds. On desktop the safe area == the whole window, so all
// insets come out 0; on iOS the top reflects the notch / status bar.
UIScreenInsets UIScreen_GetSafeArea(void) {
    UIScreenInsets ins = {0, 0, 0, 0};
    if (!g_activeWindow || !g_activeWindow->sdlWindow) {
#if defined(MOCIDA_WEB)
        /* Before the window exists, still expose CSS env insets. */
        UIWeb_GetSafeArea(&ins.top, &ins.right, &ins.bottom, &ins.left);
#endif
        return ins;
    }
    if (UIWindow_IsDeviceSimulatorEnabled(g_activeWindow)) {
        UIWindow_DeviceSimulatorGetSafeArea(g_activeWindow, &ins);
    } else {
        SDL_Rect r;
        if (SDL_GetWindowSafeArea(g_activeWindow->sdlWindow, &r) && r.w > 0 && r.h > 0) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(g_activeWindow->sdlWindow, &ww, &wh);
            ins.top    = r.y;
            ins.bottom = wh - (r.y + r.h);
            ins.left   = r.x;
            ins.right  = ww - (r.x + r.w);
        }
#if defined(MOCIDA_WEB)
        /* Emscripten SDL often reports a full-window "safe" rect. Prefer
         * CSS env(safe-area-inset-*) from the host page (notch / home bar). */
        {
            int t = 0, rgt = 0, b = 0, l = 0;
            UIWeb_GetSafeArea(&t, &rgt, &b, &l);
            if (t > ins.top) ins.top = t;
            if (rgt > ins.right) ins.right = rgt;
            if (b > ins.bottom) ins.bottom = b;
            if (l > ins.left) ins.left = l;
        }
#endif
    }
    if (ins.left   < 0) ins.left   = 0;
    if (ins.top    < 0) ins.top    = 0;
    if (ins.right  < 0) ins.right  = 0;
    if (ins.bottom < 0) ins.bottom = 0;
    return ins;
}

UIWindow* UIWindow_Create(const char* title, int width, int height) {
    // A hidden (headless test / benchmark) run must not take focus from the
    // user's foreground app or show up in the Dock: run as a background app.
    {
        const char* hidden = SDL_getenv("MOCIDA_WINDOW_HIDDEN");
        if (hidden && hidden[0] == '1') SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    }
    // Initialize SDL with options optimized for performance
    if (SDL_Init(SDL_INIT_VIDEO) != 1) {
        UI_ERROR(UI_CAT_WINDOW, "SDL_Init error: %s", SDL_GetError());
        return NULL;
    }

    // ----- Hardware MSAA (only takes effect on the OpenGL backend) -----
    // These hints must be set BEFORE the window is created.
    // D3D11/12/Vulkan/Metal silently ignore them, but the CPU analytic
    // coverage AA already gives consistent results on every backend, so
    // this is a bonus for OpenGL users.
    if (g_aaSamplesPerSide > 1 && !g_aaHintsApplied) {
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
        // Hardware MSAA typically supports 2, 4, 8, 16. We saturate at
        // 16 and rely on the driver to pick the nearest valid value below.
        int hwSamples = g_aaSamplesPerSide * g_aaSamplesPerSide;
        if (hwSamples > 16) hwSamples = 16;
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, hwSamples);
        g_aaHintsApplied = 1;
    }

    // Configure OpenGL attributes for better performance before creating window
    // Note: In SDL3, some attributes might need to be updated
    if (SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set SDL_GL_DOUBLEBUFFER: %s", SDL_GetError());
        // Continue anyway - not critical
    }
    
    // More conservative settings to avoid compatibility issues
    if (SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set SDL_GL_DEPTH_SIZE: %s", SDL_GetError());
    }
    
    if (SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set SDL_GL_STENCIL_SIZE: %s", SDL_GetError());
    }
    
    // Use more compatible OpenGL version settings - SDL3 might have different requirements
    if (SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set GL_CONTEXT_MAJOR_VERSION: %s", SDL_GetError());
    }
    
    if (SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set GL_CONTEXT_MINOR_VERSION: %s", SDL_GetError());
    }
    
    if (SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set GL_CONTEXT_PROFILE_MASK: %s", SDL_GetError());
    }
    
    // VSync is configured later, via SDL_SetRenderVSync, inside
    // OptimizeSDLForHighPerformance - that path works with any backend
    // (D3D11/12, Vulkan, Metal, etc), not only OpenGL.

    // Allocate window structure
    UIWindow* window = (UIWindow*)malloc(sizeof(UIWindow));
    if (window == NULL) {
        UI_ERROR(UI_CAT_WINDOW, "out of memory allocating UIWindow");
        return NULL;
    }

    // Initialize with default values
    memset(window, 0, sizeof(UIWindow));
    window->width = width;
    window->height = height;
    window->backgroundColor = UITheme_GetGlobal()->background;
    window->visible = 1;
    
    // Initialize UI properties
    window->__ui_props.capacity = 10;
    window->__ui_props.count = 0;
    window->__ui_props.props = (UIProp**)calloc(window->__ui_props.capacity, sizeof(UIProp*));
    if (!window->__ui_props.props) {
        UI_ERROR(UI_CAT_WINDOW, "out of memory allocating UI properties");
        free(window);
        return NULL;
    }
    
    unsigned int* max_events = malloc(sizeof(unsigned int));
    if (!max_events) {
        UI_ERROR(UI_CAT_WINDOW, "out of memory allocating max_events");
        free(window->__ui_props.props);
        free(window);
        return NULL;
    }
    *max_events = 10;
    UIWindow_SetProperty(window, UI_PROP_MAX_EVENTS, max_events);

    window->events = (UIEventCallbackData**)calloc(*max_events, sizeof(UIEventCallbackData*));
    if (!window->events) {
        UI_ERROR(UI_CAT_WINDOW, "out of memory allocating events array");
        free(max_events);
        free(window->__ui_props.props);
        free(window);
        return NULL;
    }

    // Prefer WebGL (opengles2). If the browser/GPU refuses it — disabled
    // WebGL, blocked GPU process, very weak device — fall back to SDL's
    // software renderer, which presents via Canvas2D putImageData. Comma
    // lists are tried in order until one creates successfully (SDL 3.2+).
#if defined(MOCIDA_WEB)
    // RESIZABLE + CSS-sized #canvas → SDL's external_size path. HIGH_PIXEL_DENSITY
    // then sets the backing store to css×devicePixelRatio so text/UI stay sharp
    // on phones (without it the browser upscales a 1× buffer and everything
    // looks soft and oversized).
    uint32_t window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "opengles2,software",
                            SDL_HINT_DEFAULT);
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_CANVAS_SELECTOR, "#canvas");
#else
    uint32_t window_flags = SDL_WINDOW_RESIZABLE;
#endif

    // HiDPI / Retina: request a pixel-dense drawable so the renderer draws at the
    // display's native resolution instead of point size (which macOS then upscales,
    // softening everything — most visibly the frosted wallpaper). The per-frame
    // SDL_SetRenderLogicalPresentation(rw, rh) already maps our logical coordinate
    // system onto that larger drawable, so widgets keep their point sizes while
    // rendering crisply. iOS opts out on purpose (see below).
#if !defined(MOCIDA_IOS) && !defined(MOCIDA_WEB)
    window_flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
#endif

    // Per-pixel-alpha window for OS backdrops (Mica/Acrylic). Must be a creation
    // flag — SDL wires up the composition swapchain at window-create time. The
    // app still clears opaque by default, so a transparent window looks identical
    // until a backdrop zeroes the clear alpha (UIWindow_SetBackdrop). Honored by
    // the D3D11 renderer (DirectComposition); a no-op on Vulkan/GL swapchains.
    if (g_wantTransparent) {
        window_flags |= SDL_WINDOW_TRANSPARENT;
    }

    // Client-side decorations: drop the native title bar / frame but stay
    // resizable. The app paints its own title bar and supplies a hit-test
    // (SDL_SetWindowHitTest, wired in app.c) so the OS still handles dragging,
    // double-click-maximize, Aero-snap and edge-resize on Windows.
    //
    // macOS is the exception: a fully BORDERLESS NSWindow loses native rounded
    // corners, the drop shadow, the resize behaviour AND the traffic-light
    // buttons. There the custom titlebar is done the Cocoa way — keep a normal
    // titled+resizable window and make the titlebar transparent / full-size
    // content (UIWindow_ApplyNativeDecorations → titlebar_cocoa.mm) so our
    // content fills the bar while the OS keeps drawing the rounding/shadow and
    // the traffic-lights. So: borderless on Windows/Linux only.
    if (g_customTitlebar) {
#if !defined(__APPLE__)
        window_flags |= SDL_WINDOW_BORDERLESS;
#endif
    }
#if defined(MOCIDA_IOS)
    // iOS windows already cover the screen. We deliberately do NOT request
    // HIGH_PIXEL_DENSITY (the renderer would otherwise draw at pixel size
    // into a point-sized corner) nor SDL_WINDOW_FULLSCREEN — SDL hides the
    // system status bar (clock / battery) for fullscreen windows, and we
    // want it visible with our content laid out below it via the safe area.
#endif

    // Linux/WSLg hints — must be set BEFORE SDL_CreateWindow so the
    // window subsystem picks them up at creation time. They are no-ops
    // on Windows/macOS so we don't ifdef them out, but the comment
    // explains why each matters on Linux (WSLg specifically):
    //
    //   X11_NET_WM_BYPASS_COMPOSITOR=1 — asks Mutter / weston-wsl to
    //   stop compositing our window. SDL3's default is already "1",
    //   but inside WSLg some shells (older builds) flip the default;
    //   explicit pins it. Without it, fullscreen drops to ~40 FPS
    //   because the compositor frame-paces our swaps to its own clock.
    //
    //   WAYLAND_PREFER_LIBDECOR=0 — when running on the Wayland
    //   backend (WSLg uses Wayland on Win11), prefer xdg-shell
    //   decorations over libdecor. xdg-shell has lower per-present
    //   latency on WSLg's Mutter; libdecor adds a client-side
    //   draw pass we don't need.
    //
    //   VIDEO_FORCE_EGL=1 — under Wayland the EGL path uses native
    //   client-side buffers; the GLX path falls back to XWayland
    //   round-trips. EGL is the strictly faster path on WSLg.
#if defined(__linux__)
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "1",
                            SDL_HINT_DEFAULT);
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_WAYLAND_PREFER_LIBDECOR, "0",
                            SDL_HINT_DEFAULT);
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_FORCE_EGL, "1",
                            SDL_HINT_DEFAULT);
#endif

    // Get available display mode
    SDL_DisplayID displayID = SDL_GetPrimaryDisplay();
    if (displayID == 0) {
        UI_ERROR(UI_CAT_WINDOW, "failed to get primary display: %s", SDL_GetError());
        // Continue anyway, using default settings
    } else {
        // We successfully got the display, we can query more information if needed
        UI_DEBUG(UI_CAT_WINDOW, "using primary display: %u", displayID);
    }
    
    // Tooling can keep the window off the user's primary display, or start it
    // minimized, so it doesn't take over the main screen during a dev run:
    //   MOCIDA_WINDOW_DISPLAY=<1-based index>  → center the window on that display
    //   MOCIDA_WINDOW_MINIMIZED=1              → start the window minimized
    //   MOCIDA_WINDOW_HIDDEN=1                 → never show it (headless benches)
    // When a target display is set we create the window HIDDEN, position it, then
    // show it below — so it never flashes on the primary display before the move.
    const char* __envDisplay = SDL_getenv("MOCIDA_WINDOW_DISPLAY");
    const char* __envMin     = SDL_getenv("MOCIDA_WINDOW_MINIMIZED");
    const char* __envHidden  = SDL_getenv("MOCIDA_WINDOW_HIDDEN");
    const int   __wantDisplay = __envDisplay ? SDL_atoi(__envDisplay) : 0;
    const int   __wantMin     = (__envMin && __envMin[0] == '1');
#if defined(MOCIDA_WEB)
    const int   __wantHidden  = 0;
#else
    const int   __wantHidden  = (__envHidden && __envHidden[0] == '1');
#endif
    if (__wantDisplay > 0 || __wantHidden) window_flags |= SDL_WINDOW_HIDDEN;
    if (__wantMin)         window_flags |= SDL_WINDOW_MINIMIZED;

    SDL_Window* sdlWindow = SDL_CreateWindow(title, width, height, window_flags);
    if (!sdlWindow) {
        UI_ERROR(UI_CAT_WINDOW, "SDL_CreateWindow error: %s", SDL_GetError());
        free(window->events);
        free(window->__ui_props.props);
        free(window);
        return NULL;
    }

    // Apply the requested off-primary placement (see the env vars above): center
    // on the target display, then show it (unless it should stay minimized).
    if (__wantDisplay > 0) {
        int __dcount = 0;
        SDL_DisplayID* __disps = SDL_GetDisplays(&__dcount);
        if (__disps && __wantDisplay <= __dcount) {
            SDL_Rect __db;
            if (SDL_GetDisplayBounds(__disps[__wantDisplay - 1], &__db)) {
                SDL_SetWindowPosition(sdlWindow,
                    __db.x + (__db.w - width) / 2,
                    __db.y + (__db.h - height) / 2);
            }
        }
        if (__disps) SDL_free(__disps);
        if (!__wantMin && !__wantHidden) SDL_ShowWindow(sdlWindow);
    }

#if defined(MOCIDA_IOS)
    // The requested size is meaningless on iOS — the OS sized the window to
    // the device screen. Read the real logical size back and adopt it so
    // layout (and UIScreen) reflect the actual device, not the desktop
    // default the app asked for.
    {
        int rw = 0, rh = 0;
        SDL_GetWindowSize(sdlWindow, &rw, &rh);
        if (rw > 0 && rh > 0) {
            width  = rw;
            height = rh;
            window->width  = rw;
            window->height = rh;
        }
    }
#endif

    // Dump the list of renderers SDL3 knows about at runtime. A renderer
    // missing here = either disabled at compile time or its runtime
    // dependency (libGL.so, vulkan loader, ...) failed to load. Helpful
    // when SDL_CreateRenderer below errors with "X not available".
    {
        int n = SDL_GetNumRenderDrivers();
        char buf[256] = {0};
        size_t off = 0;
        for (int i = 0; i < n && off < sizeof(buf) - 1; i++) {
            const char* nm = SDL_GetRenderDriver(i);
            int w = snprintf(buf + off, sizeof(buf) - off,
                             "%s%s", off ? ", " : "", nm ? nm : "?");
            if (w < 0) break;
            off += (size_t)w;
        }
        UI_INFO(UI_CAT_RENDER, "SDL render drivers available (%d): %s", n, buf);
    }

    // Platform-specific default renderer preference (only applies when
    // the user did NOT call UIApp_SetRenderDriver before this point,
    // which is what UIApp_Create does — by the time we get here, the
    // hint env may or may not have been set).
    //
    //   Linux:   prefer Vulkan first, opengl second. SDL's default
    //            order on Linux already favours Vulkan, but on WSLg
    //            it's worth being explicit since the wsl pulled-in
    //            opengl loader sometimes races ahead.
    //   Windows: Direct3D 12 by default (ray tracing / DXR), including
    //            transparent/acrylic windows — HostBackdrop attaches via
    //            D3D11On12 wrapping the D3D12 command queue. Direct3D 11 stays
    //            as a fallback for glass if D3D12 is unavailable.
    //   macOS:   Metal is the only sensible choice; SDL picks it
    //            first anyway.
    //
    // Honour an existing hint (set by UIApp_SetRenderDriver or the
    // SDL_RENDER_DRIVER env var) — SDL_SetHintWithPriority at
    // SDL_HINT_DEFAULT means "set only if not already set by the
    // user or env". Windows uses OVERRIDE so the D3D12 choice wins unless
    // the host already pinned a driver (e.g. prefer_renderer → d3d11).
#if defined(__linux__)
    SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "vulkan,opengl,software",
                            SDL_HINT_DEFAULT);
#elif defined(_WIN32)
    if (g_wantTransparent) {
        SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "direct3d12,direct3d11",
                                SDL_HINT_OVERRIDE);
    } else {
        SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "direct3d12",
                                SDL_HINT_OVERRIDE);
    }
#endif

#if defined(__APPLE__) && !defined(MOCIDA_IOS) && !defined(MOCIDA_WEB)
    // macOS render-creation hints. Both MUST be set before SDL_CreateRenderer
    // (they only influence renderer creation), so they live here rather than
    // in OptimizeSDLForHighPerformance which runs afterwards. DEFAULT priority
    // = "set only if the user/env didn't already pick", so UIApp_SetRenderDriver
    // and SDL_RENDER_DRIVER still win.
    //
    //   RENDER_DRIVER "metal,opengl,software" — SDL already picks Metal first
    //   on macOS, but being explicit pins the fallback chain: Metal is the
    //   only HW path that matters (D3D/Vulkan don't exist here, MoltenVK would
    //   add a translation layer), opengl is the deprecated-but-present
    //   fallback, software last. No "gpu" entry: SDL's GPU renderer on macOS
    //   sits on top of Metal anyway, so it only adds an indirection for a 2D
    //   UI workload.
    SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "metal,opengl,software",
                            SDL_HINT_DEFAULT);

    //   METAL_PREFER_LOW_POWER_DEVICE "1" — on dual-GPU Intel MacBooks
    //   (integrated Intel + discrete AMD) this keeps us on the integrated GPU.
    //   For a 2D UI the integrated GPU is more than enough, and forcing it
    //   avoids the discrete-GPU power-up: a multi-hundred-ms GPU-switch hitch
    //   the first time a Metal device is requested, plus a constant battery
    //   drain for the rest of the session. On Apple Silicon there is a single
    //   unified GPU so the hint is a harmless no-op. Users that genuinely want
    //   the discrete GPU can override via the env var (DEFAULT priority).
    SDL_SetHintWithPriority(SDL_HINT_RENDER_METAL_PREFER_LOW_POWER_DEVICE, "1",
                            SDL_HINT_DEFAULT);
#endif

    // A transparent window composites its D3D11 swap chain into a
    // Windows.UI.Composition visual tree (real acrylic backdrop). The compositor
    // runs on its own thread and shares the swap chain's device, so that device
    // must be multithread-safe — SDL defaults to a single-threaded D3D11 device,
    // which makes CreateCompositionSurfaceForSwapChain fail with
    // DXGI_ERROR_UNSUPPORTED. Request a thread-safe device for transparent windows.
    if (g_wantTransparent) {
        SDL_SetHintWithPriority(SDL_HINT_RENDER_DIRECT3D_THREADSAFE, "1",
                                SDL_HINT_OVERRIDE);
    }

    // Prefer the hint chain (NULL). If that fails — broken GPU, WebGL
    // blocked, driver missing — walk an explicit list so weak / no-GPU
    // machines still get a window instead of a black abort.
    // Windows: D3D12 first (DXR); transparent also allows D3D11 acrylic fallback.
    const char* requiredRenderer = SDL_getenv("MOCIDA_REQUIRE_RENDERER");
    const bool requireRenderer = requiredRenderer && *requiredRenderer;
    SDL_Renderer* sdlRenderer = SDL_CreateRenderer(sdlWindow, requireRenderer ? requiredRenderer : NULL);
    if (!sdlRenderer && !requireRenderer) {
        static const char* const kFallbackOpaque[] = {
#if defined(MOCIDA_WEB)
            "opengles2", "software",
#elif defined(_WIN32)
            "direct3d12",
#elif defined(__APPLE__)
            "metal", "opengl", "software",
#else
            "vulkan", "opengl", "software",
#endif
            NULL
        };
#if defined(_WIN32)
        static const char* const kFallbackGlass[] = {
            "direct3d12", "direct3d11", NULL
        };
        const char* const* kFallback = g_wantTransparent ? kFallbackGlass
                                                         : kFallbackOpaque;
#else
        const char* const* kFallback = kFallbackOpaque;
#endif
        for (int i = 0; kFallback[i] && !sdlRenderer; i++) {
            SDL_ClearError();
            sdlRenderer = SDL_CreateRenderer(sdlWindow, kFallback[i]);
            if (!sdlRenderer) {
                UI_WARN(UI_CAT_RENDER, "renderer '%s' unavailable: %s",
                        kFallback[i], SDL_GetError());
            }
        }
    }
    if (!sdlRenderer) {
        UI_ERROR(UI_CAT_RENDER, "SDL_CreateRenderer error: %s", SDL_GetError());
#if defined(_WIN32)
        UI_ERROR(UI_CAT_RENDER,
                 g_wantTransparent
                     ? "Direct3D 12 (or Direct3D 11 fallback) is required for translucent windows."
                     : "Direct3D 12 is required (ray tracing).");
#endif
        SDL_DestroyWindow(sdlWindow);
        free(window->events);
        free(window->__ui_props.props);
        free(window);
        return NULL;
    }
    // Log the actual backend SDL picked so we can tell software fallback
    // apart from real HW acceleration (specially under WSLg / remote
    // X). The SDL_HINT_RENDER_DRIVER env var influences this choice;
    // passing NULL above means "first available in SDL's order".
    {
        const char* drvName = SDL_GetRendererName(sdlRenderer);
        UI_INFO(UI_CAT_RENDER, "SDL renderer: %s", drvName ? drvName : "(unknown)");
#if defined(_WIN32)
        // Opaque: D3D12 only (DXR). Transparent/acrylic: D3D12 preferred;
        // D3D11 allowed (existing HostBackdrop path) as a fallback.
        const int is12 = drvName && SDL_strcasecmp(drvName, "direct3d12") == 0;
        const int is11 = drvName && SDL_strcasecmp(drvName, "direct3d11") == 0;
        const int ok = g_wantTransparent ? (is12 || is11) : is12;
        if (!ok) {
            UI_ERROR(UI_CAT_RENDER,
                     "refusing to run with renderer '%s' — Windows %s requires %s",
                     drvName ? drvName : "(unknown)",
                     g_wantTransparent ? "acrylic/transparent windows" : "opaque windows",
                     g_wantTransparent ? "Direct3D 12 (or Direct3D 11)" : "Direct3D 12");
            SDL_DestroyRenderer(sdlRenderer);
            SDL_DestroyWindow(sdlWindow);
            free(window->events);
            free(window->__ui_props.props);
            free(window);
            return NULL;
        }
#endif
    }

    window->title = _strdup(title);
    if (!window->title) {
        UI_ERROR(UI_CAT_WINDOW, "failed to duplicate window title");
        SDL_DestroyRenderer(sdlRenderer);
        SDL_DestroyWindow(sdlWindow);
        free(window->events);
        free(window->__ui_props.props);
        free(window);
        return NULL;
    }
    
    window->sdlWindow = sdlWindow;
    window->sdlRenderer = sdlRenderer;
    g_activeWindow = window;

    // Configure blending
    if (SDL_SetRenderDrawBlendMode(sdlRenderer, SDL_BLENDMODE_BLEND) != 1) {
        UI_WARN(UI_CAT_RENDER, "failed to set blend mode: %s", SDL_GetError());
        // Continue anyway - not critical
    }
    
    // Apply additional optimizations
    OptimizeSDLForHighPerformance(sdlRenderer);

    // Custom titlebar: restore the OS-native decorations the borderless flag
    // (Windows/Linux) would otherwise strip — Win11 rounded corners + drop
    // shadow — or, on macOS, switch the (non-borderless) window into the
    // transparent full-size-content titlebar mode. See titlebar_native.c /
    // titlebar_cocoa.mm.
    if (g_customTitlebar) {
        UIWindow_ApplyNativeDecorations(sdlWindow);
    }

    return window;
}

int UIWindow_SetAppearanceBackdrop(UIWindow* window, UIBackdropMaterial material) {
    if (!window) return 0;
    if (material == UI_BACKDROP_PORTABLE_VIBRANCY) {
        /* Even the system-control style does not turn this explicit in-app
         * material into an OS request. Detach an old native effect if needed. */
        if (window->backdropNative)
            UIWindow_SetBackdrop(window, UI_BACKDROP_NONE, UI_COLOR_TRANSPARENT, 0.0f);
        window->backdrop = UI_BACKDROP_NONE;
    } else if (material != UI_BACKDROP_NONE) {
        if (window->backdropNative || UIAppearance_UsesSystem() ||
            (material != UI_BACKDROP_LIQUID_GLASS && material != UI_BACKDROP_LIQUID_METAL))
            return 0;
    }
    if (window->appearanceBackdrop == material) return 1;
    window->appearanceBackdrop = material;
    if (window->__appearanceTile) {
        SDL_DestroyTexture(window->__appearanceTile);
        window->__appearanceTile = NULL;
    }
    return 1;
}

void UIWindow_SetBackdrop(UIWindow* window, UIBackdropMaterial material,
                          UIColor tint, float tintOpacity) {
    if (!window) return;
    if (material == UI_BACKDROP_PORTABLE_VIBRANCY) {
        UIWindow_SetAppearanceBackdrop(window, material);
        return;
    }

    UIWindow_SetAppearanceBackdrop(window, UI_BACKDROP_NONE);

    if (material == UI_BACKDROP_AUTO) {
        material = UIBackdrop_ResolveAuto();
    }
    // Window-level glass is a portable intent, not a platform-specific enum.
    // Preserve explicit materials on their native platform and use the nearest
    // available native blur elsewhere. Widget-level Glass remains unchanged.
#if defined(_WIN32)
    if (material == UI_BACKDROP_LIQUID_GLASS || material == UI_BACKDROP_KDE_BLUR_WINDOW ||
        material == UI_BACKDROP_KDE_BLUR_REGION ||
        (material >= UI_BACKDROP_VIBRANCY_SIDEBAR && material <= UI_BACKDROP_VIBRANCY_HUD))
        material = UI_BACKDROP_ACRYLIC;
#elif defined(__APPLE__)
    if (material == UI_BACKDROP_ACRYLIC || material == UI_BACKDROP_ACRYLIC_LEGACY ||
        material == UI_BACKDROP_MICA || material == UI_BACKDROP_MICA_ALT ||
        material == UI_BACKDROP_KDE_BLUR_WINDOW || material == UI_BACKDROP_KDE_BLUR_REGION)
        material = UIBackdrop_ResolveAuto();
#elif defined(__linux__)
    if (material == UI_BACKDROP_LIQUID_GLASS || material == UI_BACKDROP_ACRYLIC ||
        material == UI_BACKDROP_ACRYLIC_LEGACY || material == UI_BACKDROP_MICA ||
        material == UI_BACKDROP_MICA_ALT ||
        (material >= UI_BACKDROP_VIBRANCY_SIDEBAR && material <= UI_BACKDROP_VIBRANCY_HUD))
        material = UIBackdrop_ResolveAuto();
#endif

    window->backdrop            = material;
    window->backdropTint        = tint;
    window->backdropTintOpacity = tintOpacity;

    if (material == UI_BACKDROP_NONE) {
        // Disable: hand a NONE to the platform layer (it restores the opaque
        // window) and forget the native flag so we clear opaque again. Restore
        // the clear's opacity (it was zeroed when a native backdrop turned on).
        // A transparent D3D12 window presents through a composition swap chain,
        // so the companion stays attached or the window goes blank — just
        // without the acrylic brush.
        if (window->sdlWindow) {
            UIBackdrop_Apply(window->sdlWindow, UI_BACKDROP_NONE, tint, tintOpacity);
            if (UIWindow_WantsTransparent()) {
                UIBackdropCompanion_Enable(window->sdlWindow, UI_BACKDROP_NONE, tint, 0.0f);
            } else {
                UIBackdropCompanion_Disable();
            }
        }
        window->backdropNative = 0;
        window->backgroundColor.a = 1.0f;
        return;
    }

    int native = 0;
    if (window->sdlWindow) {
        native = UIBackdrop_Apply(window->sdlWindow, material, tint, tintOpacity);
        // Acrylic on a transparent window is the composition companion (WUC
        // host-backdrop, DComp if that share fails). DWM system backdrop alone
        // cannot paint through a NOREDIRECTIONBITMAP window.
        if (UIWindow_WantsTransparent() &&
            (material == UI_BACKDROP_ACRYLIC || material == UI_BACKDROP_ACRYLIC_LEGACY ||
             material == UI_BACKDROP_MICA || material == UI_BACKDROP_MICA_ALT)) {
            // A successful platform request alone is insufficient for a
            // composition swap chain: the companion must attach as well.
            native = UIBackdropCompanion_Enable(window->sdlWindow, material, tint, tintOpacity);
            if (!native) {
                UI_WARN(UI_CAT_WINDOW, "transparent backdrop compositor attachment failed");
            }
        }
    }
    window->backdropNative = native;

    // A native backdrop (acrylic/mica) composites behind the window, so the
    // per-frame clear is made transparent: wherever the app leaves alpha 0 (the
    // window clear, or a widget drawn with a translucent fill) the OS-blurred
    // backdrop shows through. Opaque widgets still cover it. On the SDL backends
    // that DO composite swapchain alpha (Vulkan, and D3D11 flip-model on Win11)
    // this yields a true acrylic region; on backends that don't, the area reads
    // as the backdrop tint.
    if (native) {
        window->backgroundColor.a = 0.0f;
        UI_INFO(UI_CAT_WINDOW, "window backdrop enabled (material=%d, native)", (int)material);
    } else {
        UI_INFO(UI_CAT_WINDOW,
                "window backdrop requested (material=%d) but no native compositor "
                "effect is available; using in-app fallback", (int)material);
    }
}

void UIWindow_SetEventCallback(UIWindow* window, UI_EVENT event, UIEventCallback callback) {
    if (!window || !callback) return;

    const unsigned int* max_events_ptr = (unsigned int*)UIWindow_GetProperty(window, UI_PROP_MAX_EVENTS);
    const unsigned int MAX_EVENTS = max_events_ptr ? *max_events_ptr : 0;
    if (event >= MAX_EVENTS) return;

    if (window->events == NULL) {
        window->events = (UIEventCallbackData**)calloc(MAX_EVENTS, sizeof(UIEventCallbackData*));
        if (!window->events) return;
    }

    // Free previous callback if it exists
    if (window->events[event]) {
        free(window->events[event]);
        window->events[event] = NULL;
    }

    UIEventCallbackData* callbackData = malloc(sizeof(UIEventCallbackData));
    if (!callbackData) return;
    
    callbackData->cb = callback;
    window->events[event] = callbackData;
}

void UIWindow_Destroy(UIWindow* window) {
    if (!window) return;
    UIBackdropCompanion_Detach(window->sdlWindow);
    UIWindow_DisableDeviceSimulator(window);

    // Destroy children while the renderer is still alive so widget
    // teardown can SDL_DestroyTexture safely.
    if (window->children) {
        UIChildren_Destroy(window->children);
        window->children = NULL;
    }

    // Process GPU/TTF caches MUST be released before DestroyRenderer —
    // DestroyTexture after the renderer dies is UB / dangling.
    UIWindow_TrimCaches();
    TTF_Quit();

    // Free events
    if (window->events) {
        const unsigned int* max_events_ptr = (unsigned int*)UIWindow_GetProperty(window, UI_PROP_MAX_EVENTS);
        const unsigned int MAX_EVENTS = max_events_ptr ? *max_events_ptr : 0;
        for (unsigned int i = 0; i < MAX_EVENTS; i++) {
            if (window->events[i]) {
                free(window->events[i]);
            }
        }
        free(window->events);
        window->events = NULL;
    }

    // Free properties
    if (window->__ui_props.props != NULL) {
        for (unsigned int i = 0; i < window->__ui_props.count; i++) {
            if (window->__ui_props.props[i]) {
                // If the property is UI_PROP_MAX_EVENTS, free the value
                if (strcmp(window->__ui_props.props[i]->key, UI_PROP_MAX_EVENTS) == 0) {
                    free(window->__ui_props.props[i]->value);
                }
                free((void*)window->__ui_props.props[i]->key);
            }
            free(window->__ui_props.props[i]);
        }
        
        free(window->__ui_props.props);
    }

    UIWindow_SetAppearanceBackdrop(window, UI_BACKDROP_NONE);
    if (window->sdlRenderer) {
        SDL_DestroyRenderer(window->sdlRenderer);
        window->sdlRenderer = NULL;
    }
    
    if (window->sdlWindow) {
        SDL_DestroyWindow(window->sdlWindow);
        window->sdlWindow = NULL;
    }
    if (g_activeWindow == window) g_activeWindow = NULL;

    free(window->title);
    free(window);
}

int UIText_MeasureString(const char* fontFamily, float fontSize, int fontStyle,
                         const char* text, float* outW, float* outH) {
    if (!text || fontSize <= 0.0f || !SDL_IsMainThread()) return 0;
    if (!TTF_WasInit() && !TTF_Init()) return 0;
    const char* path = fontFamily ? fontFamily : UIGetDefaultFontPath();
    // Measure at 2x (the Retina raster size) so hinting matches what is drawn.
    const float ss = 2.0f;
    TTF_Font* font = GetFont(path, fontSize * ss);
    if (!font) return 0;
    TTF_SetFontStyle(font, (TTF_FontStyleFlags)fontStyle);
    int w = 0, h = 0;
    const int ok = TTF_GetStringSize(font, text, 0, &w, &h);
    TTF_SetFontStyle(font, TTF_STYLE_NORMAL);
    if (!ok) return 0;
    if (outW) *outW = (float)w / ss;
    if (outH) *outH = (float)h / ss;
    return 1;
}
