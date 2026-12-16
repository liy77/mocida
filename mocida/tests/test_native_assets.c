/* Exercises native image/font preflight, optional host, and hidden mounting. */
#include <uikit/native.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition)                                                    \
    do {                                                                      \
        if (!(condition)) {                                                    \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);    \
            return EXIT_FAILURE;                                              \
        }                                                                     \
    } while (0)

enum { LABEL, CONTAIN, COVER, STRETCH, CLOSE, COUNT };
typedef struct {
    int layouts;
    int events;
    int failed;
} Probe;

static void layout(void* data, int32_t width, int32_t height) {
    Probe* probe = data;
    probe->layouts++;
    if (width < 280 || height < 208) probe->failed = 1;
}

static int event(void* data, int32_t index, int32_t value, const char* text) {
    Probe* probe = data;
    (void)text;
    probe->events++;
    if (index != CLOSE || value != 1) probe->failed = 1;
    return 0;
}

int main(int argc, char** argv) {
    const char* alias = "Mocida Asset Probe Accent";
    REQUIRE(argc == 5); /* PNG, JPEG, plain text, scoped font */
    const int has_host = strcmp(UINative_Backend(), "none") != 0;
    int32_t width = -1, height = -1;
    REQUIRE(UINative_ImageSize(argv[1], &width, &height) == has_host);
    REQUIRE(width == (has_host ? 12 : 0) && height == (has_host ? 8 : 0));
    REQUIRE(UINative_ImageSize(argv[2], &width, &height) == has_host);
    REQUIRE(width == (has_host ? 7 : 0) && height == (has_host ? 5 : 0));
    REQUIRE(!UINative_ImageSize(argv[3], &width, &height));
    REQUIRE(width == 0 && height == 0);
    REQUIRE(!UINative_ImageSize("", &width, &height));
    REQUIRE(!UINative_ImageSize(argv[1], NULL, &height));
    REQUIRE(!UINative_ImageSize(argv[1], &width, &width));

    UINativeFont fonts[] = {{alias, argv[4]}, {alias, argv[4]}};
    UINativeControl controls[COUNT] = {
        [LABEL] = {.kind = UI_NATIVE_TEXT, .text = "Mocida Caf\303\251",
                   .x = 16, .y = 16, .width = 245, .height = 32,
                   .fontSize = 16, .bold = 1, .fontFamily = alias,
                   .italic = 1, .textColor = 0xff183b5cu},
        [CONTAIN] = {.kind = UI_NATIVE_IMAGE, .x = 16, .y = 56,
                     .width = 64, .height = 84, .assetPath = argv[1],
                     .imageFit = UI_NATIVE_FIT_CONTAIN},
        [COVER] = {.kind = UI_NATIVE_IMAGE, .x = 102, .y = 56,
                   .width = 64, .height = 84, .assetPath = argv[1],
                   .imageFit = UI_NATIVE_FIT_COVER},
        [STRETCH] = {.kind = UI_NATIVE_IMAGE, .x = 188, .y = 56,
                     .width = 64, .height = 84, .assetPath = argv[2],
                     .imageFit = UI_NATIVE_FIT_STRETCH},
        [CLOSE] = {.kind = UI_NATIVE_BUTTON, .text = "Done", .x = 16, .y = 152,
                   .width = 112, .height = 40},
    };
    Probe probe = {0};
    UINativeView view = {
        .title = "Mocida native resource probe", .width = 280, .height = 208,
        .minWidth = 280, .minHeight = 208, .flags = UI_NATIVE_PROBE,
        .controls = controls, .count = COUNT, .userData = &probe,
        .onEvent = event, .onLayout = layout, .fonts = fonts, .fontCount = 1,
    };

    REQUIRE(UINative_CheckAssets(&view) == has_host);
    REQUIRE(!UINative_CheckAssets(NULL));

    view.fontCount = 2;
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    view.fontCount = 17;
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    view.fontCount = 1;
    view.fonts = NULL;
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    view.fonts = fonts;
    fonts[0].family = "";
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    fonts[0].family = alias;
    fonts[0].path = NULL;
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    fonts[0].path = argv[4];
    controls[CONTAIN].imageFit = 99;
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    controls[CONTAIN].imageFit = UI_NATIVE_FIT_CONTAIN;
    controls[CONTAIN].assetPath = "";
    REQUIRE(UINative_Run(&view) == UI_NATIVE_INVALID);
    controls[CONTAIN].assetPath = argv[3];
    REQUIRE(!UINative_CheckAssets(&view));
    REQUIRE(UINative_Run(&view) == UI_NATIVE_UNAVAILABLE);
    controls[CONTAIN].assetPath = argv[1];
    fonts[0].path = argv[3];
    REQUIRE(!UINative_CheckAssets(&view));
    REQUIRE(UINative_Run(&view) == UI_NATIVE_UNAVAILABLE);
    fonts[0].path = argv[4];
    REQUIRE(probe.layouts == 0 && probe.events == 0);

    for (int i = 0; i < 2; i++) {
        int status = UINative_Run(&view);
        REQUIRE(status == (has_host ? UI_NATIVE_COMPLETE : UI_NATIVE_UNAVAILABLE));
        /* The alias is scoped to one Run, not an installed global family. */
        view.fontCount = 0;
        REQUIRE(!UINative_CheckAssets(&view));
        REQUIRE(UINative_Run(&view) == UI_NATIVE_UNAVAILABLE);
        view.fontCount = 1;
        REQUIRE(!probe.failed);
        REQUIRE(probe.layouts >= (has_host ? i + 1 : 0));
        REQUIRE(probe.events == (has_host ? i + 1 : 0));
    }
    if (!has_host) REQUIRE(probe.layouts == 0);
    printf("Native resource probe passed: backend=%s\n", UINative_Backend());
    return EXIT_SUCCESS;
}
