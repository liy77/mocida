/* The expensive reflection is generated only when its shape/tint/pose
 * changes. SDL then samples the cached sRGB tile through the same rounded
 * GPU mesh used by other materials. No framebuffer readback or idle timer. */
#include <uikit/material_metal.h>

enum { METAL_TILES = 6, METAL_MAX_SIDE = 384, METAL_MAX_PIXELS = 98304 };
typedef struct {
    SDL_Renderer* renderer;
    SDL_Texture* texture;
    UIMetalState state;
    int w,h;
    Uint64 last;
} UIMetalTile;
static UIMetalTile g_metalTiles[METAL_TILES];
static Uint64 g_metalUse;

static void CleanupMetalCaches(void) {
    for (int i=0; i<METAL_TILES; ++i) {
        if (g_metalTiles[i].texture) SDL_DestroyTexture(g_metalTiles[i].texture);
        g_metalTiles[i]=(UIMetalTile){0};
    }
    g_metalUse=0;
}

static int MetalStateEqual(const UIMetalState* a,const UIMetalState* b) {
    return a->x==b->x && a->y==b->y && a->width==b->width && a->height==b->height &&
           a->radius==b->radius && a->time==b->time &&
           a->tint[0]==b->tint[0] && a->tint[1]==b->tint[1] && a->tint[2]==b->tint[2] &&
           a->light[0]==b->light[0] && a->light[1]==b->light[1] && a->light[2]==b->light[2] &&
           a->contrast==b->contrast && a->iridescence==b->iridescence;
}

static SDL_Texture* MetalTile(SDL_Renderer* r, SDL_FRect rect, float radius, UIColor tint,
                              UIMetalPreset preset, const UIMaterialPointer* light) {
    const SDL_FPoint d=RoundTargetScale(r);
    const bool active=light && light->strength>0.f;
    // Only input changes this pose. Quantization coalesces subpixel motion.
    const float interaction=active ? ((light->u-.5f)*2.8f+(light->v-.5f)*1.7f)*light->strength : 0.f;
    const float pose=1.2f+roundf(interaction*48.f)/48.f;
    const uint32_t rgb=((uint32_t)(tint.r&255)<<16)|((uint32_t)(tint.g&255)<<8)|(uint32_t)(tint.b&255);
    const float displayScale=SDL_min(SDL_max(d.x,d.y),2.0f);
    // Bounded CPU fallback, including HiDPI. Preserve aspect rather than
    // clamping each dimension separately. Entry keys include the current pose.
    float scale=SDL_min(displayScale,SDL_min(METAL_MAX_SIDE/rect.w,METAL_MAX_SIDE/rect.h));
    scale=SDL_min(scale,sqrtf((float)METAL_MAX_PIXELS/(rect.w*rect.h)));
    const int w=SDL_max(1,(int)floorf(rect.w*scale)),h=SDL_max(1,(int)floorf(rect.h*scale));
    const UIMetalState state=UIMetal_Make(roundf(SDL_clamp(rect.x,-1e6f,1e6f)*4.f)*.25f,
                                         roundf(SDL_clamp(rect.y,-1e6f,1e6f)*4.f)*.25f,
                                         rect.w,rect.h,radius,rgb,pose,0.f,preset);
    UIMetalTile* slot=&g_metalTiles[0];
    for (int i=0;i<METAL_TILES;++i) {
        UIMetalTile* tile=&g_metalTiles[i];
        if (tile->texture && tile->renderer==r && tile->w==w && tile->h==h &&
            MetalStateEqual(&tile->state,&state)) {
            tile->last=++g_metalUse;
            return tile->texture;
        }
        if (tile->last<slot->last) slot=tile;
    }
    if (slot->texture && (slot->renderer!=r || slot->w!=w || slot->h!=h)) {
        SDL_DestroyTexture(slot->texture);
        slot->texture=NULL;
    }
    if (!slot->texture) {
        slot->texture=SDL_CreateTexture(r,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STREAMING,w,h);
        if (!slot->texture) return NULL;
        SDL_SetTextureScaleMode(slot->texture,SDL_SCALEMODE_LINEAR);
    }
    void* raw=NULL;
    int pitch=0;
    if (!SDL_LockTexture(slot->texture,NULL,&raw,&pitch)) {
        SDL_DestroyTexture(slot->texture);
        *slot=(UIMetalTile){0};
        return NULL;
    }
    UIMetalNoiseCache noise={0};
    for (int j=0;j<h;++j) {
        uint32_t* row=(uint32_t*)((uint8_t*)raw+(size_t)j*(size_t)pitch);
        const float y=((float)j+.5f)*(rect.h/h);
        for (int i=0;i<w;++i)
            row[i]=0xff000000u|UIMetal_Sample(&state,&noise,((float)i+.5f)*(rect.w/w),y);
    }
    SDL_UnlockTexture(slot->texture);
    slot->renderer=r;
    slot->state=state;
    slot->w=w;slot->h=h;
    slot->last=++g_metalUse;
    return slot->texture;
}

static int DrawLiquidMetalMesh(SDL_Renderer* r, SDL_FRect rect, float radius, UIColor tint,
                              UIMetalPreset preset, const UIMaterialPointer* light) {
    if (!r || !RoundValidBox(rect) || !(tint.a > 0.f)) return 0;
    SDL_Texture* tex=MetalTile(r,rect,radius,tint,preset,light);
    return DrawSurfaceMeshLit(r,rect,radius,tex,0.f,UIMATERIAL_LIQUID_METAL,tint,NULL,0,light);
}
