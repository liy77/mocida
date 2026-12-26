/* Shared clip geometry for Liquid Glass refraction, material tint, and grain.
 * Window's low-level SDL layer includes this after the shape primitives.
 * A fixed tessellation bounds CPU/stack use even for a HiDPI window; the GPU
 * interpolates color and UVs. No extra mask target or custom blend required. */
#include <uikit/material.h>
#include <uikit/material_glass.h>
#include "window_round_coverage.inc"

enum { MATERIAL_X = 24, MATERIAL_CAP = 32, MATERIAL_Y = 2 * MATERIAL_CAP + 6,
       MATERIAL_BOUNDARY = 2 * (MATERIAL_X + MATERIAL_Y) };

static float MaterialSnap(float logical, float scale) {
    const float p = roundf(logical * scale);
    return (p + (p < 0.0f ? -0.001f : 0.001f)) / scale;
}

/* The sampled source is only the already-drawn in-app region. Use the
 * rounded rectangle's outward normal, then sample slightly inward along
 * its rim; pixels beyond the rim band keep their unwarped coordinates. */
static SDL_FPoint MaterialGlassUV(float px, float py, float w, float h, float rad, float band, float lens) {
    const float x = px - w * 0.5f, y = py - h * 0.5f;
    const float qx = fabsf(x) - (w * 0.5f - rad);
    const float qy = fabsf(y) - (h * 0.5f - rad);
    const float signX = x < 0.0f ? -1.0f : 1.0f;
    const float signY = y < 0.0f ? -1.0f : 1.0f;
    float nx = 0.0f, ny = 0.0f, depth;
    if (qx > 0.0f && qy > 0.0f) {
        const float d = sqrtf(qx * qx + qy * qy);
        nx = signX * (qx / d);
        ny = signY * (qy / d);
        depth = rad - d;
    } else if (qx > qy) {
        nx = signX;
        depth = rad - qx;
    } else {
        ny = signY;
        depth = rad - qy;
    }
    const float shift = UIMaterial_GlassEdgeShift(depth, band, lens);
    return (SDL_FPoint){ UIMaterial_Unit((px - nx * shift) / w),
                         UIMaterial_Unit((py - ny * shift) / h) };
}

static int DrawSurfaceMeshLit(SDL_Renderer* r, SDL_FRect rect, float radius,
                           SDL_Texture* tex, float refraction,
                           int material, UIColor color,
                           const SDL_FColor* gradient, int mode, const UIMaterialPointer* light) {
    if (!r || !RoundValidBox(rect) || !(color.a > 0.0f)) return 0;
    const float rad = SDL_clamp(radius, 0.0f, SDL_min(rect.w, rect.h) * 0.5f);
    // SDL's software renderer turns adjacent textured quads into integer
    // blits. Snap their shared edges once to avoid one-pixel gaps between
    // rows. Keep fractional positions on hardware and untextured surfaces.
    const SDL_FPoint density = RoundTargetScale(r);
    const bool software = RoundSoftware(r);
    const bool snap = tex && software;
    const float lens = tex ? UIMaterial_Unit(refraction) : 0.0f;
    const float lensBand = lens > 0.0f ? UIMaterial_GlassEdgeBand(rect.w, rect.h) : 0.0f;
    const float alpha = UIMaterial_Unit(color.a);
    const bool curved = rad > 0.0f;
    // Software SDL quantizes vertices before interpolation. A wider local
    // fringe keeps at least a real coverage sample without blurring content.
    const float fringe = software ? 0.9f : 0.5f;
    const float aaX = curved ? SDL_min(fringe / density.x, rect.w * 0.25f) : 0.0f;
    const float aaY = curved ? SDL_min(fringe / density.y, rect.h * 0.25f) : 0.0f;
    const int cols = gradient ? 1 : tex ? (lens > 0.0f ? 8 : 1)
                         : (material == UIMATERIAL_LIQUID_METAL ? MATERIAL_X : 8);
    const UIRoundShape shape = RoundShape(rect, rad, rad, rad, rad);
    const int cap = SDL_min(MATERIAL_CAP, RoundArcSteps(shape, density));
    const int mid = rect.h <= 2.0f * rad ? 0 : (cols == 1 ? 1 : 6);
    const int rows = curved ? 2 * cap + mid : (cols == 1 ? 1 : 10);
    SDL_Vertex vertices[(MATERIAL_X + 1) * (MATERIAL_Y + 1) + MATERIAL_BOUNDARY];
    SDL_FPoint outside[MATERIAL_BOUNDARY];
    int perimeter[MATERIAL_BOUNDARY];
    int indices[MATERIAL_X * MATERIAL_Y * 6 + 6 * MATERIAL_BOUNDARY];
    int count = 0, n = 0;
    const uint32_t tint = ((uint32_t)(color.r & 255) << 16)
                        | ((uint32_t)(color.g & 255) << 8) | (uint32_t)(color.b & 255);

    for (int j = 0; j <= rows; ++j) {
        float py = !curved && lens > 0.0f
            ? UIMaterial_GlassMeshAxis(j, rows, rect.h, lensBand)
            : rect.h * (float)j / (float)rows;
        float inset = 0.0f, normalX = 1.0f, normalY = 0.0f;
        if (curved) {
            const int step = SDL_min(j, rows - j);
            if (step <= cap) {
                const int k = step * (ROUND_ARC_STEPS / cap);
                const float cos = roundSin[ROUND_ARC_STEPS - k], sin = roundSin[k];
                py = rad * (1.0f - cos);
                inset = rad * (1.0f - sin);
                normalX = sin;
                normalY = -cos;
                if (j > rows / 2) { py = rect.h - py; normalY = cos; }
            } else {
                py = rad + (rect.h - 2.0f * rad) * (float)(j - cap) / (float)mid;
            }
        }
        const float v = UIMaterial_Unit(py / rect.h);
        const float span = rect.w - 2.0f * inset;
        // Outside the corner arcs, a point beyond the lens band has zero shift.
        const float centerMargin = SDL_max(rad, lensBand);
        const bool centerRow = py >= centerMargin && py <= rect.h - centerMargin;
        for (int i = 0; i <= cols; ++i) {
            const float px = inset + (lens > 0.0f
                ? UIMaterial_GlassMeshAxis(i, cols, span, lensBand)
                : span * (float)i / (float)cols);
            const float u = UIMaterial_Unit(px / rect.w);
            SDL_Vertex* vert = &vertices[n];
            vert->position = (SDL_FPoint){ rect.x + px, rect.y + py };
            if (curved && (j == 0 || j == rows || i == 0 || i == cols)) {
                const float nx = i == 0 ? -normalX : i == cols ? normalX : 0.0f;
                const float ny = j == 0 ? -1.0f : j == rows ? 1.0f : normalY;
                const float dx = nx * aaX, dy = ny * aaY;
                const int edge = j == 0 ? i : i == cols ? cols + j :
                                 j == rows ? 2 * cols + rows - i :
                                             2 * (cols + rows) - j;
                perimeter[edge] = n;
                outside[edge] = (SDL_FPoint){vert->position.x + dx, vert->position.y + dy};
                if (snap) {
                    outside[edge].x = MaterialSnap(outside[edge].x, density.x);
                    outside[edge].y = MaterialSnap(outside[edge].y, density.y);
                }
                vert->position.x -= dx;
                vert->position.y -= dy;
            }
            if (snap) {
                vert->position.x = MaterialSnap(vert->position.x, density.x);
                vert->position.y = MaterialSnap(vert->position.y, density.y);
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
                vert->tex_coord = lens > 0.0f && !(centerRow && px >= lensBand && px <= rect.w - lensBand)
                    ? MaterialGlassUV(px, py, rect.w, rect.h, rad, lensBand, lens)
                    : (SDL_FPoint){u, v};
                vert->color = (SDL_FColor){ 1.0f, 1.0f, 1.0f, alpha };
            } else {
                const uint32_t rgb = UIMaterial_SurfacePointerRGB(material, u, v, tint, light);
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
    if (curved) {
        const int edges = 2 * (cols + rows), first = n;
        for (int i = 0; i < edges; ++i) {
            const int j = i + 1 < edges ? i + 1 : 0;
            /* Exact shared inner vertices, no double blend or uncovered seam.
             * The same UV and lighting continue through just the alpha ramp. */
            SDL_Vertex out = vertices[perimeter[i]];
            out.position = outside[i];
            out.color.a = 0.0f;
            vertices[n++] = out;
            indices[count++] = perimeter[i];
            indices[count++] = first + i;
            indices[count++] = first + j;
            indices[count++] = perimeter[i];
            indices[count++] = first + j;
            indices[count++] = perimeter[j];
        }
    }
    FlushRenderBatch(r);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return SDL_RenderGeometry(r, tex, vertices, n, indices, count) ? 1 : 0;
}

static int DrawSurfaceMesh(SDL_Renderer* r, SDL_FRect rect, float radius,
                           SDL_Texture* tex, float refraction, int material, UIColor color,
                           const SDL_FColor* gradient, int mode) {
    return DrawSurfaceMeshLit(r, rect, radius, tex, refraction, material, color, gradient, mode, NULL);
}

static int DrawMaterialMesh(SDL_Renderer* r, SDL_FRect rect, float radius,
                            SDL_Texture* tex, float refraction,
                            int material, UIColor color) {
    return DrawSurfaceMesh(r, rect, radius, tex, refraction, material, color, NULL, 0);
}
