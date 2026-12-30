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
    UI_NATIVE_BUTTON, /* value 0 = enabled, 1 = disabled (mutable) */
    UI_NATIVE_TOGGLE,
    UI_NATIVE_SLIDER,
    UI_NATIVE_INPUT, /* value 1 = password, assetPath = optional literal placeholder */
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
    UI_NATIVE_VIDEO = 37, /* optional local-only movie, see file/flags slots below */
    UI_NATIVE_WEBVIEW = 38, /* optional stock browser; text = literal web URL */
    /* top-level only; onEvent value = 1 after main-page load, borrowed title if ready;
     * value = -1 means asynchronous Windows browser initialization failed. */
    UI_NATIVE_MATERIAL_REGION = 64 /* portable in-app material; no system effect */,
    UI_NATIVE_RECTANGLE = 70,       /* decorative, top-level; ARGB in textColor; radius in minimum */
    UI_NATIVE_MOUSE_AREA,          /* transparent top-level input; maximum = pointer event bitmask */
    UI_NATIVE_CANVAS,              /* top-level owner-painted surface, not a pointer target */
    UI_NATIVE_RADIO = 90,          /* grouped native option: see UINativeControl below */
    UI_NATIVE_LINK = 91,           /* activation reports 1. Optional immutable HTTP(S) assetPath opens on user action */
    UI_NATIVE_SPINNER = 92,        /* animated, read-only, 16..64 DIP square */
    UI_NATIVE_POPUP = 93           /* non-modal card; value = visible, textColor = opaque fill */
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

/* Win32 composed Canvas: set maximum to UI_NATIVE_CANVAS_KEYS on the
 * root Canvas to opt into keyboard and close notifications on slot 0.
 * KEY reports "virtual-key,ctrl,shift", CHAR one decimal UTF-16 unit.
 * CLOSE asks the host to return nonzero to accept a close request.
 * A nonzero fontSize on a composed root Canvas numbers its frame: while the
 * number stays the same the picture did too, and Win32 does not paint it again. */
enum { UI_NATIVE_CANVAS_KEYS = 1, UI_NATIVE_CANVAS_REDRAW = 2, UI_NATIVE_SIGNAL_REDRAW = 3, UI_NATIVE_CANVAS_KEY = 12,
       UI_NATIVE_CANVAS_CHAR = 13, UI_NATIVE_CANVAS_CLOSE = 14,
       UI_NATIVE_CANVAS_ESCAPE = 15 /* Escape was pressed in a composed view, whatever has the focus */ };

enum {
    UI_NATIVE_FIT_CONTAIN = 0,
    UI_NATIVE_FIT_COVER,
    UI_NATIVE_FIT_STRETCH,
    UI_NATIVE_FIT_INTRINSIC, /* image pixels in logical units, clip at the top left */
    UI_NATIVE_FIT_CENTER     /* intrinsic size, centered in the box */
};

/* Immutable Video controls: assetPath is a canonical local file; value is
 * these flags, minimum is radius (0..512 DIP), maximum is volume (0..1000).
 * imageFit uses CONTAIN, COVER or STRETCH. No media callbacks or UI controls. */
enum {
    UI_NATIVE_VIDEO_AUTOPLAY = 1,
    UI_NATIVE_VIDEO_REPEAT = 2,
    UI_NATIVE_VIDEO_MUTED = 4,
    UI_NATIVE_VIDEO_CONTROLS = 8, /* play, seek, speed and sound; hold for 2x */
    UI_NATIVE_VIDEO_CLOSE = 16,   /* with controls: a close button over the picture, see VideoState */
    UI_NATIVE_VIDEO_MASK = 31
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
    UI_NATIVE_HIDDEN = 4,      /* run normally without showing the window */
    UI_NATIVE_HOST_COMPOSITED = 8 /* host may present the whole window with per-pixel alpha while it is layered */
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

/* UI_NATIVE_RECTANGLE keeps its original solid rendering when imageFit = 0.
 * For styled fills imageFit is the mode below. Colors are straight ARGB:
 * textColor = first stop, value = second stop, bold = border. minimum is
 * corner radius in DIPs, maximum is inside stroke width in sixteenths.
 * UI_NATIVE_FILL_GLOW is UIKit only; desktop hosts refuse the view. It leaves the middle clear:
 * colors turn along the edge and fade inwards over textColor points (1..200). */
enum {
    UI_NATIVE_FILL_SOLID = 1, UI_NATIVE_FILL_VERTICAL, UI_NATIVE_FILL_HORIZONTAL,
    UI_NATIVE_FILL_DIAGONAL, UI_NATIVE_FILL_DIAGONAL_ALT, UI_NATIVE_FILL_RADIAL,
    UI_NATIVE_FILL_CONIC,
    UI_NATIVE_FILL_GLOW
};

/* UI_NATIVE_TEXT.value. The default remains a single, left-aligned line. */
enum {
    UI_NATIVE_TEXT_CENTER = 1,
    UI_NATIVE_TEXT_RIGHT = 2,
    UI_NATIVE_TEXT_WORD_WRAP = 4,
    /* UIKit only: headings, lists, bold, italic, `code` and links written as Markdown.
     * Desktop hosts refuse the view. */
    UI_NATIVE_TEXT_MARKDOWN = 8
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
    const char *assetPath; /* local PNG/JPEG or video, or an optional URL for Link */
    const char *fontFamily; /* alias declared in fonts, or an installed family */
    int32_t imageFit;
    int32_t italic;
    uint32_t textColor; /* text: 0 = theme; rectangle: see UI_NATIVE_FILL_* */
} UINativeControl;

/* Sets the region's kind and paint slots but leaves geometry and text alone.
 * Returns 0 on invalid style; does not alter the control on failure. Geometry
 * should not overlap unrelated native widgets. Regions are top-level today. */
int UINative_InitMaterialRegion(UINativeControl *control, const UINativeRegionStyle *style);

/* Optional immutable sidecar for each control, including top-level controls.
 * A parent precedes its child and denotes a scroll viewport, Dialog or Popup. Child coordinates
 * are relative to its document/card, not the window. Scrolls may nest; index bars
 * and the single allowed dialog must be top-level. A dialog owns plain leaves. A scroll's value is an immutable UI_NATIVE_SCROLL_*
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
     * text with value 0 (also TextArea, with LF line endings; valid during this call only).
     * Set maximum=1 on Input or TextArea for Enter or Ctrl/Cmd+S respectively.
     * This additional notification has value 1 and NULL text; edits still arrive separately.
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
    /* Optional file watcher: return nonzero to close for a reload.
     * UI_NATIVE_SIGNAL_REDRAW synchronizes live controls on every desktop host.
     * A Win32 composed Canvas may return UI_NATIVE_CANVAS_REDRAW to
     * repaint after an external update. */
    int (*onPoll)(void *userData);
    /* Assets are immutable for the duration of a run. No system install. */
    const UINativeFont *fonts;
    int32_t fontCount;
} UINativeView;

/* Calls are synchronous, one view at a time, on the application UI thread.
 * Callers own the view, controls and all strings for the duration of Run;
 * changed text must remain valid after the callback. */
const char *UINative_Backend(void);
/* Window commands for views that draw their own title bar. They act on the
 * view running on this thread. Without a running view they do nothing. */
typedef enum UINativeWindowCommand {
    UI_NATIVE_WINDOW_MINIMIZE = 1,
    UI_NATIVE_WINDOW_MAXIMIZE = 2, /* toggles maximize and restore */
    UI_NATIVE_WINDOW_CLOSE = 3
} UINativeWindowCommand;
#ifdef _WIN32
/* Applies to the next Win32 view created on this thread. Pass three zeros
 * to clear after an unsuccessful run. Sizes are logical client pixels.
 * Kept separate to preserve the UINativeView ABI for existing bindings. */
void UINative_Win32WindowOptions(int32_t customTitlebar, int32_t maxWidth, int32_t maxHeight);
/* Applies to the next Win32 view created on this thread; 0 clears it. When the
 * client area grows past the view's width/height, the content is drawn at up to
 * maxPercent/100 of its size (an effective DPI), so text, images and controls
 * grow together. Layout then receives the design size, wider on one axis. */
void UINative_Win32ContentZoom(int32_t maxPercent);
void UINative_Win32WindowCommand(int32_t command);
/* DPI of the Win32 view most recently laid out on this thread (96 before any):
 * the monitor DPI times the content zoom. Raster content drawn at
 * dpi/96 pixels per logical pixel stays sharp. */
uint32_t UINative_Win32ContentDpi(void);
#endif
/* Custom title bar and maximum size for the next view on this thread.
 * GTK and AppKit read these the same way the Win32 host reads its own options.
 * Sizes are logical pixels; 0 leaves that limit unset. Pass three zeros to clear. */
void UINative_WindowOptions(int32_t customTitlebar, int32_t maxWidth, int32_t maxHeight);
/* Minimize, maximize or close the view running on this thread. */
void UINative_WindowCommand(int32_t command);
/* Device pixels per logical pixel of the view laid out on this thread, in
 * percent (100 at standard density, 200 on a 2x display). UI thread only. */
uint32_t UINative_ContentScalePercent(void);
/* Draws opaque 0x00RRGGBB pixels of w by h stretched to the logical rectangle
 * (x, y, dw, dh) of a native canvas painter. A bitmap at the content scale
 * stays sharp. Returns 0 for painters of other hosts. */
int UINativeCanvas_DrawPixelsRect(const UICanvasPainter *p, const uint32_t *pixels,
                                  uint32_t w, uint32_t h, float x, float y, float dw, float dh);
/* Runs paint on an offscreen w by h native canvas, one logical pixel per
 * pixel, and copies its BGRA result into out (w * h * 4 bytes). */
int UINativeCanvas_Readback(int32_t w, int32_t h, int (*paint)(const UICanvasPainter *, void *),
                            void *context, uint8_t *out, size_t capacity);
/* 1 when the native browser was built and its platform runtime is available. */
int UINative_WebViewAvailable(void);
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
/* UI thread only. Opens the platform "open file" picker without blocking the UI
 * thread. filter is "Label|*.png;*.jpg" (or just the pattern) or NULL for any file.
 * Returns 1 when the picker opened, 0 when one is already open or it is unsupported. */
int UINative_OpenFileBegin(const char *filter);
/* Result of the picker opened by UINative_OpenFileBegin: 1 copies the chosen UTF-8
 * path into out, 0 while it is still open, -1 when cancelled, failed or none is open. */
int UINative_OpenFilePoll(char *out, int32_t capacity);
/* Same picker; with `many` several files may be chosen and their paths arrive in
 * one string, apart by '|'. */
int UINative_OpenFilesBegin(const char *filter, int32_t many);
/* UI thread only. Lets files be dropped anywhere on the running window, and files
 * or a picture be pasted into its text fields. Windows only; elsewhere a no-op. */
void UINative_AcceptFiles(int32_t on);
/* 1 copies the paths dropped or pasted since the last call into out, apart by '|';
 * 0 when there are none or they do not fit. */
int UINative_TakeIncomingFiles(char *out, int32_t capacity);
/* How many files are being dragged over the running window right now, 0 for none.
 * Counts only after UINative_AcceptFiles(1). */
int UINative_DraggedFiles(void);

/* Desktop window control for the view running on this thread, for tray and
 * overlay apps. UI thread only (onEvent, onPoll). Rectangles are desktop
 * coordinates with the origin at the top-left of the primary monitor and y
 * growing downwards: physical pixels on Win32, logical points on AppKit and
 * GTK. Functions return 1 on success and 0 without a running view or when the
 * platform refuses (Wayland compositors do not let clients place windows). */
typedef struct UINativeRect {
    int32_t x, y, width, height;
} UINativeRect;
enum {
    UI_NATIVE_WINDOW_TOPMOST = 1,      /* stays above normal windows */
    UI_NATIVE_WINDOW_UNDECORATED = 2,  /* no title bar or frame */
    UI_NATIVE_WINDOW_NO_TASKBAR = 4,   /* left out of the taskbar, dock and switcher */
    UI_NATIVE_WINDOW_STYLE_MASK = 7
};
/* Outer frame of the window (title bar included). */
int UINative_WindowFrame(UINativeRect *frame);
int UINative_WindowSetFrame(const UINativeRect *frame);
int UINative_WindowSetStyle(uint32_t flags);
/* visible 0 hides; activate gives the window keyboard focus when showing. */
int UINative_WindowShow(int32_t visible, int32_t activate);
int UINative_WindowVisible(void);
/* GTK, for apps with a tray icon: the close button hides the window (1) or ends the view (0),
 * and Quit ends it. */
void UINative_CloseHides(int32_t on);
void UINative_Quit(void);
/* Whether the window currently has keyboard focus. */
int UINative_WindowActive(void);
/* These work without a running view. */
int UINative_CursorPosition(int32_t *x, int32_t *y);
/* Monitors in platform order; index 0 is not necessarily the primary. */
int32_t UINative_MonitorCount(void);
/* Work area (excludes taskbar, dock and panels) and full bounds of a monitor.
 * Either output may be NULL. primary receives 1 for the primary monitor. */
int UINative_Monitor(int32_t index, UINativeRect *work, UINativeRect *bounds, int32_t *primary);
/* Index of the monitor containing the point, or the nearest one; -1 on failure. */
int32_t UINative_MonitorAt(int32_t x, int32_t y);
/* Platform handle of the running view's window: HWND on Win32, NSWindow on
 * AppKit, the X11 window id on GTK under X11; 0 without one (or on Wayland). */
uintptr_t UINative_WindowHandle(void);
/* Where the view's content sits inside that platform window, in device pixels
 * from the window's top-left (client decorations and shadows excluded). */
int UINative_WindowContentRect(UINativeRect *rect);
/* Asks the running view to call onPoll soon, from any thread; repeated
 * requests before it runs coalesce. Nothing happens without an onPoll view. */
void UINative_RequestPoll(void);
/* Per-pixel alpha for a see-through overlay. The window keeps its pixels until
 * the next paint; 0 restores an opaque window. 1 is dark glass and
 * 2 light glass, the ground used where no compositor runs. GTK and AppKit. */
int UINative_WindowSeeThrough(int32_t on);
/* Wayland desktop capture used by Liquid Glass. Follow starts the portal
 * ScreenCast (PipeWire), or on WSLg the Windows desktop behind the window,
 * and the grim / Screenshot fallbacks. Copy writes the picture with the
 * see-through window left out, in 0xAARRGGBB, and reports the origin. Pump,
 * from the UI thread, hides the window for one compositor frame when the
 * picture under it has to be refreshed. */
void UINative_DesktopFollow(void);
void UINative_DesktopStop(void);
void UINative_DesktopNotify(void (*changed)(void));
void UINative_DesktopSetWindow(int32_t x, int32_t y, int32_t width, int32_t height);
void UINative_DesktopPump(void);
int UINative_DesktopNeedBehind(void);
/* Wayland, after DesktopFollow: the screen without the glass window, as 0xffRRGGBB in desktop
 * coordinates. 0 while there is no picture. ScreenFollow starts getting them without a window. */
void UINative_ScreenFollow(void);
int UINative_ScreenCopy(int32_t x, int32_t y, int32_t width, int32_t height, uint32_t *pixels);
int UINative_DesktopCopy(int32_t *x, int32_t *y, int32_t *width, int32_t *height,
                         uint64_t *generation, uint32_t *pixels, int32_t capacity);

/* Other apps' windows, for an assistant that lists, focuses and acts on them.
 * GTK fills this from EWMH on X11, from AT-SPI on Wayland, and on WSLg from
 * the Windows desktop those Linux windows are shown on. Ids are stable for
 * the life of the window. List returns how many windows were written. */
typedef struct UINativeForeignWindow {
    intptr_t id;
    uint32_t pid;
    int32_t x, y, width, height;
    char title[256];
    char program[64];
} UINativeForeignWindow;
int32_t UINative_ForeignList(UINativeForeignWindow *out, int32_t capacity);
intptr_t UINative_ForeignForeground(void);
int UINative_ForeignActivate(intptr_t id);
int UINative_ForeignClose(intptr_t id);
/* 1 when the pill shortcut was pressed since the last call. On WSLg the
 * Windows host sees Alt+Space even when the Wayland client does not. */
int UINative_HotkeyPressed(void);
/* Wayland: asks the desktop for a shortcut that works everywhere, such as "ALT+space". 0 where it
 * has no portal for that; HotkeyPressed tells when it is used. */
int UINative_HotkeyPortal(const char *combination, const char *description);
int UINative_ForeignFrame(intptr_t id, UINativeRect *frame);
int UINative_ForeignTitle(intptr_t id, char *out, int32_t capacity);
uint32_t UINative_ForeignPid(intptr_t id);
int UINative_ForeignProgram(uint32_t pid, char *out, int32_t capacity);
intptr_t UINative_ForeignAt(int32_t x, int32_t y);
int UINative_PointerMove(int32_t x, int32_t y);
int UINative_PointerClick(int32_t button, int32_t count);
int UINative_PointerButton(int32_t button, int32_t down);
int UINative_Wheel(int32_t dx, int32_t dy);
int UINative_Key(const char *combo);
/* Linux: keeps keys down (down = 1) until it is called again with 0. */
int UINative_KeyHold(const char *combo, int32_t down);
int UINative_Type(const char *text);

#ifdef __cplusplus
}
#endif
#endif
