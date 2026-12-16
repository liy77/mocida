#ifndef MOCIDA_UIKIT_NATIVE_H
#define MOCIDA_UIKIT_NATIVE_H

#include <stdint.h>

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
    UI_NATIVE_INPUT
};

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
    UI_NATIVE_MATERIAL_METAL
};

typedef struct UINativeControl {
    int32_t kind;
    const char *text;
    int32_t x, y, width, height;
    int32_t value, minimum, maximum;
    int32_t fontSize; /* 0 uses the platform font */
    int32_t bold;
} UINativeControl;

typedef struct UINativeView {
    const char *title;
    int32_t width, height, minWidth, minHeight;
    int32_t flags, material;
    UINativeControl *controls;
    int32_t count;
    void *userData;
    /* Values: button click = 1, toggle = 0/1, slider = position, input =
     * text (valid during this call only). Update controls to change the UI.
     * Return nonzero to close the view. Do not change count or kinds. */
    int (*onEvent)(void *userData, int32_t index, int32_t value, const char *text);
    /* May update geometry. Called on resize, before repositioning controls. */
    void (*onLayout)(void *userData, int32_t width, int32_t height);
    /* Optional file watcher: return nonzero to close for a reload. */
    int (*onPoll)(void *userData);
} UINativeView;

/* Calls are synchronous, one view at a time, on the application UI thread.
 * Callers own the view, controls and all strings for the duration of Run;
 * changed text must remain valid after the callback. */
const char *UINative_Backend(void);
int UINative_Run(const UINativeView *view);

#ifdef __cplusplus
}
#endif
#endif
