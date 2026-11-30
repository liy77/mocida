// backdrop_composition.cpp — composite the SDL composition swap chain (and, when
// possible, a real acrylic backdrop) on the main window.
//
// Two paths:
//   (A) Windows.UI.Composition with a HOST-BACKDROP brush behind the SDL content
//       → real blurred-desktop acrylic. Requires bridging SDL's swap chain into a
//       WUC surface (CreateCompositionSurfaceForSwapChain), which currently fails
//       with DXGI_ERROR_UNSUPPORTED on this stack (device-share). Kept; tried first.
//   (B) Fallback: DirectComposition hosting the swap chain via SetContent (the
//       battle-tested path). No host-backdrop, so the transparent holes show the
//       desktop sharp — but the window shows content instead of black.
//
// Windows only.

#ifdef _WIN32

#include <windows.h>
#include <dwmapi.h>
#include <dispatcherqueue.h>
#include <dcomp.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <stdio.h>
#pragma comment(lib, "dwmapi.lib")

// ID3D12Device, without pulling in d3d12.h. GetDevice + D3D11On12 only need the IID.
static const GUID kIID_ID3D12Device = {
    0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 }
};

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <windows.ui.composition.interop.h>

namespace wux  = winrt::Windows::UI;
namespace wuc  = winrt::Windows::UI::Composition;
namespace wucd = winrt::Windows::UI::Composition::Desktop;
namespace wsys = winrt::Windows::System;

struct UICompBackdrop {
    // WUC path (A).
    wsys::DispatcherQueueController dqc{ nullptr };
    wuc::Compositor                 compositor{ nullptr };
    wucd::DesktopWindowTarget       target{ nullptr };
    wuc::ContainerVisual            root{ nullptr };
    wuc::SpriteVisual               backdrop{ nullptr };
    wuc::SpriteVisual               tint{ nullptr };
    wuc::SpriteVisual               content{ nullptr };
    // Must stay alive for the compositor↔D3D device share; releasing it
    // right after CreateGraphicsDevice makes CreateCompositionSurfaceForSwapChain
    // return DXGI_ERROR_UNSUPPORTED on some stacks.
    ABI::Windows::UI::Composition::ICompositionGraphicsDevice* graphicsDevice = nullptr;
    ID3D11Device*                   d3dDevice = nullptr;
    // DComp fallback path (B) — raw COM.
    IDCompositionDevice* dcompDevice = nullptr;
    IDCompositionTarget* dcompTarget = nullptr;
    IDCompositionVisual* dcompVisual = nullptr;
    bool usedWuc = false;
};

extern "C" void UIBackdropComposition_Destroy(void* handle); // fwd decl

static wux::Color make_color(unsigned int tintRGB, float tintOpacity) {
    float a = tintOpacity; if (a < 0.0f) a = 0.0f; if (a > 1.0f) a = 1.0f;
    wux::Color col{};
    col.A = (uint8_t)(a * 255.0f);
    col.R = (uint8_t)((tintRGB >> 16) & 0xFF);
    col.G = (uint8_t)((tintRGB >> 8) & 0xFF);
    col.B = (uint8_t)(tintRGB & 0xFF);
    return col;
}

// Path (A): full WUC tree with host-backdrop acrylic. Throws on failure.
static void attach_wuc(UICompBackdrop* bd, HWND hwnd, void* swapchain,
                       unsigned int tintRGB, float tintOpacity) {
    DispatcherQueueOptions dqOpts{ sizeof(DispatcherQueueOptions),
                                   DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
    typedef HRESULT(WINAPI* PFN_CDQC)(
        DispatcherQueueOptions, ABI::Windows::System::IDispatcherQueueController**);
    HMODULE coreMsg = LoadLibraryW(L"CoreMessaging.dll");
    PFN_CDQC createDqc = coreMsg
        ? (PFN_CDQC)GetProcAddress(coreMsg, "CreateDispatcherQueueController") : nullptr;
    if (!createDqc) throw winrt::hresult_error(E_FAIL);
    winrt::check_hresult(createDqc(dqOpts,
        reinterpret_cast<ABI::Windows::System::IDispatcherQueueController**>(
            winrt::put_abi(bd->dqc))));

    bd->compositor = wuc::Compositor();

    auto interop = bd->compositor.as<
        ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop>();
    // isTopmost=false: true covered the HWND and left a black frame when the
    // swap-chain content visual failed to composite over HostBackdrop.
    winrt::check_hresult(interop->CreateDesktopWindowTarget(hwnd, false,
        reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(
            winrt::put_abi(bd->target))));

    bd->root = bd->compositor.CreateContainerVisual();
    // Fill the DesktopWindowTarget; Size alone at 16x16 left HostBackdrop as a
    // postage stamp and the rest of the window read as black.
    bd->root.RelativeSizeAdjustment({ 1.0f, 1.0f });

    bd->backdrop = bd->compositor.CreateSpriteVisual();
    bd->backdrop.RelativeSizeAdjustment({ 1.0f, 1.0f });
    // Tell DWM this HWND will host a HostBackdropBrush (Win10 1809+ /
    // DWMWA_USE_HOSTBACKDROPBRUSH = 17). Without it, CreateHostBackdropBrush
    // often samples pure black on NOREDIRECTIONBITMAP composition windows.
#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif
    {
        BOOL useHost = TRUE;
        HRESULT dhr = DwmSetWindowAttribute(hwnd, DWMWA_USE_HOSTBACKDROPBRUSH,
                                            &useHost, sizeof(useHost));
        fprintf(stderr, "[backdrop/comp] DWMWA_USE_HOSTBACKDROPBRUSH hr=0x%08X\n",
                (unsigned)dhr);
        fflush(stderr);
    }
    bd->backdrop.Brush(bd->compositor.CreateHostBackdropBrush());

    bd->tint = bd->compositor.CreateSpriteVisual();
    bd->tint.RelativeSizeAdjustment({ 1.0f, 1.0f });
    bd->tint.Brush(bd->compositor.CreateColorBrush(make_color(tintRGB, tintOpacity)));

    auto compInterop = bd->compositor.as<ABI::Windows::UI::Composition::ICompositorInterop>();
    // The compositor has to know the device that owns the swap chain. D3D11 is
    // handed over directly. D3D12 is wrapped with D3D11On12 first — CreateGraphicsDevice
    // only accepts a D3D11/D2D device, and an HWND swap chain fails this call
    // with DXGI_ERROR_UNSUPPORTED.
    {
        IDXGISwapChain1* sc = (IDXGISwapChain1*)swapchain;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        sc->GetDesc1(&desc);
        fprintf(stderr,
                "[backdrop/comp] sc desc %ux%u fmt=%u alpha=%u effect=%u flags=0x%X\n",
                desc.Width, desc.Height, (unsigned)desc.Format, (unsigned)desc.AlphaMode,
                (unsigned)desc.SwapEffect, (unsigned)desc.Flags);
        fflush(stderr);

        ID3D11Device* d3d11 = nullptr;
        IUnknown* d3d12 = nullptr;
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&d3d11)) && d3d11) {
            bd->d3dDevice = d3d11; // keep alive; ownership transferred to bd
            // Composition runs on a different thread — force multithread.
            ID3D11Multithread* mt = nullptr;
            if (SUCCEEDED(d3d11->QueryInterface(__uuidof(ID3D11Multithread), (void**)&mt)) && mt) {
                mt->SetMultithreadProtected(TRUE);
                mt->Release();
            }
        } else if (SUCCEEDED(sc->GetDevice(kIID_ID3D12Device, (void**)&d3d12)) && d3d12) {
            HMODULE dll = LoadLibraryW(L"d3d11.dll");
            typedef HRESULT(WINAPI* PFN_ON12)(IUnknown*, UINT, const D3D_FEATURE_LEVEL*, UINT,
                                              IUnknown* const*, UINT, UINT, ID3D11Device**,
                                              ID3D11DeviceContext**, D3D_FEATURE_LEVEL*);
            PFN_ON12 on12 = dll ? (PFN_ON12)GetProcAddress(dll, "D3D11On12CreateDevice") : nullptr;
            ID3D11Device* wrapped = nullptr;
            HRESULT ohr = on12 ? on12(d3d12, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       nullptr, 0, nullptr, 0, 0, &wrapped, nullptr, nullptr)
                               : E_FAIL;
            fprintf(stderr, "[backdrop/comp] D3D11On12CreateDevice hr=0x%08X\n", (unsigned)ohr);
            fflush(stderr);
            d3d12->Release();
            if (SUCCEEDED(ohr) && wrapped) bd->d3dDevice = wrapped;
        }
        if (bd->d3dDevice) {
            HRESULT ghr = compInterop->CreateGraphicsDevice(
                bd->d3dDevice, &bd->graphicsDevice);
            fprintf(stderr, "[backdrop/comp] CreateGraphicsDevice hr=0x%08X kept=%p\n",
                    (unsigned)ghr, (void*)bd->graphicsDevice);
            fflush(stderr);
            if (FAILED(ghr) && bd->graphicsDevice) {
                bd->graphicsDevice->Release();
                bd->graphicsDevice = nullptr;
            }
        }
    }
    wuc::ICompositionSurface surface{ nullptr };
    winrt::check_hresult(compInterop->CreateCompositionSurfaceForSwapChain(
        static_cast<IUnknown*>(swapchain),
        reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(
            winrt::put_abi(surface))));
    bd->content = bd->compositor.CreateSpriteVisual();
    bd->content.RelativeSizeAdjustment({ 1.0f, 1.0f });
    bd->content.Brush(bd->compositor.CreateSurfaceBrush(surface));

    bd->root.Children().InsertAtBottom(bd->backdrop);
    bd->root.Children().InsertAtTop(bd->tint);
    bd->root.Children().InsertAtTop(bd->content);
    bd->target.Root(bd->root);
}

// Path (B): DirectComposition hosting of the swap chain (no host-backdrop).
// Returns false on failure.
static bool attach_dcomp(UICompBackdrop* bd, HWND hwnd, void* swapchain) {
    IDXGISwapChain1* sc = (IDXGISwapChain1*)swapchain;
    HRESULT hr = E_FAIL;
    ID3D11Device* d3d = nullptr;
    if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&d3d)) && d3d) {
        IDXGIDevice* dxgi = nullptr;
        hr = d3d->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi);
        d3d->Release();
        if (FAILED(hr) || !dxgi) return false;
        hr = DCompositionCreateDevice(dxgi, __uuidof(IDCompositionDevice), (void**)&bd->dcompDevice);
        dxgi->Release();
    } else {
        // D3D12 composition swap chain: DCompositionCreateDevice3(nullptr) can
        // host an existing swap chain without owning the D3D12 device.
        HMODULE lib = LoadLibraryW(L"dcomp.dll");
        typedef HRESULT(WINAPI* PFN_CD3)(IUnknown*, REFIID, void**);
        PFN_CD3 fn = lib ? (PFN_CD3)GetProcAddress(lib, "DCompositionCreateDevice3") : nullptr;
        if (!fn) return false;
        hr = fn(nullptr, __uuidof(IDCompositionDevice), (void**)&bd->dcompDevice);
    }
    if (FAILED(hr) || !bd->dcompDevice) return false;

    hr = bd->dcompDevice->CreateTargetForHwnd(hwnd, TRUE, &bd->dcompTarget);
    if (FAILED(hr) || !bd->dcompTarget) return false;
    hr = bd->dcompDevice->CreateVisual(&bd->dcompVisual);
    if (FAILED(hr) || !bd->dcompVisual) return false;
    bd->dcompVisual->SetOffsetX(0.0f);
    bd->dcompVisual->SetOffsetY(0.0f);
    bd->dcompVisual->SetContent((IUnknown*)sc);
    bd->dcompTarget->SetRoot(bd->dcompVisual);
    bd->dcompDevice->Commit();
    {
        DXGI_SWAP_CHAIN_DESC1 d{};
        sc->GetDesc1(&d);
        RECT wr{}; GetClientRect(hwnd, &wr);
        fprintf(stderr, "[backdrop/comp] swapchain=%ux%u client=%ldx%ld\n",
                d.Width, d.Height, wr.right - wr.left, wr.bottom - wr.top);
        fflush(stderr);
    }
    return true;
}

extern "C" void* UIBackdropComposition_AttachToWindow(HWND hwnd, void* swapchain,
                                                      unsigned int tintRGB,
                                                      float tintOpacity,
                                                      int wantBlur) {
    if (!hwnd || !swapchain) return nullptr;
    try { winrt::init_apartment(winrt::apartment_type::single_threaded); }
    catch (winrt::hresult_error const&) {}

    auto bd = new UICompBackdrop();

    // (A) Real acrylic. Skipped when the caller only needs the swap chain on
    // screen (glass turned off, window still transparent).
    if (wantBlur) {
        try {
            attach_wuc(bd, hwnd, swapchain, tintRGB, tintOpacity);
            bd->usedWuc = true;
            fprintf(stderr, "[backdrop/comp] WUC host-backdrop acrylic attached\n"); fflush(stderr);
            return bd;
        } catch (winrt::hresult_error const& e) {
            fprintf(stderr, "[backdrop/comp] WUC path failed hr=0x%08X (%ls) — falling back to DComp\n",
                    (unsigned)e.code(), e.message().c_str());
            fflush(stderr);
        } catch (...) {
            fprintf(stderr, "[backdrop/comp] WUC path failed (unknown) — falling back to DComp\n");
            fflush(stderr);
        }
        // DesktopWindowTarget and DComp CreateTargetForHwnd cannot share an HWND.
        // Tear down any partial WUC state before the DComp fallback owns the window.
        try { if (bd->target) bd->target.Root(nullptr); } catch (...) {}
        bd->target = nullptr;
        bd->root = nullptr;
        bd->backdrop = nullptr;
        bd->tint = nullptr;
        bd->content = nullptr;
        bd->compositor = nullptr;
        bd->dqc = nullptr;
        if (bd->graphicsDevice) { bd->graphicsDevice->Release(); bd->graphicsDevice = nullptr; }
        if (bd->d3dDevice) { bd->d3dDevice->Release(); bd->d3dDevice = nullptr; }
    }

    // (B) Fallback: at least show content (transparent holes, no blur).
    if (attach_dcomp(bd, hwnd, swapchain)) {
        fprintf(stderr, "[backdrop/comp] DComp fallback attached (content only, no blur)\n");
        fflush(stderr);
        return bd;
    }

    fprintf(stderr, "[backdrop/comp] both paths failed\n"); fflush(stderr);
    UIBackdropComposition_Destroy(bd); // declared below; safe (releases what's set)
    return nullptr;
}

extern "C" void UIBackdropComposition_Resize(void* handle, int w, int h) {
    if (!handle) return;
    auto bd = static_cast<UICompBackdrop*>(handle);
    try {
        // Keep an explicit pixel size too — some builds ignore RelativeSizeAdjustment
        // on DesktopWindowTarget roots until Size is non-zero.
        if (bd->root) {
            bd->root.RelativeSizeAdjustment({ 1.0f, 1.0f });
            bd->root.Size({ (float)(w > 0 ? w : 1), (float)(h > 0 ? h : 1) });
        }
    } catch (...) {}
}

extern "C" void UIBackdropComposition_Destroy(void* handle) {
    if (!handle) return;
    auto bd = static_cast<UICompBackdrop*>(handle);
    try { if (bd->target) bd->target.Root(nullptr); } catch (...) {}
    if (bd->graphicsDevice) { bd->graphicsDevice->Release(); bd->graphicsDevice = nullptr; }
    if (bd->d3dDevice) { bd->d3dDevice->Release(); bd->d3dDevice = nullptr; }
    if (bd->dcompVisual) { bd->dcompVisual->Release(); bd->dcompVisual = nullptr; }
    if (bd->dcompTarget) { bd->dcompTarget->Release(); bd->dcompTarget = nullptr; }
    if (bd->dcompDevice) { bd->dcompDevice->Release(); bd->dcompDevice = nullptr; }
    delete bd;
}

#endif // _WIN32
