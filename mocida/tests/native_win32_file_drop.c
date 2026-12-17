/* Feed a real Windows DROPFILES packet to this test's own hidden target. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj_core.h>
#include <uikit/native.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef struct {
    HWND window;
    int count, error;
} Test;

#define CHECK(t, condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
    (t)->error = 1; return 1; \
} } while (0)

static BOOL CALLBACK find(HWND w, LPARAM context) {
    wchar_t title[64];
    GetWindowTextW(w, title, 64);
    if (!wcscmp(title, L"Mocida native file-drop probe")) ((Test *)context)->window = w;
    return TRUE;
}

static int dropped(void *context, int32_t index, int32_t value, const char *text) {
    Test *t = (Test *)context;
    CHECK(t, index == 0 && value == 1 && text);
    const char *want = t->count == 0 ? "C:\\MocidaFixture\\Caf\303\251 01.png" : "C:\\MocidaFixture\\two.txt";
    CHECK(t, !strcmp(want, text));
    ++t->count;
    return 0;
}

static int poll(void *context) {
    Test *t = (Test *)context;
    EnumThreadWindows(GetCurrentThreadId(), find, (LPARAM)t);
    CHECK(t, t->window && !IsWindowVisible(t->window));
    HWND target = GetWindow(t->window, GW_CHILD);
    CHECK(t, target && (GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_ACCEPTFILES));
    static const wchar_t paths[] = L"C:\\MocidaFixture\\Caf\u00e9 01.png\0C:\\MocidaFixture\\two.txt\0";
    HGLOBAL mem = GlobalAlloc(GHND, sizeof(DROPFILES) + sizeof(paths));
    CHECK(t, mem);
    DROPFILES *packet = (DROPFILES *)GlobalLock(mem);
    if (!packet) { GlobalFree(mem); CHECK(t, 0 && "cannot lock DROPFILES"); }
    packet->pFiles = sizeof(DROPFILES);
    packet->fWide = TRUE;
    memcpy((char *)packet + sizeof(DROPFILES), paths, sizeof(paths));
    GlobalUnlock(mem);
    SendMessageW(target, WM_DROPFILES, (WPARAM)mem, 0); /* receiver calls DragFinish */
    CHECK(t, t->count == 2);
    return 1;
}

int main(void) {
    UINativeControl c = { .kind = UI_NATIVE_FILE_DROP, .x = 8, .y = 8, .width = 240, .height = 100,
                          .text = "Drop files here" };
    Test t = {0};
    UINativeView view = {
        .title = "Mocida native file-drop probe", .width = 256, .height = 116, .flags = UI_NATIVE_HIDDEN,
        .controls = &c, .count = 1, .userData = &t, .onEvent = dropped, .onPoll = poll,
    };
    CHECK(&t, UINative_Run(&view) == UI_NATIVE_COMPLETE);
    CHECK(&t, !t.error && t.count == 2);
    puts("Win32: HDROP routes two native UTF-8 local paths without opening files");
    return 0;
}
