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

#endif
