#include <uikit/widget.h>
#include <uikit/anim.h>
#include <uikit/glass.h>
#include <uikit/debug.h>
#include <uikit/text.h>
#include <uikit/button.h>
#include <uikit/image.h>
#include <uikit/mouse_area.h>
#include <uikit/controls.h>
#include <uikit/textfield.h>
#include <uikit/textarea.h>
#include <uikit/webview.h>
#include <uikit/stack.h>
#include <uikit/dialog.h>
#include <uikit/tab.h>
#include <uikit/chrome.h>
#include <uikit/gesture.h>
#include <uikit/popup.h>
#include <uikit/video.h>
#include <uikit/file_drop.h>
#include <uikit/container.h>
#include <uikit/window.h>
#include <uikit/children.h>
#include <uikit/scene3d.h>
#include <uikit/canvas.h>
#include <SDL3/SDL.h>
#include <stdint.h>
#include <math.h>
#include <uikit/container.h>

static UIChildren* UIWidget_DirectChildren(UIWidget* widget);

UIWidget* widgc(UIWidgetData data) {
    return UIWidget_Create(data);
}

UIWidget* widgcs(UIWidgetData data, float width, float height) {
    UIWidget* widget = UIWidget_Create(data);
    widget = UIWidget_SetSize(widget, width, height);
    // Children were typically added to the typed payload (Stack/Rectangle/…)
    // before this Widget existed. Link parent pointers now so `anchor:` /
    // SetAlignmentByParent (often applied while parent was still NULL) can
    // resolve against this container.
    if (widget) UIWidget_AdoptChildren(widget);
    return widget;
}

UIWidget* UIWidget_Create(UIWidgetData data)  {
    UIWidget* widget = (UIWidget*)malloc(sizeof(UIWidget));
    if (widget == NULL) {
        UI_ERROR(UI_CAT_WIDGET, "out of memory allocating UIWidget");
        return NULL;
    }
    UI_TRACK_ALLOC(UI_CAT_WIDGET);

    widget->width = NULL;     // dynamic
    widget->height = NULL;    // dynamic
    widget->x = 0;
    widget->y = 0;
    widget->z = 0;
    widget->visible = 1;
    widget->opacity = 1.0f;
    widget->rotation = 0.0f;
    widget->alignment = NULL;
    widget->parent = NULL;    // !! Without this, parent holds junk and Destroy crashes.
    widget->data = data;
    widget->id = NULL;
    widget->focused = 0;
    widget->clipChildren = 0;
    widget->propagatingEvents = 0; // default: occlude events (don't leak to widgets below)
    // Container-layout fields — MUST be zeroed: the Stack/Rectangle render reads
    // them every frame (cross-axis align + outer margins). Left uninitialised
    // (malloc, not calloc) they hold heap garbage, which makes layout random per
    // allocation: items jump around and spacing appears even with gap:0.
    widget->selfAlign = 0;
    widget->marginLeft = 0.0f;
    widget->marginTop = 0.0f;
    widget->marginRight = 0.0f;
    widget->marginBottom = 0.0f;
    widget->onKeyDown = NULL;
    widget->onKeyDownUserdata = NULL;
    widget->freeLocalX = 0.0f;
    widget->freeLocalY = 0.0f;
    widget->freeAbsX = 0.0f;
    widget->freeAbsY = 0.0f;
    widget->freeLocalSet = 0;
    widget->hasFillGradient = 0;
    widget->fillGradMode = 0;
    widget->reflection = 0.0f;
    widget->reflectionOpacity = 0.35f;
    widget->sheen = 0.0f;
    widget->scaleX = 1.0f;
    widget->scaleY = 1.0f;
    widget->translateX = 0.0f;
    widget->translateY = 0.0f;
    widget->originX = 0.5f;
    widget->originY = 0.5f;
    widget->overflowClip = 0;
    widget->clipRadius = 0.0f;
    widget->fillGradStopCount = 0;
    widget->filterBlur = 0.0f;
    widget->backdropBlur = 0.0f;
    widget->blendMode = 0;
    widget->minWidth = 0.0f;
    widget->minHeight = 0.0f;
    widget->maxWidth = 0.0f;
    widget->maxHeight = 0.0f;
    widget->aspectRatio = 0.0f;
    widget->flexGrow = 0.0f;
    widget->flexShrink = 1.0f;
    widget->hovered = 0;
    widget->pressed = 0;
    widget->hasHoverBackground = 0;
    widget->hoverBackground = UI_COLOR_TRANSPARENT;
    widget->hoverOpacity = -1.0f;
    widget->hoverScale = -1.0f;
    widget->focusRingColor = UI_COLOR_BLUE;
    widget->focusRingWidth = 0.0f;
    widget->transitionMs = 0;
    widget->transitionEase = UI_EASE_LINEAR;
    widget->positionMode = 0;
    widget->stickyTop = widget->stickyRight = widget->stickyBottom = widget->stickyLeft = -1.0f;
    widget->gridColumnSpan = 1;
    widget->gridRowSpan = 1;

    return widget;
}

static void UIWidget_ApplyAspectAndClamp(UIWidget* widget) {
    if (!widget) return;
    if (widget->aspectRatio > 0.0f) {
        if (widget->width && !widget->height) {
            float h = *widget->width / widget->aspectRatio;
            widget->height = (float*)malloc(sizeof(float));
            if (widget->height) *widget->height = UIWidget_ClampHeight(widget, h);
        } else if (widget->height && !widget->width) {
            float w = *widget->height * widget->aspectRatio;
            widget->width = (float*)malloc(sizeof(float));
            if (widget->width) *widget->width = UIWidget_ClampWidth(widget, w);
        } else if (widget->width && widget->height) {
            float h = *widget->width / widget->aspectRatio;
            *widget->height = UIWidget_ClampHeight(widget, h);
        }
    }
    if (widget->width)
        *widget->width = UIWidget_ClampWidth(widget, *widget->width);
    if (widget->height)
        *widget->height = UIWidget_ClampHeight(widget, *widget->height);
}

float UIWidget_ClampWidth(UIWidget* widget, float w) {
    if (!widget) return w;
    if (w < widget->minWidth) w = widget->minWidth;
    if (widget->maxWidth > 0.0f && w > widget->maxWidth) w = widget->maxWidth;
    return w;
}

float UIWidget_ClampHeight(UIWidget* widget, float h) {
    if (!widget) return h;
    if (h < widget->minHeight) h = widget->minHeight;
    if (widget->maxHeight > 0.0f && h > widget->maxHeight) h = widget->maxHeight;
    return h;
}

UIWidget* UIWidget_SetScale(UIWidget* widget, float sx, float sy) {
    if (!widget) return NULL;
    widget->scaleX = sx;
    widget->scaleY = sy;
    return widget;
}

UIWidget* UIWidget_SetTranslate(UIWidget* widget, float tx, float ty) {
    if (!widget) return NULL;
    widget->translateX = tx;
    widget->translateY = ty;
    return widget;
}

UIWidget* UIWidget_SetTransformOrigin(UIWidget* widget, float ox, float oy) {
    if (!widget) return NULL;
    widget->originX = ox < 0.0f ? 0.0f : (ox > 1.0f ? 1.0f : ox);
    widget->originY = oy < 0.0f ? 0.0f : (oy > 1.0f ? 1.0f : oy);
    return widget;
}

UIWidget* UIWidget_SetOverflowClip(UIWidget* widget, int enabled, float radius) {
    if (!widget) return NULL;
    widget->overflowClip = enabled ? 1 : 0;
    widget->clipRadius = radius < 0.0f ? 0.0f : radius;
    if (enabled) widget->clipChildren = 1;
    return widget;
}

UIWidget* UIWidget_SetFillGradientStops(UIWidget* widget, UIColor* colors, int count, int mode) {
    if (!widget || !colors) return NULL;
    if (count < 2) count = 2;
    if (count > 4) count = 4;
    widget->hasFillGradient = 1;
    widget->fillGradMode = mode;
    widget->fillGradStopCount = count;
    for (int i = 0; i < count; i++) widget->fillGradStops[i] = colors[i];
    widget->fillGrad1 = colors[0];
    widget->fillGrad2 = colors[count - 1];
    return widget;
}

UIWidget* UIWidget_SetFilterBlur(UIWidget* widget, float blur) {
    if (!widget) return NULL;
    widget->filterBlur = blur < 0.0f ? 0.0f : blur;
    return widget;
}

UIWidget* UIWidget_SetBackdropBlur(UIWidget* widget, float blur) {
    if (!widget) return NULL;
    widget->backdropBlur = blur < 0.0f ? 0.0f : blur;
    return widget;
}

UIWidget* UIWidget_SetBlendMode(UIWidget* widget, int mode) {
    if (!widget) return NULL;
    widget->blendMode = mode < 0 ? 0 : (mode > 3 ? 3 : mode);
    return widget;
}

UIWidget* UIWidget_SetMinSize(UIWidget* widget, float minW, float minH) {
    if (!widget) return NULL;
    widget->minWidth = minW < 0.0f ? 0.0f : minW;
    widget->minHeight = minH < 0.0f ? 0.0f : minH;
    UIWidget_ApplyAspectAndClamp(widget);
    return widget;
}

UIWidget* UIWidget_SetMaxSize(UIWidget* widget, float maxW, float maxH) {
    if (!widget) return NULL;
    widget->maxWidth = maxW < 0.0f ? 0.0f : maxW;
    widget->maxHeight = maxH < 0.0f ? 0.0f : maxH;
    UIWidget_ApplyAspectAndClamp(widget);
    return widget;
}

UIWidget* UIWidget_SetAspectRatio(UIWidget* widget, float ratio) {
    if (!widget) return NULL;
    widget->aspectRatio = ratio < 0.0f ? 0.0f : ratio;
    UIWidget_ApplyAspectAndClamp(widget);
    return widget;
}

UIWidget* UIWidget_SetFlex(UIWidget* widget, float grow, float shrink) {
    if (!widget) return NULL;
    widget->flexGrow = grow < 0.0f ? 0.0f : grow;
    widget->flexShrink = shrink < 0.0f ? 0.0f : shrink;
    return widget;
}

UIWidget* UIWidget_SetHoverStyle(UIWidget* widget, UIColor bg, int hasBg,
                                 float hoverOpacity, float hoverScale) {
    if (!widget) return NULL;
    widget->hasHoverBackground = hasBg ? 1 : 0;
    widget->hoverBackground = bg;
    widget->hoverOpacity = hoverOpacity;
    widget->hoverScale = hoverScale;
    return widget;
}

UIWidget* UIWidget_SetFocusRing(UIWidget* widget, UIColor color, float width) {
    if (!widget) return NULL;
    widget->focusRingColor = color;
    widget->focusRingWidth = width < 0.0f ? 0.0f : width;
    return widget;
}

UIWidget* UIWidget_SetTransition(UIWidget* widget, unsigned ms, int ease) {
    if (!widget) return NULL;
    widget->transitionMs = ms;
    widget->transitionEase = ease;
    return widget;
}

UIWidget* UIWidget_SetPositionMode(UIWidget* widget, int mode) {
    if (!widget) return NULL;
    widget->positionMode = mode < 0 ? 0 : (mode > 3 ? 3 : mode);
    return widget;
}

UIWidget* UIWidget_SetStickyInsets(UIWidget* widget, float top, float right,
                                   float bottom, float left) {
    if (!widget) return NULL;
    widget->stickyTop    = top;
    widget->stickyRight  = right;
    widget->stickyBottom = bottom;
    widget->stickyLeft   = left;
    return widget;
}

UIWidget* UIWidget_SetGridSpan(UIWidget* widget, int colSpan, int rowSpan) {
    if (!widget) return NULL;
    widget->gridColumnSpan = colSpan < 1 ? 1 : colSpan;
    widget->gridRowSpan    = rowSpan < 1 ? 1 : rowSpan;
    return widget;
}

static void UIWidget_OnHoverFlip(UIWidget* w, int nowHovered) {
    if (!w || w->hovered == nowHovered) return;
    w->hovered = nowHovered;
    if (w->transitionMs > 0) {
        UIEase ez = (UIEase)w->transitionEase;
        if (nowHovered) {
            if (w->hoverOpacity >= 0.0f)
                UIAnim_To(&w->opacity, w->hoverOpacity, w->transitionMs, ez, NULL, NULL);
            if (w->hoverScale >= 0.0f) {
                UIAnim_To(&w->scaleX, w->hoverScale, w->transitionMs, ez, NULL, NULL);
                UIAnim_To(&w->scaleY, w->hoverScale, w->transitionMs, ez, NULL, NULL);
            }
        } else {
            if (w->hoverOpacity >= 0.0f)
                UIAnim_To(&w->opacity, 1.0f, w->transitionMs, ez, NULL, NULL);
            if (w->hoverScale >= 0.0f) {
                UIAnim_To(&w->scaleX, 1.0f, w->transitionMs, ez, NULL, NULL);
                UIAnim_To(&w->scaleY, 1.0f, w->transitionMs, ez, NULL, NULL);
            }
        }
    } else if (nowHovered) {
        if (w->hoverOpacity >= 0.0f) w->opacity = w->hoverOpacity;
        if (w->hoverScale >= 0.0f) w->scaleX = w->scaleY = w->hoverScale;
    } else {
        if (w->hoverOpacity >= 0.0f) w->opacity = 1.0f;
        if (w->hoverScale >= 0.0f) { w->scaleX = 1.0f; w->scaleY = 1.0f; }
    }
}

static int UIWidget_PointHit(const UIWidget* w, float x, float y) {
    if (!w || !w->visible || !w->width || !w->height) return 0;
    const float ww = *w->width, hh = *w->height;
    if (ww <= 0.0f || hh <= 0.0f) return 0;
    return x >= w->x && y >= w->y && x < w->x + ww && y < w->y + hh;
}

static void UIWidget_ClearPointerSubtree(UIWidget* w) {
    if (!w) return;
    w->hovered = 0;
    w->pressed = 0;
    UIChildren* kids = UIWidget_DirectChildren(w);
    if (kids) {
        for (int i = 0; i < kids->count; i++) {
            if (kids->children[i]) UIWidget_ClearPointerSubtree(kids->children[i]);
        }
    }
    if (w->data) {
        UIWidgetBase* base = (UIWidgetBase*)w->data;
        if (base->__widget_type &&
            UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCROLL)) {
            UIWidget* c = ((UIScroll*)base)->content;
            if (c) UIWidget_ClearPointerSubtree(c);
        }
    }
}

static void UIWidget_PointerRecurseImpl(UIWidget* w, float x, float y, int buttonsDown) {
    if (!w || !w->visible) return;
    if (w->data) {
        UIWidgetBase* base = (UIWidgetBase*)w->data;
        if (base->__widget_type &&
            UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCROLL)) {
            UIWidget* c = ((UIScroll*)base)->content;
            if (c) UIWidget_PointerRecurseImpl(c, x, y, buttonsDown);
        }
    }
    UIChildren* kids = UIWidget_DirectChildren(w);
    if (kids && kids->count > 0) {
        for (int i = kids->count - 1; i >= 0; i--) {
            UIWidget* ch = kids->children[i];
            if (ch) UIWidget_PointerRecurseImpl(ch, x, y, buttonsDown);
        }
    }
    const int hit = UIWidget_PointHit(w, x, y);
    UIWidget_OnHoverFlip(w, hit);
    w->pressed = hit && buttonsDown ? 1 : 0;
}

void UIWidget_DispatchPointerState(void* childrenRaw, float x, float y, int buttonsDown) {
    UIChildren* children = (UIChildren*)childrenRaw;
    if (!children) return;
    for (int i = 0; i < children->count; i++) {
        UIWidget* w = children->children[i];
        if (w) UIWidget_ClearPointerSubtree(w);
    }
    for (int i = children->count - 1; i >= 0; i--) {
        UIWidget* w = children->children[i];
        if (w) UIWidget_PointerRecurseImpl(w, x, y, buttonsDown);
    }
}

/* Use the laid-out paint bounds, never query global cursor state from draw.
 * Capture here is visual-only; normal MouseArea/control routing is unchanged.
 * The owner lives in the Glass object, so a tree rebuild cannot retain a
 * dangling captured pointer. */
typedef struct {
    float x, y;
    int phase;
    UIGlass* captured;
    int claimed;
} UIMaterialInput;
extern int UIGlass__HasPointerLight(void);
static void MaterialInputWalk(UIWidget* w, UIMaterialInput* input, int scan) {
    if (!w || !w->data) return;
    if (scan && (!w->visible || input->captured)) return;
    UIWidgetBase* base = (UIWidgetBase*)w->data;
    UIMaterialInput hidden = {0, 0, 3, NULL, 0};
    UIMaterialInput* subtree = w->visible ? input : &hidden;
    UIChildren* kids = UIWidget_DirectChildren(w);
    if (kids) {
        for (int i = kids->count - 1; i >= 0; --i)
            MaterialInputWalk(kids->children[i], subtree, scan);
    }
    if (UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCROLL))
        MaterialInputWalk(((UIScroll*)base)->content, subtree, scan);
    if (!UIWidget_TypeIs(base->__widget_type, UI_WIDGET_GLASS)) return;
    UIGlass* glass = (UIGlass*)base;
    if (!glass->pointerLight) return;
    if (scan) {
        if (glass->lightCaptured) input->captured = glass;
        return;
    }
    if (!w->visible || input->phase == 3 || !w->width || !w->height ||
        !(*w->width > 0.0f && *w->height > 0.0f)) {
        glass->lightCaptured = 0;
        glass->light.strength = 0.0f;
        return;
    }
    const float u = (input->x - w->x) / *w->width;
    const float v = (input->y - w->y) / *w->height;
    const float radius = SDL_clamp(glass->radius, 0.0f, SDL_min(*w->width, *w->height) * 0.5f);
    const float cornerX = SDL_max(0.0f, radius - SDL_min(u, 1.0f - u) * *w->width);
    const float cornerY = SDL_max(0.0f, radius - SDL_min(v, 1.0f - v) * *w->height);
    const int hit = u >= 0.0f && u < 1.0f && v >= 0.0f && v < 1.0f &&
                    cornerX * cornerX + cornerY * cornerY <= radius * radius &&
                    UIWidget_EventOcclusionAllows(w);
    if (input->phase == 2) glass->lightCaptured = 0;
    const int active = glass->lightCaptured || (hit && !input->captured && !input->claimed);
    if (active) {
        input->claimed = 1;
        if (input->phase == 1) glass->lightCaptured = 1;
        glass->light = (UIMaterialPointer){UIMaterial_Unit(u), UIMaterial_Unit(v),
                                         glass->lightCaptured ? 1.0f : 0.68f};
    } else {
        glass->light.strength = 0.0f;
    }
}
void UIWidget_DispatchMaterialPointer(void* rawChildren, float x, float y, int phase) {
    UIChildren* children = (UIChildren*)rawChildren;
    if (!children || !UIGlass__HasPointerLight()) return;
    UIMaterialInput input = {x, y, phase, NULL, 0};
    if (phase < 2)
        for (int i = children->count - 1; i >= 0 && !input.captured; --i)
            MaterialInputWalk(children->children[i], &input, 1);
    for (int i = children->count - 1; i >= 0; --i)
        MaterialInputWalk(children->children[i], &input, 0);
}

UIWidget* UIWidget_SetFillGradient(UIWidget* widget, UIColor c1, UIColor c2, int mode) {
    if (!widget) return NULL;
    widget->hasFillGradient = 1;
    widget->fillGrad1 = c1;
    widget->fillGrad2 = c2;
    widget->fillGradMode = mode;
    widget->fillGradStopCount = 2;
    widget->fillGradStops[0] = c1;
    widget->fillGradStops[1] = c2;
    return widget;
}

UIWidget* UIWidget_ClearFillGradient(UIWidget* widget) {
    if (!widget) return NULL;
    widget->hasFillGradient = 0;
    return widget;
}

UIWidget* UIWidget_SetReflection(UIWidget* widget, float heightFrac, float opacity) {
    if (!widget) return NULL;
    widget->reflection = heightFrac < 0.0f ? 0.0f : (heightFrac > 1.0f ? 1.0f : heightFrac);
    widget->reflectionOpacity = opacity < 0.0f ? 0.0f : (opacity > 1.0f ? 1.0f : opacity);
    return widget;
}

UIWidget* UIWidget_SetSheen(UIWidget* widget, float strength) {
    if (!widget) return NULL;
    widget->sheen = strength < 0.0f ? 0.0f : strength;
    return widget;
}

int UIWidget_FadeTo(UIWidget* widget, float to, unsigned durationMs, int ease) {
    if (!widget) return 0;
    return UIAnim_To(&widget->opacity, to, durationMs, (UIEase)ease, NULL, NULL);
}

int UIWidget_FadeFromTo(UIWidget* widget, float from, float to,
                        unsigned durationMs, unsigned delayMs, int ease) {
    if (!widget) return 0;
    return UIAnim_FromTo(&widget->opacity, from, to, durationMs, delayMs,
                         (UIEase)ease, NULL, NULL);
}

UIWidget* UIWidget_SetId(UIWidget* widget, const char* id) {
    if (widget == NULL || id == NULL) {
        return NULL;
    }

    free(widget->id); // free(NULL) is safe
    widget->id = _strdup(id);
    return widget;
}

UIWidget* UIWidget_SetSize(UIWidget* widget, float width, float height) {
    if (widget == NULL) {
        return NULL;
    }

    // Free previous width and height if allocated
    free(widget->width);
    free(widget->height);

    // Allocate or set width
    if (width <= UI_DYNAMIC_SIZE) {
        widget->width = NULL; // Dynamic size
    } else {
        widget->width = malloc(sizeof(float));
        if (widget->width == NULL) {
            UI_ERROR(UI_CAT_WIDGET, "out of memory allocating widget width");
            return NULL;
        }
        *widget->width = width;
    }

    // Allocate or set height
    if (height <= UI_DYNAMIC_SIZE) {
        widget->height = NULL; // Dynamic size
    } else {
        widget->height = malloc(sizeof(float));
        if (widget->height == NULL) {
            UI_ERROR(UI_CAT_WIDGET, "out of memory allocating widget height");
            free(widget->width); // Clean up width allocation
            return NULL;
        }
        *widget->height = height;
    }

    UIWidget_ApplyAspectAndClamp(widget);
    return widget;
}

UIWidget* UIWidget_SetPosition(UIWidget* widget, float x, float y) {
    if (widget == NULL) {
        return NULL;
    }

    widget->x = x;
    widget->y = y;
    return widget;
}

UIWidget* UIWidget_SetZIndex(UIWidget* widget, int z) {
    if (widget == NULL) {
        return NULL;
    }

    widget->z = z;
    return widget;
}

UIWidget* UIWidget_SetVisible(UIWidget* widget, int visible) {
    if (widget == NULL) {
        return NULL;
    }

    widget->visible = visible;
    return widget;
}

UIWidget* UIWidget_SetClipChildren(UIWidget* widget, int enabled) {
    if (widget == NULL) return NULL;
    widget->clipChildren = enabled ? 1 : 0;
    return widget;
}

int UIWidget_GetClipChildren(const UIWidget* widget) {
    return (widget && widget->clipChildren) ? 1 : 0;
}

UIWidget* UIWidget_SetPropagatingEvents(UIWidget* widget, int enabled) {
    if (widget == NULL) return NULL;
    widget->propagatingEvents = enabled ? 1 : 0;
    return widget;
}

int UIWidget_GetPropagatingEvents(const UIWidget* widget) {
    return (widget && widget->propagatingEvents) ? 1 : 0;
}

UIWidget* UIWidget_GetParent(UIWidget* widget) {
    if (widget == NULL) return NULL;
    // The previous check returned NULL when parent->width / height were
    // unset, which rejected legitimate parents with dynamic sizing.
    // Callers that need a concrete size should check width/height
    // themselves.
    return (UIWidget*)widget->parent;
}

UIWidget* UIWidget_SetParent(UIWidget* widget, UIWidget* parent) {
    if (widget == NULL || parent == NULL) {
        return NULL;
    }

    widget->parent = (UIWidgetData)parent;

    // Resolve deferred parent-alignment (targets stored as NULL while the
    // child was built before this container Widget existed).
    if (widget->alignment != NULL) {
        UIAlignment* a = (UIAlignment*)widget->alignment;
        if (a->horizontal.target_widget == NULL)
            a->horizontal.target_widget = parent;
        if (a->vertical.target_widget == NULL)
            a->vertical.target_widget = parent;
        if (widget->width != NULL && widget->height != NULL &&
            parent->width != NULL && parent->height != NULL) {
            UIAlignment_Align(widget);
        }
    }
    return widget;
}

static UIChildren* UIWidget_DirectChildren(UIWidget* widget) {
    if (!widget || !widget->data) return NULL;
    UIWidgetBase* base = (UIWidgetBase*)widget->data;
    if (!base->__widget_type) return NULL;
    const char* t = base->__widget_type;
    if (UIWidget_TypeIs(t, UI_WIDGET_STACK))
        return ((UIStack*)base)->items;
    if (UIWidget_TypeIs(t, UI_WIDGET_GLASS))
        return ((UIGlass*)base)->items;
    if (UIWidget_TypeIs(t, UI_WIDGET_GRID))
        return ((UIGrid*)base)->items;
    if (UIWidget_TypeIs(t, UI_WIDGET_RECTANGLE))
        return (UIChildren*)((UIRectangle*)base)->children;
    if (UIWidget_TypeIs(t, UI_WIDGET_DIALOG))
        return ((UIDialog*)base)->content;
    if (UIWidget_TypeIs(t, UI_WIDGET_TABVIEW))
        return ((UITabView*)base)->panels;
    return NULL;
}

void UIWidget_AdoptChildren(UIWidget* widget) {
    if (!widget || !widget->data) return;

    // Scroll owns a single content widget rather than a UIChildren list.
    UIWidgetBase* base = (UIWidgetBase*)widget->data;
    if (base->__widget_type &&
        UIWidget_TypeIs(base->__widget_type, UI_WIDGET_SCROLL)) {
        UIWidget* content = ((UIScroll*)base)->content;
        if (content) {
            UIWidget_SetParent(content, widget);
            UIWidget_AdoptChildren(content);
        }
        return;
    }

    UIChildren* kids = UIWidget_DirectChildren(widget);
    if (!kids) return;
    for (int i = 0; i < kids->count; i++) {
        UIWidget* child = kids->children[i];
        if (!child) continue;
        UIWidget_SetParent(child, widget);
        // Nested containers may themselves have been sized already; walk down
        // so deeply-nested `anchor:` rules also pick up their parents.
        UIWidget_AdoptChildren(child);
    }
    UIChildren_Relayout(kids);
}

void UIWidget_Destroy(UIWidget* widget) {
    if (!widget) {
        UI_WARN_ONCE("widget-destroy-null", UI_CAT_WIDGET,
                     "UIWidget_Destroy(NULL) — usually a sign of a double-free");
        return;
    }
    UI_TRACK_FREE(UI_CAT_WIDGET);

    if (widget->data) {
        UIWidgetBase* base = (UIWidgetBase*)widget->data;
        const char* t = base->__widget_type;
        if (UIWidget_TypeIs(t, UI_WIDGET_TEXT)) {
            UIText_Destroy((UIText*)base);           // already frees 'base'
        } else if (UIWidget_TypeIs(t, UI_WIDGET_RECTANGLE)) {
            UIRectangle_Destroy((UIRectangle*)base); // already frees 'base'
        } else if (UIWidget_TypeIs(t, UI_WIDGET_BUTTON)) {
            UIButton_Destroy((UIButton*)base);       // already frees 'base'
        } else if (UIWidget_TypeIs(t, UI_WIDGET_IMAGE)) {
            UIImage_Destroy((UIImage*)base);         // already frees 'base'
        } else if (UIWidget_TypeIs(t, UI_WIDGET_MOUSE_AREA)) {
            UIMouseArea_Destroy((UIMouseArea*)base); // already frees 'base'
        } else if (UIWidget_TypeIs(t, UI_WIDGET_CHECKBOX)) {
            UICheckbox_Destroy((UICheckbox*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_SWITCH)) {
            UISwitch_Destroy((UISwitch*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_RADIO)) {
            UIRadio_Destroy((UIRadioButton*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_SLIDER)) {
            UISlider_Destroy((UISlider*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_PROGRESS_BAR)) {
            UIProgressBar_Destroy((UIProgressBar*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_SPINNER)) {
            UISpinner_Destroy((UISpinner*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_TEXTFIELD)) {
            UITextField_Destroy((UITextField*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_TEXTAREA)) {
            UITextArea_Destroy((UITextArea*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_STACK)) {
            UIStack_Destroy((UIStack*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_GLASS)) {
            UIGlass_Destroy((UIGlass*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_DIALOG)) {
            UIDialog_Destroy((UIDialog*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_TABVIEW)) {
            UITabView_Destroy((UITabView*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_SEGMENTED)) {
            UISegmentedControl_Destroy((UISegmentedControl*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_TABBAR)) {
            UITabBar_Destroy((UITabBar*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_NAVBAR)) {
            UINavBar_Destroy((UINavBar*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_GESTURE_AREA)) {
            UIGestureArea_Destroy((UIGestureArea*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_TOOLTIP)) {
            UITooltip_Destroy((UITooltip*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_MENU)) {
            UIMenu_Destroy((UIMenu*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_DROPDOWN)) {
            UIDropdown_Destroy((UIDropdown*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_VIDEO)) {
            UIVideo_Destroy((UIVideo*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_WEBVIEW)) {
            UIWebView_Destroy((UIWebView*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_FILE_DROP)) {
            UIFileDrop_Destroy((UIFileDrop*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_GRID)) {
            // Previously fell through to `free(base)` which kept g->items
            // and every child widget inside it alive. Hits any code path
            // that wraps a UIGrid in a UIWidget (UIListView, custom grid
            // layouts) on destroy.
            UIGrid_Destroy((UIGrid*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_SCROLL)) {
            // Same story as GRID — UIScroll owns content + background;
            // the default path leaked both.
            UIScroll_Destroy((UIScroll*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_SCENE3D)) {
            // into_widget() transfers ownership to the tree; without this
            // case free(base) orphans meshes, textures, and framebuffers.
            UIScene3D_Destroy((UIScene3D*)base);
        } else if (UIWidget_TypeIs(t, UI_WIDGET_CANVAS)) {
            // Same as Scene3D — Canvas owns path/vert buffers + text cache.
            UICanvas_Destroy((UICanvas*)base);
        } else {
            // Unknown type - at least free the base struct so it doesn't leak.
            free(base);
        }
    }

    // Important: do NOT destroy widget->parent. Children don't own the
    // parent - the old code had a recursive free here that caused
    // double-free, and also crashed when 'parent' was uninitialized.

    free(widget->width);     // free(NULL) is safe
    free(widget->height);
    free(widget->id);
    free(widget->alignment);
    // Binding-side state (closures behind callback userdata) dies with the
    // widget. Released after the C object is gone so nothing can call into it.
    UIWidget__ReleaseOwned(widget->data);
    UIWidget__ReleaseOwned(widget);
    free(widget);
}

// ---------------------------------------------------------------------
// Owned userdata registry (language bindings)
// ---------------------------------------------------------------------
// Open hash of owner pointer -> chain of (userdata, freeFn). Owners are widget
// data pointers / UIWidget pointers; only the address is used as the key.

typedef struct UIOwnedNode {
    const void* owner;
    void* userdata;
    UIOwnedFreeFn freeFn;
    struct UIOwnedNode* next;
} UIOwnedNode;

static UIOwnedNode** s_owned = NULL;
static size_t s_ownedCap = 0;     // bucket count (power of two)
static size_t s_ownedCount = 0;

static size_t OwnedSlot(const void* p, size_t cap) {
    uintptr_t h = (uintptr_t)p;
    h ^= h >> 17;
    h *= (uintptr_t)0xed5ad4bbu;
    h ^= h >> 11;
    return (size_t)h & (cap - 1);
}

static void OwnedRehash(size_t newCap) {
    UIOwnedNode** nb = (UIOwnedNode**)calloc(newCap, sizeof(UIOwnedNode*));
    if (!nb) return;
    for (size_t i = 0; i < s_ownedCap; i++) {
        UIOwnedNode* n = s_owned[i];
        while (n) {
            UIOwnedNode* next = n->next;
            const size_t k = OwnedSlot(n->owner, newCap);
            n->next = nb[k];
            nb[k] = n;
            n = next;
        }
    }
    free(s_owned);
    s_owned = nb;
    s_ownedCap = newCap;
}

void UIWidget_AttachOwned(const void* owner, void* userdata, UIOwnedFreeFn freeFn) {
    if (!owner || !freeFn) return;
    if (s_ownedCount + 1 > s_ownedCap) OwnedRehash(s_ownedCap ? s_ownedCap * 2 : 256);
    if (!s_owned) { freeFn(userdata); return; }   // OOM: free now, not leak
    UIOwnedNode* n = (UIOwnedNode*)malloc(sizeof(UIOwnedNode));
    if (!n) { freeFn(userdata); return; }
    n->owner = owner;
    n->userdata = userdata;
    n->freeFn = freeFn;
    const size_t k = OwnedSlot(owner, s_ownedCap);
    n->next = s_owned[k];
    s_owned[k] = n;
    s_ownedCount++;
}

int UIWidget_HasOwned(const void* owner, const void* userdata) {
    if (!owner || !userdata || !s_ownedCount) return 0;
    const UIOwnedNode* node = s_owned[OwnedSlot(owner, s_ownedCap)];
    for (; node; node = node->next) {
        if (node->owner == owner && node->userdata == userdata) return 1;
    }
    return 0;
}

// Released state is parked here and freed by UIWidget_FlushOwned at the top of
// the next frame: a callback may destroy its own widget (e.g. a click handler
// that swaps the tree), so freeing its closure on the spot would pull the code
// out from under the running call.
static UIOwnedNode* s_retired = NULL;

void UIWidget__ReleaseOwned(const void* owner) {
    if (!owner || !s_ownedCount) return;
    UIOwnedNode** link = &s_owned[OwnedSlot(owner, s_ownedCap)];
    while (*link) {
        UIOwnedNode* n = *link;
        if (n->owner != owner) { link = &n->next; continue; }
        *link = n->next;
        s_ownedCount--;
        n->next = s_retired;
        s_retired = n;
    }
}

void UIWidget_FlushOwned(void) {
    // freeFn runs binding code that may destroy more widgets (retiring more
    // nodes) or attach new state; pop one node at a time until empty.
    static int flushing = 0;
    if (flushing) return;
    flushing = 1;
    while (s_retired) {
        UIOwnedNode* n = s_retired;
        s_retired = n->next;
        UIOwnedFreeFn fn = n->freeFn;
        void* ud = n->userdata;
        free(n);
        fn(ud);
    }
    flushing = 0;
}

// ---------------------------------------------------------------------
// Generic focus
// ---------------------------------------------------------------------

static UIWidget* g_focusedWidget = NULL;

// Type-specific blur. Resets internal "focused" mirrors and selection
// state so an unfocused widget doesn't keep behaving like the focused
// one.
static void UIWidget_FocusApply(UIWidget* widget, int focused) {
    if (!widget || !widget->data) return;
    UIWindow*   win  = UIWindow_GetActive();
    SDL_Window* sdlw = win ? win->sdlWindow : NULL;

    UIWidgetBase* b = (UIWidgetBase*)widget->data;
    const char* t = b->__widget_type;
    if (!t) return;   // defensive: a stale/half-freed widget has no type tag

    if (!strcmp(t, UI_WIDGET_TEXTFIELD)) {
        UITextField* tf = (UITextField*)b;
        tf->focused = focused;
        if (!focused) {
            tf->selAnchor      = -1;
            tf->mouseSelecting = 0;
            tf->clickCount     = 0;
        }
        if (sdlw) {
            if (focused) SDL_StartTextInput(sdlw);
            else         SDL_StopTextInput(sdlw);
        }
        return;
    }
    if (!strcmp(t, UI_WIDGET_TEXTAREA)) {
        UITextArea* ta = (UITextArea*)b;
        ta->focused = focused;
        if (!focused) {
            ta->selAnchor      = -1;
            ta->mouseSelecting = 0;
            ta->clickCount     = 0;
        }
        if (sdlw) {
            if (focused) SDL_StartTextInput(sdlw);
            else         SDL_StopTextInput(sdlw);
        }
        return;
    }
    if (!strcmp(t, UI_WIDGET_TEXT)) {
        UIText* tx = (UIText*)b;
        if (!tx->selectable) return;
        tx->focused = focused;
        if (!focused) {
            tx->mouseSelecting = 0;
        }
        return;
    }
    // Other widget types don't carry their own focused mirror today.
    // The generic UIWidget.focused flag is enough; widget-specific
    // visuals can read it via UIWidget_IsFocused.
}

static int UIWidget_ChildrenHave(UIChildren* children, const UIWidget* target);
static int UIWidget_ChildrenHaveData(UIChildren* children, const void* data);
static int UIWidget_SubtreeHasData(UIWidget* w, const void* data);

// Recursively searches a live subtree for the exact widget pointer `target`,
// comparing by identity ONLY. `target` is never dereferenced, so this is safe
// to call with a possibly-freed cached pointer — the tree nodes we walk (`w`)
// are live, but `target` may be a stale address.
static int UIWidget_SubtreeHasData(UIWidget* w, const void* data) {
    if (!w) return 0;
    if (w->data == data) return 1;
    if (!w->data) return 0;
    UIWidgetBase* base = (UIWidgetBase*)w->data;
    const char* t = base->__widget_type;
    if (!t) return 0;
    if (strcmp(t, UI_WIDGET_STACK) == 0)     return UIWidget_ChildrenHaveData(((UIStack*)base)->items, data);
    if (strcmp(t, UI_WIDGET_GLASS) == 0)     return UIWidget_ChildrenHaveData(((UIGlass*)base)->items, data);
    if (strcmp(t, UI_WIDGET_GRID) == 0)      return UIWidget_ChildrenHaveData(((UIGrid*)base)->items, data);
    if (strcmp(t, UI_WIDGET_RECTANGLE) == 0) return UIWidget_ChildrenHaveData((UIChildren*)((UIRectangle*)base)->children, data);
    if (strcmp(t, UI_WIDGET_SCROLL) == 0)    return UIWidget_SubtreeHasData(((UIScroll*)base)->content, data);
    return 0;
}

static int UIWidget_ChildrenHaveData(UIChildren* children, const void* data) {
    if (!children) return 0;
    for (int i = 0; i < children->count; i++)
        if (UIWidget_SubtreeHasData(children->children[i], data)) return 1;
    return 0;
}

static int UIWidget_SubtreeHas(UIWidget* w, const UIWidget* target) {
    if (!w) return 0;
    if (w == target) return 1;
    if (!w->data) return 0;
    UIWidgetBase* base = (UIWidgetBase*)w->data;
    const char* t = base->__widget_type;
    if (!t) return 0;
    if (strcmp(t, UI_WIDGET_STACK) == 0)     return UIWidget_ChildrenHave(((UIStack*)base)->items, target);
    if (strcmp(t, UI_WIDGET_GLASS) == 0)     return UIWidget_ChildrenHave(((UIGlass*)base)->items, target);
    if (strcmp(t, UI_WIDGET_GRID) == 0)      return UIWidget_ChildrenHave(((UIGrid*)base)->items, target);
    if (strcmp(t, UI_WIDGET_RECTANGLE) == 0) return UIWidget_ChildrenHave((UIChildren*)((UIRectangle*)base)->children, target);
    if (strcmp(t, UI_WIDGET_SCROLL) == 0)    return UIWidget_SubtreeHas(((UIScroll*)base)->content, target);
    return 0;
}

static int UIWidget_ChildrenHave(UIChildren* children, const UIWidget* target) {
    if (!children) return 0;
    for (int i = 0; i < children->count; i++)
        if (UIWidget_SubtreeHas(children->children[i], target)) return 1;
    return 0;
}

// Pointer-identity only — `widget` / `data` are not dereferenced (safe with stale
// cached pointers). Walks the active window's live tree.

int UIWidget_IsLive(const UIWidget* widget) {
    if (!widget) return 0;
    UIWindow* win = UIWindow_GetActive();
    if (!win || !win->children) return 0;
    return UIWidget_ChildrenHave(win->children, widget);
}

int UIWidget_IsLiveData(const void* widgetData) {
    if (!widgetData) return 0;
    UIWindow* win = UIWindow_GetActive();
    if (!win || !win->children) return 0;
    return UIWidget_ChildrenHaveData(win->children, widgetData);
}

UIWidget* UIWidget_SetFocus(UIWidget* widget, int focused) {
    focused = focused ? 1 : 0;

    if (!focused) {
        if (!widget) return NULL;
        // Only blur a widget that is still in the live tree. A stale pointer
        // (its subtree was rebuilt out from under us) must not be focus-applied.
        if (!UIWidget_IsLive(widget)) {
            if (g_focusedWidget == widget) g_focusedWidget = NULL;
            return NULL;
        }
        if (widget->focused) {
            widget->focused = 0;
            UIWidget_FocusApply(widget, 0);
        }
        if (g_focusedWidget == widget) g_focusedWidget = NULL;
        return widget;
    }

    if (!widget) return NULL;

    // Refuse to focus a widget that isn't part of the live tree. Hosts that
    // rebuild the tree (e.g. an autocomplete popup) sometimes re-focus a cached
    // pointer freed by the rebuild; storing it would leave g_focusedWidget
    // dangling and crash on the next blur (FocusApply → strcmp on freed memory).
    if (!UIWidget_IsLive(widget)) return NULL;

    // Blur the previous focus owner first so SDL_StopTextInput happens
    // before SDL_StartTextInput on the same window. Guard against a stale
    // previous owner the same way — drop it without dereferencing if it's gone.
    if (g_focusedWidget && g_focusedWidget != widget) {
        if (UIWidget_IsLive(g_focusedWidget)) {
            g_focusedWidget->focused = 0;
            UIWidget_FocusApply(g_focusedWidget, 0);
        }
        g_focusedWidget = NULL;
    }

    widget->focused = 1;
    g_focusedWidget = widget;
    UIWidget_FocusApply(widget, 1);
    return widget;
}

int UIWidget_IsFocused(const UIWidget* widget) {
    return widget ? widget->focused : 0;
}

UIWidget* UIWidget_GetFocused(void) {
    return g_focusedWidget;
}

void UIWidget_ClearFocus(void) {
    if (!g_focusedWidget) return;
    UIWidget* w = g_focusedWidget;
    g_focusedWidget = NULL;
    w->focused = 0;
    UIWidget_FocusApply(w, 0);
}

void UIWidget_InvalidateFocus(void) {
    // Drop the cached focus owner WITHOUT dereferencing it — used when the whole
    // widget tree is replaced (UIApp_SetChildren), since the previously-focused
    // widget is about to be freed and blurring it (FocusApply → strcmp on its
    // type tag) would read freed memory.
    g_focusedWidget = NULL;
}

UIWidget* UIWidget_FindByData(void* data) {
    if (!data) return NULL;
    UIWindow* win = UIWindow_GetActive();
    if (!win || !win->children) return NULL;
    UIChildren* ch = win->children;
    for (int i = 0; i < ch->count; i++) {
        UIWidget* w = ch->children[i];
        if (w && w->data == data) return w;
    }
    return NULL;
}


// ---------------------------------------------------------------------------
// Generic per-widget key-down callback + recursive dispatch.
// ---------------------------------------------------------------------------

void UIWidget_SetOnKeyDown(UIWidget* widget,
                           void (*cb)(void* self, const char* key, int mods, void* userdata),
                           void* userdata) {
    if (!widget) return;
    widget->onKeyDown = cb;
    widget->onKeyDownUserdata = userdata;
}

// Returns a container widget's child collection so the key dispatch can recurse
// into nested widgets (keyboard isn't spatial, so it visits the whole tree).
static UIChildren* KeyContainerChildren(UIWidget* w) {
    // A hidden container hides its subtree from input too (it isn't laid out,
    // so its children sit at stale positions and would steal clicks/focus).
    if (!w || !w->data || !w->visible) return NULL;
    UIWidgetBase* base = (UIWidgetBase*)w->data;
    const char* t = base->__widget_type;
    if (strcmp(t, UI_WIDGET_STACK) == 0)     return ((UIStack*)base)->items;
    if (strcmp(t, UI_WIDGET_GLASS) == 0)     return ((UIGlass*)base)->items;
    if (strcmp(t, UI_WIDGET_GRID) == 0)      return ((UIGrid*)base)->items;
    if (strcmp(t, UI_WIDGET_RECTANGLE) == 0) return (UIChildren*)((UIRectangle*)base)->children;
    return NULL;
}

void UIWidget_DispatchKeyDown(UIChildren* children, const char* key, int mods) {
    if (!children) return;
    for (int i = 0; i < children->count; i++) {
        UIWidget* w = children->children[i];
        if (!w) continue;
        if (w->onKeyDown) {
            w->onKeyDown((void*)w, key, mods, w->onKeyDownUserdata);
        }
        UIChildren* kids = KeyContainerChildren(w);
        if (kids) UIWidget_DispatchKeyDown(kids, key, mods);
    }
}
