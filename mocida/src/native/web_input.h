#ifndef MOCIDA_NATIVE_WEB_INPUT_H
#define MOCIDA_NATIVE_WEB_INPUT_H
#include <string.h>

/* Native browser embeds accept ordinary web URLs only, never local files,
 * external application protocols or credentials in the URI authority. */
static inline int mocida_native_web_url(const char *url) {
    if (!url || !*url) return 0;
    if (!strcmp(url, "about:blank")) return 1;
    const char *authority = !strncmp(url, "https://", 8) ? url + 8
                          : !strncmp(url, "http://", 7) ? url + 7 : NULL;
    if (!authority || !*authority || strchr("/?#", *authority)) return 0;
    int host = 1;
    for (const unsigned char *p = (const unsigned char *)authority; *p; ++p) {
        if ((size_t)((const char *)p - url) >= 16384 || *p <= 0x20 || *p == 0x7f || *p == '\\')
            return 0;
        if (*p == '/' || *p == '?' || *p == '#') host = 0;
        else if (host && *p == '@') return 0;
    }
    return 1;
}

typedef void (*MocidaWebViewResult)(void *data, int status, const char *title);

#endif
