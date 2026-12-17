#include "native_scene3d_fixture.hpp"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace mocida3d_test;
using Scene = std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)>;
namespace {
void destroyShot(XImage* shot) { if (shot) XDestroyImage(shot); }
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
struct WindowHost {
    Display* display;
    Window window{};
    explicit WindowHost(Display* d) : display(d) {
        XSetWindowAttributes attrs{};
        attrs.override_redirect = True; // Test never takes keyboard focus.
        attrs.event_mask = StructureNotifyMask | ButtonPressMask;
        window = XCreateWindow(d, DefaultRootWindow(d), 16, 16, 240, 180, 0, CopyFromParent,
                               InputOutput, CopyFromParent, CWOverrideRedirect | CWEventMask, &attrs);
        check(window != 0, "create X11 test drawable");
        XMapWindow(d, window);
        XSync(d, False);
    }
    ~WindowHost() {
        if (window) XDestroyWindow(display, window);
        XCloseDisplay(display);
    }
    void resize(unsigned width, unsigned height) {
        XResizeWindow(display, window, width, height);
        XSync(display, False);
        XWindowAttributes a{};
        check(XGetWindowAttributes(display, window, &a) &&
              unsigned(a.width) == width && unsigned(a.height) == height, "X11 drawable resize");
    }
    void button() {
        XEvent press{};
        press.xbutton.type = ButtonPress;
        press.xbutton.display = display;
        press.xbutton.window = window;
        press.xbutton.button = Button1;
        press.xbutton.x = 20;
        press.xbutton.y = 16;
        check(XSendEvent(display, window, False, ButtonPressMask, &press), "enqueue X11 pointer event");
        XSync(display, False);
        XEvent result{};
        check(XCheckWindowEvent(display, window, ButtonPressMask, &result) &&
              result.xbutton.x == 20 && result.xbutton.y == 16, "receive X11 pointer event");
    }
};

unsigned component(unsigned long pixel, unsigned long mask) {
    if (!mask) return 0;
    unsigned shift = 0;
    while (!(mask & 1)) { ++shift; mask >>= 1; }
    return unsigned(((((pixel >> shift) & mask) * 255) + mask / 2) / mask);
}

size_t presentMatches(WindowHost& host, UINative3D* window, UINative3D* reference,
                      const UINative3DCamera& eye, unsigned w, unsigned h) {
    std::vector<uint8_t> expected(w * h * 4);
    check(UINative3D_Render(reference, &eye, w, h, sky, expected.data(), expected.size()), UINative3D_Error());
    size_t nonSky = 0;
    for (size_t i = 0; i < expected.size(); i += 4)
        if (expected[i] != sky[0] || expected[i + 1] != sky[1] || expected[i + 2] != sky[2]) ++nonSky;
    check(nonSky > size_t(w) * h / 8, "reference fixture lacks visible textured geometry");
    size_t best = 0;
    using namespace std::chrono_literals;
    for (int attempt = 0; attempt < 80; ++attempt) {
        const int status = UINative3D_Present(window, &eye, w, h, sky);
        check(status != 0, UINative3D_Error());
        if (status != 1) { std::this_thread::sleep_for(10ms); continue; }
        XSync(host.display, False);
        std::unique_ptr<XImage, decltype(&destroyShot)> shot(
            XGetImage(host.display, host.window, 0, 0, w, h, AllPlanes, ZPixmap), destroyShot);
        if (!shot) continue;
        size_t equal = 0;
        for (unsigned y = 0; y < h; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                const unsigned long rgb = XGetPixel(shot.get(), x, y);
                const unsigned actual[] = {component(rgb, shot->red_mask), component(rgb, shot->green_mask),
                                           component(rgb, shot->blue_mask)};
                const uint8_t* target = expected.data() + (y * w + x) * 4;
                if (std::abs(int(actual[0]) - target[0]) <= 2 && std::abs(int(actual[1]) - target[1]) <= 2 &&
                    std::abs(int(actual[2]) - target[2]) <= 2) ++equal;
            }
        }
        best = std::max(best, equal);
        if (equal >= size_t(w) * h * 995 / 1000) return equal;
        std::this_thread::sleep_for(10ms);
    }
    std::fprintf(stderr, "Xlib drawable matching pixels: %zu/%u\n", best, w*h);
    throw std::runtime_error("presented image differs from existing mesh scene");
}
}

int main() {
    if (!XInitThreads()) {
        std::fputs("Cannot initialize Xlib thread-safe display access\n", stderr);
        return 1;
    }
    Display* display = XOpenDisplay(nullptr);
    if (!display) {
        std::puts("SKIP: no X11/XWayland display (use an isolated X server for validation)");
        return 77;
    }
    try {
        WindowHost host(display);
        UINative3DXlibWindow target{display, static_cast<uintptr_t>(host.window)};
        Scene visible(UINative3D_CreateForWindow(UI_NATIVE_3D_VULKAN, UI_NATIVE_3D_WINDOW_XLIB, &target),
                      UINative3D_Destroy);
        check(bool(visible), UINative3D_Error());
        Scene reference(UINative3D_Create(UI_NATIVE_3D_VULKAN), UINative3D_Destroy);
        check(bool(reference), UINative3D_Error());
        const Mesh mesh = cubeFixture();
        const auto data = mesh.texturedView();
        check(UINative3D_Upload(visible.get(), &data), UINative3D_Error());
        check(UINative3D_Upload(reference.get(), &data), UINative3D_Error());
        const size_t first = presentMatches(host, visible.get(), reference.get(), cubeEye, 240, 180);
        host.button();
        check(UINative3D_Present(visible.get(), &cubeEye, 0, 0, sky) == UI_NATIVE_3D_PRESENT_SKIPPED,
              "zero-sized host must skip presentation");
        const bool samples4 = UINative3D_SupportsSampleCount(visible.get(), 4) &&
                              UINative3D_SupportsSampleCount(reference.get(), 4);
        if (samples4) {
            check(UINative3D_SetSampleCount(visible.get(), 4), UINative3D_Error());
            check(UINative3D_SetSampleCount(reference.get(), 4), UINative3D_Error());
        }
        host.resize(317, 197);
        auto moved = cubeEye;
        moved.yaw += 8;
        const size_t second = presentMatches(host, visible.get(), reference.get(), moved, 317, 197);
        std::printf("Vulkan Xlib [%s]: %zu/43200 then resized %zu/62449 pixels (%ux), event received\n",
                    UINative3D_Adapter(visible.get()), first, second, samples4 ? 4u : 1u);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Vulkan Xlib: %s\n", error.what());
        return 1;
    }
}
