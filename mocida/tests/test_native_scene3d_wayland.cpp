#include "native_scene3d_fixture.hpp"
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace mocida3d_test;
using Scene = std::unique_ptr<UINative3D, decltype(&UINative3D_Destroy)>;
namespace {
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

struct Host {
    wl_display* display;
    wl_registry* registry{};
    wl_compositor* compositor{};
    xdg_wm_base* shell{};
    wl_surface* surface{};
    xdg_surface* window{};
    xdg_toplevel* toplevel{};
    wl_callback* pendingFrame{};
    bool configured = false, closed = false;
    unsigned completedFrames = 0;

    explicit Host(wl_display* d) : display(d) {}
    void start() {
        registry = wl_display_get_registry(display);
        static const wl_registry_listener globals{
            [](void* data, wl_registry* r, uint32_t name, const char* interface, uint32_t) {
                auto& h = *static_cast<Host*>(data);
                if (std::strcmp(interface, wl_compositor_interface.name) == 0)
                    h.compositor = static_cast<wl_compositor*>(wl_registry_bind(r, name, &wl_compositor_interface, 1));
                if (std::strcmp(interface, xdg_wm_base_interface.name) == 0)
                    h.shell = static_cast<xdg_wm_base*>(wl_registry_bind(r, name, &xdg_wm_base_interface, 1));
            },
            [](void*, wl_registry*, uint32_t) {}
        };
        wl_registry_add_listener(registry, &globals, this);
        check(wl_display_roundtrip(display) >= 0, "Wayland registry round trip");
        check(compositor && shell, "Wayland compositor must expose wl_compositor and stable xdg_shell");
        static const xdg_wm_base_listener ping{
            [](void*, xdg_wm_base* wm, uint32_t cookie) { xdg_wm_base_pong(wm, cookie); }
        };
        xdg_wm_base_add_listener(shell, &ping, this);
        surface = wl_compositor_create_surface(compositor);
        window = xdg_wm_base_get_xdg_surface(shell, surface);
        static const xdg_surface_listener configure{
            [](void* data, xdg_surface* xdg, uint32_t serial) {
                xdg_surface_ack_configure(xdg, serial);
                static_cast<Host*>(data)->configured = true;
            }
        };
        xdg_surface_add_listener(window, &configure, this);
        toplevel = xdg_surface_get_toplevel(window);
        // Bound at v1: later events are not sent.
        static const xdg_toplevel_listener controls{
            [](void*, xdg_toplevel*, int32_t, int32_t, wl_array*) {},
            [](void* data, xdg_toplevel*) { static_cast<Host*>(data)->closed = true; }
        };
        xdg_toplevel_add_listener(toplevel, &controls, this);
        xdg_toplevel_set_title(toplevel, "Mocida Vulkan Wayland test");
        xdg_toplevel_set_app_id(toplevel, "dev.mocida.vulkan-test");
        wl_surface_commit(surface);
        pumpUntil([this] { return configured; }, "Wayland did not configure the xdg_toplevel");
    }
    ~Host() {
        if (pendingFrame) wl_callback_destroy(pendingFrame);
        if (toplevel) xdg_toplevel_destroy(toplevel);
        if (window) xdg_surface_destroy(window);
        if (surface) wl_surface_destroy(surface);
        if (shell) xdg_wm_base_destroy(shell);
        if (compositor) wl_compositor_destroy(compositor);
        if (registry) wl_registry_destroy(registry);
        wl_display_disconnect(display);
    }
    template<class Done>
    void pumpUntil(Done done, const char* explanation) {
        using namespace std::chrono_literals;
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (!closed && std::chrono::steady_clock::now() < deadline) {
            if (done()) return; // A submission predicate must not be called twice on success.
            check(wl_display_roundtrip(display) >= 0, "Wayland event round trip");
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error(explanation);
    }
    void present(UINative3D* native, const UINative3DCamera& eye, unsigned w, unsigned h) {
        check(!pendingFrame, "previous Wayland frame was not retired");
        const unsigned expectedFrames = completedFrames + 1;
        // Vulkan attaches, damages and commits inside vkQueuePresentKHR.
        // Associate these requests with that commit, not an empty host commit.
        xdg_surface_set_window_geometry(window, 0, 0, w, h);
        pendingFrame = wl_surface_frame(surface);
        static const wl_callback_listener frame{
            [](void* data, wl_callback* callback, uint32_t) {
                wl_callback_destroy(callback);
                auto& h = *static_cast<Host*>(data);
                h.pendingFrame = nullptr;
                ++h.completedFrames;
            }
        };
        wl_callback_add_listener(pendingFrame, &frame, this);
        pumpUntil([&] {
            const auto result = UINative3D_Present(native, &eye, w, h, sky);
            check(result != UI_NATIVE_3D_PRESENT_ERROR, UINative3D_Error());
            return result == UI_NATIVE_3D_PRESENT_SUBMITTED;
        }, "Vulkan never submitted a Wayland frame");
        pumpUntil([&] { return completedFrames == expectedFrames; }, "Wayland never paced the submitted frame");
    }
};
}

int main() {
    wl_display* display = wl_display_connect(nullptr);
    if (!display) {
        std::puts("SKIP: no Wayland compositor (use private headless Weston)");
        return 77;
    }
    try {
        Host host(display);
        host.start();

        UINative3DWaylandWindow invalid{display, nullptr};
        check(!UINative3D_CreateForWindow(UI_NATIVE_3D_VULKAN, UI_NATIVE_3D_WINDOW_WAYLAND, &invalid),
              "invalid Wayland descriptor unexpectedly created a renderer");
        UINative3DWaylandWindow target{display, host.surface};
        Scene visible(UINative3D_CreateForWindow(UI_NATIVE_3D_VULKAN, UI_NATIVE_3D_WINDOW_WAYLAND, &target),
                      UINative3D_Destroy);
        check(bool(visible), UINative3D_Error());
        const Mesh mesh = cubeFixture();
        const auto data = mesh.texturedView();
        check(UINative3D_Upload(visible.get(), &data), UINative3D_Error());
        host.present(visible.get(), cubeEye, 240, 180);
        host.present(visible.get(), cubeEye, 240, 180);
        check(UINative3D_Present(visible.get(), &cubeEye, 0, 0, sky) == UI_NATIVE_3D_PRESENT_SKIPPED,
              "zero-sized host must skip presentation");

        const bool samples4 = UINative3D_SupportsSampleCount(visible.get(), 4);
        if (samples4) check(UINative3D_SetSampleCount(visible.get(), 4), UINative3D_Error());
        auto moved = cubeEye;
        moved.yaw += 8;
        host.present(visible.get(), moved, 317, 197);
        host.present(visible.get(), moved, 317, 197);
        std::printf("Vulkan Wayland [%s]: %u compositor frame callbacks, 240x180 then 317x197 (%ux)\n",
                    UINative3D_Adapter(visible.get()), host.completedFrames, samples4 ? 4u : 1u);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Vulkan Wayland: %s\n", error.what());
        return 1;
    }
}
