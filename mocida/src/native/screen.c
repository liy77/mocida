/* screen.c: the Screen.* and Window.* numbers of the runtime, for programs that link only the
 * native library. In its own file, so that the full library's version wins where both are linked. */
#include <uikit/native.h>
#include <uikit/screen.h>
#include <stddef.h>

UIScreenSize UIScreen_GetSize(void) {
    UIScreenSize size = {0, 0};
    int32_t count = UINative_MonitorCount();
    for (int32_t i = 0; i < count; i++) {
        UINativeRect bounds;
        int32_t primary = 0;
        if (UINative_Monitor(i, NULL, &bounds, &primary) && (primary || !size.width)) {
            size.width = (int)bounds.width;
            size.height = (int)bounds.height;
        }
    }
    return size;
}

int UIScreen_GetWidth(void) { return UIScreen_GetSize().width; }
int UIScreen_GetHeight(void) { return UIScreen_GetSize().height; }

/* Desktop windows have no cut-outs. */
UIScreenInsets UIScreen_GetSafeArea(void) {
    UIScreenInsets none = {0, 0, 0, 0};
    return none;
}

int UIApp_GetWidthG(void) {
    UINativeRect inside;
    return UINative_WindowContentRect(&inside) ? (int)inside.width : 0;
}

int UIApp_GetHeightG(void) {
    UINativeRect inside;
    return UINative_WindowContentRect(&inside) ? (int)inside.height : 0;
}

/* The title belongs to the description of the interface, which the native window follows. */
const char *UIApp_GetTitleG(void) { return NULL; }
