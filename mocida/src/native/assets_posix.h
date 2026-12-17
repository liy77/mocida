#ifndef MOCIDA_ASSETS_POSIX_H
#define MOCIDA_ASSETS_POSIX_H

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Check the opened file, not a pathname that could have changed between
 * stat and open. Nonblocking open cannot hang on a named pipe. Project paths
 * have already been resolved to absolute local paths by the caller. */
static inline FILE *mocida_asset_open(const char *path, size_t limit, size_t *bytes) {
    if (!path || path[0] != '/') return NULL;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (uint64_t)st.st_size > limit) {
        close(fd);
        return NULL;
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
        return NULL;
    }
    if (bytes) *bytes = (size_t)st.st_size;
    return file;
}

enum { MOCIDA_ASSET_PNG = 1, MOCIDA_ASSET_JPEG = 2, MOCIDA_ASSET_FONT = 3 };

/* PNG/JPEG streams must terminate cleanly. Some native decoders otherwise
 * return a partial image when a save is still in progress. */
static inline int mocida_asset_ends(FILE *file, const unsigned char *end, size_t length) {
    unsigned char tail[12];
    if (length > sizeof(tail)) return 0;
    int matches = fseek(file, -(long)length, SEEK_END) == 0 &&
        fread(tail, 1, length, file) == length && !memcmp(tail, end, length);
    return fseek(file, 0, SEEK_SET) == 0 && matches;
}

static inline int mocida_asset_type(FILE *file) {
    const unsigned char png[] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    const unsigned char jpeg[] = {0xff, 0xd8, 0xff};
    const unsigned char iend[] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
    const unsigned char eoi[] = {0xff, 0xd9};
    const unsigned char ttf[] = {0x00, 0x01, 0x00, 0x00};
    unsigned char header[8];
    const size_t size = fread(header, 1, sizeof(header), file);
    if (fseek(file, 0, SEEK_SET) != 0 || size != sizeof(header)) return 0;
    if (!memcmp(header, png, sizeof(png)))
        return mocida_asset_ends(file, iend, sizeof(iend)) ? MOCIDA_ASSET_PNG : 0;
    if (!memcmp(header, jpeg, sizeof(jpeg)))
        return mocida_asset_ends(file, eoi, sizeof(eoi)) ? MOCIDA_ASSET_JPEG : 0;
    if (!memcmp(header, ttf, sizeof(ttf)) || !memcmp(header, "OTTO", 4)) return MOCIDA_ASSET_FONT;
    return 0;
}

typedef struct { double x, y, width, height; } MocidaAssetRect;

/* Both Unix hosts use the same DIP fit geometry. Clipping is done by the
 * native view, preserving the source alpha and target bounds. */
static inline MocidaAssetRect mocida_asset_rect(int32_t fit, double width, double height,
                                                double sourceWidth, double sourceHeight) {
    MocidaAssetRect rect = {0, 0, width, height};
    if (fit == UI_NATIVE_FIT_INTRINSIC || fit == UI_NATIVE_FIT_CENTER) {
        rect.width = sourceWidth;
        rect.height = sourceHeight;
    } else if (fit != UI_NATIVE_FIT_STRETCH) {
        const double sx = width / sourceWidth, sy = height / sourceHeight;
        const double scale = fit == UI_NATIVE_FIT_COVER ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
        rect.width = sourceWidth * scale;
        rect.height = sourceHeight * scale;
    }
    if (fit != UI_NATIVE_FIT_INTRINSIC) {
        rect.x = (width - rect.width) / 2;
        rect.y = (height - rect.height) / 2;
    }
    return rect;
}

#endif
