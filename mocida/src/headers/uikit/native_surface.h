#ifndef MOCIDA_UIKIT_NATIVE_SURFACE_H
#define MOCIDA_UIKIT_NATIVE_SURFACE_H

#include <uikit/native.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Experimental compositor child: one top-level, opaque viewport per view.
 * All callbacks are synchronous UI-thread calls. The parent owns position,
 * clipping, visibility and child handle; the client owns GPU resources. */
enum {
    UI_NATIVE_SURFACE = 100,
    UI_NATIVE_SURFACE_HWND = 1,
    UI_NATIVE_SURFACE_METAL_LAYER = 2,
    UI_NATIVE_SURFACE_XLIB = 3,  /* borrowed UINative3DXlibWindow during attach */
    UI_NATIVE_SURFACE_WAYLAND = 4 /* borrowed UINative3DWaylandWindow during attach */
};
enum { UI_NATIVE_SURFACE_PRESENTED = 2 }; /* onSize submitted a new frame */
typedef struct UINativeSurface {
    int32_t index;         /* the sole UI_NATIVE_SURFACE leaf in controls */
    void *userData;
    /* On success the handle stays valid until onDetach returns. On failure,
     * release any partial resources and return 0; no detach is then called. */
    int (*onAttach)(void *userData, int32_t kind, void *nativeHandle);
    /* Current drawable dimensions in physical pixels. A zero extent expires
     * any cached presentation without releasing GPU resources. Return 0 for
     * device loss/failure, 1 for no new frame, or UI_NATIVE_SURFACE_PRESENTED
     * if a new buffer was submitted to this compositor surface. */
    int (*onSize)(void *userData, uint32_t width, uint32_t height);
    void (*onDetach)(void *userData);
} UINativeSurface;

int UINative_CheckSurfaceAssets(const UINativeView *, const UINativeContainerInfo *, const UINativeSurface *);
int UINative_RunSurface(const UINativeView *, const UINativeContainerInfo *, const UINativeSurface *);

/* A GPU surface and one or more disjoint painted Canvas slots in one view. */
int UINative_RunCanvasSurfaceTree(const UINativeView *view, const UINativeContainerInfo *info,
                                  const UINativeSurface *surface,
                                  const UINativeCanvasBinding *canvases);
int UINative_CheckCanvasSurfaceTreeAssets(const UINativeView *view, const UINativeContainerInfo *info,
                                          const UINativeSurface *surface,
                                          const UINativeCanvasBinding *canvases);


#ifdef __cplusplus
}
#endif
#endif
