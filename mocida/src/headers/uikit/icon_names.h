#ifndef MOCIDA_ICON_NAMES_H
#define MOCIDA_ICON_NAMES_H

/* One alias table for SDL plus native MUI forms. A mapping identifies an
 * app-owned resource; it does not imply that the image is bundled here. */
static inline const char *mocida_icon_builtin(const char *symbol) {
    static const struct { const char *name, *key; } map[] = {
        {"play.fill", "icons/play.png"}, {"play", "icons/play.png"},
        {"folder.fill", "icons/folder.png"}, {"folder", "icons/folder.png"},
        {"terminal", "icons/terminal.png"}, {"terminal.fill", "icons/terminal.png"},
        {"apple.terminal", "icons/terminal.png"},
        {"arrow.triangle.2.circlepath", "icons/update.png"}, {"arrow.clockwise", "icons/update.png"},
        {"arrow.trianglehead.2.clockwise.rotate.90", "icons/update.png"},
        {"rectangle.split.2x1", "icons/split.png"}, {"square.split.2x1", "icons/split.png"},
        {"chevron.left.forwardslash.chevron.right", "icons/code.png"}, {"curlybraces", "icons/code.png"},
        {"chevron.left.slash.chevron.right", "icons/code.png"},
        {"ant.fill", "icons/bug.png"}, {"ant", "icons/bug.png"}, {"ladybug", "icons/bug.png"},
        {"ladybug.fill", "icons/bug.png"}, {"bug", "icons/bug.png"}, {"bug.fill", "icons/bug.png"},
    };
    if (!symbol) return (const char *)0;
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; ++i) {
        const char *key = map[i].name;
        const char *p = symbol;
        while (*key) {
            char c = *p;
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (*key != c) break;
            ++p;
            ++key;
        }
        if (!*key && !*p) return map[i].key;
    }
    return (const char *)0;
}
#endif
