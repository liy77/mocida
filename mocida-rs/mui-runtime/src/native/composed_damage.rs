//! Repaints only what changed. A frame records its drawing calls, finds the ones that differ
//! from the frame before and runs, inside those areas, every call that touches them. The rest
//! of the backing keeps its pixels.
//!
//! Glass reads what is painted behind it. When that changed, the area grows to hold all of what
//! it reads, and the glass changes as far as light travels in it. Glass over pixels that did not
//! change keeps its own. Colours that depend on the pixels use the last value read there; when it
//! turns out wrong, `finish` asks for another frame. A frame that cannot use this (the first
//! one, another size, a colour never read before) draws at once, as `direct`.
use super::liquid::Optics;
use super::*;
use std::hash::{Hash, Hasher};
#[path = "composed_scroll.rs"]
mod scroll;

pub(in crate::native::composed) type Read = fn(&Frame, Rect, bool) -> u32;
/// Changed areas kept apart; more than this are joined.
const AREAS: usize = 32;

/// A drawing call. Rects are in backing pixels, except those of `Image`.
pub(super) enum Act {
    Shape { r: Rect, clip: Rect, ink: Ink },
    Image { r: Rect, clip: Rect, picture: Rc<Picture>, opacity: f32, degrees: f32 },
    Blit { r: Rect, clip: Rect, data: Rc<Vec<u32>>, w: usize, h: usize, opacity: f32 },
    Liquid { optics: Box<Optics>, behind: Vec<Label>, slot: usize },
    Film { film: Box<Film>, behind: Vec<Label>, slot: usize },
    Backdrop { bands: Vec<Rect>, slot: usize },
    Fade { r: Rect, top: f32, bottom: f32, slot: usize },
    Probe { r: Rect, dark: bool, read: Read, used: u32 },
    /// Labels that something drawn later lies over.
    Words { labels: Vec<Label>, area: Rect },
}
pub(super) struct Op {
    act: Act,
    masks: Rc<Vec<(Rect, f32)>>,
    /// Every pixel the call may write, in whole backing pixels.
    area: Rect,
    /// What the call reads: a change there changes its result, up to this many pixels away.
    reads: Option<(Rect, f32)>,
}
fn alike(a: &[Label], b: &[Label]) -> bool {
    a.len() == b.len() && a.iter().zip(b).all(|(a, b)| a.alike(b))
}
impl Op {
    fn same(&self, b: &Op) -> bool {
        if !(Rc::ptr_eq(&self.masks, &b.masks) || self.masks == b.masks) {
            return false;
        }
        match (&self.act, &b.act) {
            (Act::Shape { r, clip, ink }, Act::Shape { r: r2, clip: c2, ink: i2 }) => r == r2 && clip == c2 && ink == i2,
            (
                Act::Image { r, clip, picture, opacity, degrees },
                Act::Image { r: r2, clip: c2, picture: p2, opacity: o2, degrees: d2 },
            ) => r == r2 && clip == c2 && Rc::ptr_eq(picture, p2) && opacity == o2 && degrees == d2,
            (
                Act::Blit { r, clip, data, w, h, opacity },
                Act::Blit { r: r2, clip: c2, data: d2, w: w2, h: h2, opacity: o2 },
            ) => r == r2 && clip == c2 && (w, h) == (w2, h2) && opacity == o2 && data == d2,
            (Act::Liquid { optics, behind, .. }, Act::Liquid { optics: o2, behind: b2, .. }) => {
                (optics == o2 || (behind.is_empty() && optics.serves(o2))) && alike(behind, b2)
            }
            (Act::Film { film, behind, .. }, Act::Film { film: f2, behind: b2, .. }) => film == f2 && alike(behind, b2),
            (Act::Backdrop { bands, .. }, Act::Backdrop { bands: b2, .. }) => bands == b2,
            (Act::Words { labels, area }, Act::Words { labels: l2, area: a2 }) => area == a2 && alike(labels, l2),
            (Act::Fade { r, top, bottom, .. }, Act::Fade { r: r2, top: t2, bottom: b2, .. }) => {
                r == r2 && top == t2 && bottom == b2
            }
            (Act::Probe { r, dark, read, .. }, Act::Probe { r: r2, dark: d2, read: f2, .. }) => {
                ink_key(*r, *dark, *read) == ink_key(*r2, *d2, *f2)
            }
            _ => false,
        }
    }
    fn sign(&self) -> u64 {
        let mut h = std::collections::hash_map::DefaultHasher::new();
        std::mem::discriminant(&self.act).hash(&mut h);
        bits(self.area).hash(&mut h);
        if let Act::Shape { ink, .. } = &self.act {
            ink.fill.hash(&mut h);
        }
        h.finish()
    }
}
fn bits(r: Rect) -> [u32; 4] {
    [r.x, r.y, r.w, r.h].map(f32::to_bits)
}
fn ink_key(r: Rect, dark: bool, read: Read) -> ([u32; 4], bool, usize) {
    (bits(r), dark, read as usize)
}
fn meets(a: Rect, b: Rect) -> bool {
    a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h
}
fn holds(a: Rect, b: Rect) -> bool {
    a.x <= b.x && a.y <= b.y && a.x + a.w >= b.x + b.w && a.y + a.h >= b.y + b.h
}
fn join(a: Rect, b: Rect) -> Rect {
    let (x, y) = (a.x.min(b.x), a.y.min(b.y));
    Rect::new(x, y, (a.x + a.w).max(b.x + b.w) - x, (a.y + a.h).max(b.y + b.h) - y)
}
/// Pixels two rects share.
fn overlap(a: Rect, b: Rect) -> f32 {
    let w = (a.x + a.w).min(b.x + b.w) - a.x.max(b.x);
    let h = (a.y + a.h).min(b.y + b.h) - a.y.max(b.y);
    if w > 0. && h > 0. { w * h } else { 0. }
}
/// Extra pixels a bounding box would paint beyond the two rects.
fn waste(a: Rect, b: Rect) -> f32 {
    let j = join(a, b);
    j.w * j.h - a.w * a.h - b.w * b.h + overlap(a, b)
}
/// Whether joining these rects paints little more than the rects themselves.
fn cheap_join(a: Rect, b: Rect) -> bool {
    waste(a, b) <= (a.w * a.h).min(b.w * b.h) * 0.2 + 32.
}
/// Adds an area. Overlaps join only when the union stays tight, so a thin
/// full-width strip cannot swallow a tall card and then the rest of the page.
/// Past the area budget the pair that wastes the least is joined anyway.
fn add(areas: &mut Vec<Rect>, mut r: Rect) {
    if r.w <= 0. || r.h <= 0. {
        return;
    }
    loop {
        while let Some(i) = areas.iter().position(|a| meets(*a, r) && cheap_join(*a, r)) {
            r = join(r, areas.swap_remove(i));
        }
        if areas.len() < AREAS {
            break;
        }
        // Join with the area that wastes the least.
        let near = (0..areas.len()).min_by(|&i, &j| waste(areas[i], r).total_cmp(&waste(areas[j], r))).unwrap_or(0);
        r = join(r, areas.swap_remove(near));
    }
    areas.push(r);
}
/// Grows the areas until one of them holds all that `r` reads, joining every area it meets.
fn enclose(areas: &mut Vec<Rect>, mut r: Rect) {
    if r.w <= 0. || r.h <= 0. {
        return;
    }
    while let Some(i) = areas.iter().position(|a| meets(*a, r)) {
        r = join(r, areas.swap_remove(i));
    }
    areas.push(r);
}
fn full_only() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("MOCIDA_FULL_REPAINT").is_some())
}

/// The pixels left by the first calls of a frame, kept while those calls stay the same. What
/// moves over still panels is then drawn on a copy of them.
#[derive(Default)]
struct Ground {
    ops: usize,
    /// Empty until the calls stayed the same for a second frame.
    pixels: Vec<u32>,
    /// What the fades had kept by then.
    backs: Vec<Vec<Patch>>,
    again: bool,
    /// Frames in a row that had more still calls.
    more: u32,
}
/// Fewer still calls than this are quicker to draw than to keep.
const GROUND: usize = 3;

#[derive(Default)]
pub(super) struct Record {
    ops: Vec<Op>,
    was: Vec<Op>,
    /// For each call, that what it reads is as it was in the frame before.
    clean: Vec<bool>,
    pub(super) direct: bool,
    /// Where drawing is let through while part of the frame is repainted.
    pub(super) window: Option<Rect>,
    /// The backing under everything: the window material, or empty for `background`.
    base: Vec<u32>,
    base_of: (i32, bool, usize, usize),
    background: u32,
    /// Colours read from the pixels, by place.
    inks: HashMap<([u32; 4], bool, usize), u32>,
    stale: bool,
    /// Pixels of this frame were painted.
    painted: bool,
    was_labels: Vec<Label>,
    /// The frame before had moving pictures.
    was_moving: bool,
    pub(super) failed: Option<String>,
    backs: Vec<Vec<Patch>>,
    back_count: usize,
    /// Whether labels can be printed behind a glass here, once known.
    pub(super) prints: Option<bool>,
    ground: Ground,
    /// The content of each Scroll drawn in this frame and in the one before.
    scrolls: Vec<scroll::Span>,
    was_scrolls: Vec<scroll::Span>,
    /// Pixels painted by this frame, in backing pixels; `None` for all of them.
    pub(super) dirty: Option<Vec<Rect>>,
    /// The area whose pixels moved down by this much before `dirty` was painted.
    pub(super) shift: Option<(Rect, i32)>,
    /// Why a scroll did not shift, and how many of its calls failed to match.
    pub(super) shift_note: [i32; 4],
    /// Browser scenes that may be shown above the backing, with their call.
    layers: Vec<(usize, usize)>,
    #[cfg(test)]
    shifts: usize,
}
impl Frame {
    /// Starts recording. `whole` when the backing holds nothing usable of the last frame.
    pub(super) fn begin(&mut self, whole: bool, background: u32) {
        let whole = whole || self.spoiled || self.record.background != background || full_only();
        self.spoiled = true;
        let rec = &mut self.record;
        std::mem::swap(&mut rec.was, &mut rec.ops);
        rec.ops.clear();
        std::mem::swap(&mut rec.was_scrolls, &mut rec.scrolls);
        rec.scrolls.clear();
        rec.layers.clear();
        rec.clean.clear();
        rec.direct = whole || rec.was.is_empty();
        rec.window = None;
        rec.background = background;
        rec.stale = false;
        rec.painted = false;
        std::mem::swap(&mut rec.was_labels, &mut self.labels);
        self.labels.clear();
        rec.was_moving = !self.sprites.is_empty();
        rec.failed = None;
        rec.backs.clear();
        rec.back_count = 0;
        if rec.direct {
            self.pixels.fill(background);
        }
    }
    /// The material under the frame. `fill` computes it, only when it changed.
    pub(super) fn underlay(&mut self, material: i32, dark: bool, fill: impl FnOnce(&Frame) -> Vec<u32>) {
        let key = (material, dark, self.width, self.height);
        if self.record.base_of != key {
            let base = fill(self);
            self.record.base = base;
            self.record.base_of = key;
            self.record.direct = true;
        }
        if self.record.direct {
            self.restore(None);
        }
    }
    fn restore(&mut self, area: Option<Rect>) {
        let area = area.unwrap_or(Rect::new(0., 0., self.width as f32, self.height as f32));
        let (x0, x1) = (area.x as usize, (area.x + area.w) as usize);
        for j in area.y as usize..(area.y + area.h) as usize {
            let row = j * self.width + x0..j * self.width + x1;
            if self.record.base.len() == self.pixels.len() {
                self.pixels[row.clone()].copy_from_slice(&self.record.base[row]);
            } else {
                self.pixels[row].fill(self.record.background);
            }
        }
    }
    /// Draws what was recorded so far; the rest of the frame draws at once.
    pub(super) fn flush(&mut self) {
        if self.record.direct {
            return;
        }
        self.record.direct = true;
        let masks = std::mem::take(&mut self.masks);
        self.replay(None);
        self.masks = masks;
    }
    fn whole_area(&self) -> Rect {
        Rect::new(0., 0., self.width as f32, self.height as f32)
    }
    /// Whole pixels around `r` inside the frame.
    pub(super) fn cells(&self, r: Rect) -> Rect {
        let (x, y) = (r.x.floor(), r.y.floor());
        Rect::new(x, y, (r.x + r.w).ceil() - x, (r.y + r.h).ceil() - y).intersection(self.whole_area())
    }
    /// Records a call, and draws it when the frame draws at once. Gives what the call answered.
    pub(super) fn emit(&mut self, act: Act, area: Rect, reads: Option<(Rect, f32)>) -> Result<Option<bool>, String> {
        let mut area = self.cells(area);
        for &(m, _) in &self.masks {
            area = area.intersection(self.cells(m));
        }
        if area.w <= 0. || area.h <= 0. {
            return Ok(None);
        }
        let masks = match self.record.ops.last() {
            Some(op) if *op.masks == self.masks => op.masks.clone(),
            _ => Rc::new(self.masks.clone()),
        };
        let reads = reads.map(|(r, far)| (self.cells(r), far)).filter(|(r, _)| r.w > 0. && r.h > 0.);
        let answer = if self.record.direct { Some(self.run(&act)?) } else { None };
        self.record.ops.push(Op { act, masks, area, reads });
        Ok(answer)
    }
    /// As `emit`, for calls whose failure can wait until the end of the frame.
    pub(super) fn put(&mut self, act: Act, area: Rect) {
        if let Err(e) = self.emit(act, area, None) {
            self.record.failed.get_or_insert(e);
        }
    }
    fn run(&mut self, act: &Act) -> Result<bool, String> {
        match act {
            Act::Shape { r, clip, ink } => self.shape_run(*r, *clip, ink),
            Act::Image { r, clip, picture, opacity, degrees } => self.picture_run(*r, *clip, picture, *opacity, *degrees),
            Act::Blit { data, .. } if data.is_empty() => {}
            Act::Blit { r, clip, data, w, h, opacity } => self.blit_px(*r, *clip, data, *w, *h, *opacity),
            Act::Liquid { optics, behind, slot } => {
                self.metal_index = *slot;
                return self.liquid_run(optics, behind);
            }
            Act::Film { film, behind, slot } => {
                self.metal_index = *slot;
                return self.film_run(film, behind);
            }
            Act::Words { labels, area } => return Ok(self.words_run(labels, *area)),
            Act::Backdrop { bands, slot } => {
                let saved = bands.iter().map(|b| Patch::capture(self, *b, 0.)).collect();
                if self.record.backs.len() <= *slot {
                    self.record.backs.resize_with(slot + 1, Vec::new);
                }
                self.record.backs[*slot] = saved;
            }
            Act::Fade { r, top, bottom, slot } => {
                if let Some(saved) = self.record.backs.get_mut(*slot).map(std::mem::take) {
                    self.fade_run(&saved, *r, *top, *bottom);
                    self.record.backs[*slot] = saved;
                }
            }
            Act::Probe { r, dark, read, used } => {
                let ink = read(self, *r, *dark);
                self.record.stale |= ink != *used;
                self.record.inks.insert(ink_key(*r, *dark, *read), ink);
            }
        }
        Ok(true)
    }
    /// A slot for the backing a fade keeps.
    pub(super) fn back_slot(&mut self) -> usize {
        self.record.back_count += 1;
        self.record.back_count - 1
    }
    /// A colour that `read` takes from what is painted under `r`, a logical rect.
    pub(in crate::native::composed) fn probe(&mut self, r: Rect, dark: bool, read: Read) -> u32 {
        let area = self.cells(self.px(r).inset(-1.));
        if area.w <= 0. || area.h <= 0. {
            // Out of the frame there are no pixels to read.
            return read(self, r, dark);
        }
        // A full redraw always samples the new pixels. Avoid scanning the old
        // display list for a colour that direct painting must discard.
        let cached = if self.record.direct {
            None
        } else {
            self.record.inks.get(&ink_key(r, dark, read)).copied().or_else(|| self.ink_near(r, dark, read))
        };
        let used = match cached {
            Some(ink) => ink,
            _ => {
                self.flush();
                let ink = read(self, r, dark);
                self.record.inks.insert(ink_key(r, dark, read), ink);
                ink
            }
        };
        self.record.ops.push(Op { act: Act::Probe { r, dark, read, used }, masks: Rc::default(), area, reads: Some((area, 0.)) });
        used
    }
    /// The colour that something of this size used nearby in the frame before: what scrolls asks
    /// at a new place each time. Painting it reads the real one, and asks for a frame if it differs.
    fn ink_near(&self, r: Rect, dark: bool, read: Read) -> Option<u32> {
        let far = |b: &Rect| (b.x - r.x).abs() + (b.y - r.y).abs();
        self.record
            .was
            .iter()
            .filter_map(|op| match &op.act {
                // A segmented label crossing the viewport edge is clipped to
                // a different height on every tick. As with a translated probe,
                // replay samples the true backdrop and invalidates stale ink.
                Act::Probe { r: b, dark: d, read: f, used } if *d == dark && *f as usize == read as usize
                    && b.w == r.w && (b.h == r.h || (!self.scrolling.is_empty() && b.x == r.x && far(b) < 64.)) => {
                    Some((far(b), *used))
                }
                _ => None,
            })
            .min_by(|a, b| a.0.total_cmp(&b.0))
            .map(|(_, ink)| ink)
    }
    /// The labels a glass must print into what it reads from `area`.
    pub(super) fn behind(&mut self, area: Rect) -> Vec<Label> {
        let k = self.scale;
        if area.w > 8192. || area.h > 8192. || self.record.prints == Some(false) {
            return Vec::new();
        }
        let labels: Vec<Label> = self
            .labels
            .iter()
            .filter(|l| {
                let b = l.bounds();
                meets(Rect::new(b.x * k, b.y * k, b.w * k, b.h * k), area)
            })
            .cloned()
            .collect();
        if !labels.is_empty() && self.record.prints.is_none() {
            // Whether printing works decides which labels stay above, so find out now.
            self.flush();
        }
        labels
    }
    /// Keeps whether `behind` labels were printed, and says if they were.
    pub(super) fn printed(&mut self, behind: &[Label], answer: Option<bool>) -> bool {
        if behind.is_empty() {
            return false;
        }
        if let Some(ok) = answer {
            self.record.prints = Some(ok);
        }
        self.record.prints == Some(true)
    }
    /// The areas to repaint; `None` for the whole frame. Also gives how many calls at the
    /// start stayed the same, and notes the calls whose input did.
    fn changed(&mut self) -> (Option<Vec<Rect>>, usize) {
        let (was, now) = (&self.record.was, &self.record.ops);
        let head = was.iter().zip(now).take_while(|(a, b)| a.same(b)).count();
        let tail = was[head..].iter().rev().zip(now[head..].iter().rev()).take_while(|(a, b)| a.same(b)).count();
        let (old, new) = (&was[head..was.len() - tail], &now[head..now.len() - tail]);
        let mut places: HashMap<u64, (usize, Vec<usize>)> = HashMap::with_capacity(old.len());
        for (i, op) in old.iter().enumerate() {
            places.entry(op.sign()).and_modify(|v| v.1.push(i)).or_insert_with(|| (i, Vec::new()));
        }
        let paints = |op: &Op| !matches!(op.act, Act::Probe { .. });
        let mut kept = vec![false; old.len()];
        let mut clean = vec![true; now.len()];
        // Where pixels change, and where they must be painted again: calls that read them need
        // to find what was there before them.
        let (mut dirty, mut areas) = (Vec::new(), Vec::new());
        let mut from = 0;
        for (k, op) in new.iter().enumerate() {
            let hit = places.get(&op.sign()).and_then(|&(first_index, ref at)| {
                let head = (first_index >= from).then_some(first_index);
                let first = at.partition_point(|&i| i < from);
                head.into_iter().chain(at[first..].iter().copied()).take(4).find(|&i| old[i].same(op))
            });
            if let Some(i) = hit {
                kept[i] = true;
                from = i + 1;
            } else {
                clean[head + k] = false;
                add(if paints(op) { &mut dirty } else { &mut areas }, op.area);
            }
        }
        for (op, _) in old.iter().zip(&kept).filter(|(op, kept)| !**kept && paints(op)) {
            add(&mut dirty, op.area);
        }
        // A changed call before `head` does not exist, so what those read is as it was.
        let mut rounds = 0;
        loop {
            let mut more = false;
            rounds += 1;
            if rounds > 8 {
                // Areas left apart can keep lighting each other; one area around all settles it.
                let all = dirty.iter().copied().reduce(join);
                dirty = all.into_iter().collect();
            }
            for (i, op) in now.iter().enumerate().skip(head) {
                let Some((reads, far)) = op.reads else { continue };
                for k in 0..dirty.len() {
                    let Some(&d) = dirty.get(k) else { break };
                    if !meets(d, reads) {
                        continue;
                    }
                    clean[i] = false;
                    if !paints(op) {
                        break;
                    }
                    let lit = self.cells(d.intersection(reads).inset(-far)).intersection(op.area);
                    if lit.w > 0. && lit.h > 0. && !dirty.iter().any(|a| holds(*a, lit)) {
                        if rounds > 8 {
                            dirty = vec![dirty.iter().copied().fold(lit, join)];
                        } else {
                            add(&mut dirty, lit);
                        }
                        more = true;
                    }
                }
            }
            if !more {
                break;
            }
        }
        dirty.into_iter().for_each(|d| add(&mut areas, d));
        let reading: Vec<Rect> = now
            .iter()
            .zip(&clean)
            .filter(|(op, clean)| !(**clean && (!paints(op) || self.keeps(op))))
            .filter_map(|(op, _)| op.reads.map(|(r, _)| r))
            .collect();
        while let Some(r) = reading.iter().find(|r| r.w > 0. && r.h > 0. && areas.iter().any(|a| meets(*a, **r) && !holds(*a, **r))) {
            enclose(&mut areas, *r);
        }
        let size: f32 = areas.iter().map(|a| a.w * a.h).sum();
        self.record.clean = clean;
        ((size < 0.95 * (self.width * self.height) as f32).then_some(areas), head)
    }
    /// Whether the pixels of a call are at hand, for when what it reads did not change.
    fn keeps(&self, op: &Op) -> bool {
        matches!(&op.act, Act::Liquid { optics, .. } if self.liquid_kept(optics, &op.masks).is_some())
    }
    /// Keeps the ground only while its calls are among the first `still`, which did not change.
    fn keep_ground(&mut self, still: usize) {
        let size = self.width * self.height;
        // A sheet is too large to keep twice.
        #[cfg(feature = "webgpu")]
        let still = if self.lifted_at_once() { 0 } else { still };
        let ground = &mut self.record.ground;
        let holds = ground.ops > 0 && ground.ops <= still;
        // Some more still calls are worth starting over only when they stay for a while.
        ground.more = if holds && ground.ops + GROUND <= still { ground.more + 1 } else { 0 };
        ground.again = holds && (ground.more == 0 || !ground.pixels.is_empty() && ground.more < 12);
        if !ground.again {
            ground.ops = if still < GROUND { 0 } else { still };
            ground.more = 0;
        }
        if !ground.again || ground.pixels.len() != size {
            ground.pixels.clear();
        }
    }
    #[cfg(test)]
    pub(in crate::native::composed) fn shifts(&self) -> usize {
        self.record.shifts
    }
    /// Share of the frame the last partial paint marked dirty. A missing list means the whole frame.
    #[cfg(test)]
    pub(in crate::native::composed) fn dirty_share(&self) -> f32 {
        let Some(areas) = &self.record.dirty else { return 1. };
        let size: f32 = areas.iter().map(|a| a.w * a.h).sum();
        size / (self.width * self.height).max(1) as f32
    }
    #[cfg(test)]
    pub(in crate::native::composed) fn keeps_ground(&self) -> bool {
        self.record.ground.ops > 0 && !self.record.ground.pixels.is_empty()
    }
    /// Draws the first calls into the ground, once they stayed the same for two frames.
    fn fill_ground(&mut self) {
        let still = self.record.ground.ops;
        if still == 0 || !self.record.ground.again || !self.record.ground.pixels.is_empty() {
            return;
        }
        let ops = std::mem::take(&mut self.record.ops);
        let frame = std::mem::replace(&mut self.pixels, vec![0; self.width * self.height]);
        self.restore(None);
        self.gradient_index = GRADIENTS;
        self.run_all(&ops[..still], 0, None);
        self.record.ground.pixels = std::mem::replace(&mut self.pixels, frame);
        self.record.ground.backs = std::mem::take(&mut self.record.backs);
        self.record.ops = ops;
    }
    fn replay(&mut self, area: Option<Rect>) {
        let ops = std::mem::take(&mut self.record.ops);
        self.record.window = area;
        let still = if area.is_some() && !self.record.ground.pixels.is_empty() { self.record.ground.ops } else { 0 };
        if let (true, Some(a)) = (still > 0, area) {
            self.record.backs.clone_from(&self.record.ground.backs);
            let (x0, x1) = (a.x as usize, (a.x + a.w) as usize);
            for j in a.y as usize..(a.y + a.h) as usize {
                let row = j * self.width + x0..j * self.width + x1;
                self.pixels[row.clone()].copy_from_slice(&self.record.ground.pixels[row]);
            }
        } else {
            self.restore(area);
        }
        // A part of a gradient must not take the place of the whole one kept for later frames.
        self.gradient_index = if area.is_some() { GRADIENTS } else { 0 };
        self.run_all(&ops[still..], still, area);
        self.record.window = None;
        self.record.ops = ops;
    }
    /// Runs calls, the first of them number `first` of the frame, that touch `area`.
    fn run_all(&mut self, ops: &[Op], first: usize, area: Option<Rect>) {
        for (i, op) in ops.iter().enumerate() {
            if area.is_some_and(|a| !meets(a, op.area)) {
                continue;
            }
            if self.masks != *op.masks {
                self.masks.clone_from(&op.masks);
            }
            if self.record.clean.get(first + i) == Some(&true) {
                match &op.act {
                    Act::Probe { .. } => continue,
                    Act::Liquid { optics, .. } if self.liquid_again(optics) => continue,
                    _ => {}
                }
            }
            match (self.run(&op.act), &op.act) {
                (Err(e), _) => {
                    self.record.failed.get_or_insert(e);
                }
                (Ok(false), Act::Liquid { behind, .. } | Act::Film { behind, .. } | Act::Words { labels: behind, .. })
                    if !behind.is_empty() =>
                {
                    self.record.prints = Some(false);
                    self.record.stale = true;
                }
                _ => {}
            }
        }
        self.masks.clear();
    }
    /// The browser host draws labels itself, so none is printed into the backing.
    #[cfg(feature = "webgpu")]
    pub(in crate::native::composed) fn keep_labels_above(&mut self) {
        self.record.prints = Some(false);
    }
    #[cfg(test)]
    pub(in crate::native::composed) fn coarse_glass(&self) -> bool {
        self.record.ops.iter().any(|op| matches!(&op.act, Act::Liquid { optics, .. } if optics.coarse()))
    }
    /// Whether the finished frame looks different from the one before.
    pub(in crate::native::composed) fn differs(&self) -> bool {
        let rec = &self.record;
        rec.painted || rec.was_moving || !self.sprites.is_empty() || !alike(&rec.was_labels, &self.labels)
    }
    /// Ends the recording and paints what changed. True when another frame is needed, because
    /// a colour read from the pixels changed with them.
    pub(in crate::native::composed) fn finish(&mut self) -> Result<bool, String> {
        self.record.dirty = None;
        self.record.shift = None;
        if !self.record.direct {
            let start = crate::native::composed::profiling().then(std::time::Instant::now);
            let moved = self.shift_scrolled();
            let shifted = moved.is_some();
            #[cfg(test)]
            {
                self.record.shifts += usize::from(shifted);
            }
            let (areas, head) = match moved {
                Some((areas, head, whole, dy)) => {
                    // Glass under the content may paint past the areas it is asked for.
                    let wide = self.record.ops[..head].iter().any(|op| {
                        !matches!(op.act, Act::Shape { .. } | Act::Image { .. } | Act::Blit { .. })
                            && areas.iter().any(|&a| meets(a, op.area))
                    });
                    if wide {
                        self.record.dirty = None;
                    } else {
                        self.record.shift = Some((whole, dy));
                        self.record.dirty = Some(areas.clone());
                    }
                    (Some(areas), head)
                }
                None => {
                    let (areas, head) = self.changed();
                    self.record.dirty = areas.clone();
                    (areas, head)
                }
            };
            if areas.as_ref().is_none_or(|a| !a.is_empty()) {
                self.keep_ground(head);
            }
            self.record.painted = shifted || areas.as_ref().is_none_or(|a| !a.is_empty());
            if self.record.painted {
                self.fill_ground();
            }
            match &areas {
                None => self.replay(Some(self.whole_area()).filter(|_| !self.record.ground.pixels.is_empty())),
                Some(areas) => {
                    for area in areas {
                        self.replay(Some(*area));
                    }
                }
            }
            if let Some(start) = start {
                let size: f32 = areas.as_ref().map_or(1., |a| {
                    a.iter().map(|a| a.w * a.h).sum::<f32>() / (self.width * self.height).max(1) as f32
                });
                let count = areas.map_or(0, |a| a.len());
                let still = self.record.ground.ops;
                crate::native::composed::profile(&format!("repaint:{count}:{:.0}%:{still}", size * 100.), start);
            }
            // Surfaces that stayed as they were are still in view.
            let tick = self.tick;
            for op in &self.record.ops {
                if let Act::Liquid { optics, .. } = &op.act {
                    if let Some(kept) = self.resolves.get_mut(&optics.id()) {
                        kept.seen(tick);
                    }
                }
            }
        } else {
            self.record.painted = true;
            self.record.ground.ops = 0;
            self.record.ground.pixels.clear();
        }
        // Glass that kept its full detail while a scroll moved needs no repaint at rest.
        if !self.scrolling.is_empty() {
            let mut ops = std::mem::take(&mut self.record.ops);
            let mut seen = HashMap::new();
            for op in &ops {
                if let Act::Liquid { optics, .. } = &op.act {
                    *seen.entry(optics.id()).or_insert(0) += 1;
                }
            }
            for op in &mut ops {
                if let Act::Liquid { optics, behind, .. } = &mut op.act {
                    if optics.coarse() && behind.is_empty() && seen[&optics.id()] == 1
                        && self.liquid_kept_full(optics, &op.masks)
                    {
                        optics.full();
                    }
                }
            }
            self.record.ops = ops;
        }
        let rec = &mut self.record;
        rec.was.clear();
        // The host compares the previous labels after finish. Recycle them at the next begin.
        rec.backs.clear();
        if rec.inks.len() > 1024 {
            let live: HashSet<_> = rec
                .ops
                .iter()
                .filter_map(|op| match &op.act {
                    Act::Probe { r, dark, read, .. } => Some(ink_key(*r, *dark, *read)),
                    _ => None,
                })
                .collect();
            rec.inks.retain(|k, _| live.contains(k));
        }
        if let Some(e) = rec.failed.take() {
            return Err(e);
        }
        self.spoiled = false;
        Ok(std::mem::take(&mut rec.stale))
    }
}
