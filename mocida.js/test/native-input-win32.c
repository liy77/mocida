/* Dedicated test process: only drive the exact hidden fixture title and PID. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static int send_owned_message(HWND wnd, UINT message, WPARAM wp, LPARAM lp, DWORD_PTR *result) {
    if (SendMessageTimeoutW(wnd, message, wp, lp, SMTO_BLOCK | SMTO_ABORTIFHUNG, 3000, result)) return 1;
    fprintf(stderr, "native Win32 test message 0x%x failed (error %lu)\n", message, GetLastError());
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 3) return 2;
    wchar_t *end = NULL;
    const unsigned long pid = wcstoul(argv[2], &end, 10);
    if (!pid || !end || *end || !*argv[1]) return 2;
    // Node acknowledges its native event loop before the test starts this process.
    const HWND host = FindWindowW(NULL, argv[1]);
    if (!host) { fputs("owned native test window not found\n", stderr); return 1; }
    DWORD owner = 0;
    if (!GetWindowThreadProcessId(host, &owner) || owner != pid) {
        fputs("native test window PID mismatch\n", stderr);
        return 1;
    }
    const HWND label = GetDlgItem(host, 100), edit = GetDlgItem(host, 101),
        button = GetDlgItem(host, 102), tab = GetDlgItem(host, 103),
        notes = GetDlgItem(host, 104);
    if (!label || !edit || !button || !tab || !notes) {
        fputs("native test controls not found\n", stderr);
        return 1;
    }
    const wchar_t typed[] = L"Caf\x00e9 \x6771\x4eac\x90fd";
    const wchar_t expected[] = L"Echo Caf\x00e9 \x6771\x4eac\x90fd";
    wchar_t rendered[256] = {0};
    DWORD_PTR result;
    if (!send_owned_message(edit, WM_SETTEXT, 0, (LPARAM)typed, &result) || !result) return 1;
    if (!send_owned_message(label, WM_GETTEXT, _countof(rendered), (LPARAM)rendered, &result) ||
        wcscmp(rendered, expected)) {
        fputs("JavaScript input listener did not update the actual HWND label\n", stderr);
        return 1;
    }
    const wchar_t multiline[] = L"First\r\n\x6771\x4eac\x90fd\r\nLast";
    // A multiline EDIT suppresses EN_CHANGE for WM_SETTEXT; replace its selection instead.
    // https://learn.microsoft.com/windows/win32/controls/en-change
    if (!send_owned_message(notes, EM_SETSEL, 0, -1, &result) ||
        !send_owned_message(notes, EM_REPLACESEL, FALSE, (LPARAM)multiline, &result) ||
        !send_owned_message(tab, WM_KEYDOWN, VK_RIGHT, 1, &result) ||
        !send_owned_message(button, BM_CLICK, 0, 0, &result)) return 1;
    return 0;
}
