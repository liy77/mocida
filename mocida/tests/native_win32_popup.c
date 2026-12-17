/* Non-modal floating card, built with real Win32 HWND children. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <uikit/native.h>

enum { OPEN, BACKGROUND, CARD, ACTION, COUNT };
typedef struct Test {
    UINativeControl *controls;
    int counts[COUNT], failed;
} Test;

#define CHECK(t, c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); (t)->failed=1; return 1; } } while (0)

static HWND child(HWND parent, const wchar_t *name) {
    for (HWND w = GetWindow(parent, GW_CHILD); w; w = GetWindow(w, GW_HWNDNEXT)) {
        wchar_t text[64] = {0};
        if (GetWindowTextW(w, text, 64) && !lstrcmpW(text, name)) return w;
    }
    return NULL;
}

static int action(void *data, int32_t index, int32_t value, const char *text) {
    (void)value;
    (void)text;
    Test *t = data;
    ++t->counts[index];
    if (index == OPEN) t->controls[CARD].value = 1;
    if (index == ACTION) t->controls[CARD].value = 0;
    return 0;
}

static int poll(void *data) {
    Test *t = data;
    HWND window = FindWindowW(NULL, L"Mocida test native popup");
    CHECK(t, window && !IsWindowVisible(window));
    HWND open = child(window, L"Open popup");
    HWND background = child(window, L"Background control");
    HWND card = child(window, L"Card");
    HWND item = child(card, L"Dismiss");
    CHECK(t, open && background && card && item);
    CHECK(t, !(GetWindowLongPtrW(card, GWL_STYLE) & WS_VISIBLE));
    SendMessageW(item, BM_CLICK, 0, 0);
    CHECK(t, t->counts[ACTION] == 0);
    SendMessageW(open, BM_CLICK, 0, 0);
    CHECK(t, t->counts[OPEN] == 1 && (GetWindowLongPtrW(card, GWL_STYLE) & WS_VISIBLE));
    CHECK(t, IsWindowEnabled(window) && IsWindowEnabled(background));
    int topmost = 0;
    for (HWND at = GetWindow(window, GW_CHILD); at; at = GetWindow(at, GW_HWNDNEXT)) {
        if (at == background) break;
        if (at == card) { topmost = 1; break; }
    }
    CHECK(t, topmost);
    SendMessageW(background, BM_CLICK, 0, 0);
    CHECK(t, t->counts[BACKGROUND] == 1);
    SendMessageW(item, BM_CLICK, 0, 0);
    CHECK(t, t->counts[ACTION] == 1 && !(GetWindowLongPtrW(card, GWL_STYLE) & WS_VISIBLE));
    SendMessageW(item, BM_CLICK, 0, 0);
    CHECK(t, t->counts[ACTION] == 1);
    return 1;
}

int main(void) {
    UINativeControl controls[COUNT] = {
        [OPEN] = {.kind = UI_NATIVE_BUTTON, .text = "Open popup", .x = 10, .y = 10, .width = 140, .height = 36},
        [BACKGROUND] = {.kind = UI_NATIVE_BUTTON, .text = "Background control", .x = 45, .y = 85, .width = 140, .height = 36},
        [CARD] = {.kind = UI_NATIVE_POPUP, .text = "Card", .x = 32, .y = 70, .width = 200, .height = 70},
        [ACTION] = {.kind = UI_NATIVE_BUTTON, .text = "Dismiss", .x = 16, .y = 13, .width = 130, .height = 36},
    };
    UINativeContainerInfo tree[COUNT] = {
        {.parent = -1}, {.parent = -1}, {.parent = -1}, {.parent = CARD},
    };
    Test test = {.controls = controls};
    UINativeView view = {.controls = controls, .count = COUNT, .width = 330, .height = 220,
        .title = "Mocida test native popup", .flags = UI_NATIVE_HIDDEN, .userData = &test,
        .onEvent = action, .onPoll = poll};
    tree[ACTION].parent = -1;
    CHECK(&test, UINative_RunTree(&view, tree) == UI_NATIVE_INVALID);
    tree[ACTION].parent = CARD;
    CHECK(&test, UINative_RunTree(&view, tree) == UI_NATIVE_COMPLETE);
    CHECK(&test, !test.failed && test.counts[ACTION] == 1);
    puts("Win32: native popup clips and hides child controls, raises above siblings, and remains nonmodal");
    return 0;
}
