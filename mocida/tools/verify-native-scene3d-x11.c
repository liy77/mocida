/* Test the ordinary, visible native_scene3d.mui app on a private X11 display.
 * A successful hidden swapchain submission alone does not prove composition. */
#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void pause_for_frame(void) {
    struct timespec delay = {0, 100000000};
    nanosleep(&delay, NULL);
}

static unsigned component(unsigned long pixel, unsigned long mask) {
    if (!mask) return 0;
    while (!(mask & 1)) {
        mask >>= 1;
        pixel >>= 1;
    }
    return ((pixel & mask) * 255 + mask / 2) / mask;
}

static Window find_demo(Display *display, Window root) {
    Window root_return, parent, *children = NULL, result = 0;
    unsigned count;
    if (!XQueryTree(display, root, &root_return, &parent, &children, &count)) return 0;
    for (unsigned i = 0; !result && i < count; ++i) {
        XWindowAttributes attr;
        char *title = NULL;
        if (XGetWindowAttributes(display, children[i], &attr) && attr.map_state == IsViewable &&
            XFetchName(display, children[i], &title) && title && !strcmp(title, "Mocida - Native Scene"))
            result = children[i];
        if (title) XFree(title);
        if (!result) result = find_demo(display, children[i]);
    }
    if (children) XFree(children);
    return result;
}

static int rendered(Display *display, Window root, Window window, int width, int height) {
    XWindowAttributes attrs;
    int x, y;
    Window ignored;
    if (!XGetWindowAttributes(display, window, &attrs) || attrs.width != width || attrs.height != height ||
        !XTranslateCoordinates(display, window, root, 0, 0, &x, &y, &ignored))
        return 0;
    XImage *image = XGetImage(display, root, x, y, width, height, AllPlanes, ZPixmap);
    if (!image) return 0;
    int red = 0, green = 0, blue = 0, clear = 0, button = 0;
    for (int py = 0; py < height; ++py) {
        for (int px = 0; px < width; ++px) {
            const unsigned long p = XGetPixel(image, px, py);
            const unsigned r = component(p, image->red_mask);
            const unsigned g = component(p, image->green_mask);
            const unsigned b = component(p, image->blue_mask);
            if (px >= 14 && px < width - 14 && py >= 54 && py < 290) {
                red += r > 140 && g < 112 && b < 100;
                green += g > 130 && r < 100 && b > 70 && b < 200;
                blue += b > 150 && r < 100 && g > 34 && g < 150;
                clear += r == 16 && g == 24 && b == 40;
            }
            if (py >= 308 && py < 330) button += b > 150 && r < 155 && g < 170;
        }
    }
    XDestroyImage(image);
    if (red < 400 || green < 120 || blue < 400 || clear < 1200 || button < 400) return 0;
    printf("visible %dx%d: red=%d green=%d blue=%d clear=%d native-button=%d\n",
           width, height, red, green, blue, clear, button);
    return 1;
}

int main(void) {
    Display *display = XOpenDisplay(NULL);
    if (!display) {
        fputs("no private X11 display\n", stderr);
        return 1;
    }
    const Window root = DefaultRootWindow(display);
    Window window = 0;
    for (int i = 0; i < 60; ++i) {
        window = find_demo(display, root);
        if (window && rendered(display, root, window, 480, 360)) break;
        window = 0;
        pause_for_frame();
    }
    if (!window) {
        fputs("initial frame does not contain both the Vulkan scene and GTK button\n", stderr);
        XCloseDisplay(display);
        return 1;
    }
    XResizeWindow(display, window, 365, 370);
    XSync(display, False);
    for (int i = 0; i < 60; ++i) {
        if (rendered(display, root, window, 365, 370)) {
            XCloseDisplay(display);
            return 0;
        }
        pause_for_frame();
    }
    fputs("resized frame does not contain both the Vulkan scene and GTK button\n", stderr);
    XCloseDisplay(display);
    return 1;
}
