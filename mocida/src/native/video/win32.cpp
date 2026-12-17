/* Native Media Foundation presentation to a child HWND, no SDL and no
 * process-level player. HWND mode keeps composition with ordinary Win32
 * controls. Media Engine owns decoding, audio clock and presentation. */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "win32.h"
#include <commctrl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <memory>
#include <new>
#include <string>

using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT message = WM_APP + 145;
constexpr UINT_PTR subclass = 79;
constexpr DWORD stream = MF_SOURCE_READER_FIRST_VIDEO_STREAM;

struct MediaFunctions {
    const HMODULE platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const HMODULE reader = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    template<class Fn> static Fn load(HMODULE library, const char *name) {
        return library ? reinterpret_cast<Fn>(GetProcAddress(library, name)) : nullptr;
    }
    const decltype(&MFStartup) startup = load<decltype(&MFStartup)>(platform, "MFStartup");
    const decltype(&MFShutdown) shutdown = load<decltype(&MFShutdown)>(platform, "MFShutdown");
    const decltype(&MFCreateFile) file = load<decltype(&MFCreateFile)>(platform, "MFCreateFile");
    const decltype(&MFCreateMediaType) type = load<decltype(&MFCreateMediaType)>(platform, "MFCreateMediaType");
    const decltype(&MFCreateAttributes) attrs = load<decltype(&MFCreateAttributes)>(platform, "MFCreateAttributes");
    const decltype(&MFCreateSourceReaderFromByteStream) source =
        load<decltype(&MFCreateSourceReaderFromByteStream)>(reader, "MFCreateSourceReaderFromByteStream");
    explicit operator bool() const { return startup && shutdown && file && type && attrs && source; }
    ~MediaFunctions() {
        if (reader) FreeLibrary(reader);
        if (platform) FreeLibrary(platform);
    }
};

const MediaFunctions& api() {
    static const MediaFunctions functions; // lazy, not a requirement for forms without Video
    return functions;
}

struct MediaRuntime {
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HRESULT media = (SUCCEEDED(com) || com == RPC_E_CHANGED_MODE) && api()
        ? api().startup(MF_VERSION, MFSTARTUP_FULL) : E_NOINTERFACE;
    ~MediaRuntime() {
        if (SUCCEEDED(media)) api().shutdown();
        if (SUCCEEDED(com)) CoUninitialize();
    }
    explicit operator bool() const { return SUCCEEDED(media); }
};

struct LocalMovie {
    std::wstring path;
    const wchar_t *extension = nullptr;
    const wchar_t *mime = nullptr;
};

bool from_path(const char *utf8, LocalMovie& local) {
    if (!utf8) return false;
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, nullptr, 0);
    if (length < 5 || length > 32767) return false;
    local.path.resize(length);
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, &local.path[0], length) != length)
        return false;
    local.path.resize(length - 1);
    const wchar_t *p = local.path.c_str();
    if (local.path.rfind(L"\\\\?\\", 0) == 0) p += 4;
    if (std::wcslen(p) < 3 || !((p[0] >= L'a' && p[0] <= L'z') || (p[0] >= L'A' && p[0] <= L'Z')) ||
        p[1] != L':' || (p[2] != L'\\' && p[2] != L'/')) return false;
    const wchar_t drive[] = {p[0], L':', L'\\', 0};
    const UINT type = GetDriveTypeW(drive);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_CDROM && type != DRIVE_RAMDISK)
        return false;
    const wchar_t *ext = std::wcsrchr(p, L'.');
    if (!ext) return false;
    if (_wcsicmp(ext, L".mp4") == 0 || _wcsicmp(ext, L".m4v") == 0) {
        local.extension = L"mocida.mp4";
        local.mime = L"video/mp4";
    } else if (_wcsicmp(ext, L".mov") == 0) {
        local.extension = L"mocida.mov";
        local.mime = L"video/quicktime";
    } else return false;
    WIN32_FILE_ATTRIBUTE_DATA meta{};
    return GetFileAttributesExW(local.path.c_str(), GetFileExInfoStandard, &meta) &&
        !(meta.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !meta.nFileSizeHigh && meta.nFileSizeLow && meta.nFileSizeLow <= (256u << 20);
}

HRESULT open_movie(const LocalMovie& file, IMFByteStream **out) {
    ComPtr<IMFByteStream> bytes;
    HRESULT hr = api().file(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE,
                             file.path.c_str(), &bytes);
    if (FAILED(hr)) return hr;
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(bytes.As(&attrs))) {
        attrs->SetString(MF_BYTESTREAM_ORIGIN_NAME, file.extension);
        attrs->SetString(MF_BYTESTREAM_CONTENT_TYPE, file.mime);
    }
    *out = bytes.Detach();
    return S_OK;
}

bool decode_first_frame(const LocalMovie& movie) {
    ComPtr<IMFByteStream> bytes;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type, decoded;
    UINT32 width = 0, height = 0;
    if (FAILED(open_movie(movie, &bytes)) ||
        FAILED(api().source(bytes.Get(), nullptr, &reader)) ||
        FAILED(reader->GetNativeMediaType(stream, 0, &type)) ||
        FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
        !width || width > 4096 || !height || height > 2160 ||
        FAILED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(reader->SetStreamSelection(stream, TRUE)) ||
        FAILED(api().type(&decoded)) ||
        FAILED(decoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(decoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) ||
        FAILED(reader->SetCurrentMediaType(stream, nullptr, decoded.Get()))) return false;
    for (int i = 0; i < 16; ++i) {
        ComPtr<IMFSample> sample;
        DWORD flags = 0;
        if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample)) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) return false;
        if (sample) {
            DWORD length = 0;
            return SUCCEEDED(sample->GetTotalLength(&length)) && length >= size_t(width) * height;
        }
    }
    return false;
}

struct Notifications final : IMFMediaEngineNotify {
    std::atomic<ULONG> refs{1};
    std::atomic<HWND> window;
    explicit Notifications(HWND w) : window(w) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IMFMediaEngineNotify)) return E_NOINTERFACE;
        *out = static_cast<IMFMediaEngineNotify *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG left = --refs;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR param1, DWORD) override {
        if (event == MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE) {
            SetEvent(reinterpret_cast<HANDLE>(param1));
            return S_OK;
        }
        if (event == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA || event == MF_MEDIA_ENGINE_EVENT_LOADEDDATA ||
            event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY || event == MF_MEDIA_ENGINE_EVENT_ERROR) {
            if (HWND w = window.load()) PostMessageW(w, message, event, 0);
        }
        return S_OK;
    }
};

struct Player {
    MediaRuntime runtime; // outlives all COM objects below it
    ComPtr<Notifications> notify;
    ComPtr<IMFByteStream> input;
    ComPtr<IMFMediaEngineEx> engine;
    bool autoplay = false, ready = false, started = false;
    int fit = UI_NATIVE_FIT_CONTAIN, radius = 0;
    LONG clipWidth = 0, clipHeight = 0;
    UINT clipDpi = 0;
    void (*failure)(void *) = nullptr;
    void *data = nullptr;
    ~Player() {
        if (notify) notify->window.store(nullptr);
        if (engine) engine->Shutdown();
    }
    bool open(HWND w, const UINativeControl& ctrl, bool visible) {
        LocalMovie clip;
        if (!runtime || !from_path(ctrl.assetPath, clip) || !decode_first_frame(clip)) return false;
        if (FAILED(open_movie(clip, &input))) return false;
        notify.Attach(new(std::nothrow) Notifications(w));
        if (!notify) return false;
        ComPtr<IMFAttributes> attrs;
        ComPtr<IMFMediaEngineClassFactory> factory;
        ComPtr<IMFMediaEngine> base;
        if (FAILED(api().attrs(&attrs, 2)) ||
            FAILED(attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get())) ||
            FAILED(attrs->SetUINT64(MF_MEDIA_ENGINE_PLAYBACK_HWND, reinterpret_cast<UINT_PTR>(w))) ||
            FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateInstance(MF_MEDIA_ENGINE_DISABLE_LOCAL_PLUGINS, attrs.Get(), &base)) ||
            FAILED(base.As(&engine))) return false;
        autoplay = visible && (ctrl.value & UI_NATIVE_VIDEO_AUTOPLAY);
        fit = ctrl.imageFit;
        radius = ctrl.minimum;
        if (FAILED(engine->SetVolume(ctrl.maximum / 1000.0)) ||
            FAILED(engine->SetMuted(!!(ctrl.value & UI_NATIVE_VIDEO_MUTED))) ||
            FAILED(engine->SetLoop(!!(ctrl.value & UI_NATIVE_VIDEO_REPEAT))) ||
            FAILED(engine->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC))) return false;
        // The extension is an origin hint, not an external URL.
        BSTR origin = SysAllocString(clip.extension);
        if (!origin) return false;
        const HRESULT hr = engine->SetSourceFromByteStream(input.Get(), origin);
        SysFreeString(origin);
        return SUCCEEDED(hr);
    }
    void resize(HWND w) {
        RECT box{};
        if (!GetClientRect(w, &box) || box.right < 1 || box.bottom < 1) return;
        const LONG width = box.right, height = box.bottom;
        const UINT dpi = GetDpiForWindow(w);
        if (radius && (width != clipWidth || height != clipHeight || dpi != clipDpi)) {
            const int diameter = std::min<int>(std::min(width, height), MulDiv(radius * 2, dpi ? dpi : 96, 96));
            HRGN clip = CreateRoundRectRgn(0, 0, width + 1, height + 1, diameter, diameter);
            if (clip) {
                clipWidth = width; clipHeight = height; clipDpi = dpi;
                if (!SetWindowRgn(w, clip, FALSE)) {
                    DeleteObject(clip);
                    clipWidth = clipHeight = 0;
                }
            }
        }
        DWORD nativeWidth = 0, nativeHeight = 0;
        if (FAILED(engine->GetVideoAspectRatio(&nativeWidth, &nativeHeight)) || !nativeWidth || !nativeHeight)
            return;
        MFVideoNormalizedRect source = {0, 0, 1, 1};
        const double src = double(nativeWidth) / nativeHeight, dst = double(width) / height;
        if (fit == UI_NATIVE_FIT_COVER) {
            if (src > dst) {
                source.left = float((1 - dst / src) / 2);
                source.right = 1 - source.left;
            } else {
                source.top = float((1 - src / dst) / 2);
                source.bottom = 1 - source.top;
            }
        } else if (fit == UI_NATIVE_FIT_CONTAIN) {
            if (src > dst) {
                const LONG inner = std::max<LONG>(1, static_cast<LONG>(width / src + 0.5));
                box.top = (height - inner) / 2;
                box.bottom = box.top + inner;
            } else {
                const LONG inner = std::max<LONG>(1, static_cast<LONG>(height * src + 0.5));
                box.left = (width - inner) / 2;
                box.right = box.left + inner;
            }
        }
        const MFARGB black{0,0,0,255};
        engine->UpdateVideoStream(&source, &box, &black);
    }
    void play_if_ready(HWND w) {
        if (autoplay && !started && IsWindowVisible(w) && !IsIconic(GetAncestor(w, GA_ROOT))) {
            started = SUCCEEDED(engine->Play());
            if (!started && failure) failure(data);
        }
    }
};

LRESULT CALLBACK video_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR token, DWORD_PTR raw) {
    auto& player = *reinterpret_cast<Player *>(raw);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_SIZE:
    case WM_DPICHANGED_AFTERPARENT:
        player.resize(w);
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(w, &paint);
        if (!player.ready) FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        else player.engine->UpdateVideoStream(nullptr, nullptr, nullptr);
        EndPaint(w, &paint);
        player.play_if_ready(w);
        return 0;
    }
    case message:
        if (wp == MF_MEDIA_ENGINE_EVENT_ERROR) {
            if (player.failure) player.failure(player.data);
            return 0;
        }
        if (wp == MF_MEDIA_ENGINE_EVENT_LOADEDDATA || wp == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY)
            player.ready = true;
        player.resize(w);
        InvalidateRect(w, nullptr, FALSE);
        player.play_if_ready(w);
        return 0;
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, video_proc, token);
        delete &player;
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}
} // namespace

extern "C" int mocida_win_video_check(const UINativeControl *c) {
    try {
        MediaRuntime runtime;
        LocalMovie clip;
        return runtime && from_path(c->assetPath, clip) && decode_first_frame(clip);
    } catch (...) {
        return 0;
    }
}

extern "C" int mocida_win_video_attach(HWND w, const UINativeControl *c, int visible,
                                       void (*failure)(void *), void *data) {
    try {
        auto player = std::make_unique<Player>();
        player->failure = failure;
        player->data = data;
        if (!player->open(w, *c, visible) ||
            !SetWindowSubclass(w, video_proc, subclass, reinterpret_cast<DWORD_PTR>(player.get()))) return 0;
        player->resize(w);
        player.release();
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" int mocida_win_video_observe(HWND w, int *ready, double *time) {
    DWORD_PTR context = 0;
    if (!ready || !time || !GetWindowSubclass(w, video_proc, subclass, &context)) return 0;
    auto& player = *reinterpret_cast<Player *>(context);
    *ready = player.ready ? 2 : (player.engine->GetReadyState() > MF_MEDIA_ENGINE_READY_HAVE_NOTHING ? 1 : 0);
    *time = player.engine->GetCurrentTime();
    return std::isfinite(*time);
}
