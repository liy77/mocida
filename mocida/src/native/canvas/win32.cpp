#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <uikit/native_canvas_win32.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_6.h>
#include <dwrite_3.h>
#include <appmodel.h>
#include <string>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string_view>
#include <unordered_map>
#include <vector>
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

/* A colour emoji font chosen by the app. "package://<family name>/<path>" names a file of an
 * installed Store package, so an app can follow the emoji of another one without a copy. */
static std::wstring emojiPath;
static bool emojiChanged = false;
/* Counts the changes of the app's fonts: what was laid out before one is stale. */
static unsigned fontsRevision = 0;

static std::wstring package_file(const std::wstring &uri) {
    const std::wstring rest = uri.substr(10);
    const size_t cut = rest.find(L'/');
    if (cut == std::wstring::npos) return L"";
    const std::wstring family = rest.substr(0, cut);
    UINT32 count = 0, chars = 0;
    if (GetPackagesByPackageFamily(family.c_str(), &count, nullptr, &chars, nullptr) != ERROR_INSUFFICIENT_BUFFER ||
        !count) return L"";
    std::vector<PWSTR> names(count);
    std::vector<wchar_t> text(chars);
    if (GetPackagesByPackageFamily(family.c_str(), &count, names.data(), &chars, text.data()) != ERROR_SUCCESS)
        return L"";
    wchar_t root[MAX_PATH * 2];
    UINT32 length = _countof(root);
    if (GetPackagePathByFullName(names[0], &length, root) != ERROR_SUCCESS) return L"";
    std::wstring out = std::wstring(root) + rest.substr(cut);
    for (wchar_t &c : out) if (c == L'/') c = L'\\';
    return out;
}

/* The face the app chose for its text, loaded from a file. Empty: the system one. */
static std::wstring textFamily;
static ComPtr<IDWriteFontCollection> textFonts;

static bool load_family(IDWriteFactory *write, const wchar_t *path, ComPtr<IDWriteFontCollection> &out,
                        std::wstring &out_name) {
    ComPtr<IDWriteFactory5> five;
    ComPtr<IDWriteFontSetBuilder1> set;
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontSet> fonts;
    ComPtr<IDWriteFontCollection1> collection;
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteLocalizedStrings> names;
    wchar_t name[128];
    if (!write || FAILED(write->QueryInterface(five.GetAddressOf())) ||
        FAILED(five->CreateFontFileReference(path, nullptr, file.GetAddressOf())) ||
        FAILED(five->CreateFontSetBuilder(set.GetAddressOf())) || FAILED(set->AddFontFile(file.Get())) ||
        FAILED(set->CreateFontSet(fonts.GetAddressOf())) ||
        FAILED(five->CreateFontCollectionFromFontSet(fonts.Get(), collection.GetAddressOf())) ||
        collection->GetFontFamilyCount() == 0 ||
        FAILED(static_cast<IDWriteFontCollection *>(collection.Get())->GetFontFamily(0, family.GetAddressOf())) ||
        FAILED(family->GetFamilyNames(names.GetAddressOf())) ||
        FAILED(names->GetString(0, name, _countof(name)))) return false;
    out = collection;
    out_name = name;
    return true;
}

/* The system fallback with that font in front of it for emoji. Null keeps the system one. */
static IDWriteFontFallback *emoji_fallback(IDWriteFactory *write) {
    static ComPtr<IDWriteFontFallback> ready;
    if (!emojiChanged) return ready.Get();
    emojiChanged = false;
    ready.Reset();
    if (emojiPath.empty() || !write) return nullptr;
    ComPtr<IDWriteFactory5> five;
    ComPtr<IDWriteFontCollection> collection;
    ComPtr<IDWriteFontFallbackBuilder> builder;
    ComPtr<IDWriteFontFallback> system;
    std::wstring name;
    if (FAILED(write->QueryInterface(five.GetAddressOf())) ||
        !load_family(write, emojiPath.c_str(), collection, name) ||
        FAILED(five->CreateFontFallbackBuilder(builder.GetAddressOf())) ||
        FAILED(five->GetSystemFontFallback(system.GetAddressOf()))) return nullptr;
    static const DWRITE_UNICODE_RANGE ranges[] = {
        {0x200D, 0x200D}, {0x20E3, 0x20E3}, {0x203C, 0x203C}, {0x2049, 0x2049}, {0x2139, 0x2139},
        {0x2194, 0x21AA}, {0x231A, 0x23FF}, {0x25AA, 0x25FE}, {0x2600, 0x27BF}, {0x2934, 0x2935},
        {0x2B05, 0x2B55}, {0x3030, 0x3030}, {0x303D, 0x303D}, {0x3297, 0x3299}, {0xFE0F, 0xFE0F},
        {0x1F000, 0x1FAFF}, {0xE0020, 0xE007F}};
    const wchar_t *family_names[] = {name.c_str()};
    if (FAILED(builder->AddMapping(ranges, _countof(ranges), family_names, 1, collection.Get())) ||
        FAILED(builder->AddMappings(system.Get())) ||
        FAILED(builder->CreateFontFallback(ready.GetAddressOf()))) ready.Reset();
    return ready.Get();
}

static void with_emoji(IDWriteFactory *write, IDWriteTextFormat *format) {
    IDWriteFontFallback *fallback = emoji_fallback(write);
    ComPtr<IDWriteTextFormat1> one;
    if (fallback && SUCCEEDED(format->QueryInterface(one.GetAddressOf()))) one->SetFontFallback(fallback);
}

/* Returns 0 when the file is not there; the system emoji stay then. */
extern "C" int UIWin32_SetEmojiFont(const char *path) {
    wchar_t wide[1024];
    if (!path || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, _countof(wide))) return 0;
    std::wstring next = wide;
    if (next.rfind(L"package://", 0) == 0) next = package_file(next);
    if (next.empty() || GetFileAttributesW(next.c_str()) == INVALID_FILE_ATTRIBUTES) return 0;
    if (next != emojiPath) {
        emojiPath = next;
        emojiChanged = true;
        ++fontsRevision;
    }
    return 1;
}

/* The text face of the whole view, also for the native editors (GDI). */
extern "C" int UIWin32_SetTextFont(const char *path) {
    wchar_t wide[1024];
    ComPtr<IDWriteFactory> write;
    if (!path || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, _countof(wide)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown **>(write.GetAddressOf()))) ||
        !load_family(write.Get(), wide, textFonts, textFamily)) return 0;
    AddFontResourceExW(wide, FR_PRIVATE, nullptr);
    ++fontsRevision;
    return 1;
}
extern "C" const wchar_t *UIWin32_TextFamily(void) { return textFamily.empty() ? nullptr : textFamily.c_str(); }

/* Creates a format in the app's face where the system one was asked for. */
static HRESULT text_format(IDWriteFactory *write, const wchar_t *family, float size, IDWriteTextFormat **out) {
    const bool heavy = wcscmp(family, L"Segoe UI Semibold") == 0;
    const bool own = !textFamily.empty() && (heavy || wcscmp(family, L"Segoe UI Variable Text") == 0 ||
                                             wcscmp(family, L"Segoe UI") == 0);
    return write->CreateTextFormat(own ? textFamily.c_str() : family, own ? textFonts.Get() : nullptr,
                                   own && heavy ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                   DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", out);
}

/* A line of text laid out once, for as long as frames keep drawing it. */
struct TextLine {
    ComPtr<IDWriteTextLayout> layout;
    float dx = 0, dy = 0;
    unsigned used = 0;
};
struct TextLines {
    std::unordered_map<std::string, TextLine> kept;
    std::string key;
    unsigned fonts = 0, frame = 0;
};

struct CanvasFrame {
    ID2D1Factory *factory;
    IDWriteFactory *write;
    ID2D1RenderTarget *target;
    ID2D1SolidColorBrush *brush;
    /* Small one-entry caches, bounded even for dynamic content. */
    ComPtr<ID2D1PathGeometry> *path;
    std::vector<UICanvasPoint> *points;
    ComPtr<IDWriteTextFormat> *format;
    std::vector<wchar_t> *text;
    wchar_t *font;
    float *fontSize;
    TextLines *lines;
    /* Where the picture of the whole frame goes, when the target keeps one. */
    ComPtr<ID2D1Bitmap> *ground;
    uint64_t *groundGeneration;
    bool translucent; /* the target keeps alpha */
};

struct UIWin32Canvas {
    ComPtr<ID2D1Factory1> factory;
    ComPtr<IDWriteFactory> write;
    ComPtr<ID2D1HwndRenderTarget> windowTarget;
    ComPtr<ID2D1DCRenderTarget> dcTarget;
    ComPtr<ID2D1SolidColorBrush> windowBrush, dcBrush;
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<IDWriteTextFormat> format;
    std::vector<UICanvasPoint> points;
    std::vector<wchar_t> text;
    wchar_t font[128] = {};
    float fontSize = 0;
    HWND window = nullptr;
    bool inFrame = false;
    /* The window has a system backdrop that the composed chain lets through. */
    bool translucent = false;
    ComPtr<IDCompositionDevice> compositor;
    ComPtr<IDCompositionTarget> composition;
    ComPtr<IDCompositionVisual> visual;
    bool soft = false; /* draws on the CPU: small pictures that are read back at once */
    TextLines lines;
    /* The swap chain of UIWin32Canvas_Present and what draws in it. */
    HWND flipWindow = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> gpu;
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<ID2D1DeviceContext> flipTarget;
    ComPtr<ID2D1Bitmap1> flipBitmap;
    ComPtr<ID3D11Texture2D> flipBuffer;
    float flipDpi = 0;
    ComPtr<ID2D1SolidColorBrush> flipBrush;
    ComPtr<ID2D1Bitmap> ground;
    uint64_t groundGeneration = 0;
    ComPtr<ID3D11Texture2D> staging;
    RECT staged[32] = {};
    int stagedCount = 0;
    UINT flipW = 0, flipH = 0, stagingW = 0, stagingH = 0;
};

static D2D1_COLOR_F color(uint32_t rgba) {
    constexpr float scale = 1.0f / 255.0f;
    return D2D1::ColorF(float((rgba >> 24) & 255) * scale,
                        float((rgba >> 16) & 255) * scale,
                        float((rgba >> 8) & 255) * scale,
                        float(rgba & 255) * scale);
}

static int fillRect(void *context, float x, float y, float w, float h,
                    uint32_t rgba) {
    auto &s = *static_cast<CanvasFrame *>(context);
    if (!(w > 0 && h > 0) || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(x + w) || !std::isfinite(y + h))
        return 0;
    s.brush->SetColor(color(rgba));
    s.target->FillRectangle(D2D1::RectF(x, y, x + w, y + h), s.brush);
    return 1;
}

static int fillCircle(void *context, float x, float y, float r, uint32_t rgba) {
    auto &s = *static_cast<CanvasFrame *>(context);
    if (!(r > 0) || !std::isfinite(x - r) || !std::isfinite(x + r) ||
        !std::isfinite(y - r) || !std::isfinite(y + r))
        return 0;
    s.brush->SetColor(color(rgba));
    s.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), r, r), s.brush);
    return 1;
}

static int fillPolygon(void *context, const UICanvasPoint *points, size_t count,
                       uint32_t rgba) {
    auto &s = *static_cast<CanvasFrame *>(context);
    if (!points || count < 3 || count > 65535) return 0;
    const bool cacheable = count <= 256;
    bool cached = cacheable && *s.path && s.points->size() == count;
    if (cached) {
        for (size_t i = 0; i < count; ++i) {
            if ((*s.points)[i].x != points[i].x || (*s.points)[i].y != points[i].y) {
                cached = false;
                break;
            }
        }
    }
    ComPtr<ID2D1PathGeometry> geometry;
    if (!cached) {
        for (size_t i = 0; i < count; ++i)
            if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) return 0;
        if (FAILED(s.factory->CreatePathGeometry(geometry.GetAddressOf()))) return 0;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geometry->Open(sink.GetAddressOf()))) return 0;
        sink->SetFillMode(D2D1_FILL_MODE_WINDING);
        sink->BeginFigure(D2D1::Point2F(points[0].x, points[0].y),
                          D2D1_FIGURE_BEGIN_FILLED);
        for (size_t i = 1; i < count; ++i)
            sink->AddLine(D2D1::Point2F(points[i].x, points[i].y));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(sink->Close())) return 0;
        if (cacheable) {
            try {
                s.points->assign(points, points + count);
                *s.path = geometry;
            } catch (const std::bad_alloc &) {
                s.path->Reset();
                s.points->clear();
            }
        }
    }
    s.brush->SetColor(color(rgba));
    s.target->FillGeometry(cached ? s.path->Get() : geometry.Get(), s.brush);
    return 1;
}

/* The middle between the cap height of the first line and the baseline of the last one, from the top
 * of the layout. Centering on it keeps a label's baseline where it is whatever its letters are:
 * centering the ink box instead lifts words with descenders above their neighbours. */
static bool cap_middle(IDWriteTextLayout *layout, float size, float *middle) {
    DWRITE_LINE_METRICS lines[64];
    UINT32 count = 0, index = 0;
    wchar_t family[128];
    BOOL exists = FALSE;
    ComPtr<IDWriteFontCollection> fonts;
    ComPtr<IDWriteFontFamily> members;
    ComPtr<IDWriteFont> font;
    if (FAILED(layout->GetLineMetrics(lines, UINT32(_countof(lines)), &count)) || !count ||
        FAILED(layout->GetFontCollection(fonts.GetAddressOf())) || !fonts ||
        FAILED(layout->GetFontFamilyName(family, UINT32(_countof(family)))) ||
        FAILED(fonts->FindFamilyName(family, &index, &exists)) || !exists ||
        FAILED(fonts->GetFontFamily(index, members.GetAddressOf())) ||
        FAILED(members->GetFirstMatchingFont(layout->GetFontWeight(), DWRITE_FONT_STRETCH_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, font.GetAddressOf()))) return false;
    DWRITE_FONT_METRICS metrics;
    font->GetMetrics(&metrics);
    if (!metrics.designUnitsPerEm || !metrics.capHeight) return false;
    const float cap = size * float(metrics.capHeight) / float(metrics.designUnitsPerEm);
    float above = 0;
    for (UINT32 i = 0; i + 1 < count; ++i) above += lines[i].height;
    *middle = (lines[0].baseline - cap + above + lines[count - 1].baseline) * 0.5f;
    return true;
}

static int drawTextBox(void *context, const char *text, const char *family,
                       float size, float x, float y, float w, float h,
                       float cx, float cy, float cw, float ch, int alignment, uint32_t rgba) {
    auto &s = *static_cast<CanvasFrame *>(context);
    if (!text || !std::isfinite(x) || !std::isfinite(y) || !(size > 0 && size <= 4096))
        return 0;
    if (!*text) return 1;
    if (!family || !*family) family = "Segoe UI";
    const auto extent = s.target->GetSize();
    if (x >= extent.width || y >= extent.height) return 1;
    if (alignment >= 0 && !(w > 0 && h > 0 && cw > 0 && ch > 0)) return 1;
    const auto line = [&](const TextLine &t) {
        s.brush->SetColor(color(rgba));
        s.target->PushAxisAlignedClip(D2D1::RectF(cx, cy, cx + cw, cy + ch), D2D1_ANTIALIAS_MODE_ALIASED);
        s.target->DrawTextLayout(D2D1::Point2F(x + t.dx, y + t.dy), t.layout.Get(), s.brush,
                                 D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        s.target->PopAxisAlignedClip();
        return 1;
    };
    if (alignment >= 0) {
        const float numbers[] = {size, w, h, float(alignment)};
        try {
            s.lines->key.assign(reinterpret_cast<const char *>(numbers), sizeof(numbers));
            s.lines->key.append(family).push_back('\0');
            s.lines->key.append(text);
        } catch (const std::bad_alloc &) {
            return 0;
        }
        const auto found = s.lines->kept.find(s.lines->key);
        if (found != s.lines->kept.end()) {
            found->second.used = s.lines->frame;
            return line(found->second);
        }
    }
    wchar_t font[128];
    int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, family, -1,
                                  font, int(_countof(font)));
    if (!chars) return 0;
    if (!*s.format || *s.fontSize != size || wcscmp(s.font, font) != 0) {
        ComPtr<IDWriteTextFormat> format;
        if (FAILED(text_format(s.write, font, size, format.GetAddressOf()))) return 0;
        if (FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return 0;
        with_emoji(s.write, format.Get());
        *s.format = format;
        *s.fontSize = size;
        std::memcpy(s.font, font, size_t(chars) * sizeof(wchar_t));
    }
    const int textChars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1,
                                             nullptr, 0);
    if (textChars < 2 || textChars > 65536) return 0;
    try {
        s.text->resize(size_t(textChars));
    } catch (const std::bad_alloc &) {
        return 0;
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1,
                             s.text->data(), textChars)) return 0;
    if (alignment >= 0) {
        TextLine t;
        t.used = s.lines->frame;
        if (FAILED(s.write->CreateTextLayout(s.text->data(), UINT32(textChars - 1),
                s.format->Get(), w, h, t.layout.GetAddressOf()))) return 0;
        if (alignment != 0) {
            if (alignment == 2) t.layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            // A private-use glyph is an icon that fills its em box: its ink is what has to balance.
            const wchar_t initial = s.text->data()[0];
            float middle = 0;
            const bool by_cap = !(initial >= 0xE000 && initial <= 0xF8FF) &&
                                cap_middle(t.layout.Get(), size, &middle);
            if (!by_cap) t.layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            DWRITE_OVERHANG_METRICS ink;
            if (SUCCEEDED(t.layout->GetOverhangMetrics(&ink))) {
                if (alignment == 2) t.dx = (ink.left - ink.right) * 0.5f;
                if (!by_cap) t.dy = (ink.top - ink.bottom) * 0.5f;
            }
            if (by_cap) t.dy = h * 0.5f - middle;
        }
        line(t);
        try {
            if (s.lines->key.size() <= 1024) s.lines->kept.emplace(s.lines->key, t);
        } catch (const std::bad_alloc &) {}
        return 1;
    }
    s.brush->SetColor(color(rgba));
    s.target->DrawText(s.text->data(), UINT32(textChars - 1), s.format->Get(),
                        D2D1::RectF(x, y, extent.width, extent.height), s.brush,
                        D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT,
                        DWRITE_MEASURING_MODE_NATURAL);
    return 1;
}

static int drawText(void *context, const char *text, const char *family,
                    float size, float x, float y, uint32_t rgba) {
    return drawTextBox(context, text, family, size, x, y, 0, 0, 0, 0, 0, 0, -1, rgba);
}

static int blit(void *context, const uint32_t *pixels, uint32_t w, uint32_t h,
                float x, float y, float dw, float dh, bool alpha = false, uint64_t generation = 0) {
    if (!(dw > 0 && dh > 0) || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(x + dw) || !std::isfinite(y + dh)) return 0;
    if (!pixels || !w || !h || w > 8192 || h > 8192) return 0;
    auto &s = *static_cast<CanvasFrame *>(context);
    /* The first picture that covers the target goes to the same place every frame. */
    const auto size = s.target->GetPixelSize();
    ComPtr<ID2D1Bitmap> *ground = !alpha && size.width == w && size.height == h ? s.ground : nullptr;
    bool same = ground && generation && *s.groundGeneration == generation;
    if (ground) {
        s.ground = nullptr;
        *s.groundGeneration = 0;
    }
    if (ground && *ground && (*ground)->GetPixelSize().width == w && (*ground)->GetPixelSize().height == h &&
        (same || SUCCEEDED((*ground)->CopyFromMemory(nullptr, pixels, 4 * w)))) {
        *s.groundGeneration = generation;
        s.target->DrawBitmap(ground->Get(), D2D1::RectF(x, y, x + dw, y + dh));
        return 1;
    }
    ComPtr<ID2D1Bitmap> bitmap;
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          alpha || s.translucent ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE));
    if (FAILED(s.target->CreateBitmap(D2D1::SizeU(w, h), pixels, 4 * w, props,
                                      bitmap.GetAddressOf()))) return 0;
    s.target->DrawBitmap(bitmap.Get(), D2D1::RectF(x, y, x + dw, y + dh));
    if (ground) { *ground = bitmap; *s.groundGeneration = generation; }
    return 1;
}

static int drawPixels(void *context, const uint32_t *pixels, uint32_t w, uint32_t h) {
    return blit(context, pixels, w, h, 0, 0, float(w), float(h));
}

static const UICanvasPainterOps operations = {fillRect, fillCircle, fillPolygon, drawText, drawPixels, drawTextBox};

int UIWin32Canvas_DrawPixelsRect(const UICanvasPainter *p, const uint32_t *pixels,
                                 uint32_t w, uint32_t h, float x, float y, float dw, float dh) {
    return p && p->ops == &operations && p->context &&
           blit(p->context, pixels, w, h, x, y, dw, dh);
}

int UIWin32Canvas_DrawFrame(const UICanvasPainter *p, const uint32_t *pixels, uint64_t generation,
                             uint32_t w, uint32_t h, float x, float y, float dw, float dh) {
    return p && p->ops == &operations && p->context &&
           blit(p->context, pixels, w, h, x, y, dw, dh, false, generation);
}

int UIWin32Canvas_DrawIcon(const UICanvasPainter *p, const uint32_t *pixels,
                           uint32_t w, uint32_t h, float x, float y, float dw, float dh) {
    return p && p->ops == &operations && p->context &&
           blit(p->context, pixels, w, h, x, y, dw, dh, true);
}

/* Any picture Windows can read (JPEG, GIF, HEIC, ...), upright and premultiplied, its longest
 * side at most `limit`. With no `pixels` only the size is read. The caller frees with free(). */
static HRESULT read_picture(const wchar_t *path, uint32_t limit, uint32_t *w, uint32_t *h, uint32_t **pixels) {
    ComPtr<IWICImagingFactory> make;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&make));
    if (SUCCEEDED(hr)) hr = make->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    UINT fw = 0, fh = 0;
    if (SUCCEEDED(hr)) hr = frame->GetSize(&fw, &fh);
    if (FAILED(hr)) return hr;
    if (!fw || !fh) return E_FAIL;
    /* Cameras store the picture sideways and say so in EXIF. */
    WICBitmapTransformOptions turn = WICBitmapTransformRotate0;
    ComPtr<IWICMetadataQueryReader> meta;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&meta))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(meta->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) {
            if (v.uiVal == 3) turn = WICBitmapTransformRotate180;
            if (v.uiVal == 6) turn = WICBitmapTransformRotate90;
            if (v.uiVal == 8) turn = WICBitmapTransformRotate270;
        }
        PropVariantClear(&v);
    }
    const bool sideways = turn == WICBitmapTransformRotate90 || turn == WICBitmapTransformRotate270;
    const double k = std::min(1.0, double(limit) / std::max(fw, fh));
    const UINT sw = std::max(1u, UINT(fw * k + 0.5)), sh = std::max(1u, UINT(fh * k + 0.5));
    *w = sideways ? sh : sw;
    *h = sideways ? sw : sh;
    if (!pixels) return S_OK;
    ComPtr<IWICBitmapSource> now = frame;
    if (sw != fw || sh != fh) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(hr = make->CreateBitmapScaler(&scaler)) ||
            FAILED(hr = scaler->Initialize(now.Get(), sw, sh, WICBitmapInterpolationModeFant))) return hr;
        now = scaler;
    }
    ComPtr<IWICFormatConverter> convert;
    if (FAILED(hr = make->CreateFormatConverter(&convert)) ||
        FAILED(hr = convert->Initialize(now.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                        nullptr, 0, WICBitmapPaletteTypeCustom))) return hr;
    now = convert;
    if (turn != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmap> whole; /* the rotator reads out of order */
        ComPtr<IWICBitmapFlipRotator> rotate;
        if (FAILED(hr = make->CreateBitmapFromSource(now.Get(), WICBitmapCacheOnLoad, &whole)) ||
            FAILED(hr = make->CreateBitmapFlipRotator(&rotate)) ||
            FAILED(hr = rotate->Initialize(whole.Get(), turn))) return hr;
        now = rotate;
    }
    const size_t bytes = size_t(*w) * *h * 4;
    auto *out = static_cast<uint32_t *>(malloc(bytes));
    if (!out) return E_OUTOFMEMORY;
    hr = now->CopyPixels(nullptr, *w * 4, UINT(bytes), reinterpret_cast<BYTE *>(out));
    if (FAILED(hr)) {
        free(out);
        return hr;
    }
    *pixels = out;
    return S_OK;
}

int UIWin32_ReadPicture(const wchar_t *path, uint32_t limit, uint32_t *w, uint32_t *h, uint32_t **pixels) {
    if (!path || !limit || limit > 8192 || !w || !h) return 0;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const HRESULT hr = read_picture(path, limit, w, h, pixels);
    if (SUCCEEDED(com)) CoUninitialize();
    return SUCCEEDED(hr);
}
void UIWin32_FreePicture(uint32_t *pixels) { free(pixels); }

/* ---- Rich text: one wrapped paragraph with styled ranges, measured by DirectWrite. ---- */
struct UIRichText {
    ComPtr<IDWriteTextLayout> layout;
    std::vector<UIRichSpan> spans;
};

UIRichText *UIRich_Create(const uint16_t *text, uint32_t length, const UIRichSpan *spans,
                          uint32_t count, float size, float maxWidth) {
    static ComPtr<IDWriteFactory> write;
    if (!text || !length || length > 65535 || !(size > 0 && size <= 512) || !(maxWidth >= 1)) return nullptr;
    if (!write && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(write.GetAddressOf())))) return nullptr;
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(text_format(write.Get(), L"Segoe UI Variable Text", size, format.GetAddressOf()))) return nullptr;
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    with_emoji(write.Get(), format.Get());
    /* Emoji fall back to a taller font; equal lines keep the paragraph even. */
    format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, std::ceil(size * 1.36f), std::ceil(size * 1.06f));
    auto *rich = new (std::nothrow) UIRichText;
    if (!rich) return nullptr;
    if (FAILED(write->CreateTextLayout(reinterpret_cast<const wchar_t *>(text), length, format.Get(),
            maxWidth, 100000.f, rich->layout.GetAddressOf()))) {
        delete rich;
        return nullptr;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const DWRITE_TEXT_RANGE range = {spans[i].start, spans[i].length};
        const uint32_t style = spans[i].style;
        if (style & UI_RICH_BOLD) rich->layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, range);
        if (style & UI_RICH_ITALIC) rich->layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range);
        if (style & UI_RICH_STRIKE) rich->layout->SetStrikethrough(TRUE, range);
        if (style & UI_RICH_MONO) {
            ComPtr<IDWriteFontCollection> installed;
            if (SUCCEEDED(write->GetSystemFontCollection(installed.GetAddressOf())))
                rich->layout->SetFontCollection(installed.Get(), range);
            rich->layout->SetFontFamilyName(L"Cascadia Mono", range);
        }
        try {
            rich->spans.push_back(spans[i]);
        } catch (const std::bad_alloc &) {
            delete rich;
            return nullptr;
        }
    }
    /* Private-use characters are icon glyphs, as in a label made only of them; the text font has none. */
    for (uint32_t i = 0; i < length; ++i) {
        const uint32_t start = i;
        while (i < length && text[i] >= 0xE000 && text[i] <= 0xF8FF) ++i;
        if (i == start) continue;
        const DWRITE_TEXT_RANGE range = {start, i - start};
        ComPtr<IDWriteFontCollection> installed;
        if (SUCCEEDED(write->GetSystemFontCollection(installed.GetAddressOf())))
            rich->layout->SetFontCollection(installed.Get(), range);
        rich->layout->SetFontFamilyName(L"Segoe Fluent Icons", range);
        rich->layout->SetFontStyle(DWRITE_FONT_STYLE_NORMAL, range);
    }
    return rich;
}

void UIRich_Destroy(UIRichText *rich) { delete rich; }

/* out: width, height, and the end of the last line (x, top, height). */
int UIRich_Metrics(UIRichText *rich, uint32_t length, float out[5]) {
    DWRITE_TEXT_METRICS all;
    DWRITE_HIT_TEST_METRICS last;
    if (!rich || FAILED(rich->layout->GetMetrics(&all))) return 0;
    out[0] = all.width;
    out[1] = all.height;
    if (FAILED(rich->layout->HitTestTextPosition(length ? length - 1 : 0, TRUE, &out[2], &out[3], &last))) return 0;
    out[4] = last.height;
    return 1;
}

/* Boxes (x, y, w, h) covering a range, one per line. Returns how many were written. */
int UIRich_Range(UIRichText *rich, uint32_t start, uint32_t length, float *out, int capacity) {
    DWRITE_HIT_TEST_METRICS found[16];
    UINT32 count = 0;
    if (!rich || FAILED(rich->layout->HitTestTextRange(start, length, 0, 0, found, 16, &count))) return 0;
    int n = 0;
    for (UINT32 i = 0; i < count && i < 16 && n < capacity; ++i, ++n) {
        out[n * 4] = found[i].left;
        out[n * 4 + 1] = found[i].top;
        out[n * 4 + 2] = found[i].width;
        out[n * 4 + 3] = found[i].height;
    }
    return n;
}

int UIRich_Draw(const UICanvasPainter *p, UIRichText *rich, float x, float y, float scale,
                const float clip[4], uint32_t rgba, uint32_t link) {
    if (!p || p->ops != &operations || !p->context || !rich) return 0;
    if (!(clip[2] > 0 && clip[3] > 0)) return 1;
    auto &s = *static_cast<CanvasFrame *>(p->context);
    ComPtr<ID2D1SolidColorBrush> linked;
    for (const auto &span : rich->spans) {
        if (!(span.style & UI_RICH_LINK)) continue;
        if (!linked && FAILED(s.target->CreateSolidColorBrush(color(link), linked.GetAddressOf()))) return 0;
        rich->layout->SetDrawingEffect(linked.Get(), {span.start, span.length});
    }
    s.brush->SetColor(color(rgba));
    D2D1_MATRIX_3X2_F before;
    s.target->GetTransform(&before);
    s.target->PushAxisAlignedClip(D2D1::RectF(clip[0], clip[1], clip[0] + clip[2], clip[1] + clip[3]),
                                  D2D1_ANTIALIAS_MODE_ALIASED);
    s.target->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(x, y) *
                           *D2D1::Matrix3x2F::ReinterpretBaseType(&before));
    s.target->DrawTextLayout(D2D1::Point2F(0, 0), rich->layout.Get(), s.brush,
                             D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    s.target->SetTransform(before);
    s.target->PopAxisAlignedClip();
    /* The brush belongs to this target only. */
    if (linked) rich->layout->SetDrawingEffect(nullptr, {0, UINT32_MAX});
    return 1;
}

/* A moving picture (premultiplied ARGB) above the frame's pixels and below its text. `round` (x, y, w,
   h, radius) cuts its corners; `tag` (x, y, w, h) is a pill over it, behind that text. Both may be null. */
int UIWin32Canvas_DrawSprite(const UICanvasPainter *p, const uint32_t *pixels, uint32_t w, uint32_t h,
                             const float box[4], const float clip[4], const float *round,
                             const float *tag, uint32_t tagColor, float opacity) {
    if (!p || p->ops != &operations || !p->context || !pixels || !w || !h) return 0;
    if (!(clip[2] > 0 && clip[3] > 0 && box[2] > 0 && box[3] > 0)) return 1;
    auto &s = *static_cast<CanvasFrame *>(p->context);
    ComPtr<ID2D1Bitmap> bitmap;
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(s.target->CreateBitmap(D2D1::SizeU(w, h), pixels, 4 * w, props, bitmap.GetAddressOf()))) return 0;
    s.target->PushAxisAlignedClip(D2D1::RectF(clip[0], clip[1], clip[0] + clip[2], clip[1] + clip[3]),
                                  D2D1_ANTIALIAS_MODE_ALIASED);
    ComPtr<ID2D1BitmapBrush> filled;
    if (round && round[4] > 0 && SUCCEEDED(s.target->CreateBitmapBrush(bitmap.Get(), filled.GetAddressOf()))) {
        filled->SetOpacity(opacity);
        filled->SetTransform(D2D1::Matrix3x2F::Scale(box[2] / (float)w, box[3] / (float)h) *
                             D2D1::Matrix3x2F::Translation(box[0], box[1]));
        s.target->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(round[0], round[1], round[0] + round[2], round[1] + round[3]),
                              round[4], round[4]), filled.Get());
    } else {
        s.target->DrawBitmap(bitmap.Get(), D2D1::RectF(box[0], box[1], box[0] + box[2], box[1] + box[3]), opacity);
    }
    if (tag) {
        s.brush->SetColor(color(tagColor));
        s.target->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(tag[0], tag[1], tag[0] + tag[2], tag[1] + tag[3]),
                              tag[3] * 0.5f, tag[3] * 0.5f), s.brush);
    }
    s.target->PopAxisAlignedClip();
    return 1;
}

static HRESULT draw(UIWin32Canvas *c, ID2D1RenderTarget *target,
                    ComPtr<ID2D1SolidColorBrush> &brush,
                    UICanvasPaint paint, void *context, ComPtr<ID2D1Bitmap> *ground = nullptr) {
    if (!brush) {
        const HRESULT result = target->CreateSolidColorBrush(D2D1::ColorF(0x000000u),
                                                             brush.GetAddressOf());
        if (FAILED(result)) return result;
    }
    const auto extent = target->GetSize();
    if (c->lines.fonts != fontsRevision) {
        c->lines.fonts = fontsRevision;
        c->lines.kept.clear();
        c->format.Reset();
    }
    /* Lines that no frame drew for a while go, now and then. */
    if ((++c->lines.frame & 63) == 0)
        for (auto i = c->lines.kept.begin(); i != c->lines.kept.end();)
            i = c->lines.frame - i->second.used > 128 ? c->lines.kept.erase(i) : std::next(i);
    CanvasFrame frame = {c->factory.Get(), c->write.Get(), target, brush.Get(),
                         &c->path, &c->points, &c->format, &c->text, c->font,
                         &c->fontSize, &c->lines, ground, &c->groundGeneration,
                         c->translucent && target == c->flipTarget.Get()};
    UICanvasPainter painter = {extent.width, extent.height, &frame, &operations};
    target->BeginDraw();
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    /* The picture keeps its own alpha, so nothing of the frame before may stay under it. */
    if (frame.translucent) target->Clear(D2D1::ColorF(0, 0.0f));
    c->inFrame = true;
    const int painted = paint(&painter, context);
    c->inFrame = false;
    const HRESULT result = target->EndDraw();
    return FAILED(result) ? result : painted ? S_OK : E_FAIL;
}

UIWin32Canvas *UIWin32Canvas_Create(void) {
    auto *c = new (std::nothrow) UIWin32Canvas;
    if (!c) return nullptr;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
                                 reinterpret_cast<void **>(c->factory.GetAddressOf()))) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(c->write.GetAddressOf())))) {
        delete c;
        return nullptr;
    }
    return c;
}

void UIWin32Canvas_Destroy(UIWin32Canvas *c) {
    if (c && !c->inFrame) delete c;
}

static void dropWindow(UIWin32Canvas *c) {
    c->windowBrush.Reset();
    c->windowTarget.Reset();
}

int UIWin32Canvas_PaintWindow(UIWin32Canvas *c, HWND window, UICanvasPaint paint,
                              void *context) {
    return UIWin32Canvas_PaintWindowDpi(c, window, window ? GetDpiForWindow(window) : 96, paint, context);
}

int UIWin32Canvas_PaintWindowDpi(UIWin32Canvas *c, HWND window, unsigned dpi, UICanvasPaint paint,
                                 void *context) {
    RECT client;
    if (!c || c->inFrame || !paint || !GetClientRect(window, &client) ||
        client.right <= 0 || client.bottom <= 0)
        return 0;
    const float density = dpi ? float(dpi) : 96.0f;
    const auto pixels = D2D1::SizeU(UINT32(client.right), UINT32(client.bottom));
    if (c->window != window) {
        dropWindow(c);
        c->window = window;
    }
    if (!c->windowTarget) {
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(), density, density);
        const auto hwnd = D2D1::HwndRenderTargetProperties(window, pixels);
        if (FAILED(c->factory->CreateHwndRenderTarget(props, hwnd,
                                                     c->windowTarget.GetAddressOf())))
            return 0;
    } else {
        const auto previous = c->windowTarget->GetPixelSize();
        if ((previous.width != pixels.width || previous.height != pixels.height) &&
            FAILED(c->windowTarget->Resize(pixels))) {
            dropWindow(c);
            return 0;
        }
        c->windowTarget->SetDpi(density, density);
    }
    const HRESULT result = draw(c, c->windowTarget.Get(), c->windowBrush, paint, context);
    if (result == D2DERR_RECREATE_TARGET) dropWindow(c);
    return SUCCEEDED(result);
}

int UIWin32Canvas_PaintDC(UIWin32Canvas *c, HDC dc, int w, int h,
                          UICanvasPaint paint, void *context) {
    return UIWin32Canvas_PaintScaledDC(c, dc, w, h, 96, paint, context);
}

int UIWin32Canvas_PaintScaledDC(UIWin32Canvas *c, HDC dc, int w, int h,
                               unsigned dpi, UICanvasPaint paint, void *context) {
    if (!c || c->inFrame || !dc || !paint || dpi < 1 || dpi > 3072 ||
        w < 1 || h < 1 || w > 32768 || h > 32768)
        return 0;
    if (!c->dcTarget) {
        const auto props = D2D1::RenderTargetProperties(
            c->soft ? D2D1_RENDER_TARGET_TYPE_SOFTWARE : D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(c->factory->CreateDCRenderTarget(&props, c->dcTarget.GetAddressOf())))
            return 0;
    }
    c->dcTarget->SetDpi(float(dpi), float(dpi));
    const RECT region = {0, 0, w, h};
    if (FAILED(c->dcTarget->BindDC(dc, &region))) return 0;
    const HRESULT result = draw(c, c->dcTarget.Get(), c->dcBrush, paint, context);
    if (result == D2DERR_RECREATE_TARGET) {
        c->dcBrush.Reset();
        c->dcTarget.Reset();
    }
    return SUCCEEDED(result);
}

static void drop_flip(UIWin32Canvas *c) {
    if (c->flipTarget) c->flipTarget->SetTarget(nullptr);
    c->ground.Reset();
    c->flipBrush.Reset();
    c->flipBitmap.Reset();
    c->flipBuffer.Reset();
    c->flipTarget.Reset();
    c->stagedCount = 0;
    c->staging.Reset();
    c->chain.Reset();
    /* A window takes a new swap chain only once the old one is really gone. */
    if (c->gpu) {
        c->gpu->ClearState();
        c->gpu->Flush();
    }
    c->gpu.Reset();
    c->device.Reset();
    c->visual.Reset();
    c->composition.Reset();
    if (c->compositor) c->compositor->Commit();
    c->compositor.Reset();
    c->flipW = c->flipH = c->stagingW = c->stagingH = 0;
}

/* What GDI left in the window would show through a translucent chain: black is clear to DWM. */
static void clear_under(HWND window) {
    RECT client;
    HDC dc = GetDC(window);
    if (!dc) return;
    if (GetClientRect(window, &client))
        FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    ReleaseDC(window, dc);
}

/* A window chain is opaque to DWM. One with alpha reaches the screen through DirectComposition,
 * which lets the window's system backdrop show where the picture is translucent. */
static HRESULT compose_flip(UIWin32Canvas *c, IDXGIFactory2 *make, IDXGIDevice *dxgi, HWND window,
                            DXGI_SWAP_CHAIN_DESC1 want) {
    typedef HRESULT(WINAPI * Create)(IDXGIDevice *, REFIID, void **);
    static const HMODULE library = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto create = library
        ? reinterpret_cast<Create>(reinterpret_cast<void *>(GetProcAddress(library, "DCompositionCreateDevice")))
        : nullptr;
    if (!create) return E_NOTIMPL;
    want.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    want.Scaling = DXGI_SCALING_STRETCH;
    HRESULT hr;
    if (FAILED(hr = make->CreateSwapChainForComposition(c->device.Get(), &want, nullptr, &c->chain)) ||
        FAILED(hr = create(dxgi, __uuidof(IDCompositionDevice),
                           reinterpret_cast<void **>(c->compositor.ReleaseAndGetAddressOf()))) ||
        FAILED(hr = c->compositor->CreateTargetForHwnd(window, TRUE, &c->composition)) ||
        FAILED(hr = c->compositor->CreateVisual(&c->visual)) ||
        FAILED(hr = c->visual->SetContent(c->chain.Get())) ||
        FAILED(hr = c->composition->SetRoot(c->visual.Get())) ||
        FAILED(hr = c->compositor->Commit())) return hr;
    clear_under(window);
    return S_OK;
}

static HRESULT make_flip(UIWin32Canvas *c, HWND window, UINT w, UINT h) {
    HRESULT hr = E_FAIL;
    // Prefer a hardware adapter for this window without changing system policy.
    // Older drivers can still let D3D choose, then fall back to WARP.
    ComPtr<IDXGIFactory6> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT i = 0; ; ++i) {
            ComPtr<IDXGIAdapter1> candidate;
            if (FAILED(factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                          IID_PPV_ARGS(&candidate)))) break;
            DXGI_ADAPTER_DESC1 desc = {};
            if (FAILED(candidate->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            hr = D3D11CreateDevice(candidate.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                   c->device.ReleaseAndGetAddressOf(), nullptr, c->gpu.ReleaseAndGetAddressOf());
            if (SUCCEEDED(hr)) break;
        }
    }
    for (const auto type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        if (SUCCEEDED(hr)) break;
        hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                               c->device.ReleaseAndGetAddressOf(), nullptr, c->gpu.ReleaseAndGetAddressOf());
        if (SUCCEEDED(hr)) break;
    }
    ComPtr<IDXGIDevice1> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> make;
    ComPtr<ID2D1Device> paint;
    if (FAILED(hr) || FAILED(hr = c->device.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter)) ||
        FAILED(hr = adapter->GetParent(IID_PPV_ARGS(&make))) ||
        FAILED(hr = c->factory->CreateDevice(dxgi.Get(), &paint)) ||
        FAILED(hr = paint->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &c->flipTarget))) return hr;
    DXGI_SWAP_CHAIN_DESC1 want = {};
    want.Width = w;
    want.Height = h;
    want.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    want.SampleDesc.Count = 1;
    want.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    want.BufferCount = 2;
    want.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    if (c->translucent) {
        if (FAILED(hr = compose_flip(c, make.Get(), dxgi.Get(), window, want))) return hr;
    } else if (FAILED(hr = make->CreateSwapChainForHwnd(c->device.Get(), window, &want, nullptr, nullptr,
                                                         &c->chain))) return hr;
    make->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    c->flipWindow = window;
    c->flipW = w;
    c->flipH = h;
    return S_OK;
}

/* Copies parts of the finished frame out of the GPU into `under`. */
static HRESULT read_flip(UIWin32Canvas *c, ID3D11Texture2D *back, const RECT *reads, int count, HDC under, bool moving) {
    const auto cut = [&](RECT r) {
        r.left = std::max(r.left, 0L);
        r.top = std::max(r.top, 0L);
        r.right = std::min(r.right, LONG(c->flipW));
        r.bottom = std::min(r.bottom, LONG(c->flipH));
        return r;
    };
    UINT w = 0, h = 0;
    for (int i = 0; i < count; ++i) {
        const RECT r = cut(reads[i]);
        if (r.left >= r.right || r.top >= r.bottom) continue;
        w = std::max(w, UINT(r.right - r.left));
        h += UINT(r.bottom - r.top);
    }
    const bool pipelined = moving && count > 0 && count == c->stagedCount &&
                           !std::memcmp(reads, c->staged, sizeof(RECT) * count);
    c->stagedCount = 0;
    if (!w || !h) return S_OK;
    HRESULT hr;
    if (!c->staging || c->stagingW < w || c->stagingH < h) {
        D3D11_TEXTURE2D_DESC want = {};
        want.Width = c->stagingW = std::max(w, c->stagingW);
        want.Height = c->stagingH = std::max(h, c->stagingH);
        want.MipLevels = want.ArraySize = want.SampleDesc.Count = 1;
        want.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        want.Usage = D3D11_USAGE_STAGING;
        want.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(hr = c->device->CreateTexture2D(&want, nullptr, c->staging.ReleaseAndGetAddressOf()))) return hr;
    }
    const auto enqueue = [&] {
        UINT top = 0;
        for (int i = 0; i < count; ++i) {
            const RECT r = cut(reads[i]);
            if (r.left >= r.right || r.top >= r.bottom) continue;
            const D3D11_BOX box = {UINT(r.left), UINT(r.top), 0, UINT(r.right), UINT(r.bottom), 1};
            c->gpu->CopySubresourceRegion(c->staging.Get(), 0, 0, top, 0, back, 0, &box);
            top += box.bottom - box.top;
        }
    };
    // Only native edit controls need CPU pixels. During animation, consume the
    // previous copy before scheduling the current one. Never wait on a busy
    // adapter while the DC still has a valid background at these coordinates.
    if (!pipelined) enqueue();
    D3D11_MAPPED_SUBRESOURCE map;
    hr = c->gpu->Map(c->staging.Get(), 0, D3D11_MAP_READ, pipelined ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0, &map);
    if (pipelined && hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        c->stagedCount = count;
        return S_OK;
    }
    if (FAILED(hr)) return hr;
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = LONG(map.RowPitch / 4);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    const auto *bits = static_cast<const BYTE *>(map.pData);
    for (int i = 0; i < count; ++i) {
        const RECT r = cut(reads[i]);
        if (r.left >= r.right || r.top >= r.bottom) continue;
        const UINT rows = UINT(r.bottom - r.top);
        info.bmiHeader.biHeight = -LONG(rows);
        SetDIBitsToDevice(under, r.left, r.top, UINT(r.right - r.left), rows, 0, 0, 0, rows, bits, &info, DIB_RGB_COLORS);
        bits += size_t(rows) * map.RowPitch;
    }
    c->gpu->Unmap(c->staging.Get(), 0);
    if (pipelined) enqueue();
    if (count <= 32) {
        std::memcpy(c->staged, reads, sizeof(RECT) * count);
        c->stagedCount = count;
    }
    return S_OK;
}

static HRESULT present(UIWin32Canvas *c, UINT w, UINT h, float dpi, UICanvasPaint paint, void *context,
                       const RECT *reads, int count, HDC under, bool moving) {
    HRESULT hr;
    c->flipTarget->SetTarget(nullptr);
    if (c->flipW != w || c->flipH != h) {
        c->flipBitmap.Reset();
        c->flipBuffer.Reset();
        if (FAILED(hr = c->chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) return hr;
        c->flipW = w;
        c->flipH = h;
        c->stagedCount = 0;
        c->ground.Reset();
        if (c->translucent) clear_under(c->flipWindow);
    }
    // D3D11 keeps buffer zero stable across Present. Release both references
    // before ResizeBuffers and rebuild the D2D view when the DPI changes.
    if (!c->flipBitmap || c->flipDpi != dpi) {
        ComPtr<IDXGISurface> surface;
        const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                c->translucent ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE), dpi, dpi);
        c->flipBitmap.Reset();
        if (FAILED(hr = c->chain->GetBuffer(0, IID_PPV_ARGS(c->flipBuffer.ReleaseAndGetAddressOf()))) ||
            FAILED(hr = c->flipBuffer.As(&surface)) ||
            FAILED(hr = c->flipTarget->CreateBitmapFromDxgiSurface(surface.Get(), &props, &c->flipBitmap))) return hr;
        c->flipDpi = dpi;
    }
    c->flipTarget->SetTarget(c->flipBitmap.Get());
    c->flipTarget->SetDpi(dpi, dpi);
    hr = draw(c, c->flipTarget.Get(), c->flipBrush, paint, context, &c->ground);
    c->flipTarget->SetTarget(nullptr);
    if (SUCCEEDED(hr) && count > 0 && under) hr = read_flip(c, c->flipBuffer.Get(), reads, count, under, moving);
    else c->stagedCount = 0;
    /* No waiting here: a frame that comes before the refresh takes the place of the one before. */
    return FAILED(hr) ? hr : c->chain->Present(0, 0);
}

int UIWin32Canvas_Present(UIWin32Canvas *c, HWND window, unsigned dpi, UICanvasPaint paint, void *context,
                          const RECT *reads, int count, HDC under) {
    return UIWin32Canvas_PresentPaced(c, window, dpi, paint, context, reads, count, under, 0);
}

int UIWin32Canvas_PresentPaced(UIWin32Canvas *c, HWND window, unsigned dpi, UICanvasPaint paint, void *context,
                               const RECT *reads, int count, HDC under, int moving) {
    RECT client;
    if (!c || c->inFrame || !paint || dpi < 1 || dpi > 3072 || !GetClientRect(window, &client) ||
        client.right <= 0 || client.bottom <= 0) return 0;
    const UINT w = UINT(client.right), h = UINT(client.bottom);
    const bool first = c->flipWindow != window;
    const bool translucent = GetPropW(GetAncestor(window, GA_ROOT), L"MocidaAcrylic") != nullptr;
    if (first || translucent != c->translucent) drop_flip(c);
    c->translucent = translucent;
    /* A device that is gone (driver update, another GPU) is made again at once. */
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!c->chain && FAILED(make_flip(c, window, w, h))) {
            drop_flip(c);
            return first ? -1 : 0;
        }
        const HRESULT hr = present(c, w, h, float(dpi), paint, context, reads, count, under, moving != 0);
        if (SUCCEEDED(hr)) return 1;
        if (hr == E_FAIL) return 0; /* the paint callback gave up */
        drop_flip(c);
    }
    return 0;
}

void UIWin32Canvas_Release(UIWin32Canvas *c) {
    if (!c || c->inFrame) return;
    drop_flip(c);
    c->flipWindow = nullptr;
}

struct ReadbackCache {
    UIWin32Canvas *canvas = nullptr;
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    void *pixels = nullptr;
    int w = 0, h = 0;
};

int UIWin32Canvas_Readback(int w, int h, UICanvasPaint paint, void *context,
                           unsigned char *out, size_t capacity) {
    if (!paint || !out || w <= 0 || h <= 0 || w > 8192 || h > 8192 ||
        capacity < size_t(w) * h * 4) return 0;
    /* Kept until the process ends: a thread_local destructor runs under the loader lock,
     * where releasing Direct2D waits forever for its own threads. */
    thread_local ReadbackCache *kept = nullptr;
    if (!kept) kept = new (std::nothrow) ReadbackCache;
    if (!kept) return 0;
    ReadbackCache &cache = *kept;
    if (!cache.dc) {
        cache.dc = CreateCompatibleDC(nullptr);
        if (!cache.dc) return 0;
    }
    if (!cache.canvas) {
        cache.canvas = UIWin32Canvas_Create();
        if (!cache.canvas) return 0;
        /* The GPU would make the CPU wait for the pixels. */
        cache.canvas->soft = true;
    }
    if (!cache.bmp || cache.w != w || cache.h != h) {
        if (cache.old) SelectObject(cache.dc, cache.old);
        if (cache.bmp) DeleteObject(cache.bmp);
        cache.old = nullptr;
        cache.bmp = nullptr;
        cache.pixels = nullptr;
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        cache.bmp = CreateDIBSection(cache.dc, &info, DIB_RGB_COLORS, &cache.pixels, nullptr, 0);
        cache.old = cache.bmp ? SelectObject(cache.dc, cache.bmp) : nullptr;
        if (!cache.old || !cache.pixels) return 0;
        cache.w = w;
        cache.h = h;
    }
    const int ok = UIWin32Canvas_PaintDC(cache.canvas, cache.dc, w, h, paint, context);
    if (ok) {
        GdiFlush();
        std::memcpy(out, cache.pixels, size_t(w) * h * 4);
    }
    return ok;
}

extern "C" int UINativeCanvas_DrawPixelsRect(const UICanvasPainter *p, const uint32_t *pixels,
                                             uint32_t w, uint32_t h, float x, float y, float dw, float dh) {
    return UIWin32Canvas_DrawPixelsRect(p, pixels, w, h, x, y, dw, dh);
}

extern "C" int UINativeCanvas_Readback(int32_t w, int32_t h, UICanvasPaint paint, void *context,
                                       uint8_t *out, size_t capacity) {
    return UIWin32Canvas_Readback(w, h, paint, context, out, capacity);
}
