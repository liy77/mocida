#include "platform.h"

/* The only public native entry points are always available, including
 * configurations built without a native host. They never initialize SDL. */
const char *UINative_Backend(void) {
#if defined(MOCIDA_NATIVE_WIN32)
    return "win32";
#elif defined(MOCIDA_NATIVE_APPKIT)
    return "appkit";
#elif defined(MOCIDA_NATIVE_GTK)
    return "gtk3";
#else
    return "none";
#endif
}

static int valid_utf8(const char *text) {
    const unsigned char *s = (const unsigned char *)text;
    if (!s) return 1; /* NULL is an empty label. */
    while (*s) {
        const unsigned char first = *s++;
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return 0;
        if ((first == 0xe0 && *s < 0xa0) || (first == 0xed && *s >= 0xa0) ||
            (first == 0xf0 && *s < 0x90) || (first == 0xf4 && *s >= 0x90))
            return 0;
        int n = first < 0xe0 ? 1 : (first < 0xf0 ? 2 : 3);
        while (n-- > 0) {
            if ((*s++ & 0xc0) != 0x80) return 0;
        }
    }
    return 1;
}

static int valid_view(const UINativeView *v) {
    if (!v || !v->controls || v->count < 1 || v->count > 1024 ||
        v->width < 1 || v->width > 32767 || v->height < 1 || v->height > 32767 ||
        v->minWidth < 0 || v->minWidth > v->width ||
        v->minHeight < 0 || v->minHeight > v->height ||
        (v->flags & ~(UI_NATIVE_DARK | UI_NATIVE_PROBE | UI_NATIVE_HIDDEN)) ||
        v->material < UI_NATIVE_MATERIAL_NONE || v->material > UI_NATIVE_MATERIAL_METAL ||
        !valid_utf8(v->title))
        return 0;

    for (int i = 0; i < v->count; ++i) {
        const UINativeControl *c = &v->controls[i];
        if (c->kind < UI_NATIVE_TEXT || c->kind > UI_NATIVE_INPUT ||
            c->x < 0 || c->x > 32767 || c->y < 0 || c->y > 32767 ||
            c->width < 1 || c->width > 32767 || c->height < 1 || c->height > 32767 ||
            c->fontSize < 0 || c->fontSize > 512 || !valid_utf8(c->text))
            return 0;
        if (c->kind == UI_NATIVE_SLIDER &&
            (c->minimum >= c->maximum || c->value < c->minimum || c->value > c->maximum))
            return 0;
    }
    return 1;
}

int UINative_Run(const UINativeView *view) {
    if (!valid_view(view)) return UI_NATIVE_INVALID;
#if defined(MOCIDA_NATIVE_WIN32) || defined(MOCIDA_NATIVE_APPKIT) || defined(MOCIDA_NATIVE_GTK)
    /* The public contract restricts Run to the application UI thread. */
    static int running;
    if (running) return UI_NATIVE_ERROR;
    running = 1;
    const int result = mocida_native_platform_run(view);
    running = 0;
    return result;
#else
    return UI_NATIVE_UNAVAILABLE;
#endif
}
