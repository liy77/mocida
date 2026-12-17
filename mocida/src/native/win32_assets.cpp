/* Win32 form assets. WIC converts to premultiplied pixels exactly once per
 * unique path. Font metadata comes from DirectWrite, not hand-parsed tables. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <dwrite_3.h>
#include <wrl/client.h>
#include <new>
#include <cstring>
#include <algorithm>
#include <cmath>

#include "platform.h"
#include "win32_assets.h"
#include "icon_style.h"

using Microsoft::WRL::ComPtr;

namespace {
struct File {
    wchar_t *name = nullptr;
    HANDLE handle = INVALID_HANDLE_VALUE;
    DWORD bytes = 0;

    File(const char *path, DWORD limit) {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, nullptr, 0);
        if (n < 2 || n > 32768) return;
        name = new (std::nothrow) wchar_t[n];
        if (!name || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, name, n)) return;
        handle = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER length;
        if (GetFileType(handle) == FILE_TYPE_DISK && GetFileSizeEx(handle, &length) &&
            length.QuadPart > 0 && length.QuadPart <= limit)
            bytes = static_cast<DWORD>(length.QuadPart);
    }
    ~File() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        delete[] name;
    }
    File(const File &) = delete;
    File &operator=(const File &) = delete;
};

struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool available() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
    ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
};

struct Cache {
    HBITMAP bitmap = nullptr;
    UINT width = 0, height = 0;
    WICRect crop = {};
    int radius = 0;
    uint32_t tint = 0;
    bool nearest = false;
    void clear() {
        if (bitmap) DeleteObject(bitmap);
        bitmap = nullptr;
        width = height = 0;
    }
    ~Cache() { clear(); }
};

struct Image {
    const char *path = nullptr;
    UINT width = 0, height = 0;
    ComPtr<IWICBitmap> pixels;
    Cache original;
};

struct Font {
    wchar_t family[LF_FACESIZE] = {};
    HANDLE registration = nullptr;
    ~Font() { if (registration) RemoveFontMemResourceEx(registration); }
};

struct Item {
    wchar_t family[LF_FACESIZE] = {};
    Image *image = nullptr;
    Cache thumbnail;
};

bool createWic(ComPtr<IWICImagingFactory> &factory) {
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(factory.GetAddressOf())));
}

bool openImage(IWICImagingFactory *factory, const char *path, Image &target,
               uint32_t *remaining) {
    File file(path, MOCIDA_IMAGE_MAX_BYTES);
    if (!file.bytes) return false;
    BYTE signature[8] = {};
    DWORD got = 0;
    if (!ReadFile(file.handle, signature, sizeof(signature), &got, nullptr) ||
        got != sizeof(signature)) return false;
    const CLSID *format = nullptr;
    if (std::memcmp(signature, "\x89PNG\r\n\x1a\n", 8) == 0) format = &CLSID_WICPngDecoder;
    else if (signature[0] == 0xff && signature[1] == 0xd8 && signature[2] == 0xff)
        format = &CLSID_WICJpegDecoder;
    if (!format) return false;
    /* Decoders can report success on partially written streams. A file
     * watcher must not replace the last good form with a half-written PNG. */
    static constexpr BYTE pngEnd[] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
    static constexpr BYTE jpgEnd[] = {0xff, 0xd9};
    const bool png = format == &CLSID_WICPngDecoder;
    const DWORD bytes = png ? sizeof(pngEnd) : sizeof(jpgEnd);
    LARGE_INTEGER tail;
    tail.QuadPart = -static_cast<LONGLONG>(bytes);
    BYTE ending[sizeof(pngEnd)];
    if (file.bytes < bytes + sizeof(signature) ||
        !SetFilePointerEx(file.handle, tail, nullptr, FILE_END) ||
        !ReadFile(file.handle, ending, bytes, &got, nullptr) || got != bytes ||
        std::memcmp(ending, png ? pngEnd : jpgEnd, bytes) != 0) return false;
    /* The read lock prevents replacement while WIC opens this local file.
     * Select system codecs directly, not arbitrary installed extensions. */
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT count = 0;
    if (FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(file.name, GENERIC_READ)) ||
        FAILED(CoCreateInstance(*format, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrameCount(&count)) || count != 1 ||
        FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&target.width, &target.height))) return false;
    if (!target.width || !target.height || target.width > MOCIDA_IMAGE_MAX_SIDE ||
        target.height > MOCIDA_IMAGE_MAX_SIDE ||
        target.width * target.height > MOCIDA_IMAGE_MAX_PIXELS) return false;
    if (!remaining) return true; /* intrinsic size, no pixel allocation */
    const UINT area = target.width * target.height;
    if (area > *remaining) return false;
    *remaining -= area;
    ComPtr<IWICFormatConverter> converter;
    return SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
           SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                       WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)) &&
           SUCCEEDED(factory->CreateBitmapFromSource(converter.Get(), WICBitmapCacheOnLoad,
                                                     &target.pixels));
}

bool registerFont(IDWriteFactory3 *factory, const char *path, Font &target) {
    File file(path, MOCIDA_FONT_MAX_BYTES);
    if (!file.bytes) return false;
    ComPtr<IDWriteFontFile> source;
    ComPtr<IDWriteFontFaceReference> reference;
    ComPtr<IDWriteFontFace3> face;
    ComPtr<IDWriteLocalizedStrings> names;
    DWRITE_FONT_FILE_TYPE type;
    DWRITE_FONT_FACE_TYPE faceType;
    BOOL valid = FALSE, found = FALSE;
    UINT32 count = 0, english = 0;
    if (FAILED(factory->CreateFontFileReference(file.name, nullptr, &source)) ||
        FAILED(source->Analyze(&valid, &type, &faceType, &count)) || !valid || count != 1 ||
        (type != DWRITE_FONT_FILE_TYPE_TRUETYPE && type != DWRITE_FONT_FILE_TYPE_CFF) ||
        FAILED(factory->CreateFontFaceReference(source.Get(), 0, DWRITE_FONT_SIMULATIONS_NONE,
                                                &reference)) ||
        FAILED(reference->CreateFontFace(&face))) return false;
    if (FAILED(face->GetInformationalStrings(DWRITE_INFORMATIONAL_STRING_WIN32_FAMILY_NAMES,
                                              &names, &found))) return false;
    if (!found && FAILED(face->GetFamilyNames(&names))) return false;
    if (!names || !names->GetCount()) return false;
    names->FindLocaleName(L"en-us", &english, &found);
    if (FAILED(names->GetString(found ? english : 0, target.family, LF_FACESIZE))) return false;

    /* Private to this process, not installed in the user's font catalog. */
    BYTE *bytes = new (std::nothrow) BYTE[file.bytes];
    if (!bytes) return false;
    DWORD read = 0, added = 0;
    if (ReadFile(file.handle, bytes, file.bytes, &read, nullptr) && read == file.bytes)
        target.registration = AddFontMemResourceEx(bytes, read, nullptr, &added);
    delete[] bytes;
    return target.registration && added != 0;
}

bool sameRect(const WICRect &a, const WICRect &b) {
    return a.X == b.X && a.Y == b.Y && a.Width == b.Width && a.Height == b.Height;
}

bool cacheImage(IWICImagingFactory *factory, Image &image, Cache &target,
                WICRect crop, UINT width, UINT height, uint32_t tint = 0,
                bool nearest = false, int radius = 0) {
    if (target.bitmap && width == target.width && height == target.height &&
        sameRect(crop, target.crop) && target.tint == tint && target.nearest == nearest &&
        target.radius == radius) return true;
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICBitmapScaler> scale;
    IWICBitmapSource *source = image.pixels.Get();
    if (crop.Width != static_cast<INT>(image.width) || crop.Height != static_cast<INT>(image.height)) {
        if (FAILED(factory->CreateBitmapClipper(&clip)) ||
            FAILED(clip->Initialize(source, &crop))) return false;
        source = clip.Get();
    }
    if (width != static_cast<UINT>(crop.Width) || height != static_cast<UINT>(crop.Height)) {
        if (FAILED(factory->CreateBitmapScaler(&scale)) ||
            FAILED(scale->Initialize(source, width, height, nearest ? WICBitmapInterpolationModeNearestNeighbor
                                                     : WICBitmapInterpolationModeFant))) return false;
        source = scale.Get();
    }
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *data = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!bitmap) return false;
    if (FAILED(source->CopyPixels(nullptr, width * 4, width * height * 4, static_cast<BYTE *>(data)))) {
        DeleteObject(bitmap);
        return false;
    }
    if ((tint && tint != 0xffffffffu) || radius) {
        const float r = std::min<float>(radius, std::min(width, height) * 0.5f);
        for (UINT y = 0; y < height; ++y) {
            auto *row = static_cast<uint32_t *>(data) + size_t(y) * width;
            const float dy = std::max(0.0f, std::max(r - (y + 0.5f), (y + 0.5f) - (height - r)));
            for (UINT x = 0; x < width; ++x) {
                uint32_t src = tint ? mocida_icon_pixel(row[x], tint, 0) : row[x];
                if (r > 0) {
                    const float dx = std::max(0.0f, std::max(r - (x + 0.5f), (x + 0.5f) - (width - r)));
                    if (dx > 0 && dy > 0) {
                        const float cover = std::clamp(r + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
                        const unsigned opacity = static_cast<unsigned>(cover * 255 + 0.5f);
                        src = mocida_icon_pixel(src, 0x00ffffffu | (opacity << 24), 0);
                    }
                }
                row[x] = src;
            }
        }
    }
    target.clear();
    target.bitmap = bitmap;
    target.width = width;
    target.height = height;
    target.crop = crop;
    target.radius = radius;
    target.tint = tint;
    target.nearest = nearest;
    return true;
}
} // namespace

struct NativeAssets {
    ComScope co;
    ComPtr<IWICImagingFactory> wic;
    Font fonts[MOCIDA_FONT_COUNT_MAX];
    Image *images = nullptr;
    Item *items = nullptr;
    const UINativeView *view = nullptr;
    UINT thumbnailBudget = 4u * 1024u * 1024u; /* pixels, per form */
    ~NativeAssets() {
        delete[] items;
        delete[] images;
    }

    bool load(const UINativeView *v) {
        view = v;
        if (v->fontCount) {
            ComPtr<IDWriteFactory3> factory;
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory3),
                        reinterpret_cast<IUnknown **>(factory.GetAddressOf())))) return false;
            for (int i = 0; i < v->fontCount; ++i) {
                if (!registerFont(factory.Get(), v->fonts[i].path, fonts[i])) return false;
                /* GDI selects by family, not a file handle. Reject ambiguous
                 * aliases rather than displaying the wrong private face. */
                for (int j = 0; j < i; ++j) {
                    if (CompareStringOrdinal(fonts[j].family, -1, fonts[i].family, -1, TRUE) == CSTR_EQUAL &&
                        std::strcmp(v->fonts[i].path, v->fonts[j].path) != 0) return false;
                }
            }
        }
        items = new (std::nothrow) Item[v->count];
        if (!items) return false;
        int used = 0;
        uint32_t remaining = MOCIDA_IMAGE_TOTAL_PIXELS;
        for (int n = 0; n < v->count; ++n) {
            const UINativeControl &c = v->controls[n];
            Item &item = items[n];
            if (c.fontFamily) {
                for (int i = 0; i < v->fontCount; ++i) {
                    if (std::strcmp(v->fonts[i].family, c.fontFamily) != 0) continue;
                    std::memcpy(item.family, fonts[i].family, sizeof(item.family));
                    break;
                }
                if (!item.family[0]) {
                    const char *family = c.fontFamily;
                    if (!std::strcmp(family, "system") || !std::strcmp(family, "system-ui") ||
                        !std::strcmp(family, "sans") || !std::strcmp(family, "sans-serif"))
                        family = "Segoe UI";
                    else if (!std::strcmp(family, "serif")) family = "Times New Roman";
                    else if (!std::strcmp(family, "monospace")) family = "Consolas";
                    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, family, -1, item.family,
                                              LF_FACESIZE)) return false;
                }
            }
            if (c.kind != UI_NATIVE_IMAGE && c.kind != UI_NATIVE_ICON) continue;
            if (!images) {
                if (!co.available() || !createWic(wic)) return false;
                images = new (std::nothrow) Image[v->count];
                if (!images) return false;
            }
            for (int i = 0; i < used; ++i) {
                if (!std::strcmp(images[i].path, c.assetPath)) {
                    item.image = &images[i];
                    break;
                }
            }
            if (item.image) {
                if (c.kind == UI_NATIVE_ICON && (item.image->width > 512 || item.image->height > 512)) return false;
                continue;
            }
            Image &image = images[used++];
            if (!openImage(wic.Get(), c.assetPath, image, &remaining)) return false;
            if (c.kind == UI_NATIVE_ICON && (image.width > 512 || image.height > 512)) return false;
            image.path = c.assetPath;
            item.image = &image;
        }
        return true;
    }
};

int mocida_native_image_size(const char *path, int32_t *width, int32_t *height) {
    ComScope co;
    ComPtr<IWICImagingFactory> factory;
    if (!co.available() || !createWic(factory)) return 0;
    Image image;
    if (!openImage(factory.Get(), path, image, nullptr)) return 0;
    *width = static_cast<int32_t>(image.width);
    *height = static_cast<int32_t>(image.height);
    return 1;
}

NativeAssets *mocida_win_load_assets(const UINativeView *view) {
    NativeAssets *assets = new (std::nothrow) NativeAssets();
    if (assets && assets->load(view)) return assets;
    delete assets;
    return nullptr;
}

void mocida_win_drop_assets(NativeAssets *assets) { delete assets; }

const wchar_t *mocida_win_family(NativeAssets *assets, int index) {
    return assets->items[index].family[0] ? assets->items[index].family : L"Segoe UI";
}

int mocida_win_draw_image(NativeAssets *assets, int index, HDC dc, const RECT *area, UINT dpi) {
    Image &image = *assets->items[index].image;
    const UINativeControl &control = assets->view->controls[index];
    const int mode = control.imageFit;
    const int w = static_cast<int>(image.width), h = static_cast<int>(image.height);
    const int boxW = area->right - area->left, boxH = area->bottom - area->top;
    if (boxW <= 0 || boxH <= 0) return 1;
    WICRect crop = {0, 0, w, h};
    int outW = boxW, outH = boxH;
    const bool wider = static_cast<int64_t>(w) * boxH > static_cast<int64_t>(boxW) * h;
    const auto rounded = [](int a, int b, int c) { int n = MulDiv(a, b, c); return n > 0 ? n : 1; };
    if (mode == UI_NATIVE_FIT_INTRINSIC || mode == UI_NATIVE_FIT_CENTER) {
        outW = rounded(w, static_cast<int>(dpi), 96);
        outH = rounded(h, static_cast<int>(dpi), 96);
    } else if (mode == UI_NATIVE_FIT_CONTAIN) {
        if (wider) outH = rounded(h, boxW, w);
        else outW = rounded(w, boxH, h);
    } else if (mode == UI_NATIVE_FIT_COVER) {
        if (wider) crop.Width = rounded(h, boxW, boxH);
        else crop.Height = rounded(w, boxH, boxW);
        crop.X = (w - crop.Width) / 2;
        crop.Y = (h - crop.Height) / 2;
    }
    /* One decoded image may back many controls with different crops. Cache
     * downsampled variants per control within a shared 16 MiB budget; all
     * other sizes blit a crop from one source-resolution DIB per image. */
    Cache &thumb = assets->items[index].thumbnail;
    const UINT tw = static_cast<UINT>(outW < crop.Width ? outW : crop.Width);
    const UINT th = static_cast<UINT>(outH < crop.Height ? outH : crop.Height);
    const UINT available = assets->thumbnailBudget + thumb.width * thumb.height;
    Cache *tile = nullptr;
    if (control.kind == UI_NATIVE_ICON) {
        const uint64_t area = uint64_t(outW) * outH;
        if (area > available || !cacheImage(assets->wic.Get(), image, thumb, crop, outW, outH, control.textColor,
                control.maximum != 0, MulDiv(control.minimum, static_cast<int>(dpi), 96))) return 0;
        assets->thumbnailBudget = available - static_cast<UINT>(area);
        tile = &thumb;
        crop = {0, 0, outW, outH};
    } else if ((outW < crop.Width || outH < crop.Height) && tw * th <= available) {
        if (!cacheImage(assets->wic.Get(), image, thumb, crop, tw, th)) return 0;
        assets->thumbnailBudget = available - tw * th;
        tile = &thumb;
        crop = {0, 0, static_cast<INT>(tw), static_cast<INT>(th)};
    } else {
        thumb.clear();
        assets->thumbnailBudget = available;
        tile = &image.original;
        if (!cacheImage(assets->wic.Get(), image, *tile, {0, 0, w, h},
                        image.width, image.height)) return 0;
    }
    HDC source = CreateCompatibleDC(dc);
    if (!source) return 0;
    HGDIOBJ old = SelectObject(source, tile->bitmap);
    const BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    const int x = area->left + (mode == UI_NATIVE_FIT_INTRINSIC ? 0 : (boxW - outW) / 2);
    const int y = area->top + (mode == UI_NATIVE_FIT_INTRINSIC ? 0 : (boxH - outH) / 2);
    const int saved = SaveDC(dc);
    if (saved) IntersectClipRect(dc, area->left, area->top, area->right, area->bottom);
    const BOOL result = old && saved && AlphaBlend(dc, x, y, outW, outH, source, crop.X, crop.Y,
                                                  crop.Width, crop.Height, blend);
    if (saved) RestoreDC(dc, saved);
    if (old) SelectObject(source, old);
    DeleteDC(source);
    return result;
}
