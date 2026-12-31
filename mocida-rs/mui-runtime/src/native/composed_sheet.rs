//! A Scroll whose content the browser moves by itself. The content around what shows is painted
//! on a sheet of its own, taller than the area, and the frame keeps only what lies around it.
//! The browser scrolls that sheet natively and asks for the next one before it runs out.
use super::*;

/// Content kept above and below the area, in heights of the area.
const AHEAD: f32 = 1.25;
/// Most backing pixels a sheet may hold.
const BUDGET: f32 = 6_000_000.;
/// Sheets begin on this grid, so the tiles of the browser stay where they are.
const GRID: f32 = 256.;
/// Share of the spare content at which the next sheet is due.
const MARGIN: f32 = 0.25;

/// What a view keeps of the sheet it hands to the browser.
#[derive(Default)]
pub(super) struct Sheets {
    /// The host scrolls sheets by itself.
    pub(super) wanted: bool,
    /// The sheet on show, and the one of the frame before while this one is drawn.
    pub(super) now: Option<Sheet>,
    was: Option<Sheet>,
    /// Numbers the Scrolls seen, so the host knows when another one shows.
    ids: Vec<usize>,
    /// The Scroll whose content could not go on a sheet, until the next layout.
    refused: Option<usize>,
    /// This frame has to be drawn again without a sheet.
    pub(super) retry: bool,
    /// The content being drawn goes on the sheet.
    pub(super) drawing: bool,
    /// The area that shows, in the coordinates of the sheet being drawn.
    pub(super) view: Rect,
    /// The browser moved the sheet since the last frame.
    pub(super) followed: bool,
    /// What this frame may put on a sheet.
    open: bool,
    /// Whether the kept layout can go on a sheet, by Scroll.
    fit: Option<(usize, bool)>,
    /// Calls and labels of the frame before the content.
    mark: (usize, usize),
}

#[derive(Clone, Copy)]
pub(super) struct Sheet {
    pub(super) id: usize,
    pub(super) number: usize,
    /// Where the content shows, in the view.
    pub(super) area: Rect,
    pub(super) offset: f32,
    /// Where the sheet begins in the content, and its height.
    pub(super) top: f32,
    pub(super) height: f32,
}

impl Sheet {
    /// From the coordinates of the sheet to those of the view.
    fn to_view(&self) -> (f32, f32) {
        (self.area.x, self.area.y - self.offset + self.top)
    }
}

/// Whether everything under `item` can be painted apart from what lies behind the Scroll.
fn fits(item: &Item<'_>) -> bool {
    let el = item.el;
    let name = el.name.as_str();
    if matches!(name, "Scene3D" | "Scene25D") {
        return true;
    }
    let flat = matches!(name, "Button" | "TextField" | "Input" | "TextInput") && keyword(el, "variant") == "flat";
    if !(flat || matches!(name, "VStack" | "HStack" | "ZStack" | "Stack" | "Grid" | "Text" | "Rectangle" | "Spacer" | "Image" | "Divider" | "Ring")) {
        return false;
    }
    if item.sticky || item.rich.is_some() || ["color", "textColor", "tint"].iter().any(|k| color(el, k) == Some(AUTO_INK))
        || el.props.iter().any(|p| matches!(p.name.as_str(),
            "modal" | "interactive" | "rich" | "filterBlur" | "onEnd" | "pointerLight" | "material" | "effect" | "spin" |
            "borderFlow" | "shimmer" | "glassEffectID" | "glassTransition" | "dragXSignal" | "dragYSignal" | "dragDySignal" |
            "dropSignal" | "backdropBlur" | "blendMode" | "onRightClick"))
    {
        return false;
    }
    flat || item.children.iter().all(fits)
}

/// How many Scrolls a layout holds, counting no further than two.
fn scrolls(item: &Item<'_>) -> usize {
    let mut n = usize::from(item.el.name == "Scroll");
    for child in &item.children {
        if n > 1 {
            break;
        }
        n += scrolls(child);
    }
    n
}

impl Sheets {
    /// A new layout may hold other content.
    pub(super) fn laid(&mut self, root: &Item<'_>, allowed: bool) {
        if !self.wanted {
            return;
        }
        self.fit = None;
        self.refused = None;
        self.open = allowed && scrolls(root) == 1;
    }
    /// Starts a frame.
    pub(super) fn begin(&mut self) {
        self.was = self.now.take();
        self.drawing = false;
    }
    fn number(&mut self, id: usize) -> usize {
        self.ids.iter().position(|&i| i == id).unwrap_or_else(|| {
            self.ids.push(id);
            self.ids.len() - 1
        }) + 1
    }
    /// Gives up on the sheet of this frame, which is drawn again without one.
    fn refuse(&mut self) {
        if let Some(sheet) = self.now.take() {
            self.refused = Some(sheet.id);
            self.retry = true;
        }
    }
    /// Whether content that appears now was scrolled into view, so it is in place already.
    pub(super) fn carried(&self, r: Rect) -> bool {
        if !self.drawing {
            return false;
        }
        let seen = r.intersection(self.view);
        self.followed || seen.w <= 0. || seen.h <= 0.
    }
    /// Chooses the sheet for a Scroll. `None` leaves it in the frame.
    pub(super) fn plan(&mut self, item: &Item<'_>, r: Rect, offset: f32, max: f32, scale: f32) -> Option<Sheet> {
        let el = item.el;
        let id = element_key(el);
        if !self.wanted || !self.open || self.refused == Some(id) || max <= 0. || item.under > 0. || scale.fract() != 0.
            || [r.x, r.y, r.w, r.h].iter().any(|v| v.fract() != 0.) || r.w < 32. || r.h < 64.
            || ["onReachStart", "onReachEnd", "focusTick", "holdTick", "anchor", "rotation", "scale"].iter().any(|k| find_prop(el, k).is_some())
        {
            return None;
        }
        let fit = match self.fit {
            Some((of, fit)) if of == id => fit,
            _ => {
                let fit = item.children.iter().all(fits);
                self.fit = Some((id, fit));
                fit
            }
        };
        if !fit {
            return None;
        }
        let total = ((max + r.h) / GRID).ceil() * GRID;
        let most = (BUDGET / (r.w * scale * scale) / GRID).floor() * GRID;
        let height = ((r.h * (1. + 2. * AHEAD) / GRID).ceil() * GRID).min(most).min(total);
        let last = total - height;
        let spare = height - r.h;
        if last > 0. && spare < r.h {
            return None;
        }
        let was = self.was.filter(|w| w.id == id && w.area == r && w.height == height);
        let margin = (spare * MARGIN).floor();
        let keep = was.map(|w| w.top).filter(|&top| {
            top <= last && (top <= 0. || offset - top >= margin) && (top >= last || top + height - (offset + r.h) >= margin)
        });
        let top = keep.unwrap_or_else(|| {
            // More of the spare content lies the way the page was going.
            let lead = match was {
                Some(w) if offset > w.offset => 0.4,
                Some(w) if offset < w.offset => 0.6,
                _ => 0.5,
            };
            (((offset - spare * lead) / GRID).round() * GRID).clamp(0., last.max(0.))
        });
        Some(Sheet { id, number: self.number(id), area: r, offset, top, height })
    }
}

impl<'a> Interaction<'a> {
    /// Draws the children of a Scroll on a sheet. False when they belong in the frame.
    pub(super) fn draw_sheet(&mut self, item: &Item<'a>, frame: &mut Frame, ev: &Eval, r: Rect, offset: f32, opacity: f32) -> Result<bool, String> {
        let max = self.scroll[self.scroll_count - 1].2;
        if !self.glides.is_empty() {
            return Ok(false);
        }
        let Some(sheet) = self.sheets.plan(item, r, offset, max, frame.scale) else { return Ok(false) };
        let Some(ground) = frame.plain_ground(r) else { return Ok(false) };
        if frame.labelled(r) {
            return Ok(false);
        }
        self.sheets.mark = frame.mark();
        self.sheets.now = Some(sheet);
        let mut paper = frame.take_sheet();
        let drawn = (|| {
            paper.clear_scaled(r.w as usize, sheet.height as usize, frame.scale, ground)?;
            paper.lifts = frame.lifts;
            paper.keep_labels_above();
            paper.lifts_at_once();
            let area = Rect::new(0., 0., r.w, sheet.height);
            paper.push_mask(area, 0.);
            let span = paper.scroll_begins(sheet.id, area, sheet.top);
            self.sheets.drawing = true;
            self.sheets.view = Rect::new(0., offset - sheet.top, r.w, r.h);
            let at = (0., -sheet.top);
            let (dx, dy) = sheet.to_view();
            let pointer = self.pointer;
            self.pointer = pointer.map(|(x, y)| (x - dx, y - dy));
            let first = self.hits.len();
            let result = item.children.iter().try_for_each(|child| {
                let y = at.1 + child.rect.y;
                if let Some((top, bottom)) = child.paint_span {
                    if y + bottom < -2. || y + top > area.h + 2. {
                        return Ok(());
                    }
                }
                if let Some((top, bottom)) = child.rest_span {
                    if (y + bottom < 0. || y + top > area.h) && !self.pressed {
                        self.rest(child, at, area);
                        return Ok(());
                    }
                }
                self.draw(child, &mut paper, ev, at, area, at.1, opacity)
            });
            self.pointer = pointer;
            self.sheets.drawing = false;
            paper.scroll_ends(span);
            paper.masks.pop();
            result?;
            for hit in &mut self.hits[first..] {
                hit.area = hit.area.offset(dx, dy);
                hit.visible = hit.visible.offset(dx, dy);
            }
            self.ride = Some(Ride { area: area.offset(dx, dy), origin: (r.x, r.y - offset), first, last: self.hits.len() });
            let lifted = !paper.lifts || viewports::Layer::lift_on_sheet(&mut self.layers, &mut paper, sheet.top);
            let again = paper.finish()?;
            self.animate |= again;
            if !lifted || paper.has_sprites() {
                self.sheets.refuse();
            }
            paper.place_sheet([sheet.number as f32, r.x, r.y, r.w, r.h, offset, max, sheet.top, sheet.height, spare_margin(&sheet)]);
            Ok(())
        })();
        frame.give_sheet(paper);
        drawn.map(|()| true)
    }
    /// Ends the frame of a sheet. True when it looks different from the one before.
    pub(super) fn end_sheet(&mut self, frame: &mut Frame) -> bool {
        if !self.sheets.wanted {
            return false;
        }
        self.sheets.followed = false;
        let was = self.sheets.was.take();
        if let (Some(sheet), Some(ride)) = (self.sheets.now, self.ride) {
            let (calls, labels) = self.sheets.mark;
            let meets = |a: Rect| {
                let m = a.intersection(sheet.area);
                m.w > 0. && m.h > 0.
            };
            let used = self.hits.iter().filter(|h| h.kind >= 0 && h.visible.w > 0. && h.visible.h > 0.).count();
            let odd = self.hits[ride.first..ride.last].iter().any(|h| !matches!(h.kind, 4 | 5 | 7 | -5));
            if used > self.pool.len() || odd || frame.covered_since(calls, labels, sheet.area)
                || self.hits[ride.last..].iter().any(|h| meets(h.visible))
            {
                self.sheets.refuse();
            }
        }
        if self.sheets.now.is_none() {
            frame.drop_sheet();
            return was.is_some();
        }
        let (now, before) = (self.sheets.now.map(|s| (s.id, s.top, s.area)), was.map(|s| (s.id, s.top, s.area)));
        now != before || frame.sheet_differs()
    }
    /// The browser moved the sheet to `offset`.
    fn follow(&mut self, offset: f32) {
        let Some(sheet) = self.sheets.now else { return };
        self.pointer = None;
        self.previous = None;
        self.pressed = false;
        self.active = 0;
        self.sheets.followed = true;
        if let Some(i) = self.scroll_ids.iter().position(|&id| id == sheet.id) {
            self.glides.remove(&sheet.id);
            let max = self.scroll[i].2;
            self.scroll[i].1 = self.pixel_scroll(offset, max);
        }
    }
}

/// How near an end of the sheet the browser asks for the next one.
fn spare_margin(sheet: &Sheet) -> f32 {
    ((sheet.height - sheet.area.h) * MARGIN).floor()
}

impl Form<'_> {
    /// The finger left, and nothing stays pressed or hovered.
    pub(in crate::native) fn composed_release(&mut self) {
        if let Some(layer) = self.composed.as_mut() {
            let s = &mut layer.state;
            s.pointer = None;
            s.previous = None;
            s.pressed = false;
            s.active = 0;
        }
    }
    /// Lets the browser scroll the content of a Scroll by itself.
    pub(in crate::native) fn use_sheets(&mut self) -> Result<(), &'static str> {
        let Some(layer) = self.composed.as_mut() else { return Ok(()) };
        if layer.state.sheets.wanted {
            return Ok(());
        }
        layer.state.sheets.wanted = true;
        layer.laid = None;
        self.refresh_composed()
    }
    /// The browser scrolled the sheet to `offset`.
    pub(in crate::native) fn follow_sheet(&mut self, offset: f32) -> Result<(), &'static str> {
        let Some(layer) = self.composed.as_mut() else { return Ok(()) };
        if !offset.is_finite() || layer.state.sheets.now.is_none() {
            return Ok(());
        }
        layer.state.follow(offset);
        self.refresh_composed()
    }
}
