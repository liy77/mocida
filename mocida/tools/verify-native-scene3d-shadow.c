/* Compare two actual compositor PNG captures of native_scene3d_lighting.mui.
 * Only DirectionalLight.castsShadow should differ. No driver readback. */
#include <png.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned char *load_frame(png_image *frame, const char *path) {
    frame->version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(frame, path) ||
        frame->width != 480 || frame->height != 360) {
        png_image_free(frame);
        return NULL;
    }
    frame->format = PNG_FORMAT_RGB;
    unsigned char *data = malloc(PNG_IMAGE_SIZE(*frame));
    if (!data || !png_image_finish_read(frame, NULL, data, 0, NULL)) {
        free(data);
        png_image_free(frame);
        return NULL;
    }
    return data;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fputs("usage: verify-native-scene3d-shadow WITH_SHADOW.png WITHOUT_SHADOW.png\n", stderr);
        return 2;
    }
    png_image a = {0}, b = {0};
    unsigned char *shadow = load_frame(&a, argv[1]);
    unsigned char *lit = load_frame(&b, argv[2]);
    if (!shadow || !lit) {
        fputs("expected two readable 480x360 compositor captures\n", stderr);
        free(shadow);
        free(lit);
        png_image_free(&a);
        png_image_free(&b);
        return 1;
    }
    unsigned umbra = 0, viewport_changes = 0, outside_changes = 0;
    for (unsigned y = 0; y < 360; ++y) for (unsigned x = 0; x < 480; ++x) {
        unsigned i = (480 * y + x) * 3;
        const int dr = (int)lit[i] - shadow[i];
        const int dg = (int)lit[i + 1] - shadow[i + 1];
        const int db = (int)lit[i + 2] - shadow[i + 2];
        const int different = dr || dg || db;
        if (x >= 12 && x < 468 && y >= 52 && y < 292) {
            viewport_changes += different;
            umbra += dr >= 30 && dg >= 30 && db >= 30;
        } else {
            outside_changes += different;
        }
    }
    printf("darkened receiver pixels=%u changed scene pixels=%u changed UI pixels=%u\n",
           umbra, viewport_changes, outside_changes);
    free(shadow);
    free(lit);
    png_image_free(&a);
    png_image_free(&b);
    return umbra < 150 || outside_changes != 0;
}
