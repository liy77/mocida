#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <string.h>
#include <uikit/native.h>
#include "../src/native/video/win32.h"

typedef struct {
    ULONGLONG start;
    double last;
    unsigned reads, changes, repeats;
    int ready, visible, offscreen;
} Observed;

static int observe(void *data) {
    Observed *seen = data;
    if (!seen->start) seen->start = GetTickCount64();
    HWND host = FindWindowW(NULL, L"Mocida native movie verification");
    HWND child = host ? GetDlgItem(host, 100) : NULL;
    if (child) {
        double progress = 0;
        int ready = 0;
        if (mocida_win_video_observe(child, &ready, &progress)) {
            ++seen->reads;
            if (ready > seen->ready) seen->ready = ready;
            if (seen->last >= 0 && progress + 0.1 < seen->last) ++seen->repeats;
            if (progress > seen->last + 0.03) ++seen->changes;
            seen->last = progress;
        }
    }
    return ((!seen->visible && seen->ready >= 1) || (seen->ready == 2 && seen->changes >= 6 && seen->repeats)) ||
        GetTickCount64() - seen->start > 5500;
}

static void move_offscreen(void *data, int32_t width, int32_t height) {
    (void)width;
    (void)height;
    Observed *seen = data;
    if (seen->offscreen) {
        HWND host = FindWindowW(NULL, L"Mocida native movie verification");
        if (host) SetWindowPos(host, NULL, GetSystemMetrics(SM_XVIRTUALSCREEN) - 2048, 0, 0, 0,
                              SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);
    }
}

int wmain(int argc, const wchar_t **argv) {
    const int offscreen = argc == 3 && wcscmp(argv[2], L"--offscreen") == 0;
    const int visible = offscreen || (argc == 3 && wcscmp(argv[2], L"--visible") == 0);
    if (argc != 2 && !visible) return 1;
    char *utf8 = malloc(32768 * 4);
    if (!utf8 || !WideCharToMultiByte(CP_UTF8, 0, argv[1], -1, utf8, 32768 * 4, NULL, NULL)) {
        free(utf8);
        return 2;
    }
    UINativeControl c = {.kind = UI_NATIVE_VIDEO, .assetPath = utf8,
        .x = 10, .y = 10, .width = 240, .height = 144, .minimum = 14,
        .maximum = 640, .imageFit = UI_NATIVE_FIT_COVER,
        .value = UI_NATIVE_VIDEO_MUTED | UI_NATIVE_VIDEO_REPEAT | UI_NATIVE_VIDEO_AUTOPLAY};
    Observed seen = {.last = -1, .visible = visible, .offscreen = offscreen};
    UINativeView view = {.title = "Mocida native movie verification",
        .width = 260, .height = 164, .controls = &c, .count = 1,
        .flags = visible ? 0 : UI_NATIVE_HIDDEN, .onPoll = observe, .onLayout = move_offscreen,
        .userData = &seen};
    if (!UINative_VideoAvailable() || !UINative_CheckAssets(&view)) {
        puts("Windows Video: initial local H.264 frame did not decode");
        free(utf8);
        return 3;
    }
    c.assetPath = "https://invalid.example/mocida-test.mp4";
    if (UINative_CheckAssets(&view)) { free(utf8); return 4; }
    c.assetPath = utf8;
    const int rc = UINative_Run(&view);
    free(utf8);
    printf("Windows Video: first frame decoded; HWND ready=%d; %u polls, %u playback changes, %u loops (result %d)\n",
           seen.ready, seen.reads, seen.changes, seen.repeats, rc);
    return rc == UI_NATIVE_COMPLETE && seen.ready &&
        (visible ? seen.ready == 2 && seen.changes >= 6 && seen.repeats > 0 : seen.changes <= 1) ? 0 : 5;
}
