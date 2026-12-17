#ifndef MOCIDA_NATIVE_CANVAS_PAINTER_H
#define MOCIDA_NATIVE_CANVAS_PAINTER_H

#include "../platform.h"

#if defined(MOCIDA_NATIVE_APPKIT)
#import <AppKit/AppKit.h>
int mocida_canvas_appkit(CGContextRef ctx, double width, double height,
                         const UINativeView *view, const UINativeCanvasBinding *binding);
#endif
#if defined(MOCIDA_NATIVE_GTK)
#include <cairo.h>
int mocida_canvas_cairo(cairo_t *cr, double width, double height,
                       const UINativeView *view, const UINativeCanvasBinding *binding);
#endif
#endif
