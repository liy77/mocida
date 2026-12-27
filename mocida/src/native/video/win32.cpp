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
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "windowscodecs.lib")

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
    bool sound = false; // no picture to decode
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
    } else if (_wcsicmp(ext, L".m4a") == 0) {
        local.extension = L"mocida.m4a";
        local.mime = L"audio/mp4";
        local.sound = true;
    } else if (_wcsicmp(ext, L".mp3") == 0) {
        local.extension = L"mocida.mp3";
        local.mime = L"audio/mpeg";
        local.sound = true;
    } else if (_wcsicmp(ext, L".wav") == 0) {
        local.extension = L"mocida.wav";
        local.mime = L"audio/wav";
        local.sound = true;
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
    if (movie.sound) return true;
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

// The pictures of a short clip, reduced: what an animated image in a view shows.
struct Film {
    ComPtr<IMFByteStream> bytes;
    ComPtr<IMFSourceReader> reader;
    UINT32 pitch = 0, rows = 0; // the coded picture
    UINT32 left = 0, top = 0, width = 0, height = 0; // what of it is shown
    bool wide = false; // BT.709 colours
    std::vector<uint32_t> out;
    UINT32 across = 0, down = 0;

    bool shape(UINT32 side) {
        ComPtr<IMFMediaType> type;
        if (FAILED(reader->GetCurrentMediaType(stream, &type)) ||
            FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &pitch, &rows)) ||
            !pitch || pitch > 4096 || !rows || rows > 4096) return false;
        left = top = 0;
        width = pitch;
        height = rows;
        MFVideoArea area{};
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8 *>(&area), sizeof area, nullptr)) &&
            area.Area.cx > 0 && area.Area.cy > 0 && area.OffsetX.value >= 0 && area.OffsetY.value >= 0 &&
            UINT32(area.OffsetX.value + area.Area.cx) <= pitch && UINT32(area.OffsetY.value + area.Area.cy) <= rows) {
            left = area.OffsetX.value;
            top = area.OffsetY.value;
            width = area.Area.cx;
            height = area.Area.cy;
        }
        wide = height >= 720;
        const double k = std::min(1.0, double(side) / std::max(width, height));
        across = std::max<UINT32>(1, UINT32(width * k));
        down = std::max<UINT32>(1, UINT32(height * k));
        out.resize(size_t(across) * down);
        return true;
    }
    bool open(const wchar_t *path, UINT32 side) {
        LocalMovie movie;
        movie.path = path;
        movie.extension = L"clip.mp4";
        movie.mime = L"video/mp4";
        ComPtr<IMFMediaType> decoded;
        return SUCCEEDED(open_movie(movie, &bytes)) &&
            SUCCEEDED(api().source(bytes.Get(), nullptr, &reader)) &&
            SUCCEEDED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) &&
            SUCCEEDED(reader->SetStreamSelection(stream, TRUE)) &&
            SUCCEEDED(api().type(&decoded)) &&
            SUCCEEDED(decoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
            SUCCEEDED(decoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) &&
            SUCCEEDED(reader->SetCurrentMediaType(stream, nullptr, decoded.Get())) && shape(side);
    }
    // Averages the pixels under each target pixel and turns them into opaque ARGB.
    bool draw(IMFSample *sample) {
        ComPtr<IMFMediaBuffer> buffer;
        BYTE *data = nullptr;
        DWORD length = 0;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&data, nullptr, &length))) return false;
        const bool whole = length >= size_t(pitch) * rows * 3 / 2;
        const BYTE *chroma = data + size_t(pitch) * rows;
        const int rv = wide ? 459 : 409, gu = wide ? 55 : 100, gv = wide ? 136 : 208, bu = wide ? 541 : 516;
        for (UINT32 y = 0; whole && y < down; ++y) {
            const UINT32 y0 = top + y * height / down, y1 = std::max(y0 + 1, top + (y + 1) * height / down);
            for (UINT32 x = 0; x < across; ++x) {
                const UINT32 x0 = left + x * width / across, x1 = std::max(x0 + 1, left + (x + 1) * width / across);
                UINT32 sum = 0;
                for (UINT32 j = y0; j < y1; ++j)
                    for (UINT32 i = x0; i < x1; ++i) sum += data[size_t(j) * pitch + i];
                const int luma = 298 * (int(sum / ((y1 - y0) * (x1 - x0))) - 16) + 128;
                const BYTE *tint = chroma + size_t((y0 + y1) / 4) * pitch + ((x0 + x1) / 4) * 2;
                const int u = tint[0] - 128, v = tint[1] - 128;
                const auto channel = [](int value) { return UINT32(std::min(255, std::max(0, value >> 8))); };
                out[size_t(y) * across + x] = 0xff000000u | channel(luma + rv * v) << 16 |
                    channel(luma - gu * u - gv * v) << 8 | channel(luma + bu * u);
            }
        }
        buffer->Unlock();
        return whole;
    }
};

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
            event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY || event == MF_MEDIA_ENGINE_EVENT_SEEKED ||
            event == MF_MEDIA_ENGINE_EVENT_ERROR) {
            if (HWND w = window.load()) PostMessageW(w, message, event, 0);
        }
        return S_OK;
    }
};

constexpr UINT_PTR hold_timer = 0x7102;

// Liquid glass over a picture held in memory: the backdrop is blurred, bent at
// the rim like a thick lens (colours spreading slightly) and lit from above.
struct Picture {
    int width, height;
    DWORD *pixels;
};

double rounded_distance(double x, double y, double l, double t, double r, double b, double radius) {
    const double qx = std::fabs(x - (l + r) / 2) - ((r - l) / 2 - radius);
    const double qy = std::fabs(y - (t + b) / 2) - ((b - t) / 2 - radius);
    const double ox = std::max(qx, 0.0), oy = std::max(qy, 0.0);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0) - radius;
}

void mix_pixel(Picture& out, int x, int y, double red, double green, double blue, double amount) {
    if (x < 0 || y < 0 || x >= out.width || y >= out.height || amount <= 0) return;
    DWORD& p = out.pixels[y * out.width + x];
    const double keep = 1 - std::min(1.0, amount), take = 1 - keep;
    const int r = int(((p >> 16) & 255) * keep + std::min(255.0, red) * take + 0.5);
    const int g = int(((p >> 8) & 255) * keep + std::min(255.0, green) * take + 0.5);
    const int b = int((p & 255) * keep + std::min(255.0, blue) * take + 0.5);
    p = 0xff000000u | (r << 16) | (g << 8) | b;
}

// A plain translucent rounded shape, for the scrubber and the speed chip.
void fill_round(Picture& out, double l, double t, double r, double b, double alpha) {
    const double radius = std::min(r - l, b - t) / 2;
    for (int y = int(t) - 1; y <= int(b) + 1; ++y)
        for (int x = int(l) - 1; x <= int(r) + 1; ++x) {
            const double cover = 0.5 - rounded_distance(x + 0.5, y + 0.5, l, t, r, b, radius);
            if (cover > 0) mix_pixel(out, x, y, 255, 255, 255, alpha * std::min(1.0, cover));
        }
}

void liquid_glass(Picture& out, double l, double t, double r, double b, double scale) {
    const double radius = std::min(r - l, b - t) / 2;
    const double band = std::min(radius, 20 * scale), push = 26 * scale;
    const int margin = int(push * 1.2) + 4;
    const int left = std::max(0, int(l) - margin), top = std::max(0, int(t) - margin);
    const int right = std::min(out.width, int(r) + margin), bottom = std::min(out.height, int(b) + margin);
    const int wide = right - left, tall = bottom - top;
    if (wide < 2 || tall < 2) return;
    std::vector<DWORD> sharp(size_t(wide) * tall), soft, pass;
    for (int y = 0; y < tall; ++y)
        std::memcpy(&sharp[size_t(y) * wide], out.pixels + (y + top) * out.width + left, size_t(wide) * 4);
    soft = sharp;
    pass = sharp;
    const int reach = std::max(2, int(4 * scale));
    auto blur = [&](const std::vector<DWORD>& from, std::vector<DWORD>& to, int count, int length, int step, int line) {
        for (int i = 0; i < count; ++i) {
            const size_t base = size_t(i) * line;
            int sr = 0, sg = 0, sb = 0;
            auto at = [&](int k) { return from[base + size_t(std::min(length - 1, std::max(0, k))) * step]; };
            for (int k = -reach; k <= reach; ++k) {
                const DWORD p = at(k);
                sr += (p >> 16) & 255; sg += (p >> 8) & 255; sb += p & 255;
            }
            const int n = reach * 2 + 1;
            for (int k = 0; k < length; ++k) {
                to[base + size_t(k) * step] = ((sr / n) << 16) | ((sg / n) << 8) | (sb / n);
                const DWORD gone = at(k - reach), next = at(k + reach + 1);
                sr += int((next >> 16) & 255) - int((gone >> 16) & 255);
                sg += int((next >> 8) & 255) - int((gone >> 8) & 255);
                sb += int(next & 255) - int(gone & 255);
            }
        }
    };
    for (int twice = 0; twice < 2; ++twice) {
        blur(soft, pass, tall, wide, 1, wide);
        blur(pass, soft, wide, tall, wide, 1);
    }
    auto sample = [&](double x, double y, int shift, double frost) {
        const int ix = std::min(wide - 1, std::max(0, int(x) - left));
        const int iy = std::min(tall - 1, std::max(0, int(y) - top));
        const size_t at = size_t(iy) * wide + ix;
        return ((sharp[at] >> shift) & 255) * (1 - frost) + ((soft[at] >> shift) & 255) * frost;
    };
    auto distance = [&](double x, double y) { return rounded_distance(x, y, l, t, r, b, radius); };
    const double shade = 10 * scale;
    for (int y = int(t - shade); y < int(b + shade) + 1; ++y)
        for (int x = int(l - shade); x < int(r + shade) + 1; ++x) {
            const double px = x + 0.5, py = y + 0.5, d = distance(px, py);
            if (d > 0.5) { // a soft shadow lifts the glass off the picture
                if (d < shade) mix_pixel(out, x, y, 0, 0, 0, 0.26 * (1 - d / shade) * (1 - d / shade));
                continue;
            }
            double nx = distance(px + 1, py) - distance(px - 1, py);
            double ny = distance(px, py + 1) - distance(px, py - 1);
            const double length = std::sqrt(nx * nx + ny * ny);
            if (length > 0) { nx /= length; ny /= length; }
            const double depth = std::max(0.0, -d);
            const double edge = std::max(0.0, 1 - depth / band);
            const double bend = edge * edge * push;
            // Frosted in the middle, clear at the rim so the refraction shows.
            const double frost = 1 - edge * 0.85;
            double colour[3];
            for (int c = 0; c < 3; ++c) {
                const double spread = bend * (1.18 - 0.18 * c); // red bends most
                colour[c] = sample(px - nx * spread, py - ny * spread, 16 - 8 * c, frost);
            }
            const double grey = 0.30 * colour[0] + 0.59 * colour[1] + 0.11 * colour[2];
            const double facing = nx * -0.45 + ny * -0.89; // light from the upper left
            const double rim = std::max(0.0, 1 - std::fabs(depth - 0.9 * scale) / (1.1 * scale));
            const double light = 255 * (std::pow(edge, 4) * (0.42 * std::max(0.0, facing) + 0.26 * std::max(0.0, -facing))
                                        + rim * (0.14 + 0.48 * std::fabs(facing))
                                        + 0.07 * std::max(0.0, 1 - (py - t) / (b - t) * 1.8));
            for (int c = 0; c < 3; ++c) {
                const double vivid = std::min(255.0, std::max(0.0, grey + (colour[c] - grey) * 1.45));
                // Smoked just enough for white symbols to read over bright frames.
                colour[c] = vivid * (0.66 + 0.24 * edge) + light;
            }
            mix_pixel(out, x, y, colour[0], colour[1], colour[2], 0.5 - d);
        }
}

// The last composed picture, ready to be copied to the window at any time.
struct Surface {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    void *bits = nullptr;
    LONG width = 0, height = 0;
    void clear() {
        if (dc && previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc = nullptr; bitmap = nullptr; previous = nullptr; bits = nullptr;
        width = height = 0;
    }
    bool size(LONG w, LONG h) {
        if (bits && w == width && h == height) return true;
        clear();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        if (dc) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap || !bits) { clear(); return false; }
        previous = SelectObject(dc, bitmap);
        width = w; height = h;
        return true;
    }
    ~Surface() { clear(); }
};

struct Player {
    MediaRuntime runtime; // outlives all COM objects below it
    ComPtr<Notifications> notify;
    ComPtr<IMFByteStream> input_bytes;
    ComPtr<IMFMediaEngineEx> engine;
    bool autoplay = false, started = false;
    std::atomic<bool> ready{false};
    int fit = UI_NATIVE_FIT_CONTAIN, radius = 0;
    LONG clipWidth = 0, clipHeight = 0;
    UINT clipDpi = 0;
    void (*failure)(void *) = nullptr;
    void *data = nullptr;
    bool paused = false, muted = false;
    struct { bool set = false, paused = false, muted = false; int rate = 100; } wanted;
    // A close button in the corner: `closing` while it is held down, `closed` until the view reads it.
    bool closable = false, closing = false, closed = false;
    bool controls = false, pressed = false, held = false, seeking = false, resume = false;
    double rate = 1.0;
    bool volume_open = false, adjusting = false; // the volume slider over the speaker
    HWND host = nullptr;
    // Media Foundation ignores the origin of its target box, so the picture has a window of its
    // own, already the right size and in the middle of the host.
    HWND screen = nullptr;
    ComPtr<IWICImagingFactory> imaging;
    ComPtr<IWICBitmap> frame; // the current picture, at the size it is shown
    LONG frameWidth = 0, frameHeight = 0;
    bool drawn = true; // whether the last paint had the bar
    ULONGLONG touched = 0; // last pointer activity; the bar fades out after it
    // Pictures are composed and shown on their own thread, so a busy interface
    // never holds the film back. `lock` guards everything above.
    std::recursive_mutex lock;
    std::thread worker;
    std::atomic<bool> quit{false}, dirty{true};
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Surface surface;
    ~Player() {
        quit = true;
        if (wake) SetEvent(wake);
        if (worker.joinable()) worker.join();
        if (wake) CloseHandle(wake);
        frame.Reset();
        imaging.Reset();
        if (notify) notify->window.store(nullptr);
        if (engine) engine->Shutdown();
        if (screen) DestroyWindow(screen);
    }
    int scaled(int value) const {
        const UINT dpi = GetDpiForWindow(host);
        return MulDiv(value, dpi ? dpi : 96, 96);
    }
    // A short control is an audio bar: the strip is all there is.
    bool audio_only() const {
        RECT box{};
        GetClientRect(host, &box);
        return box.bottom < scaled(100);
    }
    // The floating capsule that holds the controls, in host coordinates.
    RECT strip() const {
        RECT box{};
        GetClientRect(host, &box);
        if (audio_only()) InflateRect(&box, -scaled(4), -scaled(4));
        else box = {box.left + scaled(10), box.bottom - scaled(54), box.right - scaled(10), box.bottom - scaled(10)};
        return box;
    }
    RECT seek_bar() const {
        RECT box = strip();
        box.left += scaled(164);
        box.right -= scaled(152);
        if (box.right < box.left + 1) box.right = box.left + 1;
        return box;
    }
    // On the left: a second click there does not reach the close button of the window.
    RECT close_button() const { return {scaled(16), scaled(16), scaled(60), scaled(60)}; }
    bool on_close(int x, int y) const {
        const RECT box = close_button();
        return closable && PtInRect(&box, POINT{x, y});
    }
    // The speaker symbol's slice of the capsule.
    RECT speaker() const {
        RECT box = strip();
        box.left = box.right - scaled(46);
        return box;
    }
    // Where the volume is set: a capsule standing over the speaker, or, in an audio
    // bar with no room above, the place of the timeline.
    RECT volume_panel() const {
        if (audio_only()) return seek_bar();
        const RECT area = strip();
        return {area.right - scaled(42), area.top - scaled(132), area.right - scaled(8), area.top - scaled(6)};
    }
    bool volume_area(int x, int y) const {
        const RECT icon = speaker(), panel = volume_panel();
        const POINT at{x, y};
        if (PtInRect(&icon, at)) return true;
        if (!volume_open) return false;
        if (audio_only()) return x >= panel.left - scaled(10) && x < icon.right && y >= icon.top && y < icon.bottom;
        return x >= panel.left - scaled(6) && x < panel.right + scaled(6) && y >= panel.top - scaled(6) && y < icon.top;
    }
    void set_volume(int x, int y) {
        const RECT panel = volume_panel();
        double level = audio_only()
            ? double(x - panel.left) / std::max<LONG>(1, panel.right - panel.left)
            : double(panel.bottom - scaled(12) - y) / std::max<LONG>(1, panel.bottom - panel.top - scaled(24));
        level = std::min(1.0, std::max(0.0, level));
        engine->SetVolume(level);
        muted = level <= 0.001;
        engine->SetMuted(muted);
        present();
    }
    bool bar_shown() const {
        return audio_only() || volume_open || adjusting || paused || seeking || held || GetTickCount64() - touched < 2500;
    }
    // Where the picture sits: its own shape, centred.
    RECT picture() const {
        RECT box{};
        GetClientRect(host, &box);
        DWORD across = 0, down = 0;
        if (audio_only() || FAILED(engine->GetNativeVideoSize(&across, &down)) || !across || !down) return box;
        const double shape = double(across) / down;
        const LONG width = std::min<LONG>(box.right, LONG(box.bottom * shape + 0.5));
        const LONG height = std::min<LONG>(box.bottom, LONG(box.right / shape + 0.5));
        const LONG x = (box.right - width) / 2, y = (box.bottom - height) / 2;
        return {x, y, x + width, y + height};
    }
    void transfer(Picture& out) {
        const RECT place = picture();
        const LONG width = place.right - place.left, height = place.bottom - place.top;
        if (audio_only() || !ready || width < 1 || height < 1) return;
        if (!imaging && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                IID_PPV_ARGS(&imaging)))) return;
        if (!frame || width != frameWidth || height != frameHeight) {
            frame.Reset();
            if (FAILED(imaging->CreateBitmap(width, height, GUID_WICPixelFormat32bppBGRA,
                                             WICBitmapCacheOnLoad, &frame))) return;
            frameWidth = width;
            frameHeight = height;
        }
        const RECT whole = {0, 0, width, height};
        const MFARGB black{0, 0, 0, 255};
        // On failure the previous picture stays.
        engine->TransferVideoFrame(frame.Get(), nullptr, &whole, &black);
        for (LONG y = 0; y < height && y + place.top < out.height; ++y) {
            const WICRect row = {0, int(y), int(std::min<LONG>(width, out.width - place.left)), 1};
            frame->CopyPixels(&row, width * 4, UINT(row.Width * 4),
                              reinterpret_cast<BYTE *>(out.pixels + (y + place.top) * out.width + place.left));
        }
    }
    void compose(Picture& out, HDC dc) {
        const bool tall = audio_only();
        for (int y = 0; y < out.height; ++y) {
            // Audio sits on a deep gradient the glass can bend; video on black.
            const double v = double(y) / out.height;
            for (int x = 0; x < out.width; ++x) {
                const double u = double(x) / out.width;
                out.pixels[y * out.width + x] = tall
                    ? 0xff000000u | (int(10 + 30 * u) << 16) | (int(58 + 40 * (1 - v)) << 8) | int(72 + 60 * u * v)
                    : 0xff000000u;
            }
        }
        transfer(out);
        const double scale = scaled(1000) / 1000.0;
        const bool stopped = paused || engine->IsEnded();
        const bool button = ready && !tall && stopped && !held;
        const double cx = out.width / 2.0, cy = out.height / 2.0, round = 34 * scale;
        if (button) {
            liquid_glass(out, cx - round, cy - round, cx + round, cy + round, scale);
            for (int y = int(cy - round); y < int(cy + round); ++y)
                for (int x = int(cx - round); x < int(cx + round); ++x) {
                    // Play triangle: (-0.24,-0.36) (-0.24,0.36) (0.40,0) in radii.
                    const double tx = (x + 0.5 - cx) / round, ty = std::fabs(y + 0.5 - cy) / round;
                    const double inside = std::min(tx + 0.24, -0.4903 * (tx - 0.40) - 0.8716 * ty) * round;
                    mix_pixel(out, x, y, 255, 255, 255, std::min(1.0, std::max(0.0, inside + 0.5)) * 0.96);
                }
        }
        if (closable) {
            const RECT box = close_button();
            liquid_glass(out, box.left, box.top, box.right, box.bottom, scale);
            const double mx = (box.left + box.right) / 2.0, my = (box.top + box.bottom) / 2.0, arm = 6.5 * scale;
            for (int y = box.top; y < box.bottom; ++y)
                for (int x = box.left; x < box.right; ++x) {
                    const double dx = std::fabs(x + 0.5 - mx), dy = std::fabs(y + 0.5 - my);
                    // Under the cross a shade, so that it is seen over a white picture too.
                    const double disc = (box.right - box.left) / 2.0 - std::hypot(dx, dy);
                    mix_pixel(out, x, y, 0, 0, 0, std::min(1.0, std::max(0.0, disc + 0.5)) * (closing ? 0.6 : 0.42));
                    const double past = std::max(0.0, (dx + dy) / 2 - arm);
                    const double ink = 0.95 * scale - std::hypot((dx - dy) * 0.70710678, past * 1.41421356);
                    mix_pixel(out, x, y, 255, 255, 255, std::min(1.0, std::max(0.0, ink + 0.5)));
                }
        }
        drawn = ready && bar_shown();
        if (!drawn) return;
        const RECT area = strip();
        liquid_glass(out, area.left, area.top, area.right, area.bottom, scale);

        const double total = duration(), now = std::min(total, std::max(0.0, engine->GetCurrentTime()));
        const double middle = (area.top + area.bottom) / 2.0;
        const RECT line = seek_bar();
        const double from = line.left, to = line.right;
        const double at = from + (total ? (to - from) * (now / total) : 0);
        const double thick = scaled(seeking ? 8 : 5) / 2.0;
        const double level = muted ? 0.0 : std::min(1.0, std::max(0.0, engine->GetVolume()));
        if (tall && volume_open) {
            const double mark = from + (to - from) * level;
            fill_round(out, from, middle - scaled(3), to, middle + scaled(3), 0.30);
            if (mark - from > 1) fill_round(out, from, middle - scaled(3), mark, middle + scaled(3), 0.96);
            fill_round(out, mark - scaled(7), middle - scaled(7), mark + scaled(7), middle + scaled(7), 1.0);
        } else {
            fill_round(out, from, middle - thick, to, middle + thick, 0.30);
            if (at - from > 1) fill_round(out, from, middle - thick, at, middle + thick, 0.96);
            if (seeking) fill_round(out, at - scaled(7), middle - scaled(7), at + scaled(7), middle + scaled(7), 1.0);
        }
        if (!tall && volume_open) {
            const RECT panel = volume_panel();
            liquid_glass(out, panel.left, panel.top, panel.right, panel.bottom, scale);
            const double centre = (panel.left + panel.right) / 2.0;
            const double low = panel.bottom - scaled(12), high = panel.top + scaled(12);
            const double mark = low - (low - high) * level;
            fill_round(out, centre - scaled(3), high, centre + scaled(3), low, 0.30);
            if (low - mark > 1) fill_round(out, centre - scaled(3), mark, centre + scaled(3), low, 0.96);
            fill_round(out, centre - scaled(7), mark - scaled(7), centre + scaled(7), mark + scaled(7), 1.0);
        }
        const double speed = held ? 2.0 : rate;
        fill_round(out, area.right - scaled(92), middle - scaled(11), area.right - scaled(52),
                   middle + scaled(11), held ? 0.34 : 0.14);

        GdiFlush();
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        HFONT symbols = CreateFontW(-scaled(17), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                    DEFAULT_PITCH, L"Segoe Fluent Icons");
        HFONT text = CreateFontW(-scaled(11), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                 DEFAULT_PITCH, L"Segoe UI Variable Text");
        const UINT centred = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
        auto put = [&](const wchar_t *value, int left, int right) {
            RECT cell = {area.left + left, area.top, area.left + right, area.bottom};
            DrawTextW(dc, value, -1, &cell, centred);
        };
        const int width = area.right - area.left;
        HGDIOBJ font = SelectObject(dc, symbols);
        put(L"\xED3C", scaled(10), scaled(44));
        put(stopped ? L"\xE768" : L"\xE769", scaled(44), scaled(78));
        put(L"\xED3D", scaled(78), scaled(112));
        put(muted || level <= 0.001 ? L"\xE74F" : level < 0.34 ? L"\xE993" : level < 0.67 ? L"\xE994" : L"\xE995",
            width - scaled(46), width - scaled(10));
        SelectObject(dc, text);
        wchar_t value[32];
        swprintf(value, 32, L"%d:%02d", int(now) / 60, int(now) % 60);
        put(value, scaled(112), scaled(158));
        const int rest = int(total - now + 0.5);
        swprintf(value, 32, L"-%d:%02d", rest / 60, rest % 60);
        put(value, width - scaled(146), width - scaled(96));
        put(speed == 1.0 ? L"1x" : speed == 1.5 ? L"1.5x" : L"2x", width - scaled(92), width - scaled(52));
        SelectObject(dc, font);
        DeleteObject(symbols);
        DeleteObject(text);
        GdiFlush();
    }
    void present() {
        dirty = true;
        if (wake) SetEvent(wake);
    }
    void jump(double seconds) {
        const double total = duration();
        if (!total) return;
        engine->SetCurrentTime(std::min(total, std::max(0.0, engine->GetCurrentTime() + seconds)));
        refresh();
    }
    double duration() const {
        const double value = engine->GetDuration();
        return std::isfinite(value) && value > 0 ? value : 0;
    }
    void seek_to(int x) {
        const RECT bar = seek_bar();
        const double total = duration();
        if (!total) return;
        const double at = std::min(1.0, std::max(0.0, double(x - bar.left) / (bar.right - bar.left)));
        engine->SetCurrentTime(at * total);
        present();
    }
    void toggle() {
        if (paused || engine->IsEnded()) {
            if (engine->IsEnded()) engine->SetCurrentTime(0);
            paused = FAILED(engine->Play());
        } else {
            engine->Pause();
            paused = true;
        }
        refresh();
    }
    // Applies what the view asked for, also to a clip that was just swapped in.
    void follow() {
        if (!wanted.set || !engine) return;
        if (wanted.paused) {
            engine->Pause();
            paused = true;
        } else if (ready || started) {
            if (engine->IsEnded()) engine->SetCurrentTime(0);
            paused = FAILED(engine->Play());
            started = true;
        } else paused = false;
        muted = wanted.muted;
        engine->SetMuted(muted);
        rate = wanted.rate / 100.0;
        set_rate(rate);
        refresh();
    }
    void set_rate(double value) {
        engine->SetDefaultPlaybackRate(value);
        engine->SetPlaybackRate(value);
    }
    void refresh() {
        present();
    }
    void release_press() {
        KillTimer(host, hold_timer);
        if (held) {
            held = false;
            set_rate(rate);
            if (resume) { engine->Pause(); paused = true; }
            refresh();
        }
        pressed = seeking = adjusting = false;
    }
    void paint(HDC target) {
        RECT box{};
        GetClientRect(host, &box);
        if (box.right < 1 || box.bottom < 1) return;
        if (surface.width != box.right || surface.height != box.bottom) present();
        if (surface.bits) BitBlt(target, 0, 0, box.right, box.bottom, surface.dc, 0, 0, SRCCOPY);
        else FillRect(target, &box, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }
    void start() {
        if (controls && !worker.joinable()) worker = std::thread([this] { run(); });
    }
    // One step of the worker; returns how long it may sleep, in milliseconds.
    int step(ULONGLONG& shown) {
        std::lock_guard<std::recursive_mutex> guard(lock);
        // One that cannot start can still be closed.
        if (!ready && !(closable && dirty)) return 15;
        if (!IsWindowVisible(host)) {
            if (started && !paused) { engine->Pause(); paused = true; }
            return 100;
        }
        if (engine->IsEnded() && !paused) { paused = true; dirty = true; }
        LONGLONG stamp = 0;
        const bool sound = audio_only();
        const bool fresh = engine->OnVideoStreamTick(&stamp) == S_OK;
        const ULONGLONG now = GetTickCount64();
        const bool due = sound && !paused && now - shown >= 33;
        if (!dirty.exchange(false) && !fresh && !due && drawn == bar_shown()) return paused ? 30 : 4;
        RECT box{};
        GetClientRect(host, &box);
        if (box.right < 1 || box.bottom < 1 || !surface.size(box.right, box.bottom)) return 30;
        Picture out{int(box.right), int(box.bottom), static_cast<DWORD *>(surface.bits)};
        compose(out, surface.dc);
        shown = now;
        if (HDC target = GetDC(host)) {
            BitBlt(target, 0, 0, box.right, box.bottom, surface.dc, 0, 0, SRCCOPY);
            GdiFlush();
            ReleaseDC(host, target);
        }
        return 4;
    }
    void run() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        // Ordinary waits round up to 15 ms, which makes a 60 Hz film stutter.
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
        ULONGLONG shown = 0;
        while (!quit) {
            const int pause = step(shown);
            LARGE_INTEGER due;
            due.QuadPart = -10000LL * pause;
            HANDLE both[2] = {wake, timer};
            if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
                WaitForMultipleObjects(2, both, FALSE, 200);
            else WaitForSingleObject(wake, pause);
        }
        if (timer) CloseHandle(timer);
        if (SUCCEEDED(com)) CoUninitialize();
    }
    // Returns true when the message belonged to the controls.
    bool input(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
        const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        result = 0;
        switch (msg) {
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)));
            result = TRUE;
            return true;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            if (on_close(x, y)) {
                closing = true;
                SetCapture(host);
                present();
                return true;
            }
            if (!ready) return true;
            const RECT area = strip(), bar_line = seek_bar();
            const POINT point{x, y};
            SetCapture(host);
            const bool shown = bar_shown();
            touched = GetTickCount64();
            const RECT icon = speaker();
            if (volume_open && volume_area(x, y) && !PtInRect(&icon, point)) {
                adjusting = true;
                set_volume(x, y);
                return true;
            }
            if (PtInRect(&area, point)) {
                // A hidden bar only comes back; it does not act on the same click.
                if (!shown) { refresh(); return true; }
                const int at = x - area.left, width = area.right - area.left;
                if (at < scaled(44)) { jump(-10); return true; }
                if (at < scaled(78)) { toggle(); return true; }
                if (at < scaled(112)) { jump(30); return true; }
                if (at > width - scaled(46)) {
                    muted = !muted;
                    engine->SetMuted(muted);
                    refresh();
                    return true;
                }
                if (at > width - scaled(94)) {
                    rate = rate == 1.0 ? 1.5 : rate == 1.5 ? 2.0 : 1.0;
                    set_rate(rate);
                    refresh();
                    return true;
                }
                if (x >= bar_line.left - scaled(8) && x <= bar_line.right + scaled(8)) {
                    seeking = true;
                    seek_to(x);
                    return true;
                }
            }
            pressed = true;
            SetTimer(host, hold_timer, 350, nullptr);
            return true;
        }
        case WM_MOUSEMOVE: {
            const bool shown = bar_shown();
            touched = GetTickCount64();
            TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, host, 0};
            TrackMouseEvent(&track);
            const bool over = ready && shown && !seeking && !held && volume_area(x, y);
            if (adjusting) set_volume(x, y);
            else if (seeking) seek_to(x);
            else if (over != volume_open) { volume_open = over; present(); }
            else if (!shown) present();
            return true;
        }
        case WM_MOUSELEAVE:
            if (!adjusting && volume_open) { volume_open = false; present(); }
            return true;
        case WM_LBUTTONUP: {
            if (closing) {
                closed = on_close(x, y);
                ReleaseCapture();
                return true;
            }
            const bool tap = pressed && !held;
            release_press();
            if (GetCapture() == host) ReleaseCapture();
            if (tap) toggle();
            return true;
        }
        case WM_CAPTURECHANGED:
            if (closing) { closing = false; present(); }
            release_press();
            return true;
        case WM_TIMER:
            if (wp == hold_timer) {
                KillTimer(host, hold_timer);
                if (pressed) {
                    held = true;
                    resume = paused;
                    set_rate(2.0);
                    if (paused) paused = FAILED(engine->Play());
                    refresh();
                }
                return true;
            }
            return false;
        }
        return false;
    }
    bool open(HWND w, const UINativeControl& ctrl, bool visible) {
        LocalMovie clip;
        if (!runtime || !from_path(ctrl.assetPath, clip) || !decode_first_frame(clip)) return false;
        if (FAILED(open_movie(clip, &input_bytes))) return false;
        host = w;
        controls = !!(ctrl.value & UI_NATIVE_VIDEO_CONTROLS);
        closable = controls && (ctrl.value & UI_NATIVE_VIDEO_CLOSE);
        if (controls) touched = GetTickCount64();
        notify.Attach(new(std::nothrow) Notifications(w));
        if (!notify) return false;
        if (!controls) {
            SetWindowLongPtrW(w, GWL_STYLE, GetWindowLongPtrW(w, GWL_STYLE) | WS_CLIPCHILDREN);
            screen = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"STATIC", L"", WS_CHILD | WS_DISABLED, 0, 0, 1, 1, w,
                                     nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!screen) return false;
        }
        ComPtr<IMFAttributes> attrs;
        ComPtr<IMFMediaEngineClassFactory> factory;
        ComPtr<IMFMediaEngine> base;
        // With controls the pictures are taken in memory, so the glass can bend them.
        if (FAILED(api().attrs(&attrs, 2)) ||
            FAILED(attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get())) ||
            FAILED(controls
                       ? attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM)
                       : attrs->SetUINT64(MF_MEDIA_ENGINE_PLAYBACK_HWND, reinterpret_cast<UINT_PTR>(screen))) ||
            FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateInstance(MF_MEDIA_ENGINE_DISABLE_LOCAL_PLUGINS, attrs.Get(), &base)) ||
            FAILED(base.As(&engine))) return false;
        // A player with controls is opened on request, so it starts right away.
        autoplay = visible && (controls || (ctrl.value & UI_NATIVE_VIDEO_AUTOPLAY));
        paused = !autoplay;
        muted = !!(ctrl.value & UI_NATIVE_VIDEO_MUTED);
        fit = ctrl.imageFit;
        radius = ctrl.minimum;
        if (FAILED(engine->SetVolume(ctrl.maximum / 1000.0)) ||
            FAILED(engine->SetMuted(!!(ctrl.value & UI_NATIVE_VIDEO_MUTED))) ||
            FAILED(engine->SetLoop(!!(ctrl.value & UI_NATIVE_VIDEO_REPEAT))) ||
            FAILED(engine->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC))) return false;
        // The extension is an origin hint, not an external URL.
        BSTR origin = SysAllocString(clip.extension);
        if (!origin) return false;
        const HRESULT hr = engine->SetSourceFromByteStream(input_bytes.Get(), origin);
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
        if (controls) {
            refresh();
            return;
        }
        const LONG width_box = box.right, height_box = box.bottom;
        DWORD nativeWidth = 0, nativeHeight = 0;
        if (FAILED(engine->GetVideoAspectRatio(&nativeWidth, &nativeHeight)) || !nativeWidth || !nativeHeight)
            return;
        MFVideoNormalizedRect source = {0, 0, 1, 1};
        const double src = double(nativeWidth) / nativeHeight, dst = double(width_box) / height_box;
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
                const LONG inner = std::max<LONG>(1, static_cast<LONG>(width_box / src + 0.5));
                box.top = (height_box - inner) / 2;
                box.bottom = box.top + inner;
            } else {
                const LONG inner = std::max<LONG>(1, static_cast<LONG>(height_box * src + 0.5));
                box.left = (width_box - inner) / 2;
                box.right = box.left + inner;
            }
        }
        const MFARGB black{0,0,0,255};
        const RECT whole{0, 0, box.right - box.left, box.bottom - box.top};
        SetWindowPos(screen, nullptr, box.left, box.top, whole.right, whole.bottom,
                     SWP_NOZORDER | SWP_NOACTIVATE | (ready ? SWP_SHOWWINDOW : 0));
        engine->UpdateVideoStream(&source, &whole, &black);
    }
    void play_if_ready(HWND w) {
        if (autoplay && !started && !(wanted.set && wanted.paused) && IsWindowVisible(w) && !IsIconic(GetAncestor(w, GA_ROOT))) {
            started = SUCCEEDED(engine->Play());
            if (!started && failure) failure(data);
        }
    }
};

LRESULT CALLBACK video_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR token, DWORD_PTR raw) {
    auto& player = *reinterpret_cast<Player *>(raw);
    if (player.controls && player.engine) {
        LRESULT result = 0;
        {
            std::lock_guard<std::recursive_mutex> guard(player.lock);
            if (player.input(msg, wp, lp, result)) return result;
        }
        if (msg == WM_NCHITTEST) return HTCLIENT;
        if (msg == WM_PAINT) {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(w, &paint);
            {
                std::lock_guard<std::recursive_mutex> guard(player.lock);
                player.paint(dc);
            }
            EndPaint(w, &paint);
            player.play_if_ready(w);
            return 0;
        }
    }
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        // A clip without autoplay is a player with controls and takes the pointer; others stay click-through.
        return player.autoplay ? HTTRANSPARENT : HTCLIENT;
    case WM_LBUTTONUP:
        if (player.ready && player.engine) {
            RECT box{};
            GetClientRect(w, &box);
            const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            // The bottom-right corner toggles sound; anywhere else toggles play.
            if (x > box.right - 44 && y > box.bottom - 44) {
                player.muted = !player.muted;
                player.engine->SetMuted(player.muted);
            } else if (player.paused) {
                player.paused = FAILED(player.engine->Play());
            } else {
                player.engine->Pause();
                player.paused = true;
            }
            InvalidateRect(w, nullptr, FALSE);
        }
        return 0;
    case WM_SIZE:
    case WM_DPICHANGED_AFTERPARENT:
        player.resize(w);
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(w, &paint);
        FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        if (player.ready) player.engine->UpdateVideoStream(nullptr, nullptr, nullptr);
        if (player.ready && !player.autoplay && !player.wanted.set) {
            RECT box{};
            HDC own = dc;
            HDC dc = GetDC(player.screen); // over the picture
            GetClientRect(player.screen, &box);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(255, 255, 255));
            RECT sound = {box.right - 40, box.bottom - 32, box.right - 8, box.bottom - 8};
            DrawTextW(dc, player.muted ? L"\xD83D\xDD07" : L"\xD83D\xDD0A", -1, &sound, DT_RIGHT | DT_SINGLELINE);
            if (player.paused) {
                RECT play = {box.right / 2 - 30, box.bottom / 2 - 20, box.right / 2 + 30, box.bottom / 2 + 20};
                DrawTextW(dc, L"\x25B6", -1, &play, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            ReleaseDC(player.screen, dc);
            (void)own;
        }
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
        player.screen = nullptr; // went with its parent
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
        player->host = w;
        player->resize(w);
        player->start();
        player.release();
        return 1;
    } catch (...) {
        return 0;
    }
}

// Swaps the clip of an attached player. On failure the window keeps its old clip.
extern "C" int mocida_win_video_reload(HWND w, const UINativeControl *c, int visible) {
    DWORD_PTR context = 0;
    if (!c || !GetWindowSubclass(w, video_proc, subclass, &context)) return 0;
    try {
        auto fresh = std::make_unique<Player>();
        auto& old = *reinterpret_cast<Player *>(context);
        fresh->failure = old.failure;
        fresh->data = old.data;
        fresh->wanted = old.wanted;
        if (!fresh->open(w, *c, visible)) return 0;
        fresh->follow();
        SetWindowSubclass(w, video_proc, subclass, reinterpret_cast<DWORD_PTR>(fresh.get()));
        delete &old;
        fresh->resize(w);
        fresh->start();
        fresh.release();
        InvalidateRect(w, nullptr, FALSE);
        return 1;
    } catch (...) {
        return 0;
    }
}

/* Gives the pictures of a clip, at most `side` pixels long, with the milliseconds they start at.
 * `each` gives 0 to stop. Runs on the caller's thread; gives how many it showed. */
extern "C" int UIWin32_ReadFilm(const wchar_t *path, uint32_t side,
                                int (*each)(void *, const uint32_t *, uint32_t, uint32_t, uint32_t), void *user) {
    if (!path || !each || !side) return 0;
    try {
        MediaRuntime runtime;
        Film film;
        if (!runtime || !film.open(path, side)) return 0;
        int shown = 0;
        for (int empty = 0; empty < 64;) {
            ComPtr<IMFSample> sample;
            DWORD flags = 0;
            LONGLONG at = 0;
            if (FAILED(film.reader->ReadSample(stream, 0, nullptr, &flags, &at, &sample)) ||
                (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) break;
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !film.shape(side)) break;
            if (!sample) {
                ++empty;
                continue;
            }
            empty = 0;
            if (!film.draw(sample.Get())) break;
            ++shown;
            if (!each(user, film.out.data(), film.across, film.down, uint32_t(std::max<LONGLONG>(0, at) / 10000))) break;
        }
        return shown;
    } catch (...) {
        return 0;
    }
}

extern "C" int mocida_win_video_control(HWND w, int paused, int muted, int rate, int seek) {
    DWORD_PTR context = 0;
    if (!GetWindowSubclass(w, video_proc, subclass, &context)) return 0;
    auto& player = *reinterpret_cast<Player *>(context);
    std::lock_guard<std::recursive_mutex> guard(player.lock);
    auto& wanted = player.wanted;
    if (!wanted.set || wanted.paused != !!paused || wanted.muted != !!muted || wanted.rate != rate) {
        wanted.set = true;
        wanted.paused = !!paused;
        wanted.muted = !!muted;
        wanted.rate = std::min(400, std::max(25, rate));
        player.follow();
    }
    const double total = player.duration();
    if (seek >= 0 && total > 0) {
        player.engine->SetCurrentTime(total * std::min(1000, seek) / 1000.0);
        player.refresh();
    }
    return 1;
}

extern "C" int mocida_win_video_state(HWND w, double state[4]) {
    DWORD_PTR context = 0;
    if (!state || !GetWindowSubclass(w, video_proc, subclass, &context)) return 0;
    auto& player = *reinterpret_cast<Player *>(context);
    std::lock_guard<std::recursive_mutex> guard(player.lock);
    const double now = player.engine->GetCurrentTime();
    state[0] = player.ready ? 1 : 0;
    state[1] = std::isfinite(now) ? now : 0;
    state[2] = player.duration();
    // 2 once after its close button was pressed.
    state[3] = std::exchange(player.closed, false) ? 2 : player.engine->IsEnded() ? 1 : 0;
    return 1;
}

extern "C" int mocida_win_video_observe(HWND w, int *ready, double *time) {
    DWORD_PTR context = 0;
    if (!ready || !time || !GetWindowSubclass(w, video_proc, subclass, &context)) return 0;
    auto& player = *reinterpret_cast<Player *>(context);
    *ready = player.ready ? 2 : (player.engine->GetReadyState() > MF_MEDIA_ENGINE_READY_HAVE_NOTHING ? 1 : 0);
    *time = player.engine->GetCurrentTime();
    return std::isfinite(*time);
}
