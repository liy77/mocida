//! Scrolled content keeps its pixels. When a Scroll only moved what it holds over a plain
//! backdrop, the backing is shifted along and only the uncovered strip and what else changed
//! is painted again.
use super::*;

/// The calls of the content of one Scroll.
#[derive(Clone, Copy)]
pub(super) struct Span {
    id: usize,
    /// Where the content shows, in backing pixels.
    area: Rect,
    /// How far it is scrolled, in logical pixels.
    offset: f32,
    first: usize,
    last: usize,
}

/// Values whose sums and differences stay exact in an `f32` over a page.
fn exact(v: f32) -> bool {
    v.abs() < 16384. && (v * 8.).fract() == 0.
}

/// Whether `b` is `a` moved down by `dy`.
fn moved(a: Rect, b: Rect, dy: f32) -> bool {
    a.x == b.x && a.w == b.w && a.h == b.h && b.y == a.y + dy && exact(a.y) && exact(b.y) && exact(a.h)
}

/// Whether a clip moved along or stayed where it was.
fn carried(a: Rect, b: Rect, dy: f32) -> bool {
    a == b || moved(a, b, dy)
}

impl Op {
    /// Whether `b` draws what this call drew, `dy` backing pixels lower.
    fn shifted(&self, b: &Op, dy: f32, scale: f32) -> bool {
        let masks = Rc::ptr_eq(&self.masks, &b.masks)
            || self.masks.len() == b.masks.len()
                && self.masks.iter().zip(b.masks.iter()).all(|(&(m, r), &(n, s))| r == s && carried(m, n, dy));
        // Whether a rounded mask cuts a shape depends on where the clip crosses it.
        if masks && self.masks.iter().any(|&(_, r)| r > 0.) {
            let clip = match (&self.act, &b.act) {
                (Act::Shape { clip: c, .. }, Act::Shape { clip: d, .. }) => Some((*c, *d)),
                (Act::Blit { r, clip: c, .. }, Act::Blit { r: q, clip: d, .. }) => Some((c.intersection(*r), d.intersection(*q))),
                (Act::Image { r, clip: c, .. }, Act::Image { r: q, clip: d, .. }) => {
                    let px = |r: &Rect| Rect::new(r.x * scale, r.y * scale, r.w * scale, r.h * scale);
                    let at = |r: &Rect| {
                        let p = px(r);
                        Rect::new(p.x.round(), p.y.round(), p.w.round(), p.h.round())
                    };
                    Some((px(c).intersection(at(r)), px(d).intersection(at(q))))
                }
                _ => None,
            };
            let Some((c, d)) = clip else { return false };
            let crossed = |clip: Rect, masks: &[(Rect, f32)]| {
                let mut a = clip;
                for &(m, r) in masks {
                    if [m.x, m.y, m.w, m.h].iter().any(|v| v.fract() != 0.) {
                        return true;
                    }
                    a = a.intersection(m);
                    if r > 0. {
                        let rad = r.min(m.w.min(m.h) * 0.5) + 1.;
                        let hit = |x: f32, y: f32| {
                            let k = Rect::new(x, y, rad, rad).intersection(a);
                            k.w > 0. && k.h > 0.
                        };
                        if hit(m.x, m.y) || hit(m.x + m.w - rad, m.y) || hit(m.x, m.y + m.h - rad) || hit(m.x + m.w - rad, m.y + m.h - rad) {
                            return true;
                        }
                    }
                }
                false
            };
            if crossed(c, &self.masks) != crossed(d, &b.masks) {
                return false;
            }
        }
        masks
            && match (&self.act, &b.act) {
                (Act::Shape { r, clip, ink }, Act::Shape { r: r2, clip: c2, ink: i2 }) => {
                    ink.rotation == 0. && moved(*r, *r2, dy) && carried(*clip, *c2, dy) && ink == i2
                }
                (
                    Act::Image { r, clip, picture, opacity, degrees },
                    Act::Image { r: r2, clip: c2, picture: p2, opacity: o2, degrees: d2 },
                ) => {
                    // Images are stored in logical pixels and painted on the rounded
                    // backing grid. A fractional scale must still reuse that bitmap
                    // when the scroll moves it by a whole number of backing pixels.
                    let at = |r: &Rect| {
                        let (x0, y0) = ((r.x * scale).round(), (r.y * scale).round());
                        Rect::new(x0, y0, ((r.x + r.w) * scale).round() - x0, ((r.y + r.h) * scale).round() - y0)
                    };
                    let carried_px = |a: Rect, b: Rect| {
                        a == b || (a.x == b.x && a.w == b.w && a.h == b.h && b.y == a.y + dy)
                    };
                    *degrees == 0.
                        && degrees == d2
                        && opacity == o2
                        && Rc::ptr_eq(picture, p2)
                        && carried_px(at(r), at(r2))
                        && carried_px(at(clip), at(c2))
                        && at(r2).y == at(r).y + dy
                }
                (
                    Act::Blit { r, clip, data, w, h, opacity },
                    Act::Blit { r: r2, clip: c2, data: d2, w: w2, h: h2, opacity: o2 },
                ) => moved(*r, *r2, dy) && carried(*clip, *c2, dy) && (w, h) == (w2, h2) && opacity == o2 && data == d2,
                _ => false,
            }
    }
    /// Whether this call paints one plain colour over all of `area`.
    fn plain_over(&self, area: Rect) -> bool {
        let Act::Shape { r, clip, ink } = &self.act else { return false };
        let corner = ink.corners.iter().fold(0f32, |m, v| m.max(*v)).max(0.);
        let square = corner == 0. && ink.width == 0. && [r.x, r.y, r.w, r.h].iter().all(|v| v.fract() == 0.);
        let inner = if square { *r } else { r.inset(corner + ink.width + 2.) };
        ink.end.is_none()
            && ink.blur == 0.
            && ink.rotation == 0.
            && ink.sheen == 0.
            && ink.reflection == 0.
            && !ink.screen
            && holds(inner, area)
            && (holds(clip.inset(1.), area) || holds(*clip, area) && [clip.x, clip.y, clip.w, clip.h].iter().all(|v| v.fract() == 0.))
            && self.masks.iter().all(|&(m, radius)| holds(m.inset(radius.max(0.)), area))
    }
    /// Where the call is, in backing pixels.
    fn place(&self, scale: f32) -> Option<Rect> {
        match &self.act {
            Act::Shape { r, .. } | Act::Blit { r, .. } => Some(*r),
            // Images are painted on the rounded backing grid, the same grid `px` uses.
            Act::Image { r, .. } => {
                let (x0, y0) = ((r.x * scale).round(), (r.y * scale).round());
                Some(Rect::new(x0, y0, ((r.x + r.w) * scale).round() - x0, ((r.y + r.h) * scale).round() - y0))
            }
            _ => None,
        }
    }
    fn simple(&self) -> bool {
        matches!(self.act, Act::Shape { .. } | Act::Image { .. } | Act::Blit { .. })
    }
}

impl Frame {
    /// Marks where the content of a Scroll begins. `area` is logical.
    pub(in crate::native::composed) fn scroll_begins(&mut self, id: usize, area: Rect, offset: f32) -> usize {
        let area = self.px(area);
        let first = self.record.ops.len();
        self.record.scrolls.push(Span { id, area, offset, first, last: first });
        self.record.scrolls.len() - 1
    }
    pub(in crate::native::composed) fn scroll_ends(&mut self, span: usize) {
        self.record.scrolls[span].last = self.record.ops.len();
    }
    /// Shifts the pixels of a Scroll that moved. Gives what is left to paint, how many calls
    /// at the start stayed, the area whose pixels moved and how far down they went.
    pub(super) fn shift_scrolled(&mut self) -> Option<(Vec<Rect>, usize, Rect, i32)> {
        let mut note = [0; 4];
        let rec = &self.record;
        if rec.scrolls.len() != 1 || rec.was_scrolls.len() != 1 || !rec.base.is_empty() {
            drop(rec);
            self.record.shift_note = [1, 0, 0, 0];
            return None;
        }
        let (was, now) = (rec.was_scrolls[0], rec.scrolls[0]);
        let area = now.area;
        // Offsets snap to backing pixels. Compare those pixels: dividing a
        // snapped offset back out of an f32 can leave a whole step looking fractional.
        let raw = (was.offset - now.offset) * self.scale;
        let dy = (was.offset * self.scale).round() - (now.offset * self.scale).round();
        if was.id != now.id
            || was.area != area
            || was.first != now.first
            || dy == 0.
            || (raw - dy).abs() > 0.51
            || dy.abs() > area.h * 0.75
            || [area.x, area.y, area.w, area.h].iter().any(|v| v.fract() != 0.)
            || !holds(self.whole_area(), area)
            || area.w <= 0.
            || area.h <= 0.
        {
            note = [2, (raw * 100.).round() as i32, was.first as i32 - now.first as i32, was.last as i32 - now.last as i32];
            drop(rec);
            self.record.shift_note = note;
            return None;
        }
        let (old, new) = (&rec.was, &rec.ops);
        if old.len() < now.first || new.len() < now.first || !old[..now.first].iter().zip(&new[..now.first]).all(|(a, b)| a.same(b)) {
            drop(rec);
            self.record.shift_note[0] = 3;
            return None;
        }
        // What lies over the content is painted again where it is and where it was.
        let (before, after) = (&old[was.last..], &new[now.last..]);
        let mut areas = Vec::new();
        let inside = |r: Rect| r.intersection(area);
        let below = |r: Rect| r.offset(0., dy);
        // Still decorations under the content, such as a neighbour's shadow, stay in place.
        for op in new[..now.first].iter().filter(|op| meets(op.area, area) && !op.plain_over(area)) {
            if !op.simple() {
                drop(rec);
                self.record.shift_note[0] = 4;
                return None;
            }
            add(&mut areas, inside(op.area));
            add(&mut areas, inside(below(op.area)));
        }
        for op in before.iter().chain(after) {
            if !op.simple() && (meets(op.area, area) || op.reads.is_some_and(|(r, _)| meets(r, area))) {
                drop(rec);
                self.record.shift_note[0] = 5;
                return None;
            }
        }
        // Calls after the content outside of it must be as they were.
        let outside = |ops: &[Op]| -> usize { ops.iter().filter(|op| !holds(area, op.area)).count() };
        if outside(before) != outside(after)
            || !before
                .iter()
                .filter(|op| !holds(area, op.area))
                .zip(after.iter().filter(|op| !holds(area, op.area)))
                .all(|(a, b)| a.same(b))
        {
            drop(rec);
            self.record.shift_note[0] = 6;
            return None;
        }
        for op in before.iter().filter(|op| meets(op.area, area)) {
            add(&mut areas, inside(below(op.area)));
        }
        for op in after.iter().filter(|op| meets(op.area, area)) {
            add(&mut areas, inside(op.area));
        }
        let (from, to) = (&old[was.first..was.last], &new[now.first..now.last]);
        if from.iter().chain(to).any(|op| !op.simple() || !holds(area, op.area)) {
            drop(rec);
            self.record.shift_note[0] = 7;
            return None;
        }
        let scale = self.scale;
        let key_of = |r: Rect| [r.x, r.y, r.w, r.h].map(|v| (v * 8.).round() as i32);
        // Calls mostly keep their order, so the index is only built when one does not.
        let mut places: Option<Vec<([i32; 4], usize)>> = None;
        let mut kept = vec![false; from.len()];
        let mut next = 0;
        let mut missed = 0;
        let mut disordered = 0;
        for op in to {
            let found = op.place(scale).and_then(|r| {
                if from.get(next).is_some_and(|old| old.shifted(op, dy, scale)) {
                    return Some(next);
                }
                let places = places.get_or_insert_with(|| {
                    let mut places: Vec<([i32; 4], usize)> =
                        from.iter().enumerate().filter_map(|(i, op)| Some((key_of(below(op.place(scale)?)), i))).collect();
                    places.sort_unstable();
                    places
                });
                let key = key_of(r);
                let at = places.partition_point(|&p| p < (key, next));
                places[at..].iter().take_while(|p| p.0 == key).map(|p| p.1).find(|&i| !kept[i] && from[i].shifted(op, dy, scale))
            });
            match found {
                Some(i) => {
                    kept[i] = true;
                    next = i + 1;
                }
                None => {
                    missed += 1;
                    if cfg!(test) && from.iter().enumerate().any(|(i, old)| !kept[i] && old.shifted(op, dy, scale)) {
                        disordered += 1;
                    }
                    add(&mut areas, op.area);
                }
            }
        }
        note = [0, missed, disordered, to.len() as i32];
        for (gone, _) in from.iter().zip(&kept).filter(|(_, kept)| !**kept) {
            add(&mut areas, inside(below(gone.area)));
        }
        let strip = if dy < 0. {
            Rect::new(area.x, area.y + area.h + dy, area.w, -dy)
        } else {
            Rect::new(area.x, area.y, area.w, dy)
        };
        add(&mut areas, strip);
        let size: f32 = areas.iter().map(|a| a.w * a.h).sum();
        if size > area.w * area.h * 0.7 {
            note[0] = 8;
            drop(rec);
            self.record.shift_note = note;
            return None;
        }
        let (x0, w) = (area.x as usize, area.w as usize);
        let (y0, h) = (area.y as usize, area.h as usize);
        let step = dy.abs() as usize;
        let width = self.width;
        if w == width {
            let (src, dst) = if dy < 0. { (y0 + step, y0) } else { (y0, y0 + step) };
            self.pixels.copy_within(src * width..(src + h - step) * width, dst * width);
        } else {
            let mut copy = |src: usize, dst: usize| {
                let at = src * width + x0;
                self.pixels.copy_within(at..at + w, dst * width + x0);
            };
            if dy < 0. {
                (y0..y0 + h - step).for_each(|j| copy(j + step, j));
            } else {
                (y0 + step..y0 + h).rev().for_each(|j| copy(j - step, j));
            }
        }
        self.record.shift_note = note;
        self.record.clean.clear();
        Some((areas, now.first, area, dy as i32))
    }
    /// The one colour that lies under all of `area`, a logical rect, when nothing else does.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn plain_ground(&self, area: Rect) -> Option<u32> {
        let area = self.px(area);
        if !self.record.base.is_empty() || !holds(self.whole_area(), area) {
            return None;
        }
        let mut ground = self.record.background;
        for op in self.record.ops.iter().filter(|op| meets(op.area, area)) {
            let Act::Shape { ink, .. } = &op.act else { return None };
            if !op.plain_over(area) || ink.fill >> 24 != 255 || ink.opacity < 1. {
                return None;
            }
            ground = ink.fill;
        }
        (ground == 0 || ground >> 24 == 255).then_some(ground)
    }
    /// How many calls and labels the frame holds so far.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn mark(&self) -> (usize, usize) {
        (self.record.ops.len(), self.labels.len())
    }
    /// Whether anything drawn since `mark` lies over `area`, a logical rect.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn covered_since(&self, calls: usize, labels: usize, area: Rect) -> bool {
        let px = self.px(area);
        self.record.ops.iter().skip(calls).any(|op| meets(op.area, px) || op.reads.is_some_and(|(r, _)| meets(r, px)))
            || self.labels.iter().skip(labels).any(|l| l.under(area))
            || self.has_sprites()
    }
    /// Records where browser layer `layer` goes, without its pixels yet.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn layer_placeholder(&mut self, layer: usize, r: Rect, clip: Rect, pixels: &[u32], w: usize, h: usize, opacity: f32) {
        let (r, clip) = (self.px(r), self.px(clip));
        let at = self.record.ops.len();
        // A frame drawn at once cannot lift, so it draws the pixels now.
        let data = if self.record.direct && !self.lifted_at_once() { Rc::new(pixels.to_vec()) } else { Rc::default() };
        self.put(Act::Blit { r, clip, data, w, h, opacity }, r.intersection(clip));
        if self.record.ops.len() == at + 1 {
            self.record.layers.push((layer, at));
        }
    }
    /// Gives a layer that stays in the backing its pixels. True when they were missing.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn fill_layer(&mut self, at: usize, pixels: &[u32]) -> bool {
        match &mut self.record.ops[at].act {
            Act::Blit { data, .. } if data.is_empty() => {
                *data = Rc::new(pixels.to_vec());
                true
            }
            _ => false,
        }
    }
    /// A frame drawn at once drew the empty places of layers; draw it again with their pixels.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn redraw_filled(&mut self) {
        if self.record.direct {
            let masks = std::mem::take(&mut self.masks);
            self.replay(None);
            self.masks = masks;
        }
    }
    /// Takes out the calls of the layers nothing lies over, so the browser can show them itself.
    /// Gives each layer with the call that still needs its pixels, or what of a lifted one shows.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn lift_layers(&mut self) -> Vec<(usize, Result<Rect, usize>)> {
        let layers = std::mem::take(&mut self.record.layers);
        let ops = &self.record.ops;
        let direct = self.record.direct && !self.lifted_at_once();
        let free: Vec<bool> = layers
            .iter()
            .map(|&(_, at)| {
                let op = &ops[at];
                op.masks.iter().all(|&(m, r)| r == 0. && [m.x, m.y, m.w, m.h].iter().all(|v| v.fract() == 0.))
                    && !ops[at + 1..].iter().any(|o| meets(o.area, op.area) || o.reads.is_some_and(|(r, _)| meets(r, op.area)))
            })
            .collect();
        // The next frame may lift what this one drew at once.
        if direct && !full_only() && free.contains(&true) {
            self.record.stale = true;
        }
        let free = free.into_iter().map(|f| f && !direct);
        let mut out = Vec::with_capacity(layers.len());
        let mut removed = 0;
        for ((layer, at), free) in layers.into_iter().zip(free) {
            let at = at - removed;
            if free {
                let op = self.record.ops.remove(at);
                for span in &mut self.record.scrolls {
                    span.first -= usize::from(span.first > at);
                    span.last -= usize::from(span.last > at);
                }
                removed += 1;
                let mut shown = match &op.act {
                    Act::Blit { r, clip, .. } => r.intersection(*clip),
                    _ => op.area,
                };
                for &(m, _) in op.masks.iter() {
                    shown = shown.intersection(m);
                }
                let k = self.scale;
                out.push((layer, Ok(Rect::new(shown.x / k, shown.y / k, shown.w / k, shown.h / k))));
            } else {
                out.push((layer, Err(at)));
            }
        }
        out
    }
}
