#ifndef UIKIT_WIDGET_H
#define UIKIT_WIDGET_H

#define UI_WIDGET_RECTANGLE "@uikit/rectangle"
#define UI_WIDGET_TEXT "@uikit/text"
#define UI_WIDGET_WIDGET "@uikit/widget" // Base widget type
#define UI_WIDGET_IMAGE "@uikit/image"
#define UI_WIDGET_CANVAS "@uikit/canvas"

#define UI_DYNAMIC_SIZE -1.0f // Dynamic size indicator

// Define a typedef for a pointer to UIWidgetData
typedef void* UIWidgetData;

#include <uikit/alignment.h>
#include <uikit/color.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * UIWidgetBase structure representing the base structure for all UI widgets.
 * This structure contains common properties for all widgets.
 */
typedef struct {
    const char* __widget_type; /**< Type tag ("@uikit/text", "@uikit/button", ...); first field of every widget data struct. */
} UIWidgetBase;

/**
 * Fast widget-type compare. Used in the render dispatch (called per
 * widget per frame, ~20× per call). Every UI_WIDGET_* tag is a single
 * string literal pooled by the toolchain (MSVC /GF, GCC/Clang
 * .rodata.str1.1 with SHF_MERGE|SHF_STRINGS), so the same tag has the
 * same address across TUs in practice and the pointer compare is a
 * single CMP. The strcmp fallback keeps the function correct even if
 * the linker ever decides not to merge a particular constant.
 */
static inline int UIWidget_TypeIs(const char* a, const char* b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    return strcmp(a, b) == 0;
}

/**
 * UIMarginsObject structure representing the margins of a widget.
 * It contains properties for left, top, right, and bottom margins.
 */
typedef struct UIMarginsObject {
    const char* __widget_type; /**< Type tag (unused in practice; kept for layout parity). */

    float marginLeft;          /**< Space reserved on the left edge (pixels). */
    float marginTop;           /**< Space reserved on the top edge (pixels). */
    float marginRight;         /**< Space reserved on the right edge (pixels). */
    float marginBottom;        /**< Space reserved on the bottom edge (pixels). */
} UIMarginsObject;


/**
 * UIWidget structure representing a UI widget.
 * It contains properties for position, visibility, and a pointer to the actual widget data.
 */
typedef struct {
    char* id;             /**< User-assigned identifier for lookups (UIChildren_GetById). */
    float x;              /**< X position in parent space (pixels). */
    float y;              /**< Y position in parent space (pixels). */
    int z;                /**< Stacking order; higher draws on top of lower. */
    int visible;          /**< 0 = skipped during render and hit-testing, 1 = drawn. */
    float rotation;       /**< Rotation around the widget centre, in degrees. */
    float* width;         /**< Explicit width pointer; NULL = dynamic (intrinsic size). */
    float* height;        /**< Explicit height pointer; NULL = dynamic. */
    float opacity;        /**< [0..1] alpha multiplier applied to the whole subtree. */
    UIAlignment* alignment; /**< Optional anchor rules; NULL = absolute positioning. */
    UIWidgetData parent;    /**< Owning parent (UIWidget*) or NULL for root. */

    /**
     * Generic keyboard-focus flag. Updated by UIWidget_SetFocus and the
     * mouse-down dispatchers; mirrored to widget-specific focused
     * fields (UITextField.focused, UITextArea.focused, UIText.focused)
     * for the widgets that already had them. Read it via
     * UIWidget_IsFocused.
     */
    int focused;

    /**
     * When non-zero, any widget anchored to this one (via UIAlignment with
     * this widget as target) is rendered with an SDL clip rect set to
     * this widget's bounds — overflow is hidden. Useful when a sibling
     * "follower" chip would otherwise extend past its parent card. The
     * widget's OWN draw is unaffected; only anchored children are clipped.
     * Off by default for backwards compatibility.
     */
    int clipChildren;

    /**
     * Z-order event occlusion control. When 0 (the DEFAULT) this widget
     * OCCLUDES input events: an event (mouse wheel/scroll, button click,
     * hover) whose point falls inside this widget's bounds (or the bounds of
     * an opaque descendant) is consumed by the topmost subtree and does NOT
     * leak to lower-z sibling subtrees underneath it — so a modal/overlay
     * stops scroll/clicks from reaching the editor behind it.
     *
     * Set to 1 to make the widget transparent to events: the event also
     * passes through to whatever sits below it. Mirrors `visible`/`clipChildren`
     * — lives on every widget, defaults off (occlude).
     */
    int propagatingEvents;

    /**
     * Per-child cross-axis alignment inside a parent Stack, overriding the
     * Stack's own `align` for THIS child. 0 = inherit the stack; 1 = start,
     * 2 = center, 3 = end (mapped to the cross axis: left/center/right in a
     * vertical stack, top/center/bottom in a horizontal one). Lets a single
     * `Text(align: left)` sit left in an otherwise-centered column.
     */
    int selfAlign;

    /**
     * Outer margins (pixels) honoured by container layout (UIStack). Space
     * reserved OUTSIDE the widget's box: a Stack offsets the item by the
     * leading margin and advances its cursor past the trailing one, so a
     * single child can push itself away from its siblings/edges. 0 = none.
     */
    float marginLeft;
    float marginTop;
    float marginRight;
    float marginBottom;

    /**
     * Optional key-down callback. Fires on EVERY key press (keyboard isn't
     * spatial, so there's no hit-test) for every widget that set one — the
     * handler decides whether the key is relevant. `key` is the SDL key name
     * ("A", "Return", "Escape", "Space", …); `mods` is the SDL keymod bitmask.
     */
    void (*onKeyDown)(void* self, const char* key, int mods, void* userdata);
    void* onKeyDownUserdata;

    UIWidgetData data; /**< Concrete widget payload (UIRectangle*, UIText*, ...). */

    /**
     * Authored position inside a freeLayout parent. After the first paint,
     * x/y are window-absolute (hit-testing reads them between frames).
     * freeAbs* is the absolute this parent last wrote; if x/y still match it,
     * freeLocal* is the offset to reapply when the parent moves (scroll).
     * A signal or place() that overwrites x/y is a new local and is recaptured.
     * Appended so existing field offsets stay stable for already-built hosts.
     */
    float freeLocalX;
    float freeLocalY;
    float freeAbsX;
    float freeAbsY;
    int   freeLocalSet;

    /**
     * Optional fill gradient drawn UNDER the widget's own paint (any type).
     * Lets Stack/Button/Image/… share the same `gradientFrom`/`gradientTo`
     * MUI props without wrapping in a Rectangle.
     */
    int     hasFillGradient;
    UIColor fillGrad1;
    UIColor fillGrad2;
    int     fillGradMode;       /**< 0=V, 1=H, 2=diag TL→BR, 3=diag TR→BL. */

    /**
     * Soft floor reflection: after the widget draws, a faded mirror strip is
     * painted below it. `reflection` is height as a fraction of the widget
     * (0 = off, typical 0.25–0.45). `reflectionOpacity` scales the strip.
     */
    float reflection;
    float reflectionOpacity;

    /**
     * Moving sheen highlight (0 = off, 0.15–0.6 typical). Uses wall-clock
     * time so Glass/cards get a subtle living highlight without host code.
     */
    float sheen;

    /** CSS-like transform: applied in RenderSingleWidget_Inner before paint. */
    float scaleX;
    float scaleY;
    float translateX;
    float translateY;
    /** Transform origin as a fraction of the box (0..1). Default centre (0.5). */
    float originX;
    float originY;

    /**
     * overflow:hidden — clip descendants + own paint to the widget AABB.
     * `clipRadius` is recorded for API parity; SDL clip is axis-aligned only
     * (rounded mask is best-effort via clipChildren — no corner eraser yet).
     * SetOverflowClip also enables clipChildren.
     */
    int   overflowClip;
    float clipRadius;

    /** Multi-stop widget fill gradient (2–4). When <=2, fillGrad1/2 are used. */
    UIColor fillGradStops[4];
    int     fillGradStopCount;

    /**
     * CSS filter:blur(px). Desktop: true separable Gaussian (σ≈px/2) for
     * regions ≤512²; larger/Web falls back to mip dual-filter. 0 = off.
     */
    float filterBlur;
    /** CSS backdrop-filter:blur — blurs content behind this widget. 0 = off. */
    float backdropBlur;
    /** 0=normal, 1=add, 2=multiply, 3=screen (SDL blend around widget paint). */
    int blendMode;

    float minWidth;
    float minHeight;
    float maxWidth;
    float maxHeight;
    float aspectRatio;
    float flexGrow;
    float flexShrink;

    int hovered;
    int pressed;
    UIColor hoverBackground;
    int hasHoverBackground;
    float hoverOpacity;   /**< <0 = unset. */
    float hoverScale;     /**< <0 = unset (absolute scale on hover). */
    UIColor focusRingColor;
    float focusRingWidth;
    unsigned transitionMs;
    int transitionEase;

    /** 0=flow, 1=absolute (free-layout parent), 2=fixed (viewport insets), 3=sticky. */
    int   positionMode;
    float stickyTop;     /**< Inset px; <0 = unset. */
    float stickyRight;
    float stickyBottom;
    float stickyLeft;
    int   gridColumnSpan;/**< Default 1 — UIGrid placement. */
    int   gridRowSpan;
} UIWidget;

/**
 * An alias for `UIWidget_Create` function.
 * @param data Pointer to the widget data (e.g., UIRectangle, UIText, etc.).
 * @return A pointer to the created UIWidget object.
 */
UIWidget* widgc(UIWidgetData data);

/**
 * An alias for `UIWidget_Create` function with size parameters.
 * @param data Pointer to the widget data (e.g., UIRectangle, UIText, etc.).
 * @param width Pointer to the width value (float).
 * @param height Pointer to the height value (float).
 * @return A pointer to the created UIWidget object.
 */
UIWidget* widgcs(UIWidgetData data, float width, float height);

/**
 * Creates a UIWidget object with the specified data.
 * @param data Pointer to the widget data (e.g., UIRectangle, UIText, etc.).
 * @return A pointer to the created UIWidget object.
 */
UIWidget* UIWidget_Create(UIWidgetData data);

/**
 * Sets the ID of the UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @param id Unique identifier for the widget.
 * @return Pointer to the updated UIWidget object.
 */
UIWidget* UIWidget_SetId(UIWidget* widget, const char* id);

/**
 * Sets the size of the UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @param width Pointer to the width value (float).
 * @param height Pointer to the height value (float).
 * @return Pointer to the updated UIWidget object.
 */
UIWidget* UIWidget_SetSize(UIWidget* widget, float width, float height);

/**
 * Sets the position of the UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @param x X-coordinate of the widget.
 * @param y Y-coordinate of the widget.
 * @return Pointer to the updated UIWidget object.
 */
UIWidget *UIWidget_SetPosition(UIWidget *widget, float x, float y);

/**
 * Sets the z-index of the UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @param z Z-index value.
 * @return Pointer to the updated UIWidget object.
 */
UIWidget *UIWidget_SetZIndex(UIWidget* widget, int z);

/**
 * Sets the visibility of the UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @param visible Visibility flag (1 for visible, 0 for hidden).
 * @return Pointer to the updated UIWidget object.
 */
UIWidget *UIWidget_SetVisible(UIWidget *widget, int visible);

/**
 * Marks `widget` as a clipping ancestor: any widget anchored to it via
 * UIAlignment is rendered with an SDL clip rect set to this widget's
 * own bounds. Draws that would extend past the bounds are cut off.
 * Useful for "card" containers where overflowing children would look
 * broken.
 *
 * Pass `enabled = 0` to disable (the default). The widget's own draw
 * is never affected — only anchored followers.
 *
 * @return The widget, for chaining.
 */
UIWidget* UIWidget_SetClipChildren(UIWidget* widget, int enabled);

/** True when clipChildren was previously enabled on `widget`. */
int       UIWidget_GetClipChildren(const UIWidget* widget);

/**
 * Controls z-order event occlusion for this widget. By default (`enabled = 0`)
 * the widget occludes events: any wheel/click/hover whose point falls inside it
 * is consumed by this subtree and never reaches lower-z widgets behind it. Pass
 * `enabled = 1` to let events pass through to whatever is below as well.
 *
 * @return The widget, for chaining.
 */
UIWidget* UIWidget_SetPropagatingEvents(UIWidget* widget, int enabled);

/** True when this widget lets events pass through to widgets behind it. */
int       UIWidget_GetPropagatingEvents(const UIWidget* widget);

/**
 * Z-order event-occlusion query used by the input dispatchers.
 *
 * The event loop (app.c) computes, once per spatial event, the topmost
 * NON-propagating widget whose bounds cover the event point (the "occluder").
 * A dispatcher calls this for each candidate leaf target it is about to deliver
 * to: it returns 1 when the leaf may receive the event (no occluder, the leaf
 * IS the occluder, or the leaf sits on top of it), and 0 when the leaf is hidden
 * BEHIND the occluder and must be skipped. With no occluder active it always
 * returns 1, so the call is a safe no-op outside an event dispatch.
 */
int       UIWidget_EventOcclusionAllows(const UIWidget* leaf);

/**
 * Generic keyboard focus control. Works on ANY widget (button, text
 * field, slider, ...). When focusing, the previously focused widget is
 * blurred first, so only one widget at a time owns keyboard focus.
 *
 * For text-input widgets (UITextField, UITextArea) this also drives
 * SDL_StartTextInput / SDL_StopTextInput on the active window.
 *
 * Returns the widget for chaining.
 */
UIWidget* UIWidget_SetFocus(UIWidget* widget, int focused);

/** True when this widget currently has keyboard focus. */
int       UIWidget_IsFocused(const UIWidget* widget);

/** 1 while `widget` is still in the active window tree (identity compare only). */
int       UIWidget_IsLive(const UIWidget* widget);
/** Same for a widget data block (e.g. the UIText* stored in UIWidget::data). */
int       UIWidget_IsLiveData(const void* widgetData);

/**
 * Returns the widget that currently has keyboard focus, or NULL when
 * no widget is focused. Pointer is borrowed; do not free.
 */
UIWidget* UIWidget_GetFocused(void);

/** Clears focus from whatever widget currently owns it. */
void      UIWidget_ClearFocus(void);

/** Drops the cached focus owner WITHOUT dereferencing it. Call before freeing
 *  the widget tree (e.g. in UIApp_SetChildren) so a later focus change can't
 *  blur a now-freed widget. */
void      UIWidget_InvalidateFocus(void);

/**
 * Reverse-lookup: finds the UIWidget in the active window's children
 * whose `data` matches the given pointer. Returns NULL when not found.
 * Used by widget-type-specific helpers (UITextField_SetFocus, etc.)
 * that want to flow through the generic focus system.
 */
UIWidget* UIWidget_FindByData(void* data);

/**
 * Destroys the UIWidget object and frees its memory.
 * @param widget Pointer to the UIWidget object to be destroyed.
 * @return None.
 */
void UIWidget_Destroy(UIWidget* widget);

/**
 * Binding ownership hook: `freeFn(userdata)` runs when the widget identified by
 * `owner` (its data pointer, e.g. the UIButton*, or the UIWidget* itself) is
 * destroyed by UIWidget_Destroy (deferred to the next UIWidget_FlushOwned).
 * Language bindings attach the closure state behind a callback's userdata here
 * once the widget is handed to a parent, so it lives as long as the widget
 * instead of leaking. Main thread only.
 */
typedef void (*UIOwnedFreeFn)(void* userdata);
void UIWidget_AttachOwned(const void* owner, void* userdata, UIOwnedFreeFn freeFn);
/** Main thread only. Test an active owner/token pair without dereferencing
 * either pointer. Retired hooks stop matching immediately, before freeFn runs.
 * Bindings must keep a unique token alive until their last possible callback. */
int UIWidget_HasOwned(const void* owner, const void* userdata);
/** Internal: retire every hook attached to `owner` (called by UIWidget_Destroy). */
void UIWidget__ReleaseOwned(const void* owner);
/**
 * Runs the freeFn of every retired hook. Called by the app at the top of each
 * frame and on shutdown — never while a widget callback is on the stack.
 */
void UIWidget_FlushOwned(void);

/**
 * Sets the alignment of a widget within its parent.
 * @param widget Pointer to the UIWidget object.
 * @param alignment UIAlignment object specifying the alignment.
 * @return None.
 */
void UIWidget_SetAlignment(UIWidget* widget, UIAlignment alignment);

/**
 * Sets the parent of a UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @param parent Pointer to the parent UIWidget object.
 * @return Pointer to the updated UIWidget object.
 */
UIWidget* UIWidget_SetParent(UIWidget* widget, UIWidget* parent);

/**
 * Links every direct child of a container widget (Stack / Glass / Grid /
 * Rectangle / Dialog / TabView / Scroll content) to `widget` via
 * UIWidget_SetParent, then relayouts. Call after widgcs() so children that
 * received `anchor:` / SetAlignmentByParent before the parent Widget existed
 * resolve against this container.
 */
void UIWidget_AdoptChildren(UIWidget* widget);

/**
 * Gets the parent of a UIWidget object.
 * @param widget Pointer to the UIWidget object.
 * @return Pointer to the parent UIWidget object.
 */
UIWidget* UIWidget_GetParent(UIWidget* widget);

/**
 * Sets the alignment of a widget based on its parent.
 * @param widget Pointer to the UIWidget object.
 * @param valign Vertical alignment (e.g., UI_ALIGN_V_CENTER).
 * @param halign Horizontal alignment (e.g., UI_ALIGN_H_CENTER).
 * @return None.
 */
void UIWidget_SetAlignmentByParent(UIWidget* widget, uint8_t valign, uint8_t halign);

/**
 * Sets this widget's per-child cross-axis alignment inside a parent Stack,
 * overriding the Stack's `align` for this child only.
 * @param widget Pointer to the UIWidget object.
 * @param align 0 = inherit the stack, 1 = start, 2 = center, 3 = end.
 */
void UIWidget_SetSelfAlign(UIWidget* widget, int align);

/**
 * Sets this widget's outer margins (pixels), honoured by container layout
 * (UIStack offsets the item by the leading margin and advances past the
 * trailing one).
 * @param widget Pointer to the UIWidget object.
 * @param left   Left margin.
 * @param top    Top margin.
 * @param right  Right margin.
 * @param bottom Bottom margin.
 */
void UIWidget_SetMargin(UIWidget* widget, float left, float top, float right, float bottom);

/**
 * Sets a key-down callback on this widget. It fires on every key press (with
 * the SDL key name + mod bitmask); the handler itself decides which keys it
 * cares about. Pass NULL to clear.
 */
void UIWidget_SetOnKeyDown(UIWidget* widget,
                           void (*cb)(void* self, const char* key, int mods, void* userdata),
                           void* userdata);

// UIWidget_DispatchKeyDown(UIChildren*, ...) is declared in children.h (which
// owns the UIChildren type), to avoid a circular include here.

/**
 * Gets the vertical target of a UIAlignment object.
 * @param alignment Pointer to the UIAlignment object.
 * @return Pointer to the vertical target UIWidget object.
 */
UIWidget* UIAlignment_GetVTarget(UIAlignment* alignment);

/**
 * Gets the horizontal target of a UIAlignment object.
 * @param alignment Pointer to the UIAlignment object.
 * @return Pointer to the horizontal target UIWidget object.
 */
UIWidget* UIAlignment_GetHTarget(UIAlignment* alignment);

/**
 * Gets the vertical alignment value of a UIAlignment object.
 * @param alignment Pointer to the UIAlignment object.
 * @return Vertical alignment value (e.g., UI_ALIGN_V_CENTER).
 */
void UIAlignment_Align(UIWidget* widget);

/**
 * Paint a 2-stop linear gradient behind any widget (`mode`: 0=V 1=H 2/3=diag).
 * Drawn in the common render path before the typed paint.
 */
UIWidget* UIWidget_SetFillGradient(UIWidget* widget, UIColor c1, UIColor c2, int mode);
UIWidget* UIWidget_ClearFillGradient(UIWidget* widget);

/**
 * Soft floor reflection under the widget. `heightFrac` of the widget height
 * (0 disables); `opacity` scales the strip (typical 0.2–0.45).
 */
UIWidget* UIWidget_SetReflection(UIWidget* widget, float heightFrac, float opacity);

/** Moving sheen highlight strength (0 disables). */
UIWidget* UIWidget_SetSheen(UIWidget* widget, float strength);

/**
 * Tween `widget->opacity` to `to` over `durationMs`. `ease` is a UIEase value
 * (pass 0 for linear). Returns 1 on success.
 */
int UIWidget_FadeTo(UIWidget* widget, float to, unsigned durationMs, int ease);
int UIWidget_FadeFromTo(UIWidget* widget, float from, float to,
                        unsigned durationMs, unsigned delayMs, int ease);

UIWidget* UIWidget_SetScale(UIWidget* widget, float sx, float sy);
UIWidget* UIWidget_SetTranslate(UIWidget* widget, float tx, float ty);
UIWidget* UIWidget_SetTransformOrigin(UIWidget* widget, float ox, float oy);
UIWidget* UIWidget_SetOverflowClip(UIWidget* widget, int enabled, float radius);
UIWidget* UIWidget_SetFillGradientStops(UIWidget* widget, UIColor* colors, int count, int mode);
UIWidget* UIWidget_SetFilterBlur(UIWidget* widget, float blur);
UIWidget* UIWidget_SetBackdropBlur(UIWidget* widget, float blur);
UIWidget* UIWidget_SetBlendMode(UIWidget* widget, int mode);
UIWidget* UIWidget_SetMinSize(UIWidget* widget, float minW, float minH);
UIWidget* UIWidget_SetMaxSize(UIWidget* widget, float maxW, float maxH);
UIWidget* UIWidget_SetAspectRatio(UIWidget* widget, float ratio);
UIWidget* UIWidget_SetFlex(UIWidget* widget, float grow, float shrink);
UIWidget* UIWidget_SetHoverStyle(UIWidget* widget, UIColor bg, int hasBg,
                                 float hoverOpacity, float hoverScale);
UIWidget* UIWidget_SetFocusRing(UIWidget* widget, UIColor color, float width);
UIWidget* UIWidget_SetTransition(UIWidget* widget, unsigned ms, int ease);
UIWidget* UIWidget_SetPositionMode(UIWidget* widget, int mode);
UIWidget* UIWidget_SetStickyInsets(UIWidget* widget, float top, float right, float bottom, float left);
UIWidget* UIWidget_SetGridSpan(UIWidget* widget, int colSpan, int rowSpan);

/** Recompute generic hovered/pressed from a hit-test walk (called from input). */
void UIWidget_DispatchPointerState(void* children, float x, float y, int buttonsDown);
/* Visual-only material tracker. 0 move, 1 left-down, 2 left-up, 3 cancel. */
void UIWidget_DispatchMaterialPointer(void* children, float x, float y, int phase);

float UIWidget_ClampWidth(UIWidget* widget, float w);
float UIWidget_ClampHeight(UIWidget* widget, float h);

// Allocator override hook. Placed at the very bottom on purpose - the
// stdlib.h above must be processed BEFORE mimalloc-override.h defines
// its malloc/free macros, otherwise the system prototypes get mangled.
#include <uikit/mocida_alloc.h>

#endif // UIKIT_WIDGET_H
