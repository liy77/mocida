/* Appearance-only layer. Do not intercept focus/keyboard/mouse dispatch,
 * native value changes, IME, accessibility or WM_GETOBJECT. */
static int styled(const NativeHost *h) {
    return h->paint && !h->highContrast;
}

static RECT inset(RECT r, int x, int y) {
    r.left += x; r.right -= x;
    r.top += y; r.bottom -= y;
    return r;
}

static uint32_t glass_tone(uint32_t base, uint32_t shade, unsigned weight) {
    unsigned a = 256 - weight;
    return ((((base & 0xff00ff) * a + (shade & 0xff00ff) * weight) >> 8) & 0xff00ff)
         | ((((base & 0xff00) * a + (shade & 0xff00) * weight) >> 8) & 0xff00);
}

/* Reuse the antialiased atlas for the rim and inner reflections. Keep
 * the native HWND, hit testing and high contrast rendering intact. */
static void glass_face(NativeHost *h, HDC dc, RECT box, int radius, uint32_t fill) {
    const int step = max(1, pixels(h, 1));
    const int depth = min(3, min(box.right - box.left, box.bottom - box.top) / (3 * step));
    const unsigned light[] = {102, 37, 16};
    for (int i = 0; i < depth; ++i) {
        mocida_win_round_fill(h->paint, dc, box, radius, glass_tone(fill, 0xf4fbff, light[i]));
        box = inset(box, step, step);
        radius = max(0, radius - step);
        if (i == 0) {
            RECT lower = box;
            lower.top -= step / 2;
            lower.bottom += step;
            mocida_win_round_fill(h->paint, dc, lower, radius, glass_tone(fill, 0x204775, 65));
        }
    }
    mocida_win_round_fill(h->paint, dc, box, radius, fill);
}

static void outline(NativeHost *h, HDC dc, RECT box, int radius, int stroke,
                    uint32_t edge, uint32_t fill) {
    if (stroke > 0) {
        mocida_win_round_fill(h->paint, dc, box, radius, edge);
        box = inset(box, stroke, stroke);
        radius -= stroke;
    }
    glass_face(h, dc, box, radius, fill);
}

static void face_label(NativeItem *item, HDC dc, RECT box,
                       DWORD alignment, uint32_t fg) {
    if (!item->label || box.right <= box.left || box.bottom <= box.top) return;
    HGDIOBJ previous = item->font ? SelectObject(dc, item->font) : NULL;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, mocida_win_color(fg));
    DrawTextW(dc, item->label, -1, &box,
              alignment | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
}

static void paint_segment(NativeItem *item, HWND child, HDC dc) {
    NativeHost *h = item->host;
    UIAppearancePalette p = h->palette;
    RECT box;
    if (!GetClientRect(child, &box) || IsRectEmpty(&box)) return;
    int saved = SaveDC(dc);
    if (!saved) return;
    IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
    paint_backdrop(h, dc, child);
    const int index = GetDlgCtrlID(child) - FIRST_SEGMENT_ID;
    const int count = h->info[item->index].itemCount;
    const int radius = min(box.bottom / 2, pixels(h, 12));
    RECT track = box;
    if (index > 0) track.left -= radius;
    if (index + 1 < count) track.right += radius;
    mocida_win_round_fill(h->paint, dc, track, radius, p.track);
    const int active = SendMessageW(child, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const int pressed = SendMessageW(child, BM_GETSTATE, 0, 0) & BST_PUSHED;
    const int pad = pixels(h, 3);
    if (GetFocus() == child) mocida_win_round_fill(h->paint, dc, box, radius, p.focus);
    if (active || pressed || GetFocus() == child)
        glass_face(h, dc, inset(box, pad, pad), radius,
                   pressed ? p.accentPressed : active ? p.accent : p.track);
    wchar_t label[1024];
    if (GetWindowTextW(child, label, 1024)) {
        if (item->font) SelectObject(dc, item->font);
        SetTextColor(dc, mocida_win_color(active || pressed ? p.onAccent : p.ink));
        SetBkMode(dc, TRANSPARENT);
        box = inset(box, pad, 0);
        DrawTextW(dc, label, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_HIDEPREFIX);
    }
    RestoreDC(dc, saved);
}

static void paint_control(NativeItem *item, HDC dc) {
    NativeHost *h = item->host;
    HWND child = item->hwnd;
    const UINativeControl *c = &h->view->controls[item->index];
    RECT box;
    GetClientRect(child, &box);
    const int w = box.right, height = box.bottom;
    if (w <= 0 || height <= 0) return;
    int saved = SaveDC(dc);
    if (!saved) return;
    /* A stock button can inherit a parent-sized DC. The backdrop uses
     * window coordinates, so clip it before painting in child coordinates. */
    IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
    paint_backdrop(h, dc, child);
    UIAppearancePalette p = h->palette;
    BOOL enabled = IsWindowEnabled(child);
    BOOL focused = enabled && GetFocus() == child;
    const int focus = pixels(h, UI_APPEARANCE_FOCUS_WIDTH);
    const int radius = pixels(h, UI_APPEARANCE_CONTROL_RADIUS);
    const int gap = pixels(h, UI_APPEARANCE_INPUT_INSET);
    const int tip = pixels(h, UI_APPEARANCE_SLIDER_THUMB);
    const int hairline = pixels(h, 1) > 0 ? pixels(h, 1) : 1;
    if (mocida_native_is_tabs(c->kind)) {
        const int count = (int)SendMessageW(child, TCM_GETITEMCOUNT, 0, 0);
        const int selected = (int)SendMessageW(child, TCM_GETCURSEL, 0, 0);
        glass_face(h, dc, box, radius, glass_tone(p.paper, p.track, 65));
        for (int i = 0; i < count; ++i) {
            RECT tab;
            wchar_t text[1024];
            TCITEMW label = {0};
            label.mask = TCIF_TEXT;
            label.pszText = text;
            label.cchTextMax = 1024;
            if (!SendMessageW(child, TCM_GETITEMRECT, i, (LPARAM)&tab) ||
                !SendMessageW(child, TCM_GETITEMW, i, (LPARAM)&label)) continue;
            tab.top = pixels(h, 3);
            tab.bottom = height - tab.top;
            if (i == selected) {
                if (focused) outline(h,dc,tab,radius,focus,p.focus,p.accent);
                else glass_face(h,dc,tab,radius,p.accent);
            }
            if (item->font) SelectObject(dc, item->font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, mocida_win_color(i == selected ? p.onAccent : p.ink));
            DrawTextW(dc, text, -1, &tab, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    } else if (c->kind == UI_NATIVE_RADIO && (c->maximum & UI_NATIVE_RADIO_LINK)) {
        BOOL selected = SendMessageW(child,BM_GETCHECK,0,0) == BST_CHECKED;
        uint32_t base = selected ? p.accent : glass_tone(p.paper,p.track,item->hover ? 92 : 48);
        if (focused) outline(h,dc,box,radius,focus,p.focus,base);
        else glass_face(h,dc,box,radius,base);
        face_label(item, dc, box, DT_CENTER, selected ? p.onAccent : p.ink);
    } else if (c->kind == UI_NATIVE_BUTTON) {
        UINT state = (UINT)SendMessageW(child, BM_GETSTATE, 0, 0);
        uint32_t fill = !enabled ? p.disabledBackground : (state & BST_PUSHED) ? p.accentPressed :
                        item->hover ? p.accentHover : p.accent;
        uint32_t text = enabled ? p.onAccent : p.disabledText;
        int parent = h->info ? h->info[item->index].parent : -1;
        if (enabled && parent >= 0 && h->view->controls[parent].kind == UI_NATIVE_POPUP &&
            !item->hover && !(state & BST_PUSHED) && !focused) {
            fill = (h->view->flags & UI_NATIVE_DARK) ? 0x344967 : 0xf0f6ff;
            text = p.ink;
        }
        if (focused) {
            mocida_win_round_fill(h->paint, dc, box, radius, p.focus);
            box = inset(box, focus, focus);
        }
        glass_face(h, dc, box, focused ? max(0, radius - focus) : radius, fill);
        face_label(item, dc, inset(box, gap, 0), DT_CENTER, text);
    } else if (c->kind == UI_NATIVE_TOGGLE) {
        const BOOL on = SendMessageW(child, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int sw = min(w, pixels(h, UI_APPEARANCE_SWITCH_WIDTH));
        const int sh = min(height, pixels(h, UI_APPEARANCE_SWITCH_HEIGHT));
        const int padding = pixels(h, UI_APPEARANCE_SWITCH_INSET);
        RECT track = {w - sw, (height - sh) / 2, w, (height - sh) / 2 + sh};
        UINT state = (UINT)SendMessageW(child, BM_GETSTATE, 0, 0);
        uint32_t fill = !enabled ? p.disabledBackground : !on ? p.switchOff :
                        (state & BST_PUSHED) ? p.accentPressed : item->hover ? p.accentHover : p.accent;
        if (focused) {
            outline(h, dc, track, sh / 2, focus, p.focus, p.paper);
            glass_face(h, dc, inset(track, focus + hairline, focus + hairline),
                                  sh / 2 - focus - hairline, fill);
        } else {
            glass_face(h, dc, track, sh / 2, fill);
        }
        int d = sh - 2 * padding;
        if (d > sw - 2 * padding) d = sw - 2 * padding;
        if (d > 0) {
            int x = on ? track.right - padding - d : track.left + padding;
            RECT thumb = {x, track.top + padding, x + d, track.top + padding + d};
            glass_face(h, dc, thumb, d / 2, enabled ? p.knob : p.disabledText);
        }
        box.right = track.left - gap;
        face_label(item, dc, box, DT_LEFT, enabled ? p.ink : p.disabledText);
    } else if (c->kind == UI_NATIVE_PROGRESS) {
        const double fraction = ((double)c->value - c->minimum) / ((double)c->maximum - c->minimum);
        const int filled = fraction >= 1.0 ? w : fraction > 0.0 ? (int)(w * fraction + 0.5) : 0;
        mocida_win_round_fill(h->paint, dc, box, height / 2, p.track);
        if (filled > 0) {
            box.right = filled;
            glass_face(h, dc, box, height / 2, p.accent);
        }
    } else if (c->kind == UI_NATIVE_RADIO) {
        const BOOL on = SendMessageW(child, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int side = min(min(w, height), pixels(h, 24));
        const int top = (height - side) / 2;
        RECT dot = {0, top, side, top + side};
        outline(h, dc, dot, side / 2, focused ? focus : hairline, focused ? p.focus : p.border,
                !enabled ? p.disabledBackground : on ? p.accent : p.surface);
        if (on) mocida_win_round_fill(h->paint, dc, inset(dot, side / 4, side / 4),
                                      side / 4, enabled ? p.onAccent : p.disabledText);
        box.left = side + gap;
        face_label(item, dc, box, DT_LEFT, enabled ? p.ink : p.disabledText);
    } else if (c->kind == UI_NATIVE_CHECKBOX) {
        const int side = min(min(w, height), pixels(h, 24));
        const int top = (height - side) / 2;
        RECT mark = {0, top, side, top + side};
        const BOOL on = SendMessageW(child, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int stroke = focused ? focus : hairline;
        uint32_t fill = !enabled ? p.disabledBackground : on ? p.accent : p.surface;
        outline(h, dc, mark, pixels(h, 6), stroke, focused ? p.focus : p.border, fill);
        if (on && side >= 8) {
            HGDIOBJ previous = SelectObject(dc, GetStockObject(DC_PEN));
            SetDCPenColor(dc, mocida_win_color(enabled ? p.onAccent : p.disabledText));
            for (int shift = 0; shift < pixels(h, 2); ++shift) {
                MoveToEx(dc, side / 4, top + side / 2 + shift, NULL);
                LineTo(dc, side * 2 / 5, top + side * 2 / 3 + shift);
                LineTo(dc, side * 3 / 4, top + side / 3 + shift);
            }
            if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        }
        box.left = side + pixels(h, 8);
        face_label(item, dc, box, DT_LEFT, enabled ? p.ink : p.disabledText);
    } else if (c->kind == UI_NATIVE_SLIDER) {
        RECT channel = {0}, thumb = {0};
        SendMessageW(child, TBM_GETCHANNELRECT, 0, (LPARAM)&channel);
        SendMessageW(child, TBM_GETTHUMBRECT, 0, (LPARAM)&thumb);
        int x = (thumb.left + thumb.right) / 2;
        int y = height / 2;
        const int trackH = pixels(h, UI_APPEARANCE_SLIDER_TRACK);
        if (channel.left < 0 || channel.right > w || channel.right <= channel.left) {
            channel.left = 0;
            channel.right = w;
        }
        RECT track = {channel.left, y - trackH / 2, channel.right, y - trackH / 2 + trackH};
        mocida_win_round_fill(h->paint, dc, track, trackH / 2, p.track);
        if (enabled && x > track.left) {
            RECT active = track;
            active.right = min(x, track.right);
            mocida_win_round_fill(h->paint, dc, active, trackH / 2, p.accent);
        }
        x = max(0, min(w, x));
        RECT dot = {x - tip / 2, y - tip / 2, x - tip / 2 + tip, y - tip / 2 + tip};
        if (focused) {
            mocida_win_round_fill(h->paint, dc, inset(dot, -focus, -focus), tip / 2 + focus, p.focus);
        }
        outline(h, dc, dot, tip / 2, hairline, p.border, enabled ? p.knob : p.disabledBackground);
    }
    RestoreDC(dc, saved);
}

/* The system trackbar invalidates only its own thumb. The themed knob,
 * ring and filled range extend beyond that rectangle. Render the complete
 * control in one blit, including the paper under the previous position. */
static void paint_slider_frame(NativeItem *item, HDC dc) {
    RECT r;
    if (!GetClientRect(item->hwnd, &r) || IsRectEmpty(&r)) return;
    HDC buffer = CreateCompatibleDC(dc);
    HBITMAP bitmap = buffer ? CreateCompatibleBitmap(dc, r.right, r.bottom) : NULL;
    HGDIOBJ previous = bitmap ? SelectObject(buffer, bitmap) : NULL;
    if (previous && previous != HGDI_ERROR) {
        paint_control(item, buffer);
        BitBlt(dc, 0, 0, r.right, r.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, previous);
    } else paint_control(item, dc);
    if (bitmap) DeleteObject(bitmap);
    if (buffer) DeleteDC(buffer);
}

static void edit_outer(NativeItem *item, HDC dc, int exclude_client) {
    NativeHost *h = item->host;
    RECT outer, client;
    POINT origin = {0, 0}, offset = {0, 0};
    if (!GetWindowRect(item->hwnd, &outer) || !GetClientRect(item->hwnd, &client) ||
        !ClientToScreen(item->hwnd, &origin) || !ClientToScreen(h->window, &offset)) return;
    offset.x -= outer.left;
    offset.y -= outer.top;
    OffsetRect(&client, origin.x - outer.left, origin.y - outer.top);
    OffsetRect(&outer, -outer.left, -outer.top);
    int saved = SaveDC(dc);
    if (!saved) return;
    IntersectClipRect(dc, outer.left, outer.top, outer.right, outer.bottom);
    if (exclude_client)
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
    if (h->view->controls[item->index].kind == UI_NATIVE_TEXTAREA) {
        /* Preserve the system scrollbars and their original hit rectangles. */
        for (int axis = 0; axis < 2; ++axis) {
            SCROLLBARINFO bar = {sizeof(bar)};
            if (GetScrollBarInfo(item->hwnd, axis ? OBJID_VSCROLL : OBJID_HSCROLL, &bar) &&
                !(bar.rgstate[0] & STATE_SYSTEM_INVISIBLE)) {
                POINT originScreen = {0,0};
                ClientToScreen(h->window,&originScreen);
                OffsetRect(&bar.rcScrollBar,offset.x-originScreen.x,offset.y-originScreen.y);
                ExcludeClipRect(dc,bar.rcScrollBar.left,bar.rcScrollBar.top,bar.rcScrollBar.right,bar.rcScrollBar.bottom);
            }
        }
    }
    if (composed_view(h)) {
        HBRUSH under = composed_under_brush(h, item, 1);
        if (under) {
            SetBrushOrgEx(dc, 0, 0, NULL);
            FillRect(dc, &outer, under);
        }
        RestoreDC(dc, saved);
        return;
    }
    paint_backdrop_at(h, dc, offset);
    BOOL enabled = IsWindowEnabled(item->hwnd);
    BOOL focused = enabled && GetFocus() == item->hwnd;
    UIAppearancePalette p = h->palette;
    HBRUSH glass = enabled ? pane_brush(item,dc,outer.right,outer.bottom) : NULL;
    if (glass) {
        SetBrushOrgEx(dc,0,0,NULL);
        FillRect(dc,&outer,glass);
    } else outline(h, dc, outer, pixels(h, UI_APPEARANCE_CONTROL_RADIUS),
            pixels(h, focused ? UI_APPEARANCE_FOCUS_WIDTH : 1),
            focused ? p.focus : p.border, enabled ? p.surface : p.disabledBackground);
    RestoreDC(dc, saved);
}

static LRESULT CALLBACK themed_control(HWND w, UINT msg, WPARAM wp, LPARAM lp,
                                       UINT_PTR id, DWORD_PTR user) {
    NativeItem *item = (NativeItem *)user;
    NativeHost *h = item->host;
    const int kind = h->view->controls[item->index].kind;
    const int multi = kind == UI_NATIVE_TEXTAREA;
    int edit = kind == UI_NATIVE_INPUT || multi;
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(w, themed_control, id);
        return DefSubclassProc(w, msg, wp, lp);
    }
    if (!styled(h)) return DefSubclassProc(w, msg, wp, lp);

    if (!edit) {
        switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
            if (wp) paint_control(item, (HDC)wp);
            else {
                PAINTSTRUCT ps;
                if (h->view->controls[item->index].kind == UI_NATIVE_SLIDER)
                    InvalidateRect(w, NULL, FALSE);
                HDC dc = BeginPaint(w, &ps);
                if (dc && h->view->controls[item->index].kind == UI_NATIVE_SLIDER)
                    paint_slider_frame(item, dc);
                else if (dc) paint_control(item, dc);
                EndPaint(w, &ps);
            }
            return 0;
        case WM_PRINT:
            if (!(lp & PRF_CLIENT) || ((lp & PRF_CHECKVISIBLE) && !IsWindowVisible(w))) return 0;
            /* The paint is in child coordinates for both print messages. */
            /* fall through */
        case WM_PRINTCLIENT:
            if (wp) paint_control(item, (HDC)wp);
            return 0;
        case WM_MOUSEMOVE:
            if (!item->hover) {
                TRACKMOUSEEVENT watch = {sizeof(watch), TME_LEAVE, w, 0};
                if (TrackMouseEvent(&watch)) item->hover = 1;
                InvalidateRect(w, NULL, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            item->hover = 0;
            InvalidateRect(w, NULL, FALSE);
            break;
        }
    } else {
        switch (msg) {
        case WM_NCCALCSIZE: {
            /* Keep a true EDIT client for text/IME; the padded non-client
             * shell owns only style, independent of native input logic. */
            RECT *rect = wp ? &((NCCALCSIZE_PARAMS *)lp)->rgrc[0] : (RECT *)lp;
            if (multi) DefSubclassProc(w, msg, wp, lp);
            const int width = rect->right - rect->left, height = rect->bottom - rect->top;
            int x = min(pixels(h, UI_APPEARANCE_INPUT_INSET), (width - 1) / 2);
            int y = min((height - 1) / 2, (height - item->fontPx - pixels(h, 2)) / 2);
            if (multi) y = min(y, pixels(h, 7));
            if (x > 0) { rect->left += x; rect->right -= x; }
            if (y > 0) { rect->top += y; rect->bottom -= y; }
            return 0;
        }
        case WM_NCPAINT: {
            if (multi) DefSubclassProc(w, msg, wp, lp);
            HDC dc = GetWindowDC(w);
            if (dc) {
                edit_outer(item, dc, 1);
                ReleaseDC(w, dc);
            }
            return 0;
        }
        case WM_NCHITTEST: {
            /* The entire outlined field still focuses the real editor. */
            LRESULT hit = DefSubclassProc(w, msg, wp, lp);
            return multi || hit == HTNOWHERE ? hit : HTCLIENT;
        }
        case WM_PRINT: {
            if (!wp || ((lp & PRF_CHECKVISIBLE) && !IsWindowVisible(w))) return 0;
            HDC dc = (HDC)wp;
            if (lp & PRF_NONCLIENT) edit_outer(item, dc, 1);
            if (lp & PRF_CLIENT) {
                POINT pos = {0, 0};
                RECT outer, client;
                if (GetWindowRect(w, &outer) && ClientToScreen(w, &pos) && GetClientRect(w, &client)) {
                    int saved = SaveDC(dc);
                    if (saved) {
                        OffsetViewportOrgEx(dc, pos.x - outer.left, pos.y - outer.top, NULL);
                        IntersectClipRect(dc, client.left, client.top, client.right, client.bottom);
                        DefSubclassProc(w, WM_PRINTCLIENT, wp, PRF_CLIENT | PRF_ERASEBKGND);
                        RestoreDC(dc, saved);
                    }
                }
            }
            return 0;
        }
        }
    }

    LRESULT result = DefSubclassProc(w, msg, wp, lp);
    switch (msg) {
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
        if (edit) RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
        else InvalidateRect(w, NULL, FALSE);
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
    case WM_KEYUP:
    case WM_KEYDOWN:
    case WM_SETTEXT:
    case BM_SETSTATE:
    case BM_SETCHECK:
    case TCM_SETCURSEL:
    case TCM_SETCURFOCUS:
    case TBM_SETPOS:
        if (!edit) InvalidateRect(w, NULL, FALSE);
        break;
    }
    return result;
}
