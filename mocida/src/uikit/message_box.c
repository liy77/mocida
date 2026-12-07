#include <uikit/message_box.h>

#include <SDL3/SDL.h>
#include <string.h>

UIMessageBoxResult UIMessageBox_Show(UIMessageBoxLevel level,
                                     const char* title,
                                     const char* message,
                                     UIMessageBoxButtons buttons,
                                     void* window) {
    if (!message || !message[0]) {
        return UI_MESSAGEBOX_RESULT_ERROR;
    }

    SDL_MessageBoxFlags flags = SDL_MESSAGEBOX_INFORMATION;
    if (level == UI_MESSAGEBOX_WARNING) {
        flags = SDL_MESSAGEBOX_WARNING;
    } else if (level == UI_MESSAGEBOX_ERROR) {
        flags = SDL_MESSAGEBOX_ERROR;
    }

    const char* ttl = (title && title[0]) ? title : "Mocida";
    SDL_Window* parent = (SDL_Window*)window;

    /* Simple OK-only path — one SDL helper, no button array. */
    if (buttons == UI_MESSAGEBOX_OK) {
        if (!SDL_ShowSimpleMessageBox(flags, ttl, message, parent)) {
            return UI_MESSAGEBOX_RESULT_ERROR;
        }
        return UI_MESSAGEBOX_RESULT_OK;
    }

    SDL_MessageBoxButtonData btn[3];
    int n = 0;
    switch (buttons) {
        case UI_MESSAGEBOX_OK_CANCEL:
            btn[0].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
            btn[0].buttonID = 1;
            btn[0].text = "OK";
            btn[1].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
            btn[1].buttonID = 0;
            btn[1].text = "Cancel";
            n = 2;
            break;
        case UI_MESSAGEBOX_YES_NO:
            btn[0].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
            btn[0].buttonID = 1;
            btn[0].text = "Yes";
            btn[1].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
            btn[1].buttonID = 0;
            btn[1].text = "No";
            n = 2;
            break;
        case UI_MESSAGEBOX_RETRY_CANCEL:
            btn[0].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
            btn[0].buttonID = 1;
            btn[0].text = "Retry";
            btn[1].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
            btn[1].buttonID = 0;
            btn[1].text = "Cancel";
            n = 2;
            break;
        default:
            btn[0].flags = (SDL_MessageBoxButtonFlags)SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
            btn[0].buttonID = 1;
            btn[0].text = "OK";
            n = 1;
            break;
    }

    SDL_MessageBoxData data;
    memset(&data, 0, sizeof(data));
    data.flags = flags;
    data.window = parent;
    data.title = ttl;
    data.message = message;
    data.numbuttons = n;
    data.buttons = btn;
    data.colorScheme = NULL;

    int button_id = 0;
    if (!SDL_ShowMessageBox(&data, &button_id)) {
        return UI_MESSAGEBOX_RESULT_ERROR;
    }
    return (button_id == 1) ? UI_MESSAGEBOX_RESULT_OK : UI_MESSAGEBOX_RESULT_CANCEL;
}
