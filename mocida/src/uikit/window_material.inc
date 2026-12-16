/* Shared clip geometry for Liquid Glass refraction, material tint, and grain.
 * Window's low-level SDL layer includes this after the shape primitives.
 * A fixed tessellation bounds CPU/stack use even for a HiDPI window; the GPU
 * interpolates color and UVs. No extra mask target or custom blend required. */
#include <uikit/material.h>

enum { MATERIAL_X = 24, MATERIAL_CAP = 12, MATERIAL_Y = 2 * MATERIAL_CAP + 6 };

static int DrawSurfaceMesh(SDL_Renderer* r, SDL_FRect rect, float radius,
                           SDL_Texture* tex, float refraction,
                           int material, UIColor color,
                           const SDL_FColor* gradient, int mode) {
    if (!r || !(rect.w > 0.0f) || !(rect.h > 0.0f) || !(color.a > 0.0f)) return 0;
    const float rad = SDL_clamp(radius, 0.0f, SDL_min(rect.w, rect.h) * 0.5f);
    // SDL's software renderer turns adjacent textured quads into integer
    // blits. Snap their shared edges once to avoid one-pixel gaps between
    // rows. Keep fractional positions on hardware and untextured surfaces.
    const char* driver = tex ? SDL_GetRendererName(r) : NULL;
    const int snap = driver && SDL_strcmp(driver, "software") == 0;
    const float lens = UIMaterial_Unit(refraction);
    const float alpha = UIMaterial_Unit(color.a);
    const int curved = rad > 0.5f;
    const int cols = gradient ? 1 : tex ? (lens > 0.0f ? 8 : 1)
                         : (material == UIMATERIAL_LIQUID_METAL ? MATERIAL_X : 8);
    const int cap = rad > 48.0f ? MATERIAL_CAP : MATERIAL_CAP / 2;
    const int mid = rect.h <= 2.0f * rad ? 0 : (cols == 1 ? 1 : 6);
    const int rows = curved ? 2 * cap + mid : (cols == 1 ? 1 : 10);
    SDL_Vertex vertices[(MATERIAL_X + 1) * (MATERIAL_Y + 1)];
    int indices[MATERIAL_X * MATERIAL_Y * 6];
    int count = 0, n = 0;
    const uint32_t tint = ((uint32_t)(color.r & 255) << 16)
                        | ((uint32_t)(color.g & 255) << 8) | (uint32_t)(color.b & 255);

    for (int j = 0; j <= rows; ++j) {
        float py = rect.h * (float)j / (float)rows;
        float inset = 0.0f;
        if (curved) {
            const int step = SDL_min(j, rows - j);
            if (step <= cap) {
                /* 7.5 degrees on large curves, 15 on small ones. */
                static const float arc[MATERIAL_CAP + 1] = {
                    0.0f, 0.130526f, 0.258819f, 0.382683f, 0.5f, 0.608761f,
                    0.707107f, 0.793353f, 0.866025f, 0.923880f, 0.965926f, 0.991445f, 1.0f
                };
                const int k = step * (MATERIAL_CAP / cap);
                py = rad * (1.0f - arc[MATERIAL_CAP - k]);
                inset = rad * (1.0f - arc[k]);
                if (j > rows / 2) py = rect.h - py;
            } else {
                py = rad + (rect.h - 2.0f * rad) * (float)(j - cap) / (float)mid;
            }
        }
        const float v = UIMaterial_Unit(py / rect.h);
        for (int i = 0; i <= cols; ++i) {
            const float px = inset + (rect.w - 2.0f * inset) * (float)i / (float)cols;
            const float u = UIMaterial_Unit(px / rect.w);
            SDL_Vertex* vert = &vertices[n];
            vert->position = (SDL_FPoint){ rect.x + px, rect.y + py };
            if (snap) {
                vert->position.x = SDL_roundf(vert->position.x);
                vert->position.y = SDL_roundf(vert->position.y);
            }
            if (gradient) {
                /* A linear gradient needs only the two boundary vertices per
                 * row. The previous gradient quad always cut square corners. */
                const float t = mode == 1 ? u : mode == 2 ? 0.5f * (u + v)
                              : mode == 3 ? 0.5f * (u + 1.0f - v) : v;
                const SDL_FColor a = gradient[0], b = gradient[1];
                vert->tex_coord = (SDL_FPoint){ 0.0f, 0.0f };
                vert->color = (SDL_FColor){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                                            a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
            } else if (tex) {
                /* A cubic bend magnifies the edge without changing the center.
                 * The destination never extends outside the panel corners. */
                const float x = u - 0.5f, y = v - 0.5f;
                vert->tex_coord = (SDL_FPoint){ u - 0.58f * lens * x * x * x,
                                               v - 0.58f * lens * y * y * y };
                vert->color = (SDL_FColor){ 1.0f, 1.0f, 1.0f, alpha };
            } else {
                const uint32_t rgb = UIMaterial_SurfaceRGB(material, u, v, tint);
                vert->tex_coord = (SDL_FPoint){ 0.0f, 0.0f };
                vert->color = (SDL_FColor){ (float)(rgb >> 16) / 255.0f,
                                            (float)((rgb >> 8) & 255u) / 255.0f,
                                            (float)(rgb & 255u) / 255.0f, alpha };
            }
            if (i > 0 && j > 0) {
                indices[count++] = n - cols - 2;
                indices[count++] = n - cols - 1;
                indices[count++] = n;
                indices[count++] = n - cols - 2;
                indices[count++] = n;
                indices[count++] = n - 1;
            }
            ++n;
        }
    }
    FlushRenderBatch(r);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return SDL_RenderGeometry(r, tex, vertices, n, indices, count) ? 1 : 0;
}

static int DrawMaterialMesh(SDL_Renderer* r, SDL_FRect rect, float radius,
                            SDL_Texture* tex, float refraction,
                            int material, UIColor color) {
    return DrawSurfaceMesh(r, rect, radius, tex, refraction, material, color, NULL, 0);
}
