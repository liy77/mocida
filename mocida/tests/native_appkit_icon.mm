#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <uikit/native.h>

static int clicked(void *data, int32_t index, int32_t value, const char *text) {
    (void)text;
    int *count = (int *)data;
    if (index == 2 && value == 1) ++*count;
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    @autoreleasepool {
        if (@available(macOS 11.0, *)) {
            int events = 0;
            UINativeControl c[3] = {
                {.kind = UI_NATIVE_ICON, .x = 18, .y = 12, .width = 80, .height = 80,
                 .assetPath = "play.fill", .value = 1, .minimum = 12,
                 .imageFit = UI_NATIVE_FIT_CONTAIN, .textColor = 0xff28c878},
                {.kind = UI_NATIVE_ICON, .x = 114, .y = 12, .width = 80, .height = 80,
                 .assetPath = argv[1], .minimum = 8, .maximum = 1,
                 .imageFit = UI_NATIVE_FIT_CONTAIN, .textColor = 0x80a0f0f0},
                {.kind = UI_NATIVE_BUTTON, .x = 18, .y = 106, .width = 120,
                 .height = 36, .text = "Activate"}
            };
            UINativeView view = {.title = "Mocida AppKit icons", .width = 244, .height = 160,
                .controls = c, .count = 3, .flags = UI_NATIVE_PROBE, .onEvent = clicked,
                .userData = &events};
            if (!UINative_CheckAssets(&view)) return 2;
            c[0].assetPath = "mocida.invalid.unregistered.sf.symbol";
            if (UINative_CheckAssets(&view)) return 3;
            c[0].assetPath = "play.fill";
            if (UINative_Run(&view) != UI_NATIVE_COMPLETE || events != 1) return 4;
            puts("AppKit Icon: system SF symbol and tinted ImageIO asset plus native activation");
        } else {
            return 77;
        }
    }
    return 0;
}
