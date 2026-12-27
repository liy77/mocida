//! Repaints only what changed. A frame records its drawing calls, finds the ones that differ
//! from the frame before and runs, inside those areas, every call that touches them. The rest
//! of the backing keeps its pixels.
//!
//! Glass reads what is painted behind it, so an area that reaches what a glass reads grows to
//! hold all of it. Colours that depend on the pixels use the last value read there; when it
//! turns out wrong, `finish` asks for another frame. A frame that cannot use this (the first
//! one, another size, a colour never read before) draws at once, as `direct`.
use super::liquid::Optics;
use super::*;
use std::hash::{Hash, Hasher};

pub(in crate::native::composed) type Read = fn(&Frame, Rect, bool) -> u32;
/// Changed areas kept apart; more than this are joined.
const AREAS: usize = 10;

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
}
pub(super) struct Op {
    act: Act,
    masks: Rc<Vec<(Rect, f32)>>,
    /// Every pixel the call may write, in whole backing pixels.
    area: Rect,
    /// What the call reads: a change there changes its result.
    reads: Option<Rect>,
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
                optics == o2 && alike(behind, b2)
            }
            (Act::Film { film, behind, .. }, Act::Film { film: f2, behind: b2, .. }) => film == f2 && alike(behind, b2),
            (Act::Backdrop { bands, .. }, Act::Backdrop { bands: b2, .. }) => bands == b2,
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
/// Adds an area; areas that meet become one, so the list never overlaps.
fn add(areas: &mut Vec<Rect>, mut r: Rect) {
    if r.w <= 0. || r.h <= 0. {
        return;
    }
    loop {
        while let Some(i) = areas.iter().position(|a| meets(*a, r)) {
            r = join(r, areas.swap_remove(i));
        }
        if areas.len() < AREAS {
            break;
        }
        // Join with the area that wastes the least.
        let waste = |a: &Rect| {
            let j = join(*a, r);
            j.w * j.h - a.w * a.h
        };
        let near = (0..areas.len()).min_by(|&i, &j| waste(&areas[i]).total_cmp(&waste(&areas[j]))).unwrap_or(0);
        r = join(r, areas.swap_remove(near));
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
    pixels: Vec<u32>,
    /// Where `pixels` is filled in, with what the fades had kept by then.
    areas: Vec<(Rect, Vec<Vec<Patch>>)>,
}
/// Fewer still calls than this are quicker to draw than to keep.
const GROUND: usize = 3;

#[derive(Default)]
pub(super) struct Record {
    ops: Vec<Op>,
    was: Vec<Op>,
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
    failed: Option<String>,
    backs: Vec<Vec<Patch>>,
    back_count: usize,
    /// Whether labels can be printed behind a glass here, once known.
    prints: Option<bool>,
    ground: Ground,
}
impl Frame {
    /// Starts recording. `whole` when the backing holds nothing usable of the last frame.
    pub(super) fn begin(&mut self, whole: bool, background: u32) {
        let whole = whole || self.spoiled || self.record.background != background || full_only();
        self.spoiled = true;
        let rec = &mut self.record;
        rec.was = std::mem::take(&mut rec.ops);
        rec.direct = whole || rec.was.is_empty();
        rec.window = None;
        rec.background = background;
        rec.stale = false;
        rec.painted = false;
        rec.was_labels = std::mem::take(&mut self.labels);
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
    fn cells(&self, r: Rect) -> Rect {
        let (x, y) = (r.x.floor(), r.y.floor());
        Rect::new(x, y, (r.x + r.w).ceil() - x, (r.y + r.h).ceil() - y).intersection(self.whole_area())
    }
    /// Records a call, and draws it when the frame draws at once. Gives what the call answered.
    pub(super) fn emit(&mut self, act: Act, area: Rect, reads: Option<Rect>) -> Result<Option<bool>, String> {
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
        let reads = reads.map(|r| self.cells(r)).filter(|r| r.w > 0. && r.h > 0.);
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
            Act::Blit { r, clip, data, w, h, opacity } => self.blit_px(*r, *clip, data, *w, *h, *opacity),
            Act::Liquid { optics, behind, slot } => {
                self.metal_index = *slot;
                return self.liquid_run(optics, behind);
            }
            Act::Film { film, behind, slot } => {
                self.metal_index = *slot;
                return self.film_run(film, behind);
            }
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
        let known = self.record.inks.get(&ink_key(r, dark, read)).copied();
        let used = match known {
            Some(ink) if !self.record.direct => ink,
            _ => {
                self.flush();
                let ink = read(self, r, dark);
                self.record.inks.insert(ink_key(r, dark, read), ink);
                ink
            }
        };
        let area = self.cells(self.px(r).inset(-1.));
        if area.w > 0. && area.h > 0. {
            self.record.ops.push(Op { act: Act::Probe { r, dark, read, used }, masks: Rc::default(), area, reads: Some(area) });
        }
        used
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
    /// start stayed the same.
    fn changed(&self) -> (Option<Vec<Rect>>, usize) {
        let (was, now) = (&self.record.was, &self.record.ops);
        let head = was.iter().zip(now).take_while(|(a, b)| a.same(b)).count();
        let tail = was[head..].iter().rev().zip(now[head..].iter().rev()).take_while(|(a, b)| a.same(b)).count();
        let (old, new) = (&was[head..was.len() - tail], &now[head..now.len() - tail]);
        let mut places: HashMap<u64, Vec<usize>> = HashMap::new();
        for (i, op) in old.iter().enumerate() {
            places.entry(op.sign()).or_default().push(i);
        }
        let mut kept = vec![false; old.len()];
        let mut areas = Vec::new();
        let mut from = 0;
        for op in new {
            let hit = places.get(&op.sign()).and_then(|at| {
                let first = at.partition_point(|&i| i < from);
                at[first..].iter().copied().take(4).find(|&i| old[i].same(op))
            });
            if let Some(i) = hit {
                kept[i] = true;
                from = i + 1;
            } else {
                add(&mut areas, op.area);
            }
        }
        for (op, _) in old.iter().zip(&kept).filter(|(_, kept)| !**kept) {
            add(&mut areas, op.area);
        }
        // What a glass reads must be repainted with it, from the bottom up.
        loop {
            let grown = now.iter().filter_map(|op| op.reads).find(|r| areas.iter().any(|a| meets(*a, *r) && !holds(*a, *r)));
            match grown {
                Some(r) => add(&mut areas, r),
                None => break,
            }
        }
        let size: f32 = areas.iter().map(|a| a.w * a.h).sum();
        ((size < 0.95 * (self.width * self.height) as f32).then_some(areas), head)
    }
    /// Keeps the ground only while its calls are among the first `still`, which did not change.
    fn keep_ground(&mut self, still: usize) {
        let ground = &mut self.record.ground;
        // A few more still calls are not worth starting over.
        if ground.ops > still || ground.ops + GROUND <= still || ground.pixels.len() != self.pixels.len() {
            ground.areas.clear();
            ground.ops = if still < GROUND { 0 } else { still };
            if ground.ops > 0 {
                ground.pixels.resize(self.pixels.len(), 0);
            }
        }
    }
    #[cfg(test)]
    pub(in crate::native::composed) fn keeps_ground(&self) -> bool {
        self.record.ground.ops > 0 && !self.record.ground.areas.is_empty()
    }
    /// Copies `area` between the frame and the ground.
    fn copy_ground(&mut self, area: Rect, keep: bool) {
        let width = self.width;
        let (x0, x1) = (area.x as usize, (area.x + area.w) as usize);
        for j in area.y as usize..(area.y + area.h) as usize {
            let row = j * width + x0..j * width + x1;
            let ground = &mut self.record.ground.pixels[row.clone()];
            if keep {
                ground.copy_from_slice(&self.pixels[row]);
            } else {
                self.pixels[row].copy_from_slice(ground);
            }
        }
    }
    fn replay(&mut self, area: Option<Rect>) {
        let ops = std::mem::take(&mut self.record.ops);
        self.record.window = area;
        // The first calls that the ground stands for, and whether it holds this area already.
        let still = if area.is_some() { self.record.ground.ops } else { 0 };
        let kept = area.filter(|_| still > 0).and_then(|a| {
            self.record.ground.areas.iter().find(|(g, _)| holds(*g, a)).map(|(_, backs)| backs.clone())
        });
        let ready = kept.is_some();
        if let Some(backs) = kept {
            self.record.backs = backs;
            self.copy_ground(area.unwrap_or_default(), false);
        } else {
            self.restore(area);
        }
        // A part of a gradient must not take the place of the whole one kept for later frames.
        self.gradient_index = if area.is_some() { GRADIENTS } else { 0 };
        for (i, op) in ops.iter().enumerate().skip(if ready { still } else { 0 }) {
            if let (true, false, Some(a)) = (i == still && still > 0, ready, area) {
                self.copy_ground(a, true);
                let backs = self.record.backs.clone();
                if self.record.ground.areas.len() >= 4 * AREAS {
                    self.record.ground.areas.clear();
                }
                self.record.ground.areas.push((a, backs));
            }
            if area.is_some_and(|a| !meets(a, op.area)) {
                continue;
            }
            self.masks.clone_from(&op.masks);
            match (self.run(&op.act), &op.act) {
                (Err(e), _) => {
                    self.record.failed.get_or_insert(e);
                }
                (Ok(false), Act::Liquid { behind, .. } | Act::Film { behind, .. }) if !behind.is_empty() => {
                    self.record.prints = Some(false);
                    self.record.stale = true;
                }
                _ => {}
            }
        }
        self.masks.clear();
        self.record.window = None;
        self.record.ops = ops;
    }
    /// Whether the finished frame looks different from the one before.
    pub(in crate::native::composed) fn differs(&self) -> bool {
        let rec = &self.record;
        rec.painted || rec.was_moving || !self.sprites.is_empty() || !alike(&rec.was_labels, &self.labels)
    }
    /// Ends the recording and paints what changed. True when another frame is needed, because
    /// a colour read from the pixels changed with them.
    pub(in crate::native::composed) fn finish(&mut self) -> Result<bool, String> {
        if !self.record.direct {
            let start = std::time::Instant::now();
            let (areas, head) = self.changed();
            self.keep_ground(head);
            self.record.painted = areas.as_ref().is_none_or(|a| !a.is_empty());
            match &areas {
                None if self.record.ground.ops > 0 => self.replay(Some(self.whole_area())),
                None => self.replay(None),
                Some(areas) => {
                    for area in areas {
                        self.replay(Some(*area));
                    }
                }
            }
            if crate::native::composed::profiling() {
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
            self.record.ground.areas.clear();
        }
        let rec = &mut self.record;
        rec.was = Vec::new();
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
