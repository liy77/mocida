/* Official WebView2 C++ SDK, with a stock child controller, no JS/native bridge. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <WebView2.h>
#include <wrl.h>
#include <memory>
#include <string>
#include <utility>
#include "webview_win32.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {
std::string utf8(const wchar_t *wide) {
    if (!wide || !*wide) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, nullptr, 0, nullptr, nullptr);
    if (count <= 0 || count > 16385) return {};
    std::string text(static_cast<size_t>(count), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1,
                            text.data(), count, nullptr, nullptr)) return {};
    text.pop_back();
    return text;
}

std::wstring utf16(const char *text) {
    if (!text || !*text) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, nullptr, 0);
    if (count <= 0 || count > 16385) return {};
    std::wstring wide(static_cast<size_t>(count), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide.data(), count)) return {};
    wide.pop_back();
    return wide;
}

struct Session {
    HWND parent;
    std::wstring uri;
    MocidaWebViewResult callback;
    void *data;
    ComPtr<ICoreWebView2Controller> controller;

    void resize() const {
        RECT box;
        if (controller && GetClientRect(parent, &box)) controller->put_Bounds(box);
    }

    void fail() const {
        if (IsWindow(parent)) SetWindowTextW(parent, L"Browser unavailable");
        if (callback) callback(data, -1, nullptr);
    }
};

bool configure(const std::shared_ptr<Session> &session) {
    ComPtr<ICoreWebView2> web;
    if (FAILED(session->controller->get_CoreWebView2(&web)) || !web) return false;
    ComPtr<ICoreWebView2Settings> settings;
    if (FAILED(web->get_Settings(&settings)) || !settings) return false;
    if (FAILED(settings->put_AreHostObjectsAllowed(FALSE)) ||
        FAILED(settings->put_IsWebMessageEnabled(FALSE)) ||
        FAILED(settings->put_AreDefaultContextMenusEnabled(FALSE)) ||
        FAILED(settings->put_AreDevToolsEnabled(FALSE))) return false;
    EventRegistrationToken ignored{};
    auto navigation = Callback<ICoreWebView2NavigationStartingEventHandler>(
        [](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *args) -> HRESULT {
            LPWSTR raw = nullptr;
            const HRESULT rc = args->get_Uri(&raw);
            const std::string url = utf8(raw);
            CoTaskMemFree(raw);
            if (FAILED(rc) || !mocida_native_web_url(url.c_str())) args->put_Cancel(TRUE);
            return S_OK;
        });
    if (FAILED(web->add_NavigationStarting(navigation.Get(), &ignored)) ||
        FAILED(web->add_FrameNavigationStarting(navigation.Get(), &ignored))) return false;
    auto permission = Callback<ICoreWebView2PermissionRequestedEventHandler>(
        [](ICoreWebView2 *, ICoreWebView2PermissionRequestedEventArgs *args) -> HRESULT {
            args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
            return S_OK;
        });
    if (FAILED(web->add_PermissionRequested(permission.Get(), &ignored))) return false;
    auto popup = Callback<ICoreWebView2NewWindowRequestedEventHandler>(
        [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) -> HRESULT {
            args->put_Handled(TRUE);
            return S_OK;
        });
    if (FAILED(web->add_NewWindowRequested(popup.Get(), &ignored))) return false;
    auto download = Callback<ICoreWebView2DownloadStartingEventHandler>(
        [](ICoreWebView2 *, ICoreWebView2DownloadStartingEventArgs *args) -> HRESULT {
            args->put_Cancel(TRUE);
            args->put_Handled(TRUE);
            return S_OK;
        });
    ComPtr<ICoreWebView2_4> web4;
    if (FAILED(web.As(&web4)) || FAILED(web4->add_DownloadStarting(download.Get(), &ignored))) return false;

    const std::weak_ptr<Session> weak(session);
    auto finished = Callback<ICoreWebView2NavigationCompletedEventHandler>(
        [weak](ICoreWebView2 *webview, ICoreWebView2NavigationCompletedEventArgs *args) -> HRESULT {
            auto state = weak.lock();
            if (!state || !state->callback) return S_OK;
            BOOL ok = FALSE;
            if (FAILED(args->get_IsSuccess(&ok)) || !ok) return S_OK; /* engine handles error page */
            LPWSTR raw = nullptr;
            webview->get_DocumentTitle(&raw);
            const std::string title = utf8(raw);
            CoTaskMemFree(raw);
            state->callback(state->data, 1, title.c_str());
            return S_OK;
        });
    if (FAILED(web->add_NavigationCompleted(finished.Get(), &ignored))) return false;
    session->resize();
    session->controller->put_IsVisible(TRUE);
    return SUCCEEDED(web->Navigate(session->uri.c_str()));
}

std::wstring data_dir() {
    PWSTR base = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &base)) || !base)
        return {};
    std::wstring dir(base);
    CoTaskMemFree(base);
    dir += L"\\Mocida";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\NativeWebView";
    return dir;
}
} // namespace

struct MocidaWinWebView {
    std::shared_ptr<Session> state;
};

extern "C" int mocida_win_webview_available(void) {
    LPWSTR version = nullptr;
    const HRESULT rc = GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    const bool found = SUCCEEDED(rc) && version && *version;
    CoTaskMemFree(version);
    return found;
}

extern "C" MocidaWinWebView *mocida_win_webview_create(HWND parent, const char *url,
                                                       MocidaWebViewResult done, void *data) {
    if (!mocida_native_web_url(url)) return nullptr;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return nullptr;
    try {
        std::wstring directory = data_dir();
        std::wstring uri = utf16(url);
        if (!directory.empty() && !uri.empty()) {
            auto session = std::make_shared<Session>(Session{parent, std::move(uri), done, data, {}});
            const std::weak_ptr<Session> weak(session);
            auto on_environment = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [weak](HRESULT rc, ICoreWebView2Environment *environment) -> HRESULT {
                    auto state = weak.lock();
                    if (!state) return S_OK;
                    ComPtr<ICoreWebView2Environment10> env10;
                    ComPtr<ICoreWebView2ControllerOptions> options;
                    if (FAILED(rc) || !environment ||
                        FAILED(environment->QueryInterface(IID_PPV_ARGS(&env10))) ||
                        FAILED(env10->CreateCoreWebView2ControllerOptions(&options)) ||
                        FAILED(options->put_ProfileName(L"MocidaNative")) ||
                        FAILED(options->put_IsInPrivateModeEnabled(TRUE))) {
                        state->fail();
                        return S_OK;
                    }
                    auto on_view = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [weak](HRESULT result, ICoreWebView2Controller *control) -> HRESULT {
                            auto state = weak.lock();
                            if (!state) {
                                if (control) control->Close();
                                return S_OK;
                            }
                            if (FAILED(result) || !control) {
                                state->fail();
                                return S_OK;
                            }
                            state->controller = control;
                            if (!configure(state)) {
                                state->controller->Close();
                                state->controller.Reset();
                                state->fail();
                            }
                            return S_OK;
                        });
                    if (FAILED(env10->CreateCoreWebView2ControllerWithOptions(
                            state->parent, options.Get(), on_view.Get()))) state->fail();
                    return S_OK;
                });
            auto owner = std::make_unique<MocidaWinWebView>(MocidaWinWebView{session});
            if (SUCCEEDED(CreateCoreWebView2EnvironmentWithOptions(
                    nullptr, directory.c_str(), nullptr, on_environment.Get()))) return owner.release();
        }
    } catch (...) {
        /* Do not propagate an allocation/COM setup exception through C. */
    }
    CoUninitialize();
    return nullptr;
}

extern "C" void mocida_win_webview_resize(MocidaWinWebView *web) {
    if (web) web->state->resize();
}

extern "C" void mocida_win_webview_focus(MocidaWinWebView *web) {
    if (web && web->state->controller)
        web->state->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

extern "C" void mocida_win_webview_destroy(MocidaWinWebView *web) {
    if (!web) return;
    if (web->state->controller) web->state->controller->Close();
    delete web; /* queued async callbacks only hold a weak reference */
    CoUninitialize();
}
