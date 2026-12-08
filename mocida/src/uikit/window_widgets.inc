// window_widgets.inc — #included by window_render.inc (SAME translation
// unit). One RenderWidget_<Type> function per widget kind, split out of the
// formerly ~2700-line RenderSingleWidget_Inner so each widget's draw code is
// editable in isolation. Each takes the resolved (window, el, base, op);
// containers recurse via the RenderSingleWidget forward-declared in
// window_render.inc. Relies on file-level state + the Draw* primitives from
// window_draw.inc.

// Main-axis size an item really occupies: a flowing Stack whose children are
// partly hidden reports its rendered extent; anything else its box.
#define STACK_WRAP_ROW 64

typedef struct {
    UIWidget* w;
    float crossSz;
    int ea;
    float mainPos;
} StackWrapRow;

static void StackWrapRowCrossAlign(UIStack* s, int horiz, float innerCross,
                                   float lineCross0, const StackWrapRow* row, int n) {
    for (int j = 0; j < n; j++) {
        UIWidget* item = row[j].w;
        if (!item) continue;
        int ea = row[j].ea;
        const float ew = row[j].crossSz;
        float off = 0.0f;
        if (ea == UI_STACK_ALIGN_CENTER) off = (innerCross - ew) * 0.5f;
        else if (ea == UI_STACK_ALIGN_END) off = innerCross - ew;
        if (off < 0.0f) off = 0.0f;
        if (horiz)
            item->y = lineCross0 + off + item->marginTop;
        else
            item->x = lineCross0 + off + item->marginLeft;
    }
}

static float StackFlowSize(const UIWidget* item, int horizontal) {
    const float box = horizontal ? (item->width ? *item->width : 0.0f)
                                 : (item->height ? *item->height : 0.0f);
    const UIWidgetBase* b = (const UIWidgetBase*)item->data;
    if (b && b->__widget_type && !strcmp(b->__widget_type, UI_WIDGET_STACK)) {
        const UIStack* st = (const UIStack*)b;
        const int sameAxis = (st->orientation == UI_STACK_HORIZONTAL) == (horizontal != 0);
        if (!st->freeLayout && sameAxis && st->__flowExtent > 0.0f && st->__flowExtent < box)
            return st->__flowExtent;
    }
    return box;
}

// freeLayout keeps window-absolute x/y after paint so hit-testing matches the
// pixels. Recover the authored local from the copy saved last frame, unless
// something (a signal, place()) wrote a new local over that absolute.
// Re-deriving local as (absolute - current parent) breaks when the parent
// moves: a scroll shoves the stale absolute outside the new box, that value
// is then treated as a local and added to the new origin, and the row's
// text/icons fly off while the row box itself stays put.
static void FreeLayoutTakeLocal(const UIWidget* item, float* localX, float* localY) {
    float lx = item->x;
    float ly = item->y;
    if (item->freeLocalSet) {
        float dx = item->x - item->freeAbsX;
        float dy = item->y - item->freeAbsY;
        if (dx < 0.0f) dx = -dx;
        if (dy < 0.0f) dy = -dy;
        if (dx <= 0.5f && dy <= 0.5f) {
            lx = item->freeLocalX;
            ly = item->freeLocalY;
        }
    }
    *localX = lx;
    *localY = ly;
}

static SDL_FColor LerpFColor(SDL_FColor a, SDL_FColor b, float t) {
    SDL_FColor o;
    o.r = a.r + (b.r - a.r) * t;
    o.g = a.g + (b.g - a.g) * t;
    o.b = a.b + (b.b - a.b) * t;
    o.a = a.a + (b.a - a.a) * t;
    return o;
}

/** mode 5: conic — colour sweeps 0..2π from centre (2-stop). */
static void DrawConicGradientRect(SDL_Renderer* r, SDL_FRect box,
                                  SDL_FColor c1, SDL_FColor c2) {
    if (!r || box.w <= 0.0f || box.h <= 0.0f) return;
    const float cx = box.x + box.w * 0.5f;
    const float cy = box.y + box.h * 0.5f;
    const float rx = box.w * 0.5f;
    const float ry = box.h * 0.5f;
    const int n = 36;
    SDL_Vertex v[38];
    int idx[n * 3];
    v[0].position = (SDL_FPoint){ cx, cy };
    v[0].color = c1;
    v[0].tex_coord = (SDL_FPoint){ 0, 0 };
    for (int i = 0; i <= n; i++) {
        const float t = (float)i / (float)n;
        const float ang = t * 6.2831853f - 1.5707963f; /* 0° at top */
        v[i + 1].position = (SDL_FPoint){
            cx + cosf(ang) * rx, cy + sinf(ang) * ry
        };
        v[i + 1].color = LerpFColor(c1, c2, t);
        v[i + 1].tex_coord = (SDL_FPoint){ 0, 0 };
    }
    for (int i = 0; i < n; i++) {
        idx[i * 3 + 0] = 0;
        idx[i * 3 + 1] = 1 + i;
        idx[i * 3 + 2] = 1 + i + 1;
    }
    SDL_RenderGeometry(r, NULL, v, n + 2, idx, n * 3);
}

/** Shared 2-stop gradient quad. mode: 0=V, 1=H, 2=diag, 3=diag alt, 5=conic. */
static void DrawLinearGradientRect(SDL_Renderer* r, SDL_FRect box,
                                   SDL_FColor c1, SDL_FColor c2, int mode) {
    if (!r || box.w <= 0.0f || box.h <= 0.0f) return;
    if (mode == 5) {
        DrawConicGradientRect(r, box, c1, c2);
        return;
    }
    const float x0 = box.x, y0 = box.y, x1 = box.x + box.w, y1 = box.y + box.h;
    SDL_FColor cTL, cTR, cBR, cBL;
    switch (mode) {
        case 1: /* horizontal L→R */
            cTL = c1; cTR = c2; cBR = c2; cBL = c1;
            break;
        case 2: /* diagonal TL→BR */
            cTL = c1; cTR = c1; cBR = c2; cBL = c1;
            /* Blend mid corners toward average for a smoother diagonal. */
            cTR.r = (c1.r + c2.r) * 0.5f; cTR.g = (c1.g + c2.g) * 0.5f;
            cTR.b = (c1.b + c2.b) * 0.5f; cTR.a = (c1.a + c2.a) * 0.5f;
            cBL = cTR;
            break;
        case 3: /* diagonal TR→BL */
            cTL = c1; cTR = c2; cBR = c1; cBL = c2;
            cTL.r = (c1.r + c2.r) * 0.5f; cTL.g = (c1.g + c2.g) * 0.5f;
            cTL.b = (c1.b + c2.b) * 0.5f; cTL.a = (c1.a + c2.a) * 0.5f;
            cBR = cTL;
            cTR = c2; cBL = c1;
            break;
        default: /* vertical T→B */
            cTL = c1; cTR = c1; cBR = c2; cBL = c2;
            break;
    }
    SDL_Vertex gv[4];
    gv[0].position = (SDL_FPoint){ x0, y0 }; gv[0].tex_coord = (SDL_FPoint){ 0, 0 }; gv[0].color = cTL;
    gv[1].position = (SDL_FPoint){ x1, y0 }; gv[1].tex_coord = (SDL_FPoint){ 0, 0 }; gv[1].color = cTR;
    gv[2].position = (SDL_FPoint){ x1, y1 }; gv[2].tex_coord = (SDL_FPoint){ 0, 0 }; gv[2].color = cBR;
    gv[3].position = (SDL_FPoint){ x0, y1 }; gv[3].tex_coord = (SDL_FPoint){ 0, 0 }; gv[3].color = cBL;
    const int gidx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_RenderGeometry(r, NULL, gv, 4, gidx, 6);
}

/** mode 4: radial centre (c1) → edge (c2), ~24 triangle fan. */
static void DrawRadialGradientRect(SDL_Renderer* r, SDL_FRect box,
                                   SDL_FColor c1, SDL_FColor c2) {
    if (!r || box.w <= 0.0f || box.h <= 0.0f) return;
    const float cx = box.x + box.w * 0.5f;
    const float cy = box.y + box.h * 0.5f;
    const int n = 24;
    SDL_Vertex v[26];
    int idx[24 * 3];
    v[0].position = (SDL_FPoint){ cx, cy };
    v[0].color = c1;
    v[0].tex_coord = (SDL_FPoint){ 0, 0 };
    for (int i = 0; i <= n; i++) {
        const float t = (float)i / (float)n * 6.2831853f;
        const float px = cx + cosf(t) * box.w * 0.5f;
        const float py = cy + sinf(t) * box.h * 0.5f;
        v[i + 1].position = (SDL_FPoint){ px, py };
        v[i + 1].color = c2;
        v[i + 1].tex_coord = (SDL_FPoint){ 0, 0 };
    }
    for (int i = 0; i < n; i++) {
        idx[i * 3 + 0] = 0;
        idx[i * 3 + 1] = 1 + i;
        idx[i * 3 + 2] = 1 + i + 1;
    }
    SDL_RenderGeometry(r, NULL, v, n + 2, idx, n * 3);
}

static void DrawMultiStopGradient(SDL_Renderer* r, SDL_FRect box,
                                  const SDL_FColor* stops, int count, int mode) {
    if (!r || count < 2) return;
    if (mode == 4) {
        DrawRadialGradientRect(r, box, stops[0], stops[count - 1]);
        return;
    }
    if (mode == 5) {
        DrawConicGradientRect(r, box, stops[0], stops[count - 1]);
        return;
    }
    if (count == 2) {
        DrawLinearGradientRect(r, box, stops[0], stops[1], mode);
        return;
    }
    for (int i = 0; i < count - 1; i++) {
        const float t0 = (float)i / (float)(count - 1);
        const float t1 = (float)(i + 1) / (float)(count - 1);
        SDL_FRect band = box;
        if (mode == 1) {
            band.x = box.x + box.w * t0;
            band.w = box.w * (t1 - t0);
        } else {
            band.y = box.y + box.h * t0;
            band.h = box.h * (t1 - t0);
        }
        if (band.w < 0.5f && band.h < 0.5f) continue;
        DrawLinearGradientRect(r, band, stops[i], stops[i + 1], mode == 1 ? 1 : 0);
    }
}

static void DrawWidgetFillGradient(UIWindow* window, UIWidget* el, float op) {
    if (!el->hasFillGradient || !el->width || !el->height) return;
    if (*el->width <= 0.0f || *el->height <= 0.0f) return;
    SDL_FRect box = { el->x, el->y, *el->width, *el->height };
    const int n = (el->fillGradStopCount >= 2) ? el->fillGradStopCount : 2;
    SDL_FColor stops[4];
    for (int i = 0; i < n; i++) {
        const UIColor* c = (el->fillGradStopCount >= 2) ? &el->fillGradStops[i]
                          : (i == 0 ? &el->fillGrad1 : &el->fillGrad2);
        stops[i].r = c->r / 255.0f;
        stops[i].g = c->g / 255.0f;
        stops[i].b = c->b / 255.0f;
        stops[i].a = c->a * op;
    }
    if (el->fillGradMode == 4)
        DrawRadialGradientRect(window->sdlRenderer, box, stops[0], stops[n - 1]);
    else if (el->fillGradMode == 5)
        DrawConicGradientRect(window->sdlRenderer, box, stops[0], stops[n - 1]);
    else if (n > 2)
        DrawMultiStopGradient(window->sdlRenderer, box, stops, n, el->fillGradMode);
    else
        DrawLinearGradientRect(window->sdlRenderer, box, stops[0], stops[n - 1], el->fillGradMode);
}

static void DrawWidgetFocusRing(UIWindow* window, UIWidget* el, float op) {
    if (!el->focused || el->focusRingWidth <= 0.0f || !el->width || !el->height) return;
    SDL_FRect box = { el->x, el->y, *el->width, *el->height };
    UIColor ring = el->focusRingColor;
    ring.a *= op;
    UIColor clear = { 0, 0, 0, 0.0f };
    DrawRoundedRectWithBorder(window->sdlRenderer, box, clear, 0.0f,
                              (int)ceilf(el->focusRingWidth), ring);
}

static float RectangleEffectiveRadius(const UIRectangle* rect) {
    if (!rect) return 0.0f;
    if (rect->radiusTL > 0.0f || rect->radiusTR > 0.0f ||
        rect->radiusBR > 0.0f || rect->radiusBL > 0.0f) {
        return (rect->radiusTL + rect->radiusTR + rect->radiusBR + rect->radiusBL) * 0.25f;
    }
    return rect->radius;
}

static void DrawStyledRectBorder(SDL_Renderer* r, SDL_FRect box, UIColor col,
                                 int style, float thickness) {
    if (!r || style == 0 || thickness <= 0.0f || col.a <= 0.0f) return;
    const float dash = (style == 2) ? 2.0f : 8.0f;
    const float gap  = (style == 2) ? 4.0f : 6.0f;
    const SDL_Color sc = { (Uint8)col.r, (Uint8)col.g, (Uint8)col.b,
                           (Uint8)SDL_clamp((int)(col.a * 255.0f), 0, 255) };
  const float x0 = box.x, y0 = box.y, x1 = box.x + box.w, y1 = box.y + box.h;
    for (float x = x0; x < x1; x += dash + gap) {
        float x2 = x + dash;
        if (x2 > x1) x2 = x1;
        SDL_FRect seg = { x, y0, x2 - x, thickness };
        if (seg.w > 0.0f) BatchRect(r, &seg, sc);
        seg.y = y1 - thickness;
        BatchRect(r, &seg, sc);
    }
    for (float y = y0; y < y1; y += dash + gap) {
        float y2 = y + dash;
        if (y2 > y1) y2 = y1;
        SDL_FRect seg = { x0, y, thickness, y2 - y };
        if (seg.h > 0.0f) BatchRect(r, &seg, sc);
        seg.x = x1 - thickness;
        BatchRect(r, &seg, sc);
    }
    FlushRenderBatch(r);
}

/** Soft floor reflection: faded vertical strip under the widget. */
static void DrawWidgetReflection(UIWindow* window, UIWidget* el, float op) {
    if (el->reflection <= 0.0f || !el->width || !el->height) return;
    const float h = *el->height * el->reflection;
    if (h < 1.0f || *el->width <= 0.0f) return;
    const float a = el->reflectionOpacity * op;
    if (a <= 0.0f) return;
    SDL_FRect box = { el->x, el->y + *el->height, *el->width, h };
    /* Tint from widget fill-gradient, else Rectangle typed gradient/flat. */
    UIColor tint = { 255, 255, 255, 1.0f };
    int haveTint = 0;
    if (el->hasFillGradient) {
        tint = el->fillGrad2;
        haveTint = 1;
    } else if (el->data) {
        const UIWidgetBase* b = (const UIWidgetBase*)el->data;
        if (b->__widget_type && !strcmp(b->__widget_type, UI_WIDGET_RECTANGLE)) {
            const UIRectangle* r = (const UIRectangle*)b;
            tint = r->hasGradient ? r->gradColor2 : r->color;
            haveTint = 1;
        } else if (b->__widget_type && !strcmp(b->__widget_type, UI_WIDGET_STACK)) {
            const UIStack* s = (const UIStack*)b;
            if (s->hasGradient) { tint = s->gradColor2; haveTint = 1; }
            else if (s->bgColor.a > 0.0f) { tint = s->bgColor; haveTint = 1; }
        }
    }
    const float ta = haveTint ? (tint.a * a * 0.55f) : (a * 0.35f);
    SDL_FColor top = { tint.r / 255.0f, tint.g / 255.0f, tint.b / 255.0f, ta };
    SDL_FColor bot = { tint.r / 255.0f, tint.g / 255.0f, tint.b / 255.0f, 0.0f };
    DrawLinearGradientRect(window->sdlRenderer, box, top, bot, 0);
}

/** Sweeping sheen band across the widget. */
static void DrawWidgetSheen(UIWindow* window, UIWidget* el, float op) {
    if (el->sheen <= 0.0f || !el->width || !el->height) return;
    if (*el->width <= 0.0f || *el->height <= 0.0f) return;
    const float w = *el->width, h = *el->height;
    const float band = w * 0.28f;
    const float t = (float)(SDL_GetTicks() % 2600u) / 2600.0f;
    const float x = el->x + t * (w + band) - band;
    SDL_FRect box = { x, el->y, band, h };
    /* Clip to widget bounds via intersection. */
    float x0 = box.x < el->x ? el->x : box.x;
    float x1 = (box.x + box.w) > (el->x + w) ? (el->x + w) : (box.x + box.w);
    if (x1 - x0 < 1.0f) return;
    box.x = x0; box.w = x1 - x0;
    const float a = el->sheen * op * 0.22f;
    SDL_FColor clear = { 1.0f, 1.0f, 1.0f, 0.0f };
    SDL_FColor mid   = { 1.0f, 1.0f, 1.0f, a };
    /* Two half-bands for a soft peak in the middle. */
    SDL_FRect left  = { box.x, box.y, box.w * 0.5f, box.h };
    SDL_FRect right = { box.x + box.w * 0.5f, box.y, box.w * 0.5f, box.h };
    DrawLinearGradientRect(window->sdlRenderer, left,  clear, mid, 1);
    DrawLinearGradientRect(window->sdlRenderer, right, mid, clear, 1);
}

static void FreeLayoutCommit(UIWidget* item, float originX, float originY,
                             float localX, float localY) {
    item->freeLocalX = localX;
    item->freeLocalY = localY;
    item->freeLocalSet = 1;
    item->x = originX + localX;
    item->y = originY + localY;
    item->freeAbsX = item->x;
    item->freeAbsY = item->y;
}

static void RenderWidget_Stack(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIStack* s = (UIStack*)base;
        if (!s->items) return;
        UIChildren_SortByZ(s->items);
        // Optional background fill / border / gradient behind the stack's items.
        if (el->width && el->height &&
            (s->bgColor.a > 0.0f || s->borderWidth > 0.0f || s->hasGradient)) {
            g_tempRect1.x = el->x;
            g_tempRect1.y = el->y;
            g_tempRect1.w = *el->width;
            g_tempRect1.h = *el->height;
            UIColor fillC   = s->bgColor;     fillC.a   *= op;
            UIColor borderC = s->borderColor; borderC.a *= op;
            if (g_tempRect1.w > 0 && g_tempRect1.h > 0) {
                if (s->hasGradient) {
                    SDL_FColor c1 = { s->gradColor1.r / 255.0f, s->gradColor1.g / 255.0f,
                                      s->gradColor1.b / 255.0f, s->gradColor1.a * op };
                    SDL_FColor c2 = { s->gradColor2.r / 255.0f, s->gradColor2.g / 255.0f,
                                      s->gradColor2.b / 255.0f, s->gradColor2.a * op };
                    if (s->gradMode == 4)
                        DrawRadialGradientRect(window->sdlRenderer, g_tempRect1, c1, c2);
                    else if (s->gradMode == 5)
                        DrawConicGradientRect(window->sdlRenderer, g_tempRect1, c1, c2);
                    else
                        DrawLinearGradientRect(window->sdlRenderer, g_tempRect1, c1, c2, s->gradMode);
                    if (s->borderWidth > 0.0f) {
                        UIColor clear = { 0, 0, 0, 0.0f };
                        DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1, clear,
                                                  s->radius, (int)s->borderWidth, borderC);
                    }
                } else {
                    DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1,
                                              fillC, s->radius,
                                              (int)s->borderWidth, borderC);
                }
            }
        }
        // `clip: true` — scissor children to this stack's box (docs code blocks,
        // overflow panels). Mirrors RenderScroll: flush, intersect, restore.
        const int __stClip = el->clipChildren && el->width && el->height
            && *el->width > 0.0f && *el->height > 0.0f;
        bool __stHadClip = false;
        SDL_Rect __stPrevClip = {0, 0, 0, 0};
        if (__stClip) {
            FlushRenderBatch(window->sdlRenderer);
            __stHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
            if (__stHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__stPrevClip);
            SDL_Rect clip = {
                (int)el->x, (int)el->y,
                (int)ceilf(*el->width), (int)ceilf(*el->height)
            };
            if (__stHadClip) {
                SDL_Rect isect;
                if (SDL_GetRectIntersection(&clip, &__stPrevClip, &isect)) clip = isect;
                else clip = (SDL_Rect){ __stPrevClip.x, __stPrevClip.y, 0, 0 };
            }
            SDL_SetRenderClipRect(window->sdlRenderer, &clip);
            // Inset by border so AA glyph edges stay inside the stroked frame.
            {
                const float bw = (s->borderWidth > 0.0f) ? s->borderWidth : 0.0f;
                const float inset = bw + 1.0f;
                UILogicalClip_Push(el->x + inset, el->y + inset,
                                   SDL_max(0.0f, *el->width  - 2.0f * inset),
                                   SDL_max(0.0f, *el->height - 2.0f * inset));
            }
        }
        // Cross-axis extents (inside padding) for `align` (center/end).
        const float innerW = (el->width  ? *el->width  : 0.0f) - s->paddingLeft - s->paddingRight;
        const float innerH = (el->height ? *el->height : 0.0f) - s->paddingTop  - s->paddingBottom;
        // Main-axis distribution (`justify`): measure the items' total extent +
        // gaps, then offset the start cursor (center/end) or spread the gap
        // (spaceBetween). Needs the stack to be bigger than its content on the
        // main axis (explicit size or runtime parent-fill); otherwise no room.
        // Items also carry outer margins; they count toward the main-axis
        // extent (justify) and offset each item on both axes.
        float mainStart = 0.0f, betweenGap = 0.0f;
        if (s->justify != UI_STACK_JUSTIFY_START) {
            int   visN     = 0;
            float mainUsed = 0.0f;
            for (int i = 0; i < s->items->count; i++) {
                UIWidget* it = s->items->children[i];
                if (!it || !it->visible) continue;
                mainUsed += (s->orientation == UI_STACK_HORIZONTAL)
                          ? (it->width  ? *it->width  : 0.0f) + it->marginLeft + it->marginRight
                          : (it->height ? *it->height : 0.0f) + it->marginTop  + it->marginBottom;
                visN++;
            }
            const float mainAvail = (s->orientation == UI_STACK_HORIZONTAL) ? innerW : innerH;
            if (s->justify == UI_STACK_JUSTIFY_BETWEEN) {
                if (visN > 1) betweenGap = (mainAvail - mainUsed) / (float)(visN - 1);
                if (betweenGap < s->spacing) betweenGap = s->spacing;
            } else {
                const float content = mainUsed + s->spacing * (float)(visN > 0 ? visN - 1 : 0);
                float slack = mainAvail - content;
                if (slack < 0.0f) slack = 0.0f;
                mainStart = (s->justify == UI_STACK_JUSTIFY_CENTER) ? slack * 0.5f : slack;
            }
        }
        const float gap = (s->justify == UI_STACK_JUSTIFY_BETWEEN) ? betweenGap : s->spacing;
        const float crossGap = (s->rowGap > 0.0f) ? s->rowGap : gap;
        float cursorX = el->x + s->paddingLeft + ((s->orientation == UI_STACK_HORIZONTAL) ? mainStart : 0.0f);
        float cursorY = el->y + s->paddingTop  + ((s->orientation == UI_STACK_HORIZONTAL) ? 0.0f : mainStart);
        const int horizWrap = s->wrap && !s->freeLayout && s->orientation == UI_STACK_HORIZONTAL;
        const int vertWrap  = s->wrap && !s->freeLayout && s->orientation == UI_STACK_VERTICAL;
        float lineCross0 = (horizWrap) ? cursorY : cursorX;
        float lineCrossMax = 0.0f;
        StackWrapRow rowBuf[STACK_WRAP_ROW];
        int rowCount = 0;
        const int useRoundedClip = !s->freeLayout && el->overflowClip && el->width && el->height
            && *el->width > 0.0f && *el->height > 0.0f
            && (el->clipRadius > 0.0f || s->radius > 0.0f);
        const float maskRadius = el->clipRadius > 0.0f ? el->clipRadius : s->radius;
#define STACK_FLUSH_ROW() do { \
            if (rowCount > 0) { \
                StackWrapRowCrossAlign(s, s->orientation == UI_STACK_HORIZONTAL ? 1 : 0, \
                    (s->orientation == UI_STACK_HORIZONTAL) ? innerH : innerW, \
                    lineCross0, rowBuf, rowCount); \
                rowCount = 0; \
                lineCrossMax = 0.0f; \
            } \
        } while (0)
        /* Flex-grow: distribute spare main-axis space among children. */
        float* flexExtra = NULL;
        float totalGrow = 0.0f;
        int visFlexN = 0;
        float mainUsedFlex = 0.0f;
        // Free-layout children overlap and do not consume main-axis space.
        for (int fi = 0; !s->freeLayout && fi < s->items->count; fi++) {
            UIWidget* it = s->items->children[fi];
            if (!it || !it->visible) continue;
            visFlexN++;
            mainUsedFlex += (s->orientation == UI_STACK_HORIZONTAL)
                ? (it->width ? *it->width : 0.0f) + it->marginLeft + it->marginRight
                : (it->height ? *it->height : 0.0f) + it->marginTop + it->marginBottom;
            totalGrow += it->flexGrow;
        }
        const float mainAvailFlex = (s->orientation == UI_STACK_HORIZONTAL) ? innerW : innerH;
        const float gapTotal = s->spacing * (float)(visFlexN > 0 ? visFlexN - 1 : 0);
        float flexFree = mainAvailFlex - mainUsedFlex - gapTotal;
        if (flexFree < -0.5f) {
            const float deficit = -flexFree;
            float shrinkWeight = 0.0f;
            for (int fi = 0; fi < s->items->count; fi++) {
                UIWidget* it = s->items->children[fi];
                if (!it || !it->visible) continue;
                const float base = (s->orientation == UI_STACK_HORIZONTAL)
                    ? (it->width ? *it->width : 0.0f)
                    : (it->height ? *it->height : 0.0f);
                const float sh = it->flexShrink > 0.0f ? it->flexShrink : 0.0f;
                if (sh > 0.0f && base > 0.0f) shrinkWeight += sh * base;
            }
            if (shrinkWeight > 0.0f) {
                for (int fi = 0; fi < s->items->count; fi++) {
                    UIWidget* it = s->items->children[fi];
                    if (!it || !it->visible) continue;
                    const float sh = it->flexShrink > 0.0f ? it->flexShrink : 0.0f;
                    if (sh <= 0.0f) continue;
                    const float base = (s->orientation == UI_STACK_HORIZONTAL)
                        ? (it->width ? *it->width : 0.0f)
                        : (it->height ? *it->height : 0.0f);
                    if (base <= 0.0f) continue;
                    float cut = deficit * (sh * base / shrinkWeight);
                    float newSz = base - cut;
                    if (s->orientation == UI_STACK_HORIZONTAL) {
                        newSz = UIWidget_ClampWidth(it, newSz);
                        if (it->width) *it->width = newSz;
                    } else {
                        newSz = UIWidget_ClampHeight(it, newSz);
                        if (it->height) *it->height = newSz;
                    }
                }
                mainUsedFlex = 0.0f;
                for (int fi = 0; fi < s->items->count; fi++) {
                    UIWidget* it = s->items->children[fi];
                    if (!it || !it->visible) continue;
                    mainUsedFlex += (s->orientation == UI_STACK_HORIZONTAL)
                        ? (it->width ? *it->width : 0.0f) + it->marginLeft + it->marginRight
                        : (it->height ? *it->height : 0.0f) + it->marginTop + it->marginBottom;
                }
                flexFree = mainAvailFlex - mainUsedFlex - gapTotal;
            }
        }
        if (totalGrow > 0.0f && flexFree > 0.0f) {
            flexExtra = (float*)calloc((size_t)s->items->count, sizeof(float));
            if (flexExtra) {
                for (int fi = 0; fi < s->items->count; fi++) {
                    UIWidget* it = s->items->children[fi];
                    if (!it || !it->visible || it->flexGrow <= 0.0f) continue;
                    flexExtra[fi] = flexFree * (it->flexGrow / totalGrow);
                }
            }
        }
        float flowEnd = 0.0f;   // furthest visible content on the main axis
        int   shrunk  = 0;      // a hidden item (here or deeper) freed room
        for (int i = 0; i < s->items->count; i++) {
            UIWidget* item = s->items->children[i];
            if (!item) continue;
            if (!item->visible) { shrunk = 1; continue; }
            // Free layout: don't flow — render each item at its own explicit
            // x/y relative to this stack (e.g. overlays inside a positioned
            // HUD). Parent origin is added so nested freeLayout stacks work;
            // a root canvas at (0,0) keeps window-absolute coords unchanged.
            // Save/restore so we don't mutate authored local coords across frames
            // (would accumulate) and hit-tests see the same absolute box we drew.
            if (s->freeLayout) {
                float localX, localY;
                FreeLayoutTakeLocal(item, &localX, &localY);
                // Resolve parent-relative anchors against THIS stack (`el`),
                // not a possibly-stale/NULL alignment target. Nested
                // `anchor: center` inside freeLayout (MouseArea cards, HUD
                // chips) was landing at local (0,0) when Align no-op'd.
                if (item->alignment && item->width && item->height &&
                    el->width && el->height) {
                    if (UIWidget_GetParent(item) != el)
                        UIWidget_SetParent(item, el);
                    UIAlignment* a = (UIAlignment*)item->alignment;
                    a->horizontal.target_widget = el;
                    a->vertical.target_widget = el;
                    const float iw = *item->width;
                    const float ih = *item->height;
                    const float pw = *el->width  - s->paddingLeft - s->paddingRight;
                    const float ph = *el->height - s->paddingTop  - s->paddingBottom;
                    switch (a->horizontal.value) {
                        case UI_ALIGN_H_LEFT:
                            localX = item->marginLeft;
                            break;
                        case UI_ALIGN_H_CENTER:
                            localX = (pw - iw) * 0.5f
                                   + item->marginLeft - item->marginRight;
                            break;
                        case UI_ALIGN_H_RIGHT:
                            localX = pw - iw - item->marginRight;
                            break;
                        default: break;
                    }
                    switch (a->vertical.value) {
                        case UI_ALIGN_V_TOP:
                            localY = item->marginTop;
                            break;
                        case UI_ALIGN_V_CENTER:
                            localY = (ph - ih) * 0.5f
                                   + item->marginTop - item->marginBottom;
                            break;
                        case UI_ALIGN_V_BOTTOM:
                            localY = ph - ih - item->marginBottom;
                            break;
                        default: break;
                    }
                }
                FreeLayoutCommit(item, el->x + s->paddingLeft, el->y + s->paddingTop,
                                 localX, localY);
                // Draw without re-running Align (would use absolute parent
                // coords that we already applied as local→abs above).
                {
                    UIAlignment* saved = item->alignment;
                    item->alignment = NULL;
                    RenderSingleWidget(window, item);
                    item->alignment = saved;
                }
                // Keep ABSOLUTE x/y for hit-testing between frames. Restoring
                // local here left MouseArea hit surfaces at (0,0) and stole
                // every toolbar/sidebar click (freeLayout cards pile at origin).
                continue;
            }
            float iw = item->width  ? *item->width  : 0.0f;
            float ih = item->height ? *item->height : 0.0f;
            if (flexExtra) {
                const float extra = flexExtra[i];
                if (extra > 0.0f) {
                    if (s->orientation == UI_STACK_HORIZONTAL) {
                        iw = UIWidget_ClampWidth(item, iw + extra);
                        if (!item->width) {
                            item->width = (float*)malloc(sizeof(float));
                            if (item->width) *item->width = iw;
                        } else *item->width = iw;
                    } else {
                        ih = UIWidget_ClampHeight(item, ih + extra);
                        if (!item->height) {
                            item->height = (float*)malloc(sizeof(float));
                            if (item->height) *item->height = ih;
                        } else *item->height = ih;
                    }
                }
            }
            const float mL = item->marginLeft, mT = item->marginTop;
            const float mR = item->marginRight, mB = item->marginBottom;
            // A child's `selfAlign` (1=start,2=center,3=end) overrides the
            // stack's `align` for that child only; 0 = inherit the stack.
            int ea = item->selfAlign ? (item->selfAlign - 1) : s->align;
            if (ea == UI_STACK_ALIGN_STRETCH) {
                if (s->orientation == UI_STACK_VERTICAL) {
                    const float tw = UIWidget_ClampWidth(item, innerW - mL - mR);
                    if (!item->width) {
                        item->width = (float*)malloc(sizeof(float));
                        if (item->width) *item->width = tw;
                    } else *item->width = tw;
                    iw = tw;
                } else {
                    const float th = UIWidget_ClampHeight(item, innerH - mT - mB);
                    if (!item->height) {
                        item->height = (float*)malloc(sizeof(float));
                        if (item->height) *item->height = th;
                    } else *item->height = th;
                    ih = th;
                }
            }
            // Anchored child: Align owns position; still advance the flow cursor.
            if (item->alignment) {
                if (UIWidget_GetParent(item) != el)
                    UIWidget_SetParent(item, el);
                RenderSingleWidget(window, item);
                if (s->orientation == UI_STACK_HORIZONTAL) {
                    cursorX += mL + iw + mR + gap;
                    flowEnd = SDL_max(flowEnd, cursorX - el->x - gap + mR);
                } else {
                    cursorY += mT + ih + mB + gap;
                    flowEnd = SDL_max(flowEnd, cursorY - el->y - gap + mB);
                }
                continue;
            }
            if (s->orientation == UI_STACK_HORIZONTAL) {
                const float ew = ih + mT + mB; // cross extent incl. margins
                const float lineMainStart = el->x + s->paddingLeft + mainStart;
                if (horizWrap && innerW > 0.0f
                    && cursorX > lineMainStart + 0.5f
                    && cursorX + mL + iw + mR > lineMainStart + innerW + 0.5f) {
                    STACK_FLUSH_ROW();
                    cursorY += lineCrossMax + crossGap;
                    lineCross0 = cursorY;
                    cursorX = lineMainStart;
                }
                float off = 0.0f;
                if (!horizWrap) {
                    off = (ea == UI_STACK_ALIGN_CENTER) ? (innerH - ew) * 0.5f
                      : (ea == UI_STACK_ALIGN_END)    ? (innerH - ew)
                      : (ea == UI_STACK_ALIGN_STRETCH) ? 0.0f
                      : 0.0f;
                    if (off < 0.0f) off = 0.0f;
                }
                cursorX += mL;
                item->x = cursorX;
                item->y = cursorY + off + mT;
                if (horizWrap && rowCount < STACK_WRAP_ROW) {
                    rowBuf[rowCount].w = item;
                    rowBuf[rowCount].crossSz = ew;
                    rowBuf[rowCount].ea = ea;
                    rowBuf[rowCount].mainPos = cursorX;
                    rowCount++;
                    lineCrossMax = SDL_max(lineCrossMax, ew);
                }
                if (!useRoundedClip)
                    RenderSingleWidget(window, item);
                const float fw = StackFlowSize(item, 1);
                if (fw < iw) shrunk = 1;
                flowEnd = SDL_max(flowEnd, item->x - el->x + fw + mR);
                if (horizWrap)
                    flowEnd = SDL_max(flowEnd, cursorY + lineCrossMax - el->y);
                cursorX += iw + mR + gap;
            } else {
                const float ew = iw + mL + mR;
                const float lineMainStart = el->y + s->paddingTop + mainStart;
                if (vertWrap && innerH > 0.0f
                    && cursorY > lineMainStart + 0.5f
                    && cursorY + mT + ih + mB > lineMainStart + innerH + 0.5f) {
                    STACK_FLUSH_ROW();
                    cursorX += lineCrossMax + crossGap;
                    lineCross0 = cursorX;
                    cursorY = lineMainStart;
                }
                float off = 0.0f;
                if (!vertWrap) {
                    off = (ea == UI_STACK_ALIGN_CENTER) ? (innerW - ew) * 0.5f
                      : (ea == UI_STACK_ALIGN_END)    ? (innerW - ew)
                      : 0.0f;
                    if (off < 0.0f) off = 0.0f;
                }
                cursorY += mT;
                item->x = cursorX + off + mL;
                item->y = cursorY;
                if (vertWrap && rowCount < STACK_WRAP_ROW) {
                    rowBuf[rowCount].w = item;
                    rowBuf[rowCount].crossSz = ew;
                    rowBuf[rowCount].ea = ea;
                    rowBuf[rowCount].mainPos = cursorY;
                    rowCount++;
                    lineCrossMax = SDL_max(lineCrossMax, ew);
                }
                if (!useRoundedClip)
                    RenderSingleWidget(window, item);
                const float fh = StackFlowSize(item, 0);
                if (fh < ih) shrunk = 1;
                flowEnd = SDL_max(flowEnd, item->y - el->y + fh + mB);
                if (vertWrap)
                    flowEnd = SDL_max(flowEnd, cursorX + lineCrossMax - el->x);
                cursorY += ih + mB + gap;
            }
        }
        STACK_FLUSH_ROW();
        if (useRoundedClip) {
            const int tw = (int)ceilf(*el->width);
            const int th = (int)ceilf(*el->height);
            SDL_Texture* scratch = (tw > 0 && th > 0)
                ? SDL_CreateTexture(window->sdlRenderer, SDL_PIXELFORMAT_RGBA32,
                                    SDL_TEXTUREACCESS_TARGET, tw, th)
                : NULL;
            if (scratch) {
                const SDL_BlendMode kDstIn = SDL_ComposeCustomBlendMode(
                    SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                    SDL_BLENDOPERATION_ADD,
                    SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                    SDL_BLENDOPERATION_ADD);
                SDL_SetTextureBlendMode(scratch, SDL_BLENDMODE_BLEND);
                SDL_Texture* prevTarget = SDL_GetRenderTarget(window->sdlRenderer);
                FlushRenderBatch(window->sdlRenderer);
                SDL_SetRenderTarget(window->sdlRenderer, scratch);
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                SDL_RenderClear(window->sdlRenderer);
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                for (int ri = 0; ri < s->items->count; ri++) {
                    UIWidget* item = s->items->children[ri];
                    if (!item || !item->visible) continue;
                    const float ox = item->x, oy = item->y;
                    item->x = ox - el->x;
                    item->y = oy - el->y;
                    RenderSingleWidget(window, item);
                    item->x = ox;
                    item->y = oy;
                }
                SDL_Texture* mask = SDL_CreateTexture(window->sdlRenderer,
                    SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
                if (mask) {
                    SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderTarget(window->sdlRenderer, mask);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                    SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                    SDL_RenderClear(window->sdlRenderer);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                    SDL_FRect maskRect = { 0, 0, *el->width, *el->height };
                    const UIColor white = { 255, 255, 255, 1.0f };
                    DrawRoundedRectFill(window->sdlRenderer, maskRect, white, maskRadius);
                    SDL_SetRenderTarget(window->sdlRenderer, scratch);
                    SDL_SetTextureBlendMode(mask, kDstIn);
                    SDL_FRect full = { 0, 0, *el->width, *el->height };
                    SDL_RenderTexture(window->sdlRenderer, mask, NULL, &full);
                    SDL_DestroyTexture(mask);
                }
                SDL_SetRenderTarget(window->sdlRenderer, prevTarget);
                SDL_FRect dst = { el->x, el->y, *el->width, *el->height };
                SDL_RenderTexture(window->sdlRenderer, scratch, NULL, &dst);
                SDL_DestroyTexture(scratch);
            }
        }
#undef STACK_FLUSH_ROW
        // 0 = "use the box": only report a smaller extent when hidden items
        // actually freed room, so fixed-size rows keep their full size.
        // Always publish the visible main-axis extent. Scroll viewports read
        // this to keep contentH in sync after images/layout settle — previously
        // only "shrunk" stacks reported it, so mobile pages with late-loaded
        // media could stick at a short contentH and refuse to pan.
        s->__flowExtent = (!s->freeLayout && flowEnd > 0.0f)
            ? flowEnd + ((s->orientation == UI_STACK_HORIZONTAL) ? s->paddingRight : s->paddingBottom)
            : 0.0f;
        (void)shrunk;
        if (__stClip) {
            FlushRenderBatch(window->sdlRenderer);
            UILogicalClip_Pop();
            SDL_SetRenderClipRect(window->sdlRenderer, __stHadClip ? &__stPrevClip : NULL);
        }
        free(flexExtra);
}

// Glass: a styled container. Where the OS provides a native region backdrop
// (Acrylic / Liquid Glass / Vibrancy / KDE region) the compositor draws the
// blur behind the transparent window, and this widget only paints the tint +
// edge highlight on top. Where there is no native effect (incl. every browser
// build), the in-app path simulates each material: mip blur + optional liquid
// refraction/chroma + vibrancy saturate/state + acrylic grain.
static void RenderWidget_Glass(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIGlass* g = (UIGlass*)base;
        if (!g->items) return;
        UIChildren_SortByZ(g->items);

        // --- glass background (in-app blur + tint + soft edge highlight) ---
        if (el->width && el->height && *el->width > 0 && *el->height > 0) {
            g_tempRect1.x = el->x;
            g_tempRect1.y = el->y;
            g_tempRect1.w = *el->width;
            g_tempRect1.h = *el->height;

            // Global glass switch: when OFF, the widget renders as a SOLID panel
            // (full-opacity tint, no blur) so a Glass{} can stand in for a plain
            // panel and the app flips "translucent" live. The global blur scale is
            // the intensity / "power" knob.
            const int   glassOn    = UIGlass_GetGlobalEnabled();
            const float blurScale  = UIGlass_GetGlobalBlurScale();
            const float tintScale  = UIGlass_GetGlobalTintScale();

            UIBackdropMaterial mat = g->material;
#if defined(MOCIDA_WEB)
            // Browser has no OS compositor materials — fold window-wide / auto
            // into the liquid-glass simulation so Glass always frosts content.
            if (mat == UI_BACKDROP_AUTO ||
                mat == UI_BACKDROP_MICA ||
                mat == UI_BACKDROP_MICA_ALT ||
                mat == UI_BACKDROP_KDE_BLUR_WINDOW) {
                mat = UI_BACKDROP_LIQUID_GLASS;
            }
#endif
            const int isLiquid =
                (mat == UI_BACKDROP_LIQUID_GLASS);
            const int isVibrancy =
                (mat == UI_BACKDROP_VIBRANCY_SIDEBAR ||
                 mat == UI_BACKDROP_VIBRANCY_HEADER  ||
                 mat == UI_BACKDROP_VIBRANCY_MENU    ||
                 mat == UI_BACKDROP_VIBRANCY_POPOVER ||
                 mat == UI_BACKDROP_VIBRANCY_HUD);
            const int isAcrylic =
                (mat == UI_BACKDROP_ACRYLIC ||
                 mat == UI_BACKDROP_ACRYLIC_LEGACY);

            float recipeBlur = g->blurPx;
            float recipeRefr = g->refraction;
            float recipeNoise = g->noise;
            float recipeTintOp = g->tintOpacity;
            float glowA = 0.16f;
            float edgeA = 0.08f;
            float satA = 0.0f; // vibrancy "saturate()" lift

            if (isLiquid) {
                if (recipeRefr < 0.01f) recipeRefr = 0.42f;
                glowA = 0.30f;
                edgeA = 0.20f;
                satA = 0.04f;
                if (recipeNoise < 0.001f) recipeNoise = 0.05f;
            } else if (isVibrancy) {
                // CSS-like backdrop-filter: blur() saturate(1.4–1.8)
                satA = (mat == UI_BACKDROP_VIBRANCY_HUD) ? 0.10f : 0.07f;
                glowA = 0.20f;
                edgeA = 0.12f;
                if (recipeNoise < 0.001f)
                    recipeNoise = (mat == UI_BACKDROP_VIBRANCY_HUD) ? 0.14f : 0.04f;
                if (g->vibrancyState == UI_VIBRANCY_INACTIVE) {
                    recipeBlur *= 0.75f;
                    recipeTintOp *= 0.72f;
                    satA *= 0.5f;
                } else if (g->vibrancyState == UI_VIBRANCY_PRESSED) {
                    recipeTintOp *= 1.12f;
                    satA *= 1.2f;
                }
            } else if (isAcrylic) {
                glowA = 0.14f;
                edgeA = 0.10f;
                if (recipeNoise < 0.001f) recipeNoise = 0.16f;
            }

            const float effBlur = glassOn ? (recipeBlur * blurScale) : 0.0f;
            float effTintOp = glassOn ? (recipeTintOp * tintScale) : 1.0f;
            if (effTintOp > 1.0f) effTintOp = 1.0f;

            // Real backdrop blur (+ liquid refraction when requested). Skipped
            // for window-wide OS materials on native — compositor owns those.
            if (effBlur >= 1.0f && !UIBackdropMaterial_IsWindowWide(mat)) {
                const float refr = (glassOn && isLiquid) ? recipeRefr : 0.0f;
                DrawGlassBackdropBlur(window->sdlRenderer, g_tempRect1, effBlur, refr, g->radius);
            }

            // thin/regular/thick nudge the painted opacity a little (glass only).
            float thick = (g->thickness == UI_GLASS_THIN)  ? 0.8f
                        : (g->thickness == UI_GLASS_THICK) ? 1.25f
                        :                                     1.0f;

            UIColor fillC = g->tint;
            if (glassOn) {
                fillC.a *= effTintOp * thick * op;
            } else {
                // Translucent Popups OFF → opaque panel color, no see-through.
                fillC.a = op;
            }
            if (fillC.a > 1.0f) fillC.a = 1.0f;

            // Specular top highlight — stronger for liquid glass (fresnel rim).
            if (glassOn && g->radius >= 1.0f) {
                SDL_FRect topGlow = g_tempRect1;
                topGlow.h = SDL_max(1.0f, g->radius * (isLiquid ? 0.85f : 0.6f));
                if (topGlow.h > g_tempRect1.h * 0.28f) topGlow.h = g_tempRect1.h * 0.28f;
                UIColor glowC = (UIColor){ 255, 255, 255, glowA * op };
                DrawRoundedRectFill(window->sdlRenderer, topGlow, glowC, g->radius);
                if (isLiquid) {
                    // Thin bottom rim catch-light (liquid-glass demos).
                    SDL_FRect botGlow = g_tempRect1;
                    botGlow.h = SDL_max(1.0f, g->radius * 0.35f);
                    if (botGlow.h > g_tempRect1.h * 0.15f) botGlow.h = g_tempRect1.h * 0.15f;
                    botGlow.y = g_tempRect1.y + g_tempRect1.h - botGlow.h;
                    UIColor botC = (UIColor){ 255, 255, 255, 0.08f * op };
                    DrawRoundedRectFill(window->sdlRenderer, botGlow, botC, g->radius);
                }
            }

            // Tint fill + edge. fillC MUST be painted — a prior change passed a
            // fully transparent fill here, so Glass{} never covered the content
            // behind it (Translucent Popups OFF still looked see-through).
            UIColor edgeC = glassOn
                ? (UIColor){ 255, 255, 255, edgeA * op }
                : (UIColor){ 255, 255, 255, 0.12f * op };
            DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1,
                                      fillC, g->radius, 1, edgeC);

            // Vibrancy saturate lift — soft white wash so midtones pop through
            // the frost (CSS `backdrop-filter: … saturate()` stand-in).
            if (glassOn && satA > 0.001f) {
                UIColor satC = (UIColor){ 255, 255, 255, satA * op };
                DrawRoundedRectFill(window->sdlRenderer, g_tempRect1, satC, g->radius);
            }

            // Subtle grain for Acrylic / Vibrancy / Liquid Glass.
            const int supportsNoise =
                (UIBackdropMaterial_SupportedProps(mat) & UI_GLASS_PROP_NOISE) != 0
                || isLiquid || isVibrancy || isAcrylic;
            if (glassOn && supportsNoise && recipeNoise > 0.001f) {
                int nw = (int)(g_tempRect1.w * 0.5f + 0.5f);
                int nh = (int)(g_tempRect1.h * 0.5f + 0.5f);
                if (nw < 4) nw = 4;
                if (nh < 4) nh = 4;
                SDL_Texture* noise = GetGlassNoiseTexture(window->sdlRenderer, nw, nh);
                if (noise) {
                    SDL_SetTextureBlendMode(noise, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureAlphaMod(noise, (Uint8)(recipeNoise * 40.0f * op));
                    SDL_SetTextureScaleMode(noise, SDL_SCALEMODE_LINEAR);
                    SDL_RenderTexture(window->sdlRenderer, noise, NULL, &g_tempRect1);
                }
            }
        }

        // --- children layout (identical to RenderWidget_Stack) ---
        const float innerW = (el->width  ? *el->width  : 0.0f) - g->paddingLeft - g->paddingRight;
        const float innerH = (el->height ? *el->height : 0.0f) - g->paddingTop  - g->paddingBottom;
        float mainStart = 0.0f, betweenGap = 0.0f;
        if (g->justify != UI_STACK_JUSTIFY_START) {
            int   visN     = 0;
            float mainUsed = 0.0f;
            for (int i = 0; i < g->items->count; i++) {
                UIWidget* it = g->items->children[i];
                if (!it || !it->visible) continue;
                mainUsed += (g->orientation == UI_STACK_HORIZONTAL)
                          ? (it->width  ? *it->width  : 0.0f) + it->marginLeft + it->marginRight
                          : (it->height ? *it->height : 0.0f) + it->marginTop  + it->marginBottom;
                visN++;
            }
            const float mainAvail = (g->orientation == UI_STACK_HORIZONTAL) ? innerW : innerH;
            if (g->justify == UI_STACK_JUSTIFY_BETWEEN) {
                if (visN > 1) betweenGap = (mainAvail - mainUsed) / (float)(visN - 1);
                if (betweenGap < g->spacing) betweenGap = g->spacing;
            } else {
                const float content = mainUsed + g->spacing * (float)(visN > 0 ? visN - 1 : 0);
                float slack = mainAvail - content;
                if (slack < 0.0f) slack = 0.0f;
                mainStart = (g->justify == UI_STACK_JUSTIFY_CENTER) ? slack * 0.5f : slack;
            }
        }
        const float gap = (g->justify == UI_STACK_JUSTIFY_BETWEEN) ? betweenGap : g->spacing;
        float cursorX = el->x + g->paddingLeft + ((g->orientation == UI_STACK_HORIZONTAL) ? mainStart : 0.0f);
        float cursorY = el->y + g->paddingTop  + ((g->orientation == UI_STACK_HORIZONTAL) ? 0.0f : mainStart);
        for (int i = 0; i < g->items->count; i++) {
            UIWidget* item = g->items->children[i];
            if (!item || !item->visible) continue;
            // Same parent-local freeLayout contract as UIStack (see above).
            if (g->freeLayout) {
                float localX, localY;
                FreeLayoutTakeLocal(item, &localX, &localY);
                FreeLayoutCommit(item, el->x + g->paddingLeft, el->y + g->paddingTop,
                                 localX, localY);
                RenderSingleWidget(window, item);
                // Keep absolute for hit-testing (same as UIStack freeLayout).
                continue;
            }
            const float iw = item->width  ? *item->width  : 0.0f;
            const float ih = item->height ? *item->height : 0.0f;
            const float mL = item->marginLeft, mT = item->marginTop;
            const float mR = item->marginRight, mB = item->marginBottom;
            const int ea = item->selfAlign ? (item->selfAlign - 1) : g->align;
            if (g->orientation == UI_STACK_HORIZONTAL) {
                const float ew = ih + mT + mB;
                float off = (ea == UI_STACK_ALIGN_CENTER) ? (innerH - ew) * 0.5f
                          : (ea == UI_STACK_ALIGN_END)    ? (innerH - ew)
                          : (ea == UI_STACK_ALIGN_STRETCH) ? 0.0f
                          :                                  0.0f;
                if (off < 0.0f) off = 0.0f;
                cursorX += mL;
                item->x = cursorX;
                item->y = cursorY + off + mT;
                RenderSingleWidget(window, item);
                cursorX += iw + mR + gap;
            } else {
                const float ew = iw + mL + mR;
                float off = (ea == UI_STACK_ALIGN_CENTER) ? (innerW - ew) * 0.5f
                          : (ea == UI_STACK_ALIGN_END)    ? (innerW - ew)
                          :                                  0.0f;
                if (off < 0.0f) off = 0.0f;
                cursorY += mT;
                item->x = cursorX + off + mL;
                item->y = cursorY;
                RenderSingleWidget(window, item);
                cursorY += ih + mB + gap;
            }
        }
}

static void RenderWidget_Dialog(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIDialog* d = (UIDialog*)base;
        if (!d->visible || !el->width || !el->height) return;

        SDL_FRect full = { el->x, el->y, *el->width, *el->height };
        UIColor backdrop = d->backdropColor; backdrop.a *= op;
        DrawRoundedRectFill(window->sdlRenderer, full, backdrop, 0.0f);

        const float cx = el->x + (*el->width  - d->cardW) * 0.5f;
        const float cy = el->y + (*el->height - d->cardH) * 0.5f;
        SDL_FRect card = { cx, cy, d->cardW, d->cardH };

        UIColor cc = d->cardColor; cc.a *= op;
        // Drop a shadow under the card so it pops off the backdrop.
        UIShadow dropSh = {
            .offsetX = 0.0f, .offsetY = 14.0f,
            .blur    = 32.0f, .spread = -6.0f,
            .color   = { 0, 0, 0, 0.4f * op }
        };
        DrawDropShadow(window->sdlRenderer, card, d->radius, dropSh);
        DrawRoundedRectWithBorder(window->sdlRenderer, card, cc, d->radius, 0,
                                  (UIColor){0,0,0,0.0f});

        // Content children: positioned relative to the card top-left.
        if (d->content) {
            for (int i = 0; i < d->content->count; i++) {
                UIWidget* c = d->content->children[i];
                if (!c) continue;
                // Store absolute coords during render so mouse hit-tests
                // and event handlers see them correctly.
                const float storedX = c->x;
                const float storedY = c->y;
                c->x = cx + storedX;
                c->y = cy + storedY;
                RenderSingleWidget(window, c);
                c->x = storedX;
                c->y = storedY;
            }
        }
}

static void RenderWidget_TabView(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UITabView* tv = (UITabView*)base;
        if (!el->width || !el->height || tv->tabCount <= 0) return;

        const float W = *el->width;
        const float H = *el->height;
        const float headerH = tv->tabHeight;

        // Body panel underneath.
        SDL_FRect panel = { el->x, el->y + headerH, W, H - headerH };
        UIColor panelC = tv->panelBg; panelC.a *= op;
        DrawRoundedRectFill(window->sdlRenderer, panel, panelC, tv->radius);

        // Header row.
        const float tabW = W / (float)tv->tabCount;
        // Rasterize labels at g_textSS× (laid out in logical units below) so
        // they stay crisp under SSAA.
        TTF_Font* font = (tv->fontFamily && tv->fontSize > 0.0f)
            ? GetFont(tv->fontFamily, tv->fontSize * g_textSS) : NULL;
        // Cached fonts are shared across all widgets — reset the style
        // bits so a Bold/Italic UIText rendered earlier doesn't leak
        // into these labels (TabView has no fontStyle field).
        if (font) TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

        // If the shared font changed, drop every cached label texture so
        // they re-raster at the new face/size.
        if (tv->__titleFontCached != (void*)tv->fontFamily ||
            tv->__titleSizeCached != tv->fontSize) {
            for (int i = 0; i < tv->__titleCacheN; i++) {
                if (tv->__titleTex && tv->__titleTex[i]) {
                    SDL_DestroyTexture(tv->__titleTex[i]);
                    tv->__titleTex[i] = NULL;
                }
            }
            tv->__titleFontCached = (void*)tv->fontFamily;
            tv->__titleSizeCached = tv->fontSize;
        }
        // Grow the parallel cache arrays to tabCount (zero-initialised).
        if (tv->__titleCacheN < tv->tabCount) {
            SDL_Texture** nt = (SDL_Texture**)realloc(tv->__titleTex,
                                    sizeof(*nt) * tv->tabCount);
            int* na  = (int*)realloc(tv->__titleActiveCached, sizeof(int) * tv->tabCount);
            const char** ns = (const char**)realloc(tv->__titleStrCached,
                                    sizeof(*ns) * tv->tabCount);
            if (nt) tv->__titleTex = nt;
            if (na) tv->__titleActiveCached = na;
            if (ns) tv->__titleStrCached = ns;
            if (nt && na && ns) {
                for (int i = tv->__titleCacheN; i < tv->tabCount; i++) {
                    tv->__titleTex[i] = NULL;
                    tv->__titleActiveCached[i] = -1;
                    tv->__titleStrCached[i] = NULL;
                }
                tv->__titleCacheN = tv->tabCount;
            }
        }

        for (int i = 0; i < tv->tabCount; i++) {
            SDL_FRect h = { el->x + i * tabW, el->y, tabW, headerH };
            const int active = (i == tv->activeIndex);
            UIColor bg = active ? tv->tabBgActive : tv->tabBg; bg.a *= op;
            DrawRoundedRectFill(window->sdlRenderer, h, bg, tv->radius);

            if (font && tv->titles[i] && tv->__titleTex && i < tv->__titleCacheN) {
                // Rebuild this tab's label only when its text or active
                // state changed. The colour is baked at full opacity; the
                // per-frame `op` is applied via alpha-mod at blit so fading
                // a TabView doesn't invalidate the cache.
                if (!tv->__titleTex[i] ||
                    tv->__titleActiveCached[i] != active ||
                    tv->__titleStrCached[i] != tv->titles[i]) {
                    if (tv->__titleTex[i]) SDL_DestroyTexture(tv->__titleTex[i]);
                    tv->__titleTex[i] = NULL;
                    const UIColor txt = active ? tv->tabTextActive : tv->tabText;
                    SDL_Color sc = {(Uint8)txt.r,(Uint8)txt.g,(Uint8)txt.b,
                                    (Uint8)SDL_clamp((int)(txt.a*255.0f),0,255)};
                    const size_t len = strlen(tv->titles[i]);
                    SDL_Surface* surf = TTF_RenderText_Blended(font, tv->titles[i], len, sc);
                    if (surf) {
                        tv->__titleTex[i] = MakeTextTexture(window->sdlRenderer, surf);
                    }
                    tv->__titleActiveCached[i] = active;
                    tv->__titleStrCached[i] = tv->titles[i];
                }
                SDL_Texture* tex = tv->__titleTex[i];
                if (tex) {
                    float tw = 0, th = 0;
                    SDL_GetTextureSize(tex, &tw, &th);
                    tw /= g_textSS; th /= g_textSS;   // texture is g_textSS×
                    SDL_FRect dst = { h.x + (tabW - tw) * 0.5f,
                                      h.y + (headerH - th) * 0.5f,
                                      tw, th };
                    SDL_SetTextureAlphaMod(tex, (Uint8)SDL_clamp((int)(op*255.0f),0,255));
                    SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
                    SDL_SetTextureAlphaMod(tex, 255);
                }
            }
        }

        // Active panel content.
        if (tv->activeIndex >= 0 && tv->activeIndex < tv->panels->count) {
            UIWidget* p = tv->panels->children[tv->activeIndex];
            if (p) {
                const float storedX = p->x;
                const float storedY = p->y;
                p->x = el->x + storedX;
                p->y = el->y + headerH + storedY;
                // If the panel has no explicit size, give it the body
                // area so its own renderer / children know the bounds.
                EnsureWidgetSize(p, W, H - headerH);
                RenderSingleWidget(window, p);
                p->x = storedX;
                p->y = storedY;
            }
        }
}

static void RenderWidget_Rectangle(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIRectangle *rect = (UIRectangle*)base;
        if (!el->width || !el->height) return;
        g_tempRect1.x = el->x;
        g_tempRect1.y = el->y;
        g_tempRect1.w = *el->width;
        g_tempRect1.h = *el->height;
        // Rectangle margins are now consumed by the alignment pass as
        // pure outer offsets (see UIAlignment_Align). Re-applying them
        // here would double-offset the geometry and — when margin >=
        // widget dimension — collapse the render to zero, which is
        // exactly what made anchored chips with a top margin invisible.
        // Apply opacity to the fill / border colours by scaling their alpha.
        UIColor fillC   = rect->color;       fillC.a   *= op;
        UIColor borderC = rect->borderColor; borderC.a *= op;
        UIShadow sh     = rect->shadow;      sh.color.a *= op;

        const float effRadius = RectangleEffectiveRadius(rect);
        if (rect->hasShadow) {
            DrawDropShadow(window->sdlRenderer, g_tempRect1, effRadius, sh);
        }
        if (rect->hasShadow2) {
            UIShadow sh2 = rect->shadow2;
            sh2.color.a *= op;
            DrawDropShadow(window->sdlRenderer, g_tempRect1, effRadius, sh2);
        }
        const float bw = (rect->borderTop > 0.0f || rect->borderRight > 0.0f ||
                          rect->borderBottom > 0.0f || rect->borderLeft > 0.0f)
            ? SDL_max(SDL_max(rect->borderTop, rect->borderRight),
                      SDL_max(rect->borderBottom, rect->borderLeft))
            : rect->borderWidth;
        if (g_tempRect1.w > 0 && g_tempRect1.h > 0 && rect->hasGradient && el->rotation == 0.0f) {
            // 2-stop linear gradient fill (per-corner colors — honours alpha).
            const SDL_FColor gc1 = { rect->gradColor1.r / 255.0f, rect->gradColor1.g / 255.0f,
                                     rect->gradColor1.b / 255.0f, rect->gradColor1.a * op };
            const SDL_FColor gc2 = { rect->gradColor2.r / 255.0f, rect->gradColor2.g / 255.0f,
                                     rect->gradColor2.b / 255.0f, rect->gradColor2.a * op };
            const int mode = rect->gradMode ? rect->gradMode : (rect->gradHorizontal ? 1 : 0);
            if (mode == 4)
                DrawRadialGradientRect(window->sdlRenderer, g_tempRect1, gc1, gc2);
            else if (mode == 5)
                DrawConicGradientRect(window->sdlRenderer, g_tempRect1, gc1, gc2);
            else
                DrawLinearGradientRect(window->sdlRenderer, g_tempRect1, gc1, gc2, mode);
            if (bw > 0.0f && rect->borderStyle == 0) {
                UIColor clear = { 0, 0, 0, 0.0f };
                DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1, clear,
                                          effRadius, (int)bw, borderC);
            } else if (bw > 0.0f) {
                DrawStyledRectBorder(window->sdlRenderer, g_tempRect1, borderC,
                                     rect->borderStyle, bw);
            }
        } else if (g_tempRect1.w > 0 && g_tempRect1.h > 0) {
            // Rotated path: render the rect's shape into an offscreen
            // target at 4× resolution, then RenderTextureRotated it onto
            // the final destination. The 4× supersample + the linear
            // downsample during the rotated blit gives ~16:1 effective
            // AA per output pixel, enough to kill the diagonal stair-
            // step ("serrilhado") that even 2× still showed on the
            // rounded corners at the small rotation angles the logo
            // uses. Shadows are drawn upright by the call above — the
            // rect rotates over them.
            if (el->rotation != 0.0f) {
                // Rasterise the rotated rect with analytic per-pixel
                // coverage AA at the screen resolution. This avoids
                // the bilinear-sampling stair-step on the rounded
                // corners that texture rotation produces at small
                // angles. Border in rotation mode isn't supported yet
                // — fall back to the unrotated path if one is set.
                if (rect->borderWidth <= 0.0f) {
                    DrawRotatedRoundedRectFill(window->sdlRenderer,
                                               g_tempRect1,
                                               el->rotation,
                                               rect->radius,
                                               fillC);
                    return;
                }
                // Borderless fallback: draw upright if the caller
                // really did want a border + rotation.
            }
            if (fabsf(g_tempRect1.w - g_tempRect1.h) < 0.5f &&
                fabsf(effRadius - g_tempRect1.w/2) < 0.5f) {
                float centerX = g_tempRect1.x + g_tempRect1.w/2;
                float centerY = g_tempRect1.y + g_tempRect1.h/2;
                float radius  = g_tempRect1.w/2;
                if (bw > 0.0f && rect->borderStyle == 0) {
                    DrawCircle(window->sdlRenderer, centerX, centerY, radius, borderC);
                    radius -= bw;
                }
                if (radius > 0) {
                    DrawCircle(window->sdlRenderer, centerX, centerY, radius, fillC);
                }
                if (bw > 0.0f && rect->borderStyle != 0)
                    DrawStyledRectBorder(window->sdlRenderer, g_tempRect1, borderC,
                                         rect->borderStyle, bw);
            } else {
                const int perCorner = (rect->radiusTL > 0.0f || rect->radiusTR > 0.0f ||
                                       rect->radiusBR > 0.0f || rect->radiusBL > 0.0f) &&
                    (fabsf(rect->radiusTL - rect->radiusTR) > 0.5f ||
                     fabsf(rect->radiusTL - rect->radiusBR) > 0.5f ||
                     fabsf(rect->radiusTL - rect->radiusBL) > 0.5f);
                if (rect->borderStyle == 0) {
                    if (perCorner) {
                        DrawRoundedRectFillCorners(window->sdlRenderer, g_tempRect1, fillC,
                                                 rect->radiusTL, rect->radiusTR,
                                                 rect->radiusBR, rect->radiusBL);
                        if (bw > 0.0f) {
                            UIColor clear = { 0, 0, 0, 0.0f };
                            DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1, clear,
                                                      effRadius, (int)bw, borderC);
                        }
                    } else {
                        DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1,
                                                  fillC, effRadius,
                                                  (int)bw, borderC);
                    }
                } else {
                    if (perCorner)
                        DrawRoundedRectFillCorners(window->sdlRenderer, g_tempRect1, fillC,
                                                 rect->radiusTL, rect->radiusTR,
                                                 rect->radiusBR, rect->radiusBL);
                    else
                        DrawRoundedRectFill(window->sdlRenderer, g_tempRect1, fillC, effRadius);
                    if (bw > 0.0f)
                        DrawStyledRectBorder(window->sdlRenderer, g_tempRect1, borderC,
                                             rect->borderStyle, bw);
                }
            }
        }
        // Rectangle-as-container: render inner children top-to-bottom
        // inside the padding box. Children are absolutely positioned so
        // nested containers see on-screen coords. Each child keeps its
        // own opacity (mirrors the Stack render path).
        if (rect->children && ((UIChildren*)rect->children)->count > 0) {
            UIChildren* kids = (UIChildren*)rect->children;
            UIChildren_SortByZ(kids);
            const int __rcClip = el->clipChildren && el->width && el->height
                && *el->width > 0.0f && *el->height > 0.0f;
            bool __rcHadClip = false;
            SDL_Rect __rcPrevClip = {0, 0, 0, 0};
            if (__rcClip) {
                FlushRenderBatch(window->sdlRenderer);
                __rcHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
                if (__rcHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__rcPrevClip);
                SDL_Rect clip = {
                    (int)el->x, (int)el->y,
                    (int)ceilf(*el->width), (int)ceilf(*el->height)
                };
                if (__rcHadClip) {
                    SDL_Rect isect;
                    if (SDL_GetRectIntersection(&clip, &__rcPrevClip, &isect)) clip = isect;
                    else clip = (SDL_Rect){ __rcPrevClip.x, __rcPrevClip.y, 0, 0 };
                }
                SDL_SetRenderClipRect(window->sdlRenderer, &clip);
            }
            float cursorX = el->x + rect->paddingLeft;
            float cursorY = el->y + rect->paddingTop;
            for (int i = 0; i < kids->count; i++) {
                UIWidget* item = kids->children[i];
                if (!item || !item->visible) continue;
                const float ih = item->height ? *item->height : 0.0f;
                // Anchored children (`anchor: center` / SetAlignmentByParent):
                // Align owns x/y relative to this rect. Do NOT clobber with the
                // vertical flow cursor — that pinned icons to the top-left of
                // MouseArea/Rectangle cards even when Align ran afterwards
                // (and left them there entirely when Align was deferred).
                if (item->alignment) {
                    if (UIWidget_GetParent(item) != el)
                        UIWidget_SetParent(item, el);
                    RenderSingleWidget(window, item);
                    // Still advance the flow so a later overlay sibling that
                    // uses a negative top margin (MouseArea hit surface) lines
                    // up with the content height measured at build time.
                    cursorY += item->marginTop + ih + item->marginBottom + rect->gap;
                    continue;
                }
                // Honour the child's outer margins (vertical flow), so a child
                // can push itself away from the rect's edges / its neighbours.
                cursorY += item->marginTop;
                item->x = cursorX + item->marginLeft;
                item->y = cursorY;
                RenderSingleWidget(window, item);
                cursorY += ih + item->marginBottom + rect->gap;
            }
            if (__rcClip) {
                FlushRenderBatch(window->sdlRenderer);
                SDL_SetRenderClipRect(window->sdlRenderer, __rcHadClip ? &__rcPrevClip : NULL);
            }
        }
}

static void RenderWidget_Text(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIText *twid = (UIText*)base;
        if (!twid->text || !twid->fontFamily || !*twid->text ||
            !twid->textLength || twid->fontSize <= 0.0f) return;

        // Resolve the effective wrap width. When wrapToBounds is set we
        // follow the widget's explicit width (minus padding); otherwise
        // we use the fixed wrapWidth.
        int effWrapW = twid->wrapWidth;
        if (twid->wrapToBounds && el->width && *el->width > 0.0f) {
            int contentW = (int)(*el->width - twid->paddingLeft - twid->paddingRight);
            if (contentW > 0) effWrapW = contentW;
        }
        // Pick a wrap mode. UI_WRAP_NONE with a positive wrapWidth keeps
        // the historical "wrap by word at fixed pixel width" behaviour.
        UIWrapMode effMode = twid->wrapMode;
        if (effMode == UI_WRAP_NONE && effWrapW > 0) effMode = UI_WRAP_WORD;

        // -------- Selectable path --------
        // Lays text out per visual line (so a hit-test can map a click
        // back to a byte offset) and draws a selection highlight on
        // top. FIT does not compose with selection (scaling would skew
        // mouse picking) and is treated as NONE here.
        if (twid->selectable) {
            UIWrapMode selMode = (effMode == UI_WRAP_FIT || effMode == UI_WRAP_ELLIPSIS) ? UI_WRAP_NONE : effMode;
            int selWrapW = (selMode == UI_WRAP_NONE) ? -1 : effWrapW;
            if (selWrapW < 1) selWrapW = -1;

            TTF_Font *font = GetFont(twid->fontFamily, twid->fontSize);
            if (!font) return;
            // Hinting is set once at font load (GetFont); no need to
            // touch it per-render. Setting it again would force TTF to
            // rebuild internal glyph caches on a hit.
            TTF_SetFontStyle(font, (TTF_FontStyleFlags)twid->fontStyle);

            const int needRebuild =
                twid->__cachedTextLen  != twid->textLength ||
                twid->__cachedWrapMode != (int)selMode     ||
                twid->__cachedWrapW    != selWrapW;

            if (needRebuild) {
                if (twid->__lineTextures) {
                    for (int i = 0; i < twid->__linesLen; i++) {
                        if (twid->__lineTextures[i]) SDL_DestroyTexture(twid->__lineTextures[i]);
                    }
                }
                if (twid->__lineCharOffsets) {
                    for (int i = 0; i < twid->__linesLen; i++) {
                        free(twid->__lineCharOffsets[i]);
                    }
                }
                free(twid->__lineTextures);       twid->__lineTextures = NULL;
                free(twid->__lineStarts);         twid->__lineStarts = NULL;
                free(twid->__lineLengths);        twid->__lineLengths = NULL;
                free(twid->__lineCharOffsets);    twid->__lineCharOffsets = NULL;
                free(twid->__lineCharOffsetsLen); twid->__lineCharOffsetsLen = NULL;
                free(twid->__lineIsSoft);         twid->__lineIsSoft = NULL;
                twid->__linesLen = 0;

                int cap = 1;
                for (int i = 0; i < twid->textLength; i++) if (twid->text[i] == '\n') cap++;
                if (selWrapW > 0) cap = cap * 2 + 4;
                if (cap < 1) cap = 1;

                twid->__linesCap            = cap;
                twid->__lineTextures        = (SDL_Texture**)calloc(cap, sizeof(SDL_Texture*));
                twid->__lineStarts          = (int*)calloc(cap, sizeof(int));
                twid->__lineLengths         = (int*)calloc(cap, sizeof(int));
                twid->__lineCharOffsets     = (int**)calloc(cap, sizeof(int*));
                twid->__lineCharOffsetsLen  = (int*)calloc(cap, sizeof(int));
                twid->__lineIsSoft          = (int*)calloc(cap, sizeof(int));

                const UIColor c = twid->color;
                const SDL_Color sc = { (Uint8)c.r, (Uint8)c.g, (Uint8)c.b,
                                       (Uint8)SDL_clamp((int)(c.a * 255.0f), 0, 255) };

                int logicalStart = 0;
                for (int i = 0; i <= twid->textLength; i++) {
                    if (i < twid->textLength && twid->text[i] != '\n') continue;
                    const int lineEnd = i;
                    int segStart    = logicalStart;
                    int firstInLine = 1;

                    do {
                        int segEnd;
                        if (selWrapW <= 0 || lineEnd - segStart == 0) {
                            segEnd = lineEnd;
                        } else {
                            int w = 0, h = 0;
                            TTF_GetStringSize(font, twid->text + segStart,
                                              (size_t)(lineEnd - segStart), &w, &h);
                            if (w <= selWrapW) {
                                segEnd = lineEnd;
                            } else {
                                int lo = 1, hi = lineEnd - segStart, fit = 1;
                                while (lo <= hi) {
                                    int mid = (lo + hi) / 2;
                                    int ww = 0, hh = 0;
                                    TTF_GetStringSize(font, twid->text + segStart,
                                                      (size_t)mid, &ww, &hh);
                                    if (ww <= selWrapW) { fit = mid; lo = mid + 1; }
                                    else                 { hi = mid - 1; }
                                }
                                int cut = fit;
                                if (selMode == UI_WRAP_WORD) {
                                    int spAfter = -1;
                                    for (int k = cut; k > 0; k--) {
                                        char ch = twid->text[segStart + k - 1];
                                        if (ch == ' ' || ch == '\t') { spAfter = k; break; }
                                    }
                                    if (spAfter > 0) cut = spAfter;
                                }
                                if (cut <= 0) cut = 1;
                                segEnd = segStart + cut;
                            }
                        }

                        if (twid->__linesLen >= twid->__linesCap) {
                            int newCap = twid->__linesCap * 2;
                            if (newCap < twid->__linesLen + 1) newCap = twid->__linesLen + 8;
                            twid->__lineTextures        = (SDL_Texture**)realloc(twid->__lineTextures,        newCap * sizeof(SDL_Texture*));
                            twid->__lineStarts          = (int*)         realloc(twid->__lineStarts,          newCap * sizeof(int));
                            twid->__lineLengths         = (int*)         realloc(twid->__lineLengths,         newCap * sizeof(int));
                            twid->__lineCharOffsets     = (int**)        realloc(twid->__lineCharOffsets,     newCap * sizeof(int*));
                            twid->__lineCharOffsetsLen  = (int*)         realloc(twid->__lineCharOffsetsLen,  newCap * sizeof(int));
                            twid->__lineIsSoft          = (int*)         realloc(twid->__lineIsSoft,          newCap * sizeof(int));
                            for (int z = twid->__linesCap; z < newCap; z++) {
                                twid->__lineTextures[z]       = NULL;
                                twid->__lineStarts[z]         = 0;
                                twid->__lineLengths[z]        = 0;
                                twid->__lineCharOffsets[z]    = NULL;
                                twid->__lineCharOffsetsLen[z] = 0;
                                twid->__lineIsSoft[z]         = 0;
                            }
                            twid->__linesCap = newCap;
                        }

                        const int li     = twid->__linesLen;
                        const int segLen = segEnd - segStart;
                        twid->__lineStarts[li]  = segStart;
                        twid->__lineLengths[li] = segLen;
                        twid->__lineIsSoft[li]  = firstInLine ? 0 : 1;

                        if (segLen > 0) {
                            SDL_Surface* surf = TTF_RenderText_Blended(
                                font, twid->text + segStart, (size_t)segLen, sc);
                            if (surf) {
                                twid->__lineTextures[li] =
                                    MakeTextTexture(window->sdlRenderer, surf);
                            }
                        } else {
                            twid->__lineTextures[li] = NULL;
                        }

                        const int need = segLen + 1;
                        twid->__lineCharOffsetsLen[li] = need;
                        twid->__lineCharOffsets[li] = (int*)calloc(need, sizeof(int));
                        if (twid->__lineCharOffsets[li]) {
                            twid->__lineCharOffsets[li][0] = 0;
                            for (int k = 1; k < need; k++) {
                                int w = 0, h = 0;
                                TTF_GetStringSize(font, twid->text + segStart, (size_t)k, &w, &h);
                                twid->__lineCharOffsets[li][k] = w;
                            }
                        }

                        twid->__linesLen++;
                        firstInLine = 0;
                        segStart = segEnd;
                    } while (segStart < lineEnd);

                    logicalStart = lineEnd + 1;
                }

                twid->__cachedTextLen  = twid->textLength;
                twid->__cachedWrapMode = (int)selMode;
                twid->__cachedWrapW    = selWrapW;
            }

            // Compute the bounding box of the laid-out lines.
            const float lineMul = twid->lineHeight > 0.0f ? twid->lineHeight : 1.25f;
            const float lineH = twid->fontSize * lineMul;
            float maxLineW = 0.0f;
            for (int li = 0; li < twid->__linesLen; li++) {
                if (!twid->__lineTextures[li]) continue;
                float lw = 0, lh = 0;
                SDL_GetTextureSize(twid->__lineTextures[li], &lw, &lh);
                if (lw > maxLineW) maxLineW = lw;
            }
            const float blockW = (selWrapW > 0) ? (float)selWrapW : maxLineW;
            const float blockH = lineH * (twid->__linesLen > 0 ? twid->__linesLen : 1);

            const float pw = blockW + twid->paddingLeft + twid->paddingRight;
            const float ph = blockH + twid->paddingTop  + twid->paddingBottom;

            float alignOffsetX = 0.0f;
            if (el->width && *el->width > pw) {
                if (twid->hAlign == UI_TEXT_HALIGN_CENTER) alignOffsetX = (*el->width - pw) * 0.5f;
                else if (twid->hAlign == UI_TEXT_HALIGN_RIGHT) alignOffsetX = (*el->width - pw);
            }
            float alignOffsetY = 0.0f;
            if (el->height && *el->height > ph) {
                if (twid->vAlign == UI_TEXT_VALIGN_CENTER) alignOffsetY = (*el->height - ph) * 0.5f;
                else if (twid->vAlign == UI_TEXT_VALIGN_BOTTOM) alignOffsetY = (*el->height - ph);
            }

            g_tempRect1.x = el->x + alignOffsetX;
            g_tempRect1.y = el->y + alignOffsetY;
            g_tempRect1.w = pw;
            g_tempRect1.h = ph;

            if (twid->background && twid->background->hasShadow) {
                UIShadow sh = twid->background->shadow; sh.color.a *= op;
                DrawDropShadow(window->sdlRenderer, g_tempRect1,
                               twid->background->radius, sh);
            }
            if (twid->background) {
                UIColor bgC     = twid->background->color;       bgC.a *= op;
                UIColor borderC = twid->background->borderColor; borderC.a *= op;
                DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1,
                                          bgC, twid->background->radius,
                                          (int)twid->background->borderWidth,
                                          borderC);
            }

            const float originX = g_tempRect1.x + twid->paddingLeft;
            const float originY = g_tempRect1.y + twid->paddingTop;

            // Selection highlight (one rect per affected line).
            if (twid->selAnchor >= 0 && twid->selAnchor != twid->selCaret &&
                twid->__linesLen > 0) {
                int s = twid->selAnchor, e = twid->selCaret;
                if (s > e) { int t = s; s = e; e = t; }
                if (s < 0) s = 0;
                if (e > twid->textLength) e = twid->textLength;

                int sLine = 0, eLine = 0;
                { int lo = 0, hi = twid->__linesLen - 1;
                  while (lo < hi) {
                    int mid = (lo + hi + 1) / 2;
                    if (twid->__lineStarts[mid] <= s) lo = mid; else hi = mid - 1;
                  } sLine = lo; }
                { int lo = 0, hi = twid->__linesLen - 1;
                  while (lo < hi) {
                    int mid = (lo + hi + 1) / 2;
                    if (twid->__lineStarts[mid] <= e) lo = mid; else hi = mid - 1;
                  } eLine = lo; }

                UIColor selC = twid->selectionColor; selC.a *= op;
                for (int li = sLine; li <= eLine; li++) {
                    if (!twid->__lineCharOffsets[li]) continue;
                    int colStart = (li == sLine) ? s - twid->__lineStarts[li] : 0;
                    int colEnd   = (li == eLine) ? e - twid->__lineStarts[li]
                                                 : twid->__lineLengths[li];
                    if (colStart < 0) colStart = 0;
                    if (colEnd > twid->__lineLengths[li]) colEnd = twid->__lineLengths[li];
                    const float x1 = (float)twid->__lineCharOffsets[li][colStart];
                    const float x2 = (float)twid->__lineCharOffsets[li][colEnd];
                    const int isHardBreak = (li < eLine) &&
                        (li + 1 >= twid->__linesLen || !twid->__lineIsSoft[li + 1]);
                    const float tail = isHardBreak ? twid->fontSize * 0.4f : 0.0f;
                    SDL_FRect r = {
                        originX + x1,
                        originY + li * lineH,
                        (x2 - x1) + tail,
                        lineH
                    };
                    DrawRoundedRectFill(window->sdlRenderer, r, selC, 2.0f);
                }
            }

            // Draw the line glyph textures.
            for (int li = 0; li < twid->__linesLen; li++) {
                if (!twid->__lineTextures[li]) continue;
                float tw, th;
                SDL_GetTextureSize(twid->__lineTextures[li], &tw, &th);
                // Snap to the integer pixel grid (same reason as the button
                // label / single-line text above): a 1:1 LINEAR blit at a
                // fractional origin shaves the top/bottom rows of the glyphs.
                SDL_FRect dst = {
                    floorf(originX + 0.5f),
                    floorf(originY + li * lineH + 0.5f),
                    tw, th
                };
                SDL_SetTextureAlphaMod(twid->__lineTextures[li], (Uint8)(op * 255.0f + 0.5f));
                SDL_RenderTexture(window->sdlRenderer, twid->__lineTextures[li], NULL, &dst);
                SDL_SetTextureAlphaMod(twid->__lineTextures[li], 255);
            }
            return;
        }

        // Transparent border baked into every text texture (see the padding at
        // texture-creation below) so a scaled/filtered blit can't shave the
        // glyph's edge AA rows. Lives outside the logical glyph box.
        const int TEXT_TEX_PAD = 3;

        // Rebuild the cached texture when the width that drives wrap
        // changes (e.g. parent resized and we're following bounds). FIT
        // keeps the natural-size texture - scaling happens at draw time.
        // ELLIPSIS cuts the text for one width: recut when it changes.
        if (twid->__SDL_textTexture && effMode == UI_WRAP_ELLIPSIS &&
            twid->__ellipsisW != effWrapW) {
            SDL_DestroyTexture(twid->__SDL_textTexture);
            twid->__SDL_textTexture = NULL;
        }
        if (twid->__SDL_textTexture && effMode != UI_WRAP_NONE &&
            effMode != UI_WRAP_FIT && effMode != UI_WRAP_ELLIPSIS && effWrapW > 0) {
            float curW = 0.0f, curH = 0.0f;
            SDL_GetTextureSize(twid->__SDL_textTexture, &curW, &curH);
            // Texture is rasterized at g_textSS× (see g_textSS); compare in
            // logical units.
            if ((int)(curW / g_textSS) - 2 * TEXT_TEX_PAD > effWrapW + 1) {
                SDL_DestroyTexture(twid->__SDL_textTexture);
                twid->__SDL_textTexture = NULL;
            }
        }

        if (!twid->__SDL_textTexture) {
            // Rasterize the glyphs at g_textSS× the logical point size; the
            // texture is laid out in logical units below (its size is divided
            // by g_textSS). Keeps text crisp under SSAA without letting SDL
            // upscale (which shaves glyph edges). effWrapW is scaled to match.
            const int ss = g_textSS;
            const int effWrapWss = (effWrapW > 0) ? effWrapW * ss : effWrapW;
            TTF_Font *font = GetFont(twid->fontFamily, twid->fontSize * ss);
            if (font) {
                // Hinting set once at font load (GetFont).
                TTF_SetFontStyle(font, (TTF_FontStyleFlags)twid->fontStyle);
                // Cache a white glyph mask. Flat colors and gradients can then
                // change every frame without re-rasterizing the text.
                SDL_Color sc = {255, 255, 255, 255};
                SDL_Surface *surf = NULL;
                if (effMode == UI_WRAP_WORD && effWrapW > 0) {
                    surf = TTF_RenderText_Blended_Wrapped(font, twid->text,
                                                          twid->textLength, sc, effWrapWss);
                } else if (effMode == UI_WRAP_FIT) {
                    // FIT renders single-line at natural size; the draw
                    // step below shrinks the dest rect to fit effWrapW.
                    surf = TTF_RenderText_Blended(font, twid->text,
                                                  twid->textLength, sc);
                } else if (effMode == UI_WRAP_ELLIPSIS && effWrapW > 0) {
                    static const char kDots[] = "\xE2\x80\xA6";
                    int fullW = 0, fullH = 0;
                    TTF_GetStringSize(font, twid->text, (size_t)twid->textLength, &fullW, &fullH);
                    if (fullW <= effWrapWss) {
                        surf = TTF_RenderText_Blended(font, twid->text,
                                                      twid->textLength, sc);
                    } else {
                        int dotsW = 0, dotsH = 0, fitW = 0;
                        size_t fitLen = 0;
                        TTF_GetStringSize(font, kDots, 3, &dotsW, &dotsH);
                        TTF_MeasureString(font, twid->text, (size_t)twid->textLength,
                                          effWrapWss - dotsW, &fitW, &fitLen);
                        while (fitLen > 0 && twid->text[fitLen - 1] == ' ') fitLen--;
                        char* cut = (char*)malloc(fitLen + 4);
                        if (cut) {
                            memcpy(cut, twid->text, fitLen);
                            memcpy(cut + fitLen, kDots, 4);
                            surf = TTF_RenderText_Blended(font, cut, fitLen + 3, sc);
                            free(cut);
                        }
                    }
                    twid->__ellipsisW = effWrapW;
                } else if (effMode == UI_WRAP_CHAR && effWrapW > 0) {
                    // SDL_ttf doesn't ship a char-wrap mode; pre-insert
                    // '\n' between characters that would overflow and let
                    // the wrapped renderer respect them.
                    char* prepared = (char*)malloc((size_t)twid->textLength * 2 + 1);
                    if (prepared) {
                        int outLen = 0, lineStart = 0;
                        for (int i = 0; i < twid->textLength; i++) {
                            char ch = twid->text[i];
                            if (ch == '\n') {
                                prepared[outLen++] = '\n';
                                lineStart = outLen;
                                continue;
                            }
                            prepared[outLen] = ch;
                            int ww = 0, hh = 0;
                            TTF_GetStringSize(font, prepared + lineStart,
                                              (size_t)(outLen - lineStart + 1), &ww, &hh);
                            if (ww > effWrapWss && outLen > lineStart) {
                                prepared[outLen++] = '\n';
                                lineStart = outLen;
                                prepared[outLen] = ch;
                            }
                            outLen++;
                        }
                        prepared[outLen] = '\0';
                        surf = TTF_RenderText_Blended_Wrapped(font, prepared,
                                                              (size_t)outLen, sc, 0x7FFFFFFF);
                        free(prepared);
                    }
                } else {
                    // No wrap mode set. A single-line TTF_RenderText_Blended
                    // ignores embedded newlines (renders '\n' as a tofu/space
                    // on one line), so honour explicit line breaks
                    // (\n / \r\n / \r) by routing through the wrapped
                    // renderer with an effectively-infinite wrap width — it
                    // breaks ONLY at the explicit newlines, never on width.
                    // This makes Text("a\nb") render two lines on every OS
                    // (the \n is U+000A, identical bytes everywhere; the line
                    // break is the renderer's job, not the platform's).
                    // Detect control chars that the single-line renderer
                    // can't show: '\n'/'\r' (line breaks) and '\t' (tab).
                    int hasBreak = 0, hasTab = 0;
                    for (int i = 0; i < twid->textLength; i++) {
                        char c = twid->text[i];
                        if (c == '\n' || c == '\r') hasBreak = 1;
                        else if (c == '\t')          hasTab = 1;
                    }
                    if (hasBreak || hasTab) {
                        // Normalise to a glyph-renderable form:
                        //  * CRLF / CR  → LF (SDL_ttf splits on '\n'), so line
                        //    endings render identically on Windows/macOS/Linux.
                        //  * TAB → TAB_W spaces (TTF has no tab advance; a raw
                        //    '\t' would draw as a tofu box).
                        // Worst case each tab becomes TAB_W spaces, so size the
                        // buffer for that.
                        const int TAB_W = 4;
                        char* norm = (char*)malloc((size_t)twid->textLength * TAB_W + 1);
                        int nlen = 0;
                        if (norm) {
                            for (int i = 0; i < twid->textLength; i++) {
                                char ch = twid->text[i];
                                if (ch == '\r') {
                                    norm[nlen++] = '\n';
                                    if (i + 1 < twid->textLength && twid->text[i+1] == '\n') i++;
                                } else if (ch == '\t') {
                                    for (int k = 0; k < TAB_W; k++) norm[nlen++] = ' ';
                                } else {
                                    norm[nlen++] = ch;
                                }
                            }
                            norm[nlen] = '\0';
                            // wrapLength 0 = wrap ONLY on '\n', surface sized to
                            // the longest line (a large finite width would make
                            // SDL_ttf allocate that whole width and fail).
                            surf = TTF_RenderText_Blended_Wrapped(font, norm,
                                                                  (size_t)nlen, sc, 0);
                            free(norm);
                        } else {
                            surf = TTF_RenderText_Blended(font, twid->text,
                                                          twid->textLength, sc);
                        }
                    } else if (twid->letterSpacing != 0.0f) {
                        // SDL_ttf has no tracking. Draw one glyph at a time
                        // and add letterSpacing (in logical px, scaled) after
                        // each advance so "MOCIDAD" can breathe like the site.
                        const float extra = twid->letterSpacing * ss;
                        int totalW = 0, maxH = 0, count = 0;
                        const char* p = twid->text;
                        const char* end = twid->text + twid->textLength;
                        while (p < end) {
                            const char* start = p;
                            int bytes = 1;
                            unsigned char c = (unsigned char)*p;
                            if (c < 0x80) bytes = 1;
                            else if ((c & 0xE0) == 0xC0) bytes = 2;
                            else if ((c & 0xF0) == 0xE0) bytes = 3;
                            else if ((c & 0xF8) == 0xF0) bytes = 4;
                            if (start + bytes > end) bytes = (int)(end - start);
                            int gw = 0, gh = 0;
                            TTF_GetStringSize(font, start, (size_t)bytes, &gw, &gh);
                            totalW += gw;
                            if (gh > maxH) maxH = gh;
                            count++;
                            p = start + bytes;
                        }
                        if (count > 1) totalW += (int)(extra * (count - 1));
                        if (totalW < 1) totalW = 1;
                        if (maxH < 1) maxH = (int)(twid->fontSize * ss);
                        surf = SDL_CreateSurface(totalW, maxH, SDL_PIXELFORMAT_RGBA32);
                        if (surf) {
                            SDL_FillSurfaceRect(surf, NULL, 0);
                            int x = 0;
                            p = twid->text;
                            while (p < end) {
                                const char* start = p;
                                int bytes = 1;
                                unsigned char c = (unsigned char)*p;
                                if (c < 0x80) bytes = 1;
                                else if ((c & 0xE0) == 0xC0) bytes = 2;
                                else if ((c & 0xF0) == 0xE0) bytes = 3;
                                else if ((c & 0xF8) == 0xF0) bytes = 4;
                                if (start + bytes > end) bytes = (int)(end - start);
                                SDL_Surface* glyph = TTF_RenderText_Blended(font, start, (size_t)bytes, sc);
                                if (glyph) {
                                    SDL_Rect d = { x, 0, glyph->w, glyph->h };
                                    SDL_BlitSurface(glyph, NULL, surf, &d);
                                    x += glyph->w + (int)extra;
                                    SDL_DestroySurface(glyph);
                                }
                                p = start + bytes;
                            }
                        }
                    } else {
                        surf = TTF_RenderText_Blended(font, twid->text,
                                                      twid->textLength, sc);
                    }
                }
                if (surf) {
                    // Pad the glyph surface with a transparent border so the
                    // ink is never flush against the texture edge. The
                    // supersampling (g_textSS) provides the AA detail
                    // for the glyph itself; the border is there to give
                    // the LINEAR sampler non-ink margin at the very edge
                    // (without it, a half-texel sample at the boundary
                    // would average a tiny sliver of (0,0,0,0) and
                    // produce a faint white ring around the glyph).
                    const float inkShift = twid->vAlign == UI_TEXT_VALIGN_CENTER ? TextInkShift(surf) : 0.0f;
                    const int padHi = TEXT_TEX_PAD * ss;
                    SDL_Surface *psurf = SDL_CreateSurface(
                        surf->w + 2 * padHi, surf->h + 2 * padHi,
                        SDL_PIXELFORMAT_RGBA32);
                    if (psurf) {
                        SDL_FillSurfaceRect(psurf, NULL, 0); // transparent
                        SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_NONE);
                        SDL_Rect d = {padHi, padHi, surf->w, surf->h};
                        SDL_BlitSurface(surf, NULL, psurf, &d);
                        SDL_DestroySurface(surf);
                        surf = psurf;
                    }
                    twid->__SDL_textTexture = SDL_CreateTextureFromSurface(
                        window->sdlRenderer, surf);
                    if (twid->__SDL_textTexture && inkShift != 0.0f) {
                        SDL_SetFloatProperty(SDL_GetTextureProperties(twid->__SDL_textTexture),
                                             TEXT_INK_SHIFT, inkShift);
                    }
                    SDL_DestroySurface(surf);
                }
            }
        }
        if (!twid->__SDL_textTexture) return;

        // SCALEMODE_NEAREST for 1:1 blits: the linear filter samples
        // across the transparent border of the glyph texture, which produces
        // a visible "halo" (a row of half-transparent pixels along every
        // edge). With NEAREST the sampler reads one texel at a time, no
        // edge bleeding, the glyph is crisp. For non-1:1 (HiDPI / SSAA)
        // blits, the user-set scale mode is restored by the caller.
        // SCALEMODE_LINEAR: the texture is rasterized at g_textSS× the
        // point size (2x today); the blit is 1:1 in screen space, so the
        // linear filter samples between texels to produce smooth AA edges.
        // NEAREST would give pixelated glyphs on a HiDPI display. The
        // TEXT_TEX_PAD transparent border around the glyph box gives the
        // sampler non-ink margin so the edge AA doesn't pull alpha 0 in
        // across the glyph.
        SDL_SetTextureScaleMode(twid->__SDL_textTexture, SDL_SCALEMODE_LINEAR);
        // Straight-alpha BLEND. `TTF_RenderText_Blended` returns a
        // STRAIGHT-alpha surface (RGB = the foreground colour everywhere,
        // alpha = per-pixel glyph coverage — see BG_Blended in SDL_ttf,
        // which writes only the alpha channel over an fg-coloured fill).
        // Drawn with `SDL_BLENDMODE_BLEND` onto the transparent (0,0,0,0)
        // window clear, the result accumulates as PREMULTIPLIED in the
        // framebuffer (`dst.rgb = src.rgb*src.a`), which is exactly what
        // the CAMetalLayer compositor expects — so no halo over the
        // vibrancy. (BLEND_PREMULTIPLIED would be wrong here: it skips the
        // src.a multiply and over-brightens the glyph edges into a white
        // ring.) Also guards the fresh-surface BLENDMODE_NONE default.
        SDL_SetTextureBlendMode(twid->__SDL_textTexture, SDL_BLENDMODE_BLEND);
        // Save raw texture dimensions before dividing — needed for the
        // src-rect clipping below and for gradient UV remapping.
        float raw_w, raw_h;
        SDL_GetTextureSize(twid->__SDL_textTexture, &raw_w, &raw_h);
        // Preserve the raster scale, including a half-pixel logical extent.
        float txw = raw_w / (float)g_textSS - 2 * TEXT_TEX_PAD;
        float txh = raw_h / (float)g_textSS - 2 * TEXT_TEX_PAD;
        // The texture was rasterized with TEXT_TEX_PAD*g_textSS px of
        // transparent padding on each side (so the LINEAR AA sampler has
        // bleed room). Drawing that FULL padded texture into a dst that
        // doesn't include the pad produces a scale > g_textSS (e.g. 2.15×
        // instead of 2×), which LINEAR-blurs every glyph. Fix: clip the
        // src rect to the glyph-only region, giving exactly g_textSS:1
        // on non-Retina and 1:1 on Retina — both render crisp.
        const float pad_px = (float)(TEXT_TEX_PAD * g_textSS);
        const SDL_FRect srcGlyph = {
            pad_px, pad_px,
            raw_w - 2.0f * pad_px,
            raw_h - 2.0f * pad_px
        };

        // FIT: shrink the glyph block uniformly so it fits the
        // available width on a single line. Texture is rendered at the
        // natural size and the destination rectangle does the scaling.
        if (effMode == UI_WRAP_FIT && effWrapW > 0 && txw > (float)effWrapW) {
            const float s = (float)effWrapW / txw;
            txw *= s;
            txh *= s;
        }

        float pw = txw + twid->paddingLeft + twid->paddingRight;
        float ph = txh + twid->paddingTop + twid->paddingBottom;

        // Honor horizontal alignment against the widget's box. The offset is
        // applied even when the text is WIDER than the box (negative offset):
        // a centred label whose width box was under-estimated (e.g. a reactive
        // `${score}` that grew from "0" to "303" — the runtime sizes the box
        // from the initial text) still centres on the box's midpoint instead of
        // left-aligning and drifting right. Centre-on-midpoint keeps it aligned
        // with the parent, which centres the box.
        float alignOffsetX = 0.0f;
        if (el->width) {
            switch (twid->hAlign) {
                case UI_TEXT_HALIGN_CENTER:
                    alignOffsetX = (*el->width - pw) * 0.5f;
                    break;
                case UI_TEXT_HALIGN_RIGHT:
                    alignOffsetX = (*el->width - pw);
                    break;
                case UI_TEXT_HALIGN_LEFT:
                default:
                    alignOffsetX = 0.0f;
                    break;
            }
        }

        float alignOffsetY = 0.0f;
        if (el->height && *el->height > ph) {
            switch (twid->vAlign) {
                case UI_TEXT_VALIGN_CENTER:
                    alignOffsetY = (*el->height - ph) * 0.5f;
                    break;
                case UI_TEXT_VALIGN_BOTTOM:
                    alignOffsetY = (*el->height - ph);
                    break;
                case UI_TEXT_VALIGN_TOP:
                default:
                    alignOffsetY = 0.0f;
                    break;
            }
        }

        g_tempRect1.x = el->x + alignOffsetX;
        g_tempRect1.y = el->y + alignOffsetY;
        g_tempRect1.w = pw;
        g_tempRect1.h = ph;

        // Opacity applied to background fill + border + shadow.
        if (twid->background && twid->background->hasShadow) {
            UIShadow sh = twid->background->shadow; sh.color.a *= op;
            DrawDropShadow(window->sdlRenderer, g_tempRect1,
                           twid->background->radius, sh);
        }

        if (twid->background) {
            UIColor bgC     = twid->background->color;       bgC.a *= op;
            UIColor borderC = twid->background->borderColor; borderC.a *= op;
            if (fabsf(twid->background->radius - g_tempRect1.w/2) < 0.5f &&
                fabsf(g_tempRect1.w - g_tempRect1.h) < 0.5f) {
                float centerX = g_tempRect1.x + g_tempRect1.w/2;
                float centerY = g_tempRect1.y + g_tempRect1.h/2;
                DrawCircle(window->sdlRenderer, centerX, centerY,
                           g_tempRect1.w/2, bgC);
            } else {
                DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1,
                                          bgC, twid->background->radius,
                                          (int)twid->background->borderWidth,
                                          borderC);
            }
        }

        // Apply opacity to the glyph texture via alpha mod.
        SDL_SetTextureAlphaMod(twid->__SDL_textTexture, (Uint8)(op * 255.0f + 0.5f));

        const float inkShift = twid->vAlign == UI_TEXT_VALIGN_CENTER && srcGlyph.h > 0.0f
            ? SDL_GetFloatProperty(SDL_GetTextureProperties(twid->__SDL_textTexture), TEXT_INK_SHIFT, 0.0f)
                * txh / srcGlyph.h
            : 0.0f;
        g_tempRect2.x = SnapTextPixel(g_tempRect1.x + twid->paddingLeft);
        g_tempRect2.y = SnapTextPixel(g_tempRect1.y + twid->paddingTop + inkShift);
        g_tempRect2.w = txw;
        g_tempRect2.h = txh;

        // Trim glyph blit to the logical clip stack (Scroll / clip:true).
        // Does not use SDL_GetRenderClipRect — that path disagrees with
        // render-scale on web and previously corrupted every glyph.
        SDL_FRect srcBlit = srcGlyph;
        {
            SDL_FRect lc;
            if (UILogicalClip_Active(&lc) && lc.w > 0.0f && lc.h > 0.0f) {
                const float x0 = SDL_max(g_tempRect2.x, lc.x);
                const float y0 = SDL_max(g_tempRect2.y, lc.y);
                const float x1 = SDL_min(g_tempRect2.x + g_tempRect2.w, lc.x + lc.w);
                const float y1 = SDL_min(g_tempRect2.y + g_tempRect2.h, lc.y + lc.h);
                if (x1 <= x0 || y1 <= y0) {
                    SDL_SetTextureAlphaMod(twid->__SDL_textTexture, 255);
                    return;
                }
                // Scale factor if FIT shrunk the dst relative to src.
                const float sx = (srcGlyph.w > 0.0f) ? (g_tempRect2.w / srcGlyph.w) : 1.0f;
                const float sy = (srcGlyph.h > 0.0f) ? (g_tempRect2.h / srcGlyph.h) : 1.0f;
                const float dx = x0 - g_tempRect2.x;
                const float dy = y0 - g_tempRect2.y;
                srcBlit.x = srcGlyph.x + (sx > 0.0f ? dx / sx : 0.0f);
                srcBlit.y = srcGlyph.y + (sy > 0.0f ? dy / sy : 0.0f);
                srcBlit.w = (sx > 0.0f) ? ((x1 - x0) / sx) : 0.0f;
                srcBlit.h = (sy > 0.0f) ? ((y1 - y0) / sy) : 0.0f;
                g_tempRect2.x = x0;
                g_tempRect2.y = y0;
                g_tempRect2.w = x1 - x0;
                g_tempRect2.h = y1 - y0;
            }
        }

        if (twid->hasShadow && twid->shadow.color.a > 0.0f) {
            SDL_FRect shDst = g_tempRect2;
            shDst.x += twid->shadow.offsetX;
            shDst.y += twid->shadow.offsetY;
            const Uint8 sa = (Uint8)SDL_clamp((int)(twid->shadow.color.a * op * 255.0f), 0, 255);
            SDL_SetTextureColorMod(twid->__SDL_textTexture,
                                   (Uint8)twid->shadow.color.r,
                                   (Uint8)twid->shadow.color.g,
                                   (Uint8)twid->shadow.color.b);
            SDL_SetTextureAlphaMod(twid->__SDL_textTexture, sa);
            SDL_RenderTexture(window->sdlRenderer, twid->__SDL_textTexture,
                              &srcBlit, &shDst);
            SDL_SetTextureColorMod(twid->__SDL_textTexture, 255, 255, 255);
            SDL_SetTextureAlphaMod(twid->__SDL_textTexture, (Uint8)(op * 255.0f + 0.5f));
        }

        if (twid->strokeWidth > 0.0f && twid->strokeColor.a > 0.0f) {
            SDL_SetTextureColorMod(twid->__SDL_textTexture,
                (Uint8)twid->strokeColor.r, (Uint8)twid->strokeColor.g,
                (Uint8)twid->strokeColor.b);
            SDL_SetTextureAlphaMod(twid->__SDL_textTexture,
                (Uint8)SDL_clamp((int)(twid->strokeColor.a * op * 255.0f), 0, 255));
            const int rings = (int)ceilf(twid->strokeWidth);
            for (int ring = 1; ring <= rings; ++ring) {
                const float radius = fminf((float)ring, twid->strokeWidth);
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (!dx && !dy) continue;
                        SDL_FRect dst = g_tempRect2;
                        dst.x += dx * radius;
                        dst.y += dy * radius;
                        if (el->rotation != 0.0f) {
                            SDL_FPoint pivot = { dst.w * 0.5f, dst.h * 0.5f };
                            SDL_RenderTextureRotated(window->sdlRenderer,
                                twid->__SDL_textTexture, &srcBlit, &dst,
                                (double)el->rotation, &pivot, SDL_FLIP_NONE);
                        } else {
                            SDL_RenderTexture(window->sdlRenderer,
                                twid->__SDL_textTexture, &srcBlit, &dst);
                        }
                    }
                }
            }
            SDL_SetTextureColorMod(twid->__SDL_textTexture, 255, 255, 255);
        }

        if (twid->hasGradient) {
            // Gradient fill: draw the (white) glyph texture as a textured quad
            // whose vertex colors carry the 2-stop gradient. SDL multiplies the
            // per-vertex color by the sampled texel, so white glyphs take the
            // interpolated gradient color and the glyph alpha masks it.
            // UV coords map to the (possibly clipped) glyph region.
            const float u0 = srcBlit.x / raw_w, u1 = (srcBlit.x + srcBlit.w) / raw_w;
            const float v0 = srcBlit.y / raw_h, v1 = (srcBlit.y + srcBlit.h) / raw_h;
            const float gx0 = g_tempRect2.x,            gy0 = g_tempRect2.y;
            const float gx1 = g_tempRect2.x + g_tempRect2.w;
            const float gy1 = g_tempRect2.y + g_tempRect2.h;
            const SDL_FColor c1 = { twid->gradColor1.r / 255.0f,
                                    twid->gradColor1.g / 255.0f,
                                    twid->gradColor1.b / 255.0f,
                                    twid->gradColor1.a * op };
            const SDL_FColor c2 = { twid->gradColor2.r / 255.0f,
                                    twid->gradColor2.g / 255.0f,
                                    twid->gradColor2.b / 255.0f,
                                    twid->gradColor2.a * op };
            // Per-corner color: vertical → top=c1, bottom=c2; horizontal →
            // left=c1, right=c2. Corner order: TL, TR, BR, BL.
            const int mode = twid->gradHorizontal;
            const SDL_FColor cTL = mode == 3 ? c2 : c1;
            const SDL_FColor cTR = mode == 1 ? c2 : c1;
            const SDL_FColor cBR = c2;
            const SDL_FColor cBL = mode == 1 || mode == 2 ? c1 : c2;
            SDL_Vertex gv[4];
            gv[0].position = (SDL_FPoint){ gx0, gy0 }; gv[0].tex_coord = (SDL_FPoint){ u0, v0 }; gv[0].color = cTL;
            gv[1].position = (SDL_FPoint){ gx1, gy0 }; gv[1].tex_coord = (SDL_FPoint){ u1, v0 }; gv[1].color = cTR;
            gv[2].position = (SDL_FPoint){ gx1, gy1 }; gv[2].tex_coord = (SDL_FPoint){ u1, v1 }; gv[2].color = cBR;
            gv[3].position = (SDL_FPoint){ gx0, gy1 }; gv[3].tex_coord = (SDL_FPoint){ u0, v1 }; gv[3].color = cBL;
            if (el->rotation != 0.0f) {
                const float angle = el->rotation * 0.01745329252f;
                const float sn = sinf(angle), cs = cosf(angle);
                const float cx = (gx0 + gx1) * 0.5f, cy = (gy0 + gy1) * 0.5f;
                for (int i = 0; i < 4; ++i) {
                    const float dx = gv[i].position.x - cx, dy = gv[i].position.y - cy;
                    gv[i].position.x = cx + dx * cs - dy * sn;
                    gv[i].position.y = cy + dx * sn + dy * cs;
                }
            }
            const int gi[6] = { 0, 1, 2, 0, 2, 3 };
            SDL_SetTextureAlphaMod(twid->__SDL_textTexture, 255);
            SDL_RenderGeometry(window->sdlRenderer, twid->__SDL_textTexture,
                               gv, 4, gi, 6);
        } else if (el->rotation != 0.0f) {
            SDL_SetTextureColorMod(twid->__SDL_textTexture, (Uint8)twid->color.r,
                                   (Uint8)twid->color.g, (Uint8)twid->color.b);
            SDL_SetTextureAlphaMod(twid->__SDL_textTexture,
                (Uint8)SDL_clamp((int)(twid->color.a * op * 255.0f), 0, 255));
            SDL_FPoint pivot = { g_tempRect2.w * 0.5f, g_tempRect2.h * 0.5f };
            SDL_RenderTextureRotated(window->sdlRenderer, twid->__SDL_textTexture,
                                     &srcBlit, &g_tempRect2,
                                     (double)el->rotation, &pivot, SDL_FLIP_NONE);
        } else {
            SDL_SetTextureColorMod(twid->__SDL_textTexture, (Uint8)twid->color.r,
                                   (Uint8)twid->color.g, (Uint8)twid->color.b);
            SDL_SetTextureAlphaMod(twid->__SDL_textTexture,
                (Uint8)SDL_clamp((int)(twid->color.a * op * 255.0f), 0, 255));
            SDL_RenderTexture(window->sdlRenderer, twid->__SDL_textTexture,
                              &srcBlit, &g_tempRect2);
        }
        // Reset alpha mod so subsequent users of the same texture aren't
        // affected by our opacity.
        SDL_SetTextureAlphaMod(twid->__SDL_textTexture, 255);
        SDL_SetTextureColorMod(twid->__SDL_textTexture, 255, 255, 255);
}

static void RenderWidget_Button(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIButton* btn = (UIButton*)base;
        if (!el->width || !el->height) return;

        g_tempRect1.x = el->x;
        g_tempRect1.y = el->y;
        g_tempRect1.w = *el->width;
        g_tempRect1.h = *el->height;
        ApplyMargins(&g_tempRect1, btn->marginLeft, btn->marginTop,
                                   btn->marginRight, btn->marginBottom);
        if (g_tempRect1.w <= 0 || g_tempRect1.h <= 0) return;

        const UIButtonStyle* style = &btn->styles[btn->state];
        // Apply widget opacity to fill / border / shadow / label.
        UIColor bgC     = style->background; bgC.a *= op;
        UIColor bdrC    = style->border;     bdrC.a *= op;
        UIColor textC   = style->text;       textC.a *= op;

        if (btn->background->hasShadow) {
            UIShadow sh = btn->background->shadow; sh.color.a *= op;
            DrawDropShadow(window->sdlRenderer, g_tempRect1,
                           btn->background->radius, sh);
        }
        DrawRoundedRectWithBorder(window->sdlRenderer, g_tempRect1,
                                  bgC, btn->background->radius,
                                  (int)btn->background->borderWidth, bdrC);

        if (btn->label && btn->label->text && *btn->label->text &&
            btn->label->fontFamily && btn->label->fontSize > 0.0f) {
            if (!btn->label->__SDL_textTexture) {
                // Rasterize at g_textSS× and lay out in logical units below
                // (texture size divided by g_textSS) - keeps the label crisp
                // under SSAA without SDL upscaling a small glyph texture.
                TTF_Font* font = GetFont(btn->label->fontFamily,
                                         btn->label->fontSize * g_textSS);
                if (font) {
                    // Hinting set once at font load (GetFont).
                    TTF_SetFontStyle(font, (TTF_FontStyleFlags)btn->label->fontStyle);
                    const SDL_Color white = {255, 255, 255, 255};
                    SDL_Surface* surf = TTF_RenderText_Blended(
                        font, btn->label->text, btn->label->textLength, white);
                    if (surf) {
                        btn->label->__SDL_textTexture =
                            MakeCenteredTextTexture(window->sdlRenderer, surf);
                    }
                }
            }
            if (btn->label->__SDL_textTexture) {
                SDL_SetTextureScaleMode(btn->label->__SDL_textTexture, SDL_SCALEMODE_LINEAR);
                SDL_SetTextureColorMod(btn->label->__SDL_textTexture,
                                       (Uint8)textC.r,
                                       (Uint8)textC.g,
                                       (Uint8)textC.b);
                SDL_SetTextureAlphaMod(btn->label->__SDL_textTexture,
                                       (Uint8)SDL_clamp((int)(textC.a * 255.0f), 0, 255));
                float txw = 0.0f, txh = 0.0f;
                SDL_GetTextureSize(btn->label->__SDL_textTexture, &txw, &txh);
                txw /= g_textSS;
                txh /= g_textSS;
                const float pressOffset = (btn->state == UI_BUTTON_STATE_PRESSED) ? 1.0f : 0.0f;
                const float inkShift = SDL_GetFloatProperty(
                    SDL_GetTextureProperties(btn->label->__SDL_textTexture), TEXT_INK_SHIFT, 0.0f) / g_textSS;

                float labelX;
                if (btn->textAlign == 1) {          // left
                    labelX = g_tempRect1.x + btn->textInset;
                } else if (btn->textAlign == 2) {   // right
                    labelX = g_tempRect1.x + g_tempRect1.w - txw - btn->textInset;
                } else {                            // center
                    labelX = g_tempRect1.x + (g_tempRect1.w - txw) * 0.5f;
                }
                g_tempRect2.x = SnapTextPixel(labelX);
                g_tempRect2.y = SnapTextPixel(g_tempRect1.y + (g_tempRect1.h - txh) * 0.5f
                                             + inkShift + pressOffset);
                g_tempRect2.w = txw;
                g_tempRect2.h = txh;
                if (el->rotation != 0.0f) {
                    SDL_FPoint pivot = { txw * 0.5f, txh * 0.5f };
                    SDL_RenderTextureRotated(window->sdlRenderer, btn->label->__SDL_textTexture,
                                             NULL, &g_tempRect2,
                                             (double)el->rotation, &pivot, SDL_FLIP_NONE);
                } else {
                    SDL_RenderTexture(window->sdlRenderer, btn->label->__SDL_textTexture,
                                      NULL, &g_tempRect2);
                }
            }
        }
}

static void RenderWidget_Image(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIImage *img = (UIImage*)base;
        if (!img->source || !el->width || !el->height) return;
        // Rasterise at draw size (device pixels) so icons/previews stay crisp.
        const int px = (int)ceilf(SDL_max(*el->width, *el->height) * g_drawDensity);
#if defined(MOCIDA_WEB)
        /* Cap draw-size decode on web — marketing PNGs are huge; keep decode
           cheap enough that one-per-frame stays under the scroll budget. */
        /* Thumbs stay modest; lightbox / large ZoomImages need up to ~1600
           device px so 2×/3× pan stays sharp on phone DPR. */
        img->__loadPixels = px > 0 ? px : 960;
        if (img->__loadPixels > 1600) img->__loadPixels = 1600;
#else
        img->__loadPixels = px > 0 ? px : 1280;
#endif
#if defined(MOCIDA_WEB)
        /* 100% lazy by default: never sync-decode from MEMFS on the render
           path (that froze scroll when boot staged screenshots). Only start
           fetch/decode when near the visible window AND (if nested in a
           Scroll) the active logical clip — so below-fold shots inside a
           tall page Scroll do not decode until the user pans to them. */
        {
            const float margin = 96.0f;
            float vx0 = -margin, vy0 = -margin;
            float vx1 = (float)window->width + margin;
            float vy1 = (float)window->height + margin;
            SDL_FRect lc;
            if (UILogicalClip_Active(&lc) && lc.w > 0.0f && lc.h > 0.0f) {
                vx0 = lc.x - margin;
                vy0 = lc.y - margin;
                vx1 = lc.x + lc.w + margin;
                vy1 = lc.y + lc.h + margin;
            }
            const float x0 = el->x, y0 = el->y;
            const float x1 = el->x + *el->width, y1 = el->y + *el->height;
            const int nearView =
                (x1 > vx0) && (y1 > vy0) && (x0 < vx1) && (y0 < vy1);
            /* Start loads only near the viewport; always finish in-flight jobs. */
            if (!img->__SDL_texture && (nearView || img->__download)) {
                if (nearView && img->loadState == IMAGE_LOAD_FAILURE &&
                    !img->__download) {
                    /* Soft retry after a prior miss (boot race) — pump only. */
                    const Uint32 now = SDL_GetTicks();
                    if (now - img->__memfsRetryMs >= 400u) {
                        img->__memfsRetryMs = now;
                        img->loadState = IMAGE_LOAD_IN_PROGRESS;
                    }
                }
                if (img->loadState != IMAGE_LOAD_FAILURE || img->__download) {
                    UIImage_PumpRemote(img, window->sdlRenderer);
                }
            }
        }
#else
        if (!img->__SDL_texture && img->loadState != IMAGE_LOAD_FAILURE) {
            if (UIImage_IsRemoteSource(img->source)) {
                UIImage_PumpRemote(img, window->sdlRenderer);
            } else {
                img->__SDL_texture = UIAsset_LoadTextureSized(
                    window->sdlRenderer, img->source, px);
                if (img->__SDL_texture) {
                    img->loadState = IMAGE_LOAD_SUCCESS;
                    SDL_SetTextureScaleMode(img->__SDL_texture,
                        img->antialiasing ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
                } else {
                    img->loadState = IMAGE_LOAD_FAILURE;
                    img->__memfsRetryMs = SDL_GetTicks();
                }
            }
        }
#endif

        SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };
        ApplyMargins(&bounds, img->marginLeft, img->marginTop,
                              img->marginRight, img->marginBottom);
        if (bounds.w <= 0 || bounds.h <= 0) return;

        /* Async / remote load still in flight — soft plate + spinner. */
        if (!img->__SDL_texture) {
            if (img->loadState == IMAGE_LOAD_FAILURE) return;
            UIColor plate = { 36, 35, 34, 0.55f * op };
            const float rad = (img->radius > 0.0f) ? img->radius : 8.0f;
            DrawRoundedRectFill(window->sdlRenderer, bounds, plate, rad);
            const float cx = bounds.x + bounds.w * 0.5f;
            const float cy = bounds.y + bounds.h * 0.5f;
            float ring = SDL_min(bounds.w, bounds.h) * 0.07f;
            if (ring < 7.0f) ring = 7.0f;
            if (ring > 16.0f) ring = 16.0f;
            const float phase = (float)(SDL_GetTicks() * 0.001) * 6.28318530718f;
            const float dotR = SDL_max(1.6f, ring * 0.18f);
            for (int i = 0; i < 10; i++) {
                const float a = phase + i * (6.28318530718f / 10.0f);
                UIColor dc = { 244, 239, 230, 0.9f * op * ((float)i / 10.0f) };
                DrawCircle(window->sdlRenderer,
                           cx + cosf(a) * ring,
                           cy + sinf(a) * ring,
                           dotR, dc);
            }
            return;
        }

        // Remember the caller's clip (e.g. a parent Scroll viewport): the overflow/
        // tile/rounded paths below set their own clip and must restore THIS one, not
        // NULL — otherwise everything drawn after this image (sibling widgets further
        // down a Scroll) renders unclipped and spills outside the viewport.
        const bool __imgHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
        SDL_Rect __imgPrevClip = {0,0,0,0};
        if (__imgHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__imgPrevClip);
        #define IMG_RESTORE_CLIP() SDL_SetRenderClipRect(window->sdlRenderer, __imgHadClip ? &__imgPrevClip : NULL)
        // Clip to rect R, but INTERSECTED with the caller's clip (a parent Scroll
        // viewport) — replacing it outright lets an image scrolled partway out of
        // the viewport still paint at its own (off-viewport) bounds and escape.
        #define IMG_CLIP_TO(R) do { \
            if (__imgHadClip) { \
                SDL_Rect __isect; \
                if (SDL_GetRectIntersection(&(R), &__imgPrevClip, &__isect)) \
                    SDL_SetRenderClipRect(window->sdlRenderer, &__isect); \
                else { SDL_Rect __e = { __imgPrevClip.x, __imgPrevClip.y, 0, 0 }; \
                       SDL_SetRenderClipRect(window->sdlRenderer, &__e); } \
            } else { SDL_SetRenderClipRect(window->sdlRenderer, &(R)); } \
        } while (0)

        // Tint colour combined with widget opacity. When the tint alpha
        // is 0 we treat it as "no tint" but still apply opacity.
        if (img->tintColor.a > 0.0f) {
            SDL_SetTextureColorMod(img->__SDL_texture,
                                   (Uint8)img->tintColor.r,
                                   (Uint8)img->tintColor.g,
                                   (Uint8)img->tintColor.b);
            const float a = img->tintColor.a * op;
            SDL_SetTextureAlphaMod(img->__SDL_texture,
                                   (Uint8)SDL_clamp((int)(a * 255.0f), 0, 255));
        } else {
            SDL_SetTextureColorMod(img->__SDL_texture, 255, 255, 255);
            SDL_SetTextureAlphaMod(img->__SDL_texture,
                                   (Uint8)SDL_clamp((int)(op * 255.0f), 0, 255));
        }

        float texW = 0.0f, texH = 0.0f;
        SDL_GetTextureSize(img->__SDL_texture, &texW, &texH);
        if (texW <= 0 || texH <= 0) return;

        SDL_FRect dst = bounds;
        int useClipForOverflow = 0;
        switch (img->fillMode) {
            case FILL_STRETCH:
            case FILL_SCALE:    dst = bounds; break;
            case FILL_NONE:
                dst.x = bounds.x; dst.y = bounds.y; dst.w = texW; dst.h = texH;
                useClipForOverflow = 1; break;
            case FILL_CENTER:
                dst.w = texW; dst.h = texH;
                dst.x = bounds.x + (bounds.w - texW) * 0.5f;
                dst.y = bounds.y + (bounds.h - texH) * 0.5f;
                useClipForOverflow = 1; break;
            case FILL_FIT: {
                const float s = SDL_min(bounds.w / texW, bounds.h / texH);
                dst.w = texW * s; dst.h = texH * s;
                dst.x = bounds.x + (bounds.w - dst.w) * 0.5f;
                dst.y = bounds.y + (bounds.h - dst.h) * 0.5f;
                break;
            }
            case FILL_FIT_WIDTH: {
                const float s = bounds.w / texW;
                dst.w = bounds.w; dst.h = texH * s;
                dst.x = bounds.x;
                dst.y = bounds.y + (bounds.h - dst.h) * 0.5f;
                break;
            }
            case FILL_FIT_HEIGHT: {
                const float s = bounds.h / texH;
                dst.w = texW * s; dst.h = bounds.h;
                dst.x = bounds.x + (bounds.w - dst.w) * 0.5f;
                dst.y = bounds.y;
                break;
            }
            case FILL_COVER: {
                const float s = SDL_max(bounds.w / texW, bounds.h / texH);
                dst.w = texW * s; dst.h = texH * s;
                dst.x = bounds.x + (bounds.w - dst.w) * 0.5f;
                dst.y = bounds.y + (bounds.h - dst.h) * 0.5f;
                useClipForOverflow = 1; break;
            }
            case FILL_TILE: {
                SDL_Rect clip2 = { (int)bounds.x, (int)bounds.y,
                                   (int)ceilf(bounds.w), (int)ceilf(bounds.h) };
                IMG_CLIP_TO(clip2);
                for (float y = bounds.y; y < bounds.y + bounds.h; y += texH) {
                    for (float x = bounds.x; x < bounds.x + bounds.w; x += texW) {
                        SDL_FRect tile = { x, y, texW, texH };
                        SDL_RenderTexture(window->sdlRenderer,
                                          img->__SDL_texture, NULL, &tile);
                    }
                }
                IMG_RESTORE_CLIP();
                return;
            }
            default: dst = bounds; break;
        }
        int wantRound = (img->radius > 0.0f);
        const int wantBorder = (img->borderWidth > 0.0f);

        // Porter-Duff DST_IN: dst' = dst * src_alpha (both color + alpha).
        // Used as an alpha-mask blend on the rounded-shape texture so
        // pixels outside the rounded shape get zeroed out.
        const SDL_BlendMode kDstIn = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ZERO,            SDL_BLENDFACTOR_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD,
            SDL_BLENDFACTOR_ZERO,            SDL_BLENDFACTOR_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD);

        // DST_OUT: dst' = dst * (1 - src_alpha). Punches a hole in the
        // outer ring so the border becomes hollow.
        const SDL_BlendMode kDstOut = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ZERO,            SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD,
            SDL_BLENDFACTOR_ZERO,            SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            SDL_BLENDOPERATION_ADD);

        const int tw = (int)ceilf(bounds.w);
        const int th = (int)ceilf(bounds.h);

        // Cache check: the rounded composite is expensive (multiple
        // render-target textures + target switches). Only rebuild it when
        // a signature input changed; otherwise re-blit the cached result.
        const int cacheValid =
            wantRound && img->__roundedCache &&
            img->__rcW == tw && img->__rcH == th &&
            img->__rcRadius   == img->radius &&
            img->__rcBorder   == img->borderWidth &&
            img->__rcRotation == el->rotation &&
            img->__rcFillMode == (int)img->fillMode &&
            img->__rcOp       == op &&
            img->__rcSrc      == (void*)img->__SDL_texture;

        if (cacheValid) {
            SDL_RenderTexture(window->sdlRenderer, img->__roundedCache, NULL, &bounds);
            return;
        }

        // Rebuild. The composite is rendered into `scratch`, which we KEEP
        // as the per-image cache (replacing any previous one) instead of
        // freeing it each frame.
        SDL_Texture* scratch = (wantRound && tw > 0 && th > 0)
            ? SDL_CreateTexture(window->sdlRenderer,
                SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th)
            : NULL;

        if (scratch) {
            SDL_SetTextureBlendMode(scratch, SDL_BLENDMODE_BLEND);
            SDL_Texture* prevTarget = SDL_GetRenderTarget(window->sdlRenderer);

            SDL_FRect localDst = { dst.x - bounds.x, dst.y - bounds.y, dst.w, dst.h };
            SDL_FRect maskRect = { 0, 0, bounds.w, bounds.h };
            const UIColor white = { 255, 255, 255, 1.0f };

#if defined(MOCIDA_WEB)
            /* GLES2: DST_IN custom blends often yield a black thumb. Build the
               rounded plate as white first, then MODULATE the photo onto it —
               MOD is widely supported and keeps corners transparent. */
            SDL_SetRenderTarget(window->sdlRenderer, scratch);
            SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
            SDL_RenderClear(window->sdlRenderer);
            SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
            DrawRoundedRectFill(window->sdlRenderer, maskRect, white, img->radius);
            SDL_SetTextureBlendMode(img->__SDL_texture, SDL_BLENDMODE_MOD);
            if (useClipForOverflow) {
                SDL_Rect clipLocal = { 0, 0, tw, th };
                SDL_SetRenderClipRect(window->sdlRenderer, &clipLocal);
            }
            if (el->rotation != 0.0f) {
                SDL_FPoint pivot = { localDst.w * 0.5f, localDst.h * 0.5f };
                SDL_RenderTextureRotated(window->sdlRenderer, img->__SDL_texture,
                                         NULL, &localDst,
                                         (double)el->rotation, &pivot, SDL_FLIP_NONE);
            } else {
                SDL_RenderTexture(window->sdlRenderer, img->__SDL_texture, NULL, &localDst);
            }
            if (useClipForOverflow) {
                SDL_SetRenderClipRect(window->sdlRenderer, NULL);
            }
            SDL_SetTextureBlendMode(img->__SDL_texture, SDL_BLENDMODE_BLEND);
#else
            // (1) Image -> scratch.
            SDL_SetRenderTarget(window->sdlRenderer, scratch);
            SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
            SDL_RenderClear(window->sdlRenderer);
            SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);

            if (useClipForOverflow) {
                SDL_Rect clipLocal = { 0, 0, tw, th };
                SDL_SetRenderClipRect(window->sdlRenderer, &clipLocal);
            }
            if (el->rotation != 0.0f) {
                SDL_FPoint pivot = { localDst.w * 0.5f, localDst.h * 0.5f };
                SDL_RenderTextureRotated(window->sdlRenderer, img->__SDL_texture,
                                         NULL, &localDst,
                                         (double)el->rotation, &pivot, SDL_FLIP_NONE);
            } else {
                SDL_RenderTexture(window->sdlRenderer, img->__SDL_texture, NULL, &localDst);
            }
            if (useClipForOverflow) {
                SDL_SetRenderClipRect(window->sdlRenderer, NULL);
            }

            // (2) Rounded mask -> DST_IN (desktop GL/Metal/D3D).
            SDL_Texture* mask = SDL_CreateTexture(window->sdlRenderer,
                SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
            if (mask) {
                SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
                SDL_SetRenderTarget(window->sdlRenderer, mask);
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                SDL_RenderClear(window->sdlRenderer);
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);

                DrawRoundedRectFill(window->sdlRenderer, maskRect, white, img->radius);

                SDL_SetRenderTarget(window->sdlRenderer, scratch);
                SDL_SetTextureBlendMode(mask, kDstIn);
                SDL_FRect full = { 0, 0, bounds.w, bounds.h };
                SDL_RenderTexture(window->sdlRenderer, mask, NULL, &full);

                SDL_DestroyTexture(mask);
            }
#endif

            // (4) Border ring on top of the masked image (still in scratch).
            if (wantBorder) {
                const float bw = img->borderWidth;
                SDL_Texture* ring = SDL_CreateTexture(window->sdlRenderer,
                    SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
                if (ring) {
                    SDL_SetTextureBlendMode(ring, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderTarget(window->sdlRenderer, ring);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                    SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                    SDL_RenderClear(window->sdlRenderer);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);

                    // Outer rounded shape filled with border colour.
                    UIColor bc = { 0, 0, 0, op };
                    SDL_FRect outer = { 0, 0, bounds.w, bounds.h };
                    DrawRoundedRectFill(window->sdlRenderer, outer, bc, img->radius);

                    // Inner hole.
                    if (outer.w - 2 * bw > 0 && outer.h - 2 * bw > 0) {
                        SDL_Texture* innerMask = SDL_CreateTexture(window->sdlRenderer,
                            SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
                        if (innerMask) {
                            SDL_SetTextureBlendMode(innerMask, SDL_BLENDMODE_BLEND);
                            SDL_SetRenderTarget(window->sdlRenderer, innerMask);
                            SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                            SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                            SDL_RenderClear(window->sdlRenderer);
                            SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);

                            SDL_FRect inner = {
                                bw, bw, outer.w - 2 * bw, outer.h - 2 * bw
                            };
                            const float innerR = SDL_max(0.0f, img->radius - bw);
                            const UIColor whiteOpaque = { 255, 255, 255, 1.0f };
                            DrawRoundedRectFill(window->sdlRenderer, inner, whiteOpaque, innerR);

                            SDL_SetRenderTarget(window->sdlRenderer, ring);
                            SDL_SetTextureBlendMode(innerMask, kDstOut);
                            SDL_FRect rectFull = { 0, 0, bounds.w, bounds.h };
                            SDL_RenderTexture(window->sdlRenderer, innerMask, NULL, &rectFull);
                            SDL_DestroyTexture(innerMask);
                        }
                    }

                    // Composite the ring on top of scratch.
                    SDL_SetRenderTarget(window->sdlRenderer, scratch);
                    SDL_SetTextureBlendMode(ring, SDL_BLENDMODE_BLEND);
                    SDL_FRect ringRect = { 0, 0, bounds.w, bounds.h };
                    SDL_RenderTexture(window->sdlRenderer, ring, NULL, &ringRect);
                    SDL_DestroyTexture(ring);
                }
            }

            // (5) Store scratch as the per-image cache and blit it. The old
            // cache (if any) is replaced; the new one is reused next frame
            // until a signature input changes.
            SDL_SetRenderTarget(window->sdlRenderer, prevTarget);
            if (img->__roundedCache) SDL_DestroyTexture(img->__roundedCache);
            img->__roundedCache = scratch;
            img->__rcW = tw; img->__rcH = th;
            img->__rcRadius   = img->radius;
            img->__rcBorder   = img->borderWidth;
            img->__rcRotation = el->rotation;
            img->__rcFillMode = (int)img->fillMode;
            img->__rcOp       = op;
            img->__rcSrc      = (void*)img->__SDL_texture;
            // The scratch composite cleared the clip; restore the caller's before
            // blitting back so the rounded image is itself clipped to the viewport.
            IMG_RESTORE_CLIP();
            SDL_RenderTexture(window->sdlRenderer, img->__roundedCache, NULL, &bounds);
        } else {
            // No rounded clip needed. Render image directly.
            // Always intersect with the caller's clip — even without
            // `useClipForOverflow` a STRETCH/SCALE image scrolled out of a Scroll
            // viewport would otherwise paint outside it (the dst rect is the image's
            // own bounds, which the renderer happily draws beyond the viewport).
            SDL_Rect clip2 = { (int)bounds.x, (int)bounds.y,
                               (int)ceilf(bounds.w), (int)ceilf(bounds.h) };
            IMG_CLIP_TO(clip2);
            if (el->rotation != 0.0f) {
                SDL_FPoint pivot = { dst.w * 0.5f, dst.h * 0.5f };
                SDL_RenderTextureRotated(window->sdlRenderer, img->__SDL_texture,
                                         NULL, &dst,
                                         (double)el->rotation, &pivot, SDL_FLIP_NONE);
            } else {
                SDL_RenderTexture(window->sdlRenderer, img->__SDL_texture, NULL, &dst);
            }
            // The clip is always set above now, so always restore the caller's.
            IMG_RESTORE_CLIP();

            // Square (non-rounded) border drawn as four edge strips.
            if (wantBorder) {
                const float bw = img->borderWidth;
                const SDL_Color bc = {
                    0, 0, 0, (Uint8)SDL_clamp((int)(op * 255.0f), 0, 255)
                };
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(window->sdlRenderer,
                                       bc.r, bc.g, bc.b, bc.a);
                SDL_FRect edges[4] = {
                    { bounds.x, bounds.y, bounds.w, bw },
                    { bounds.x, bounds.y + bounds.h - bw, bounds.w, bw },
                    { bounds.x, bounds.y + bw, bw, bounds.h - 2 * bw },
                    { bounds.x + bounds.w - bw, bounds.y + bw, bw, bounds.h - 2 * bw }
                };
                for (int i = 0; i < 4; i++) {
                    if (edges[i].w > 0 && edges[i].h > 0) {
                        SDL_RenderFillRect(window->sdlRenderer, &edges[i]);
                    }
                }
            }
        }
        #undef IMG_RESTORE_CLIP
}

static void RenderWidget_Video(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIVideo* v = (UIVideo*)base;
        if (!el->width || !el->height) return;

        // Decode any frames that are due for the current clock + push
        // queued audio.
        UIVideo_Tick(v, window->sdlRenderer);
        SDL_Texture* tex = UIVideo_GetTexture(v);
        if (!tex) return;

        const SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };
        if (bounds.w <= 0 || bounds.h <= 0) return;

        const int videoW = UIVideo_GetWidth(v);
        const int videoH = UIVideo_GetHeight(v);
        if (videoW <= 0 || videoH <= 0) return;

        // Compute destination rect from fillMode (mirror of UIImage).
        SDL_FRect dst = bounds;
        int needClip = 0;
        UIFillMode fm = FILL_FIT;
        // Inspect the widget's internal fillMode via UIVideo getter would
        // be cleaner; for now we always letterbox (FILL_FIT) so the
        // aspect ratio is preserved. UIVideo_SetFillMode is a no-op for
        // render until we expose a getter.
        (void)fm;
        const float texW = (float)videoW;
        const float texH = (float)videoH;
        const float s = SDL_min(bounds.w / texW, bounds.h / texH);
        dst.w = texW * s;
        dst.h = texH * s;
        dst.x = bounds.x + (bounds.w - dst.w) * 0.5f;
        dst.y = bounds.y + (bounds.h - dst.h) * 0.5f;
        needClip = (dst.x < bounds.x || dst.y < bounds.y ||
                    dst.x + dst.w > bounds.x + bounds.w ||
                    dst.y + dst.h > bounds.y + bounds.h);

        // Rounded corners (mirrors the UIImage radius path): composite the
        // frame into a scratch target, mask it to a rounded rect via a
        // Porter-Duff DST_IN blend, then blit the result. Rebuilt every frame
        // (the frame changes each tick), which is fine — video already decodes
        // per frame. Cross-platform: pure SDL render-target work, no per-OS
        // code, so it rounds the same on Windows / Linux / macOS.
        const float radius = UIVideo_GetRadius(v);
        if (radius > 0.0f) {
            const int tw = (int)ceilf(bounds.w);
            const int th = (int)ceilf(bounds.h);
            SDL_Texture* scratch = (tw > 0 && th > 0)
                ? SDL_CreateTexture(window->sdlRenderer, SDL_PIXELFORMAT_RGBA32,
                                    SDL_TEXTUREACCESS_TARGET, tw, th)
                : NULL;
            if (scratch) {
                const SDL_BlendMode kDstIn = SDL_ComposeCustomBlendMode(
                    SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                    SDL_BLENDOPERATION_ADD,
                    SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                    SDL_BLENDOPERATION_ADD);
                SDL_SetTextureBlendMode(scratch, SDL_BLENDMODE_BLEND);
                SDL_Texture* prevTarget = SDL_GetRenderTarget(window->sdlRenderer);

                // (1) frame -> scratch (in scratch-local coords).
                SDL_SetRenderTarget(window->sdlRenderer, scratch);
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                SDL_RenderClear(window->sdlRenderer);
                SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                SDL_FRect localDst = { dst.x - bounds.x, dst.y - bounds.y, dst.w, dst.h };
                SDL_SetTextureAlphaMod(tex, (Uint8)(op * 255.0f + 0.5f));
                SDL_RenderTexture(window->sdlRenderer, tex, NULL, &localDst);
                SDL_SetTextureAlphaMod(tex, 255);

                // (2) rounded mask -> (3) apply via DST_IN.
                SDL_Texture* mask = SDL_CreateTexture(window->sdlRenderer,
                    SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, tw, th);
                if (mask) {
                    SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderTarget(window->sdlRenderer, mask);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                    SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                    SDL_RenderClear(window->sdlRenderer);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                    SDL_FRect maskRect = { 0, 0, bounds.w, bounds.h };
                    const UIColor white = { 255, 255, 255, 1.0f };
                    DrawRoundedRectFill(window->sdlRenderer, maskRect, white, radius);

                    SDL_SetRenderTarget(window->sdlRenderer, scratch);
                    SDL_SetTextureBlendMode(mask, kDstIn);
                    SDL_FRect full = { 0, 0, bounds.w, bounds.h };
                    SDL_RenderTexture(window->sdlRenderer, mask, NULL, &full);
                    SDL_DestroyTexture(mask);
                }

                // (4) blit the rounded result back to the screen.
                SDL_SetRenderTarget(window->sdlRenderer, prevTarget);
                SDL_RenderTexture(window->sdlRenderer, scratch, NULL, &bounds);
                SDL_DestroyTexture(scratch);
                return;
            }
        }

        SDL_Rect __txtPrevClip;
        bool __txtHadClip = false;
        if (needClip) {
            __txtHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
            if (__txtHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__txtPrevClip);
            SDL_Rect clip = {
                (int)bounds.x, (int)bounds.y,
                (int)ceilf(bounds.w), (int)ceilf(bounds.h)
            };
            SDL_SetRenderClipRect(window->sdlRenderer, &clip);
        }
        SDL_SetTextureAlphaMod(tex, (Uint8)(op * 255.0f + 0.5f));
        SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
        SDL_SetTextureAlphaMod(tex, 255);
        if (needClip) {
            // Restore the caller's clip (e.g. a parent Scroll viewport), not NULL.
            SDL_SetRenderClipRect(window->sdlRenderer, __txtHadClip ? &__txtPrevClip : NULL);
        }
}

static void RenderWidget_Webview(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

#ifdef _WIN32
        UIWebView* wv = (UIWebView*)base;
        if (!el->width || !el->height) return;
        if (!el->visible) return;

        // Pull the SDL window's HWND for parenting.
        HWND hwnd = NULL;
        if (window->sdlWindow) {
            SDL_PropertiesID props = SDL_GetWindowProperties(window->sdlWindow);
            hwnd = (HWND)SDL_GetPointerProperty(
                props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
        }

        // Walk siblings: any visible widget with a higher z that
        // overlaps the webview's bounds should be punched out of its
        // host HWND so it stays visible (the WebView2 child paints on
        // top of the SDL surface otherwise).
        //
        // We also pull the widget's corner radius (UIRectangle / UIButton)
        // so the punch matches the rendered shape - a rectangular punch
        // around a rounded card would leave the 4 corner triangles of
        // the bounding box showing the SDL background, visible as a
        // faint frame around the card.
        RECT clipBuf[32];
        int  clipRadii[32];
        int  clipCount = 0;
        const float wx = el->x, wy = el->y;
        const float ww = *el->width, wh = *el->height;
        if (window->children) {
            for (int i = 0; i < window->children->count; i++) {
                UIWidget* sib = window->children->children[i];
                if (!sib || sib == el || !sib->visible) continue;
                if (sib->z <= el->z) continue;
                if (!sib->width || !sib->height) continue;
                const float sx = sib->x;
                const float sy = sib->y;
                const float sw = *sib->width;
                const float sh = *sib->height;
                // Rect intersection test.
                if (sx + sw <= wx || sy + sh <= wy ||
                    sx >= wx + ww || sy >= wy + wh) continue;
                if (clipCount < (int)(sizeof(clipBuf)/sizeof(clipBuf[0]))) {
                    clipBuf[clipCount].left   = (LONG)sx;
                    clipBuf[clipCount].top    = (LONG)sy;
                    clipBuf[clipCount].right  = (LONG)(sx + sw);
                    clipBuf[clipCount].bottom = (LONG)(sy + sh);

                    // Best-effort radius probe by widget type. Text /
                    // mouse-areas / file-drops stay rectangular (0).
                    int radius = 0;
                    UIWidgetBase* sb = (UIWidgetBase*)sib->data;
                    if (sb && sb->__widget_type) {
                        if (!strcmp(sb->__widget_type, UI_WIDGET_RECTANGLE)) {
                            radius = (int)((UIRectangle*)sb)->radius;
                        } else if (!strcmp(sb->__widget_type, UI_WIDGET_BUTTON)) {
                            UIButton* btn = (UIButton*)sb;
                            if (btn->background) radius = (int)btn->background->radius;
                        }
                    }
                    clipRadii[clipCount] = radius;
                    clipCount++;
                }
            }
        }

        // Paint the configured border on the SDL surface BEFORE the
        // host HWND eats the area. UIWebView_RendererTick insets the
        // host by borderWidth, leaving the border ring visible.
        extern void UIWebView_GetVisuals(const UIWebView*, float*, float*,
                                         UIColor*, int*);
        float wvRadius = 0.0f, wvBorderW = 0.0f;
        UIColor wvBorderColor = { 0, 0, 0, 0.0f };
        int wvHasBorder = 0;
        UIWebView_GetVisuals(wv, &wvRadius, &wvBorderW, &wvBorderColor, &wvHasBorder);
        if (wvHasBorder && wvBorderW > 0.0f && window->sdlRenderer) {
            // Paint a hollow ring: outer rounded rect in border colour
            // followed by inner rounded rect in the window's clear
            // colour. We can't fill the whole bounding box with border
            // colour because the host HWND will be inset to expose the
            // ring - but higher-z widgets sitting on top of the
            // webview (overlays with their own rounded shape) punch
            // ROUNDED holes in the host HWND, and inside those holes
            // the SDL surface shows through. A solid border-colour
            // fill would leak through the overlay's bounding-box
            // corners (the triangles outside the rounded card body).
            SDL_FRect outer = { wx, wy, ww, wh };
            DrawRoundedRectFill(window->sdlRenderer, outer, wvBorderColor, wvRadius);
            SDL_FRect inner = {
                wx + wvBorderW, wy + wvBorderW,
                ww - 2.0f * wvBorderW, wh - 2.0f * wvBorderW
            };
            if (inner.w > 0.0f && inner.h > 0.0f) {
                float innerR = wvRadius - wvBorderW;
                if (innerR < 0.0f) innerR = 0.0f;
                DrawRoundedRectFill(window->sdlRenderer, inner,
                                    window->backgroundColor, innerR);
            }
            FlushRenderBatch(window->sdlRenderer);
        }

        extern void UIWebView_RendererTick(UIWebView*, HWND, int, int, int, int,
                                           const RECT*, const int*, int);
        UIWebView_RendererTick(wv, hwnd,
                               (int)wx, (int)wy, (int)ww, (int)wh,
                               clipBuf, clipRadii, clipCount);
#elif defined(__linux__) && defined(MOCIDA_HAS_WEBKITGTK)
        // Linux WebKitGTK path: paint optional border on the SDL surface
        // (same shape the Windows path uses), then ask the webview for
        // its latest snapshot texture and composite it inside the inset
        // area. The MVP doesn't yet round the corners — the snapshot is
        // drawn as a straight rectangle inside the border.
        UIWebView* wv = (UIWebView*)base;
        if (!el->width || !el->height || !el->visible) return;
        const float wx = el->x, wy = el->y;
        const float ww = *el->width, wh = *el->height;

        extern void UIWebView_GetVisuals(const UIWebView*, float*, float*,
                                         UIColor*, int*);
        extern SDL_Texture* UIWebView_GetSnapshotTexture_Linux(UIWebView*, SDL_Renderer*, int, int);

        float wvRadius = 0.0f, wvBorderW = 0.0f;
        UIColor wvBorderColor = { 0, 0, 0, 0.0f };
        int wvHasBorder = 0;
        UIWebView_GetVisuals(wv, &wvRadius, &wvBorderW, &wvBorderColor, &wvHasBorder);

        SDL_FRect dst = { wx, wy, ww, wh };
        if (wvHasBorder && wvBorderW > 0.0f) {
            UIColor bc = wvBorderColor; bc.a *= op;
            SDL_FRect outer = { wx, wy, ww, wh };
            DrawRoundedRectFill(window->sdlRenderer, outer, bc, wvRadius);
            FlushRenderBatch(window->sdlRenderer);
            dst.x += wvBorderW;
            dst.y += wvBorderW;
            dst.w -= 2.0f * wvBorderW;
            dst.h -= 2.0f * wvBorderW;
        }
        if (dst.w > 0.0f && dst.h > 0.0f) {
            SDL_Texture* wvTex = UIWebView_GetSnapshotTexture_Linux(
                wv, window->sdlRenderer, (int)dst.w, (int)dst.h);
            if (wvTex) {
                SDL_SetTextureBlendMode(wvTex, SDL_BLENDMODE_BLEND);

                // Inner corner radius: when bordered, nest inside the ring
                // exactly like the border path's inner rect; otherwise use
                // the full radius.
                float innerR = wvRadius;
                if (wvHasBorder && wvBorderW > 0.0f) {
                    innerR = wvRadius - wvBorderW;
                    if (innerR < 0.0f) innerR = 0.0f;
                }

                const int rtw = (int)ceilf(dst.w);
                const int rth = (int)ceilf(dst.h);

                // Round only when there is a real radius; otherwise keep the
                // straight, allocation-free fast path.
                SDL_Texture* scratch = (innerR > 0.5f && rtw > 0 && rth > 0)
                    ? SDL_CreateTexture(window->sdlRenderer,
                        SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, rtw, rth)
                    : NULL;

                if (scratch) {
                    // Porter-Duff DST_IN: dst' = dst * src_alpha. Same blend
                    // the UIImage rounded path uses.
                    const SDL_BlendMode kDstInWv = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                        SDL_BLENDOPERATION_ADD,
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                        SDL_BLENDOPERATION_ADD);

                    SDL_SetTextureBlendMode(scratch, SDL_BLENDMODE_BLEND);
                    SDL_Texture* prevTarget = SDL_GetRenderTarget(window->sdlRenderer);

                    // (1) Snapshot -> scratch at local origin.
                    SDL_SetRenderTarget(window->sdlRenderer, scratch);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                    SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                    SDL_RenderClear(window->sdlRenderer);
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                    SDL_FRect localDst = { 0.0f, 0.0f, dst.w, dst.h };
                    SDL_RenderTexture(window->sdlRenderer, wvTex, NULL, &localDst);

                    // (2) White rounded mask -> its own target.
                    SDL_Texture* mask = SDL_CreateTexture(window->sdlRenderer,
                        SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, rtw, rth);
                    if (mask) {
                        SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
                        SDL_SetRenderTarget(window->sdlRenderer, mask);
                        SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_NONE);
                        SDL_SetRenderDrawColor(window->sdlRenderer, 0, 0, 0, 0);
                        SDL_RenderClear(window->sdlRenderer);
                        SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);

                        SDL_FRect maskRect = { 0.0f, 0.0f, dst.w, dst.h };
                        const UIColor white = { 255, 255, 255, 1.0f };
                        DrawRoundedRectFill(window->sdlRenderer, maskRect, white, innerR);

                        // (3) DST_IN: clip scratch to the rounded shape.
                        SDL_SetRenderTarget(window->sdlRenderer, scratch);
                        SDL_SetTextureBlendMode(mask, kDstInWv);
                        SDL_RenderTexture(window->sdlRenderer, mask, NULL, &maskRect);
                        SDL_DestroyTexture(mask);
                    }

                    // (4) Blit rounded scratch to screen with opacity.
                    SDL_SetRenderTarget(window->sdlRenderer, prevTarget);
                    SDL_SetTextureBlendMode(scratch, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureAlphaMod(scratch, (Uint8)(op * 255.0f + 0.5f));
                    SDL_RenderTexture(window->sdlRenderer, scratch, NULL, &dst);
                    SDL_SetTextureAlphaMod(scratch, 255);
                    SDL_DestroyTexture(scratch);
                } else {
                    // No radius (or alloc failed): straight blit, unchanged.
                    SDL_SetTextureAlphaMod(wvTex, (Uint8)(op * 255.0f + 0.5f));
                    SDL_RenderTexture(window->sdlRenderer, wvTex, NULL, &dst);
                    SDL_SetTextureAlphaMod(wvTex, 255);
                }
            }
        }
#elif defined(__APPLE__) && defined(MOCIDA_HAS_WKWEBVIEW)
        // macOS WKWebView path: the webview is a native NSView subview of
        // the SDL window's NSWindow.contentView. It paints itself (and
        // handles its own rounded corners / border via its CALayer), so
        // there is no SDL-side compositing here — we only forward the
        // current bounds + visibility to the Cocoa backend, which
        // positions the subview (flipping Y into Cocoa's bottom-left
        // space). Unlike the early-return paths above we ALSO tick when
        // hidden so the backend can hide the subview.
        UIWebView* wv = (UIWebView*)base;
        if (!el->width || !el->height) return;

        void* nsWindow = NULL;
        if (window->sdlWindow) {
            SDL_PropertiesID props = SDL_GetWindowProperties(window->sdlWindow);
#if defined(MOCIDA_IOS)
            // iOS: the UIKit backend wants the UIWindow.
            nsWindow = SDL_GetPointerProperty(
                props, SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
#else
            nsWindow = SDL_GetPointerProperty(
                props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
#endif
        }

        extern void UIWebView_RendererTick_Mac(UIWebView*, void*,
                                               int, int, int, int, int);
        UIWebView_RendererTick_Mac(wv, nsWindow,
                                   (int)el->x, (int)el->y,
                                   (int)*el->width, (int)*el->height,
                                   el->visible ? 1 : 0);
#else
        // ---- No webview backend compiled in ----------------------------
        // Reached when the build has no UIWebView implementation for this
        // platform — most commonly Linux without WebKitGTK (the
        // libwebkit2gtk-4.x dev package was absent at configure time, so
        // MOCIDA_HAS_WEBKITGTK is undefined and UIWebView_Create returned a
        // no-op stub). Rather than leave a silently-blank rectangle that
        // looks like a broken page, paint a clear error placeholder so the
        // missing dependency is obvious on screen.
        if (!el->width || !el->height || !el->visible) return;
        {
            const float wx = el->x, wy = el->y;
            const float ww = *el->width, wh = *el->height;
            SDL_FRect box = { wx, wy, ww, wh };

            // Muted slate card so the light message text reads against it.
            UIColor bg = { 30, 41, 59, 1.0f }; bg.a *= op;   // slate-800
            DrawRoundedRectFill(window->sdlRenderer, box, bg, 8.0f);

            const char* msg =
#if defined(__linux__)
                "WebView unavailable\n\n"
                "WebKitGTK was not found at build time.\n"
                "Install the library and rebuild:\n"
                "sudo apt install libwebkit2gtk-4.1-dev";
#else
                "WebView unavailable: no backend for this platform.";
#endif

            // Resolve a usable font path directly so the placeholder works
            // even if UISearchFonts() was never called by the host app.
            const char* fpath = NULL;
#if defined(__APPLE__)
            // /Library/Fonts/Arial.ttf does not exist on modern macOS; Arial
            // ships in /System/Library/Fonts/Supplemental, Helvetica.ttc is
            // always present. Probe candidates so the placeholder still draws.
            static const char* kFontCands[] = {
                "/System/Library/Fonts/Supplemental/Arial.ttf",
                "/Library/Fonts/Arial Unicode.ttf",
                "/System/Library/Fonts/Helvetica.ttc",
                "/System/Library/Fonts/SFNS.ttf",
                NULL
            };
            for (int i = 0; kFontCands[i]; i++) {
                FILE* tf = fopen(kFontCands[i], "rb");
                if (tf) { fclose(tf); fpath = kFontCands[i]; break; }
            }
#else
            static const char* kFontCands[] = {
                "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
                NULL
            };
            for (int i = 0; kFontCands[i]; i++) {
                FILE* tf = fopen(kFontCands[i], "rb");
                if (tf) { fclose(tf); fpath = kFontCands[i]; break; }
            }
#endif
            TTF_Font* font = fpath ? GetFont(fpath, 15.0f * g_textSS) : NULL;
            if (font) {
                SDL_Color sc = { 226, 232, 240,
                                 (Uint8)SDL_clamp((int)(op * 255.0f), 0, 255) };
                int wrapW = (int)(ww - 48.0f);
                if (wrapW < 1) wrapW = 1;
                SDL_Surface* surf = TTF_RenderText_Blended_Wrapped(
                    font, msg, strlen(msg), sc, wrapW * g_textSS);
                if (surf) {
                    SDL_Texture* tex = MakeTextTexture(window->sdlRenderer, surf);
                    if (tex) {
                        float tw = 0, th = 0;
                        SDL_GetTextureSize(tex, &tw, &th);
                        tw /= g_textSS; th /= g_textSS;   // texture is g_textSS×
                        SDL_FRect tdst = { wx + (ww - tw) * 0.5f,
                                           wy + (wh - th) * 0.5f, tw, th };
                        SDL_RenderTexture(window->sdlRenderer, tex, NULL, &tdst);
                        SDL_DestroyTexture(tex);
                    }
                }
            }
        }
#endif
}

static void RenderWidget_FileDrop(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIFileDrop* fd = (UIFileDrop*)base;
        if (!el->width || !el->height) return;
        SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };

        const UIColor bgRaw  = fd->dragOver ? fd->activeBgColor     : fd->bgColor;
        const UIColor brRaw  = fd->dragOver ? fd->activeBorderColor : fd->borderColor;
        UIColor bg = bgRaw; bg.a *= op;
        UIColor br = brRaw; br.a *= op;
        DrawRoundedRectWithBorder(window->sdlRenderer, bounds, bg, fd->radius,
                                  (int)fd->borderWidth, br);

        // Centred prompt text.
        if (fd->prompt && *fd->prompt && fd->fontFamily) {
            TTF_Font* font = GetFont(fd->fontFamily, fd->fontSize * g_textSS);
            if (font) {
                TTF_SetFontStyle(font, TTF_STYLE_NORMAL);
                UIColor tc = fd->textColor; tc.a *= op;
                SDL_Color sc = {(Uint8)tc.r,(Uint8)tc.g,(Uint8)tc.b,
                                (Uint8)SDL_clamp((int)(tc.a*255.0f),0,255)};
                const size_t len = strlen(fd->prompt);
                SDL_Surface* surf = TTF_RenderText_Blended(font, fd->prompt, len, sc);
                if (surf) {
                    SDL_Texture* tex = MakeTextTexture(window->sdlRenderer, surf);
                    if (tex) {
                        float tw=0, th=0;
                        SDL_GetTextureSize(tex, &tw, &th);
                        tw /= g_textSS; th /= g_textSS;   // texture is g_textSS×
                        SDL_FRect dst = { bounds.x + (bounds.w - tw) * 0.5f,
                                          bounds.y + (bounds.h - th) * 0.5f,
                                          tw, th };
                        SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
                        SDL_DestroyTexture(tex);
                    }
                }
            }
        }
}

static void RenderWidget_Checkbox(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UICheckbox* c = (UICheckbox*)base;
        if (!el->width || !el->height) return;
        SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };

        UIColor boxC    = c->boxColor;    boxC.a    *= op;
        UIColor borderC = c->borderColor; borderC.a *= op;
        UIColor checkC  = c->checkColor;  checkC.a  *= op;

        // Box
        DrawRoundedRectWithBorder(window->sdlRenderer, bounds,
                                  boxC, c->radius,
                                  (int)c->borderWidth, borderC);

        // Ease _phase toward the checked target.
        const float target = c->checked ? 1.0f : 0.0f;
        if (c->animMs > 0) {
            const float k = 1.0f - powf(0.3f, 1.0f / (float)c->animMs);
            c->_phase += (target - c->_phase) * k * 16.0f;
            if ((target == 1.0f && c->_phase > 0.999f) ||
                (target == 0.0f && c->_phase < 0.001f)) {
                c->_phase = target;
            }
        } else {
            c->_phase = target;
        }

        // Draw the check mark as two line segments forming a "✓". The
        // stroke length is revealed proportionally to _phase, so it
        // looks like the symbol is being drawn from start to end (and
        // erased back when unchecking).
        if (c->_phase > 0.001f) {
            const float ph = c->_phase;
            // Three control points in normalised coordinates within
            // the checkbox bounds. Tuned to feel balanced regardless
            // of box size.
            const float P1x = 0.22f, P1y = 0.52f;  // upper-left start
            const float P2x = 0.43f, P2y = 0.73f;  // lower-middle corner
            const float P3x = 0.80f, P3y = 0.30f;  // upper-right end

            const float ax = bounds.x + bounds.w * P1x;
            const float ay = bounds.y + bounds.h * P1y;
            const float bx = bounds.x + bounds.w * P2x;
            const float by = bounds.y + bounds.h * P2y;
            const float cx = bounds.x + bounds.w * P3x;
            const float cy = bounds.y + bounds.h * P3y;

            const float L1 = sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
            const float L2 = sqrtf((cx - bx) * (cx - bx) + (cy - by) * (cy - by));
            const float total = L1 + L2;
            const float visible = total * ph;

            // Stroke thickness scales with box size so the mark stays
            // readable at any scale.
            const float minDim = SDL_min(bounds.w, bounds.h);
            const float thick = SDL_max(1.2f, minDim * 0.12f);
            const float radius = thick * 0.5f;
            const float step = SDL_max(0.5f, radius * 0.6f);

            // Helper to walk a segment and stamp circles at `step`
            // intervals up to `endDist`. Returns the distance covered.
            // Inlined as two loops to keep the code C and dependency-free.
            float drawn = 0.0f;

            // Segment 1: A -> B
            {
                const float maxD = SDL_min(visible, L1);
                if (maxD > 0.0f && L1 > 0.0f) {
                    const float dx = (bx - ax) / L1;
                    const float dy = (by - ay) / L1;
                    for (float d = 0.0f; d <= maxD; d += step) {
                        const float px = ax + dx * d;
                        const float py = ay + dy * d;
                        DrawCircle(window->sdlRenderer, px, py, radius, checkC);
                    }
                    // Cap at the end of the visible portion so the
                    // stroke doesn't have a gap.
                    const float ex = ax + dx * maxD;
                    const float ey = ay + dy * maxD;
                    DrawCircle(window->sdlRenderer, ex, ey, radius, checkC);
                    drawn = maxD;
                }
            }

            // Segment 2: B -> C, only after segment 1 is fully drawn.
            if (visible > L1 && L2 > 0.0f) {
                const float remaining = SDL_min(visible - L1, L2);
                const float dx = (cx - bx) / L2;
                const float dy = (cy - by) / L2;
                for (float d = 0.0f; d <= remaining; d += step) {
                    const float px = bx + dx * d;
                    const float py = by + dy * d;
                    DrawCircle(window->sdlRenderer, px, py, radius, checkC);
                }
                const float ex = bx + dx * remaining;
                const float ey = by + dy * remaining;
                DrawCircle(window->sdlRenderer, ex, ey, radius, checkC);
                (void)drawn;
            }
        }
}

static void RenderWidget_Slider(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UISlider* s = (UISlider*)base;
        if (!el->width || !el->height) return;

        const float W = *el->width;
        const float H = *el->height;
        const float trackY = el->y + (H - s->trackHeight) * 0.5f;
        SDL_FRect track = { el->x, trackY, W, s->trackHeight };

        UIColor trackC = s->trackColor; trackC.a *= op;
        UIColor fillC  = s->fillColor;  fillC.a  *= op;
        UIColor knobC  = s->knobColor;  knobC.a  *= op;

        DrawRoundedRectFill(window->sdlRenderer, track, trackC, s->trackHeight * 0.5f);

        const float range = (s->maxValue - s->minValue);
        const float ratio = (range > 0.0f) ? (s->value - s->minValue) / range : 0.0f;
        SDL_FRect filled = { el->x, trackY, W * ratio, s->trackHeight };
        if (filled.w > 0.0f) {
            DrawRoundedRectFill(window->sdlRenderer, filled, fillC, s->trackHeight * 0.5f);
        }

        // Knob: filled circle centred at the value position.
        const float knobX = el->x + W * ratio;
        const float knobY = el->y + H * 0.5f;
        DrawCircle(window->sdlRenderer, knobX, knobY, s->knobRadius, knobC);
}

static void RenderWidget_ProgressBar(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIProgressBar* p = (UIProgressBar*)base;
        if (!el->width || !el->height) return;
        SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };

        UIColor trackC = p->trackColor; trackC.a *= op;
        UIColor fillC  = p->fillColor;  fillC.a  *= op;

        DrawRoundedRectFill(window->sdlRenderer, bounds, trackC, p->radius);

        if (p->indeterminate) {
            // Advance phase based on wall-clock so the strip travels
            // independently of frame timing.
            const float t = (float)((SDL_GetTicks() % 1500ULL)) / 1500.0f;
            const float segW = bounds.w * 0.3f;
            const float x    = bounds.x + (bounds.w + segW) * t - segW;
            const float clampedX = (x < bounds.x) ? bounds.x : x;
            const float clampedW = (x + segW > bounds.x + bounds.w)
                                   ? (bounds.x + bounds.w - clampedX)
                                   : (segW - (clampedX - x));
            if (clampedW > 0.0f) {
                SDL_FRect bar = { clampedX, bounds.y, clampedW, bounds.h };
                DrawRoundedRectFill(window->sdlRenderer, bar, fillC, p->radius);
            }
            (void)p->_phase;
        } else {
            float v = p->value;
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            SDL_FRect bar = { bounds.x, bounds.y, bounds.w * v, bounds.h };
            if (bar.w > 0.0f) {
                DrawRoundedRectFill(window->sdlRenderer, bar, fillC, p->radius);
            }
        }
}

static void RenderWidget_TextField(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UITextField* tf = (UITextField*)base;
        if (!el->width || !el->height) return;
        SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };

        UIColor bg     = tf->bgColor;       bg.a     *= op;
        UIColor border = (tf->focused ? tf->borderColorFocused : tf->borderColor);
        border.a *= op;

        DrawRoundedRectWithBorder(window->sdlRenderer, bounds,
                                  bg, tf->radius,
                                  (int)tf->borderWidth, border);

        // Decide which string to render and which colour.
        const int   showPlaceholder = (tf->textLen == 0 && tf->placeholder);
        const char* renderStr = showPlaceholder ? tf->placeholder : tf->text;
        int         renderLen = showPlaceholder
                              ? (int)strlen(tf->placeholder)
                              : tf->textLen;

        // Password mask: replace each glyph with a bullet (U+2022 in UTF-8
        // is e2 80 a2). For simplicity we use ASCII '*' here.
        char  passBuf[256];
        int   passUsed = 0;
        if (!showPlaceholder && tf->passwordMask && renderLen > 0) {
            int n = renderLen;
            if (n > (int)sizeof(passBuf) - 1) n = sizeof(passBuf) - 1;
            for (int i = 0; i < n; i++) passBuf[i] = '*';
            passBuf[n] = '\0';
            renderStr = passBuf;
            renderLen = n;
            passUsed  = 1;
        }
        (void)passUsed;

        // GetFont(NULL, size) returns the default font, so a field with no
        // explicit fontFamily still renders its text (matches UIText, which
        // calls GetFont the same way). Guarding on fontFamily here was why a
        // field with no `font:` showed nothing despite holding text.
        TTF_Font* font = (tf->fontSize > 0.0f)
            ? GetFont(tf->fontFamily, tf->fontSize) : NULL;
        if (font) {
            TTF_SetFontStyle(font, (TTF_FontStyleFlags)tf->fontStyle);
        }

        // Lazily regenerate the text texture when the content changed.
        // `textChanged` is reused below to gate the (expensive) per-glyph
        // caret-offset measurement so it doesn't run every frame.
        const int textChanged = (!tf->__SDL_textTexture ||
                                 tf->__cachedTextLen != renderLen);
        if (font && textChanged) {
            if (tf->__SDL_textTexture) {
                SDL_DestroyTexture(tf->__SDL_textTexture);
                tf->__SDL_textTexture = NULL;
            }
            const UIColor c = showPlaceholder ? tf->placeholderColor : tf->textColor;
            SDL_Color sc = { (Uint8)c.r, (Uint8)c.g, (Uint8)c.b,
                             (Uint8)SDL_clamp((int)(c.a * 255.0f), 0, 255) };
            if (renderLen > 0) {
                // Rasterize at g_textSS× (drawn into a logical-sized dst below)
                // so the text stays crisp under SSAA. Caret/selection keep
                // measuring with the logical `font`, so picking is unaffected.
                TTF_Font* rfont = GetFont(tf->fontFamily, tf->fontSize * g_textSS);
                if (rfont) TTF_SetFontStyle(rfont, (TTF_FontStyleFlags)tf->fontStyle);
                SDL_Surface* surf = rfont
                    ? TTF_RenderText_Blended(rfont, renderStr, (size_t)renderLen, sc)
                    : NULL;
                if (surf) {
                    tf->__SDL_textTexture =
                        MakeCenteredTextTexture(window->sdlRenderer, surf);
                }
            }
            tf->__cachedTextLen = renderLen;
        }

        // Rebuild __charOffsets so the dispatcher can map mouse x to a
        // caret position. We track offsets for the *actual* edited text
        // (tf->text), not for the placeholder. When the placeholder is
        // visible there is nothing to click into anyway.
        if (font && !showPlaceholder) {
            const int need = tf->textLen + 1;
            const int offsetsStale = (tf->__charOffsetsLen != need) || textChanged;
            if (tf->__charOffsetsLen != need) {
                int* p = (int*)realloc(tf->__charOffsets, (size_t)need * sizeof(int));
                if (p) {
                    tf->__charOffsets    = p;
                    tf->__charOffsetsLen = need;
                }
            }
            // Only re-measure per-glyph offsets when the text actually
            // changed — TTF_GetStringSize per character every frame is O(n)
            // shaping work that dominated focused-field CPU otherwise.
            if (offsetsStale && tf->__charOffsets && tf->__charOffsetsLen == need) {
                const char* measureStr = renderStr; // matches glyph rendering
                tf->__charOffsets[0] = 0;
                for (int i = 1; i <= tf->textLen; i++) {
                    int w = 0, h = 0;
                    TTF_GetStringSize(font, measureStr, (size_t)i, &w, &h);
                    tf->__charOffsets[i] = w;
                }
            }
        } else if (showPlaceholder) {
            // Discard stale offsets so a click on an empty field can't
            // land the caret past 0. The dispatcher already early-outs
            // when textLen <= 0.
            tf->__charOffsetsLen = 0;
        }

        // Clip drawing of glyphs + caret to the inside of the field. Save the
        // caller's clip first (e.g. a parent Scroll's viewport) and restore it
        // after — otherwise resetting to NULL would wipe the outer clip and let
        // following siblings overflow the scroll.
        SDL_Rect __tfPrevClip;
        const bool __tfHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
        if (__tfHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__tfPrevClip);
        SDL_Rect clip = {
            (int)(bounds.x + tf->paddingLeft),
            (int)(bounds.y),
            (int)(bounds.w - (tf->paddingLeft + tf->paddingRight)),
            (int)(bounds.h)
        };
        // INTERSECT with the caller's clip (a parent Scroll's viewport) instead of
        // replacing it — otherwise a field scrolled OUT of the viewport still draws
        // its box/text at its own (off-viewport) bounds, escaping the scroll clip.
        if (__tfHadClip) {
            SDL_Rect __tfIsect;
            if (SDL_GetRectIntersection(&clip, &__tfPrevClip, &__tfIsect)) {
                SDL_SetRenderClipRect(window->sdlRenderer, &__tfIsect);
            } else {
                SDL_Rect __tfEmpty = { __tfPrevClip.x, __tfPrevClip.y, 0, 0 };
                SDL_SetRenderClipRect(window->sdlRenderer, &__tfEmpty);
            }
        } else {
            SDL_SetRenderClipRect(window->sdlRenderer, &clip);
        }

        // Selection highlight - drawn behind the glyphs so the text
        // colour stays untouched.
        if (!showPlaceholder && tf->selAnchor >= 0 &&
            tf->selAnchor != tf->caretPos &&
            tf->__charOffsets && tf->__charOffsetsLen == tf->textLen + 1) {
            int s = tf->selAnchor, e = tf->caretPos;
            if (s > e) { int t = s; s = e; e = t; }
            if (s < 0) s = 0;
            if (e > tf->textLen) e = tf->textLen;
            const float sx = (float)tf->__charOffsets[s];
            const float ex = (float)tf->__charOffsets[e];
            const float caretH = tf->fontSize * 1.1f;
            SDL_FRect selRect = {
                bounds.x + tf->paddingLeft + sx,
                bounds.y + (bounds.h - caretH) * 0.5f,
                ex - sx,
                caretH
            };
            UIColor sc2 = tf->selectionColor; sc2.a *= op;
            DrawRoundedRectFill(window->sdlRenderer, selRect, sc2, 2.0f);
        }

        if (tf->__SDL_textTexture && renderLen > 0) {
            float tw = 0.0f, th = 0.0f;
            SDL_GetTextureSize(tf->__SDL_textTexture, &tw, &th);
            tw /= g_textSS; th /= g_textSS;   // texture is g_textSS× — logical
            const float inkShift = SDL_GetFloatProperty(SDL_GetTextureProperties(tf->__SDL_textTexture),
                                                        TEXT_INK_SHIFT, 0.0f) / g_textSS;
            const float tx = SnapTextPixel(bounds.x + tf->paddingLeft);
            const float ty = SnapTextPixel(bounds.y + (bounds.h - th) * 0.5f + inkShift);
            SDL_FRect dst = { tx, ty, tw, th };

            /* Placeholder pulse: only when the field is empty, unfocused,
             * and SetPlaceholderAnimated(true) was called. Sine on a
             * 2.5 s period, gentle band 55% .. 100%. */
            float alpha = op;
            if (showPlaceholder && tf->placeholderAnimated && !tf->focused) {
                const double t = (double)SDL_GetTicks() * 0.001;
                const double s = (SDL_sin(t * 2.5132741) + 1.0) * 0.5; /* 2pi/2.5 */
                alpha = op * (float)(0.55 + 0.45 * s);
            }
            SDL_SetTextureAlphaMod(tf->__SDL_textTexture, (Uint8)(alpha * 255.0f + 0.5f));
            SDL_RenderTexture(window->sdlRenderer, tf->__SDL_textTexture, NULL, &dst);
            SDL_SetTextureAlphaMod(tf->__SDL_textTexture, 255);
        }

        // Caret. Position derives from substring width up to the caret.
        if (tf->focused && font) {
            /* Caret blink: cadence configurable via SetCaretBlinkRate.
             * blinkMs <= 0 keeps it solid (useful for screenshots). */
            const int blinkMs = tf->caretBlinkMs;
            int visible;
            if (blinkMs <= 0) {
                visible = 1;
            } else {
                const Uint64 t = SDL_GetTicks();
                visible = (int)(((t / (Uint64)blinkMs) & 1ULL) == 0);
            }
            if (visible) {
                int caretBytes = tf->caretPos;
                if (caretBytes > tf->textLen) caretBytes = tf->textLen;

                int w = 0, h = 0;
                const char* measureStr = renderStr;
                int          measureLen = caretBytes;
                if (tf->passwordMask) {
                    // For password fields, measure '*' repeated to caretBytes.
                    measureStr = passBuf;
                    if (measureLen > (int)sizeof(passBuf) - 1)
                        measureLen = sizeof(passBuf) - 1;
                }
                if (measureLen > 0) {
                    TTF_GetStringSize(font, measureStr, (size_t)measureLen, &w, &h);
                }
                const float caretX = bounds.x + tf->paddingLeft + (float)w;
                const float caretH = tf->fontSize * 1.1f;
                const float caretY = bounds.y + (bounds.h - caretH) * 0.5f;
                UIColor cc = tf->caretColor; cc.a *= op;
                SDL_FRect caretRect = { caretX, caretY, 1.5f, caretH };
                DrawRoundedRectFill(window->sdlRenderer, caretRect, cc, 0.0f);
            }
        }

        SDL_SetRenderClipRect(window->sdlRenderer, __tfHadClip ? &__tfPrevClip : NULL);
}

// Span collector for a TextArea highlighter. mocida owns it, so no allocation
// crosses the FFI boundary — the callback only emits into it.
typedef struct { UITextSpan* items; int count; int cap; } UISpanSink;
static void UISpanSink_Emit(void* sinkv, int start, int end, UIColor color) {
    UISpanSink* s = (UISpanSink*)sinkv;
    if (!s || end <= start) return;
    if (s->count >= s->cap) {
        int nc = s->cap ? s->cap * 2 : 64;
        UITextSpan* p = (UITextSpan*)realloc(s->items, (size_t)nc * sizeof(UITextSpan));
        if (!p) return;
        s->items = p; s->cap = nc;
    }
    s->items[s->count].start = start;
    s->items[s->count].end   = end;
    s->items[s->count].color = color;
    s->count++;
}

// Color for byte position `pos` from the spans (default `def` when uncovered).
static SDL_Color SpanColorAt(const UISpanSink* sp, int pos, SDL_Color def) {
    if (sp) {
        for (int i = 0; i < sp->count; i++) {
            if (pos >= sp->items[i].start && pos < sp->items[i].end) {
                UIColor c = sp->items[i].color;
                SDL_Color r = { (Uint8)c.r, (Uint8)c.g, (Uint8)c.b,
                                (Uint8)SDL_clamp((int)(c.a * 255.0f), 0, 255) };
                return r;
            }
        }
    }
    return def;
}

// Render a visual line as one texture. With spans, each run of same-colored
// glyphs is rendered in its color and blitted onto a shared line surface (so the
// result is still one texture per line — cursor/selection math is unchanged).
static SDL_Texture* RenderLineColored(SDL_Renderer* rnd, TTF_Font* font,
                                      const char* text, int segStart, int segLen,
                                      const UISpanSink* sp, SDL_Color def) {
    if (segLen <= 0) return NULL;
    if (!sp || sp->count == 0) {
        SDL_Surface* surf = TTF_RenderText_Blended(font, text + segStart, (size_t)segLen, def);
        if (!surf) return NULL;
        return MakeTextTexture(rnd, surf);
    }
    int totalW = 0, totalH = 0;
    TTF_GetStringSize(font, text + segStart, (size_t)segLen, &totalW, &totalH);
    if (totalW <= 0 || totalH <= 0) return NULL;
    SDL_Surface* dest = SDL_CreateSurface(totalW, totalH, SDL_PIXELFORMAT_RGBA32);
    if (!dest) return NULL;
    SDL_ClearSurface(dest, 0.0f, 0.0f, 0.0f, 0.0f);
    const int end = segStart + segLen;
    int p = segStart;
    while (p < end) {
        SDL_Color rc = SpanColorAt(sp, p, def);
        int q = p + 1;
        while (q < end) {
            SDL_Color qc = SpanColorAt(sp, q, def);
            if (qc.r != rc.r || qc.g != rc.g || qc.b != rc.b || qc.a != rc.a) break;
            q++;
        }
        SDL_Surface* rs = TTF_RenderText_Blended(font, text + p, (size_t)(q - p), rc);
        if (rs) {
            int xoff = 0, hh = 0;
            if (p > segStart) TTF_GetStringSize(font, text + segStart, (size_t)(p - segStart), &xoff, &hh);
            SDL_SetSurfaceBlendMode(rs, SDL_BLENDMODE_NONE);
            SDL_Rect dst = { xoff, 0, rs->w, rs->h };
            SDL_BlitSurface(rs, NULL, dest, &dst);
            SDL_DestroySurface(rs);
        }
        p = q;
    }
    SDL_Texture* tex = SDL_CreateTextureFromSurface(rnd, dest);
    SDL_DestroySurface(dest);
    // `dest` is an SDL_CreateSurface surface; force BLEND so the composited
    // line never draws as an opaque (white) box on drivers where the texture
    // inherits the surface's NONE blend mode.
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

// Cached line-number glyph textures for the TextArea gutter. The gutter used to
// rasterize + DESTROY a fresh texture for every visible line number EVERY frame
// (~hundreds of texture builds/sec on a scrolled editor). That churn recycles
// GPU texture memory so fast that other text textures briefly showed stale
// content -> the "all text flickers, only on the editor screen" glitch. Here
// each number is rasterized once and kept; the cache is keyed by line number
// (hashed) and dropped wholesale when the font or colour changes.
#define LINENUM_CACHE 256
static SDL_Texture* g_lnTex[LINENUM_CACHE];
static int          g_lnNum[LINENUM_CACHE];   // line number in the slot (-1 = empty)
static float        g_lnW[LINENUM_CACHE], g_lnH[LINENUM_CACHE];
static TTF_Font*    g_lnFont = NULL;
static Uint32       g_lnColorKey = 0;

/* Process-wide TextArea wallpaper (path → texture). File-scope so TrimCaches
   can drop it before the renderer dies. */
static char*        s_taBgPath = NULL;
static SDL_Texture* s_taBgTex  = NULL;

static void CleanupLineNumCache(void) {
    for (int i = 0; i < LINENUM_CACHE; i++) {
        if (g_lnTex[i]) { SDL_DestroyTexture(g_lnTex[i]); g_lnTex[i] = NULL; }
        g_lnNum[i] = -1;
        g_lnW[i] = g_lnH[i] = 0;
    }
    g_lnFont = NULL;
    g_lnColorKey = 0;
}

static void CleanupTextAreaBgCache(void) {
    if (s_taBgTex) { SDL_DestroyTexture(s_taBgTex); s_taBgTex = NULL; }
    SDL_free(s_taBgPath); s_taBgPath = NULL;
}

static SDL_Texture* GetLineNumTexture(SDL_Renderer* r, TTF_Font* font,
                                      SDL_Color c, int num,
                                      float* outW, float* outH) {
    const Uint32 key = ((Uint32)c.r << 24) | ((Uint32)c.g << 16) |
                       ((Uint32)c.b << 8)  | (Uint32)c.a;
    if (g_lnFont != font || g_lnColorKey != key) {
        for (int i = 0; i < LINENUM_CACHE; i++) {
            if (g_lnTex[i]) { SDL_DestroyTexture(g_lnTex[i]); g_lnTex[i] = NULL; }
            g_lnNum[i] = -1;
        }
        g_lnFont = font;
        g_lnColorKey = key;
    }
    if (num < 0) return NULL;
    const int slot = ((unsigned)num) % LINENUM_CACHE;
    if (g_lnTex[slot] && g_lnNum[slot] == num) {
        if (outW) *outW = g_lnW[slot];
        if (outH) *outH = g_lnH[slot];
        return g_lnTex[slot];
    }
    if (g_lnTex[slot]) { SDL_DestroyTexture(g_lnTex[slot]); g_lnTex[slot] = NULL; }
    char buf[16];
    SDL_snprintf(buf, sizeof(buf), "%d", num);
    SDL_Surface* s = TTF_RenderText_Blended(font, buf, strlen(buf), c);
    g_lnTex[slot] = s ? MakeTextTexture(r, s) : NULL;
    g_lnNum[slot] = num;
    if (g_lnTex[slot]) {
        float tw = 0, th = 0;
        SDL_GetTextureSize(g_lnTex[slot], &tw, &th);
        g_lnW[slot] = tw; g_lnH[slot] = th;
    } else {
        g_lnW[slot] = g_lnH[slot] = 0;
    }
    if (outW) *outW = g_lnW[slot];
    if (outH) *outH = g_lnH[slot];
    return g_lnTex[slot];
}

// Sum of inline-gap widths inserted within a single line, from its start `segStart`
// up to and including byte `b`. Only gaps ON THIS LINE shift its x-offsets — a gap
// on an earlier line must NOT push the current line's glyphs right.
static float TA_GapInLine(const UITextArea* ta, int segStart, int b) {
    if (!ta || ta->__gapCount <= 0) return 0.0f;
    float g = 0.0f;
    for (int i = 0; i < ta->__gapCount; i++)
        if (ta->__gapAt[i] >= segStart && ta->__gapAt[i] <= b) g += ta->__gapW[i];
    return g;
}

// Build (lazily) the glyph texture + per-char offset table for a single visual
// line `li`, if not already built. Cheap no-op when already cached. `font` is the
// logical-metrics font, `rfont` the g_textSS× rasterization font. Used by the
// virtualized renderer so only on-screen lines pay the shaping/texture cost.
static void TA_EnsureLineBuilt(UIWindow* window, UITextArea* ta,
                               TTF_Font* font, TTF_Font* rfont, int li) {
    if (!ta || li < 0 || li >= ta->linesLen) return;
    if (ta->lineCharOffsets[li]) return;   // already built

    const int segStart = ta->lineStarts[li];
    const int segLen   = ta->lineLengths[li];

    const UIColor c = ta->textColor;
    const SDL_Color sc = { (Uint8)c.r, (Uint8)c.g, (Uint8)c.b,
                           (Uint8)SDL_clamp((int)(c.a * 255.0f), 0, 255) };

    if (segLen > 0) {
        // Wrap the cached whole-document spans as a sink view for RenderLineColored.
        UISpanSink hl = { ta->__hlSpans, ta->__hlSpanCount, ta->__hlSpanCount };
        ta->lineTextures[li] = RenderLineColored(
            window->sdlRenderer, rfont, ta->text, segStart, segLen, &hl, sc);
        if (ta->lineTextures[li]) {
            SDL_SetTextureScaleMode(ta->lineTextures[li], SDL_SCALEMODE_LINEAR);
        }
    } else {
        ta->lineTextures[li] = NULL;
    }

    const int need = segLen + 1;
    ta->lineCharOffsetsLen[li] = need;
    ta->lineCharOffsets[li] = (int*)calloc(need, sizeof(int));
    if (ta->lineCharOffsets[li]) {
        // Fold inline gaps into the offsets so caret / click / selection and
        // GetByteScreenPos account for the reserved space (draw splits to match).
        ta->lineCharOffsets[li][0] = (int)(TA_GapInLine(ta, segStart, segStart) + 0.5f);
        for (int k = 1; k < need; k++) {
            int w = 0, h = 0;
            TTF_GetStringSize(font, ta->text + segStart, (size_t)k, &w, &h);
            ta->lineCharOffsets[li][k] = w + (int)(TA_GapInLine(ta, segStart, segStart + k) + 0.5f);
        }
    }
}

// Free a single built line's content (texture + offset table) so it can be
// rebuilt lazily if it scrolls back into view. Keeps the index intact.
static void TA_FreeLineBuilt(UITextArea* ta, int li) {
    if (!ta || li < 0 || li >= ta->linesLen) return;
    if (ta->lineTextures && ta->lineTextures[li]) {
        SDL_DestroyTexture(ta->lineTextures[li]);
        ta->lineTextures[li] = NULL;
    }
    if (ta->lineCharOffsets && ta->lineCharOffsets[li]) {
        free(ta->lineCharOffsets[li]);
        ta->lineCharOffsets[li] = NULL;
        ta->lineCharOffsetsLen[li] = 0;
    }
}

static void RenderWidget_TextArea(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UITextArea* ta = (UITextArea*)base;
        if (!el->width || !el->height) return;
        SDL_FRect bounds = { el->x, el->y, *el->width, *el->height };
        // Cache the laid-out origin so UITextArea_GetCaretScreenPos can report
        // the caret's window pixel for host overlays (autocomplete popup).
        ta->__lastX = el->x;
        ta->__lastY = el->y;

        UIColor bg2     = ta->bgColor;     bg2.a     *= op;
        UIColor border2 = ta->focused ? ta->borderColorFocused : ta->borderColor;
        border2.a *= op;
        DrawRoundedRectWithBorder(window->sdlRenderer, bounds,
                                  bg2, ta->radius,
                                  (int)ta->borderWidth, border2);

        // Optional wallpaper drawn cover-fit behind the text (host sets it via
        // UITextArea_SetBgImage; host also makes bgColor transparent so it shows).
        // Drawn by the TextArea itself — not a MUI overlay — so it tracks the editor
        // rect exactly and dodges mocida's nested free-layout clipping. The decoded
        // texture is cached in a PROCESS-WIDE slot keyed by path (NOT per-TextArea):
        // opening a file structurally rebuilds the editor and recreates the TextArea,
        // so a per-widget cache would re-decode the image from disk on every open — a
        // visible stutter. The global slot reloads only when the path actually changes.
        if (ta->__bgImagePath) {
            if (!s_taBgPath || strcmp(s_taBgPath, ta->__bgImagePath) != 0) {
                if (s_taBgTex) { SDL_DestroyTexture(s_taBgTex); s_taBgTex = NULL; }
                SDL_free(s_taBgPath); s_taBgPath = SDL_strdup(ta->__bgImagePath);
                SDL_Surface* __bgs = UIAsset_LoadSurface(ta->__bgImagePath);
                if (__bgs) {
                    s_taBgTex = SDL_CreateTextureFromSurface(window->sdlRenderer, __bgs);
                    if (s_taBgTex) SDL_SetTextureScaleMode(s_taBgTex, SDL_SCALEMODE_LINEAR);
                    SDL_DestroySurface(__bgs);
                }
            }
            SDL_Texture* __btex = s_taBgTex;
            float __tw = 0.0f, __th = 0.0f;
            if (__btex) SDL_GetTextureSize(__btex, &__tw, &__th);
            if (__btex && __tw > 0.0f && __th > 0.0f) {
                // cover-fit: pick the larger scale, center-crop the source.
                float __sc = bounds.w / __tw;
                float __sc2 = bounds.h / __th;
                if (__sc2 > __sc) __sc = __sc2;
                SDL_FRect __src = { (__tw - bounds.w / __sc) * 0.5f,
                                    (__th - bounds.h / __sc) * 0.5f,
                                    bounds.w / __sc, bounds.h / __sc };
                // CRITICAL: clear any active clip for the whole wallpaper draw. The
                // image + dim are confined by their `bounds` dst rect, and
                // DrawGlassBackdropBlur MUST run clip-free — an active clip is
                // inherited by its intermediate render-target captures (which live at
                // the texture origin, not `bounds`), so it captures only a sliver and
                // the result looks pixelated/blocky instead of blurred. (This is why
                // the HSV picker — no clip active — frosts smoothly but this did not.)
                bool __had = SDL_RenderClipEnabled(window->sdlRenderer);
                SDL_Rect __prev;
                if (__had) SDL_GetRenderClipRect(window->sdlRenderer, &__prev);
                SDL_SetRenderClipRect(window->sdlRenderer, NULL);

                SDL_SetTextureAlphaModFloat(__btex, op);
                SDL_RenderTexture(window->sdlRenderer, __btex, &__src, &bounds);
                if (ta->bgImageBlur > 0.0f)
                    DrawGlassBackdropBlur(window->sdlRenderer, bounds, ta->bgImageBlur, 0.0f, 0.0f);
                if (ta->bgImageDim > 0.0f) {
                    SDL_SetRenderDrawBlendMode(window->sdlRenderer, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderDrawColor(window->sdlRenderer, 30, 31, 34,
                                           (Uint8)(ta->bgImageDim * op * 255.0f));
                    SDL_RenderFillRect(window->sdlRenderer, &bounds);
                }
                if (__had) SDL_SetRenderClipRect(window->sdlRenderer, &__prev);
                else       SDL_SetRenderClipRect(window->sdlRenderer, NULL);
            }
        }

        TTF_Font* font = (ta->fontSize > 0.0f)
            ? GetFont(ta->fontFamily, ta->fontSize) : NULL;
        if (!font) return;
        TTF_SetFontStyle(font, (TTF_FontStyleFlags)ta->fontStyle);

        // Hi-res font used ONLY to rasterize the line / line-number /
        // placeholder textures at g_textSS×; every metric, caret, selection,
        // wrap and gutter calculation stays on `font` (logical) and the
        // textures are drawn into logical-sized dsts. Keeps the code editor
        // crisp under SSAA without disturbing caret/selection math.
        TTF_Font* rfont = (g_textSS > 1 && ta->fontSize > 0.0f)
            ? GetFont(ta->fontFamily, ta->fontSize * g_textSS) : font;
        if (rfont && rfont != font)
            TTF_SetFontStyle(rfont, (TTF_FontStyleFlags)ta->fontStyle);

        const int showPlaceholder = (ta->textLen == 0 && ta->placeholder);
        const float lineH = ta->fontSize * ta->lineSpacing;

        // Line-number gutter width (0 when off): the pixel width of the largest
        // line number in the current font, plus left/right breathing room. The
        // renderer caches it in __gutterW so click hit-testing lands correctly.
        float gutterW = 0.0f;
        int charAdvW = (int)(ta->fontSize * 0.6f);
        if (ta->showLineNumbers) {
            int hardLines = 1;
            for (int i = 0; i < ta->textLen; i++) if (ta->text[i] == '\n') hardLines++;
            int digits = 1; for (int v = hardLines; v >= 10; v /= 10) digits++;
            int dw = 0, dh = 0;
            TTF_GetStringSize(font, "0", 1, &dw, &dh);
            if (dw <= 0) dw = (int)(ta->fontSize * 0.6f);
            charAdvW = dw;
            gutterW = (float)(dw * digits) + 30.0f;
        }
        ta->__gutterW = gutterW;

        // Available pixel width inside the padding box. When wrap is
        // enabled and this value changes (the user resized the widget),
        // we have to rebuild the line cache.
        int wrapW = -1;
        if (ta->wrapMode != UI_WRAP_NONE) {
            wrapW = (int)(bounds.w - ta->paddingLeft - ta->paddingRight - gutterW);
            if (wrapW < 1) wrapW = -1;
        }

        const int needRebuild =
            ta->__cachedTextLen  != ta->textLen ||
            ta->__cachedWrapMode != (int)ta->wrapMode ||
            ta->__cachedWrapW    != wrapW ||
            ta->__cachedHlVersion != ta->__hlVersion ||
            ta->__cachedGapVersion != ta->__gapVersion;

        // ── Virtualized line cache ──────────────────────────────────────────
        // The line INDEX (lineStarts / lineLengths / lineIsSoft) is built for the
        // WHOLE document on a text/wrap/gap change — a single O(n) byte scan, no
        // glyph shaping and no GPU textures, so opening a multi-thousand-line file
        // is instant. The expensive per-line glyph TEXTURE + char-offset table are
        // built lazily below, only for the lines inside the viewport (+ overscan).
        // This is the standard editor virtualization: cost is O(visible lines), not
        // O(document lines), per frame.
        if (needRebuild) {
            // Free everything (textures + per-line offset arrays + index + spans).
            if (ta->lineTextures) {
                for (int i = 0; i < ta->linesLen; i++) {
                    if (ta->lineTextures[i]) SDL_DestroyTexture(ta->lineTextures[i]);
                }
            }
            if (ta->lineCharOffsets) {
                for (int i = 0; i < ta->linesLen; i++) {
                    free(ta->lineCharOffsets[i]);
                }
            }
            free(ta->lineTextures);       ta->lineTextures = NULL;
            free(ta->lineStarts);         ta->lineStarts = NULL;
            free(ta->lineLengths);        ta->lineLengths = NULL;
            free(ta->lineCharOffsets);    ta->lineCharOffsets = NULL;
            free(ta->lineCharOffsetsLen); ta->lineCharOffsetsLen = NULL;
            free(ta->lineIsSoft);         ta->lineIsSoft = NULL;
            free(ta->__hlSpans);          ta->__hlSpans = NULL;
            ta->__hlSpanCount = 0;
            ta->linesLen = 0;
            ta->__builtLo = ta->__builtHi = 0;

            // Initial capacity: hard line count, with extra room when wrap is on
            // (each logical line may produce several visual segments).
            int cap = 1;
            for (int i = 0; i < ta->textLen; i++) if (ta->text[i] == '\n') cap++;
            if (wrapW > 0) { cap = cap * 2 + 4; }
            if (cap < 1) cap = 1;

            ta->linesCap            = cap;
            ta->lineTextures        = (SDL_Texture**)calloc(cap, sizeof(SDL_Texture*));
            ta->lineStarts          = (int*)calloc(cap, sizeof(int));
            ta->lineLengths         = (int*)calloc(cap, sizeof(int));
            ta->lineCharOffsets     = (int**)calloc(cap, sizeof(int*));
            ta->lineCharOffsetsLen  = (int*)calloc(cap, sizeof(int));
            ta->lineIsSoft          = (int*)calloc(cap, sizeof(int));

            // Syntax-highlight spans for the whole text — computed ONCE here and
            // cached on the area so lazily-built visible lines can be coloured
            // without re-running the highlighter every frame.
            UISpanSink hl = { NULL, 0, 0 };
            if (ta->highlighter) {
                ta->highlighter(ta->highlighterUd, ta->text, ta->textLen, &hl, UISpanSink_Emit);
            }
            ta->__hlSpans     = hl.items;   // take ownership (freed on next rebuild)
            ta->__hlSpanCount = hl.count;

            // Build ONLY the index (offsets + lengths + soft flags). No textures,
            // no per-char offset tables — those come lazily, per visible line.
            int logicalStart = 0;
            for (int i = 0; i <= ta->textLen; i++) {
                if (i < ta->textLen && ta->text[i] != '\n') continue;
                const int lineEnd = i;

                int segStart    = logicalStart;
                int firstInLine = 1;

                do {
                    int segEnd;
                    if (wrapW <= 0 || lineEnd - segStart == 0) {
                        segEnd = lineEnd;
                    } else {
                        int w = 0, h = 0;
                        TTF_GetStringSize(font, ta->text + segStart,
                                          (size_t)(lineEnd - segStart), &w, &h);
                        if (w <= wrapW) {
                            segEnd = lineEnd;
                        } else {
                            int lo = 1, hi = lineEnd - segStart, fit = 1;
                            while (lo <= hi) {
                                int mid = (lo + hi) / 2;
                                int ww = 0, hh = 0;
                                TTF_GetStringSize(font, ta->text + segStart,
                                                  (size_t)mid, &ww, &hh);
                                if (ww <= wrapW) { fit = mid; lo = mid + 1; }
                                else              { hi = mid - 1; }
                            }
                            int cut = fit;
                            if (ta->wrapMode == UI_WRAP_WORD) {
                                int spAfter = -1;
                                for (int k = cut; k > 0; k--) {
                                    char ch = ta->text[segStart + k - 1];
                                    if (ch == ' ' || ch == '\t') { spAfter = k; break; }
                                }
                                if (spAfter > 0) cut = spAfter;
                            }
                            if (cut <= 0) cut = 1;
                            segEnd = segStart + cut;
                        }
                    }

                    if (ta->linesLen >= ta->linesCap) {
                        int newCap = ta->linesCap * 2;
                        if (newCap < ta->linesLen + 1) newCap = ta->linesLen + 8;
                        ta->lineTextures        = (SDL_Texture**)realloc(ta->lineTextures,        newCap * sizeof(SDL_Texture*));
                        ta->lineStarts          = (int*)         realloc(ta->lineStarts,          newCap * sizeof(int));
                        ta->lineLengths         = (int*)         realloc(ta->lineLengths,         newCap * sizeof(int));
                        ta->lineCharOffsets     = (int**)        realloc(ta->lineCharOffsets,     newCap * sizeof(int*));
                        ta->lineCharOffsetsLen  = (int*)         realloc(ta->lineCharOffsetsLen,  newCap * sizeof(int));
                        ta->lineIsSoft          = (int*)         realloc(ta->lineIsSoft,          newCap * sizeof(int));
                        for (int z = ta->linesCap; z < newCap; z++) {
                            ta->lineTextures[z]       = NULL;
                            ta->lineStarts[z]         = 0;
                            ta->lineLengths[z]        = 0;
                            ta->lineCharOffsets[z]    = NULL;
                            ta->lineCharOffsetsLen[z] = 0;
                            ta->lineIsSoft[z]         = 0;
                        }
                        ta->linesCap = newCap;
                    }

                    const int li = ta->linesLen;
                    ta->lineStarts[li]  = segStart;
                    ta->lineLengths[li] = segEnd - segStart;
                    ta->lineIsSoft[li]  = firstInLine ? 0 : 1;
                    ta->lineTextures[li]       = NULL;   // lazy
                    ta->lineCharOffsets[li]    = NULL;   // lazy
                    ta->lineCharOffsetsLen[li] = 0;

                    ta->linesLen++;
                    firstInLine = 0;
                    segStart = segEnd;
                } while (segStart < lineEnd);

                logicalStart = lineEnd + 1; // skip the '\n'
            }

            ta->__cachedTextLen    = ta->textLen;
            ta->__cachedWrapMode   = (int)ta->wrapMode;
            ta->__cachedWrapW      = wrapW;
            ta->__cachedHlVersion  = ta->__hlVersion;
            ta->__cachedGapVersion = ta->__gapVersion;
        }

        // Keep the caret in view — but only when the caret actually moved
        // (typing, navigation, a click), not on every frame. Re-centering
        // every render would snap scrollY back to the caret's line each
        // frame, undoing a wheel scroll; for an *unfocused* area the caret
        // sits at line 0, so the content could never be wheel-scrolled at
        // all. Tracking the last followed caretPos lets a plain wheel scroll
        // stand, while a caret move still pulls its line into view.
        {
            const float viewH = bounds.h - (ta->paddingTop + ta->paddingBottom);
            if (ta->caretPos != ta->__lastCaretPos) {
                int pos = ta->caretPos;
                if (pos < 0) pos = 0;
                if (pos > ta->textLen) pos = ta->textLen;
                int lo = 0, hi = ta->linesLen - 1;
                while (lo < hi) {
                    int mid = (lo + hi + 1) / 2;
                    if (ta->lineStarts[mid] <= pos) lo = mid; else hi = mid - 1;
                }
                const int caretLine = lo;
                const float caretY = caretLine * lineH;
                if (caretY < ta->scrollY) ta->scrollY = caretY;
                if (caretY + lineH > ta->scrollY + viewH) {
                    ta->scrollY = caretY + lineH - viewH;
                }
                ta->__lastCaretPos = ta->caretPos;
            }
            // Always clamp to the valid range so neither a wheel scroll nor a
            // caret move can push the content off either end (allow 0.5x viewH overscroll past end).
            const float contentH = ta->linesLen * lineH + viewH * 0.5f;
            float maxScroll = contentH - viewH;
            if (maxScroll < 0.0f) maxScroll = 0.0f;
            if (ta->scrollY > maxScroll) ta->scrollY = maxScroll;
            if (ta->scrollY < 0.0f) ta->scrollY = 0.0f;
        }

        // ── Virtualization: build only the visible window of lines ──────────
        // Compute the [visLo, visHi) line range inside the viewport and build
        // their glyph textures + char-offset tables on demand (cheap no-op if
        // already cached). Lines that drifted well outside the window are freed
        // so memory stays bounded on a huge file. Overscan a few lines so a wheel
        // nudge doesn't flash. Cost per frame is O(visible lines), not O(file).
        if (ta->linesLen > 0 && lineH > 0.0f) {
            const float viewH2 = bounds.h - (ta->paddingTop + ta->paddingBottom);
            const int OVERSCAN = 8;
            int visLo = (int)(ta->scrollY / lineH) - OVERSCAN;
            int visHi = (int)((ta->scrollY + viewH2) / lineH) + OVERSCAN + 1;
            if (visLo < 0) visLo = 0;
            if (visHi > ta->linesLen) visHi = ta->linesLen;
            // Free lines that fell outside the (slightly padded) keep window.
            const int KEEP = OVERSCAN * 4;
            for (int li = ta->__builtLo; li < ta->__builtHi; li++) {
                if (li < visLo - KEEP || li >= visHi + KEEP) TA_FreeLineBuilt(ta, li);
            }
            for (int li = visLo; li < visHi; li++) {
                TA_EnsureLineBuilt(window, ta, font, rfont, li);
            }
            ta->__builtLo = visLo;
            ta->__builtHi = visHi;
        }

        // Preserve the caller's clip (e.g. a parent Scroll viewport) across the
        // gutter/text clips below: intersect with it (so a TextArea scrolled out
        // of a Scroll stays inside the viewport) and restore it — not NULL — at the
        // end (so widgets following the TextArea keep the outer clip).
        const bool __taHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
        SDL_Rect __taPrevClip = {0,0,0,0};
        if (__taHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__taPrevClip);
        #define TA_CLIP_TO(R) do { SDL_Rect __r=(R); \
            if (__taHadClip) { SDL_Rect __i; \
                if (SDL_GetRectIntersection(&__r, &__taPrevClip, &__i)) __r=__i; \
                else __r=(SDL_Rect){__taPrevClip.x,__taPrevClip.y,0,0}; } \
            SDL_SetRenderClipRect(window->sdlRenderer, &__r); } while (0)

        // Line-number gutter — drawn before the text clip so the numbers sit in
        // the left margin. They scroll with the text and only mark hard line
        // starts; soft-wrapped continuation rows get no number, like a code
        // editor. Only visible rows are rendered.
        int activeCaretLine = -1;
        if (ta->linesLen > 0) {
            int pos = ta->caretPos;
            if (pos < 0) pos = 0;
            if (pos > ta->textLen) pos = ta->textLen;
            int lo = 0, hi = ta->linesLen - 1;
            while (lo < hi) {
                int mid = (lo + hi + 1) / 2;
                if (ta->lineStarts[mid] <= pos) lo = mid; else hi = mid - 1;
            }
            activeCaretLine = lo;
        }

        if (ta->showLineNumbers && gutterW > 0.0f && ta->linesLen > 0) {
            const float contentH = bounds.h - ta->paddingTop - ta->paddingBottom;
            SDL_Rect gclip = {
                (int)(bounds.x + ta->borderWidth),
                (int)(bounds.y + ta->paddingTop),
                (int)(ta->paddingLeft + gutterW),
                (int)contentH
            };
            FlushRenderBatch(window->sdlRenderer);
            TA_CLIP_TO(gclip);

            const SDL_Color gsc = {
                (Uint8)ta->textColor.r, (Uint8)ta->textColor.g, (Uint8)ta->textColor.b,
                (Uint8)SDL_clamp((int)(ta->textColor.a * 0.48f * 255.0f), 0, 255)
            };
            const float top = bounds.y + ta->paddingTop;
            int lineNo = 0;
            for (int li = 0; li < ta->linesLen; li++) {
                const int hardStart = (li == 0) || !ta->lineIsSoft[li];
                if (hardStart) lineNo++;
                else continue;                       // wrapped row: no number
                const float ytop = top + li * lineH - ta->scrollY;
                if (ytop + lineH < top) continue;    // above the viewport
                if (ytop > top + contentH) break;    // below the viewport
                if (li == activeCaretLine) {
                    SDL_FRect activeGutter = {
                        bounds.x + ta->borderWidth, ytop,
                        ta->paddingLeft + gutterW, lineH
                    };
                    DrawRoundedRectFill(window->sdlRenderer, activeGutter,
                                        (UIColor){255, 255, 255, 0.04f * op}, 0.0f);
                }
                float nw = 0, nh = 0;
                SDL_Texture* nt = GetLineNumTexture(window->sdlRenderer, rfont,
                                                    gsc, lineNo, &nw, &nh);
                if (!nt) continue;
                nw /= g_textSS; nh /= g_textSS;   // texture is g_textSS× — logical
                SDL_FRect nd = {                     // right-aligned, 20px before text (leaving room for fold chevron)
                    bounds.x + ta->paddingLeft + gutterW - 20.0f - nw, ytop, nw, nh
                };
                SDL_SetTextureAlphaMod(nt, (Uint8)(op * 255.0f + 0.5f));
                SDL_RenderTexture(window->sdlRenderer, nt, NULL, &nd);
                SDL_SetTextureAlphaMod(nt, 255);   // reset (cached texture is shared)

                // Draw Godot-style code fold chevron `▾` when line opens a block (`{` or `:`)
                const int lStart = ta->lineStarts[li];
                const int lLen   = ta->lineLengths[li];
                int isFoldable = 0;
                for (int k = lStart + lLen - 1; k >= lStart; k--) {
                    char ch = ta->text[k];
                    if (ch == ' ' || ch == '\t' || ch == '\r') continue;
                    if (ch == '{' || ch == ':') isFoldable = 1;
                    break;
                }
                if (isFoldable) {
                    const float cx = bounds.x + ta->paddingLeft + gutterW - 11.0f;
                    const float cy = ytop + lineH * 0.52f;
                    UIColor chevC = (UIColor){ 180, 190, 205, 0.45f * op };
                    SDL_FRect r1 = { cx - 3.0f, cy - 1.5f, 6.0f, 1.4f };
                    SDL_FRect r2 = { cx - 1.8f, cy,        3.6f, 1.4f };
                    SDL_FRect r3 = { cx - 0.7f, cy + 1.4f, 1.4f, 1.4f };
                    DrawRoundedRectFill(window->sdlRenderer, r1, chevC, 0.0f);
                    DrawRoundedRectFill(window->sdlRenderer, r2, chevC, 0.0f);
                    DrawRoundedRectFill(window->sdlRenderer, r3, chevC, 0.0f);
                }
            }
            FlushRenderBatch(window->sdlRenderer);
            SDL_SetRenderClipRect(window->sdlRenderer, NULL);
        }

        // Clip the inside of the field so glyphs / caret never bleed
        // over the padding/border. The text area starts after the gutter.
        SDL_Rect clipR = {
            (int)(bounds.x + ta->paddingLeft + gutterW),
            (int)(bounds.y + ta->paddingTop),
            (int)(bounds.w - (ta->paddingLeft + ta->paddingRight + gutterW)),
            (int)(bounds.h - (ta->paddingTop + ta->paddingBottom))
        };
        FlushRenderBatch(window->sdlRenderer);
        TA_CLIP_TO(clipR);

        // Godot 4.6-style active caret line highlight, column guide, and `>|` indent guides
        if (ta->showLineNumbers && !showPlaceholder && ta->linesLen > 0) {
            const float top = bounds.y + ta->paddingTop;
            const float contentH = bounds.h - ta->paddingTop - ta->paddingBottom;
            const float codeBaseX = bounds.x + ta->paddingLeft + gutterW;
            if (activeCaretLine >= 0) {
                const float ay = top + activeCaretLine * lineH - ta->scrollY;
                if (ay + lineH >= top && ay <= top + contentH) {
                    SDL_FRect hlLine = {
                        codeBaseX, ay,
                        bounds.w - (ta->paddingLeft + ta->paddingRight + gutterW),
                        lineH
                    };
                    DrawRoundedRectFill(window->sdlRenderer, hlLine,
                                        (UIColor){255, 255, 255, 0.04f * op}, 0.0f);
                }
            }
            // Column 80 / 100 vertical guide line
            const float colGuideX = codeBaseX + (float)(charAdvW * 88);
            if (colGuideX < bounds.x + bounds.w - 84.0f) {
                SDL_FRect cg = { colGuideX, top, 1.0f, contentH };
                DrawRoundedRectFill(window->sdlRenderer, cg,
                                    (UIColor){255, 255, 255, 0.035f * op}, 0.0f);
            }
            // Indentation guides (`>|` markers + vertical guide bars per 4-space indent stop)
            const float stepW = (float)(charAdvW * 4);
            if (stepW >= 12.0f) {
                UIColor guideC = (UIColor){ 180, 192, 210, 0.11f * op };
                for (int li = 0; li < ta->linesLen; li++) {
                    const float ytop = top + li * lineH - ta->scrollY;
                    if (ytop + lineH < top) continue;
                    if (ytop > top + contentH) break;
                    const int lStart = ta->lineStarts[li];
                    const int lLen   = ta->lineLengths[li];
                    int leadSpaces = 0;
                    for (int k = 0; k < lLen; k++) {
                        char ch = ta->text[lStart + k];
                        if (ch == ' ') leadSpaces++;
                        else if (ch == '\t') leadSpaces += 4;
                        else break;
                    }
                    const int stops = leadSpaces / 4;
                    for (int st = 0; st < stops && st < 16; st++) {
                        const float gx = codeBaseX + st * stepW;
                        const float midY = ytop + lineH * 0.5f;
                        // Godot-style `>|` tab arrow inside the indent stop
                        SDL_FRect c1  = { gx + 2.0f, midY - 2.6f, 2.0f, 1.3f };
                        SDL_FRect c2  = { gx + 3.6f, midY - 1.3f, 2.0f, 1.3f };
                        SDL_FRect tip = { gx + 5.0f, midY - 0.6f, 1.6f, 1.2f };
                        SDL_FRect c3  = { gx + 3.6f, midY + 0.0f, 2.0f, 1.3f };
                        SDL_FRect c4  = { gx + 2.0f, midY + 1.3f, 2.0f, 1.3f };
                        SDL_FRect bar = { gx + 8.0f, midY - 3.6f, 1.2f, 7.2f };
                        DrawRoundedRectFill(window->sdlRenderer, c1,  guideC, 0.0f);
                        DrawRoundedRectFill(window->sdlRenderer, c2,  guideC, 0.0f);
                        DrawRoundedRectFill(window->sdlRenderer, tip, guideC, 0.0f);
                        DrawRoundedRectFill(window->sdlRenderer, c3,  guideC, 0.0f);
                        DrawRoundedRectFill(window->sdlRenderer, c4,  guideC, 0.0f);
                        DrawRoundedRectFill(window->sdlRenderer, bar, guideC, 0.0f);
                    }
                }
            }
        }

        // Selection highlight - emit one rect per affected line.
        if (!showPlaceholder && ta->selAnchor >= 0 &&
            ta->selAnchor != ta->caretPos && ta->linesLen > 0) {
            int s, e;
            // (inline SelectionRange)
            s = ta->selAnchor; e = ta->caretPos;
            if (s > e) { int t = s; s = e; e = t; }
            if (s < 0) s = 0;
            if (e > ta->textLen) e = ta->textLen;

            int sLine = 0, eLine = 0;
            { int lo = 0, hi = ta->linesLen - 1;
              while (lo < hi) {
                int mid = (lo + hi + 1) / 2;
                if (ta->lineStarts[mid] <= s) lo = mid; else hi = mid - 1;
              } sLine = lo; }
            { int lo = 0, hi = ta->linesLen - 1;
              while (lo < hi) {
                int mid = (lo + hi + 1) / 2;
                if (ta->lineStarts[mid] <= e) lo = mid; else hi = mid - 1;
              } eLine = lo; }

            UIColor selC = ta->selectionColor; selC.a *= op;
            for (int li = sLine; li <= eLine; li++) {
                if (!ta->lineCharOffsets[li]) continue;
                int colStart = (li == sLine) ? s - ta->lineStarts[li] : 0;
                int colEnd   = (li == eLine) ? e - ta->lineStarts[li]
                                             : ta->lineLengths[li];
                if (colStart < 0) colStart = 0;
                if (colEnd > ta->lineLengths[li]) colEnd = ta->lineLengths[li];
                const float x1 = (float)ta->lineCharOffsets[li][colStart];
                const float x2 = (float)ta->lineCharOffsets[li][colEnd];
                // If selection wraps across a hard newline at end of
                // line, add a small visual tail so the highlight reads.
                // Soft-wrapped breaks (visual wrap, same logical line)
                // skip the tail since there's no real '\n' to mark.
                const int isHardBreak = (li < eLine) &&
                    (li + 1 >= ta->linesLen || !ta->lineIsSoft[li + 1]);
                const float tail = isHardBreak ? ta->fontSize * 0.4f : 0.0f;
                SDL_FRect r = {
                    bounds.x + ta->paddingLeft + gutterW + x1,
                    bounds.y + ta->paddingTop + li * lineH - ta->scrollY,
                    (x2 - x1) + tail,
                    lineH
                };
                DrawRoundedRectFill(window->sdlRenderer, r, selC, 2.0f);
            }
        }

        // Glyphs.
        if (showPlaceholder) {
            const UIColor c = ta->placeholderColor;
            SDL_Color sc = { (Uint8)c.r, (Uint8)c.g, (Uint8)c.b,
                             (Uint8)SDL_clamp((int)(c.a * 255.0f), 0, 255) };
            const int phLen = (int)strlen(ta->placeholder);
            SDL_Surface* surf = TTF_RenderText_Blended(rfont, ta->placeholder,
                                                      (size_t)phLen, sc);
            if (surf) {
                SDL_Texture* tex = MakeTextTexture(window->sdlRenderer, surf);
                if (tex) {
                    float tw, th;
                    SDL_GetTextureSize(tex, &tw, &th);
                    tw /= g_textSS; th /= g_textSS;   // texture is g_textSS× — logical
                    SDL_FRect dst = {
                        bounds.x + ta->paddingLeft + gutterW,
                        bounds.y + ta->paddingTop,
                        tw, th
                    };
                    /* Same pulse logic as the textfield: when the area
                     * is empty + unfocused + SetPlaceholderAnimated(1),
                     * breathe the alpha on a slow sine. */
                    float alpha = op;
                    if (ta->placeholderAnimated && !ta->focused) {
                        const double tt = (double)SDL_GetTicks() * 0.001;
                        const double s = (SDL_sin(tt * 2.5132741) + 1.0) * 0.5;
                        alpha = op * (float)(0.55 + 0.45 * s);
                    }
                    SDL_SetTextureAlphaMod(tex, (Uint8)(alpha * 255.0f + 0.5f));
                    SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
                    SDL_DestroyTexture(tex);
                }
            }
        } else {
            for (int li = 0; li < ta->linesLen; li++) {
                if (!ta->lineTextures[li]) continue;
                float tw, th;
                SDL_GetTextureSize(ta->lineTextures[li], &tw, &th);
                const float lw = tw / g_textSS, lh = th / g_textSS;  // logical size
                const float baseX = bounds.x + ta->paddingLeft + gutterW;
                const float baseY = bounds.y + ta->paddingTop + li * lineH - ta->scrollY;
                SDL_SetTextureAlphaMod(ta->lineTextures[li], (Uint8)(op * 255.0f + 0.5f));

                // Inline gaps on this line: the texture is the RAW (un-gapped)
                // glyphs, so draw it in pieces — at each gap byte, insert empty
                // space and shift the rest right (reserving room for a swatch).
                const int segStart = ta->lineStarts[li];
                const int segLen   = ta->lineLengths[li];
                int   gi[32]; float gw[32]; int gn = 0;
                for (int i = 0; i < ta->__gapCount && gn < 32; i++) {
                    const int b = ta->__gapAt[i];
                    if (b < segStart || b > segStart + segLen) continue;
                    int j = gn++;
                    while (j > 0 && gi[j-1] > b) { gi[j] = gi[j-1]; gw[j] = gw[j-1]; j--; }
                    gi[j] = b; gw[j] = ta->__gapW[i];
                }

                if (gn == 0) {
                    SDL_FRect dst = { baseX, baseY, lw, lh };
                    SDL_RenderTexture(window->sdlRenderer, ta->lineTextures[li], NULL, &dst);
                } else {
                    float prevRaw = 0.0f, cum = 0.0f;
                    for (int s = 0; s <= gn; s++) {
                        float splitRaw;
                        if (s < gn) {
                            int wpx = 0, hpx = 0;
                            TTF_GetStringSize(font, ta->text + segStart, (size_t)(gi[s] - segStart), &wpx, &hpx);
                            splitRaw = (float)wpx;
                        } else {
                            splitRaw = lw;
                        }
                        const float segW = splitRaw - prevRaw;
                        if (segW > 0.0f) {
                            SDL_FRect src = { prevRaw * g_textSS, 0.0f, segW * g_textSS, th };
                            SDL_FRect dst = { baseX + prevRaw + cum, baseY, segW, lh };
                            SDL_RenderTexture(window->sdlRenderer, ta->lineTextures[li], &src, &dst);
                        }
                        if (s < gn) { cum += gw[s]; prevRaw = splitRaw; }
                    }
                }
                SDL_SetTextureAlphaMod(ta->lineTextures[li], 255);
            }
        }

        // Inline color swatches — draw each box in its reserved gap and record its
        // on-screen rect for click hit-testing. Uses the SAME folded offsets as the
        // text (so the box tracks scroll/zoom exactly, no host overlay / race).
        ta->__swatchRectCount = 0;
        if (ta->__swatchCount > 0 && ta->lineCharOffsets && ta->linesLen > 0) {
            const float sbaseX  = bounds.x + ta->paddingLeft + gutterW;
            const float smargin = ta->fontSize * 0.15f;
            for (int i = 0; i < ta->__swatchCount; i++) {
                const int B = ta->__gapAt[i];
                int line = 0;
                { int lo = 0, hi = ta->linesLen - 1;
                  while (lo < hi) { int mid = (lo + hi + 1) / 2;
                      if (ta->lineStarts[mid] <= B) lo = mid; else hi = mid - 1; }
                  line = lo; }
                if (line < 0 || line >= ta->linesLen || !ta->lineCharOffsets[line]) continue;
                const int col = B - ta->lineStarts[line];
                if (col < 0 || col >= ta->lineCharOffsetsLen[line]) continue;
                const float gappedX = (float)ta->lineCharOffsets[line][col];
                const float gapW    = ta->__gapW[i];
                float sbox = gapW - 2.0f * smargin;
                if (sbox < 4.0f) sbox = gapW * 0.6f;
                const float lineTop = bounds.y + ta->paddingTop + line * lineH - ta->scrollY;
                if (lineTop + lineH < bounds.y || lineTop > bounds.y + bounds.h) continue;
                const float bx = sbaseX + gappedX - gapW + smargin;
                const float by = lineTop + (lineH - sbox) * 0.5f;
                SDL_FRect r = { bx, by, sbox, sbox };
                UIColor backing = (UIColor){ 255, 255, 255, op };
                UIColor fill    = ta->__swatchColor[i]; fill.a *= op;
                UIColor border  = (UIColor){ 0, 0, 0, 0.45f * op };
                DrawRoundedRectWithBorder(window->sdlRenderer, r, backing, 3.0f, 0, backing);
                DrawRoundedRectWithBorder(window->sdlRenderer, r, fill,    3.0f, 1, border);
                // Record the rect for click hit-testing.
                if (ta->__swatchRectCount >= ta->__swatchRectCap) {
                    int ncap = ta->__swatchRectCap ? ta->__swatchRectCap * 2 : 16;
                    float* nx = (float*)realloc(ta->__swatchRX, (size_t)ncap*sizeof(float));
                    float* ny = (float*)realloc(ta->__swatchRY, (size_t)ncap*sizeof(float));
                    float* nw = (float*)realloc(ta->__swatchRW, (size_t)ncap*sizeof(float));
                    float* nh = (float*)realloc(ta->__swatchRH, (size_t)ncap*sizeof(float));
                    int*   nb = (int*)  realloc(ta->__swatchByte,(size_t)ncap*sizeof(int));
                    if (nx) ta->__swatchRX = nx; if (ny) ta->__swatchRY = ny;
                    if (nw) ta->__swatchRW = nw; if (nh) ta->__swatchRH = nh;
                    if (nb) ta->__swatchByte = nb;
                    if (!nx||!ny||!nw||!nh||!nb) break;
                    ta->__swatchRectCap = ncap;
                }
                int k = ta->__swatchRectCount++;
                ta->__swatchRX[k] = bx; ta->__swatchRY[k] = by;
                ta->__swatchRW[k] = sbox; ta->__swatchRH[k] = sbox;
                ta->__swatchByte[k] = B;
            }
        }

        // Caret. Half-period configurable via UITextArea_SetCaretBlinkRate;
        // 0 keeps it solid.
        if (ta->focused && ta->linesLen > 0) {
            const int blinkMs = ta->caretBlinkMs;
            int visible;
            if (blinkMs <= 0) {
                visible = 1;
            } else {
                const Uint64 t = SDL_GetTicks();
                visible = (int)(((t / (Uint64)blinkMs) & 1ULL) == 0);
            }
            if (visible) {
                int caretLine = 0;
                int pos = ta->caretPos;
                if (pos < 0) pos = 0;
                if (pos > ta->textLen) pos = ta->textLen;
                int lo = 0, hi = ta->linesLen - 1;
                while (lo < hi) {
                    int mid = (lo + hi + 1) / 2;
                    if (ta->lineStarts[mid] <= pos) lo = mid; else hi = mid - 1;
                }
                caretLine = lo;
                const int col = pos - ta->lineStarts[caretLine];
                float cx = 0.0f;
                if (ta->lineCharOffsets[caretLine] &&
                    col < ta->lineCharOffsetsLen[caretLine]) {
                    cx = (float)ta->lineCharOffsets[caretLine][col];
                }
                const float caretH = ta->fontSize * 1.1f;
                UIColor cc = ta->caretColor; cc.a *= op;
                SDL_FRect caretRect = {
                    bounds.x + ta->paddingLeft + gutterW + cx,
                    bounds.y + ta->paddingTop + caretLine * lineH - ta->scrollY
                        + (lineH - caretH) * 0.5f,
                    1.5f, caretH
                };
                DrawRoundedRectFill(window->sdlRenderer, caretRect, cc, 0.0f);
            }
        }

        // Expand clip to the full TextArea bounds so the Minimap, Vertical Scrollbar,
        // and Horizontal Scrollbar span the entire height/bottom of the editor pane.
        {
            SDL_Rect fullClip = {
                (int)(bounds.x + ta->borderWidth),
                (int)(bounds.y + ta->borderWidth),
                (int)(bounds.w - 2.0f * ta->borderWidth),
                (int)(bounds.h - 2.0f * ta->borderWidth)
            };
            FlushRenderBatch(window->sdlRenderer);
            TA_CLIP_TO(fullClip);
        }

        // Godot 4.6-style syntax-colored Minimap + Vertical Scrollbar + Horizontal Scrollbar
        if (ta->showLineNumbers && !showPlaceholder && ta->linesLen > 0 && bounds.w > 340.0f) {
            const float sbW = 10.0f;
            const float sbX = bounds.x + bounds.w - ta->borderWidth - sbW;
            const float mmW = 74.0f;
            const float mmX = sbX - mmW;
            const float mmTop = bounds.y + ta->borderWidth;
            const float mmH = bounds.h - 2.0f * ta->borderWidth;

            SDL_FRect mmBg = { mmX, mmTop, mmW, mmH };
            DrawRoundedRectFill(window->sdlRenderer, mmBg,
                                (UIColor){ 23, 27, 33, 0.90f * op }, 0.0f);
            SDL_FRect mmSep = { mmX, mmTop, 1.0f, mmH };
            DrawRoundedRectFill(window->sdlRenderer, mmSep,
                                (UIColor){ 255, 255, 255, 0.06f * op }, 0.0f);

            const float rowStep = 2.6f;
            const float rowBarH = 1.6f;
            const int maxMmLines = (int)(mmH / rowStep) + 1;
            const int totalLines = ta->linesLen;
            int startLine = 0;
            if (totalLines > maxMmLines && lineH > 0.0f) {
                const float maxScrollY = (totalLines * lineH) - mmH;
                if (maxScrollY > 0.0f) {
                    float frac = ta->scrollY / maxScrollY;
                    if (frac < 0.0f) frac = 0.0f;
                    if (frac > 1.0f) frac = 1.0f;
                    startLine = (int)(frac * (float)(totalLines - maxMmLines));
                }
            }

            // Viewport slider highlight box on the minimap
            if (lineH > 0.0f) {
                int visFirst = (int)(ta->scrollY / lineH) - startLine;
                int visCount = (int)(mmH / lineH) + 1;
                if (visFirst < 0) visFirst = 0;
                float vpY = mmTop + visFirst * rowStep;
                float vpH = visCount * rowStep;
                if (vpH < 18.0f) vpH = 18.0f;
                if (vpY + vpH > mmTop + mmH) vpH = (mmTop + mmH) - vpY;
                if (vpH > 0.0f) {
                    SDL_FRect vpRect = { mmX + 1.0f, vpY, mmW - 2.0f, vpH };
                    DrawRoundedRectWithBorder(
                        window->sdlRenderer, vpRect,
                        (UIColor){ 255, 255, 255, 0.09f * op }, 2.0f, 1,
                        (UIColor){ 255, 255, 255, 0.16f * op }
                    );
                }
            }

            // Render syntax-colored token bars per line
            int spanCursor = 0;
            UIColor defBarC = (UIColor){ 180, 192, 210, 0.62f * op };
            for (int i = 0; i < maxMmLines && (startLine + i) < totalLines; i++) {
                const int li = startLine + i;
                const int lStart = ta->lineStarts[li];
                const int lLen   = ta->lineLengths[li];
                if (lLen <= 0) continue;
                const float ry = mmTop + i * rowStep + 2.0f;
                if (ry + rowBarH > mmTop + mmH) break;

                // Advance spanCursor near lStart
                while (spanCursor < ta->__hlSpanCount &&
                       ta->__hlSpans[spanCursor].end <= lStart) {
                    spanCursor++;
                }

                // Scan runs of non-whitespace characters along the line
                int col = 0;
                while (col < lLen && col < 96) {
                    while (col < lLen && (ta->text[lStart + col] == ' ' || ta->text[lStart + col] == '\t')) {
                        col++;
                    }
                    if (col >= lLen || col >= 96) break;
                    int runStart = col;
                    while (col < lLen && col < 96 &&
                           ta->text[lStart + col] != ' ' && ta->text[lStart + col] != '\t') {
                        col++;
                    }
                    int runEnd = col;
                    int bytePos = lStart + runStart;
                    UIColor barC = defBarC;
                    for (int si = spanCursor; si < ta->__hlSpanCount; si++) {
                        if (ta->__hlSpans[si].start >= lStart + lLen) break;
                        if (bytePos >= ta->__hlSpans[si].start && bytePos < ta->__hlSpans[si].end) {
                            barC = ta->__hlSpans[si].color;
                            barC.a = 0.78f * op;
                            break;
                        }
                    }
                    float bx = mmX + 5.0f + (float)runStart * 0.68f;
                    float bw = (float)(runEnd - runStart) * 0.68f;
                    if (bw < 1.5f) bw = 1.5f;
                    if (bx + bw > mmX + mmW - 3.0f) bw = (mmX + mmW - 3.0f) - bx;
                    if (bw > 0.5f) {
                        SDL_FRect br = { bx, ry, bw, rowBarH };
                        DrawRoundedRectFill(window->sdlRenderer, br, barC, 0.0f);
                    }
                }
            }

            // Vertical Scrollbar on the right edge (next to the minimap)
            float mx = 0.0f, my = 0.0f;
            SDL_GetMouseState(&mx, &my);
            {
                SDL_FRect sbTrack = { sbX, mmTop, sbW, mmH };
                DrawRoundedRectFill(window->sdlRenderer, sbTrack,
                                    (UIColor){ 19, 23, 28, 0.95f * op }, 0.0f);
                SDL_FRect sbSep = { sbX, mmTop, 1.0f, mmH };
                DrawRoundedRectFill(window->sdlRenderer, sbSep,
                                    (UIColor){ 255, 255, 255, 0.05f * op }, 0.0f);

                const float viewH = bounds.h - (ta->paddingTop + ta->paddingBottom);
                const float contentH = (float)totalLines * lineH + viewH * 0.5f;
                float ratio = (contentH > 0.0f)
                    ? SDL_clamp(viewH / contentH, 0.10f, 0.55f)
                    : 0.45f;
                float thumbH = SDL_clamp(mmH * ratio, 32.0f, mmH * 0.55f);
                float maxScroll = (contentH > viewH) ? (contentH - viewH) : 0.0f;
                float frac = (maxScroll > 0.0f) ? SDL_clamp(ta->scrollY / maxScroll, 0.0f, 1.0f) : 0.0f;
                float thumbY = mmTop + 4.0f + frac * (mmH - 8.0f - thumbH);
                int sbHot = (ta->mouseSelecting == 3) ||
                            (mx >= sbX && mx <= sbX + sbW && my >= mmTop && my <= mmTop + mmH);
                UIColor thumbCol = sbHot
                    ? (UIColor){ 176, 188, 206, 0.85f * op }
                    : (UIColor){ 136, 146, 162, 0.62f * op };
                SDL_FRect sbThumb = { sbX + 2.0f, thumbY, sbW - 4.0f, thumbH };
                DrawRoundedRectFill(window->sdlRenderer, sbThumb, thumbCol, 3.0f);
            }

            // Horizontal Scrollbar pill at the bottom of the code area (Godot 4.6 style)
            {
                const float hsbX = bounds.x + ta->paddingLeft + gutterW + 4.0f;
                const float hsbMaxW = mmX - hsbX - 8.0f;
                const float hsbH = 7.0f;
                const float hsbY = bounds.y + bounds.h - ta->borderWidth - hsbH - 2.0f;
                if (hsbMaxW > 80.0f) {
                    int hsbHot = (mx >= hsbX && mx <= hsbX + hsbMaxW && my >= hsbY - 3.0f && my <= hsbY + hsbH + 3.0f);
                    UIColor hThumbCol = hsbHot
                        ? (UIColor){ 176, 188, 206, 0.82f * op }
                        : (UIColor){ 136, 146, 162, 0.58f * op };
                    SDL_FRect hTrack = { hsbX, hsbY, hsbMaxW, hsbH };
                    DrawRoundedRectFill(window->sdlRenderer, hTrack,
                                        (UIColor){ 19, 23, 28, 0.55f * op }, 3.5f);
                    SDL_FRect hThumb = { hsbX + 2.0f, hsbY + 1.0f, hsbMaxW * 0.36f, hsbH - 2.0f };
                    DrawRoundedRectFill(window->sdlRenderer, hThumb, hThumbCol, 2.5f);
                }
            }
        }

        // Flush the selection / glyphs / caret under the text clip BEFORE lifting
        // it — otherwise they can resolve under the next sibling's clip (or none)
        // for a frame, flashing the editor's contents past its own bounds. This
        // is the residual editor glitch (the gutter got the same treatment above).
        FlushRenderBatch(window->sdlRenderer);
        SDL_SetRenderClipRect(window->sdlRenderer, __taHadClip ? &__taPrevClip : NULL);
        #undef TA_CLIP_TO
}

static void RenderWidget_Spinner(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UISpinner* sp = (UISpinner*)base;
        if (!el->width || !el->height) return;

        UIColor c = sp->color; c.a *= op;

        // Drive rotation from wall-clock with the user-configurable
        // speed (rad/s). Default = 2*pi (one revolution per second).
        const float speed = (sp->speed != 0.0f) ? sp->speed : 6.28318530718f;
        const float phase = (float)(SDL_GetTicks() * 0.001) * speed;
        sp->_phase = phase;

        const float cx = el->x + *el->width * 0.5f;
        const float cy = el->y + *el->height * 0.5f;
        const float r  = sp->radius;

        // 12 dots positioned around the ring with descending alpha.
        const int N = 12;
        for (int i = 0; i < N; i++) {
            const float a = phase + i * (6.28318530718f / N);
            const float dotX = cx + cosf(a) * r;
            const float dotY = cy + sinf(a) * r;
            const float fade = (float)i / (float)N;
            UIColor dc = c;
            dc.a = c.a * fade;
            DrawCircle(window->sdlRenderer, dotX, dotY, sp->thickness, dc);
        }
}

static void RenderWidget_Radio(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIRadioButton* r = (UIRadioButton*)base;
        if (!el->width || !el->height) return;

        const float w = *el->width;
        const float h = *el->height;
        const float cx = el->x + w * 0.5f;
        const float cy = el->y + h * 0.5f;
        const float outerR = SDL_min(w, h) * 0.5f;

        UIColor boxC    = r->boxColor;    boxC.a    *= op;
        UIColor borderC = r->borderColor; borderC.a *= op;
        UIColor dotC    = r->dotColor;    dotC.a    *= op;

        // Outer disc: border ring first, then inner fill.
        if (r->borderWidth > 0.0f) {
            DrawCircle(window->sdlRenderer, cx, cy, outerR, borderC);
            const float innerR = SDL_max(0.0f, outerR - r->borderWidth);
            if (innerR > 0.0f) {
                DrawCircle(window->sdlRenderer, cx, cy, innerR, boxC);
            }
        } else {
            DrawCircle(window->sdlRenderer, cx, cy, outerR, boxC);
        }

        // Ease _phase toward the selected target.
        const float target = r->selected ? 1.0f : 0.0f;
        if (r->animMs > 0) {
            const float k = 1.0f - powf(0.3f, 1.0f / (float)r->animMs);
            r->_phase += (target - r->_phase) * k * 16.0f;
            if ((target == 1.0f && r->_phase > 0.999f) ||
                (target == 0.0f && r->_phase < 0.001f)) {
                r->_phase = target;
            }
        } else {
            r->_phase = target;
        }

        // Inner dot grows from the centre with the phase. Alpha also
        // fades so the appearance/disappearance feels softer.
        if (r->_phase > 0.001f) {
            const float dotMaxR = outerR * r->dotScale;
            const float dotR = dotMaxR * r->_phase;
            UIColor dc = dotC;
            dc.a *= r->_phase;
            DrawCircle(window->sdlRenderer, cx, cy, dotR, dc);
        }
}

static void RenderWidget_Switch(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UISwitch* sw = (UISwitch*)base;
        if (!el->width || !el->height) return;

        const float w = *el->width;
        const float h = *el->height;

        // Animate _phase toward the on/off target.
        const float target = sw->on ? 1.0f : 0.0f;
        if (sw->animMs > 0) {
            // Frame-rate independent ease: move ~70% of the remaining
            // distance every animMs (close enough for the eye).
            const float k = 1.0f - powf(0.3f, 1.0f / (float)sw->animMs);
            sw->_phase += (target - sw->_phase) * k * 16.0f; // assume ~16ms/frame
            if ((target == 1.0f && sw->_phase > 0.999f) ||
                (target == 0.0f && sw->_phase < 0.001f)) {
                sw->_phase = target;
            }
        } else {
            sw->_phase = target;
        }

        // Track (pill background) blends from off to on colour.
        UIColor tc;
        tc.r = sw->offColor.r + (sw->onColor.r - sw->offColor.r) * sw->_phase;
        tc.g = sw->offColor.g + (sw->onColor.g - sw->offColor.g) * sw->_phase;
        tc.b = sw->offColor.b + (sw->onColor.b - sw->offColor.b) * sw->_phase;
        tc.a = (sw->offColor.a + (sw->onColor.a - sw->offColor.a) * sw->_phase) * op;

        SDL_FRect track = { el->x, el->y, w, h };
        const float trackRadius = h * 0.5f;
        UIColor bc = sw->borderColor; bc.a *= op;
        DrawRoundedRectWithBorder(window->sdlRenderer, track,
                                  tc, trackRadius,
                                  (int)sw->borderWidth, bc);

        // Knob slides between the off/on positions.
        const float m = sw->knobMargin;
        const float knobR = SDL_max(0.0f, h * 0.5f - m);
        const float minX = el->x + m + knobR;
        const float maxX = el->x + w - m - knobR;
        const float knobX = minX + (maxX - minX) * sw->_phase;
        const float knobY = el->y + h * 0.5f;
        UIColor kc = sw->knobColor; kc.a *= op;
        DrawCircle(window->sdlRenderer, knobX, knobY, knobR, kc);
}

static void RenderWidget_Tooltip(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {
    (void)el;


        UITooltip* tt = (UITooltip*)base;
        // The hover delay elapses while the cursor rests — motion events stop
        // then, so the delay is also checked here, every frame.
        if (!tt->_visible && tt->_insideTarget &&
            (SDL_GetTicks() - tt->_enterMs) >= (Uint64)tt->delayMs) {
            tt->_visible = 1;
        }
        if (!tt->_visible || !tt->text || !*tt->text) return;

        TTF_Font* font = (tt->fontFamily && tt->fontSize > 0.0f)
            ? GetFont(tt->fontFamily, tt->fontSize * g_textSS) : NULL;
        if (!font) return;
        TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

        const int textLen = (int)strlen(tt->text);
        if (!tt->__SDL_textTexture || tt->__cachedTextLen != textLen) {
            if (tt->__SDL_textTexture) {
                SDL_DestroyTexture(tt->__SDL_textTexture);
                tt->__SDL_textTexture = NULL;
            }
            SDL_Color sc = {(Uint8)tt->textColor.r,(Uint8)tt->textColor.g,
                            (Uint8)tt->textColor.b,255};
            SDL_Surface* surf = TTF_RenderText_Blended(font, tt->text, (size_t)textLen, sc);
            if (surf) {
                tt->__SDL_textTexture = MakeTextTexture(window->sdlRenderer, surf);
            }
            tt->__cachedTextLen = textLen;
        }
        if (!tt->__SDL_textTexture) return;

        float tw = 0.0f, th = 0.0f;
        SDL_GetTextureSize(tt->__SDL_textTexture, &tw, &th);
        tw /= g_textSS; th /= g_textSS;   // texture is g_textSS× — logical
        const float bw = tw + tt->paddingX * 2.0f;
        const float bh = th + tt->paddingY * 2.0f;
        // Position next to the cursor with a small offset; clamp to window.
        int winW = 0, winH = 0;
        SDL_GetWindowSize(window->sdlWindow, &winW, &winH);
        float bx = tt->_cursorX + 14.0f;
        float by = tt->_cursorY + 14.0f;
        if (bx + bw > winW) bx = winW - bw - 4.0f;
        if (by + bh > winH) by = winH - bh - 4.0f;

        SDL_FRect bg = { bx, by, bw, bh };
        UIColor bgC = tt->bgColor; bgC.a *= op;
        DrawDropShadow(window->sdlRenderer, bg, tt->radius, (UIShadow){
            .offsetX=0, .offsetY=2, .blur=10, .spread=0,
            .color={0,0,0,0.35f * op}
        });
        DrawRoundedRectFill(window->sdlRenderer, bg, bgC, tt->radius);

        SDL_FRect dst = { bx + tt->paddingX, by + tt->paddingY, tw, th };
        SDL_SetTextureAlphaMod(tt->__SDL_textTexture, (Uint8)(op * 255.0f));
        SDL_RenderTexture(window->sdlRenderer, tt->__SDL_textTexture, NULL, &dst);
        SDL_SetTextureAlphaMod(tt->__SDL_textTexture, 255);
}

static void RenderWidget_Menu(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {
    (void)el;


        UIMenu* m = (UIMenu*)base;
        if (!m->visible || m->itemCount <= 0) return;

        const float w = (m->itemWidth > 0.0f) ? m->itemWidth : 180.0f;
        const float h = m->paddingY * 2.0f + m->itemCount * m->itemHeight;
        SDL_FRect rect = { m->anchorX, m->anchorY, w, h };

        DrawDropShadow(window->sdlRenderer, rect, m->radius, (UIShadow){
            .offsetX=0, .offsetY=8, .blur=20, .spread=-2,
            .color={0,0,0,0.25f * op}
        });
        UIColor bg = m->bgColor;     bg.a *= op;
        UIColor br = m->borderColor; br.a *= op;
        DrawRoundedRectWithBorder(window->sdlRenderer, rect, bg, m->radius,
                                  (int)m->borderWidth, br);

        TTF_Font* font = (m->fontFamily && m->fontSize > 0.0f)
            ? GetFont(m->fontFamily, m->fontSize * g_textSS) : NULL;
        if (font) TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

        for (int i = 0; i < m->itemCount; i++) {
            SDL_FRect itemR = {
                rect.x + 4.0f,
                rect.y + m->paddingY + i * m->itemHeight,
                rect.w - 8.0f,
                m->itemHeight
            };
            if (i == m->hoverIndex) {
                UIColor hc = m->itemHoverColor; hc.a *= op;
                DrawRoundedRectFill(window->sdlRenderer, itemR, hc, 4.0f);
            }
            if (font && m->labels[i]) {
                UIColor tc = m->textColor; tc.a *= op;
                SDL_Color sc = {(Uint8)tc.r,(Uint8)tc.g,(Uint8)tc.b,255};
                const size_t len = strlen(m->labels[i]);
                SDL_Surface* surf = TTF_RenderText_Blended(font, m->labels[i], len, sc);
                if (surf) {
                    SDL_Texture* tex = MakeTextTexture(window->sdlRenderer, surf);
                    if (tex) {
                        float tw = 0, th = 0;
                        SDL_GetTextureSize(tex, &tw, &th);
                        tw /= g_textSS; th /= g_textSS;   // texture is g_textSS×
                        SDL_FRect dst = { itemR.x + m->paddingX,
                                          itemR.y + (m->itemHeight - th) * 0.5f,
                                          tw, th };
                        SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
                        SDL_DestroyTexture(tex);
                    }
                }
            }
        }
}

static void RenderWidget_Dropdown(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {

        UIDropdown* d = (UIDropdown*)base;
        if (!el->width || !el->height) return;
        SDL_FRect btn = { el->x, el->y, *el->width, *el->height };

        UIColor bg = d->bgColor;     bg.a *= op;
        UIColor br = d->borderColor; br.a *= op;
        UIColor tc = d->textColor;   tc.a *= op;
        DrawRoundedRectWithBorder(window->sdlRenderer, btn, bg, d->radius,
                                  (int)d->borderWidth, br);

        TTF_Font* font = (d->fontFamily && d->fontSize > 0.0f)
            ? GetFont(d->fontFamily, d->fontSize * g_textSS) : NULL;
        if (font) TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

        const char* label = (d->selectedIndex >= 0 && d->selectedIndex < d->itemCount)
            ? d->labels[d->selectedIndex] : "(select)";
        if (font && label) {
            SDL_Color sc = {(Uint8)tc.r,(Uint8)tc.g,(Uint8)tc.b,255};
            const size_t len = strlen(label);
            SDL_Surface* surf = TTF_RenderText_Blended(font, label, len, sc);
            if (surf) {
                SDL_Texture* tex = MakeTextTexture(window->sdlRenderer, surf);
                if (tex) {
                    float tw = 0, th = 0;
                    SDL_GetTextureSize(tex, &tw, &th);
                    tw /= g_textSS; th /= g_textSS;   // texture is g_textSS×
                    SDL_FRect dst = { btn.x + d->paddingX,
                                      btn.y + (btn.h - th) * 0.5f,
                                      tw, th };
                    SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
                    SDL_DestroyTexture(tex);
                }
            }
        }

        // Chevron marker.
        const float chevSize = 6.0f;
        const float cxv = btn.x + btn.w - d->paddingX - chevSize;
        const float cyv = btn.y + btn.h * 0.5f - chevSize * 0.3f;
        SDL_FRect chev = { cxv, cyv, chevSize, chevSize };
        DrawRoundedRectFill(window->sdlRenderer, chev, tc, 1.0f);

        // Popup list when open.
        if (d->open && d->itemCount > 0) {
            const float popY = btn.y + btn.h + 4.0f;
            const float popH = d->itemCount * d->popupItemHeight;
            SDL_FRect popR = { btn.x, popY, btn.w, popH };
            DrawDropShadow(window->sdlRenderer, popR, d->radius, (UIShadow){
                .offsetX=0, .offsetY=8, .blur=18, .spread=-2,
                .color={0,0,0,0.25f * op}
            });
            DrawRoundedRectWithBorder(window->sdlRenderer, popR, bg, d->radius,
                                      (int)d->borderWidth, br);

            for (int i = 0; i < d->itemCount; i++) {
                SDL_FRect rowR = { popR.x + 2.0f,
                                   popR.y + i * d->popupItemHeight,
                                   popR.w - 4.0f, d->popupItemHeight };
                if (i == d->hoverIndex) {
                    UIColor hc = d->itemHoverColor; hc.a *= op;
                    DrawRoundedRectFill(window->sdlRenderer, rowR, hc, 4.0f);
                }
                if (font && d->labels[i]) {
                    SDL_Color sc = {(Uint8)tc.r,(Uint8)tc.g,(Uint8)tc.b,255};
                    const size_t len = strlen(d->labels[i]);
                    SDL_Surface* surf = TTF_RenderText_Blended(font, d->labels[i], len, sc);
                    if (surf) {
                        SDL_Texture* tex = MakeTextTexture(window->sdlRenderer, surf);
                        if (tex) {
                            float tw = 0, th = 0;
                            SDL_GetTextureSize(tex, &tw, &th);
                            tw /= g_textSS; th /= g_textSS;   // texture is g_textSS×
                            SDL_FRect dst = { rowR.x + d->paddingX,
                                              rowR.y + (d->popupItemHeight - th) * 0.5f,
                                              tw, th };
                            SDL_RenderTexture(window->sdlRenderer, tex, NULL, &dst);
                            SDL_DestroyTexture(tex);
                        }
                    }
                }
            }
        }
}


static void RenderWidget_Canvas(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {
    UICanvas* canvas = (UICanvas*)base;
    if (!el->width || !el->height) return;
    if (op <= 0.0f) return;
    // The widget may be resized after creation (reactive width/height).
    canvas->width = *el->width;
    canvas->height = *el->height;

    FlushRenderBatch(window->sdlRenderer);

    // Intersect the canvas region with the caller's clip (e.g. a parent Scroll)
    // and restore that clip afterwards — not NULL — so a canvas inside a scroll
    // stays inside the viewport and following siblings keep the outer clip.
    const bool __cvHadClip = SDL_RenderClipEnabled(window->sdlRenderer);
    SDL_Rect __cvPrevClip = {0,0,0,0};
    if (__cvHadClip) SDL_GetRenderClipRect(window->sdlRenderer, &__cvPrevClip);
    SDL_Rect clip = {
        (int)el->x, (int)el->y,
        (int)ceilf(*el->width), (int)ceilf(*el->height)
    };
    if (__cvHadClip) {
        SDL_Rect isect;
        if (SDL_GetRectIntersection(&clip, &__cvPrevClip, &isect)) clip = isect;
        else clip = (SDL_Rect){ __cvPrevClip.x, __cvPrevClip.y, 0, 0 };
    }
    SDL_SetRenderClipRect(window->sdlRenderer, &clip);

    // Local-coordinate canvas: draw commands use (0,0) = the widget's top-left.
    // Widget opacity is folded into every fill/stroke/text alpha (per shape,
    // not a flattened layer — overlapping translucent shapes still blend).
    UICanvas_BeginFrame(canvas, window->sdlRenderer, el->x, el->y, op);
    if (canvas->onFrame) {
        canvas->onFrame(canvas, window->sdlRenderer, canvas->onFrameUd);
    }
    UICanvas_EndFrame(canvas);

    FlushRenderBatch(window->sdlRenderer);
    SDL_SetRenderClipRect(window->sdlRenderer, __cvHadClip ? &__cvPrevClip : NULL);
}

static void RenderWidget_Scene3D(UIWindow* window, UIWidget* el,
                                 UIWidgetBase* base, float op) {
    UIScene3D* scene = (UIScene3D*)base;
    if (!el->width || !el->height) return;
    if (op <= 0.0f) return;
    UIScene3D_SetSize(scene, *el->width, *el->height);

    FlushRenderBatch(window->sdlRenderer);

    const bool hadClip = SDL_RenderClipEnabled(window->sdlRenderer);
    SDL_Rect prevClip = {0, 0, 0, 0};
    if (hadClip) SDL_GetRenderClipRect(window->sdlRenderer, &prevClip);
    SDL_Rect clip = {
        (int)el->x, (int)el->y,
        (int)ceilf(*el->width), (int)ceilf(*el->height)
    };
    if (hadClip) {
        SDL_Rect isect;
        if (SDL_GetRectIntersection(&clip, &prevClip, &isect)) clip = isect;
        else clip = (SDL_Rect){ prevClip.x, prevClip.y, 0, 0 };
    }
    SDL_SetRenderClipRect(window->sdlRenderer, &clip);

    UIScene3D_Render(scene, window->sdlRenderer, el->x, el->y, op);

    FlushRenderBatch(window->sdlRenderer);
    SDL_SetRenderClipRect(window->sdlRenderer, hadClip ? &prevClip : NULL);
}

/* ---- Chrome: SegmentedControl / TabBar / NavBar -------------------- */

/* fontFamily may be a family name ("Inter") or a resolved path. GetFont only
 * opens file paths, so always resolve through UIGetFont first (NULL → default). */
static TTF_Font* ChromeGetFont(const char* familyOrPath, float size) {
    if (size <= 0.0f) return NULL;
    char* path = UIGetFont(familyOrPath);
    return path ? GetFont(path, size) : NULL;
}

static void ChromeEnsureIcon(UIChromeItem* it, SDL_Renderer* r) {
    if (!it || it->iconTex || !it->icon || !it->icon[0] || !r) return;
    it->iconTex = UIAsset_LoadTexture(r, it->icon);
}

static SDL_Texture* ChromeMakeLabel(SDL_Renderer* r, TTF_Font* font,
                                    const char* text, UIColor color) {
    if (!r || !font || !text || !text[0]) return NULL;
    SDL_Color sc = { (Uint8)color.r, (Uint8)color.g, (Uint8)color.b,
                     (Uint8)SDL_clamp((int)(color.a * 255.0f), 0, 255) };
    SDL_Surface* surf = TTF_RenderText_Blended(font, text, strlen(text), sc);
    if (!surf) return NULL;
    return MakeTextTexture(r, surf);
}

static void ChromeBlitTex(SDL_Renderer* r, SDL_Texture* tex,
                          float x, float y, float w, float h, float op) {
    if (!tex) return;
    SDL_FRect dst = { x, y, w, h };
    SDL_SetTextureAlphaMod(tex, (Uint8)SDL_clamp((int)(op * 255.0f), 0, 255));
    SDL_RenderTexture(r, tex, NULL, &dst);
    SDL_SetTextureAlphaMod(tex, 255);
}

static void RenderWidget_Segmented(UIWindow* window, UIWidget* el,
                                   UIWidgetBase* base, float op) {
    UISegmentedControl* sc = (UISegmentedControl*)base;
    if (!el->width || !el->height || sc->itemCount <= 0) return;
    const float W = *el->width, H = *el->height;
    SDL_FRect track = { el->x, el->y, W, H };
    UIColor tb = sc->trackBg; tb.a *= op;
    UIColor bc = sc->borderColor; bc.a *= op;
    DrawRoundedRectWithBorder(window->sdlRenderer, track, tb, sc->radius,
                              (int)sc->borderWidth, bc);

    float target = (float)sc->selected;
    if (sc->animMs > 0) {
        float k = 1.0f - powf(0.3f, 1.0f / (float)sc->animMs);
        sc->_phase += (target - sc->_phase) * k * 16.0f;
        if (fabsf(target - sc->_phase) < 0.001f) sc->_phase = target;
    } else {
        sc->_phase = target;
    }

    float segW = W / (float)sc->itemCount;
    float pad = sc->padding;
    SDL_FRect pill = {
        el->x + sc->_phase * segW + pad,
        el->y + pad,
        segW - pad * 2.0f,
        H - pad * 2.0f
    };
    UIColor pb = sc->selectedBg; pb.a *= op;
    float pillR = sc->radius > pad ? sc->radius - pad : sc->radius;
    DrawRoundedRectFill(window->sdlRenderer, pill, pb, pillR);

    TTF_Font* font = ChromeGetFont(sc->fontFamily, sc->fontSize * g_textSS);
    if (font) TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

    for (int i = 0; i < sc->itemCount; i++) {
        UIChromeItem* it = &sc->items[i];
        int active = (i == sc->selected);
        UIColor tc = active ? sc->selectedTextColor : sc->textColor;
        ChromeEnsureIcon(it, window->sdlRenderer);

        if (font && it->title && it->title[0]) {
            if (!it->titleTex || it->selectedCached != active ||
                it->titleLenCached != (int)strlen(it->title)) {
                if (it->titleTex) SDL_DestroyTexture(it->titleTex);
                it->titleTex = ChromeMakeLabel(window->sdlRenderer, font, it->title, tc);
                it->selectedCached = active;
                it->titleLenCached = (int)strlen(it->title);
            }
        }
        if (font && it->symbol && it->symbol[0]) {
            if (!it->symbolTex || it->symbolLenCached != (int)strlen(it->symbol)) {
                if (it->symbolTex) SDL_DestroyTexture(it->symbolTex);
                it->symbolTex = ChromeMakeLabel(window->sdlRenderer, font, it->symbol, tc);
                it->symbolLenCached = (int)strlen(it->symbol);
            }
        }

        float tw = 0, th = 0, sw = 0, sh = 0;
        if (it->titleTex) { SDL_GetTextureSize(it->titleTex, &tw, &th); tw /= g_textSS; th /= g_textSS; }
        if (it->symbolTex) { SDL_GetTextureSize(it->symbolTex, &sw, &sh); sw /= g_textSS; sh /= g_textSS; }
        float iw = (it->iconTex) ? sc->iconSize : 0.0f;
        float total = iw + ((iw > 0 && (sw > 0 || tw > 0)) ? sc->gap : 0.0f)
                    + sw + ((sw > 0 && tw > 0) ? sc->gap : 0.0f) + tw;
        float cx = el->x + i * segW + (segW - total) * 0.5f;
        float cy = el->y + H * 0.5f;
        if (it->iconTex) {
            ChromeBlitTex(window->sdlRenderer, it->iconTex,
                          cx, cy - iw * 0.5f, iw, iw, op);
            cx += iw + sc->gap;
        }
        if (it->symbolTex) {
            ChromeBlitTex(window->sdlRenderer, it->symbolTex,
                          cx, cy - sh * 0.5f, sw, sh, op);
            cx += sw + sc->gap;
        }
        if (it->titleTex) {
            ChromeBlitTex(window->sdlRenderer, it->titleTex,
                          cx, cy - th * 0.5f, tw, th, op);
        }
    }
}

static void RenderWidget_TabBar(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {
    UITabBar* tb = (UITabBar*)base;
    if (!el->width || !el->height || tb->itemCount <= 0) return;
    const float W = *el->width, H = *el->height;
    SDL_FRect bar = { el->x, el->y, W, H };
    UIColor bg = tb->barBg; bg.a *= op;
    UIColor bc = tb->borderColor; bc.a *= op;
    DrawRoundedRectWithBorder(window->sdlRenderer, bar, bg, tb->radius,
                              (int)tb->borderWidth, bc);

    TTF_Font* font = ChromeGetFont(tb->fontFamily, tb->fontSize * g_textSS);
    if (font) TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

    float segW = W / (float)tb->itemCount;
    for (int i = 0; i < tb->itemCount; i++) {
        UIChromeItem* it = &tb->items[i];
        int active = (i == tb->selected);
        UIColor tint = active ? tb->selectedTint : tb->unselectedTint;
        ChromeEnsureIcon(it, window->sdlRenderer);

        if (font && it->title && it->title[0]) {
            if (!it->titleTex || it->selectedCached != active) {
                if (it->titleTex) SDL_DestroyTexture(it->titleTex);
                it->titleTex = ChromeMakeLabel(window->sdlRenderer, font, it->title, tint);
                it->selectedCached = active;
                it->titleLenCached = (int)strlen(it->title);
            }
        }
        if (font && it->symbol && it->symbol[0]) {
            if (!it->symbolTex || it->symbolLenCached != (int)strlen(it->symbol) ||
                it->selectedCached != active) {
                if (it->symbolTex) SDL_DestroyTexture(it->symbolTex);
                it->symbolTex = ChromeMakeLabel(window->sdlRenderer, font, it->symbol, tint);
                it->symbolLenCached = (int)strlen(it->symbol);
            }
        }

        float tw = 0, th = 0, sw = 0, sh = 0;
        if (it->titleTex) { SDL_GetTextureSize(it->titleTex, &tw, &th); tw /= g_textSS; th /= g_textSS; }
        if (it->symbolTex) { SDL_GetTextureSize(it->symbolTex, &sw, &sh); sw /= g_textSS; sh /= g_textSS; }
        float iw = it->iconTex ? tb->iconSize : (sw > 0 ? sw : 0.0f);
        float stackH = iw + ((iw > 0 && th > 0) ? tb->gap : 0.0f) + th;
        float top = el->y + (H - stackH) * 0.5f;
        float cx = el->x + i * segW + segW * 0.5f;

        if (active) {
            SDL_FRect indicator = { cx - 10.0f, el->y + 4.0f, 20.0f, 3.0f };
            UIColor ic = tb->selectedTint; ic.a *= op;
            DrawRoundedRectFill(window->sdlRenderer, indicator, ic, 1.5f);
        }

        if (it->iconTex) {
            ChromeBlitTex(window->sdlRenderer, it->iconTex,
                          cx - iw * 0.5f, top, iw, iw, op);
            top += iw + tb->gap;
        } else if (it->symbolTex) {
            ChromeBlitTex(window->sdlRenderer, it->symbolTex,
                          cx - sw * 0.5f, top, sw, sh, op);
            top += sh + tb->gap;
        }
        if (it->titleTex) {
            ChromeBlitTex(window->sdlRenderer, it->titleTex,
                          cx - tw * 0.5f, top, tw, th, op);
        }
    }
}

static void RenderWidget_NavBar(UIWindow* window, UIWidget* el,
                                UIWidgetBase* base, float op) {
    UINavBar* nb = (UINavBar*)base;
    if (!el->width || !el->height) return;
    const float W = *el->width, H = *el->height;
    SDL_FRect bar = { el->x, el->y, W, H };
    UIColor bg = nb->barBg; bg.a *= op;
    DrawRoundedRectFill(window->sdlRenderer, bar, bg, 0.0f);
    if (nb->borderWidth > 0.0f) {
        UIColor bc = nb->borderColor; bc.a *= op;
        SDL_FRect line = { el->x, el->y + H - nb->borderWidth, W, nb->borderWidth };
        DrawRoundedRectFill(window->sdlRenderer, line, bc, 0.0f);
    }

    float pad = 16.0f;
    float x = el->x + pad;
    float cy = el->y + H * 0.5f;

    /* Try the brand logo once. A missing file must NOT retry every frame —
       that spammed UIAsset_LoadTexture errors and froze the web boot bar. */
    if (nb->brandLogo && nb->brandLogo[0] && !nb->logoTex && !nb->logoLoadFailed) {
        nb->logoTex = UIAsset_LoadTexture(window->sdlRenderer, nb->brandLogo);
        if (!nb->logoTex) nb->logoLoadFailed = 1;
    }
    if (nb->logoTex) {
        ChromeBlitTex(window->sdlRenderer, nb->logoTex,
                      x, cy - nb->iconSize * 0.5f, nb->iconSize, nb->iconSize, op);
        x += nb->iconSize + nb->brandGap;
    }

    TTF_Font* brandFont = ChromeGetFont(nb->fontFamily, nb->brandFontSize * g_textSS);
    if (brandFont) TTF_SetFontStyle(brandFont, TTF_STYLE_BOLD);
    if (nb->brandTitle && nb->brandTitle[0]) {
        int len = (int)strlen(nb->brandTitle);
        if (brandFont && (!nb->brandTex || nb->brandLenCached != len)) {
            if (nb->brandTex) SDL_DestroyTexture(nb->brandTex);
            nb->brandTex = ChromeMakeLabel(window->sdlRenderer, brandFont, nb->brandTitle, nb->titleColor);
            nb->brandLenCached = len;
        }
        if (nb->brandTex) {
            float tw = 0, th = 0;
            SDL_GetTextureSize(nb->brandTex, &tw, &th);
            tw /= g_textSS; th /= g_textSS;
            ChromeBlitTex(window->sdlRenderer, nb->brandTex, x, cy - th * 0.5f, tw, th, op);
        } else {
            /* Fallback so a missing font never hides the brand. */
            UIColor mark = nb->titleColor; mark.a *= op;
            SDL_FRect br = { x, cy - 6.0f, 64.0f, 12.0f };
            DrawRoundedRectFill(window->sdlRenderer, br, mark, 3.0f);
        }
    }

    TTF_Font* font = ChromeGetFont(nb->fontFamily, nb->fontSize * g_textSS);
    if (font) TTF_SetFontStyle(font, TTF_STYLE_NORMAL);

    /* Same compact rule as hit-testing: hamburger when menuVisible OR the
     * bar is too narrow for brand + centered links (stops Film-over-logo). */
    int compact = nb->menuVisible;
    if (!compact && nb->itemCount > 0) {
        float need = 140.0f + 32.0f + (float)nb->itemCount * 72.0f + 44.0f;
        if (nb->brandLogo && nb->brandLogo[0]) need += nb->iconSize;
        if (W < need) compact = 1;
    }

    if (!compact && nb->itemCount > 0) {
        float linkW = 72.0f;
        float startX = el->x + (W - linkW * (float)nb->itemCount) * 0.5f;
        for (int i = 0; i < nb->itemCount; i++) {
            UIChromeItem* it = &nb->items[i];
            int active = (i == nb->selected);
            int hover = (i == nb->hovered);
            UIColor tc = active ? nb->linkActiveColor : nb->linkColor;
            if (font && it->title && it->title[0] &&
                (!it->titleTex || it->selectedCached != active)) {
                if (it->titleTex) SDL_DestroyTexture(it->titleTex);
                it->titleTex = ChromeMakeLabel(window->sdlRenderer, font, it->title, tc);
                it->selectedCached = active;
            }
            float lx = startX + i * linkW;
            if (hover || active) {
                UIColor hb = nb->linkHoverBg; hb.a *= op * (active ? 1.4f : 1.0f);
                SDL_FRect hr = { lx + 4.0f, el->y + (H - 36.0f) * 0.5f, linkW - 8.0f, 36.0f };
                DrawRoundedRectFill(window->sdlRenderer, hr, hb, 10.0f);
            }
            if (it->titleTex) {
                float tw = 0, th = 0;
                SDL_GetTextureSize(it->titleTex, &tw, &th);
                tw /= g_textSS; th /= g_textSS;
                ChromeBlitTex(window->sdlRenderer, it->titleTex,
                              lx + (linkW - tw) * 0.5f, cy - th * 0.5f, tw, th, op);
            } else {
                /* Fallback marker when font/label texture is missing. */
                UIColor mark = tc; mark.a *= op;
                SDL_FRect mr = { lx + 12.0f, cy - 5.0f, linkW - 24.0f, 10.0f };
                DrawRoundedRectFill(window->sdlRenderer, mr, mark, 3.0f);
            }
        }
    }

    if (compact) {
        float mw = 44.0f;
        float mx = el->x + W - pad - mw;
        UIColor mb = nb->menuOpen ? nb->menuBgOpen : nb->menuBg;
        if (nb->menuHovered) mb.a = SDL_min(1.0f, mb.a + 0.08f);
        mb.a *= op;
        SDL_FRect mr = { mx, el->y + (H - mw) * 0.5f, mw, mw };
        DrawRoundedRectFill(window->sdlRenderer, mr, mb, 10.0f);
        UIColor line = nb->titleColor; line.a *= op;
        float lx = mx + 13.0f, ly = el->y + H * 0.5f - 5.0f;
        for (int i = 0; i < 3; i++) {
            SDL_FRect dash = { lx, ly + i * 5.0f, 18.0f, 2.0f };
            DrawRoundedRectFill(window->sdlRenderer, dash, line, 1.0f);
        }
    }
}
