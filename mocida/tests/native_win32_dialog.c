/* Win32 modal card test: hidden parent/owner, no desktop focus or input. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <uikit/native.h>

enum { SHOW, OTHER, DIALOG, ACCEPT, COUNT };
typedef struct {
    UINativeControl *controls;
    HWND window, dialog;
    int show, other, accepted, err;
} Test;

#define CHECK(t, expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    (t)->err = 1; return 1; \
} } while (0)

static const wchar_t viewTitle[] = L"Mocida modal verification";
static const wchar_t modalTitle[] = L"Confirm deployment";

static BOOL CALLBACK find(HWND hwnd, LPARAM data) {
    Test *t = (Test *)data;
    wchar_t title[64];
    GetWindowTextW(hwnd, title, 64);
    if (!wcscmp(title, viewTitle)) t->window = hwnd;
    if (!wcscmp(title, modalTitle)) t->dialog = hwnd;
    return TRUE;
}

static HWND button(HWND parent, const wchar_t *label) {
    for (HWND w = GetWindow(parent, GW_CHILD); w; w = GetWindow(w, GW_HWNDNEXT)) {
        wchar_t found[64];
        GetWindowTextW(w, found, 64);
        if (!wcscmp(found, label)) return w;
    }
    return NULL;
}

static int on_event(void *data, int32_t index, int32_t value, const char *text) {
    Test *t = data;
    (void)text;
    CHECK(t, value == 1);
    if (index == SHOW) {
        ++t->show;
        t->controls[DIALOG].value = 1;
    } else if (index == OTHER) {
        ++t->other;
    } else if (index == ACCEPT) {
        ++t->accepted;
        t->controls[DIALOG].value = 0;
    } else {
        CHECK(t, 0 && "unexpected control");
    }
    return 0;
}

static int poll(void *data) {
    Test *t = data;
    EnumThreadWindows(GetCurrentThreadId(), find, (LPARAM)t);
    CHECK(t, t->window && t->dialog && GetWindow(t->dialog, GW_OWNER) == t->window);
    CHECK(t, !IsWindowVisible(t->window) && !IsWindowVisible(t->dialog));
    HWND show = button(t->window, L"Open modal");
    HWND other = button(t->window, L"Other action");
    HWND accept = button(t->dialog, L"Confirm");
    CHECK(t, show && other && accept && IsWindowEnabled(t->window));
    SendMessageW(accept, BM_CLICK, 0, 0);
    CHECK(t, t->accepted == 0);
    SendMessageW(show, BM_CLICK, 0, 0);
    CHECK(t, t->show == 1 && !IsWindowEnabled(t->window));
    SendMessageW(other, BM_CLICK, 0, 0);
    CHECK(t, t->other == 0);
    SendMessageW(accept, BM_CLICK, 0, 0);
    CHECK(t, t->accepted == 1 && IsWindowEnabled(t->window));
    SendMessageW(other, BM_CLICK, 0, 0);
    CHECK(t, t->other == 1);
    return 1;
}

int main(void) {
    UINativeControl controls[COUNT] = {
        [SHOW] = { .kind = UI_NATIVE_BUTTON, .text = "Open modal", .x = 12, .y = 12,
                   .width = 180, .height = 36 },
        [OTHER] = { .kind = UI_NATIVE_BUTTON, .text = "Other action", .x = 12, .y = 52,
                    .width = 180, .height = 36 },
        [DIALOG] = { .kind = UI_NATIVE_DIALOG, .text = "Confirm deployment", .x = 42, .y = 26,
                     .width = 236, .height = 150 },
        [ACCEPT] = { .kind = UI_NATIVE_BUTTON, .text = "Confirm", .x = 12, .y = 96,
                     .width = 160, .height = 36 },
    };
    UINativeContainerInfo tree[COUNT] = {
        { .parent = -1 }, { .parent = -1 }, { .parent = -1 }, { .parent = DIALOG },
    };
    Test t = { .controls = controls };
    UINativeView view = {
        .title = "Mocida modal verification", .width = 320, .height = 210, .flags = UI_NATIVE_HIDDEN,
        .controls = controls, .count = COUNT, .userData = &t, .onEvent = on_event, .onPoll = poll,
    };
    CHECK(&t, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
    CHECK(&t, !t.err && t.show == 1 && t.other == 1 && t.accepted == 1);
    puts("Win32: owned native modal disables background actions and restores parent");
    return 0;
}
