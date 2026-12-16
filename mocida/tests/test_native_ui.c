/* Public native ABI smoke. This test never shows a window and needs no SDL.
 * In CI set MOCIDA_EXPECT_BACKEND to catch an accidental build of the stub. */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS /* getenv: read-only test process, no concurrent environment updates */
#endif
#include <uikit/native.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
            return EXIT_FAILURE;                                              \
        }                                                                     \
    } while (0)

enum { LABEL,
       NAME,
       SNAP,
       LEVEL,
       APPLY,
       CANCEL,
       CONTROL_COUNT };

typedef struct {
    UINativeControl* controls;
    const UINativeView* view;
    int layouts, events, errors, polls;
} Probe;

static void layout(void* data, int32_t width, int32_t height) {
    Probe* probe = (Probe*)data;
    probe->layouts++;
    if (width <= 0 || height <= 0) {
        probe->errors++;
        return;
    }
    probe->controls[LABEL].width = width > 40 ? width - 40 : 1;
}

static int activate(void* data, int32_t index, int32_t value, const char* text) {
    Probe* probe = (Probe*)data;
    (void)text;
    probe->events++;
    if (index != APPLY || value != 1) probe->errors++;
    /* Re-entrant calls must fail, not dispatch another view or callback. */
    if (probe->events == 1 && UINative_Run(probe->view) != UI_NATIVE_ERROR) probe->errors++;
    probe->controls[LABEL].text = "Saved";
    return 0; /* Probe mode must close the view without help from the callback. */
}

static int stop_after_tick(void* data) {
    Probe* probe = (Probe*)data;
    probe->polls++;
    return 1;
}

static int check_invalid(UINativeView view) {
    const UINativeView valid = view;
    const UINativeControl original = view.controls[LEVEL];

    CHECK(UINative_Run(NULL) == UI_NATIVE_INVALID);
#define INVALID_VIEW(field, replacement)                 \
    do {                                                 \
        view = valid;                                    \
        view.field = (replacement);                      \
        CHECK(UINative_Run(&view) == UI_NATIVE_INVALID); \
    } while (0)
    INVALID_VIEW(width, 0);
    INVALID_VIEW(height, -1);
    INVALID_VIEW(width, 32768);
    INVALID_VIEW(minWidth, 321);
    INVALID_VIEW(minHeight, -1);
    INVALID_VIEW(title, "\xc0\x80"); /* overlong UTF-8 */
    INVALID_VIEW(count, 0);
    INVALID_VIEW(count, -1);
    INVALID_VIEW(count, 1025);
    INVALID_VIEW(controls, NULL);
    INVALID_VIEW(flags, UI_NATIVE_PROBE | (1 << 28));
    INVALID_VIEW(material, 99);
#undef INVALID_VIEW

    view = valid;
#define INVALID_CONTROL(field, replacement)              \
    do {                                                 \
        view.controls[LEVEL] = original;                 \
        view.controls[LEVEL].field = (replacement);      \
        CHECK(UINative_Run(&view) == UI_NATIVE_INVALID); \
    } while (0)
    INVALID_CONTROL(kind, 99);
    INVALID_CONTROL(x, -1);
    INVALID_CONTROL(y, 32768);
    INVALID_CONTROL(width, 0);
    INVALID_CONTROL(height, 32768);
    INVALID_CONTROL(fontSize, -1);
    INVALID_CONTROL(fontSize, 513);
    INVALID_CONTROL(text, "\xed\xa0\x80"); /* UTF-16 surrogate */
    INVALID_CONTROL(text, "\xf0\x9f");     /* truncated UTF-8 */
    INVALID_CONTROL(minimum, 100);
    INVALID_CONTROL(minimum, 101);
    INVALID_CONTROL(value, 101);
    INVALID_CONTROL(value, -1);
#undef INVALID_CONTROL
    view.controls[LEVEL] = original;
    return EXIT_SUCCESS;
}

int main(void) {
    const char* expected = getenv("MOCIDA_EXPECT_BACKEND");
    const char* backend = UINative_Backend();
    CHECK(backend && *backend);
    if (expected && *expected && strcmp(expected, backend) != 0) {
        fprintf(stderr, "Expected native backend %s, got %s\n", expected, backend);
        return EXIT_FAILURE;
    }

    UINativeControl controls[] = {
        { UI_NATIVE_TEXT, "Caf\303\251", 20, 12, 280, 26, 0, 0, 0, 16, 1 },
        { UI_NATIVE_INPUT, "Project", 20, 44, 280, 40, 0, 0, 0, 0, 0 },
        { UI_NATIVE_TOGGLE, "Snap", 20, 90, 120, 32, 1, 0, 1, 0, 0 },
        { UI_NATIVE_SLIDER, "", 20, 128, 280, 40, 68, 0, 100, 0, 0 },
        { UI_NATIVE_BUTTON, "Apply", 20, 174, 124, 40, 0, 0, 0, 0, 0 },
        { UI_NATIVE_BUTTON, "Cancel", 160, 174, 124, 40, 0, 0, 0, 0, 0 },
    };
    Probe probe = { controls, NULL, 0, 0, 0, 0 };
    UINativeView view = { "Mocida native probe", 320, 240, 300, 220, UI_NATIVE_PROBE,
                          UI_NATIVE_MATERIAL_NONE, controls, CONTROL_COUNT, &probe, activate, layout, NULL };
    probe.view = &view;
    CHECK(sizeof(controls) / sizeof(controls[0]) == CONTROL_COUNT);
    CHECK(check_invalid(view) == EXIT_SUCCESS);
    CHECK(probe.layouts == 0 && probe.events == 0);

    const int materials[] = { UI_NATIVE_MATERIAL_NONE, UI_NATIVE_MATERIAL_GLASS, UI_NATIVE_MATERIAL_METAL };
    for (size_t i = 0; i < sizeof(materials) / sizeof(materials[0]); ++i) {
        probe.layouts = probe.events = probe.errors = 0;
        controls[LABEL].text = "Caf\303\251";
        view.material = materials[i];
        view.flags = UI_NATIVE_PROBE | (i == 1 ? UI_NATIVE_DARK : 0);
        int status = UINative_Run(&view);
        if (strcmp(backend, "none") == 0) {
            CHECK(status == UI_NATIVE_UNAVAILABLE);
            CHECK(probe.layouts == 0 && probe.events == 0);
        } else {
            CHECK(status == UI_NATIVE_COMPLETE);
            CHECK(probe.layouts >= 1 && probe.events == 1 && probe.errors == 0);
            CHECK(strcmp(controls[LABEL].text, "Saved") == 0);
        }
    }
    /* Exercise the actual host loop separately from the synchronous button probe.
     * A hidden view must pump the file watcher and honor its close request. */
    if (strcmp(backend, "none") != 0) {
        probe.layouts = probe.events = probe.errors = 0;
        view.flags = UI_NATIVE_HIDDEN;
        view.onPoll = stop_after_tick;
        CHECK(UINative_Run(&view) == UI_NATIVE_COMPLETE);
        CHECK(probe.polls == 1 && probe.layouts >= 1);
        CHECK(probe.events == 0 && probe.errors == 0);
    }
    printf("Mocida native probe passed: backend=%s\n", backend);
    return EXIT_SUCCESS;
}
