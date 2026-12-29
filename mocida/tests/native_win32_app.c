/* A program on its own thread drives two native views, one after the other, through the
 * interface that takes only numbers and text. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <uikit/native_app.h>
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return __LINE__; } } while (0)

/* Waits until the UI thread has made the window and its last control. */
static HWND window(const wchar_t *title, int last) {
    for (int i = 0; i < 200; ++i) {
        HWND found = FindWindowW(L"Mocida.Native.Controls.v1", title);
        DWORD process = 0;
        if (found) GetWindowThreadProcessId(found, &process);
        if (process == GetCurrentProcessId() && GetDlgItem(found, 100 + last)) return found;
        Sleep(10);
    }
    return NULL;
}

/* The next event that is not about the size. */
static int32_t next(void) {
    int32_t event;
    do event = UINativeApp_Next(4000); while (event == UI_NATIVE_APP_LAYOUT);
    return event;
}

static int program(void) {
    CHECK(!UINativeApp_Show());
    UINativeApp_Begin("Mocida app one", 320, 240, UI_NATIVE_HIDDEN | UI_NATIVE_DARK);
    CHECK(UINativeApp_Add(UI_NATIVE_TABS, -1, "x") == -1);
    const int32_t button = UINativeApp_Add(UI_NATIVE_BUTTON, -1, "Press");
    const int32_t field = UINativeApp_Add(UI_NATIVE_INPUT, -1, "");
    const int32_t check = UINativeApp_Add(UI_NATIVE_CHECKBOX, -1, "Agree");
    CHECK(button == 0 && field == 1 && check == 2);
    UINativeApp_Place(button, 10, 10, 120, 32);
    UINativeApp_Place(field, 10, 50, 200, 32);
    UINativeApp_Place(check, 10, 90, 200, 32);
    CHECK(UINativeApp_Show());
    CHECK(UINativeApp_Next(4000) == UI_NATIVE_APP_LAYOUT);
    CHECK(UINativeApp_Width() > 0 && UINativeApp_Height() > 0);

    HWND first = window(L"Mocida app one", 2);
    CHECK(first);
    SendMessageW(GetDlgItem(first, 100), BM_CLICK, 0, 0);
    CHECK(next() == button && UINativeApp_EventValue() == 1);
    /* Several edits before a wait are one event, with the last text. */
    SetWindowTextW(GetDlgItem(first, 101), L"ol");
    SetWindowTextW(GetDlgItem(first, 101), L"ol\u00e1");
    CHECK(next() == field && !strcmp(UINativeApp_EventText(), "ol\xc3\xa1"));
    SendMessageW(GetDlgItem(first, 102), BM_CLICK, 0, 0);
    CHECK(next() == check && UINativeApp_EventValue() == 1);

    /* A change reaches the control and does not undo what was typed. */
    UINativeApp_Text(button, "Pressed");
    CHECK(UINativeApp_Next(200) == UI_NATIVE_APP_TIMEOUT);
    wchar_t text[32];
    GetWindowTextW(GetDlgItem(first, 100), text, 32);
    CHECK(!wcscmp(text, L"Pressed"));
    GetWindowTextW(GetDlgItem(first, 101), text, 32);
    CHECK(!wcscmp(text, L"ol\u00e1"));

    CHECK(UINativeApp_Post(7, "posted"));
    CHECK(next() == UI_NATIVE_APP_POSTED && UINativeApp_EventValue() == 7);
    CHECK(!strcmp(UINativeApp_EventText(), "posted"));

    /* The next state of the view: what was typed and a click that waits are kept. */
    SendMessageW(GetDlgItem(first, 100), BM_CLICK, 0, 0);
    UINativeApp_Begin("Mocida app more", 320, 240, UI_NATIVE_HIDDEN | UI_NATIVE_DARK);
    UINativeApp_Add(UI_NATIVE_BUTTON, -1, "Again");
    UINativeApp_Add(UI_NATIVE_INPUT, -1, "ignored");
    UINativeApp_Add(UI_NATIVE_TEXT, -1, "was a check box");
    /* Without a style the region would have the whole view refused. */
    UINativeApp_Glass(UINativeApp_Add(UI_NATIVE_MATERIAL_REGION, -1, ""), 20, 0x3355ff);
    UINativeApp_Tag(0, 42);
    for (int i = 0; i < 4; ++i) UINativeApp_Place(i, 10, 10 + 40 * i, 200, 32);
    CHECK(UINativeApp_TextHeight(0, 100) == 0);
    CHECK(UINativeApp_Renew());
    HWND more = window(L"Mocida app more", 2);
    CHECK(more);
    CHECK(next() == button && UINativeApp_EventValue() == 1);
    GetWindowTextW(GetDlgItem(more, 101), text, 32);
    CHECK(!wcscmp(text, L"ol\u00e1"));
    first = more;
    SendMessageW(GetDlgItem(first, 100), BM_CLICK, 0, 0);
    CHECK(next() == 0 && UINativeApp_EventTag() == 42);

    /* What only a touch host draws is refused here. */
    UINativeControl inside[] = {
        { .kind = UI_NATIVE_SCROLL, .width = 200, .height = 100 },
        { .kind = UI_NATIVE_RECTANGLE, .width = 50, .height = 50, .textColor = 0xff000000u },
    };
    const UINativeContainerInfo parents[] = { { .parent = -1, .contentHeight = 200 }, { .parent = 0 } };
    const UINativeView refused = { .title = "", .width = 200, .height = 100, .controls = inside, .count = 2 };
    CHECK(!UINative_CheckTreeAssets(&refused, parents));
    inside[1] = (UINativeControl){ .kind = UI_NATIVE_TEXT, .text = "**x**", .width = 50, .height = 50 };
    CHECK(UINative_CheckTreeAssets(&refused, parents));
    inside[1].value = UI_NATIVE_TEXT_MARKDOWN;
    CHECK(!UINative_CheckTreeAssets(&refused, parents));

    /* A click on the first view is forgotten once the second one is shown. */
    SendMessageW(GetDlgItem(first, 100), BM_CLICK, 0, 0);
    UINativeApp_Begin("Mocida app two", 200, 100, UI_NATIVE_HIDDEN);
    const int32_t only = UINativeApp_Add(UI_NATIVE_BUTTON, -1, "Two");
    UINativeApp_Place(only, 10, 10, 120, 32);
    CHECK(UINativeApp_Show());
    HWND second = window(L"Mocida app two", 0);
    CHECK(second && !IsWindow(first));
    CHECK(UINativeApp_Next(200) != only);
    PostMessageW(second, WM_CLOSE, 0, 0);
    CHECK(next() == UI_NATIVE_APP_CLOSED);
    CHECK(!UINativeApp_Show());
    return 0;
}

int main(void) {
    const int result = UINativeApp_Main(program);
    if (!result) puts("Win32: events, changes, posts and two views from a program thread passed");
    return result;
}
