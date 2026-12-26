#pragma once
#include <windows.h>

/* WM_SIZE coalesces layouts. Dispatch only the pending layout for this
 * window before checking its children, without draining unrelated events. */
static void flush_native_layout(HWND window) {
    MSG message;
    if (PeekMessageW(&message, window, WM_APP + 146, WM_APP + 146, PM_REMOVE))
        DispatchMessageW(&message);
}
