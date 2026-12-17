#ifndef MOCIDA_UIKIT_NATIVE_H
#define MOCIDA_UIKIT_NATIVE_H

#include <stdint.h>
#include <uikit/canvas_painter.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Independent of SDL. All text is UTF-8; coordinates are logical desktop
 * points/DIPs measured from the upper left of the content area. */
enum {
    UI_NATIVE_TEXT = 1,
    UI_NATIVE_BUTTON,
    UI_NATIVE_TOGGLE,
    UI_NATIVE_SLIDER,
    UI_NATIVE_INPUT,
    UI_NATIVE_IMAGE,
    UI_NATIVE_PROGRESS, /* determinate and read-only; min/max fixed for each run */
    UI_NATIVE_CHECKBOX, /* 0/1, native check action */
    UI_NATIVE_SCROLL,   /* native viewport: see axis and document fields below */
    UI_NATIVE_TABS,     /* static labels, native single-selection tab bar */
    UI_NATIVE_SEGMENTED, /* static labels, native single-selection radio group */
    UI_NATIVE_SEGMENTED_SYSTEM_GLASS, /* AppKit 26 glass; stock segmented elsewhere */
    UI_NATIVE_TEXTAREA = 32, /* multiline plain text, LF-delimited UTF-8 */
    UI_NATIVE_TABS_DYNAMIC, /* mutable selection and item sidecar; see RunTree */
    UI_NATIVE_DIALOG /* owned modal card; text = title, value = visibility (0 or 1) */,
    UI_NATIVE_GESTURE = 35, /* pointer surface; see gesture event enum below */
    UI_NATIVE_FILE_DROP, /* native local file drop, see onEvent text contract */
    UI_NATIVE_ICON = 43, /* fitted static local image or AppKit system symbol */
    UI_NATIVE_VIDEO = 37, /* optional local-only movie, see file/flags slots below */
    UI_NATIVE_WEBVIEW = 38, /* optional stock browser; text = literal web URL */
    /* top-level only; onEvent value = 1 after main-page load, borrowed title if ready;
     * value = -1 means asynchronous Windows browser initialization failed. */
    UI_NATIVE_POPUP = 39, /* nonmodal top-level card; value = visibility (0 or 1) */
    UI_NATIVE_MATERIAL_REGION = 64 /* portable in-app material; no system effect */,
    UI_NATIVE_RECTANGLE = 70,       /* decorative, top-level; ARGB in textColor; radius in minimum */
    UI_NATIVE_MOUSE_AREA,          /* transparent top-level input; maximum = pointer event bitmask */
    UI_NATIVE_CANVAS,              /* top-level owner-painted surface, not a pointer target */
    UI_NATIVE_LINK = 84 /* stock link; text = label, assetPath = immutable trusted URL */,
    UI_NATIVE_RADIO = 90           /* grouped native option: see UINativeControl below */
};

/* UINativeControl.value for UI_NATIVE_GESTURE is a mask of 1 << (kind - 1).
 * minimum is hold time in ms and maximum is the minimum drag distance in DIPs.
 * onEvent receives the event kind as value and borrowed UTF-8 "x,y,dx,dy,dir":
 * window-relative pointer location, total translation from press, and swipe
 * direction (0 for other events; 1 left, 2 right, 3 up, 4 down). */
enum {
    UI_NATIVE_TAP = 1,
    UI_NATIVE_DOUBLE_TAP,
    UI_NATIVE_LONG_PRESS,
    UI_NATIVE_DRAG_START,
    UI_NATIVE_DRAG_CHANGE,
    UI_NATIVE_DRAG_END,
    UI_NATIVE_SWIPE,
    UI_NATIVE_GESTURE_ENTER,
    UI_NATIVE_GESTURE_LEAVE,
    UI_NATIVE_GESTURE_MASK = (1 << UI_NATIVE_GESTURE_LEAVE) - 1
};

/* UI_NATIVE_RECTANGLE: value is a shape fill mode. Linear modes use
 * textColor = opaque first ARGB and maximum = opaque second RGB (0xRRGGBB).
 * Solid filling retains the original zero-value contract. */
enum {
    UI_NATIVE_SHAPE_SOLID = 0,
    UI_NATIVE_SHAPE_VERTICAL,
    UI_NATIVE_SHAPE_HORIZONTAL,
    UI_NATIVE_SHAPE_DIAGONAL,
    UI_NATIVE_SHAPE_DIAGONAL_ALT,
    UI_NATIVE_SHAPE_GRADIENT_LIMIT = 16
};

/* Immutable UINativeControl.value for UI_NATIVE_TEXTAREA. */
enum {
    UI_NATIVE_TEXTAREA_WRAP = 0,
    UI_NATIVE_TEXTAREA_NOWRAP
};

/* MouseArea onEvent receives one of these values. The legacy value=0
 * passes no text. Set value=UI_NATIVE_MOUSE_COORDINATES to receive a "x,y"
 * payload: rounded logical coordinates in the root client at the time of
 * the original event, independent of moving controls or capture. Coordinates
 * on a synthetic capture-loss event are unspecified. Build maximum
 * with 1u << event, or zero for the legacy click-only contract. Drag begins
 * after 4 logical points of movement and replaces click; end also reports
 * capture loss. Hover tracks the surface itself, not child controls. */
enum {
    UI_NATIVE_MOUSE_CLICK = 1,
    UI_NATIVE_MOUSE_PRESS,
    UI_NATIVE_MOUSE_ENTER,
    UI_NATIVE_MOUSE_LEAVE,
    UI_NATIVE_MOUSE_MOVE,
    UI_NATIVE_MOUSE_DRAG_START,
    UI_NATIVE_MOUSE_DRAG,
    UI_NATIVE_MOUSE_DRAG_END,
    UI_NATIVE_MOUSE_EVENTS_MASK = 0x1fe,
    UI_NATIVE_MOUSE_DRAG_MASK = 0x1c0
};
enum { UI_NATIVE_MOUSE_COORDINATES = 1 };

enum {
    UI_NATIVE_FIT_CONTAIN = 0,
    UI_NATIVE_FIT_COVER,
    UI_NATIVE_FIT_STRETCH,
    UI_NATIVE_FIT_INTRINSIC, /* image pixels in logical units, clip at the top left */
    UI_NATIVE_FIT_CENTER     /* intrinsic size, centered in the box */
};

/* Icon slots: assetPath = canonical local PNG/JPEG (value 0), or ASCII SF
 * symbol name (value 1 on AppKit). minimum = radius 0..512 DIP, maximum =
 * nearest interpolation flag (0 or 1), textColor = ARGB tint (0 = identity).
 * A built-in name maps to the app's local bundle asset; it is not artwork. */
const char *UINative_IconFallbackKey(const char *symbol);

/* Immutable Video controls: assetPath is a canonical local file; value is
 * these flags, minimum is radius (0..512 DIP), maximum is volume (0..1000).
 * imageFit uses CONTAIN, COVER or STRETCH. No media callbacks or UI controls. */
enum {
    UI_NATIVE_VIDEO_AUTOPLAY = 1,
    UI_NATIVE_VIDEO_REPEAT = 2,
    UI_NATIVE_VIDEO_MUTED = 4,
    UI_NATIVE_VIDEO_MASK = 7
};
/* 1 if the compiled desktop host has a native video path. Files/codecs and
 * their runtime plugins still need native asset verification. */
int UINative_VideoAvailable(void);

typedef struct UINativeFont {
    const char *family; /* exact alias, not a system-wide registration */
    const char *path;   /* canonical local single-face TTF/OTF */
} UINativeFont;

enum {
    UI_NATIVE_UNAVAILABLE = 0, /* no native window shown; auto may try SDL */
    UI_NATIVE_COMPLETE = 1,    /* closed normally */
    UI_NATIVE_INVALID = -1,    /* invalid arguments */
    UI_NATIVE_ERROR = -2       /* post-launch error; never replay callbacks */
};

enum {
    UI_NATIVE_PROBE = 1,       /* hidden create, activate first button, close */
    UI_NATIVE_DARK = 2,
    UI_NATIVE_HIDDEN = 4       /* run normally without showing the window */
};

enum {
    UI_NATIVE_MATERIAL_NONE = 0,
    UI_NATIVE_MATERIAL_GLASS,
    UI_NATIVE_MATERIAL_METAL,
    UI_NATIVE_MATERIAL_VIBRANCY
};

/* A portable regional decoration, painted by the native host. Its samples come
 * from content that the app has provided, never another window or desktop.
 * There is no new field in UINativeControl: the initializer fills the
 * existing kind-specific slots without changing the control ABI. */
enum {
    UI_NATIVE_ALLOY_CHROME = 0,
    UI_NATIVE_ALLOY_GOLD,
    UI_NATIVE_ALLOY_GUNMETAL,
    UI_NATIVE_ALLOY_ROSE,
    UI_NATIVE_MATERIAL_REGION_LIMIT = 16
};

typedef struct UINativeRegionStyle {
    int32_t material; /* UI_NATIVE_MATERIAL_GLASS, METAL or VIBRANCY */
    uint32_t tint; /* 0 = recipe default, or opaque 0xFFRRGGBB */
    float radius; /* 0..512 DIP */
    float blur; /* 0..32 DIP; liquid glass only */
    float opacity; /* 0..1; glass/vibrancy tint, metal coverage */
    float refraction; /* 0..1; liquid glass only */
    int32_t alloy; /* UI_NATIVE_ALLOY_*; metal only */
    int32_t pointerLight; /* 0/1 */
} UINativeRegionStyle;

enum {
    UI_NATIVE_RADIO_DISABLED = 1,
    UI_NATIVE_RADIO_LINK = 2 /* native push-like face, with radio behavior */
};

/* Radio: minimum is an immutable group id (1..1024); maximum is a bitset
 * of the flags above; value is the selected flag (0/1), with
 * exactly one selected option per group. Activating a new option reports
 * its index, value = 1 and no text. Label and focus stay native. */
typedef struct UINativeControl {
    int32_t kind;
    const char *text;
    int32_t x, y, width, height;
    int32_t value, minimum, maximum;
    int32_t fontSize; /* 0 uses the platform font */
    int32_t bold;
    const char *assetPath; /* canonical local PNG/JPEG/video; trusted URL for LINK */
    const char *fontFamily; /* alias declared in fonts, or an installed family */
    int32_t imageFit;
    int32_t italic;
    uint32_t textColor; /* text: 0 = theme; rectangle: opaque 0xFFRRGGBB */
} UINativeControl;

/* Sets the region's kind and paint slots but leaves geometry and text alone.
 * Returns 0 on invalid style; does not alter the control on failure. Geometry
 * should not overlap unrelated native widgets. Regions are top-level today. */
int UINative_InitMaterialRegion(UINativeControl *control, const UINativeRegionStyle *style);

/* Optional immutable sidecar for each control, including top-level controls.
 * A parent precedes its child and denotes a scroll, dialog or popup. Child
 * coordinates are relative to its document/card, not the window. Scrolls may
 * nest; index bars and the single allowed dialog must be top-level. The single
 * popup is the final top-level control, followed only by its plain leaves.
 * A dialog owns plain leaves. A scroll's value is an immutable UI_NATIVE_SCROLL_*
 * direction (zero is the legacy vertical default). For horizontal scrolling,
 * minimum is the fixed document width. contentHeight is the fixed document
 * height. Reserve UI_NATIVE_SCROLL_GUTTER DIPs on fixed axes for any
 * perpendicular system scrollbar. Labels are static except for dynamic tabs. */
enum {
    UI_NATIVE_SCROLL_HORIZONTAL = 1,
    UI_NATIVE_SCROLL_VERTICAL = 2,
    UI_NATIVE_SCROLL_BOTH = UI_NATIVE_SCROLL_HORIZONTAL | UI_NATIVE_SCROLL_VERTICAL
};

enum {
    UI_NATIVE_SCROLL_GUTTER = 24,
    UI_NATIVE_TABS_MIN = 2,
    UI_NATIVE_TABS_MAX = 8
};

typedef struct UINativeContainerInfo {
    int32_t parent;           /* -1 = top level */
    int32_t contentHeight;    /* scroll only; 0 elsewhere */
    const char *const *items; /* tabs/segments only; NULL elsewhere */
    int32_t itemCount;        /* tabs/segments only; 0 elsewhere */
} UINativeContainerInfo;

typedef struct UINativeView {
    const char *title;
    int32_t width, height, minWidth, minHeight;
    int32_t flags, material;
    UINativeControl *controls;
    int32_t count;
    void *userData;
    /* Values: button click = 1, toggle/checkbox = 0/1, slider = position, input =
     * text (also TextArea, with LF line endings; valid during this call only),
     * tabs/segments = zero-based index,
     * MouseArea = UI_NATIVE_MOUSE_* code masked by control.maximum.
     * file drop = 1 with a borrowed absolute UTF-8 path. A drop can deliver one
     * callback per file (maximum 128). The host does not open dropped files.
     * WebView finished loading = 1 with a borrowed page title (may be NULL).
     * Update controls to change the UI.
     * Return nonzero to close the view. Do not change count or kinds. */
    int (*onEvent)(void *userData, int32_t index, int32_t value, const char *text);
    /* May update geometry. Called on resize, before repositioning controls. */
    void (*onLayout)(void *userData, int32_t width, int32_t height);
    /* Optional file watcher: return nonzero to close for a reload. */
    int (*onPoll)(void *userData);
    /* Assets are immutable for the duration of a run. No system install. */
    const UINativeFont *fonts;
    int32_t fontCount;
} UINativeView;

/* Calls are synchronous, one view at a time, on the application UI thread.
 * Callers own the view, controls and all strings for the duration of Run;
 * changed text must remain valid after the callback. */
const char *UINative_Backend(void);
/* 1 when the native browser was built and its platform runtime is available. */
int UINative_WebViewAvailable(void);
/* Accept a bounded, literal ASCII HTTP(S) URL with authority and no credentials.
 * Native Links emit index, value=1, text=URL on actual OS activation. The
 * caller chooses whether to open it: hosting a raw link alone opens nothing.
 * UINative_OpenLink revalidates before invoking the OS default browser. */
int UINative_LinkUrlAllowed(const char *url);
int UINative_OpenLink(const char *url);
int UINative_Run(const UINativeView *view);
/* Tree uses the same callbacks and result codes; info has view->count entries.
 * For UI_NATIVE_TABS_DYNAMIC only, onEvent may replace that control's
 * itemCount (2 to 8), items pointer and labels, maximum (count minus one) and
 * value (valid zero-based selection). All pointers must remain valid until the
 * next callback or Run returns. The parent and control count/kinds stay fixed.
 * A model-driven selection change does not emit another event. A dialog's
 * visibility may change inside onEvent; the platform gates input to its
 * children while shown and the main form while hidden. */
int UINative_RunTree(const UINativeView *view, const UINativeContainerInfo *info);
/* Optional immutable sidecar, indexed exactly like the controls (NULL paint
 * for every non-Canvas slot). A Canvas paints when invalidated or resized,
 * not on an animation timer. Paint/userData are borrowed until Run returns.
 * The host first clears the Canvas to its theme paper. The frame is clipped
 * to local Canvas bounds. A false paint result after launch closes the view
 * with UI_NATIVE_ERROR. Do not re-enter the UI host from a paint callback. */
typedef struct UINativeCanvasBinding {
    UICanvasPaint paint;
    void *userData;
} UINativeCanvasBinding;

int UINative_RunCanvasTree(const UINativeView *view, const UINativeContainerInfo *info,
                           const UINativeCanvasBinding *canvases);
/* UI thread only. Validate and decode a proposed view's assets without
 * opening a window or invoking callbacks. May be called inside onPoll.
 * Returns 1 if assets are usable now; 0 on invalid input or failure.
 * This does not reserve files or guarantee future window creation. */
int UINative_CheckAssets(const UINativeView *view);
int UINative_CheckTreeAssets(const UINativeView *view, const UINativeContainerInfo *info);
int UINative_CheckCanvasTreeAssets(const UINativeView *view, const UINativeContainerInfo *info,
                                  const UINativeCanvasBinding *canvases);
/* Check intrinsic dimensions before decoding pixels. Returns 1 on success,
 * 0 on a missing/unsupported/oversized image or a native-disabled build. */
int UINative_ImageSize(const char *path, int32_t *width, int32_t *height);

#ifdef __cplusplus
}
#endif
#endif
