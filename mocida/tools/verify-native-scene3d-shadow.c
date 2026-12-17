/* Compare actual compositor PNG captures rather than native GPU readbacks.
 * Shadow pair: only DirectionalLight.castsShadow changes.
 * --lit-texture pair: only the imported OBJ normals are inverted. */
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    const int texture = argc == 4 && !strcmp(argv[1], "--lit-texture");
    if (argc != 3 && !texture) {
        fputs("usage: verify-native-scene3d-shadow [--lit-texture] FIRST.png SECOND.png\n", stderr);
        return 2;
    }
    png_image a = {0}, b = {0};
    unsigned char *shadow = load_frame(&a, argv[1 + texture]);
    unsigned char *lit = load_frame(&b, argv[2 + texture]);
    if (!shadow || !lit) {
        fputs("expected two readable 480x360 compositor captures\n", stderr);
        free(shadow);
        free(lit);
        png_image_free(&a);
        png_image_free(&b);
        return 1;
    }
    unsigned umbra = 0, viewport_changes = 0, outside_changes = 0, brightened = 0;
    for (unsigned y = 0; y < 360; ++y) for (unsigned x = 0; x < 480; ++x) {
        unsigned i = (480 * y + x) * 3;
        const int dr = (int)lit[i] - shadow[i];
        const int dg = (int)lit[i + 1] - shadow[i + 1];
        const int db = (int)lit[i + 2] - shadow[i + 2];
        const int different = dr || dg || db;
        if (x >= 12 && x < 468 && y >= 52 && y < 292) {
            viewport_changes += different;
            umbra += dr >= 30 && dg >= 30 && db >= 30;
            if (x >= 184 && x < 303 && y >= 120 && y < 222)
                brightened += dr <= 2 && dg <= 2 && db <= 2 && (dr + dg + db) < -80;
        } else {
            outside_changes += different;
        }
    }
    int pattern = 1;
    if (texture) {
        /* All four albedo quadrants remain visible while their light changes.
         * The adjacent untextured, lit cube must not change with OBJ normals. */
        const unsigned char *pink = shadow + (142 * 480 + 205) * 3;
        const unsigned char *yellow = shadow + (142 * 480 + 272) * 3;
        const unsigned char *blue = shadow + (198 * 480 + 205) * 3;
        const unsigned char *cyan = shadow + (198 * 480 + 272) * 3;
        const unsigned cube = (156 * 480 + 143) * 3;
        pattern = pink[0] > pink[1] + 40 && pink[2] > pink[1] + 25 &&
                  yellow[0] > yellow[2] + 80 && yellow[1] > yellow[2] + 70 &&
                  blue[2] > blue[0] + 60 &&
                  cyan[1] > cyan[0] + 60 && cyan[2] > cyan[0] + 60 &&
                  !memcmp(shadow + cube, lit + cube, 3);
        printf("brightened texture pixels=%u retained four-color pattern=%d changed UI pixels=%u\n",
               brightened, pattern, outside_changes);
    } else {
        printf("darkened receiver pixels=%u changed scene pixels=%u changed UI pixels=%u\n",
               umbra, viewport_changes, outside_changes);
    }
    free(shadow);
    free(lit);
    png_image_free(&a);
    png_image_free(&b);
    return (texture ? (brightened < 1000 || !pattern) : umbra < 150) || outside_changes != 0;
}
