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
       PROGRESS,
       CHECKBOX,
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
    probe->controls[PROGRESS].value = 75;
    probe->controls[CHECKBOX].value = 1;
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
    view.controls[PROGRESS].value = 101;
    CHECK(UINative_Run(&view) == UI_NATIVE_INVALID);
    view.controls[PROGRESS].value = 25;
    view.controls[CHECKBOX].value = -1;
    CHECK(UINative_Run(&view) == UI_NATIVE_INVALID);
    view.controls[CHECKBOX].value = 0;
    return EXIT_SUCCESS;
}

static int activate_nested(void *data, int32_t index, int32_t value, const char *text) {
    int *events = data;
    (void)text;
    if (index != 2 || value != 1) *events = -100;
    else (*events)++;
    return 0;
}

static int check_scroll_tree(const char *backend) {
    UINativeControl controls[3] = {
        { .kind = UI_NATIVE_SCROLL, .x = 12, .y = 12, .width = 244, .height = 108 },
        { .kind = UI_NATIVE_SCROLL, .y = 150, .width = 200, .height = 98,
          .value = UI_NATIVE_SCROLL_BOTH, .minimum = 320 },
        { .kind = UI_NATIVE_BUTTON, .text = "Nested action", .x = 210, .y = 135,
          .width = 110, .height = 36 },
    };
    const UINativeContainerInfo tree[3] = {
        { .parent = -1, .contentHeight = 248 },
        { .parent = 0, .contentHeight = 171 },
        { .parent = 1 },
    };
    int events = 0;
    const UINativeView view = {
        .title = "Mocida nested scroll probe", .width = 270, .height = 135, .flags = UI_NATIVE_PROBE,
        .controls = controls, .count = 3, .userData = &events, .onEvent = activate_nested,
    };
    controls[1].value = 4;
    CHECK(UINative_RunTree(&view, tree) == UI_NATIVE_INVALID && events == 0);
    controls[1].value = UI_NATIVE_SCROLL_HORIZONTAL;
    CHECK(UINative_RunTree(&view, tree) == UI_NATIVE_INVALID && events == 0);
    controls[1].value = UI_NATIVE_SCROLL_BOTH;
    const int present = strcmp(backend, "none") != 0;
    CHECK(UINative_RunTree(&view, tree) == (present ? UI_NATIVE_COMPLETE : UI_NATIVE_UNAVAILABLE));
    CHECK(events == present);
    return EXIT_SUCCESS;
}


typedef struct {
    UINativeControl *tab;
    UINativeContainerInfo *info;
    int events, invalid;
} DynamicProbe;

static int update_tabs(void *data, int32_t index, int32_t value, const char *text) {
    DynamicProbe *p = data;
    static const char *const extra[] = {"Overview", "History", "Archive"};
    (void)text;
    if (index != 1 || value != 1) p->events = -100;
    else p->events++;
    p->info->items = extra;
    p->info->itemCount = 3;
    p->tab->maximum = p->invalid ? 99 : 2;
    p->tab->value = 2;
    return 0;
}

static int check_dynamic_tabs(const char *backend) {
    static const char *const initial[] = {"Overview", "History"};
    UINativeControl controls[2] = {
        { .kind = UI_NATIVE_TABS_DYNAMIC, .x = 16, .y = 14, .width = 384, .height = 56, .maximum = 1 },
        { .kind = UI_NATIVE_BUTTON, .text = "Load archive", .x = 16, .y = 82,
          .width = 128, .height = 36 },
    };
    UINativeContainerInfo tree[2] = {
        { .parent = -1, .items = initial, .itemCount = 2 }, { .parent = -1 },
    };
    DynamicProbe p = { .tab = &controls[0], .info = &tree[0] };
    const UINativeView view = {
        .title = "Mocida dynamic tabs probe", .width = 416, .height = 134, .flags = UI_NATIVE_PROBE,
        .controls = controls, .count = 2, .userData = &p, .onEvent = update_tabs,
    };
    const int present = strcmp(backend, "none") != 0;
    CHECK(UINative_RunTree(&view, tree) == (present ? UI_NATIVE_COMPLETE : UI_NATIVE_UNAVAILABLE));
    CHECK(p.events == present);
    if (present) {
        CHECK(controls[0].value == 2 && tree[0].itemCount == 3);
        p.invalid = 1;
        p.events = 0;
        CHECK(UINative_RunTree(&view, tree) == UI_NATIVE_ERROR);
        CHECK(p.events == 1);
    }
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
        { .kind = UI_NATIVE_TEXT, .text = "Caf\303\251", .x = 20, .y = 12,
          .width = 280, .height = 26, .fontSize = 16, .bold = 1 },
        { .kind = UI_NATIVE_INPUT, .text = "Project", .x = 20, .y = 44,
          .width = 280, .height = 40 },
        { .kind = UI_NATIVE_TOGGLE, .text = "Snap", .x = 20, .y = 90,
          .width = 120, .height = 32, .value = 1, .maximum = 1 },
        { .kind = UI_NATIVE_SLIDER, .text = "", .x = 20, .y = 128,
          .width = 280, .height = 40, .value = 68, .maximum = 100 },
        { .kind = UI_NATIVE_BUTTON, .text = "Apply", .x = 20, .y = 174,
          .width = 124, .height = 40 },
        { .kind = UI_NATIVE_BUTTON, .text = "Cancel", .x = 160, .y = 174,
          .width = 124, .height = 40 },
        { .kind = UI_NATIVE_PROGRESS, .x = 20, .y = 222, .width = 280, .height = 8,
          .value = 25, .minimum = 0, .maximum = 100 },
        { .kind = UI_NATIVE_CHECKBOX, .text = "Include assets", .x = 20, .y = 238,
          .width = 280, .height = 30, .maximum = 1 },
    };
    Probe probe = { controls, NULL, 0, 0, 0, 0 };
    UINativeView view = {
        .title = "Mocida native probe", .width = 320, .height = 284,
        .minWidth = 300, .minHeight = 280, .flags = UI_NATIVE_PROBE,
        .controls = controls, .count = CONTROL_COUNT, .userData = &probe,
        .onEvent = activate, .onLayout = layout,
    };
    probe.view = &view;
    CHECK(sizeof(controls) / sizeof(controls[0]) == CONTROL_COUNT);
    CHECK(check_invalid(view) == EXIT_SUCCESS);
    CHECK(probe.layouts == 0 && probe.events == 0);

    const int materials[] = { UI_NATIVE_MATERIAL_NONE, UI_NATIVE_MATERIAL_GLASS, UI_NATIVE_MATERIAL_METAL };
    for (size_t i = 0; i < sizeof(materials) / sizeof(materials[0]); ++i) {
        probe.layouts = probe.events = probe.errors = 0;
        controls[LABEL].text = "Caf\303\251";
        controls[PROGRESS].value = 25;
        controls[CHECKBOX].value = 0;
        view.material = materials[i];
        view.flags = UI_NATIVE_PROBE | (i == 1 ? UI_NATIVE_DARK : 0);
        if (view.material == UI_NATIVE_MATERIAL_GLASS) view.flags |= UI_NATIVE_HOST_COMPOSITED;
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
    CHECK(check_scroll_tree(backend) == EXIT_SUCCESS);
    CHECK(check_dynamic_tabs(backend) == EXIT_SUCCESS);
    printf("Mocida native probe passed: backend=%s\n", backend);
    return EXIT_SUCCESS;
}
