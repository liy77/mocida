// window_render.inc — #included by window.c (SAME translation unit).
//
// The widget render pass: EnsureWidgetSize, RenderGrid / RenderScroll, the
// cull test, and RenderSingleWidget(_Inner) — the per-widget-type draw dispatch
// (Stack/Rectangle/Text/Button/Image/... ). Calls the Draw* primitives from
// window_draw.inc. Split out of window.c; relies on its file-level state.

// Helper: makes sure a UIWidget has float* width/height initialised to
// the given default values. Used by container layouts so children get
// usable bounds without forcing the caller to size every item.
static void EnsureWidgetSize(UIWidget* w, float defaultW, float defaultH) {
    if (!w) return;
    if (!w->width) {
        w->width = (float*)malloc(sizeof(float));
        if (w->width) *w->width = defaultW;
    }
    if (!w->height) {
        w->height = (float*)malloc(sizeof(float));
        if (w->height) *w->height = defaultH;
    }
}

// Forward declaration so containers can recurse into themselves.
static void RenderSingleWidget(UIWindow* window, UIWidget* el);
static void RenderSingleWidget_Inner(UIWindow* window, UIWidget* el, bool resolveAnchor);

static void UIGrid_ComputeColWidths(const UIWidget* el, UIGrid* g, float outW[16]) {
    const int cols = g->columns > 0 ? SDL_min(g->columns, 16) : 1;
    const int useFr = g->colWeightCount > 0;
    float inner = 0.0f;
    if (el->width) inner = *el->width - g->paddingLeft - g->paddingRight;
    if (inner < 0.0f) inner = 0.0f;
    if (useFr && inner > 0.0f) {
        float sum = 0.0f;
        for (int i = 0; i < cols && i < g->colWeightCount; i++)
            sum += g->colWeights[i];
        for (int i = 0; i < cols; i++) {
            const float w = (i < g->colWeightCount && sum > 0.0f)
                ? inner * (g->colWeights[i] / sum)
                : inner / (float)cols;
            outW[i] = w;
        }
    } else {
        const float cw = g->cellW > 0.0f ? g->cellW
            : (inner > 0.0f ? (inner - g->gapX * (float)(cols - 1)) / (float)cols : 100.0f);
        for (int i = 0; i < cols; i++) outW[i] = cw;
    }
}

// Lays a UIGrid's items out relative to the grid widget's (x, y) and
// recursively renders them via RenderSingleWidget. Supports fr columns + spans.
static void RenderGrid(UIWindow* window, UIWidget* el, UIGrid* g) {
    if (!g->items) return;
    UIChildren_SortByZ(g->items);

    const int cols = g->columns > 0 ? SDL_min(g->columns, 16) : 1;
    const int maxCells = cols * 64;
    unsigned char* occ = (unsigned char*)calloc((size_t)maxCells, 1);
    if (!occ) return;
    float colW[16];
    UIGrid_ComputeColWidths(el, g, colW);
    const float originX = el->x + g->paddingLeft;
    const float originY = el->y + g->paddingTop;
    float colX[16];
    colX[0] = originX;
    for (int c = 1; c < cols && c < 16; c++)
        colX[c] = colX[c - 1] + colW[c - 1] + g->gapX;

    int maxRow = 0;
    for (int i = 0; i < g->items->count; i++) {
        UIWidget* item = g->items->children[i];
        if (!item || !item->visible) continue;
        const int cspan = item->gridColumnSpan > 0 ? item->gridColumnSpan : 1;
        const int rspan = item->gridRowSpan > 0 ? item->gridRowSpan : 1;
        if (cspan > cols || rspan > 64) continue;
        int placed = 0;
        for (int r = 0; r <= 64 - rspan && !placed; r++) {
            for (int c = 0; c <= cols - cspan && !placed; c++) {
                int ok = 1;
                for (int dr = 0; dr < rspan && ok; dr++)
                    for (int dc = 0; dc < cspan; dc++) {
                        const int idx = (r + dr) * cols + (c + dc);
                        if (idx >= maxCells || occ[idx]) { ok = 0; break; }
                    }
                if (!ok) continue;
                for (int dr = 0; dr < rspan; dr++)
                    for (int dc = 0; dc < cspan; dc++)
                        occ[(r + dr) * cols + (c + dc)] = 1;
                float cellW = colW[c];
                for (int dc = 1; dc < cspan && c + dc < cols; dc++)
                    cellW += g->gapX + colW[c + dc];
                const float cellH = g->cellH > 0.0f ? g->cellH * (float)rspan + g->gapY * (float)(rspan - 1)
                    : (item->height ? *item->height : 60.0f);
                EnsureWidgetSize(item, cellW, cellH);
                item->x = colX[c];
                item->y = originY + (float)r * (g->cellH + g->gapY);
                RenderSingleWidget(window, item);
                if (r + rspan - 1 > maxRow) maxRow = r + rspan - 1;
                placed = 1;
            }
        }
    }
    free(occ);
    (void)maxRow;
}

/** Sticky-top: clamp absolute y while content scrolls (minimal sticky). */
static void ApplyStickyDescendants(UIWidget* w, float stickViewportY) {
    if (!w) return;
    if (w->positionMode == 3 && w->stickyTop >= 0.0f) {
        const float minY = stickViewportY + w->stickyTop;
        if (w->y < minY) w->y = minY;
    }
    if (!w->data) return;
    UIWidgetBase* b = (UIWidgetBase*)w->data;
    UIChildren* kids = NULL;
    if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_STACK)) kids = ((UIStack*)b)->items;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_GRID)) kids = ((UIGrid*)b)->items;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_RECTANGLE))
        kids = (UIChildren*)((UIRectangle*)b)->children;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_SCROLL)) {
        UIScroll* sc = (UIScroll*)b;
        if (sc->content) ApplyStickyDescendants(sc->content, stickViewportY);
        return;
    }
    if (!kids) return;
    for (int i = 0; i < kids->count; i++)
        ApplyStickyDescendants(kids->children[i], stickViewportY);
}

// Renders a UIScroll: optional background, clip rect over the viewport,
// then renders content offset by (-scrollX, -scrollY). The content's
// position is mutated so nested grids see their absolute on-screen
// coords.
static void RenderScroll(UIWindow* window, UIWidget* el, UIScroll* s) {
    if (!el->width || !el->height) return;
    const SDL_FRect viewport = { el->x, el->y, *el->width, *el->height };
    if (viewport.w <= 0 || viewport.h <= 0) return;

    // Measure content the first time (or after invalidation).
    if (s->contentW == 0.0f || s->contentH == 0.0f) {
        if (s->content && s->content->data) {
            UIWidgetBase* cb = (UIWidgetBase*)s->content->data;
            if (!strcmp(cb->__widget_type, UI_WIDGET_GRID)) {
                UIGrid* g = (UIGrid*)cb;
                // ListView-style: cellW <= 0 stretches to viewport width.
                if (g->cellW <= 0.0f) {
                    g->cellW = viewport.w - g->paddingLeft - g->paddingRight;
                }
                UIGrid_GetContentSize(g, &s->contentW, &s->contentH);
            } else if (s->content->width && s->content->height) {
                s->contentW = *s->content->width;
                s->contentH = *s->content->height;
            }
        }
    }

    // Clamp scroll offsets.
    float maxX = s->contentW - viewport.w; if (maxX < 0.0f) maxX = 0.0f;
    float maxY = s->contentH - viewport.h; if (maxY < 0.0f) maxY = 0.0f;
    if (s->scrollX < 0.0f) s->scrollX = 0.0f;
    if (s->scrollY < 0.0f) s->scrollY = 0.0f;
    if (s->scrollX > maxX) s->scrollX = maxX;
    if (s->scrollY > maxY) s->scrollY = maxY;
    if (!s->allowHorizontal) s->scrollX = 0.0f;
    if (!s->allowVertical)   s->scrollY = 0.0f;

    // Optional background. Honour the rectangle's drop shadow (drawn
    // first, behind the fill) so a scroll/panel can cast a shadow like a
    // standalone UIRectangle does.
    if (s->background) {
        UIRectangle* bg = (UIRectangle*)s->background;
        const float op = el->opacity;
        if (bg->hasShadow) {
            UIShadow sh = bg->shadow; sh.color.a *= op;
            DrawDropShadow(window->sdlRenderer, viewport, bg->radius, sh);
        }
        UIColor bgC     = bg->color;       bgC.a *= op;
        UIColor borderC = bg->borderColor; borderC.a *= op;
        DrawRoundedRectWithBorder(window->sdlRenderer, viewport,
                                  bgC, bg->radius,
                                  (int)bg->borderWidth, borderC);
    }

    // Flush pending batches before changing the clip rect - otherwise
    // they may be rendered against the wrong scissor.
    FlushRenderBatch(window->sdlRenderer);

    // Clip in LOGICAL pixels. SDL_SetRenderClipRect stores this rect and
    // UpdatePixelClipRect multiplies it by the current render scale (SSAA is
    // 2x). Pre-multiplying here shifted the scissor off the viewport, so a
    // wheel tick moved every row out of the clip and the list looked empty
    // while the scrollbar (drawn after the clip is popped) still moved.
    const bool __scHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
    SDL_Rect __scPrevClip = {0,0,0,0};
    if (__scHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__scPrevClip);
    SDL_Rect clip = {
        (int)floorf(viewport.x),
        (int)floorf(viewport.y),
        (int)ceilf(viewport.w),
        (int)ceilf(viewport.h)
    };
    if (__scHadClip) {
        SDL_Rect isect;
        if (SDL_GetRectIntersection(&clip, &__scPrevClip, &isect)) clip = isect;
        else clip = (SDL_Rect){ __scPrevClip.x, __scPrevClip.y, 0, 0 };
    }
    SDL_SetRenderClipRect(window->sdlRenderer, &clip);
    UILogicalClip_Push(viewport.x, viewport.y, viewport.w, viewport.h);

    if (s->content) {
        s->content->x = viewport.x - s->scrollX;
        s->content->y = viewport.y - s->scrollY;
        // Prefer the larger of last measured content vs viewport so a growing
        // Stack (images finishing decode) is never laid out into a too-short box.
        {
            float wantW = s->contentW > viewport.w ? s->contentW : viewport.w;
            float wantH = s->contentH > viewport.h ? s->contentH : viewport.h;
            if (s->content->width && *s->content->width > wantW) wantW = *s->content->width;
            if (s->content->height && *s->content->height > wantH) wantH = *s->content->height;
            EnsureWidgetSize(s->content, wantW, wantH);
        }
        ApplyStickyDescendants(s->content, viewport.y);
        RenderSingleWidget(window, s->content);
        // A flowing Stack reports the room its *visible* items took; items
        // hidden via `visible` take none, so track that instead of the
        // build-time size (no scrollbar / overscroll for hidden content).
        UIWidgetBase* cb = (UIWidgetBase*)s->content->data;
        if (cb && !strcmp(cb->__widget_type, UI_WIDGET_STACK)) {
            const UIStack* st = (const UIStack*)cb;
            const int horiz = st->orientation == UI_STACK_HORIZONTAL;
            const float box = horiz ? (s->content->width ? *s->content->width : 0.0f)
                                    : (s->content->height ? *s->content->height : 0.0f);
            const float extent = st->__flowExtent > 0.0f ? st->__flowExtent : box;
            if (!st->freeLayout && extent > 0.0f) {
                if (horiz) s->contentW = extent;
                else       s->contentH = extent;
            }
            // Cross-axis only. Copying the widget's stretched height back onto
            // contentH undid flowExtent and left a phantom range: the thumb
            // moved, the rows stayed at the top, and a short scroll showed blank.
            if (horiz) {
                if (s->content->height && *s->content->height > s->contentH)
                    s->contentH = *s->content->height;
            } else if (s->content->width && *s->content->width > s->contentW) {
                s->contentW = *s->content->width;
            }
            {
                float maxY = s->contentH - viewport.h;
                if (maxY < 0.0f) maxY = 0.0f;
                if (s->scrollY > maxY) s->scrollY = maxY;
            }
        } else if (s->content->width && s->content->height) {
            if (*s->content->width  > s->contentW) s->contentW = *s->content->width;
            if (*s->content->height > s->contentH) s->contentH = *s->content->height;
        }
    }

    FlushRenderBatch(window->sdlRenderer);
    UILogicalClip_Pop();
    SDL_SetRenderClipRect(window->sdlRenderer, __scHadClip ? &__scPrevClip : NULL);

    // Scrollbar(s) drawn over the content (not clipped), on the trailing edges.
    // Shown only when content overflows on that axis and showScrollbar is set.
    if (s->showScrollbar) {
        const float op = el->opacity;
        const float barW = s->scrollbarWidth > 0.0f ? s->scrollbarWidth : 8.0f;
        const float minThumb = 24.0f;

        // Vertical scrollbar.
        if (s->allowVertical && s->contentH > viewport.h) {
            SDL_FRect track = { viewport.x + viewport.w - barW, viewport.y,
                                barW, viewport.h };
            UIColor tc = s->scrollbarTrackColor; tc.a *= op;
            if (tc.a > 0.0f)
                DrawRoundedRectWithBorder(window->sdlRenderer, track, tc,
                                          barW * 0.5f, 0, tc);
            float th = viewport.h * (viewport.h / s->contentH);
            if (th < minThumb) th = minThumb;
            float maxYv = s->contentH - viewport.h;
            float t = maxYv > 0.0f ? (s->scrollY / maxYv) : 0.0f;
            float ty = viewport.y + t * (viewport.h - th);
            SDL_FRect thumb = { track.x, ty, barW, th };
            UIColor thc = s->scrollbarColor; thc.a *= op;
            DrawRoundedRectWithBorder(window->sdlRenderer, thumb, thc,
                                      barW * 0.5f, 0, thc);
        }

        // Horizontal scrollbar.
        if (s->allowHorizontal && s->contentW > viewport.w) {
            SDL_FRect track = { viewport.x, viewport.y + viewport.h - barW,
                                viewport.w, barW };
            UIColor tc = s->scrollbarTrackColor; tc.a *= op;
            if (tc.a > 0.0f)
                DrawRoundedRectWithBorder(window->sdlRenderer, track, tc,
                                          barW * 0.5f, 0, tc);
            float tw = viewport.w * (viewport.w / s->contentW);
            if (tw < minThumb) tw = minThumb;
            float maxXv = s->contentW - viewport.w;
            float t = maxXv > 0.0f ? (s->scrollX / maxXv) : 0.0f;
            float tx = viewport.x + t * (viewport.w - tw);
            SDL_FRect thumb = { tx, track.y, tw, barW };
            UIColor thc = s->scrollbarColor; thc.a *= op;
            DrawRoundedRectWithBorder(window->sdlRenderer, thumb, thc,
                                      barW * 0.5f, 0, thc);
        }

        FlushRenderBatch(window->sdlRenderer);
    }
}

// Bounds-check that culls widgets entirely outside the current render
// target. The numbers we render with always have width/height set
// (containers ensure that via EnsureWidgetSize), so this is cheap.
static int WidgetCulled(UIWindow* window, UIWidget* el) {
    if (!el->width || !el->height) return 0;
    const float w = *el->width;
    const float h = *el->height;
    if (w <= 0 || h <= 0) return 1;
    // A free-layout container positions its children at arbitrary absolute
    // coordinates, so the container's OWN bounds say nothing about where its
    // children paint (e.g. an overlay wrapper flowed off-screen whose popup card
    // sits at the cursor, on-screen). Never cull such a container by its own box
    // — its children get their own per-widget cull test when recursed into.
    if (el->data) {
        UIWidgetBase* b = (UIWidgetBase*)el->data;
        if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_STACK) &&
            ((UIStack*)b)->freeLayout) {
            return 0;
        }
        if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_GLASS) &&
            ((UIGlass*)b)->freeLayout) {
            return 0;
        }
    }
    // window->width/height are already in logical points and updated on resize.
    // Querying SDL here ran once per widget per frame.
    const int rw = window->width;
    const int rh = window->height;
    if (el->x + w < 0 || el->y + h < 0 ||
        el->x > (float)rw || el->y > (float)rh) {
        return 1;
    }
    return 0;
}

// Wrapper that honours UIWidget_SetClipChildren: when the widget being
// rendered is anchored (directly or transitively) to an ancestor that
// has clipChildren = 1, we set the SDL render clip rect to that ancestor's
// bounds for the duration of the inner render. The previous clip is
// saved on a small local stack and restored after, so nested clips
// compose with stack discipline.
static void RenderSingleWidgetPositioned(UIWindow* window, UIWidget* el, bool resolveAnchor) {
    if (!el || !window || !window->sdlRenderer) {
        RenderSingleWidget_Inner(window, el, resolveAnchor);
        return;
    }

    // Walk the alignment chain looking for the nearest ancestor with
    // clipChildren enabled. The chain is "widget -> H-target -> its
    // H-target -> ..."; we use H over V because in practice both
    // resolve to the same parent in this codebase, and inconsistencies
    // would just degrade to no-clip rather than mis-clip.
    UIWidget* clipAnc = NULL;
    if (resolveAnchor && el->alignment) {
        UIWidget* cur = UIAlignment_GetHTarget((UIAlignment*)el->alignment);
        // Bound the walk so a pathological cycle can't lock the renderer.
        for (int hops = 0; cur != NULL && hops < 32; hops++) {
            if (cur->clipChildren && cur->width && cur->height) {
                clipAnc = cur;
                break;
            }
            cur = cur->alignment
                ? UIAlignment_GetHTarget((UIAlignment*)cur->alignment)
                : NULL;
        }
    }

    /* overflowClip on the widget itself — clip this widget's paint to its box. */
    if (el->overflowClip && el->width && el->height && *el->width > 0.0f && *el->height > 0.0f) {
        const bool hadClip = SDL_RenderClipEnabled(window->sdlRenderer);
        SDL_Rect prevClip = {0, 0, 0, 0};
        if (hadClip) SDL_GetRenderClipRect(window->sdlRenderer, &prevClip);
        SDL_Rect cr = { (int)el->x, (int)el->y,
                        (int)ceilf(*el->width), (int)ceilf(*el->height) };
        if (hadClip) {
            SDL_Rect isect;
            if (SDL_GetRectIntersection(&cr, &prevClip, &isect)) cr = isect;
            else cr = (SDL_Rect){ prevClip.x, prevClip.y, 0, 0 };
        }
        SDL_SetRenderClipRect(window->sdlRenderer, &cr);
        RenderSingleWidget_Inner(window, el, resolveAnchor);
        SDL_SetRenderClipRect(window->sdlRenderer, hadClip ? &prevClip : NULL);
        return;
    }

    if (!clipAnc) {
        RenderSingleWidget_Inner(window, el, resolveAnchor);
        return;
    }

    // Save the current clip so we can restore it after — supports
    // nesting (a clipping child of a clipping parent).
    const bool hadClip = SDL_RenderClipEnabled(window->sdlRenderer);
    SDL_Rect prevClip = {0, 0, 0, 0};
    if (hadClip) SDL_GetRenderClipRect(window->sdlRenderer, &prevClip);

    SDL_Rect cr = {
        (int)clipAnc->x,
        (int)clipAnc->y,
        (int)*clipAnc->width,
        (int)*clipAnc->height
    };
    // Intersect with the parent's clip (a clipping child of a clipping parent, e.g.
    // a rounded panel inside a Scroll) — replacing it would let this widget paint
    // outside the parent's region.
    if (hadClip) {
        SDL_Rect isect;
        if (SDL_GetRectIntersection(&cr, &prevClip, &isect)) cr = isect;
        else cr = (SDL_Rect){ prevClip.x, prevClip.y, 0, 0 };
    }
    SDL_SetRenderClipRect(window->sdlRenderer, &cr);

    RenderSingleWidget_Inner(window, el, resolveAnchor);

    if (hadClip) SDL_SetRenderClipRect(window->sdlRenderer, &prevClip);
    else         SDL_SetRenderClipRect(window->sdlRenderer, NULL);
}

static void RenderSingleWidget(UIWindow* window, UIWidget* el) {
    RenderSingleWidgetPositioned(window, el, true);
}

#include "window_widgets.inc"

// A culled container never lays out its children, so they would keep stale
// (or never-set, 0,0) positions and could catch clicks on visible UI. Park
// the whole subtree at the container's own off-screen position instead.
static void ParkSubtree(UIWidget* el, float x, float y) {
    if (!el || !el->data) return;
    UIWidgetBase* b = (UIWidgetBase*)el->data;
    UIChildren* kids = NULL;
    if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_STACK)) kids = ((UIStack*)b)->items;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_GLASS)) kids = ((UIGlass*)b)->items;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_GRID)) kids = ((UIGrid*)b)->items;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_RECTANGLE)) kids = (UIChildren*)((UIRectangle*)b)->children;
    else if (UIWidget_TypeIs(b->__widget_type, UI_WIDGET_SCROLL)) {
        UIWidget* c = ((UIScroll*)b)->content;
        if (c) { c->x = x; c->y = y; ParkSubtree(c, x, y); }
        return;
    }
    if (!kids) return;
    for (int i = 0; i < kids->count; i++) {
        UIWidget* k = kids->children[i];
        if (!k) continue;
        k->x = x;
        k->y = y;
        ParkSubtree(k, x, y);
    }
}

static void RenderSingleWidget_Inner(UIWindow* window, UIWidget* el, bool resolveAnchor) {
    // A hidden widget hides its whole subtree, so an off-screen screen kept
    // built for an instant phase switch costs nothing per frame.
    if (UI_UNLIKELY(!el || !el->visible || !el->data)) return;

    // Align BEFORE the cull test. Anchored widgets often still sit at a
    // stale/flow position (e.g. parent top-left) until Align runs; culling
    // on the pre-align box would park them and skip the anchor forever.
    if (resolveAnchor && el->alignment) UIAlignment_Align(el);

    if (el->positionMode == 2) {
        const float ww = (float)UIApp_GetWidthG();
        const float wh = (float)UIApp_GetHeightG();
        if (el->stickyTop >= 0.0f) el->y = el->stickyTop;
        else if (el->stickyBottom >= 0.0f && el->height)
            el->y = wh - *el->height - el->stickyBottom;
        if (el->stickyLeft >= 0.0f) el->x = el->stickyLeft;
        else if (el->stickyRight >= 0.0f && el->width)
            el->x = ww - *el->width - el->stickyRight;
    }

    // Skip widgets fully outside the window. Big win for scrolls /
    // lists with off-screen content; cheap when the widget has bounds.
    if (UI_UNLIKELY(WidgetCulled(window, el))) {
        ParkSubtree(el, el->x, el->y);
        return;
    }
    UIWidgetBase* base = (UIWidgetBase*)el->data;

    // Opacity: skip fully transparent widgets to save GPU work, otherwise
    // propagate the value to per-shape alpha. Stored on UIWidget;
    // defaults to 1.0 from UIWidget_Create.
    float op = el->opacity;
    if (op <= 0.0f) return;
    if (op > 1.0f) op = 1.0f;

    /* Save geometry, apply translate + box-level scale around transform origin. */
    const float saveX = el->x, saveY = el->y;
    float saveW = 0.0f, saveH = 0.0f;
    const int hadW = el->width != NULL, hadH = el->height != NULL;
    if (hadW) saveW = *el->width;
    if (hadH) saveH = *el->height;

    el->x += el->translateX;
    el->y += el->translateY;

    float sx = el->scaleX, sy = el->scaleY;
    if (el->hovered && el->hoverScale >= 0.0f) sx = sy = el->hoverScale;
    if (hadW && hadH && (sx != 1.0f || sy != 1.0f)) {
        const float ox = el->x + saveW * el->originX;
        const float oy = el->y + saveH * el->originY;
        const float nw = saveW * sx, nh = saveH * sy;
        el->x = ox - nw * el->originX;
        el->y = oy - nh * el->originY;
        *el->width = nw;
        *el->height = nh;
    }

    static SDL_BlendMode s_screenBlend = SDL_BLENDMODE_INVALID;
    SDL_BlendMode prevBlend = SDL_BLENDMODE_BLEND;
    int blendSaved = 0;
    if (el->blendMode != 0) {
        FlushRenderBatch(window->sdlRenderer);
        SDL_GetRenderDrawBlendMode(window->sdlRenderer, &prevBlend);
        blendSaved = 1;
        switch (el->blendMode) {
            case 1: SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_ADD); break;
            case 2: SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_MUL); break;
            case 3:
                if (s_screenBlend == SDL_BLENDMODE_INVALID) {
                    s_screenBlend = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_COLOR,
                        SDL_BLENDOPERATION_ADD,
                        SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                        SDL_BLENDOPERATION_ADD);
                }
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, s_screenBlend);
                break;
            default: break;
        }
    }

    if (el->backdropBlur >= 1.0f && hadW && hadH &&
        *el->width > 0.0f && *el->height > 0.0f) {
        FlushRenderBatch(window->sdlRenderer);
        const bool bdHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
        SDL_Rect bdPrev = {0, 0, 0, 0};
        if (bdHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &bdPrev);
        SDL_SetRenderClipRect(window->sdlRenderer, NULL);
        SDL_FRect box = { el->x, el->y, *el->width, *el->height };
        DrawGlassBackdropBlur(window->sdlRenderer, box, el->backdropBlur, 0.0f,
                              el->clipRadius > 0.5f ? el->clipRadius : 0.0f);
        SDL_SetRenderClipRect(window->sdlRenderer, bdHadClip ? &bdPrev : NULL);
    }

    if (el->hovered && el->hasHoverBackground && hadW && hadH &&
        *el->width > 0.0f && *el->height > 0.0f) {
        SDL_FRect hb = { el->x, el->y, *el->width, *el->height };
        UIColor hc = el->hoverBackground;
        hc.a *= op;
        /* Match the widget's own corner radius so the hover wash doesn't
         * paint a sharp rectangle over rounded Buttons/Stacks/etc. */
        float hoverR = el->clipRadius;
        if (base && base->__widget_type) {
            if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_BUTTON)) {
                UIButton* btn = (UIButton*)base;
                if (btn->background) hoverR = btn->background->radius;
            } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_STACK)) {
                hoverR = ((UIStack*)base)->radius;
            } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_RECTANGLE)) {
                hoverR = ((UIRectangle*)base)->radius;
            } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_GLASS)) {
                hoverR = ((UIGlass*)base)->radius;
            }
        }
        DrawRoundedRectFill(window->sdlRenderer, hb, hc, hoverR);
    }

    /* Universal fill gradient under the typed paint (skip when Rectangle
     * already owns hasGradient — that path draws its own fill). */
    {
        int skipFill = 0;
        if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_RECTANGLE)) {
            UIRectangle* r = (UIRectangle*)base;
            if (r->hasGradient) skipFill = 1;
        }
        if (!skipFill) DrawWidgetFillGradient(window, el, op);
    }

    if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_GRID)) {
        RenderGrid(window, el, (UIGrid*)base);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCROLL)) {
        RenderScroll(window, el, (UIScroll*)base);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_STACK)) {
        RenderWidget_Stack(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_GLASS)) {
        RenderWidget_Glass(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_DIALOG)) {
        RenderWidget_Dialog(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_TABVIEW)) {
        RenderWidget_TabView(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_RECTANGLE)) {
        RenderWidget_Rectangle(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_TEXT)) {
        RenderWidget_Text(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_BUTTON)) {
        RenderWidget_Button(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_IMAGE)) {
        RenderWidget_Image(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_VIDEO)) {
        RenderWidget_Video(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_WEBVIEW)) {
        RenderWidget_Webview(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_FILE_DROP)) {
        RenderWidget_FileDrop(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_CHECKBOX)) {
        RenderWidget_Checkbox(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SLIDER)) {
        RenderWidget_Slider(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_PROGRESS_BAR)) {
        RenderWidget_ProgressBar(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_TEXTFIELD)) {
        RenderWidget_TextField(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_TEXTAREA)) {
        RenderWidget_TextArea(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SPINNER)) {
        RenderWidget_Spinner(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_RADIO)) {
        RenderWidget_Radio(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SWITCH)) {
        RenderWidget_Switch(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_TOOLTIP)) {
        RenderWidget_Tooltip(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_MENU)) {
        RenderWidget_Menu(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_DROPDOWN)) {
        RenderWidget_Dropdown(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_CANVAS)) {
        RenderWidget_Canvas(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCENE3D)) {
        RenderWidget_Scene3D(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SEGMENTED)) {
        RenderWidget_Segmented(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_TABBAR)) {
        RenderWidget_TabBar(window, el, base, op);
    } else if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_NAVBAR)) {
        RenderWidget_NavBar(window, el, base, op);
    }

    DrawWidgetSheen(window, el, op);
    DrawWidgetReflection(window, el, op);
    if (el->filterBlur >= 1.0f && hadW && hadH &&
        *el->width > 0.0f && *el->height > 0.0f) {
        FlushRenderBatch(window->sdlRenderer);
        const bool fbHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
        SDL_Rect fbPrev = {0, 0, 0, 0};
        if (fbHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &fbPrev);
        SDL_SetRenderClipRect(window->sdlRenderer, NULL);
        SDL_FRect box = { el->x, el->y, *el->width, *el->height };
        DrawWidgetContentBlur(window->sdlRenderer, box, el->filterBlur * op);
        SDL_SetRenderClipRect(window->sdlRenderer, fbHadClip ? &fbPrev : NULL);
    }
    DrawWidgetFocusRing(window, el, op);

    if (blendSaved)
        SDL_SetRenderDrawBlendMode(window->sdlRenderer, prevBlend);

    /* Restore pre-transform box for layout / hit-testing on the next pass. */
  el->x = saveX;
    el->y = saveY;
    if (hadW) *el->width = saveW;
    if (hadH) *el->height = saveH;
}
