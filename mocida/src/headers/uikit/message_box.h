#ifndef UIKIT_MESSAGE_BOX_H
#define UIKIT_MESSAGE_BOX_H

/**
 * Native system message boxes (Windows MessageBox / Task Dialog via SDL,
 * NSAlert on macOS, Zenity/X11 on Linux). Prefer these over in-app UIDialog
 * when the OS should own the chrome — e.g. "close the app before installing".
 *
 * Synchronous: the call blocks until the user dismisses the box.
 */

#ifdef __cplusplus
extern "C" {
#endif

/** Icon / severity of the box. */
typedef enum UIMessageBoxLevel {
    UI_MESSAGEBOX_INFO = 0,
    UI_MESSAGEBOX_WARNING = 1,
    UI_MESSAGEBOX_ERROR = 2,
} UIMessageBoxLevel;

/** Button set shown on the box. */
typedef enum UIMessageBoxButtons {
    UI_MESSAGEBOX_OK = 0,          /**< Single OK. */
    UI_MESSAGEBOX_OK_CANCEL = 1,   /**< OK + Cancel. */
    UI_MESSAGEBOX_YES_NO = 2,      /**< Yes + No. */
    UI_MESSAGEBOX_RETRY_CANCEL = 3 /**< Retry + Cancel (installers / updaters). */
} UIMessageBoxButtons;

/**
 * Which button the user pressed.
 * Positive ids match the affirmative action (OK / Yes / Retry).
 */
typedef enum UIMessageBoxResult {
    UI_MESSAGEBOX_RESULT_ERROR = -1,  /**< Dialog failed to open. */
    UI_MESSAGEBOX_RESULT_CANCEL = 0,  /**< Cancel / No / Escape. */
    UI_MESSAGEBOX_RESULT_OK = 1,      /**< OK / Yes / Retry / Return. */
} UIMessageBoxResult;

/**
 * Shows a native message box and waits for a button.
 *
 * @param level    Info / Warning / Error (drives the system icon).
 * @param title    Window title. NULL → "Mocida".
 * @param message  Body text (UTF-8). Must not be NULL.
 * @param buttons  Which buttons to show.
 * @param window   Optional parent `SDL_Window*` (may be NULL). On Windows
 *                 this keeps the box modal to the app.
 * @return         UI_MESSAGEBOX_RESULT_OK / CANCEL / ERROR.
 */
UIMessageBoxResult UIMessageBox_Show(UIMessageBoxLevel level,
                                     const char* title,
                                     const char* message,
                                     UIMessageBoxButtons buttons,
                                     void* window /* SDL_Window* */);

#ifdef __cplusplus
}
#endif

#endif /* UIKIT_MESSAGE_BOX_H */
