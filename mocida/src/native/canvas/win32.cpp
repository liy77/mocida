#include <uikit/native_canvas_win32.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cmath>
#include <cstring>
#include <new>
#include <vector>

using Microsoft::WRL::ComPtr;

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
};

struct UIWin32Canvas {
    ComPtr<ID2D1Factory> factory;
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

static int drawTextBox(void *context, const char *text, const char *family,
                       float size, float x, float y, float w, float h,
                       float cx, float cy, float cw, float ch, int alignment, uint32_t rgba) {
    auto &s = *static_cast<CanvasFrame *>(context);
    if (!text || !std::isfinite(x) || !std::isfinite(y) || !(size > 0 && size <= 4096))
        return 0;
    if (!*text) return 1;
    if (!family || !*family) family = "Segoe UI";
    wchar_t font[128];
    int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, family, -1,
                                  font, int(_countof(font)));
    if (!chars) return 0;
    if (!*s.format || *s.fontSize != size || wcscmp(s.font, font) != 0) {
        ComPtr<IDWriteTextFormat> format;
        if (FAILED(s.write->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"",
                format.GetAddressOf()))) return 0;
        if (FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return 0;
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
    const auto extent = s.target->GetSize();
    if (x >= extent.width || y >= extent.height) return 1;
    s.brush->SetColor(color(rgba));
    if (alignment >= 0) {
        if (!(w > 0 && h > 0 && cw > 0 && ch > 0)) return 1;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(s.write->CreateTextLayout(s.text->data(), UINT32(textChars - 1),
                s.format->Get(), w, h, layout.GetAddressOf()))) return 0;
        float dx = 0, dy = 0;
        if (alignment != 0) {
            layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (alignment == 2) layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            // Balance the visible glyphs, including accents, inside the actual control.
            DWRITE_OVERHANG_METRICS ink;
            if (SUCCEEDED(layout->GetOverhangMetrics(&ink))) {
                if (alignment == 2) dx = (ink.left - ink.right) * 0.5f;
                dy = (ink.top - ink.bottom) * 0.5f;
            }
        }
        s.target->PushAxisAlignedClip(D2D1::RectF(cx, cy, cx + cw, cy + ch),
                                      D2D1_ANTIALIAS_MODE_ALIASED);
        s.target->DrawTextLayout(D2D1::Point2F(x + dx, y + dy), layout.Get(), s.brush);
        s.target->PopAxisAlignedClip();
        return 1;
    }
    s.target->DrawText(s.text->data(), UINT32(textChars - 1), s.format->Get(),
                        D2D1::RectF(x, y, extent.width, extent.height), s.brush,
                        D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
    return 1;
}

static int drawText(void *context, const char *text, const char *family,
                    float size, float x, float y, uint32_t rgba) {
    return drawTextBox(context, text, family, size, x, y, 0, 0, 0, 0, 0, 0, -1, rgba);
}

static int drawPixels(void *context, const uint32_t *pixels, uint32_t w, uint32_t h) {
    if (!pixels || !w || !h || w > 4096 || h > 4096) return 0;
    auto &s = *static_cast<CanvasFrame *>(context);
    ComPtr<ID2D1Bitmap> bitmap;
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    if (FAILED(s.target->CreateBitmap(D2D1::SizeU(w, h), pixels, 4 * w, props,
                                      bitmap.GetAddressOf()))) return 0;
    s.target->DrawBitmap(bitmap.Get(), D2D1::RectF(0, 0, float(w), float(h)));
    return 1;
}

static const UICanvasPainterOps operations = {fillRect, fillCircle, fillPolygon, drawText, drawPixels, drawTextBox};

static HRESULT draw(UIWin32Canvas *c, ID2D1RenderTarget *target,
                    ComPtr<ID2D1SolidColorBrush> &brush,
                    UICanvasPaint paint, void *context) {
    if (!brush) {
        const HRESULT result = target->CreateSolidColorBrush(D2D1::ColorF(0x000000u),
                                                             brush.GetAddressOf());
        if (FAILED(result)) return result;
    }
    const auto extent = target->GetSize();
    CanvasFrame frame = {c->factory.Get(), c->write.Get(), target, brush.Get(),
                         &c->path, &c->points, &c->format, &c->text, c->font,
                         &c->fontSize};
    UICanvasPainter painter = {extent.width, extent.height, &frame, &operations};
    target->BeginDraw();
    c->inFrame = true;
    const int painted = paint(&painter, context);
    c->inFrame = false;
    const HRESULT result = target->EndDraw();
    return FAILED(result) ? result : painted ? S_OK : E_FAIL;
}

UIWin32Canvas *UIWin32Canvas_Create(void) {
    auto *c = new (std::nothrow) UIWin32Canvas;
    if (!c) return nullptr;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                 c->factory.GetAddressOf())) ||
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
    RECT client;
    if (!c || c->inFrame || !paint || !GetClientRect(window, &client) ||
        client.right <= 0 || client.bottom <= 0)
        return 0;
    const UINT dpi = GetDpiForWindow(window);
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
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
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
