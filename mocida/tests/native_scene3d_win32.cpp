#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "native_scene3d_fixture.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace {
using namespace mocida3d_test;
using Context = std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)>;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "Win32 presenter: line %d: %s [%s]\n", __LINE__, #expr, UINative3D_Error()); \
    throw std::runtime_error("native presentation regression"); \
} } while (0)

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) {
        PostQuitMessage(0); // Context is destroyed before the HWND in main.
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

struct Window {
    HWND hwnd = nullptr;
    ~Window() { if (hwnd) DestroyWindow(hwnd); }
};

RECT client(HWND window) {
    RECT extent{};
    CHECK(GetClientRect(window, &extent));
    return extent;
}

void resize(HWND window, int width, int height) {
    RECT outer{0, 0, width, height};
    CHECK(AdjustWindowRectEx(&outer, WS_OVERLAPPEDWINDOW, FALSE, 0));
    CHECK(SetWindowPos(window, nullptr, 0, 0, outer.right - outer.left, outer.bottom - outer.top,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
}

bool pump() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return false;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

UINative3DPresentResult frame(UINative3D* scene, HWND window, const UINative3DCamera& eye) {
    const auto rect = client(window);
    return UINative3D_Present(scene, &eye, rect.right, rect.bottom, sky);
}
} // namespace

int main(int argc, char** argv) {
    const bool show = argc == 2 && !std::strcmp(argv[1], "--show");
    if (argc != 1 && !show) return 2;
    try {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = windowProc;
        cls.lpszClassName = L"MocidaNativeScene3DProbe";
        CHECK(RegisterClassW(&cls));
        Window window{CreateWindowExW(0, cls.lpszClassName, L"Mocida | native Direct3D 12",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 500, 350, nullptr, nullptr,
            cls.hInstance, nullptr)};
        CHECK(window.hwnd);
        resize(window.hwnd, 480, 300);
        if (show) ShowWindow(window.hwnd, SW_SHOW);

        CHECK(!UINative3D_CreateForWindow(UI_NATIVE_3D_D3D12, UI_NATIVE_3D_WINDOW_WIN32, nullptr));
        Context scene(UINative3D_CreateForWindow(UI_NATIVE_3D_D3D12, UI_NATIVE_3D_WINDOW_WIN32,
                                                 window.hwnd), UINative3D_Destroy);
        CHECK(scene);
        auto cube = cubeFixture();
        auto mesh = cube.texturedView();
        auto eye = cubeEye;
        CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_ERROR); // before upload
        CHECK(UINative3D_Upload(scene.get(), &mesh));
        CHECK(UINative3D_Present(scene.get(), &eye, 0, 0, sky) == UI_NATIVE_3D_PRESENT_SKIPPED);
        uint8_t rgba[4]{};
        CHECK(!UINative3D_Render(scene.get(), &eye, 1, 1, sky, rgba, sizeof rgba));
        std::printf("Win32 / D3D12 swapchain: %s\n", UINative3D_Adapter(scene.get()));
        if (show) {
            if (UINative3D_SupportsSampleCount(scene.get(), 4)) CHECK(UINative3D_SetSampleCount(scene.get(), 4));
            for (unsigned i = 0; i < 480 && pump(); ++i) {
                eye.yaw = cubeEye.yaw + 5 * std::sin(i * .035f);
                const auto result = frame(scene.get(), window.hwnd, eye);
                CHECK(result != UI_NATIVE_3D_PRESENT_ERROR);
                if (result == UI_NATIVE_3D_PRESENT_SKIPPED) Sleep(16);
            }
            return 0;
        }

        // Hidden window uses the actual native swapchain and command queue.
        // Require successful submission; a device probe or SKIPPED is not proof.
        unsigned submitted = 0;
        for (unsigned i = 0; i < 8; ++i) {
            eye.yaw += .125f;
            CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_SUBMITTED);
            ++submitted;
        }
        resize(window.hwnd, 317, 199);
        const auto changed = client(window.hwnd);
        CHECK(changed.right != 480 && changed.bottom != 300);
        CHECK(UINative3D_Present(scene.get(), &eye, 480, 300, sky) == UI_NATIVE_3D_PRESENT_SKIPPED);
        const auto oldFov = eye.verticalFov;
        eye.verticalFov = 0;
        CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_ERROR);
        eye.verticalFov = oldFov;
        CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_SUBMITTED);
        ++submitted;
        unsigned samples = 1;
        for (unsigned s : {4u, 2u}) {
            if (!UINative3D_SupportsSampleCount(scene.get(), s)) continue;
            samples = s;
            CHECK(UINative3D_SetSampleCount(scene.get(), s));
            CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_SUBMITTED);
            ++submitted;
            break;
        }
        // Replace GPU mesh inputs with frames potentially queued; then switch
        // back to 1x and submit again on the same resized swapchain.
        for (unsigned i = 0; i < 7; ++i) {
            mesh = i % 2 ? cube.texturedView() : cube.view();
            CHECK(UINative3D_Upload(scene.get(), &mesh));
            if (i % 3 == 1) {
                CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_SUBMITTED);
                ++submitted;
            }
        }
        CHECK(UINative3D_SetSampleCount(scene.get(), 1));
        CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_SUBMITTED);
        ++submitted;
        scene.reset();
        scene.reset(UINative3D_CreateForWindow(UI_NATIVE_3D_D3D12, UI_NATIVE_3D_WINDOW_WIN32, window.hwnd));
        CHECK(scene && UINative3D_Upload(scene.get(), &mesh));
        CHECK(frame(scene.get(), window.hwnd, eye) == UI_NATIVE_3D_PRESENT_SUBMITTED);
        ++submitted;
        std::printf("Win32 present submitted %u frames, resized to %ldx%ld, max samples %u; HWND reusable, no CPU output buffer\n",
            submitted, changed.right, changed.bottom, samples);
        return 0;
    } catch (const std::exception&) {
        return 1;
    }
}
