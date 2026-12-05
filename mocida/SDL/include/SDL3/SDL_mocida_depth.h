#ifndef SDL_mocida_depth_h_
#define SDL_mocida_depth_h_

#include <SDL3/SDL_render.h>

typedef struct SDL_MocidaDepthVertex {
    SDL_Vertex vertex;
    SDL_Texture *texture; /* Shared by all three vertices of the triangle. */
    float depth;
    float alpha_cutoff;   /* -1 normally, nonnegative for a masked texture. */
    bool opaque;
} SDL_MocidaDepthVertex;

typedef struct SDL_MocidaDepthProjection {
    float clip_z_scale;
    float clip_z_bias;
} SDL_MocidaDepthProjection;

/* Record a viewport pass with its own depth buffer. A NULL projection uses
 * orthographic depths in [0, 1]. A perspective pass supplies clip W as depth
 * and computes clip Z = W * clip_z_scale + clip_z_bias. Positions are in
 * renderer coordinates. The first opaqueCount vertices write depth, and the
 * remaining triangles are in back-to-front order with depth writes disabled. */
#define SDL_PROP_RENDERER_MOCIDA_DEPTH_DRAW_POINTER "SDL.renderer.mocida.depth_draw.v4"
typedef bool (SDLCALL *SDL_MocidaDepthDraw)(SDL_Renderer *renderer, const SDL_MocidaDepthVertex *vertices,
                                           int count, int opaqueCount, const SDL_MocidaDepthProjection *projection);

/**
 * Pixel-PBR viewport vertex (D3D12). Albedo / MR / normal maps are sampled in
 * the fragment shader; lighting uses world-space N/T plus the light block.
 */
typedef struct SDL_MocidaPbrVertex {
    SDL_Vertex vertex;          /* position (renderer px), albedo factor, uv */
    SDL_Texture *albedo;        /* t0 — NULL = untextured */
    SDL_Texture *mr;            /* t1 — glTF G=rough, B=metal (optional) */
    SDL_Texture *normal_map;    /* t2 — tangent-space normal (optional) */
    float depth;
    float alpha_cutoff;
    bool opaque;
    float nx, ny, nz;           /* world normal */
    float tx, ty, tz, tw;       /* world tangent + bitangent sign */
    float metallic;             /* factors multiplied with MR map */
    float roughness;
    float ao;
    float shadow;               /* 0..1 pre-filtered shadow */
} SDL_MocidaPbrVertex;

typedef struct SDL_MocidaPbrLight {
    float lx, ly, lz;           /* unit light direction (toward light) */
    float lr, lg, lb;           /* light RGB intensity */
    float vx, vy, vz;           /* unit view / camera forward fallback */
    float clip_z_scale;
    float clip_z_bias;
} SDL_MocidaPbrLight;

#define SDL_PROP_RENDERER_MOCIDA_PBR_DRAW_POINTER "SDL.renderer.mocida.pbr_draw.v1"
typedef bool (SDLCALL *SDL_MocidaPbrDraw)(SDL_Renderer *renderer, const SDL_MocidaPbrVertex *vertices,
                                         int count, int opaqueCount, const SDL_MocidaPbrLight *light);

#endif
