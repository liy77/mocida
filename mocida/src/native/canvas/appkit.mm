/* Flipped AppKit drawRect context: logical top-left points, UIKit-free. */
#include "painter.h"

#include <cmath>
#include <cstring>

static void color(CGContextRef ctx, uint32_t rgba) {
    CGContextSetRGBFillColor(ctx, (rgba >> 24) / 255.0, ((rgba >> 16) & 255) / 255.0,
                            ((rgba >> 8) & 255) / 255.0, (rgba & 255) / 255.0);
}

static int rect(void *ctx, float x, float y, float w, float h, uint32_t c) {
    if (!(w > 0 && h > 0 && std::isfinite(x) && std::isfinite(y) &&
          std::isfinite(x + w) && std::isfinite(y + h))) return 0;
    auto gc = static_cast<CGContextRef>(ctx);
    color(gc, c);
    CGContextFillRect(gc, CGRectMake(x, y, w, h));
    return 1;
}

static int circle(void *ctx, float x, float y, float r, uint32_t c) {
    if (!(r > 0 && std::isfinite(x + r) && std::isfinite(x - r) &&
          std::isfinite(y + r) && std::isfinite(y - r))) return 0;
    auto gc = static_cast<CGContextRef>(ctx);
    color(gc, c);
    CGContextFillEllipseInRect(gc, CGRectMake(x - r, y - r, 2.0 * r, 2.0 * r));
    return 1;
}

static int polygon(void *ctx, const UICanvasPoint *points, size_t count, uint32_t c) {
    if (!points || count < 3 || count > 65535) return 0;
    for (size_t i = 0; i < count; ++i)
        if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) return 0;
    auto gc = static_cast<CGContextRef>(ctx);
    color(gc, c);
    CGContextBeginPath(gc);
    CGContextMoveToPoint(gc, points[0].x, points[0].y);
    for (size_t i = 1; i < count; ++i) CGContextAddLineToPoint(gc, points[i].x, points[i].y);
    CGContextClosePath(gc);
    CGContextFillPath(gc);
    return 1;
}

static int text(void *, const char *line, const char *family, float size,
                float x, float y, uint32_t c) {
    if (!line || !*line || !family || !*family || !(size > 0 && size <= 512) ||
        !std::isfinite(x) || !std::isfinite(y) || std::strlen(line) > 65535 ||
        std::strlen(family) >= 128 || std::strpbrk(line, "\n\r")) return 0;
    NSString *s = [NSString stringWithUTF8String:line];
    NSString *name = [NSString stringWithUTF8String:family];
    if (!s || !name) return 0;
    NSFont *font = [NSFont fontWithName:name size:size] ?: [NSFont systemFontOfSize:size];
    NSColor *ink = [NSColor colorWithSRGBRed:(c >> 24) / 255.0 green:((c >> 16) & 255) / 255.0
                                       blue:((c >> 8) & 255) / 255.0 alpha:(c & 255) / 255.0];
    [s drawAtPoint:NSMakePoint(x, y) withAttributes:@{
        NSFontAttributeName: font, NSForegroundColorAttributeName: ink }];
    return 1;
}

static int draw_pixels(void *ctx, const uint32_t *pixels, uint32_t w, uint32_t h) {
    if (!pixels || !w || !h || w > 4096 || h > 4096) return 0;
    auto gc = static_cast<CGContextRef>(ctx);
    CFDataRef data = CFDataCreate(NULL, reinterpret_cast<const UInt8 *>(pixels), (CFIndex)w * h * 4);
    if (!data) return 0;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef image = provider && space ? CGImageCreate(w, h, 8, 32, w * 4, space,
        static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst),
        provider, NULL, false, kCGRenderingIntentDefault) : NULL;
    if (space) CGColorSpaceRelease(space);
    if (provider) CGDataProviderRelease(provider);
    CFRelease(data);
    if (!image) return 0;
    CGContextSaveGState(gc);
    CGContextTranslateCTM(gc, 0, h);
    CGContextScaleCTM(gc, 1, -1);
    CGContextDrawImage(gc, CGRectMake(0, 0, w, h), image);
    CGContextRestoreGState(gc);
    CGImageRelease(image);
    return 1;
}

int mocida_canvas_appkit(CGContextRef ctx, double width, double height,
                         const UINativeView *view, const UINativeCanvasBinding *binding) {
    if (!ctx || !(width > 0 && height > 0)) return 0;
    static const UICanvasPainterOps ops = {rect, circle, polygon, text, draw_pixels, NULL};
    const UICanvasPainter p = {(float)width, (float)height, ctx, &ops};
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, CGRectMake(0, 0, width, height));
    const int ok = mocida_native_canvas_paint(&p, view, binding);
    CGContextRestoreGState(ctx);
    return ok;
}
