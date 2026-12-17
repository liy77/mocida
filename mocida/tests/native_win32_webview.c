/* Actual WebView2 under a private hidden HWND and loopback origin. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <uikit/native.h>
#include <stdio.h>
#include <string.h>

static const char title[] = "Mocida WebView2 loopback fixture";
static const char page[] =
    "<!doctype html><meta charset=utf-8><title>Mocida WebView2 loopback fixture</title>"
    "<main>Rendered by the embedded Windows browser</main>";

typedef struct Test {
    SOCKET server;
    LONG requests;
    int loads;
    int polls;
    int error;
    int verified;
} Test;

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s (winsock=%d)\n", __FILE__, __LINE__, #x, WSAGetLastError()); return 1; } } while (0)

static DWORD WINAPI serve(void *data) {
    Test *test = (Test *)data;
    fd_set watched;
    FD_ZERO(&watched);
    FD_SET(test->server, &watched);
    struct timeval limit = {14, 0};
    if (select(0, &watched, NULL, NULL, &limit) != 1) return 0;
    SOCKET peer = accept(test->server, NULL, NULL);
    if (peer == INVALID_SOCKET) return 0;
    const DWORD timeout = 2000;
    setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    char request[4096];
    if (recv(peer, request, sizeof(request), 0) > 0) {
        char response[1024];
        const int count = snprintf(response, sizeof(response),
            "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
            "Content-Length: %zu\r\nConnection: close\r\n\r\n%s", strlen(page), page);
        int total = 0;
        while (total < count) {
            const int sent = send(peer, response + total, count - total, 0);
            if (sent <= 0) break;
            total += sent;
        }
        if (total == count) InterlockedIncrement(&test->requests);
    }
    shutdown(peer, SD_SEND);
    closesocket(peer);
    return 0;
}

static int on_load(void *data, int32_t index, int32_t value, const char *text) {
    Test *test = data;
    if (index != 0) return 0;
    if (value < 0) test->error = 1;
    if (value == 1) {
        ++test->loads;
        if (text && !strcmp(text, title)) test->verified = 1;
    }
    return 0;
}

static int poll(void *data) {
    Test *test = data;
    return test->error || test->verified || ++test->polls > 96;
}

int main(void) {
    if (!UINative_WebViewAvailable()) {
        puts("Microsoft Edge WebView2 Runtime unavailable");
        return 77;
    }
    WSADATA wsa;
    REQUIRE(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    Test test = {0};
    test.server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(test.server != INVALID_SOCKET);
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(bind(test.server, (const struct sockaddr *)&address, sizeof(address)) == 0);
    REQUIRE(listen(test.server, 1) == 0);
    int address_size = sizeof(address);
    REQUIRE(getsockname(test.server, (struct sockaddr *)&address, &address_size) == 0);
    HANDLE thread = CreateThread(NULL, 0, serve, &test, 0, NULL);
    REQUIRE(thread);
    char url[96];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/", (unsigned)ntohs(address.sin_port));
    UINativeControl browser = {.kind = UI_NATIVE_WEBVIEW, .text = url, .width = 340, .height = 220};
    UINativeView view = {
        .title = "Mocida isolated Win32 web probe", .width = 340, .height = 220,
        .flags = UI_NATIVE_HIDDEN, .controls = &browser, .count = 1,
        .userData = &test, .onEvent = on_load, .onPoll = poll,
    };
    const int status = UINative_Run(&view);
    closesocket(test.server);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    WSACleanup();
    if (status != UI_NATIVE_COMPLETE || test.error || test.requests != 1 || test.loads != 1 || !test.verified) {
        fprintf(stderr, "status=%d error=%d requests=%ld loads=%d title=%d polls=%d\n", status,
                test.error, test.requests, test.loads, test.verified, test.polls);
        return 1;
    }
    puts("Win32: actual WebView2 fetched the isolated loopback page and returned its document title");
    return 0;
}
