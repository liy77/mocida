#ifndef MOCIDA_UIKIT_NATIVE_APP_H
#define MOCIDA_UIKIT_NATIVE_APP_H

#include <uikit/native.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Native views for a program with its own thread and only numbers and text to pass, such
 * as Mikasa code compiled to an object file. The system owns the main thread; the program
 * describes a view, shows it and then waits for events.
 *
 *     int program(void) {
 *         UINativeApp_Begin("Hello", 390, 720, UI_NATIVE_DARK);
 *         int button = UINativeApp_Add(UI_NATIVE_BUTTON, -1, "Press");
 *         UINativeApp_Place(button, 20, 20, 200, 44);
 *         UINativeApp_Show();
 *         while (UINativeApp_Next(-1) != UI_NATIVE_APP_CLOSED) {}
 *         return 0;
 *     }
 *     int main(void) { return UINativeApp_Main(program); }
 *
 * Text is UTF-8 and is copied. Everything except Main and Post belongs to the program's
 * thread. On iOS Main starts UIApplicationMain and does not return. */

/* What Next returns when the event does not come from a control (0 or more). */
enum {
    UI_NATIVE_APP_TIMEOUT = -1, /* nothing happened in time */
    UI_NATIVE_APP_LAYOUT = -2,  /* Width or Height changed: place the controls again */
    UI_NATIVE_APP_CLOSED = -3,  /* the view is gone: return from the program */
    UI_NATIVE_APP_POSTED = -4   /* something from Post: EventValue is its code */
};

/* Runs program on a thread with a 4 MiB stack and the views on this one, which must be the
 * main thread. Returns what the program returned. */
int UINativeApp_Main(int (*program)(void));

/* Starts describing a view; flags are UI_NATIVE_DARK and UI_NATIVE_HIDDEN. Changes go to it until Show, and to the shown view after. */
void UINativeApp_Begin(const char *title, int32_t width, int32_t height, int32_t flags);
/* A new control and its number. parent is a scroll, dialog or popup, or -1. Returns -1 for
 * tabs, segmented controls, canvases and surfaces, which need more than numbers and text. */
int32_t UINativeApp_Add(int32_t kind, int32_t parent, const char *text);
/* The look of the described view: UI_NATIVE_MATERIAL_*. */
void UINativeApp_Material(int32_t material);
/* A number of the program's own for a control, 0 at first: UINativeApp_EventTag tells it, so
 * that a view whose controls come and go does not have to know their numbers. */
void UINativeApp_Tag(int32_t control, int32_t tag);
/* Replaces the view on screen by the described one. 0 when there is nothing to show. A view
 * that UINative_CheckTreeAssets refuses closes at once. */
int32_t UINativeApp_Show(void);
/* Like Show, for the next state of the view on screen, such as a list with one more line.
 * Controls with the number, kind and parent they already had go on: fields keep what was
 * typed, whatever Add was given, and events that wait are delivered. On iOS those keep the
 * same system control too, with its keyboard and scroll position, so nothing blinks. */
int32_t UINativeApp_Renew(void);
/* The changes up to the next wait, Show or Renew take this long to happen. iOS only: the
 * other hosts make them at once. */
void UINativeApp_Animate(int32_t milliseconds);

/* The fields of UINativeControl. A shown view takes them on the UI thread, all the ones
 * made between two waits together. */
void UINativeApp_Place(int32_t control, int32_t x, int32_t y, int32_t width, int32_t height);
void UINativeApp_Text(int32_t control, const char *text);
void UINativeApp_Value(int32_t control, int32_t value);
void UINativeApp_Range(int32_t control, int32_t minimum, int32_t maximum);
/* On iOS a progress as wide as it is tall is a ring, in the color of UINativeApp_Color. */
void UINativeApp_Font(int32_t control, int32_t size, int32_t bold);
/* The name of an installed font family. */
void UINativeApp_Family(int32_t control, const char *family);
void UINativeApp_Color(int32_t control, int64_t argb);
/* A picture and how it fits. Or the placeholder of an input, of a text area (drawn on iOS)
 * or the address of a link. On iOS a picture whose value is 1 is also a button, and
 * "system:NAME" is an SF Symbol. UINativeApp_Color paints either in one color, which keeps
 * only the shape of a picture from a file. */
void UINativeApp_Asset(int32_t control, const char *path, int32_t fit);
/* A rectangle: UI_NATIVE_FILL_* with two ARGB colors and a corner radius. On iOS
 * UI_NATIVE_FILL_GLOW is a light that turns along the edge, with first as its depth in points. */
void UINativeApp_Fill(int32_t control, int32_t mode, int64_t first, int64_t second, int32_t radius);
/* Glass over what was added before it, for a UI_NATIVE_MATERIAL_REGION. tint is 0 or 0xRRGGBB.
 * It takes no touches. On iOS 26 it is the system's Liquid Glass, before that its blur; there
 * a text area inside of it has no background of its own, and any control may lie over it. */
void UINativeApp_Glass(int32_t control, int32_t radius, int64_t tint);
/* Height of the document inside a scroll. Fixed once shown, except on iOS. */
void UINativeApp_Document(int32_t control, int32_t height);

/* The size that the text of a control takes, in its font, when it wraps at width. They answer
 * at once, also before Show. 0 on the hosts that cannot tell, which is all but iOS. */
int32_t UINativeApp_TextHeight(int32_t control, int32_t width);
int32_t UINativeApp_TextWidth(int32_t control, int32_t width);

/* Logical size of the content area; 0 until it is known. On iOS it is known from the start,
 * leaves out the notch and the home indicator, and shrinks while the keyboard is open. */
int32_t UINativeApp_Width(void);
int32_t UINativeApp_Height(void);

/* Waits for the next event; a negative timeout waits for as long as it takes. */
int32_t UINativeApp_Next(int32_t milliseconds);
/* The event Next returned last. The text is valid until the next call of Next. */
int32_t UINativeApp_EventValue(void);
const char *UINativeApp_EventText(void);
/* The tag that the control had when it happened; 0 for the others. */
int32_t UINativeApp_EventTag(void);
/* Queues an event from any thread. Returns 0 when the program is not taking them. */
int32_t UINativeApp_Post(int32_t code, const char *text);

#ifdef __cplusplus
}
#endif
#endif
