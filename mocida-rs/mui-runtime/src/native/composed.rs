//! Layout for styled, overlapping subtrees. Stock buttons and editors remain
//! real controls. A shared backing layer holds clipped decorations and labels.
use super::*;
use mui_syntax::ast::Prop;
use std::{borrow::Cow, cell::RefCell, rc::Rc, time::Instant};
#[path = "composed_controls.rs"]
mod materials;
#[path = "composed_gaze.rs"]
mod gaze;
#[path = "composed_acrylic.rs"]
mod acrylic;
#[path = "composed_motion.rs"]
mod motion;
#[path = "composed_paint.rs"]
mod paint;
#[path = "composed_rich.rs"]
mod rich;
#[path = "composed_frames.rs"]
mod frames;
#[cfg(windows)]
extern "C" {
    fn UINative_Win32LinkAreas(areas: *const i32, count: i32);
    fn UINative_Win32VideoControl(index: i32, paused: i32, muted: i32, rate: i32, seek: i32) -> i32;
    fn UINative_Win32VideoState(index: i32, state: *mut f64) -> i32;
}
fn video_control(index: usize, paused: bool, muted: bool, rate: i32, seek: i32) {
    #[cfg(windows)]
    unsafe {
        UINative_Win32VideoControl(index as i32, i32::from(paused), i32::from(muted), rate, seek);
    }
    #[cfg(not(windows))]
    let _ = (index, paused, muted, rate, seek);
}
/// Where a tween (from, goal, elapsed ms) is, slowing down towards the goal.
fn tween_at(t: &(f32, f32, f32), span: f32) -> f32 {
    let k = 1. - (t.2 / span).clamp(0., 1.);
    t.1 + (t.0 - t.1) * k * k * k
}
/// Every statement of a handler, in order.
fn actions_of(el: &Element, key: &str) -> Vec<HandlerAction> {
    match find_prop(el, key).map(|p| &p.value) {
        Some(PropValue::Handler(h)) => h.actions(),
        _ => Vec::new(),
    }
}
/// Ready, seconds played, seconds in all and ended, for a player that exists.
fn video_state(index: usize) -> Option<[f64; 4]> {
    #[cfg(windows)]
    {
        let mut state = [0f64; 4];
        (unsafe { UINative_Win32VideoState(index as i32, state.as_mut_ptr()) } != 0).then_some(state)
    }
    #[cfg(not(windows))]
    {
        let _ = index;
        None
    }
}
/// A stroke from `a` to `b` with round ends.
fn draw_line(frame: &mut Frame, a: (f32, f32), b: (f32, f32), wide: f32, clip: Rect, ink: u32) {
    let (dx, dy) = (b.0 - a.0, b.1 - a.1);
    let long = dx.hypot(dy) + wide;
    let mut pen = Ink::flat(ink, wide * 0.5);
    pen.rotation = dy.atan2(dx).to_degrees();
    frame.shape(Rect::new((a.0 + b.0 - long) * 0.5, (a.1 + b.1 - wide) * 0.5, long, wide), clip, &pen);
}
#[cfg(feature = "webgpu")]
#[path = "composed_sheet.rs"]
mod sheet;
#[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
#[path = "scene_layers.rs"]
mod viewports;
fn is_viewport(e: &Element) -> bool {
    matches!(e.name.as_str(), "Scene3D" | "Scene25D" | "Canvas")
}
fn layered_scene(e: &Element) -> bool {
    (e.name == "ZStack"
        && e.children
            .iter()
            .any(|c| matches!(c,Node::Element(v) if is_viewport(v)))
        && (e.children.len() != 2
            || !matches!(e.children.get(1),Some(Node::Element(t)) if t.name=="Text")))
        || e.children
            .iter()
            .any(|c| matches!(c,Node::Element(child) if layered_scene(child)))
}
#[cfg(test)]
#[path = "composed_damage_tests.rs"]
mod damage_tests;
#[cfg(test)]
#[path = "composed_tests.rs"]
mod tests;
pub(super) use paint::Frame;
use paint::{Ink, Label};

#[derive(Clone, Copy, Default, Debug, PartialEq)]
struct Rect {
    x: f32,
    y: f32,
    w: f32,
    h: f32,
}
impl Rect {
    fn new(x: f32, y: f32, w: f32, h: f32) -> Self {
        Self { x, y, w, h }
    }
    fn offset(self, x: f32, y: f32) -> Self {
        Self {
            x: self.x + x,
            y: self.y + y,
            ..self
        }
    }
    fn contains(self, x: f32, y: f32) -> bool {
        x >= self.x && y >= self.y && x < self.x + self.w && y < self.y + self.h
    }
    fn inset(self, n: f32) -> Self {
        Self::new(
            self.x + n,
            self.y + n,
            (self.w - 2. * n).max(0.),
            (self.h - 2. * n).max(0.),
        )
    }
    fn intersection(self, b: Self) -> Self {
        let x = self.x.max(b.x);
        let y = self.y.max(b.y);
        Self::new(
            x,
            y,
            ((self.x + self.w).min(b.x + b.w) - x).max(0.),
            ((self.y + self.h).min(b.y + b.h) - y).max(0.),
        )
    }
}
type Edges = (f32, f32, f32, f32);
fn sides(el: &Element, key: &str) -> Edges {
    style::box_spacing(el, key).unwrap_or_default()
}
pub(super) fn flag(el: &Element, key: &str) -> bool {
    style::bool_prop(el, key) == Some(true)
}
/// Whether a wheel event "x,y,dy,2" comes from a finger on a touch screen.
fn touched(text: &str) -> bool {
    text.ends_with(",2") && text.bytes().filter(|&b| b == b',').count() == 3
}
fn keyword<'a>(el: &'a Element, key: &str) -> Cow<'a, str> {
    style::keyword(el, key)
}
fn packed(c: style::Rgba) -> u32 {
    u32::from_be_bytes([c.a, c.r, c.g, c.b])
}
thread_local! {
    /// Signal values for the frame being composed, so color props can name a signal.
    static FRAME_SIGNALS: RefCell<HashMap<String, String>> = RefCell::new(HashMap::new());
    /// The stamp of the values `FRAME_SIGNALS` holds.
    static FRAME_STAMP: std::cell::Cell<Option<u64>> = const { std::cell::Cell::new(None) };
}
/// `color: auto` (and `tint: auto` on an Image): dark or light ink, whichever reads against
/// what is behind. A fully transparent sentinel, resolved while the frame is composed.
const AUTO_INK: u32 = 0x00ff_00ff;
const DARK_INK: u32 = 0xff0b1326;
const LIGHT_INK: u32 = 0xffffffff;
/// The host's choice for `auto`: 0 follows the background, 1 dark ink, 2 light ink.
static PINNED_INK: std::sync::atomic::AtomicU8 = std::sync::atomic::AtomicU8::new(0);

/// Pins what `auto` resolves to (`Some(true)` is dark ink), for a host that knows better than
/// the frame does; `None` follows the background again.
pub fn set_auto_ink(dark: Option<bool>) {
    let value = match dark {
        None => 0,
        Some(true) => 1,
        Some(false) => 2,
    };
    PINNED_INK.store(value, std::sync::atomic::Ordering::SeqCst);
}

/// What `auto` is for an editor, a window of its own above the frame: the host's choice or what
/// is behind a see-through window; None leaves it to the theme.
fn pinned_ink() -> Option<u32> {
    match PINNED_INK.load(std::sync::atomic::Ordering::SeqCst) {
        1 => return Some(DARK_INK),
        2 => return Some(LIGHT_INK),
        _ => {}
    }
    #[cfg(all(any(windows, target_os = "linux"), feature = "desktop-glass"))]
    if let Some(light) = super::desktop_glass::behind_is_light() {
        return Some(if light { DARK_INK } else { LIGHT_INK });
    }
    None
}

/// Perceived lightness (0 to 1) of premultiplied ARGB `pixel` over a background of `behind`.
fn lightness(pixel: u32, behind: f32) -> f32 {
    let [a, r, g, b] = pixel.to_be_bytes().map(|v| v as f32 / 255.);
    0.299 * r + 0.587 * g + 0.114 * b + (1. - a) * behind
}

/// The ink that reads over `r`: the host's choice, else the desktop behind a see-through
/// window, else what the frame already holds there.
fn auto_ink(frame: &Frame, r: Rect, dark: bool) -> u32 {
    if let Some(ink) = pinned_ink() {
        return ink;
    }
    let theme = if dark { 0.08 } else { 0.95 };
    let (mut sum, mut count) = (0., 0u32);
    for row in 0..4 {
        for col in 0..12 {
            let x = ((r.x + r.w * (col as f32 + 0.5) / 12.) * frame.scale) as isize;
            let y = ((r.y + r.h * (row as f32 + 0.5) / 4.) * frame.scale) as isize;
            if x < 0 || y < 0 || x as usize >= frame.width || y as usize >= frame.height {
                continue;
            }
            sum += lightness(frame.pixels[y as usize * frame.width + x as usize], theme);
            count += 1;
        }
    }
    let light_behind = if count == 0 { !dark } else { sum / count as f32 > 0.55 };
    if light_behind {
        DARK_INK
    } else {
        LIGHT_INK
    }
}

/// Gives every `auto` label its ink, once the shapes behind the labels are all painted.
fn resolve_auto_ink(frame: &mut Frame, dark: bool) {
    for i in 0..frame.labels.len() {
        let l = &frame.labels[i];
        if l.color != AUTO_INK {
            continue;
        }
        // Only where the glyphs are: the text's box can be far wider than the words.
        let words = l.size * 0.55 * l.text.chars().count() as f32;
        let width = l.layout.map_or(words, |(area, ..)| words.min(area.w));
        let area = Rect::new(l.x, l.y, width, l.size * 1.25);
        frame.labels[i].color = auto_ink(frame, area, dark);
    }
}

/// The slowest a gliding Scroll gets before it stops (points a millisecond).
const GLIDE_SLOWEST: f32 = 0.075;
/// How long an editor rests before its window takes the place of its text again (ms).
const EDITOR_REST: f32 = 90.;
/// The text of a native editor in a composed view, and the space beside it.
const EDITOR_SIZE: f32 = 15.;
const EDITOR_INSET: f32 = 12.;
/// How near an end counts as reached, in heights of the Scroll: rows can come before they are missed.
const REACH: f32 = 0.75;
/// How long a Scroll takes to reach its `focusItem`, and how long that item stays lit (ms).
const FOCUS_GLIDE: f32 = 360.;
const FOCUS_GLOW: f32 = 1700.;

fn color(el: &Element, key: &str) -> Option<u32> {
    let prop = find_prop(el, key)?;
    let value = &prop.value;
    if let PropValue::Expr(e) = value {
        if matches!(&e.kind, ExprKind::Ident(n) if n == "auto") {
            return Some(AUTO_INK);
        }
    }
    if let Some(c) = style::color_value(prop) {
        return Some(packed(c));
    }
    let PropValue::Expr(e) = value else {
        return None;
    };
    let ExprKind::Ident(name) = &e.kind else {
        return None;
    };
    FRAME_SIGNALS.with(|s| {
        let s = s.borrow();
        let h = s.get(name)?.strip_prefix('#')?;
        let byte = |i: usize| u8::from_str_radix(h.get(i..i + 2)?, 16).ok();
        let a = match h.len() {
            6 => 255,
            8 => byte(6)?,
            _ => return None,
        };
        Some(packed(style::Rgba { r: byte(0)?, g: byte(2)?, b: byte(4)?, a }))
    })
}
fn lit(el: &Element, key: &str, default: f32) -> f32 {
    style::f32_prop(el, key)
        .filter(|x| x.is_finite())
        .unwrap_or(default)
}
/// A number that may be bound to a signal (`max: effortMax`), read with the current values.
fn live(el: &Element, key: &str, default: f32, env: &Env) -> f32 {
    let Some(prop) = find_prop(el, key) else { return default };
    style::f32_prop(el, key)
        .or_else(|| match &prop.value {
            PropValue::Expr(e) => style::eval_dim_value(e, &env.vars),
            _ => None,
        })
        .filter(|x| x.is_finite())
        .unwrap_or(default)
}
/// Size of the small text at the end of a `rich` Text or over an Image.
const NOTE_SIZE: f32 = 10.5;
thread_local! {
    static NATURAL: RefCell<HashMap<String, (f32, f32)>> = RefCell::default();
}
/// Picture dimensions from its file header, remembered per path.
/// One or two check marks in the middle of `r`: 1 sent, 2 delivered, 3 read (blue); 4 is a
/// small clock, for what is still on its way, and 5 a warning, for what did not get there.
/// `time`, in milliseconds, turns the hands of the clock.
#[allow(clippy::too_many_arguments)]
fn draw_ticks(frame: &mut Frame, r: Rect, clip: Rect, state: u8, ink: u32, opacity: f32, time: Option<f32>) {
    if state == 0 {
        return;
    }
    let ink = match state {
        3 => paint::alpha(0xff1f8ff2, opacity),
        5 => paint::alpha(0xffff8a70, opacity),
        _ => ink,
    };
    // Drawn on a grid of 16 by 11.
    let k = (r.w / 16.).min(r.h / 11.);
    let (left, top) = (r.x + r.w - 16. * k, r.y + (r.h - 11. * k) * 0.5);
    let mut line = |a: (f32, f32), b: (f32, f32)| {
        let (dx, dy) = ((b.0 - a.0) * k, (b.1 - a.1) * k);
        let long = dx.hypot(dy) + 1.5;
        let (cx, cy) = (left + (a.0 + b.0) * 0.5 * k, top + (a.1 + b.1) * 0.5 * k);
        let mut pen = Ink::flat(ink, 0.75);
        pen.rotation = dy.atan2(dx).to_degrees();
        frame.shape(Rect::new(cx - long * 0.5, cy - 0.8, long, 1.6), clip, &pen);
    };
    if state == 4 {
        // The long hand goes around in little over a second, slower as it passes the top; the
        // short one follows it a twelfth of the way.
        let turns = time.map_or(0., |ms| {
            let t = ms / 1300.;
            let part = t.fract();
            t.floor() + part * part * (3. - 2. * part)
        });
        let mut hand = |turn: f32, long: f32| {
            let (x, y) = (turn * std::f32::consts::TAU).sin_cos();
            line((11., 5.5), (11. + x * long, 5.5 - y * long));
        };
        hand(turns, 2.9);
        hand(1. / 3. + turns / 12., 2.);
        let mut face = Ink::flat(0, 4.6 * k);
        face.stroke = ink;
        face.width = 1.2;
        frame.shape(Rect::new(left + 6.4 * k, top + 0.9 * k, 9.2 * k, 9.2 * k), clip, &face);
        return;
    }
    if state == 5 {
        line((11., 3.2), (11., 5.9));
        line((11., 7.7), (11., 7.9));
        let mut face = Ink::flat(0, 4.6 * k);
        face.stroke = ink;
        face.width = 1.2;
        frame.shape(Rect::new(left + 6.4 * k, top + 0.9 * k, 9.2 * k, 9.2 * k), clip, &face);
        return;
    }
    if state == 1 {
        line((5., 5.8), (8.2, 9.));
        line((8.2, 9.), (14.8, 1.8));
        return;
    }
    line((1., 5.8), (4.2, 9.));
    line((4.2, 9.), (10.8, 1.8));
    line((7.6, 7.6), (9., 9.));
    line((9., 9.), (15.6, 1.8));
}
thread_local! {
    /// The folder of the document, which the names of its images start from.
    static DOCUMENT: RefCell<std::path::PathBuf> = RefCell::default();
}
/// The file of an image whose name a signal holds: beside the document, else as it is.
fn image_file(src: &str) -> std::path::PathBuf {
    let beside = DOCUMENT.with(|d| d.borrow().join(src));
    if beside.is_file() { beside } else { src.into() }
}
fn natural_size(src: &str) -> Option<(f32, f32)> {
    if src.is_empty() {
        return None;
    }
    if let Some(hit) = NATURAL.with(|n| n.borrow().get(src).copied()) {
        return Some(hit);
    }
    let size = paint::Picture::measure_inline(src).or_else(|| paint::Picture::measure(&image_file(src)))?;
    NATURAL.with(|n| n.borrow_mut().insert(src.to_owned(), size));
    Some(size)
}
fn horizontal(el: &Element) -> bool {
    el.name == "HStack" || keyword(el, "orientation") == "horizontal"
}
fn glyph_em(ch: char) -> f32 {
    match ch {
        'i' | 'l' | 'I' | 'j' | ' ' | '.' | ',' | '!' | ':' | ';' | '\'' => 0.28,
        'm' | 'w' | 'M' | 'W' | '@' => 0.85,
        'A'..='Z' => 0.65,
        _ if ch as u32 > 0x2fff => 1.,
        _ => 0.53,
    }
}
/// Font family requested by a control, or empty for the host default.
fn face(el: &Element) -> String {
    face_ref(el).into_owned()
}
fn face_ref(el: &Element) -> Cow<'_, str> {
    style::string_ref(el, "font")
        .or_else(|| style::string_ref(el, "fontFamily"))
        .unwrap_or_default()
}

fn line_width(s: &str, size: f32, bold: bool) -> f32 {
    let em: f32 = s.chars().map(glyph_em).sum();
    (em * size * if bold { 1.06 } else { 1. }).ceil() + 2.
}

// Use the same wrap vocabulary as the SDL dispatcher. Break on UTF-8
// boundaries and keep layout and paint on the same set of lines.
fn text_lines(text: &str, mode: &str, size: &mut f32, bold: bool, width: f32) -> Vec<String> {
    if matches!(mode, "fit" | "shrink") {
        let longest = text
            .lines()
            .map(|s| line_width(s, *size, bold))
            .fold(1., f32::max);
        if longest > width {
            *size = (*size * (width - 2.).max(1.) / (longest - 2.).max(1.)).max(1.);
        }
    }
    let mut out = Vec::new();
    for line in text.split('\n') {
        let line = line.trim_end_matches('\r');
        if !matches!(
            mode,
            "word" | "true" | "char" | "character" | "ellipsis" | "truncate"
        ) || line_width(line, *size, bold) <= width
        {
            out.push(line.to_owned());
            continue;
        }
        let word = matches!(mode, "word" | "true");
        let truncate = matches!(mode, "ellipsis" | "truncate");
        let limit = if truncate {
            width - line_width("…", *size, bold)
        } else {
            width
        };
        let mut rest = line;
        while !rest.is_empty() {
            let mut used = 2.;
            let (mut end, mut space) = (0, 0);
            for (i, ch) in rest.char_indices() {
                let adv = glyph_em(ch) * *size * if bold { 1.06 } else { 1. };
                if used + adv > limit && (end > 0 || truncate) {
                    break;
                }
                used += adv;
                end = i + ch.len_utf8();
                if ch.is_whitespace() {
                    space = end;
                }
            }
            if truncate {
                out.push(format!("{}…", rest[..end].trim_end()));
                break;
            }
            if word && end < rest.len() && space > 0 {
                end = space;
            }
            out.push(rest[..end].trim_end().to_owned());
            rest = &rest[end..];
            if word {
                rest = rest.trim_start();
            }
        }
    }
    out
}

/// A root that switches between whole screens with `if` holds its scene inside the branches.
fn branch_scene(nodes: &[Node]) -> bool {
    nodes.iter().any(|n| match n {
        Node::If { then, els, .. } => {
            let layered = |list: &[Node]| {
                list.iter().any(|c| matches!(c, Node::Element(e) if !e.children.is_empty())) || branch_scene(list)
            };
            layered(then) || els.as_deref().is_some_and(layered)
        }
        _ => false,
    })
}

pub(super) fn needed(root: &Element) -> bool {
    materials::uses_material(root) ||
        (root.name == "ZStack" && branch_scene(&root.children)) || (matches!(root.name.as_str(),"Stack"|"ZStack"|"HStack"|"VStack")
        && root.children.iter().any(|n| matches!(n,Node::Element(e) if e.name=="Glass" &&
           ["glassStyle","glassShape","glassGroup","interactive","tintRed","tintGreen","tintBlue","rimWidth","specular","dispersion","saturation","bevel"].iter().any(|k|find_prop(e,k).is_some()))))
        || layered_scene(root)
        || (root.name == "ZStack"
            && root
                .children
                .iter()
                .any(|c| matches!(c,Node::Element(v) if is_viewport(v))))
        || matches!(root.name.as_str(), "App" | "Scroll")
        || (matches!(root.name.as_str(), "ZStack" | "Stack" | "VStack" | "HStack")
            && ["gradientFrom", "background", "clipRadius", "flexGrow"]
                .iter()
                .any(|k| find_prop(root, k).is_some()))
        || (flag(root, "freeLayout")
            && root.children.iter().any(|n| match n {
                Node::If { .. } => true,
                Node::Element(e) => !e.children.is_empty() || find_prop(e, "gradientMid").is_some(),
                _ => false,
            }))
}

fn has_scroll(nodes: &[Node]) -> bool {
    nodes.iter().any(|n| match n {
        Node::Element(e) => e.name == "Scroll" || has_scroll(&e.children),
        Node::If { then, els, .. } => {
            has_scroll(then) || els.as_deref().is_some_and(has_scroll)
        }
        Node::For { body, .. } => has_scroll(body),
        Node::Match { arms, .. } => arms.iter().any(|a| has_scroll(&a.body)),
        _ => false,
    })
}

struct Eval<'a> {
    env: &'a Env,
    values: style::ReactiveEnv,
    dims: style::DimEnv,
    remaining: usize,
    /// Accessibility choices of the app, from the root element.
    comfort: Comfort,
}
/// The colour `part` (0 to 1) of the way to opaque; a colour that is not there stays that way.
fn firm(c: u32, part: f32) -> u32 {
    let a = c >> 24;
    if a == 0 {
        return c;
    }
    let a = (a as f32 + (255 - a) as f32 * part).round() as u32;
    c & 0xffffff | a.min(255) << 24
}
/// `textScale` (percent), `reduceMotion`, `contrast` and `accent` on the root element apply to the whole view.
#[derive(Clone, Copy)]
struct Comfort {
    text: f32,
    still: bool,
    contrast: bool,
    /// Colour of controls that name none: selected segments, sliders, switches, the focus ring.
    accent: Option<u32>,
}
impl Eval<'_> {
    fn number(&self, el: &Element, k: &str, default: f32) -> f32 {
        match find_prop(el, k) {
            Some(prop) => self.number_of(prop, default),
            None => default.clamp(-32767., 32767.),
        }
    }
    /// `number` of a prop already found.
    fn number_of(&self, prop: &Prop, default: f32) -> f32 {
        if let PropValue::Expr(Expr { kind: ExprKind::Literal(Literal::Int(n)), .. }) = &prop.value {
            return (*n as f32).clamp(-32767., 32767.);
        }
        if let Some(s) = style::string_value(prop) {
            if let Some(v) = s.strip_suffix("vw").and_then(|n| n.trim().parse::<f32>().ok()) {
                if let Some(w) = self.dims.window_w {
                    return (w * v / 100.).clamp(-32767., 32767.);
                }
            }
            if let Some(v) = s.strip_suffix("vh").and_then(|n| n.trim().parse::<f32>().ok()) {
                if let Some(h) = self.dims.window_h {
                    return (h * v / 100.).clamp(-32767., 32767.);
                }
            }
        }
        style::f32_value(prop, Some(&self.values))
            .or_else(|| style::dim_value(prop, &self.dims))
            .or_else(|| match &prop.value {
                PropValue::Expr(e) => self.mixed_dim(e).or_else(|| match e.kind {
                    // Conditions and comparisons that read the window too. A bare
                    // `true` keeps the default its reader chose.
                    ExprKind::Binary { .. } | ExprKind::Ternary { .. } | ExprKind::Call { .. } | ExprKind::NullCoalesce { .. } => {
                        style::eval_dim_mixed(e, &self.dims, &self.values.signals)
                    }
                    _ => None,
                }),
                _ => None,
            })
            .filter(|n| n.is_finite())
            .unwrap_or(default)
            .clamp(-32767., 32767.)
    }
    /// A size that mixes window metrics and signals (`Window.width - side * 282`).
    fn mixed_dim(&self, e: &Expr) -> Option<f32> {
        match &e.kind {
            ExprKind::Ident(name) => self.values.signals.get(name)?.parse().ok(),
            ExprKind::Binary { op, lhs, rhs } => {
                use mikasa_syntax::expr::BinOp;
                if !matches!(op, BinOp::Add | BinOp::Sub | BinOp::Mul | BinOp::Div) {
                    return None;
                }
                let a = self.mixed_dim(lhs)?;
                let b = self.mixed_dim(rhs)?;
                match op {
                    BinOp::Add => Some(a + b),
                    BinOp::Sub => Some(a - b),
                    BinOp::Mul => Some(a * b),
                    BinOp::Div if b != 0.0 => Some(a / b),
                    _ => None,
                }
            }
            ExprKind::Call { callee, args, .. } if args.len() == 2 => {
                let ExprKind::Ident(name) = &callee.kind else { return None };
                let (a, b) = (self.mixed_dim(&args[0])?, self.mixed_dim(&args[1])?);
                match name.as_str() {
                    "min" => Some(a.min(b)),
                    "max" => Some(a.max(b)),
                    _ => None,
                }
            }
            ExprKind::Call { callee, args, .. } if args.len() == 1 && matches!(&callee.kind, ExprKind::Ident(n) if n == "floor") => {
                self.mixed_dim(&args[0]).map(f32::floor)
            }
            _ => style::eval_dim(e, &self.dims),
        }
    }
    fn dim(&self, el: &Element, k: &str, available: f32) -> Option<f32> {
        let prop = find_prop(el, k)?;
        if !matches!(&prop.value, PropValue::Expr(Expr { kind: ExprKind::Literal(Literal::Int(_)), .. })) {
            if let Some(s) = style::string_value(prop) {
                if let Some(v) = s.strip_suffix('%').and_then(|n| n.parse::<f32>().ok()) {
                    return Some((v * available / 100.).clamp(0., 32767.));
                }
            }
        }
        Some(self.number_of(prop, available).max(0.))
    }
    fn text(&self, el: &Element, k: &str) -> String {
        let Some(prop) = find_prop(el, k) else { return String::new() };
        if let PropValue::Expr(e) = &prop.value {
            if let ExprKind::Ident(name) = &e.kind {
                if let Some(value) = self.env.get(name) {
                    return value.to_owned();
                }
            }
        }
        keyword(el, k).into_owned()
    }
    fn expand<'a>(
        &mut self,
        nodes: &'a [Node],
        out: &mut Vec<Item<'a>>,
        depth: usize,
    ) -> Result<(), String> {
        if depth > 32 {
            return Err("composed layout exceeds 32 levels".into());
        }
        for n in nodes {
            self.remaining = self
                .remaining
                .checked_sub(1)
                .ok_or("layout expansion exceeds 8192 nodes")?;
            match n {
                Node::Element(el) => {
                    let mut item = Item::new(el, self)?;
                    if !is_viewport(el) {
                        self.expand(&el.children, &mut item.children, depth + 1)?;
                    }
                    out.push(item);
                }
                Node::If {
                    cond_raw,
                    then,
                    els,
                    ..
                } => {
                    let selected = condition(
                        cond_raw,
                        self.env,
                        self.dims.window_w.unwrap() as i32,
                        self.dims.window_h.unwrap() as i32,
                    );
                    self.expand(
                        if selected {
                            then
                        } else {
                            els.as_deref().unwrap_or_default()
                        },
                        out,
                        depth + 1,
                    )?;
                }
                Node::For {
                    iter,
                    body,
                    pattern,
                    ..
                } => {
                    let ExprKind::Range {
                        start,
                        end,
                        inclusive,
                    } = &iter.kind
                    else {
                        return Err("composed for needs a bounded range".into());
                    };
                    let integer = |e: &Expr| match e.kind {
                        ExprKind::Literal(Literal::Int(i)) => Ok(i),
                        _ => Err("range bounds must be integers"),
                    };
                    let (a, b) = (
                        integer(start)?,
                        integer(end)?.saturating_add(i64::from(*inclusive)),
                    );
                    if b.saturating_sub(a) > 1024 {
                        return Err("range exceeds 1024 rows".into());
                    }
                    let mut local = self.env.clone();
                    for i in a..b {
                        local.vars.insert(pattern.clone(), i.to_string());
                        let mut nested = Eval {
                            env: &local,
                            values: style::ReactiveEnv {
                                signals: (*local.vars).clone(),
                            },
                            dims: self.dims.clone(),
                            remaining: self.remaining,
                            comfort: self.comfort,
                        };
                        nested.expand(body, out, depth + 1)?;
                        self.remaining = nested.remaining;
                    }
                }
                _ => return Err("unsupported dynamic layout statement".into()),
            }
        }
        Ok(())
    }
}

// Layout is discarded on signal, tween and viewport changes. Reuse the
// resolved paint inputs over a glide, never the animated output or its clip.
struct DrawStyle {
    ink: Ink,
    opacity: f32,
    scale: f32,
    hover: Option<u32>,
    tracks_hover: bool,
    flow: f32,
    animate_in: String,
    /// A plain flat button with nothing that reaches far beyond it.
    flat_button: bool,
    shadow: Option<Shade>,
    text_shadow: Option<Shade>,
    /// Whether the element answers a right click, Escape or covers what is under it.
    menu: bool,
    escape: bool,
    occlude: bool,
    reflect: bool,
    /// Whether `material_control` may draw the element.
    control: bool,
    /// What a flat button draws besides its surface.
    flat: Option<Flat>,
    /// Whether the element clips its children, and the radius of that clip.
    clips: bool,
    clip_radius: f32,
    hover_scale: f32,
    transition: Option<f32>,
    eased: bool,
    delay: f32,
    fade_in: f32,
    /// The authored colour of a Text, and how its lines sit.
    color: Option<u32>,
    align: Align,
    v_align: Align,
    spacing: f32,
    rich: bool,
    auto_ink: bool,
    shimmer: bool,
    /// Whether the element is a group that takes clicks, and its font.
    group: bool,
    face: String,
    /// The corner radius, and what an Image draws.
    radius: f32,
    image: Option<Box<ImageLook>>,
}
/// What an Image reads from its props on every frame.
struct ImageLook {
    src: String,
    clicks: bool,
    blur: usize,
    auto: bool,
    fit: String,
    turn: f32,
    turns: bool,
    spin: f32,
    gaze: f32,
    blink: bool,
}
/// The authored look of a `variant: "flat"` button.
#[derive(Clone, Copy)]
struct Flat {
    enabled: bool,
    radius: f32,
    ink: Option<u32>,
    /// Where left-aligned text starts.
    lead: Option<f32>,
    /// Whether `response` only follows press and hover.
    plain: bool,
}
/// A CSS shadow as the frame draws it.
#[derive(Clone, Copy)]
struct Shade {
    dx: f32,
    dy: f32,
    spread: f32,
    blur: f32,
    color: u32,
}
impl Shade {
    fn of(el: &Element, key: &str) -> Option<Self> {
        let s = style::parse_css_shadow(&style::string_ref(el, key)?)?;
        Some(Shade { dx: s.dx, dy: s.dy, spread: s.spread, blur: s.blur, color: packed(s.color) })
    }
}
#[derive(Clone, Copy, PartialEq)]
enum Align {
    Start,
    Middle,
    End,
}
impl DrawStyle {
    fn resolve(el: &Element, ev: &Eval<'_>) -> Self {
        let mut ink = Ink::from(el, 1.);
        // `solid` (percent) makes a translucent surface that much more opaque.
        let solid = ev.number(el, "solid", 0.).clamp(0., 100.) / 100.;
        if solid > 0. {
            let firm = |c: u32| firm(c, solid);
            ink.fill = firm(ink.fill);
            ink.end = ink.end.map(firm);
        }
        if el.name == "Divider" {
            ink.fill = color(el, "color").unwrap_or(0xff777777);
        }
        let has = |k: &str| find_prop(el, k).is_some();
        let text = el.name == "Text";
        let radius = lit(el, "radius", 0.);
        let word = |k: &str| if text { keyword(el, k) } else { Cow::Borrowed("") };
        let control = matches!(el.name.as_str(),
            "Button" | "Input" | "TextField" | "TextInput" | "Slider" | "Toggle" | "Switch" | "Checkbox" | "Radio" |
            "RadioButton" | "ProgressBar" | "SegmentedControl") || has("material") || has("effect");
        Self {
            shadow: Shade::of(el, "shadow"),
            text_shadow: if text { Shade::of(el, "textShadow") } else { None },
            menu: has("onRightClick"),
            escape: has("onEscape"),
            occlude: flag(el, "occlude") && el.name != "Glass",
            reflect: flag(el, "reflect"),
            control,
            flat: (el.name == "Button" && keyword(el, "variant") == "flat").then(|| Flat {
                enabled: materials::enabled(el, ev.env),
                radius: ev.number(el, "radius", 0.),
                ink: color(el, "textColor").or_else(|| color(el, "color")),
                lead: (keyword(el, "align") == "left").then(|| ev.number(el, "paddingLeft", 12.)),
                plain: !has("glassTransition") && !has("glassEffectID"),
            }),
            clips: el.name == "Scroll" || keyword(el, "overflow") == "clip",
            clip_radius: lit(el, "clipRadius", radius).max(0.),
            hover_scale: lit(el, "hoverScale", 1.),
            transition: style::f32_prop(el, "transition").filter(|x| x.is_finite()),
            eased: lit(el, "transitionEase", 0.) == 2.,
            delay: lit(el, "delay", 0.),
            fade_in: lit(el, "fadeIn", 0.),
            color: if text { color(el, "color") } else { None },
            align: match &*word("align") {
                "center" => Align::Middle,
                "right" => Align::End,
                _ => Align::Start,
            },
            v_align: match &*word("vAlign") {
                "center" | "middle" => Align::Middle,
                "bottom" => Align::End,
                _ => Align::Start,
            },
            spacing: if text { lit(el, "lineSpacing", 0.).max(0.) } else { 0. },
            rich: text && flag(el, "rich"),
            auto_ink: text && keyword(el, "color") == "auto",
            shimmer: text && flag(el, "shimmer"),
            ink,
            opacity: ev.number(el, "opacity", 1.).clamp(0., 1.),
            scale: lit(el, "scale", 1.),
            hover: color(el, "hoverBackground"),
            tracks_hover: find_prop(el, "hoverScale").is_some() || find_prop(el, "hoverBackground").is_some(),
            flow: lit(el, "borderFlow", 0.),
            animate_in: keyword(el, "animateIn").into_owned(),
            group: group_click(el) && el.name != "Image",
            face: if text || el.name == "Button" { face(el) } else { String::new() },
            radius,
            image: (el.name == "Image").then(|| Box::new(ImageLook {
                src: style::string_prop(el, "src").or_else(|| style::string_prop(el, "source")).unwrap_or_default(),
                clicks: has("onClick"),
                blur: ev.number(el, "blur", 0.).clamp(0., 64.).round() as usize,
                auto: color(el, "tint").or_else(|| color(el, "color")) == Some(AUTO_INK),
                fit: style::enum_member(el, "fillMode").unwrap_or_default(),
                turn: lit(el, "rotation", 0.),
                turns: has("hoverRotate"),
                spin: lit(el, "spin", 0.),
                gaze: lit(el, "gaze", 0.).clamp(0., 64.),
                blink: lit(el, "blink", 0.) > 0.,
            })),
            flat_button: el.name == "Button"
                && keyword(el, "variant") == "flat"
                && !el.props.iter().any(|p| matches!(p.name.as_str(),
                    "onEscape" | "onRightClick" | "modal" | "shadow" | "reflect" | "rotation" | "filterBlur" | "hoverScale" | "material")),
        }
    }
}
struct Item<'a> {
    paint: std::cell::OnceCell<DrawStyle>,
    /// What is left to do for this row of a list while it is out of view.
    away: Option<Box<frames::Away<'a>>>,
    el: &'a Element,
    children: Vec<Item<'a>>,
    rect: Rect,
    pad: Edges,
    margin: Edges,
    gap: f32,
    label: String,
    lines: Vec<String>,
    size: f32,
    bold: bool,
    content: f32,
    /// How far a Scroll with `runUnder` goes on under what follows it in its column.
    under: f32,
    sticky: bool,
    focus: u32,
    /// Laid-out paragraph of a `rich` Text, and the small `note` (a time) at its end.
    rich: Option<Rc<rich::Rich>>,
    note: String,
    /// Delivery marks after the note: 1 sent, 2 delivered, 3 read.
    ticks: u8,
    /// Inside a column that takes the width of its content: do not fill the space either.
    hug: bool,
    /// Width given by the column it fills (`fillWidth`).
    fill: Option<f32>,
    /// Safe vertical extent of a passive row, relative to its origin.
    paint_span: Option<(f32, f32)>,
    /// Vertical extent of a subtree whose only targets are hover areas and flat buttons.
    rest_span: Option<(f32, f32)>,
    /// The targets of such a subtree, relative to its parent, in drawing order.
    resting: std::cell::OnceCell<Vec<(&'a Element, String, Rect, i32)>>,
}
impl<'a> Item<'a> {
    // Conditions have already been expanded. Only the uppermost modal owns
    // pointer feedback, even in the first frame of its entrance animation.
    fn modal_start(&self) -> Option<usize> {
        self.children.iter().rev().find_map(Item::modal_start).or_else(|| {
            (self.el.name == "Button" && flag(self.el, "modal")).then(|| element_key(self.el))
        })
    }

    fn new(el: &'a Element, ev: &Eval) -> Result<Self, String> {
        if el.name == "Canvas" {
            only(el, &["id", "x", "y", "width", "height"])?;
            if !el.children.is_empty() || crate::id_name(el).is_none() {
                return Err("invalid Canvas layer".into());
            }
        }
        if !is_viewport(el) {
            if !matches!(
                el.name.as_str(),
                "Stack"
                    | "VStack"
                    | "HStack"
                    | "ZStack"
                    | "Grid"
                    | "Scroll"
                    | "Spacer"
                    | "Divider"
                    | "Rectangle"
                    | "Waveform"
                    | "Ticks"
                    | "Ring"
                    | "Steps"
                    | "Rect"
                    | "Box"
                    | "Gradient"
                    | "Glass"
                    | "Image"
                    | "Text"
                    | "Button"
                    | "Input"
                    | "TextField"
                    | "Slider"
                    | "Switch"
                    | "Radio"
                    | "RadioButton"
                    | "Checkbox"
                    | "ProgressBar"
                    | "SegmentedControl"
                    | "Segment"
                    | "TextInput"
                    | "Toggle"
                    | "MouseArea"
                    | "Video"
            ) {
                return Err(format!("unsupported composed element {}", el.name));
            }
            supported(
                el,
                &[
                    "id",
                    "x",
                    "y",
                    "width",
                    "height",
                    "minLength",
                    "orientation",
                    "gap",
                    "spacing",
                    "rowGap",
                    "padding",
                    "paddingLeft",
                    "paddingRight",
                    "paddingTop",
                    "paddingBottom",
                    "margin",
                    "marginTop",
                    "marginBottom",
                    "marginLeft",
                    "marginRight",
                    "align",
                    "alignment",
                    "vAlign",
                    "justify",
                    "wrap",
                    "lineSpacing",
                    "flexGrow",
                    "freeLayout",
                    "position",
                    "top",
                    "z",
                    "columns",
                    "colSpan",
                    "cellHeight",
                    "overflow",
                    "clipRadius",
                    "fadeEdges",
                    "wheelPace",
                    "runUnder",
                    "anchor",
                    "fillWidth",
                    "opacity",
                    "focusItem",
                    "focusTick",
                    "focusTint",
                    "holdItem",
                    "holdFrom",
                    "holdTick",
                    "onReachStart",
                    "onReachEnd",
                    "controls",
                    "radius",
                    "radiusTL",
                    "radiusTR",
                    "radiusBR",
                    "radiusBL",
                    "fill",
                    "background",
                    "color",
                    "textColor",
                    "gradientFrom",
                    "gradientTo",
                    "gradientMid",
                    "gradientDir",
                    "borderWidth",
                    "borderColor",
                    "borderStyle",
                    "borderDash",
                    "borderGap",
                    "borderFlow",
                    "shadow",
                    "textShadow",
                    "shimmer",
                    "shimmerColor",
                    "scale",
                    "rotation",
                    "hoverRotate",
                    "hoverReach",
                    "gaze",
                    "blink",
                    "backdrop",
                    "spin",
                    "hoverScale",
                    "hoverBackground",
                    "transition",
                    "transitionEase",
                    "filterBlur",
                    "blur",
                    "blendMode",
                    "sheen",
                    "reflect",
                    "reflectHeight",
                    "reflectOpacity",
                    "animateIn",
                    "animateOrigin",
                    "occlude",
                    "modal",
                    "modalInput",
                    "fadeIn",
                    "size",
                    "fontSize",
                    "font",
                    "fontFamily",
                    "bold",
                    "weight",
                    "placeholder",
                    "onClick",
                    "href",
                    "pickFile",
                    "pickFilter",
                    "pickMany",
                    "filesSignal",
                    "dragSignal",
                    "onFiles",
                    "focusRingColor",
                    "focusRing",
                    "focusRingWidth",
                    "trackColor",
                    "fillColor",
                    "knobColor",
                    "onColor",
                    "offColor",
                    "isOn",
                    "bind",
                    "min",
                    "max",
                    "cursor",
                    "effect",
                    "metalPreset",
                    "material",
                    "flow",
                    "flowSpeed",
                    "metalness",
                    "iridescence",
                    "glassEffectID",
                    "glassVisibility",
                    "reduceMotion",
                    "selected",
                    "checked",
                    "group",
                    "onChange",
                    "onSubmit",
                    "password",
                    "value",
                    "enabled",
                    "label",
                    "glassGroup",
                    "glassUnion",
                    "glassNamespace",
                    "glassTransition",
                    "glassAppearance",
                    "glassShadow",
                    "glassStyle",
                    "glassShape",
                    "glassSpacing",
                    "interactive",
                    "tintRed",
                    "tintGreen",
                    "tintBlue",
                    "specular",
                    "rimWidth",
                    "dispersion",
                    "saturation",
                    "bevel",
                    "tint",
                    "tintOpacity",
                    "refraction",
                    "blur",
                    "noise",
                    "pointerLight",
                    "lightStrength",
                    "dragXSignal",
                    "dragYSignal",
                    "dragDySignal",
                    "dropSignal",
                    "propagatingEvents",
                    "thickness",
                    "src",
                    "source",
                    "fillMode",
                    "variant",
                    "icon",
                    "rich",
                    "note",
                    "noteColor",
                    "ticks",
                    "linkColor",
                    "maxWidth",
                    "maxHeight",
                    "minHeight",
                    "onRightClick",
                    "onEscape",
                    "menuXSignal",
                    "menuYSignal",
                    "delay",
                    "solid",
                    "textScale",
                    "emojiFont",
                    "textFont",
                    "tween",
                    "tweenMs",
                    "reduceMotion",
                    "contrast",
                    "accent",
                    "progress",
                    "fillColor",
                    "count",
                    "seen",
                    "smooth",
                    "index",
                    "duration",
                    "running",
                    "mark",
                    "onEnd",
                    "muted",
                    "loop",
                    "playing",
                    "speed",
                    "progressSignal",
                    "clockSignal",
                    "seekSignal",
                    "onEnded",
                    "onClose",
                ],
            )?;
            if find_prop(el, "href").is_some() {
                navigation::button_href(el)?;
                if native_kind(el).is_some() {
                    return Err("Button href needs a composed button".into());
                }
            }
        }
        let label = match &el.positional {
            Some(expr) if plain_label(expr) => render_label(expr, ev.env),
            Some(_) => return Err("unsupported composed label".into()),
            None => String::new(),
        };
        if label.contains('\0') || label.len() > 65535 {
            return Err("invalid composed label".into());
        }
        let size = ev
            .number(el, "size", if find_prop(el, "fontSize").is_some() { ev.number(el, "fontSize", 15.) } else { 15. })
            .clamp(1., 512.)
            * if el.name == "Text" { ev.comfort.text } else { 1. };
        let bold = flag(el, "bold") || keyword(el, "weight") == "bold";
        Ok(Self {
            el,
            away: None,
            children: Vec::new(),
            rect: Rect::default(),
            pad: sides(el, "padding"),
            margin: sides(el, "margin"),
            gap: ev.number(el, "spacing", ev.number(el, "gap", 0.)),
            label,
            lines: Vec::new(),
            size,
            bold,
            content: 0.,
            under: 0.,
            rich: None,
            hug: false,
            fill: None,
            paint_span: None,
            rest_span: None,
            resting: Default::default(),
            paint: Default::default(),
            ticks: ev.number(el, "ticks", 0.).clamp(0., 5.) as u8,
            note: if find_prop(el, "note").is_some() { ev.text(el, "note") } else { String::new() },
            sticky: keyword(el, "position") == "sticky",
            focus: color(el, "focusRingColor")
                .or_else(|| color(el, "focusRing"))
                .unwrap_or(0),
        })
    }
    /// Compute these bounds once per layout. Never skip a subtree that owns
    /// input, runs an animation, or could draw outside the measured extent.
    fn measure_rows(&mut self, inside: bool) -> Option<(f32, f32)> {
        let mut span = (0.0_f32, self.rect.h);
        if self.el.name == "Text" {
            span.1 = span.1.max(self.pad.1 + self.size * 1.25 + lit(self.el, "lineSpacing", 0.).max(0.));
        }
        let mut passive = matches!(self.el.name.as_str(),
            "VStack" | "HStack" | "ZStack" | "Stack" | "Grid" | "Text" | "Rectangle" | "Spacer" | "Image")
            && !self.sticky
            && !self.el.props.iter().any(|p| matches!(p.name.as_str(),
                "onEscape" | "onRightClick" | "onClick" | "hoverBackground" | "hoverScale" | "interactive" |
                "scale" | "rotation" | "shadow" | "textShadow" | "rich" | "reflect" | "filterBlur" | "animateIn" | "fadeIn" |
                "onEnd" | "pointerLight" | "material" | "effect" | "spin" | "hoverRotate" | "borderFlow" | "shimmer" |
                "gaze" | "blink"));
        let inside = inside || self.el.name == "Scroll";
        for child in &mut self.children {
            let extent = child.measure_rows(inside);
            if inside {
                child.paint_span = extent;
            }
            if let Some((top, bottom)) = extent {
                span.0 = span.0.min(child.rect.y + top);
                span.1 = span.1.max(child.rect.y + bottom);
            } else {
                passive = false;
            }
        }
        passive.then_some(span)
    }
    /// Bounds of subtrees that, out of view, only need their targets kept in order.
    fn measure_rest(&mut self, inside: bool) -> Option<(f32, f32)> {
        let el = self.el;
        let button = el.name == "Button" && keyword(el, "variant") == "flat";
        let mut plain = (button || matches!(el.name.as_str(),
            "VStack" | "HStack" | "ZStack" | "Stack" | "Grid" | "Text" | "Rectangle" | "Spacer" | "Image" | "Divider"))
            && !self.sticky
            && (button || find_prop(el, "onClick").is_none() || group_click(el))
            && !el.props.iter().any(|p| matches!(p.name.as_str(),
                "onEscape" | "onRightClick" | "modal" | "interactive" | "scale" | "rotation" | "textShadow" | "rich" |
                "reflect" | "filterBlur" | "onEnd" | "pointerLight" | "material" | "effect" | "spin" | "hoverRotate" |
                "borderFlow" | "shimmer" | "glassEffectID" | "glassTransition" | "gaze" | "blink"));
        let mut reach = 16.;
        if let Some(s) = style::string_ref(el, "shadow").and_then(|s| style::parse_css_shadow(&s)) {
            reach += s.dy.abs() + s.blur.abs() + s.spread.abs();
        }
        let grow = lit(el, "hoverScale", 1.);
        if grow != 1. {
            plain &= (0.5..=1.5).contains(&grow);
            reach += self.rect.h * (grow - 1.).abs();
        }
        let mut span = (-reach, self.rect.h.max(self.pad.1 + self.size * 1.25) + reach);
        let inside = (inside || el.name == "Scroll") && lit(el, "scale", 1.) == 1. && grow == 1. && lit(el, "rotation", 0.) == 0.;
        if !button {
            for child in &mut self.children {
                let extent = child.measure_rest(inside);
                if inside {
                    child.rest_span = extent;
                }
                match extent {
                    Some((top, bottom)) => {
                        span.0 = span.0.min(child.rect.y + top - reach);
                        span.1 = span.1.max(child.rect.y + bottom + reach);
                    }
                    None => plain = false,
                }
            }
        }
        plain.then_some(span)
    }
    fn collect_resting(&self, origin: (f32, f32), out: &mut Vec<(&'a Element, String, Rect, i32)>) {
        let el = self.el;
        let r = self.rect.offset(origin.0, origin.1);
        if el.name == "Button" {
            out.push((el, self.label.clone(), r, 7));
            return;
        }
        // Text and pictures out of view leave no target behind.
        if el.name == "Text" || el.name == "Image" {
            return;
        }
        if find_prop(el, "hoverScale").is_some() || find_prop(el, "hoverBackground").is_some() {
            out.push((el, self.label.clone(), r, 4));
        }
        if group_click(el) {
            out.push((el, self.label.clone(), r, 5));
        }
        for child in &self.children {
            child.collect_resting((r.x, r.y), out);
        }
    }
    /// How wide the note is, with its delivery marks.
    fn note_width(&self, ev: &Eval) -> f32 {
        let size = NOTE_SIZE * ev.comfort.text;
        line_width(&self.note, size, false) + if self.ticks > 0 { size * 1.45 + 4. } else { 0. }
    }
    fn measure(&mut self, ev: &Eval, aw: f32, ah: f32, row_parent: bool) {
        let el = self.el;
        let (l, t, r, b) = self.pad;
        let (ml, mt, mr, mb) = self.margin;
        let w = self.fill.or_else(|| ev.dim(el, "width", aw));
        let h = ev.dim(el, "height", ah);
        let inner = (w.unwrap_or(aw - ml - mr) - l - r).max(1.);
        let high = (h.unwrap_or(ah - mt - mb) - t - b).max(1.);
        let row = horizontal(el);
        let axis = keyword(
            el,
            if el.name == "Stack" {
                "align"
            } else {
                "alignment"
            },
        );
        let stretch = axis == "stretch";
        if el.name == "SegmentedControl" {
            self.rect.w = w.unwrap_or(inner);
            self.rect.h = h.unwrap_or(40.);
            return;
        }
        let stack = matches!(
            el.name.as_str(),
            "Stack" | "VStack" | "HStack" | "ZStack" | "Grid" | "Scroll"
        );
        // A stack without a fixed height may still ask for a least height.
        let least = if stack && h.is_none() && el.name != "Scroll" {
            ev.dim(el, "minHeight", ah)
        } else {
            None
        };
        let mut cw = 0f32;
        let mut ch = 0f32;
        let hug = row_parent || self.hug;
        for child in &mut self.children {
            child.hug = hug && !row && w.is_none() && !stretch;
            child.measure(ev, inner, high, row);
        }
        let gap = self.gap;
        if flag(el, "freeLayout") {
            for c in &mut self.children {
                c.rect.x = ev.number(c.el, "x", 0.);
                c.rect.y = ev.number(c.el, "y", 0.);
                cw = cw.max(c.rect.x + c.rect.w);
                ch = ch.max(c.rect.y + c.rect.h);
            }
        } else if el.name == "ZStack" {
            // Without a size of its own it fills the space, except in a column that hugs its content.
            let (inner, high) = if self.hug {
                let wide = self.children.iter().map(|c| c.rect.w + c.margin.0 + c.margin.2).fold(0., f32::max);
                let tall = self.children.iter().map(|c| c.rect.h + c.margin.1 + c.margin.3).fold(0., f32::max);
                (if w.is_none() { wide } else { inner }, if h.is_none() { tall } else { high })
            } else {
                (inner, high)
            };
            for c in &mut self.children {
                c.fill_width(ev, inner, high);
                let (a, b, d, e) = c.margin;
                c.rect.x = if axis.ends_with("leading") {
                    a
                } else if axis.ends_with("trailing") {
                    inner - c.rect.w - d
                } else {
                    (inner - c.rect.w + a - d) * 0.5
                };
                c.rect.y = if axis.starts_with("top") {
                    b
                } else if axis.starts_with("bottom") {
                    high - c.rect.h - e
                } else {
                    (high - c.rect.h + b - e) * 0.5
                };
            }
            cw = inner;
            ch = high;
        } else if el.name == "Grid" {
            let mut tracks: Vec<f32> = keyword(el, "columns")
                .split_whitespace()
                .filter_map(|s| s.trim_end_matches("fr").parse().ok())
                .filter(|v: &f32| v.is_finite() && *v > 0.)
                .take(128)
                .collect();
            if tracks.is_empty() {
                tracks.push(1.);
            }
            let unit =
                (inner - gap * (tracks.len() - 1) as f32).max(1.) / tracks.iter().sum::<f32>();
            let height = ev.number(el, "cellHeight", 44.);
            let (mut col, mut line) = (0, 0);
            for c in &mut self.children {
                let span = (lit(c.el, "colSpan", 1.) as usize).clamp(1, tracks.len());
                if col + span > tracks.len() {
                    col = 0;
                    line += 1;
                }
                let x = tracks[..col].iter().sum::<f32>() * unit + gap * col as f32;
                let width =
                    tracks[col..col + span].iter().sum::<f32>() * unit + gap * (span - 1) as f32;
                c.rect = Rect::new(x, line as f32 * (height + gap), width, height);
                col += span;
                ch = c.rect.y + height;
            }
            cw = inner;
        } else if row && flag(el, "wrap") {
            let mut x = 0.;
            let mut y = 0.;
            let mut line = 0f32;
            for c in &mut self.children {
                if x > 0. && x + c.rect.w > inner {
                    x = 0.;
                    y += line + ev.number(el, "rowGap", gap);
                    line = 0.;
                }
                c.rect.x = x;
                c.rect.y = y;
                x += c.rect.w + gap;
                line = line.max(c.rect.h);
            }
            cw = inner;
            ch = y + line;
        } else if !self.children.is_empty() {
            let mut used = gap * (self.children.len() - 1) as f32;
            let mut cross = 0f32;
            let mut weight = 0.;
            for c in &self.children {
                let (a, b, d, e) = c.margin;
                used += if row {
                    c.rect.w + a + d
                } else {
                    c.rect.h + b + e
                };
                cross = cross.max(if row {
                    c.rect.h + b + e
                } else {
                    c.rect.w + a + d
                });
                weight += c.grow(row);
            }
            let main = if row { inner } else { high };
            let free = if row || h.is_some() {
                (main - used).max(0.)
            } else if let Some(least) = least {
                (least - t - b - used).max(0.)
            } else {
                0.
            };
            let mut pos = if keyword(el, "justify") == "center" && weight == 0. {
                free * 0.5
            } else {
                0.
            };
            let extent = if row && h.is_some() {
                high
            } else if !row && (w.is_some() || !hug) {
                inner
            } else {
                cross
            };
            for c in &mut self.children {
                let (a, b, d, e) = c.margin;
                let grow = if weight > 0. {
                    free * c.grow(row) / weight
                } else {
                    0.
                };
                if row {
                    if grow > 0. && c.el.name == "Text" {
                        // Its lines were cut for the width it had before the row shared out the rest.
                        let wide = c.rect.w + grow;
                        c.fill = Some(wide);
                        c.measure(ev, wide, high, false);
                        c.rect.w = wide;
                    } else {
                        c.rect.w += grow;
                    }
                    if (stretch || c.el.name == "Divider") && find_prop(c.el, "height").is_none() {
                        c.rect.h = (extent - b - e).max(1.)
                    }
                    c.rect.x = pos + a;
                    let slack = extent - c.rect.h - b - e;
                    c.rect.y = b + match &*axis {
                        "end" | "bottom" => slack,
                        "start" | "top" | "stretch" => 0.,
                        _ => slack * 0.5,
                    };
                    pos += a + c.rect.w + d + gap;
                } else {
                    c.rect.h += grow;
                    if (stretch || c.el.name == "Divider") && find_prop(c.el, "width").is_none() {
                        c.rect.w = (extent - a - d).max(1.);
                    }
                    c.fill_width(ev, extent, high);
                    c.reach_edge(extent - a - d);
                    let slack = extent - a - d - c.rect.w;
                    c.rect.x = a + match &*axis {
                        "center" => slack * 0.5,
                        "trailing" | "end" => slack,
                        _ => 0.,
                    };
                    c.rect.y = pos + b;
                    pos += b + c.rect.h + e + gap;
                }
            }
            if row {
                cw = pos - gap;
                ch = extent;
            } else {
                ch = pos - gap;
                cw = extent;
            }
        } else {
            let text = line_width(&self.label, self.size, self.bold);
            (cw, ch) = match el.name.as_str() {
                "Text" if flag(el, "rich") => {
                    let max = ev.dim(el, "maxWidth", inner).unwrap_or(inner).min(inner).max(20.);
                    self.rich = (!self.label.is_empty()).then(|| rich::layout(&self.label, self.size, max)).flatten();
                    let note = if self.note.is_empty() && self.ticks == 0 { 0. } else { self.note_width(ev) + 10. };
                    match &self.rich {
                        Some(t) if t.end.0 + note <= max => (t.width.max(t.end.0 + note), t.height),
                        Some(t) => (t.width.max(note), t.height + (NOTE_SIZE * ev.comfort.text * 1.4).ceil()),
                        None => (note, (NOTE_SIZE * ev.comfort.text * 1.5).ceil()),
                    }
                }
                // An Image with one side given takes the other from the picture.
                "Image" if w.is_none() != h.is_none() => match natural_size(&image_source(el, &self.label)) {
                    Some((pw, ph)) if h.is_none() => {
                        let high = w.unwrap_or(1.) * ph / pw.max(1.);
                        let most = ev.number(el, "maxHeight", 32767.);
                        (0., high.min(most).max(ev.number(el, "minHeight", 0.)).round())
                    }
                    Some((pw, ph)) => ((h.unwrap_or(1.) * pw / ph.max(1.)).min(ev.number(el, "maxWidth", 32767.)).round(), 0.),
                    None => (ev.number(el, "minHeight", 0.), ev.number(el, "minHeight", 0.)),
                },
                "Text" => {
                    let mode = if flag(el, "wrap") {
                        Cow::Borrowed("word")
                    } else {
                        keyword(el, "wrap")
                    };
                    self.lines = text_lines(&self.label, &mode, &mut self.size, self.bold, inner);
                    let count = self.lines.len() as f32;
                    let width = self
                        .lines
                        .iter()
                        .map(|s| line_width(s, self.size, self.bold))
                        .fold(0., f32::max);
                    (
                        width,
                        (self.size * 1.25).ceil() * count
                            + (count - 1.).max(0.) * lit(el, "lineSpacing", 0.).max(0.),
                    )
                }
                "Input" | "TextField" | "TextInput" => (180., 38.),
                "Switch" => (50., 28.),
                "Radio" | "RadioButton" | "Checkbox" => (text + 42., 36.),
                "ProgressBar" => (inner, 14.),
                "SegmentedControl" => (inner, 40.),
                "Button" => {
                    // A flat wordmark sets its own side padding. Without that, keep the old inset.
                    let lead = if padded(el, "Left") { l } else { 16. };
                    let trail = if padded(el, "Right") { r } else { 16. };
                    ((text + lead + trail).max(48.), 36.)
                }
                "Slider" => (inner, 28.),
                "Toggle" => (46., 26.),
                "Divider" => {
                    if row_parent {
                        (lit(el, "thickness", 1.), 1.)
                    } else {
                        (inner, lit(el, "thickness", 1.))
                    }
                }
                "Spacer" => {
                    if row_parent {
                        (lit(el, "minLength", 0.), 0.)
                    } else {
                        (0., lit(el, "minLength", 0.))
                    }
                }
                "Scene3D" | "Scene25D" | "Canvas" => (inner, 240.),
                _ => (0., 0.),
            };
        }
        self.content = ch + t + b;
        let full = stack && !row_parent && axis == "stretch";
        self.rect.w = w.unwrap_or(if full { inner + l + r } else { cw + l + r });
        self.rect.h = h.unwrap_or_else(|| self.content.max(least.unwrap_or(0.)));
        if stack && !row && el.name != "ZStack" && el.name != "Grid" && !flag(el, "freeLayout") {
            let end = self.rect.h - t;
            for c in self.children.iter_mut().filter(|c| c.el.name == "Scroll" && flag(c.el, "runUnder")) {
                c.under = (end - c.rect.y - c.rect.h).max(0.);
            }
        }
        for child in &mut self.children {
            child.rect = child.rect.offset(l, t);
        }
    }
    /// `fillWidth`: once its column or ZStack knows how wide it is, a narrower child is laid out again
    /// at that width (its own `width` is the least it asks for).
    fn fill_width(&mut self, ev: &Eval, width: f32, high: f32) {
        let width = width - self.margin.0 - self.margin.2;
        if !flag(self.el, "fillWidth") || width <= self.rect.w {
            return;
        }
        let grown = self.rect.h;
        self.fill = Some(width);
        self.measure(ev, width, high, false);
        self.rect.h = grown.max(self.rect.h);
    }
    /// A text with a time takes the whole width of its column, so the time stays at the right edge
    /// even when something else in the bubble (a quote, a link card) is wider than the text.
    fn reach_edge(&mut self, width: f32) {
        if width <= self.rect.w || find_prop(self.el, "width").is_some() {
            return;
        }
        if matches!(self.el.name.as_str(), "VStack" | "Stack") {
            let (l, _, r, _) = self.pad;
            if self.children.iter().any(|c| c.has_note_text()) {
                self.rect.w = width;
                for c in &mut self.children {
                    c.reach_edge(width - l - r - c.margin.0 - c.margin.2);
                }
            }
        } else if self.has_note_text() {
            self.rect.w = width;
        }
    }
    fn has_note_text(&self) -> bool {
        if self.el.name == "Text" {
            return !self.note.is_empty() || self.ticks > 0;
        }
        matches!(self.el.name.as_str(), "VStack" | "Stack") && self.children.iter().any(|c| c.has_note_text())
    }
    fn grow(&self, row: bool) -> f32 {
        if self.el.name == "Spacer"
            && find_prop(self.el, if row { "width" } else { "height" }).is_none()
        {
            1.
        } else {
            lit(self.el, "flexGrow", 0.).max(0.)
        }
    }
}

fn signal(el: &Element, k: &str) -> String {
    signal_ref(el, k).into_owned()
}
fn signal_ref<'a>(el: &'a Element, k: &str) -> Cow<'a, str> {
    let Some(prop) = find_prop(el, k) else { return Cow::Borrowed("") };
    if let PropValue::Expr(e) = &prop.value {
        if let ExprKind::Ident(name) = &e.kind {
            return Cow::Borrowed(name);
        }
    }
    style::string_value(prop).unwrap_or_default()
}
/// `only` for the long list of props a composed element accepts, which every layout checks.
fn supported(el: &Element, names: &[&'static str]) -> Result<(), String> {
    if el.key.is_some() || !el.positionals_rest.is_empty() {
        return only(el, names);
    }
    thread_local! {
        static SET: RefCell<HashSet<&'static str>> = RefCell::default();
    }
    let fine = SET.with(|set| {
        let mut set = set.borrow_mut();
        if set.is_empty() {
            set.extend(names.iter().copied());
        }
        el.props.iter().enumerate().all(|(i, p)| {
            set.contains(p.name.as_str()) && !el.props[..i].iter().any(|q| q.name.len() == p.name.len() && q.name == p.name)
        })
    });
    if fine { Ok(()) } else { only(el, names) }
}
struct Hit<'a> {
    el: &'a Element,
    area: Rect,
    visible: Rect,
    kind: i32,
    label: String,
}
/// The targets of the content of a Scroll.
#[derive(Clone, Copy)]
struct Ride {
    /// Where the content shows.
    area: Rect,
    /// Where the content begins.
    origin: (f32, f32),
    first: usize,
    last: usize,
}
/// A scroll on its way: where it is, where the wheel sent it, and the frame that last moved it.
struct Glide {
    pos: f32,
    goal: f32,
    at: Option<f32>,
    // Programmatic end jumps have a bounded duration even for very tall rows.
    end_jump: Option<(f32, f32)>,
}
/// Time in ms after which about a third of a glide is left.
const GLIDE_PACE: f32 = 92.;

#[derive(Default)]
struct Interaction<'a> {
    browser: bool,
    frames: frames::Frames,
    #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
    layers: Vec<viewports::Layer>,
    hits: Vec<Hit<'a>>,
    /// Whether `hits` holds an editor or a player.
    windows: bool,
    /// Elements with a right-click handler, in drawing order.
    menus: Vec<(&'a Element, Rect)>,
    /// Elements of the last frame that take the Escape key. The last one is on top.
    escapes: Vec<&'a Element>,
    /// Text links of the last frame.
    links: Vec<(Rect, String)>,
    sprites: bool,
    scroll: Vec<(Rect, f32, f32)>,
    scroll_count: usize,
    /// Which element each entry of `scroll` belongs to, and where those off screen were left.
    scroll_ids: Vec<usize>,
    scroll_kept: HashMap<usize, (f32, f32)>,
    /// `focusTick` of each Scroll, and since when (from where) it is on its way to its `focusItem`.
    scroll_focus: HashMap<usize, (f32, Option<(Instant, f32, bool)>)>,
    /// `holdTick` of each Scroll, and where its items were in the last frame.
    scroll_hold: HashMap<usize, (f32, Vec<f32>)>,
    /// Scrolls that say when they come near an end, and whether they said so for the start and the end.
    reach: Vec<(&'a Element, usize, [bool; 2])>,
    /// Ends the wheel came near to since the last frame.
    reached: Vec<(&'a Element, bool)>,
    /// Areas the wheel set in motion, by element.
    glides: HashMap<usize, Glide>,
    /// Where each editor was in the last frame, since when it is there, and whether its window shows.
    editors: HashMap<(usize, usize), (Rect, f32, bool)>,
    /// Editors are about to move: this frame draws their text under their windows and moves nothing,
    /// so that the windows leave the same picture behind.
    lift: bool,
    /// The editors whose windows cover their own text in this frame.
    lifted: Vec<Rect>,
    /// Reduced motion: the wheel jumps instead of gliding.
    still: bool,
    /// The wheel is moving something, so more frames are sure to follow this one.
    moving: bool,
    /// Only the final full-detail frame is outstanding. Input still repaints immediately.
    settling: bool,
    /// Numbers the frames that look different, 1 to 512.
    shown: i32,
    /// The same for paints in which only moving pictures changed.
    turn: i32,
    /// Last wheel step. Frames right after one render at logical resolution.
    wheeled: Option<Instant>,
    wheel_at: (f32, f32),
    pointer: Option<(f32, f32)>,
    modal_pointer: Option<(f32, f32)>,
    modal_start: Option<usize>,
    previous: Option<(f32, f32)>,
    /// Pointer travel since a MouseArea press; a short one is a click.
    travel: f32,
    pressed: bool,
    active: usize,
    feedback: HashMap<usize, motion::Feedback>,
    springs: HashMap<(usize, u8), motion::Spring>,
    contours: HashMap<usize, [motion::Spring; 5]>,
    matched: HashMap<(String, String), usize>,
    focus: usize,
    focus_owner: usize,
    hover: HashMap<(usize, usize), f32>,
    /// When each animated element appeared and the last frame that drew it.
    appeared: HashMap<usize, (f32, u64)>,
    frame_no: u64,
    /// A slider or segmented control being dragged: its hit id and where the pointer holds it
    /// (0..1 along a slider, a fractional segment index on a segmented control).
    fluid: Option<(usize, f32)>,
    elapsed: f32,
    delta: f32,
    animate: bool,
    dark: bool,
    pictures: HashMap<String, Rc<paint::Picture>>,
    /// The pictures take more memory than they may.
    crowded: bool,
    /// Files that hold no picture, as they were when that was found.
    broken: HashMap<String, Option<(std::time::SystemTime, u64)>>,
    /// This frame asks the disk whether the pictures on view were rewritten.
    look: bool,
    /// Milliseconds this frame spent on decoding.
    decoding: f32,
    /// Timed steps: the step they show, how long it ran, the last frame that drew it.
    steps: HashMap<usize, (String, f32, u64)>,
    /// Steps whose time ran out in this frame.
    finished: Vec<&'a Element>,
    /// Native players that reached the end of their clip.
    ended: Vec<usize>,
    /// Platform controls are created once, so conditional branches reuse a
    /// pool of mouse areas and per-element native editors. `map` gives the
    /// hit id (1-based, 0 = parked) for each control index.
    map: Vec<usize>,
    /// Backing pixels per logical pixel of this frame.
    scale: f32,
    /// The outermost Scroll of the frame, whose targets the browser moves as one.
    ride: Option<Ride>,
    #[cfg(feature = "webgpu")]
    sheets: sheet::Sheets,
    /// Whether a Scroll is being drawn, so nested ones ride along with it.
    riding: bool,
    pool_start: usize,
    pool: Vec<(usize, i32)>,
    natives: Vec<(usize, i32, usize)>,
}
// Frame timings only, appended to %TEMP%\mocida-profile.log when MOCIDA_PROFILE is set.
thread_local! {
    static SELF_TIME: RefCell<HashMap<String, (f64, u32)>> = RefCell::new(HashMap::new());
}
/// Device pixels per logical pixel of the window being laid out.
thread_local! {
    /// Device pixels per CSS pixel reported by the browser host.
    static WEB_SCALE: std::cell::Cell<Option<f32>> = const { std::cell::Cell::new(None) };
}

/// Sets the backing scale of browser documents.
#[cfg(feature = "webgpu")]
pub(super) fn set_web_scale(scale: f32) {
    let scale = if scale.is_finite() { scale.clamp(1., 3.) } else { 1. };
    WEB_SCALE.with(|s| s.set(Some(scale)));
}

/// Keeps a browser frame within the pixel budget of the web presenter.
fn web_scale(scale: f32, width: i32, height: i32) -> f32 {
    let area = (width.max(1) as f32) * (height.max(1) as f32);
    scale.min((4_194_304. / area).sqrt()).max(1.)
}

fn content_scale() -> f32 {
    if let Some(scale) = WEB_SCALE.with(|s| s.get()) {
        return scale;
    }
    #[cfg(windows)]
    {
        unsafe { ffi::UINative_Win32ContentDpi() as f32 / 96. }
    }
    #[cfg(not(windows))]
    {
        unsafe { ffi::UINative_ContentScalePercent() as f32 / 100. }
    }
}
/// Set from the desktop-glass watcher when the desktop behind a glass window changed.
#[cfg(all(target_os = "linux", feature = "desktop-glass"))]
static DESKTOP_CHANGED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
#[cfg(all(target_os = "linux", feature = "desktop-glass"))]
fn desktop_changed() {
    DESKTOP_CHANGED.store(true, std::sync::atomic::Ordering::SeqCst);
    unsafe { ffi::UINative_RequestPoll() };
}
/// Whether the desktop behind a glass window changed since the last call.
pub(super) fn take_desktop_change() -> bool {
    #[cfg(all(target_os = "linux", feature = "desktop-glass"))]
    {
        DESKTOP_CHANGED.swap(false, std::sync::atomic::Ordering::SeqCst)
    }
    #[cfg(not(all(target_os = "linux", feature = "desktop-glass")))]
    {
        false
    }
}
fn has_occluding_glass(nodes: &[Node]) -> bool {
    nodes.iter().any(|n| match n {
        Node::Element(el) => (el.name == "Glass" && flag(el, "occlude")) || has_occluding_glass(&el.children),
        Node::If { then, els, .. } => {
            has_occluding_glass(then) || els.as_deref().is_some_and(has_occluding_glass)
        }
        Node::For { body, .. } => has_occluding_glass(body),
        Node::Match { arms, .. } => arms.iter().any(|a| has_occluding_glass(&a.body)),
        _ => false,
    })
}
fn record_self(name: &str, own: Option<Instant>) {
    if let Some(own) = own {
        let ms = own.elapsed().as_secs_f64() * 1000.;
        SELF_TIME.with(|m| {
            let mut m = m.borrow_mut();
            let e = m.entry(name.to_owned()).or_insert((0., 0));
            e.0 += ms;
            e.1 += 1;
        });
    }
}
fn detailed_profile() -> bool {
    static DETAIL: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *DETAIL.get_or_init(|| profiling() && std::env::var("MOCIDA_PROFILE").as_deref() != Ok("frames"))
}
pub(in crate::native) fn profiling() -> bool {
    use std::sync::OnceLock;
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("MOCIDA_PROFILE").is_some())
}
pub(in crate::native) fn profile(tag: &str, start: Instant) {
    if !profiling() || (!detailed_profile() && !matches!(tag, "interval" | "render" | "paint" | "event" | "draw" | "layout" | "place")) {
        return;
    }
    use std::io::Write;
    static LOG: std::sync::OnceLock<Option<std::fs::File>> = std::sync::OnceLock::new();
    let took = start.elapsed().as_secs_f64() * 1000.;
    let log = LOG.get_or_init(|| {
        let path = std::env::temp_dir().join("mocida-profile.log");
        std::fs::OpenOptions::new().create(true).append(true).open(path).ok()
    });
    // One write a frame: a write for each step would show in the times it reports.
    static LINES: std::sync::Mutex<String> = std::sync::Mutex::new(String::new());
    let mut lines = LINES.lock().unwrap_or_else(|e| e.into_inner());
    lines.push_str(&format!("{tag} {took:.2}\n"));
    if tag.starts_with("event") || lines.len() > 1 << 14 {
        if let Some(mut f) = log.as_ref() {
            let _ = f.write_all(lines.as_bytes());
        }
        lines.clear();
    }
}
fn element_key(el: &Element) -> usize {
    el as *const Element as usize
}
const POSITIVE_TARGETS: &[&str] = &[
    "Button",
    "Radio",
    "RadioButton",
    "Slider",
    "Switch",
    "Toggle",
    "Checkbox",
    "SegmentedControl",
    "MouseArea",
];
fn target_kind(name: &str) -> i32 {
    match name {
        "Slider" | "Waveform" => 2,
        "Switch" | "Toggle" | "Checkbox" => 3,
        "SegmentedControl" => 8,
        "MouseArea" | "Image" | "Text" | "Rectangle" | "HStack" | "VStack" | "ZStack" | "Stack" => 5,
        _ => 7,
    }
}
/// Whether a side inset was written, including the shared `padding` and `paddingX`.
fn padded(el: &Element, side: &str) -> bool {
    find_prop(el, "padding").is_some()
        || find_prop(el, "paddingX").is_some()
        || find_prop(el, if side == "Left" { "paddingLeft" } else { "paddingRight" }).is_some()
}
/// A group, label or picture with `onClick` is one pointer target for its whole box.
fn group_click(el: &Element) -> bool {
    find_prop(el, "onClick").is_some()
        && matches!(
            el.name.as_str(),
            "Image" | "Text" | "Rectangle" | "HStack" | "VStack" | "ZStack" | "Stack"
        )
}
/// Spoken name of a clickable group: its own text, or the text drawn inside it.
fn group_name(el: &Element) -> Option<String> {
    // An image path is not a spoken name. Only labels contribute.
    if el.name == "Text" {
        return el
            .positional
            .as_ref()
            .and_then(spoken_label)
            .filter(|text| !text.is_empty());
    }
    let mut parts = Vec::new();
    collect_group_names(&el.children, &mut parts);
    (!parts.is_empty()).then(|| parts.join(" "))
}
/// Labels inside a group, including the ones behind if, for and match.
fn collect_group_names(nodes: &[Node], parts: &mut Vec<String>) {
    for child in nodes {
        match child {
            Node::Element(child) => {
                if let Some(name) = group_name(child) {
                    parts.push(name);
                }
            }
            Node::If { then, els, .. } => {
                collect_group_names(then, parts);
                if let Some(els) = els {
                    collect_group_names(els, parts);
                }
            }
            Node::For { body, .. } => collect_group_names(body, parts),
            Node::Match { arms, .. } => {
                for arm in arms {
                    collect_group_names(&arm.body, parts);
                }
            }
            _ => {}
        }
    }
}
/// Literal label of a positional argument, including a format call around it.
fn spoken_label(expr: &Expr) -> Option<String> {
    if let ExprKind::Call { callee, args, .. } = &expr.kind {
        if is_format_call(callee) && args.len() == 1 {
            return spoken_label(&args[0]);
        }
    }
    let ExprKind::Literal(Literal::Str(text)) = &expr.kind else {
        return None;
    };
    let mut out = String::new();
    for part in &text.parts {
        if let StrPart::Lit(piece) = part {
            out.push_str(piece);
        }
    }
    Some(out)
}
// A composed button already subscribes to enter, leave and move (kind 7).
// Reuse its hit instead of creating a second native window over each menu row.
fn button_tracks_hover(el: &Element) -> bool {
    el.name == "Button" && find_prop(el, "material").is_none()
}
fn native_kind(el: &Element) -> Option<i32> {
    match el.name.as_str() {
        "TextField" | "Input" | "TextInput" => Some(-5),
        // A movie player window; its `src` may be a string signal naming a local file.
        "Video" => Some(-37),
        "Button"
            if find_prop(el, "material").is_some()
                && !matches!(
                    style::string_prop(el, "material").as_deref(),
                    Some("liquid-glass" | "liquid" | "liquid-metal" | "metal")
                ) =>
        {
            Some(-2)
        }
        _ => None,
    }
}
/// Upper bound of pointer targets any branch of `nodes` can produce, plus the
/// native editors each element may need. For bodies are assumed to repeat.
fn reserve_targets<'a>(
    nodes: &'a [Node],
    repeat: usize,
    mouse: &mut usize,
    natives: &mut Vec<(&'a Element, i32)>,
    controls: &mut Vec<&'a Element>,
) {
    for node in nodes {
        match node {
            Node::Element(el) => {
                let name = el.name.as_str();
                // A waveform with `bind` is a slider over its bars.
                let target = POSITIVE_TARGETS.contains(&name)
                    || name == "Waveform" && find_prop(el, "bind").is_some()
                    || group_click(el);
                let mut n = usize::from(target);
                n += usize::from(
                    !button_tracks_hover(el) && (find_prop(el, "hoverScale").is_some()
                        || find_prop(el, "hoverBackground").is_some()),
                );
                n += usize::from(
                    flag(el, "pointerLight")
                        || find_prop(el, "interactive").is_some()
                        || matches!(&*keyword(el, "effect"), "metal" | "liquid-metal")
                        || matches!(&*keyword(el, "material"), "metal" | "liquid-metal"),
                );
                *mouse += n * repeat;
                if target {
                    controls.push(el);
                }
                if let Some(kind) = native_kind(el) {
                    natives.push((el, kind));
                }
                reserve_targets(&el.children, repeat, mouse, natives, controls);
            }
            Node::If { then, els, .. } => {
                reserve_targets(then, repeat, mouse, natives, controls);
                if let Some(els) = els {
                    reserve_targets(els, repeat, mouse, natives, controls);
                }
            }
            Node::For { body, .. } => {
                reserve_targets(body, repeat.saturating_mul(8), mouse, natives, controls)
            }
            _ => {}
        }
    }
}
fn mouse_events(el: &Element, kind: i32) -> i32 {
    match kind {
        1 => 0x1c6,
        2 | 8 => 0x1fe,
        3 | 7 => 0x3e,
        4 => 24,
        5 => 0x1fe,
        6 if find_prop(el, "interactive").is_some() => 0x1fe,
        _ => 56,
    }
}
fn image_source(el: &Element, label: &str) -> String {
    style::string_prop(el, "src")
        .or_else(|| style::string_prop(el, "source"))
        .unwrap_or_else(|| label.to_owned())
}
fn only_video_props(el: &Element) -> Result<(), String> {
    for p in &el.props {
        if !matches!(
            p.name.as_str(),
            "width" | "height" | "src" | "source" | "muted" | "loop" | "radius" | "controls" | "playing" | "speed"
                | "progressSignal" | "clockSignal" | "seekSignal" | "onEnded" | "onClose" | "x" | "y"
        ) {
            return Err(format!("Video: unsupported property {}", p.name));
        }
    }
    Ok(())
}
/// Current clip of a composed Video: the `src` signal's value, or the literal label.
fn video_source(el: &Element, env: &Env) -> String {
    let expr = find_prop(el, "src")
        .or_else(|| find_prop(el, "source"))
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(e),
            _ => None,
        })
        .or(el.positional.as_ref());
    expr.map(|e| render_label(e, env)).unwrap_or_default()
}
/// The host opens movies by absolute drive path. An empty or missing clip parks
/// the player on `assets/blank.mp4`, which every composed player starts from.
fn video_path(src: &str) -> String {
    let cwd = std::env::current_dir().unwrap_or_default();
    let pick = |s: &str| {
        let p = std::path::Path::new(s);
        let full = if p.is_absolute() { p.to_path_buf() } else { cwd.join(p) };
        full.is_file().then(|| full.to_string_lossy().into_owned())
    };
    let chosen = if src.is_empty() { None } else { pick(src) };
    chosen
        .or_else(|| pick("assets/blank.mp4"))
        .unwrap_or_default()
        .replace('/', "\\")
}
fn literal_label(e: &Expr) -> bool {
    matches!(&e.kind, ExprKind::Literal(Literal::Str(t))
        if t.parts.iter().all(|part| matches!(part, StrPart::Lit(_))))
}
/// Authored Image paths, so a browser host can fetch them before mounting.
#[cfg_attr(not(feature = "webgpu"), allow(dead_code))]
pub(super) fn picture_paths(nodes: &[Node], out: &mut Vec<String>) {
    for node in nodes {
        match node {
            Node::Element(el) => {
                if el.name == "Image" {
                    let label = match &el.positional {
                        Some(expr) if literal_label(expr) => render_label(expr, &Env::default()),
                        _ => String::new(),
                    };
                    let src = image_source(el, &label);
                    // A data URL is already in the document; the host does not fetch it.
                    if !src.is_empty() && !src.starts_with("data:") && !out.contains(&src) {
                        out.push(src);
                    }
                }
                picture_paths(&el.children, out);
            }
            Node::If { then, els, .. } => {
                picture_paths(then, out);
                if let Some(els) = els {
                    picture_paths(els, out);
                }
            }
            Node::For { body, .. } => picture_paths(body, out),
            _ => {}
        }
    }
}
/// Decodes every authored Image once, before the first frame, so a missing file fails the mount.
fn collect_pictures(
    nodes: &[Node],
    assets: &Assets,
    out: &mut HashMap<String, Rc<paint::Picture>>,
) -> Result<(), String> {
    for node in nodes {
        match node {
            Node::Element(el) => {
                if el.name == "Image" {
                    // A signal-driven source is decoded when drawn, once it names a file.
                    let label = match &el.positional {
                        Some(expr) if literal_label(expr) => render_label(expr, &Env::default()),
                        _ => String::new(),
                    };
                    let src = image_source(el, &label);
                    if !src.is_empty() && !out.contains_key(&src) {
                        if let Some(picture) = paint::Picture::decode_inline(&src) {
                            out.insert(src, Rc::new(picture?));
                        } else {
                            let path = assets.resolve_image(&src)?;
                            out.insert(src, Rc::new(paint::Picture::decode(&path)?));
                        }
                    }
                }
                collect_pictures(&el.children, assets, out)?;
            }
            Node::If { then, els, .. } => {
                collect_pictures(then, assets, out)?;
                if let Some(els) = els {
                    collect_pictures(els, assets, out)?;
                }
            }
            Node::For { body, .. } => collect_pictures(body, assets, out)?,
            _ => {}
        }
    }
    Ok(())
}
/// How long the frames of a view in motion, with no signal changed, trust what the disk said.
const LOOK_AGAIN: std::time::Duration = std::time::Duration::from_millis(250);
/// Memory the pictures may take before those out of view for a while are let go.
const PICTURES_KEPT: usize = 256 << 20;
impl<'a> Interaction<'a> {
    /// A PNG data URL, decoded once and kept under that source.
    fn inline_picture(&mut self, src: &str) -> Option<Rc<paint::Picture>> {
        if self.broken.contains_key(src) {
            return None;
        }
        let decoded = paint::Picture::decode_inline(src)?;
        match decoded {
            Ok(picture) => {
                let picture = Rc::new(picture);
                self.pictures.insert(src.to_owned(), picture.clone());
                Some(picture)
            }
            Err(_) => {
                self.broken.insert(src.to_owned(), None);
                None
            }
        }
    }
    /// The picture of a file that is not in memory. A small one is decoded now, while the frame has
    /// time for it; any other one comes from the loading threads, a few frames later.
    fn picture(&mut self, src: &str, path: &std::path::Path, shown: (usize, usize)) -> Option<Rc<paint::Picture>> {
        let stamp = paint::file_stamp(path);
        if self.broken.get(src) == Some(&stamp) {
            return None;
        }
        let clip = path.extension().is_some_and(|e| e.eq_ignore_ascii_case("mp4"));
        let small = !clip && stamp.is_some_and(|s| s.1 <= paint::loading::SMALL_FILE);
        let read = if !self.moving && small && self.decoding < paint::loading::FRAME_SHARE {
            let start = Instant::now();
            let read = paint::Picture::decode(path);
            self.decoding += start.elapsed().as_secs_f32() * 1000.;
            Some(read)
        } else {
            paint::loading::take(path, shown)
        };
        match read {
            Some(Ok(picture)) => {
                let picture = Rc::new(picture);
                self.pictures.insert(src.to_owned(), picture.clone());
                Some(picture)
            }
            Some(Err(_)) => {
                self.broken.insert(src.to_owned(), stamp);
                None
            }
            None => {
                // Look again in the next frame.
                self.animate = true;
                None
            }
        }
    }
    /// Lets go of large pictures that were not drawn for a while, when all of them take too much.
    fn forget_pictures(&mut self) {
        // Giving memory back takes time too: one picture a frame.
        if self.frame_no % 256 != 0 && !self.crowded {
            return;
        }
        let held: usize = self.pictures.values().map(|p| p.bytes()).sum();
        self.crowded = held > if self.crowded { PICTURES_KEPT / 2 } else { PICTURES_KEPT };
        if !self.crowded {
            return;
        }
        let oldest = self
            .pictures
            .iter()
            .filter(|(_, p)| p.source_path.is_some() && p.drawn.get() + 120 < self.frame_no && p.bytes() > 256 << 10)
            .min_by_key(|(_, p)| p.drawn.get())
            .map(|(src, _)| src.clone());
        match oldest {
            Some(src) => drop(self.pictures.remove(&src)),
            None => self.crowded = false,
        }
    }
    /// Native editors are windows above the composition. A glass drawn later parks the
    /// editors it covers and leaves their text as labels, so the glass shows it through.
    fn cover_editors(&mut self, frame: &mut Frame, ev: &Eval, cover: Rect) {
        // A film is above the composition too: it ends where the glass begins.
        for hit in self.hits.iter_mut().filter(|h| h.kind == -37) {
            hit.visible = paint::outside(hit.visible, cover).unwrap_or(Rect::new(0., 0., 0., 0.));
        }
        self.park_editors(frame, ev, |seen| {
            let hit = seen.intersection(cover);
            hit.w > 0. && hit.h > 0.
        });
    }
    /// The same for a plain shape, which may only touch one: those it hides whole.
    fn cover_whole(&mut self, frame: &mut Frame, ev: &Eval, cover: Rect) {
        if !self.windows {
            return;
        }
        let whole = |seen: Rect| seen.w > 0. && seen.h > 0. && seen.intersection(cover) == seen;
        for hit in self.hits.iter_mut().filter(|h| h.kind == -37 && whole(h.visible)) {
            hit.visible = Rect::new(0., 0., 0., 0.);
        }
        self.park_editors(frame, ev, whole);
    }
    /// An editor that moves is parked too, until it rests: moving its window along would show the
    /// system's white or another field's text for a moment, and cost a good part of each frame.
    fn carry_editors(&mut self, frame: &mut Frame, ev: &Eval) {
        // A browser moves its fields along with the page, and hiding one would close the keyboard.
        if self.browser {
            return;
        }
        let mut placed = HashMap::with_capacity(self.editors.len());
        let mut count: HashMap<usize, usize> = HashMap::new();
        let mut moving = Vec::new();
        for hit in self.hits.iter().filter(|h| h.kind == -5) {
            // The body of a For gives many of the same element.
            let nth = count.entry(std::ptr::from_ref(hit.el) as usize).or_default();
            let key = (std::ptr::from_ref(hit.el) as usize, *nth);
            *nth += 1;
            let since = match self.editors.get(&key) {
                Some(&(at, since, _)) if at == hit.area => since,
                Some(_) => self.elapsed,
                None => f32::NEG_INFINITY,
            };
            // The text of an editor without `value` is only known to its window.
            let known = find_prop(hit.el, "value").is_some();
            let away = known && self.elapsed - since < EDITOR_REST;
            if away {
                moving.push(hit.area);
            }
            let shows = known && !away && hit.visible.w > 0. && hit.visible.h > 0.;
            placed.insert(key, (hit.area, since, shows));
        }
        self.editors = placed;
        self.lifted.clear();
        if std::mem::take(&mut self.lift) {
            self.animate = true;
            let kept: Vec<Rect> = self.hits.iter().map(|h| h.visible).collect();
            let shown: Vec<Rect> = self.editors.values().filter(|e| e.2).map(|e| e.0).collect();
            self.park(frame, ev, |hit| shown.contains(&hit.area));
            for (hit, visible) in self.hits.iter_mut().zip(kept) {
                hit.visible = visible;
            }
            self.lifted = shown;
        }
        if !moving.is_empty() {
            self.animate = true;
            self.park(frame, ev, |hit| moving.contains(&hit.area));
        }
    }
    fn park_editors(&mut self, frame: &mut Frame, ev: &Eval, covered: impl Fn(Rect) -> bool) {
        self.park(frame, ev, |hit| covered(hit.visible));
    }
    fn park(&mut self, frame: &mut Frame, ev: &Eval, covered: impl Fn(&Hit<'a>) -> bool) {
        for hit in self.hits.iter_mut().filter(|h| h.kind == -5) {
            if hit.visible.w <= 0. || hit.visible.h <= 0. || !covered(hit) {
                continue;
            }
            let (field, seen) = (hit.area, hit.visible);
            hit.visible = Rect::new(0., 0., 0., 0.);
            let el = hit.el;
            let value = find_prop(el, "value")
                .and_then(|_| ev.env.get(&signal(el, "value")))
                .unwrap_or("");
            let (text, color) = if value.is_empty() {
                // A parked editor replaces the native control during motion. Literal
                // hints are display strings, never case-insensitive enum keywords.
                let hint = style::string_prop(el, "placeholder")
                    .unwrap_or_else(|| ev.text(el, "placeholder"));
                (hint, if self.dark { 0xffa3b3cd } else { 0xff566580 })
            } else if flag(el, "password") {
                ("•".repeat(value.chars().count().min(64)), if self.dark { 0xfff1f5fb } else { 0xff182436 })
            } else {
                (value.to_owned(), if self.dark { 0xfff1f5fb } else { 0xff182436 })
            };
            if text.is_empty() {
                continue;
            }
            let pad = EDITOR_INSET.min((field.w - 1.) * 0.5);
            let line = Rect::new(field.x + pad, field.y, (field.w - pad * 2.).max(1.), field.h);
            frame.labels.push(Label {
                rich: None,
                text,
                x: line.x,
                y: field.y + (field.h - EDITOR_SIZE * 1.3) * 0.5,
                size: EDITOR_SIZE,
                color,
                bold: false,
                font: face(el),
                layout: Some((line, seen.intersection(Rect::new(line.x, field.y, line.w, field.h)), 1)),
            });
        }
    }
    /// Raised contrast: opaque text, pushed away from mid gray.
    fn legible(&self, ev: &Eval, c: u32) -> u32 {
        if !ev.comfort.contrast || c >> 24 == 0 {
            return c;
        }
        let light = (c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255);
        paint::mix(c, if light > 1100 { 0xffffffff } else { 0xff000000 }, 0.55) | 0xff000000
    }
    /// The time that turns the clock of what is on its way; `None` when nothing moves.
    fn clock(&mut self, state: u8, ev: &Eval) -> Option<f32> {
        if state != 4 || ev.comfort.still {
            return None;
        }
        self.animate = true;
        Some(self.elapsed)
    }
    /// The small text at the bottom right of `r`, `pad` pixels from its edge.
    #[allow(clippy::too_many_arguments)]
    fn note(&mut self, item: &Item<'a>, frame: &mut Frame, ev: &Eval, r: Rect, clip: Rect, opacity: f32, ink: u32, pad: f32) {
        if item.note.is_empty() && item.ticks == 0 {
            return;
        }
        let size = NOTE_SIZE * ev.comfort.text;
        let (w, h) = (item.note_width(ev), (size * 1.5).ceil());
        let mut at = Rect::new(r.x + r.w - w - pad, r.y + r.h - h - pad * 0.15, w, h);
        if item.ticks > 0 {
            let wide = size * 1.45;
            let ink = paint::alpha(color(item.el, "noteColor").unwrap_or(ink), opacity);
            let time = self.clock(item.ticks, ev);
            draw_ticks(frame, Rect::new(at.x + w - wide, at.y, wide, h), clip, item.ticks, ink, opacity, time);
            at.w = w - wide - 4.;
        }
        frame.labels.push(Label {
            rich: None,
            text: item.note.clone(),
            x: at.x,
            y: at.y,
            size,
            bold: false,
            color: paint::alpha(self.legible(ev, color(item.el, "noteColor").unwrap_or(ink)), opacity),
            font: face(item.el),
            layout: Some((at, clip, 1)),
        });
    }
    fn target(&mut self, item: &Item<'a>, area: Rect, kind: i32) -> usize {
        self.target_of(item.el, &item.label, area, kind)
    }
    fn target_of(&mut self, el: &'a Element, label: &str, area: Rect, kind: i32) -> usize {
        // A navigation change may reuse a control slot for an unrelated button.
        if self.focus == self.hits.len() + 1 && self.focus_owner != std::ptr::from_ref(el) as usize {
            self.focus = 0;
        }
        self.windows |= matches!(kind, -5 | -37);
        self.hits.push(Hit {
            el,
            area,
            visible: area,
            kind,
            label: label.to_owned(),
        });
        self.hits.len()
    }
    /// `holdItem` takes the place on screen `holdFrom` had in the last frame (1 = first visible child)
    /// each time `holdTick` changes: rows are exchanged around what is being read. How far it moved.
    fn scroll_hold(&mut self, el: &Element, ev: &Eval, item: &Item<'a>) -> Option<f32> {
        find_prop(el, "holdTick")?;
        let id = std::ptr::from_ref(el) as usize;
        let tick = ev.number(el, "holdTick", 0.);
        let (last, tops) = self.scroll_hold.entry(id).or_insert_with(|| (tick, Vec::new()));
        let changed = *last != tick;
        let place = |key: &str| (ev.number(el, key, 0.) as usize).checked_sub(1);
        let before = if changed { place("holdFrom").and_then(|i| tops.get(i)).copied() } else { None };
        // Reuse the geometry buffer across frames, including during a page swap.
        *last = tick;
        tops.clear();
        tops.extend(item.children.iter().filter(|c| !c.sticky).map(|c| c.rect.y));
        if !changed {
            return None;
        }
        for (_, _, told) in self.reach.iter_mut().filter(|(_, of, _)| *of == id) {
            *told = [false; 2];
        }
        Some(*tops.get(place("holdItem")?)? - before?)
    }
    /// Notes the Scrolls that want to know, and lets them say it again once they left that end.
    fn scroll_reach(&mut self, el: &'a Element, id: usize) {
        if find_prop(el, "onReachStart").is_none() && find_prop(el, "onReachEnd").is_none() {
            return;
        }
        let (r, y, max) = self.scroll[self.scroll_count - 1];
        // On its way there counts as there.
        let y = self.glides.get(&id).map_or(y, |g| g.goal);
        let near = r.h * REACH;
        let at = match self.reach.iter().position(|(_, of, _)| *of == id) {
            Some(at) => at,
            None => {
                self.reach.push((el, id, [false; 2]));
                self.reach.len() - 1
            }
        };
        let told = &mut self.reach[at].2;
        told[0] &= y <= near;
        told[1] &= y >= max - near;
    }
    /// The wheel sends area `i` to `goal`: is that near the end it moves to?
    fn note_reach(&mut self, i: usize, goal: f32, dy: f32) {
        let (r, _, max) = self.scroll[i];
        let Some((el, _, told)) = self.scroll_ids.get(i).and_then(|id| self.reach.iter_mut().find(|(_, of, _)| of == id)) else {
            return;
        };
        let near = r.h * REACH;
        let end = usize::from(dy > 0.);
        if dy != 0. && !told[end] && if dy < 0. { goal <= near } else { goal >= max - near } {
            told[end] = true;
            self.reached.push((*el, dy < 0.));
        }
    }
    fn scroll_offset(&mut self, id: usize, r: Rect, content: f32, bottom: bool, held: Option<f32>, wheel_pace: f32) -> f32 {
        let i = self.scroll_count;
        self.scroll_count += 1;
        // A panel that opens or closes must not hand its position to the next area.
        if self.scroll_ids.get(i) != Some(&id) {
            if let Some(ahead) = self.scroll_ids.iter().skip(i).position(|v| *v == id) {
                for (gone, (_, y, max)) in self.scroll_ids.drain(i..i + ahead).zip(self.scroll.drain(i..i + ahead)) {
                    self.scroll_kept.insert(gone, (y, max));
                }
            } else {
                let (y, max) = self.scroll_kept.remove(&id).unwrap_or_default();
                self.scroll_ids.insert(i, id);
                self.scroll.insert(i, (r, y, max));
            }
        }
        let max = (content - r.h).max(0.);
        if let Some(by) = held {
            self.scroll[i].1 = self.pixel_scroll(self.scroll[i].1 + by, max);
            if let Some(glide) = self.glides.get_mut(&id) {
                glide.pos += by;
                glide.goal += by;
            }
        }
        let bottom = bottom && held.is_none();
        // anchor: "bottom" (chat logs) opens at the end and follows new content while resting there.
        let (_, old, old_max) = self.scroll[i];
        let mut y = if bottom && old >= old_max - 0.5 { max } else { old.clamp(0., max) };
        if let Some(glide) = self.glides.get_mut(&id) {
            if let Some((start, from)) = glide.end_jump {
                // Track the current end, including newly measured images and the
                // composer inset. Never spend seconds replaying wheel travel.
                let t = ((self.elapsed - start) / FOCUS_GLIDE).clamp(0., 1.);
                if self.still || t >= 1. || max <= y {
                    y = max;
                    self.glides.remove(&id);
                } else {
                    glide.goal = max;
                    glide.pos = (from + (max - from) * (1. - (1. - t).powi(3))).clamp(y, max);
                    y = glide.pos;
                    self.animate = true;
                }
                y = self.pixel_scroll(y, max);
                self.scroll[i] = (r, y, max);
                return y;
            }
            glide.goal = if bottom && glide.goal >= old_max - 0.5 { max } else { glide.goal.clamp(0., max) };
            if self.lift {
                self.animate = true;
                let scale = if self.scale >= 1. { self.scale } else { 1. };
                y = ((y * scale).round() / scale).clamp(0., max);
                self.scroll[i] = (r, y, max);
                return y;
            }
            // A delayed glass paint must not consume an entire glide in one frame.
            // Keep the real destination even when Win32 coalesces several detents.
            let passed = glide.at.replace(self.elapsed).map_or(10., |at| (self.elapsed - at).clamp(0., 24.));
            let was = glide.goal - glide.pos;
            // Slower than this the last points would come one by one, each some frames after the other.
            let pace = (was.abs() - passed * GLIDE_SLOWEST).max(0.);
            let left = (was * (-passed / wheel_pace).exp()).clamp(-pace, pace);
            if self.still || left.abs() < 0.6 {
                y = glide.goal;
                self.glides.remove(&id);
            } else {
                let step = (was - left).clamp(-passed * 3.5, passed * 3.5);
                glide.pos = (glide.pos + step).clamp(0., max);
                y = glide.pos;
                self.animate = true;
            }
        }
        // Whole backing pixels: a shift copies rows, and text on a half pixel shimmers.
        y = self.pixel_scroll(y, max);
        self.scroll[i] = (r, y, max);
        y
    }
    /// Nearest offset that lands on a backing pixel, kept inside the scroll.
    fn pixel_scroll(&self, y: f32, max: f32) -> f32 {
        let scale = if self.scale >= 1. { self.scale } else { 1. };
        ((y * scale).round() / scale).clamp(0., max)
    }
    /// `focusItem` (1 = first visible child) glides to the middle of the area each time `focusTick`
    /// changes; -1 stands for the end of the content and gets no band behind it. Returns the new
    /// offset and how long ago that began.
    fn scroll_focus(&mut self, el: &Element, ev: &Eval, item: &Item<'a>, r: Rect, y: f32) -> (f32, f32) {
        if find_prop(el, "focusTick").is_none() {
            return (y, f32::MAX);
        }
        let tick = ev.number(el, "focusTick", 0.);
        let entry = self.scroll_focus.entry(std::ptr::from_ref(el) as usize).or_insert((tick, None));
        if entry.0 != tick {
            *entry = (tick, Some((Instant::now(), y, false)));
            self.glides.remove(&(std::ptr::from_ref(el) as usize));
            if ev.number(el, "focusItem", 0.) < 0. {
                entry.1 = None;
                let goal = self.scroll[self.scroll_count - 1].2;
                self.glides.insert(std::ptr::from_ref(el) as usize, Glide { pos: y, goal, at: None, end_jump: Some((self.elapsed, y)) });
                self.animate = true;
                return (y, f32::MAX);
            }
        }
        let Some((start, from, arrived)) = entry.1 else { return (y, f32::MAX) };
        let age = start.elapsed().as_secs_f32() * 1000.;
        let index = ev.number(el, "focusItem", 0.) as usize;
        let Some(child) = index.checked_sub(1).and_then(|i| item.children.iter().filter(|c| !c.sticky).nth(i)) else {
            entry.1 = None;
            return (y, f32::MAX);
        };
        if age > FOCUS_GLOW && arrived {
            entry.1 = None;
            return (y, f32::MAX);
        }
        // Late frames still land on the item: the glide only ends once it was drawn there.
        entry.1 = Some((start, from, age >= FOCUS_GLIDE));
        self.animate = true;
        // The wheel takes over at once.
        if arrived || self.wheeled.is_some_and(|t| t > start) {
            return (y, age);
        }
        let last = self.scroll_count - 1;
        let goal = (child.rect.y + child.rect.h * 0.5 - r.h * 0.5).clamp(0., self.scroll[last].2);
        let t = if ev.comfort.still { 1. } else { (age / FOCUS_GLIDE).min(1.) };
        let y = self.pixel_scroll(from + (goal - from) * (1. - (1. - t).powi(3)), self.scroll[last].2);
        self.scroll[last].1 = y;
        (y, age)
    }
    /// A wheel step: the areas under the pointer glide there, the inner one first.
    fn wheel(&mut self, x: f32, y: f32, mut dy: f32, precise: bool) {
        self.wheeled = Some(Instant::now());
        self.wheel_at = (x, y);
        // A touchpad sends many small steps and is smooth by itself.
        let resting = self.glides.is_empty();
        let over = |r: &Rect| self.scroll.iter().any(|(a, ..)| a.contains(x, y) && a.contains(r.x, r.y + r.h * 0.5));
        let lift = !self.still && resting && self.editors.values().any(|(r, _, shows)| *shows && over(r));
        if self.still || (precise || dy.abs() < 16. && resting) && !lift {
            return self.drag(x, y, dy);
        }
        self.lift |= lift;
        for i in (0..self.scroll.len().min(self.scroll_ids.len())).rev() {
            let ((area, off, max), id) = (self.scroll[i], self.scroll_ids[i]);
            if !area.contains(x, y) {
                continue;
            }
            // Reversing the wheel cancels travel still queued in the old direction.
            if self.glides.get(&id).is_some_and(|g| g.end_jump.is_some() || (g.goal - g.pos) * dy < 0.) {
                self.glides.remove(&id);
            }
            let from = self.glides.get(&id).map_or(off, |g| g.goal);
            let goal = (from + dy).clamp(0., max);
            if goal != from {
                self.glides.entry(id).or_insert(Glide { pos: off, goal, at: None, end_jump: None }).goal = goal;
            }
            self.note_reach(i, goal, dy);
            dy -= goal - from;
        }
    }
    /// A finger drags the content: it follows at once and leaves no hover behind.
    fn touch(&mut self, x: f32, y: f32, dy: f32) {
        self.wheel_at = (x, y);
        self.pointer = None;
        self.previous = None;
        self.pressed = false;
        self.active = 0;
        self.drag(x, y, dy);
    }
    /// Moves the areas under the pointer right away.
    fn drag(&mut self, x: f32, y: f32, mut dy: f32) {
        self.wheeled = Some(Instant::now());
        for i in (0..self.scroll.len()).rev() {
            let (area, old, max) = self.scroll[i];
            if area.contains(x, y) {
                if let Some(id) = self.scroll_ids.get(i) {
                    self.glides.remove(id);
                }
                let goal = self.pixel_scroll(old + dy, max);
                self.scroll[i].1 = goal;
                self.note_reach(i, goal, dy);
                dy -= goal - old;
            }
        }
    }
    fn contour(
        &mut self,
        item: &Item<'a>,
        ev: &Eval,
        mut r: Rect,
    ) -> Result<paint::Contour, String> {
        let el = item.el;
        if flag(el, "pointerLight")
            || find_prop(el, "interactive").is_some()
            || matches!(&*keyword(el, "effect"), "metal" | "liquid-metal")
            || matches!(&*keyword(el, "material"), "metal" | "liquid-metal")
        {
            self.target(item, r, 6);
        }
        let extent = r.w.min(r.h).max(0.);
        let radius = match ev.text(el, "glassShape").as_str() {
            "" | "rounded" => ev
                .number(el, "radius", extent * 0.5)
                .clamp(0., extent * 0.5),
            "circle" => {
                r = Rect::new(
                    r.x + (r.w - extent) * 0.5,
                    r.y + (r.h - extent) * 0.5,
                    extent,
                    extent,
                );
                extent * 0.5
            }
            "capsule" => extent * 0.5,
            "rectangle" => 0.,
            other => return Err(format!("unknown glassShape {other}")),
        };
        let transition = motion::transition(ev, el)?;
        let visible = if transition == motion::Transition::Materialize {
            1.
        } else {
            ev.number(el, "glassVisibility", 1.).clamp(0., 1.)
        };
        if visible < 1. {
            r = Rect::new(
                r.x + r.w * 0.5 * (1. - visible),
                r.y + r.h * 0.5 * (1. - visible),
                r.w * visible,
                r.h * visible,
            );
        }
        let next = paint::Contour {
            r,
            radius: radius * visible,
        };
        let duration = if flag(el, "reduceMotion") || self.pressed || transition != motion::Transition::Matched {
            0.
        } else {
            ev.number(el, "transition", 0.)
        };
        let id = self.glass_track(el, transition);
        let coords = [next.r.x, next.r.y, next.r.w, next.r.h, next.radius];
        let springs = self.contours.entry(id).or_default();
        let [x, y, w, h, radius] = std::array::from_fn(|i| {
            springs[i].advance(coords[i], duration, self.delta, &mut self.animate)
        });
        Ok(paint::Contour {
            r: Rect::new(x, y, w.max(0.), h.max(0.)),
            radius: radius.clamp(0., w.min(h).max(0.) * 0.5),
        })
    }
    /// Keeps the targets of a subtree out of view, in the order `draw` would give them.
    fn rest(&mut self, item: &Item<'a>, origin: (f32, f32), clip: Rect) {
        for (el, label, at, kind) in item.resting.get_or_init(|| {
            let mut list = Vec::new();
            item.collect_resting((0., 0.), &mut list);
            list
        }) {
            let r = at.offset(origin.0, origin.1);
            let id = self.target_of(el, label, r, *kind);
            self.hits[id - 1].visible = r.intersection(clip);
        }
    }
    fn draw(
        &mut self,
        item: &Item<'a>,
        frame: &mut Frame,
        ev: &Eval,
        origin: (f32, f32),
        clip: Rect,
        sticky_y: f32,
        mut opacity: f32,
    ) -> Result<(), String> {
        let own = detailed_profile().then(Instant::now);
        let el = item.el;
        if self.modal_start == Some(element_key(el)) {
            self.pointer = self.modal_pointer.take();
            let keep = style::string_prop(el, "modalInput").unwrap_or_default();
            self.park(frame, ev, |h| keep.is_empty() || signal(h.el, "value") != keep);
            for h in &mut self.hits {
                // Keep the root wheel surface so the popup itself can scroll.
                if h.kind > 1 { h.visible = Rect::default(); }
            }
            for (area, _, _) in self.scroll.iter_mut().take(self.scroll_count) {
                *area = Rect::default();
            }
            for id in self.scroll_ids.iter().take(self.scroll_count) {
                self.glides.remove(id);
            }
            frame.links.clear();
            self.menus.clear();
            self.escapes.clear();
            if self.focus <= self.hits.len() { self.focus = 0; }
            if self.active <= self.hits.len() { self.active = 0; self.pressed = false; }
        }
        let style = item.paint.get_or_init(|| DrawStyle::resolve(el, ev));
        opacity *= style.opacity;
        let mut r = item.rect.offset(origin.0, origin.1);
        // A flat button far out of view only keeps its place among the targets.
        if style.flat_button && !item.sticky && style.scale == 1. && self.focus != self.hits.len() + 1 {
            let reach = r.inset(-64.);
            if reach.intersection(clip).h <= 0. && !self.pressed && self.modal_start.is_none() {
                let id = self.target(item, r, 7);
                self.hits[id - 1].visible = r.intersection(clip);
                return Ok(());
            }
        }
        // Rows and pictures far outside the view cost nothing.
        if (el.name == "Text" || el.name == "Image") && !clip.contains(r.x, r.y) && r.intersection(clip).h <= 0. {
            return Ok(());
        }
        if style.menu {
            self.menus.push((el, r.intersection(clip)));
        }
        if style.escape {
            self.escapes.push(el);
        }
        if item.sticky {
            r.y = r.y.max(sticky_y + lit(el, "top", 0.));
        }
        let mut scale = style.scale;
        let mut hover = 0.;
        if style.tracks_hover {
            let id = if button_tracks_hover(el) {
                self.hits.len() + 1
            } else {
                let id = self.target(item, r, 4);
                if self.browser {
                    self.hits[id - 1].visible = r.intersection(clip);
                }
                id
            };
            let active = self.pointer.is_some_and(|(x, y)| r.contains(x, y));
            let progress = self.hover.entry((std::ptr::from_ref(el) as usize, id)).or_default();
            // Hover waits while the page scrolls under a resting pointer.
            let goal = if self.browser && self.moving { *progress } else if active { 1. } else { 0. };
            let step = if ev.comfort.still { 1. } else { (self.delta / style.transition.unwrap_or(1.).max(1.)).min(1.) };
            *progress += (goal - *progress).clamp(-step, step);
            self.animate |= *progress != goal;
            hover = *progress;
            if style.eased {
                hover = hover * hover * (3. - 2. * hover);
            }
            scale += (style.hover_scale - scale) * hover;
        }
        // Register the group before its children so a nested control still wins the hit.
        if style.group {
            let id = self.target(item, r, 5);
            if self.browser {
                self.hits[id - 1].visible = r.intersection(clip);
            }
        }
        let animate_in = style.animate_in.as_str();
        let pop = animate_in == "popin";
        let menu = animate_in == "menu";
        // Rises a little into place while fading in; `delay` staggers a list.
        let slide = animate_in == "slide";
        let fade = if ev.comfort.still {
            0.
        } else if pop || menu || slide {
            style.transition.unwrap_or(if menu { 240. } else { 250. }) + style.delay
        } else {
            style.fade_in
        };
        let visible = r.intersection(clip);
        let age = if pop || menu || slide {
            if visible.w <= 0. || visible.h <= 0. {
                fade
            } else {
                // An element that was not drawn in the previous frame appears again.
                let (frame_no, elapsed) = (self.frame_no, self.elapsed);
                // What a browser page scrolls into view is already in place.
                #[cfg(feature = "webgpu")]
                let carried = self.sheets.carried(r);
                #[cfg(not(feature = "webgpu"))]
                let carried = false;
                let born = if carried || slide && self.browser && self.moving { elapsed - fade } else { elapsed };
                let seen = self.appeared.entry(el as *const Element as usize).or_insert((born, frame_no));
                if seen.1 + 1 < frame_no {
                    seen.0 = born;
                }
                seen.1 = frame_no;
                elapsed - seen.0
            }
        } else {
            self.elapsed
        };
        let mut clip = clip;
        if fade > age {
            self.animate = true;
            let t = age / fade;
            if slide {
                let wait = style.delay;
                let t = ((age - wait) / (fade - wait).max(1.)).clamp(0., 1.);
                let e = 1. - (1. - t).powi(3);
                opacity *= e;
                r.y += (1. - e) * 14.;
            } else if menu {
                // Grows out of the edge it is anchored to, as an iOS menu leaves its button.
                let e = 1. - (1. - t).powi(3);
                opacity *= e;
                let shown = r.h * (0.35 + 0.65 * e);
                let from_bottom = keyword(el, "animateOrigin") == "bottom";
                let shift = (1. - e) * 8.;
                r.y += if from_bottom { shift } else { -shift };
                // The extra 40 px below a bottom-anchored menu keep its shadow.
                let (y, h) = if from_bottom { (r.y + r.h - shown, shown + 40.) } else { (r.y - 40., shown + 40.) };
                clip = clip.intersection(Rect::new(r.x - 40., y, r.w + 80., h));
            } else {
                opacity *= t;
                if pop {
                    scale *= 1. - (1. - t).powi(3);
                }
            }
        }
        if scale != 1. {
            let dx = r.w * (scale - 1.);
            let dy = r.h * (scale - 1.);
            r = Rect::new(r.x - dx * 0.5, r.y - dy * 0.5, r.w + dx, r.h + dy);
        }
        if let Some(s) = style.shadow {
            let mut ink = Ink::flat(s.color, style.radius);
            ink.blur = s.blur;
            ink.opacity = opacity;
            ink.rotation = lit(el, "rotation", 0.) % 360.;
            frame.shape(r.offset(s.dx, s.dy).inset(-s.spread), clip, &ink);
        }
        let bare = el.name == "Text" && style.ink.fill == 0 && !style.reflect && style.hover.is_none();
        let mut ink = if bare { Ink::default() } else { style.ink.clone() };
        ink.opacity = opacity;
        if el.name == "Rectangle" && keyword(el, "backdrop") == "acrylic" {
            acrylic::veil(frame, r.intersection(clip), &mut ink);
        }
        if el.name != "Text" || ink.fill != 0 {
            if ink.opacity > 0. && (ink.fill >> 24 != 0 || ink.end.is_some_and(|c| c >> 24 != 0)) {
                let cover = r.intersection(clip);
                self.cover_whole(frame, ev, cover);
                frame.sink(cover);
            }
            // `borderFlow`: the dashes go around, in points a second. A border alone is drawn as its
            // four sides, so what it surrounds is not painted again each time.
            let flow = style.flow;
            if ink.dashed && ink.width > 0. && flow != 0. && !ev.comfort.still && r.intersection(clip).w > 0. {
                ink.dash[2] = self.elapsed / 1000. * flow;
                self.animate = true;
            }
            let side = ink.corners.iter().fold(0f32, |m, v| m.max(*v)).max(ink.width).ceil() + 1.;
            if ink.dash[2] != 0. && ink.fill == 0 && ink.end.is_none() && r.w.min(r.h) > side * 2. {
                for part in [
                    Rect::new(r.x, r.y, r.w, side),
                    Rect::new(r.x, r.y + r.h - side, r.w, side),
                    Rect::new(r.x, r.y + side, side, r.h - side * 2.),
                    Rect::new(r.x + r.w - side, r.y + side, side, r.h - side * 2.),
                ] {
                    frame.shape(r, clip.intersection(part), &ink);
                }
            } else {
                frame.shape(r, clip, &ink);
            }
        }
        if style.reflect {
            ink.reflection = lit(el, "reflectHeight", 0.35).clamp(0., 1.);
            ink.opacity *= lit(el, "reflectOpacity", 0.28);
            frame.shape(
                Rect::new(r.x, r.y + r.h + 2., r.w, r.h * ink.reflection),
                clip,
                &ink,
            );
        }
        // A container lays its hover tint over its children, so an opaque child keeps it visible.
        let mut hover_tint = None;
        if let Some(c) = style.hover {
            ink.opacity = hover;
            ink.end = None;
            ink.fill = c;
            ink.width = 0.;
            if item.children.is_empty() {
                frame.shape(r, clip, &ink);
            } else if hover > 0. {
                hover_tint = Some(ink.clone());
            }
        }
        // A glass shows the covered text through itself instead of cutting it.
        if style.occlude {
            frame.occlude(r.intersection(clip));
        }
        if style.control && self.material_control(item, frame, ev, r, clip, opacity)? {
            record_self(&el.name, own);
            return Ok(());
        }
        match el.name.as_str() {
            "Text" if style.rich => {
                let ink = self.legible(ev, color(el, "color").unwrap_or(if self.dark { 0xffffffff } else { 0xff15171b }));
                if let Some(rich) = &item.rich {
                    for &(top, height) in &rich.blocks {
                        let block = Rect::new(r.x - 8., r.y + top - 2., r.w + 16., height + 4.);
                        let fill = if self.dark { 0x80060913 } else { 0x16182748 };
                        frame.shape(block, clip, &Ink::flat(paint::alpha(fill, opacity), 8.));
                    }
                    frame.labels.push(Label {
                        text: String::new(),
                        x: r.x,
                        y: r.y,
                        size: item.size,
                        bold: false,
                        font: face(el),
                        color: paint::alpha(ink, opacity),
                        layout: Some((Rect::new(r.x, r.y, rich.width.max(1.), rich.height), clip, 0)),
                        rich: Some((rich.clone(), color(el, "linkColor").unwrap_or(0xff53bdeb))),
                    });
                    for (boxes, url) in &rich.links {
                        for b in boxes {
                            let area = b.offset(r.x, r.y).intersection(clip);
                            if area.w > 0. && area.h > 0. {
                                frame.links.push((area, url.clone()));
                            }
                        }
                    }
                }
                self.note(item, frame, ev, r, clip, opacity, paint::alpha(ink, 0.7), 0.);
            }
            "Text" => {
                let (l, t, right, bottom) = item.pad;
                let spacing = style.spacing;
                let step = (item.size * 1.25).ceil() + spacing;
                let block = step * item.lines.len() as f32 - spacing;
                let room = (r.h - t - bottom - block).max(0.);
                let middle = style.v_align == Align::Middle;
                let inner = Rect::new(r.x + l, r.y + t, (r.w - l - right).max(1.), (r.h - t - bottom).max(1.));
                let t = t + match style.v_align {
                    Align::Middle => room * 0.5,
                    Align::End => room,
                    Align::Start => 0.,
                };
                let centered = style.align == Align::Middle;
                let auto = style.auto_ink.then(|| frame.probe(r.intersection(clip), self.dark, auto_ink));
                let ink = self.legible(ev, auto.or(style.color).unwrap_or(if self.dark { 0xffffffff } else { 0xff15171b }));
                for (i, line) in item.lines.iter().enumerate() {
                    let w = if style.align == Align::Start && !style.shimmer { 0. } else { line_width(line, item.size, item.bold) };
                    let x = r.x
                        + match style.align {
                            Align::End => r.w - w - right,
                            Align::Middle => (r.w - w) * 0.5,
                            Align::Start => l,
                        };
                    let y = r.y + t + step * i as f32;
                    if i > 0 && y + item.size > r.y + r.h {
                        break;
                    }
                    if y < clip.y + clip.h && y + step > clip.y && x < clip.x + clip.w {
                        let mut label = |x: f32, y: f32, c| {
                            // Centered text uses the renderer's real glyph metrics.
                            let layout = if centered && middle && item.lines.len() == 1 {
                                (Rect::new(inner.x + x - r.x - (r.w - w) * 0.5, inner.y + y - (r.y + t), inner.w, inner.h), clip, 2)
                            } else if centered {
                                (Rect::new(inner.x + x - r.x - (r.w - w) * 0.5, y, inner.w, step), clip, 2)
                            } else if middle && item.lines.len() == 1 {
                                // A middle-aligned line is centred by the painter on its capitals,
                                // like a button's caption, whatever its horizontal alignment.
                                (Rect::new(x, inner.y + y - (r.y + t), (clip.x + clip.w - x).max(1.), inner.h), clip, 1)
                            } else if line.chars().next().is_some_and(|c| ('\u{E000}'..='\u{F8FF}').contains(&c)) {
                                // An icon's glyph fills its em box: centred on the line, it sits level with the text beside it.
                                (Rect::new(x, y, (clip.x + clip.w - x).max(1.), step), clip, 1)
                            } else {
                                (Rect::new(x, y, (clip.x + clip.w - x).max(1.), step), clip, 0)
                            };
                            frame.labels.push(Label {
                                rich: None,
                                text: line.clone(),
                                layout: Some(layout),
                                x,
                                y,
                                size: item.size,
                                bold: item.bold,
                                font: style.face.clone(),
                                color: paint::alpha(c, opacity),
                            })
                        };
                        if let Some(s) = style.text_shadow {
                            label(x + s.dx, y + s.dy, s.color);
                        }
                        label(x, y, ink);
                        // Keep glyph shaping intact. Only the narrow highlight moves,
                        // using the same run and its original viewport clip.
                        if !ev.comfort.still && !line.is_empty() && style.shimmer {
                            self.animate = true;
                            let phase = (self.elapsed / 1650.).fract();
                            let radius = (item.size * 1.7).round();
                            let center = (x - radius + phase * (w + 2. * radius)).round();
                            let base = frame.labels.len() - 1;
                            let (bounds, viewport, align) = frame.labels[base].layout.unwrap();
                            let glow = color(el, "shimmerColor").unwrap_or(if self.dark { 0xffffffff } else { 0xff14243c });
                            for band in -5..=5 {
                                let offset = band as f32 / 6.;
                                let strip = Rect::new(center + band as f32 * 4., y, 4., step);
                                let visible = viewport.intersection(strip);
                                if visible.w <= 0. || visible.h <= 0. || strip.x + 4. < x || strip.x > x + w {
                                    continue;
                                }
                                let mut beam = frame.labels[base].clone();
                                beam.layout = Some((bounds, visible, align));
                                beam.color = paint::alpha(glow, opacity * (1. - offset * offset).powi(2));
                                frame.labels.push(beam);
                            }
                        }
                    }
                }
            }
            // One rounded bar per digit of its text, 0 to 9; `progress` (percent) tints what was played.
            "Waveform" => {
                if find_prop(el, "bind").is_some() {
                    self.target(item, r, 2);
                }
                let levels: Vec<f32> = item.label.bytes().filter(u8::is_ascii_digit).map(|b| f32::from(b - b'0') / 9.).collect();
                if !levels.is_empty() {
                    let ink = paint::alpha(color(el, "color").unwrap_or(0xccffffff), opacity);
                    let past = paint::alpha(color(el, "fillColor").unwrap_or(0xff53bdeb), opacity);
                    let done = ev.number(el, "progress", 0.) / 100.;
                    let pitch = r.w / levels.len() as f32;
                    let wide = (pitch * 0.58).clamp(1.5, 4.);
                    for (i, level) in levels.iter().enumerate() {
                        let high = (r.h * level).max(wide);
                        let bar = Rect::new(r.x + pitch * i as f32 + (pitch - wide) * 0.5, r.y + (r.h - high) * 0.5, wide, high);
                        let played = done > 0. && i as f32 / levels.len() as f32 <= done;
                        frame.shape(bar, clip, &Ink::flat(if played { past } else { ink }, wide * 0.5));
                    }
                }
            }
            // A circle cut in `count` arcs; the first `seen` of them use `trackColor`.
            // `smooth` draws one continuous track and one progress arc instead of ticks.
            "Ring" => {
                let count = ev.number(el, "count", 1.).clamp(1., 60.) as usize;
                let seen = ev.number(el, "seen", 0.).clamp(0., count as f32) as usize;
                let wide = lit(el, "thickness", 2.5);
                let ink = paint::alpha(color(el, "color").or(ev.comfort.accent).unwrap_or(0xff25d366), opacity);
                let past = paint::alpha(color(el, "trackColor").unwrap_or(0xff6b7478), opacity);
                let (cx, cy, reach) = (r.x + r.w * 0.5, r.y + r.h * 0.5, (r.w.min(r.h) - wide) * 0.5);
                if ev.number(el, "smooth", 0.) > 0. {
                    let steps = ((reach * 6.3) as usize).clamp(48, 180);
                    let point = |k: usize, n: usize| {
                        let t = (-90. + 360. * k as f32 / n as f32).to_radians();
                        (cx + reach * t.cos(), cy + reach * t.sin())
                    };
                    for k in 0..steps {
                        draw_line(frame, point(k, steps), point(k + 1, steps), wide, clip, ink);
                    }
                    if seen > 0 {
                        let filled = (steps * seen / count).max(1);
                        for k in 0..filled {
                            draw_line(frame, point(k, steps), point(k + 1, steps), wide, clip, past);
                        }
                    }
                } else {
                    let share = 360. / count as f32;
                    // The round ends reach into the gap, so it has to be wider than the stroke.
                    let gap = if count == 1 { 0. } else { ((wide + 3.) / reach.max(1.)).to_degrees().min(share * 0.6) };
                    for i in 0..count {
                        let from = -90. + share * i as f32 + gap * 0.5;
                        let span = share - gap;
                        let parts = (span / 7.).ceil().max(1.) as usize;
                        let at = |k: usize| {
                            let t = (from + span * k as f32 / parts as f32).to_radians();
                            (cx + reach * t.cos(), cy + reach * t.sin())
                        };
                        for k in 0..parts {
                            draw_line(frame, at(k), at(k + 1), wide, clip, if i < seen { past } else { ink });
                        }
                    }
                }
            }
            // `count` bars side by side. The bar `index` fills over `duration` ms while `running`
            // and then runs `onEnd`; with `progress` (percent, 0 or more) something else drives it.
            "Steps" => {
                let count = ev.number(el, "count", 1.).clamp(1., 60.) as usize;
                let index = ev.number(el, "index", 1.).max(1.) as usize;
                let given = ev.number(el, "progress", -1.);
                let key = format!("{index}/{}", ev.text(el, "mark"));
                let frame_no = self.frame_no;
                let step = self.steps.entry(element_key(el)).or_insert_with(|| (key.clone(), 0., frame_no));
                if step.0 != key || step.2 + 1 < frame_no {
                    *step = (key, 0., frame_no);
                }
                step.2 = frame_no;
                let full = ev.number(el, "duration", 5000.).max(1.);
                let done = if given >= 0. {
                    given / 100.
                } else {
                    if ev.number(el, "running", 1.) != 0. && step.1 < full {
                        step.1 += self.delta;
                        self.animate = true;
                        if step.1 >= full {
                            self.finished.push(el);
                        }
                    }
                    step.1 / full
                };
                let gap = lit(el, "gap", 4.);
                let wide = (r.w - gap * (count - 1) as f32) / count as f32;
                let ink = paint::alpha(color(el, "color").unwrap_or(0xffffffff), opacity);
                let past = paint::alpha(color(el, "trackColor").unwrap_or(0x59ffffff), opacity);
                for i in 0..count {
                    let bar = Rect::new(r.x + (wide + gap) * i as f32, r.y, wide, r.h);
                    frame.shape(bar, clip, &Ink::flat(past, r.h * 0.5));
                    let part = if i + 1 < index { 1. } else if i + 1 == index { done.clamp(0., 1.) } else { 0. };
                    if part * wide >= 1. {
                        frame.shape(Rect::new(bar.x, bar.y, wide * part, bar.h), clip, &Ink::flat(ink, r.h * 0.5));
                    }
                }
            }
            // The delivery marks of a message, with the state (0 to 3) as their text.
            "Ticks" => {
                let state = item.label.trim().parse::<u8>().unwrap_or(0).min(5);
                let time = self.clock(state, ev);
                let ink = paint::alpha(color(el, "color").unwrap_or(0xb3ffffff), opacity);
                draw_ticks(frame, r, clip, state, ink, opacity, time);
            }
            "Video" => {
                self.target(item, r, -37);
            }
            "Button" | "TextField" | "Input" => {
                let id = self.target(item, r, if el.name == "Button" { -2 } else { -5 });
                if el.name != "Button" {
                    self.hits[id - 1].visible = r.intersection(clip);
                }
                if self.focus == id && item.focus != 0 {
                    let width = lit(el, "focusRingWidth", 2.);
                    frame.shape(r.inset(-width), clip, &Ink::flat(item.focus, 5. + width));
                }
            }
            "Toggle" => {
                self.target(item, r, 3);
                let on = ev.number(el, "isOn", 0.) != 0.;
                let bg = if on {
                    color(el, "onColor").or(ev.comfort.accent).unwrap_or(0xff447aff)
                } else {
                    color(el, "offColor").unwrap_or(0xff727985)
                };
                frame.shape(r, clip, &Ink::flat(bg, r.h * 0.5));
                let x = r.x + if on { r.w - r.h } else { 0. };
                frame.shape(
                    Rect::new(x, r.y, r.h, r.h).inset(3.),
                    clip,
                    &Ink::flat(color(el, "knobColor").unwrap_or(0xffffffff), r.h * 0.5),
                );
            }
            "Slider" => {
                self.target(item, r, 2);
                let min = lit(el, "min", 0.);
                let t = ((ev.number(el, "bind", min) - min) / (lit(el, "max", 100.) - min).max(1.))
                    .clamp(0., 1.);
                let y = r.y + r.h * 0.5;
                let mut bar = Rect::new(r.x + 9., y - 3., (r.w - 18.).max(1.), 6.);
                frame.shape(
                    bar,
                    clip,
                    &Ink::flat(color(el, "trackColor").unwrap_or(0xff667788), 3.),
                );
                bar.w *= t;
                frame.shape(
                    bar,
                    clip,
                    &Ink::flat(color(el, "fillColor").or(ev.comfort.accent).unwrap_or(0xff448aff), 3.),
                );
                frame.shape(
                    Rect::new(bar.x + bar.w - 9., y - 9., 18., 18.),
                    clip,
                    &Ink::flat(color(el, "knobColor").unwrap_or(0xffffffff), 9.),
                );
            }
            "Canvas" if !self.browser => frame.canvas(el, ev, r, clip, opacity)?,
            "Scene3D" | "Scene25D" | "Canvas" => {
                #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
                {
                    self.animate |=
                        viewports::Layer::draw(&mut self.layers, el, r, frame, clip, opacity)?;
                }
                #[cfg(not(any(feature = "native-scene3d", feature = "webgpu")))]
                {
                    return Err("composed scene requires a graphics backend".into());
                }
            }
            "MouseArea" => {
                self.target(item, r, 5);
            }
            "Image" => {
                let Some(look) = style.image.as_deref() else { return Ok(()) };
                let src: &str = if look.src.is_empty() { &item.label } else { &look.src };
                if look.clicks {
                    let id = self.target(item, r, 5);
                    self.hits[id - 1].visible = r.intersection(clip);
                }
                let cached = self.pictures.get(src).cloned();
                let shown = ((r.w * frame.scale).ceil().max(0.) as usize, (r.h * frame.scale).ceil().max(0.) as usize);
                let picture = if let Some(old) = cached {
                    if let Some(path) = old.source_path.as_deref() {
                        // Asking the disk about every picture is slow; the frame after the motion does.
                        let rewritten = self.look && !self.moving && old.stamp.is_some() && paint::file_stamp(path) != old.stamp;
                        if rewritten || old.too_small(shown) {
                            // The old one stays until the new one is here.
                            Some(self.picture(&src, path, shown).unwrap_or(old))
                        } else {
                            Some(old)
                        }
                    } else {
                        Some(old)
                    }
                } else if !src.is_empty() {
                    if let Some(picture) = self.inline_picture(src) {
                        Some(picture)
                    } else {
                        let p = image_file(&src);
                        if p.is_file() { self.picture(src, &p, shown) } else { None }
                    }
                } else {
                    None
                };
                if let Some(mut picture) = picture {
                    picture.drawn.set(self.frame_no);
                    let blur = look.blur;
                    if blur > 0 {
                        picture = picture.blurred(blur);
                    }
                    if look.auto {
                        picture = picture.tinted(frame.probe(r, self.dark, auto_ink));
                    }
                    let (pw, ph) = picture.size();
                    let fit = look.fit.as_str();
                    let mut clip = clip;
                    let area = if matches!(fit, "stretch" | "scale") {
                        r
                    } else if fit == "cover" {
                        clip = clip.intersection(r);
                        let k = (r.w / pw).max(r.h / ph);
                        Rect::new(r.x + (r.w - pw * k) * 0.5, r.y + (r.h - ph * k) * 0.5, pw * k, ph * k)
                    } else {
                        let k = (r.w / pw).min(r.h / ph);
                        Rect::new(r.x + (r.w - pw * k) * 0.5, r.y + (r.h - ph * k) * 0.5, pw * k, ph * k)
                    };
                    let mut area = area;
                    if look.gaze > 0. || look.blink {
                        let center = (r.x + r.w * 0.5, r.y + r.h * 0.5);
                        let seen = gaze::Gazer::look(motion::key(el), center, look.gaze, look.blink, frame.scale);
                        area.x += seen.offset().0;
                        area.y += seen.offset().1;
                        if seen.closed() {
                            let open = area.h;
                            area.h *= 0.12;
                            area.y += (open - area.h) * 0.5;
                        }
                        frame.gazers.push(seen);
                    }
                    let mut turn = look.turn;
                    if look.turns {
                        let reach = lit(el, "hoverReach", 12.).max(0.);
                        let zone = Rect::new(r.x - reach, r.y - reach, r.w + reach * 2., r.h + reach * 2.);
                        let over = self.pointer.is_some_and(|(x, y)| zone.contains(x, y));
                        let ms = lit(el, "transition", 520.);
                        turn += self.spring(el, 41, if over { 1. } else { 0. }, ms) * lit(el, "hoverRotate", 0.);
                    }
                    let spin = look.spin;
                    if spin != 0. && r.intersection(clip).w > 0. {
                        turn += (self.elapsed * spin / 1000.) % 360.;
                        self.animate = true;
                    }
                    let shape = if fit == "cover" { r } else { area };
                    if picture.moves() && blur == 0 && turn == 0. && !ev.comfort.still {
                        let rounded = style.radius;
                        if rounded > 0. {
                            frame.push_mask(shape, rounded.min(shape.w.min(shape.h) * 0.5));
                        }
                        frame.sprite(area, clip, &picture, opacity);
                        if rounded > 0. {
                            frame.masks.pop();
                        }
                    } else {
                        let rounded = style.radius;
                        // Text under a picture that lets some of it through is seen through it.
                        if opacity < 1. || turn != 0. || !picture.solid() {
                            frame.sink(shape.intersection(clip));
                        }
                        if rounded > 0. {
                            frame.push_mask(shape, rounded.min(shape.w.min(shape.h) * 0.5));
                        }
                        frame.picture_turned(area, clip, &picture, opacity, turn);
                        if rounded > 0. {
                            frame.masks.pop();
                        }
                        // A photo hides the text under it, such as the initials of a contact.
                        // Its rounded corners do not: the square between them does.
                        let corner = rounded.min(shape.w.min(shape.h) * 0.5) * 0.293;
                        let cover = shape.inset(corner).intersection(clip);
                        if opacity >= 1. && turn == 0. && frame.labelled(cover) && picture.solid() {
                            frame.occlude(cover);
                        }
                    }
                    if !item.note.is_empty() {
                        let w = item.note_width(ev) + 12.;
                        let h = (NOTE_SIZE * ev.comfort.text * 1.7).ceil();
                        let pill = Rect::new(shape.x + shape.w - w - 6., shape.y + shape.h - h - 6., w, h);
                        let ink = paint::alpha(0x73000000, opacity);
                        if picture.moves() {
                            frame.tag(&picture, pill, ink);
                        } else {
                            frame.shape(pill, clip, &Ink::flat(ink, h * 0.5));
                        }
                        self.note(item, frame, ev, pill, clip, opacity, 0xffffffff, 6.);
                    }
                }
            }
            "Glass" => {
                self.cover_editors(frame, ev, r.intersection(clip));
                if matches!(
                    motion::material(ev, el).as_str(),
                    "" | "liquid" | "liquid-glass" | "liquid-metal" | "metal"
                ) {
                    let shape = self.contour(item, ev, r)?;
                    if shape.r.w > 0. && shape.r.h > 0. {
                        self.surface(frame, &[shape], clip, el, ev, opacity)?;
                    }
                } else {
                    if flag(el, "pointerLight") {
                        self.target(item, r, 6);
                    }
                    frame.glass(r, clip, el, ev, self.pointer, self.dark)?;
                }
            }
            _ => {}
        }
        record_self(&el.name, own);
        let scroll = el.name == "Scroll";
        // With `runUnder` the area is as tall as what it shows plus what lies over its end.
        let open = r.h;
        r.h += item.under;
        let clipping = style.clips;
        let mut sub = if clipping { clip.intersection(r) } else { clip };
        let radius = style.clip_radius;
        if matches!(el.name.as_str(), "Slider" | "Toggle") && self.focus == self.hits.len() {
            let mut ring = Ink::flat(0, r.h * 0.5 + 3.);
            ring.stroke = 0xff8cbeff;
            ring.width = 2.;
            frame.shape(r.inset(-4.), clip, &ring);
        }
        if clipping {
            frame.push_mask(r, radius);
        }
        let fade = if scroll { ev.number(el, "fadeEdges", 0.).clamp(0., r.h * 0.5) } else { 0. };
        // A fading list scrolls one band further, so its last row can rest above the bottom fade.
        // One that runs under what follows it already rests above that.
        let content = if fade > 0. && item.under <= 0. && item.content > r.h {
            item.content + fade
        } else {
            item.content + item.under
        };
        let offset = if scroll {
            let id = std::ptr::from_ref(el) as usize;
            let held = self.scroll_hold(el, ev, item);
            // Time constant in ms for wheel detents. Precision input bypasses the glide.
            let wheel_pace = ev.number(el, "wheelPace", GLIDE_PACE).clamp(24., 240.);
            let y = self.scroll_offset(id, r, content, keyword(el, "anchor") == "bottom", held, wheel_pace);
            self.scroll_reach(el, id);
            y
        } else {
            0.
        };
        let (offset, focus_age) =
            if scroll { self.scroll_focus(el, ev, item, Rect::new(r.x, r.y, r.w, open), offset) } else { (offset, f32::MAX) };
        let top = if scroll { r.y } else { sticky_y };
        let backdrop = (fade > 0.).then(|| (frame.backdrop(r, clip, fade), frame.labels.len()));
        let start = (r.x, r.y - offset);
        if focus_age < FOCUS_GLOW {
            // A band behind the item that was looked for, gone after a moment.
            let index = ev.number(el, "focusItem", 0.) as usize;
            if let Some(child) = item.children.iter().filter(|c| !c.sticky).nth(index.saturating_sub(1)) {
                let mut glow = Ink::flat(color(el, "focusTint").unwrap_or(0xffffffff), 12.);
                glow.opacity = 0.3 * (focus_age / 160.).min(1.) * ((FOCUS_GLOW - focus_age) / 500.).clamp(0., 1.);
                frame.shape(child.rect.offset(start.0, start.1).inset(-3.), sub, &glow);
            }
        }
        #[cfg(feature = "webgpu")]
        if scroll && self.sheets.wanted && self.ride.is_none() && sub == r && fade == 0. && radius == 0. && hover_tint.is_none()
            && self.draw_sheet(item, frame, ev, r, offset, opacity)?
        {
            frame.masks.pop();
            return Ok(());
        }
        let span = (scroll && fade == 0. && radius == 0. && focus_age >= FOCUS_GLOW && !item.children.iter().any(|c| c.sticky))
            .then(|| frame.scroll_begins(element_key(el), sub, offset));
        for child in item.children.iter().filter(|c| c.sticky) {
            self.draw(child, frame, ev, start, sub, top, opacity)?;
            let limit = (start.1 + child.rect.y).max(top + lit(child.el, "top", 0.)) + child.rect.h;
            sub = sub.intersection(Rect::new(sub.x, limit, sub.w, sub.h));
        }
        let ride = scroll && self.browser && !self.riding && self.ride.is_none();
        if ride {
            self.riding = true;
            self.ride = Some(Ride { area: sub, origin: start, first: self.hits.len(), last: self.hits.len() });
        }
        let mut children = item.children.iter().filter(|c| !c.sticky).peekable();
        while let Some(child) = children.next() {
            if child.away.as_ref().is_some_and(|away| self.pass_over(away, start, sub)) {
                continue;
            }
            if let Some((top, bottom)) = child.paint_span {
                let y = start.1 + child.rect.y;
                if y + bottom < sub.y - 2. || y + top > sub.y + sub.h + 2. {
                    continue;
                }
            }
            if let Some((top, bottom)) = child.rest_span {
                let y = start.1 + child.rect.y;
                if (y + bottom < sub.y || y + top > sub.y + sub.h) && !self.pressed && self.modal_start.is_none() {
                    self.rest(child, start, sub);
                    continue;
                }
            }
            if child.el.name != "Glass" {
                self.draw(child, frame, ev, start, sub, top, opacity)?;
                continue;
            }
            let group = keyword(child.el, "glassGroup");
            let union = keyword(child.el, "glassUnion");
            if group.is_empty() && union.is_empty() {
                self.draw(child, frame, ev, start, sub, top, opacity)?;
                continue;
            }
            // A contiguous group shares the optical settings of its first member.
            let namespace = keyword(child.el, "glassNamespace");
            let mut shapes = Vec::new();
            let mut member = child;
            loop {
                if !member.children.is_empty()
                    || !matches!(
                        motion::material(ev, member.el).as_str(),
                        "" | "liquid" | "liquid-glass" | "metal" | "liquid-metal"
                    )
                {
                    return Err("glassGroup needs adjacent glass shapes without children".into());
                }
                let shape = self.contour(member, ev, member.rect.offset(start.0, start.1))?;
                if shape.r.w > 0. && shape.r.h > 0. {
                    shapes.push(shape);
                }
                if shapes.len() > 32 {
                    return Err("glassGroup exceeds 32 shapes".into());
                }
                if !children
                    .peek()
                    .is_some_and(|c| c.el.name == "Glass"
                        && keyword(c.el, "glassGroup") == group
                        && keyword(c.el, "glassUnion") == union
                        && keyword(c.el, "glassNamespace") == namespace)
                {
                    break;
                }
                member = children.next().unwrap();
            }
            // A union spans even separated siblings. Unlike proximity blending
            // it has one continuous rim with no interior seam.
            if !union.is_empty() && shapes.len() > 1 {
                let mut r = shapes[0].r;
                for s in &shapes[1..] {
                    let (x, y) = (r.x.min(s.r.x), r.y.min(s.r.y));
                    r = Rect::new(x, y, (r.x + r.w).max(s.r.x + s.r.w) - x,
                        (r.y + r.h).max(s.r.y + s.r.h) - y);
                }
                shapes[0].r = r;
                shapes.truncate(1);
            }
            self.surface(frame, &shapes, sub, child.el, ev, opacity)?;
        }
        if ride {
            self.riding = false;
            let last = self.hits.len();
            if let Some(r) = &mut self.ride {
                r.last = last;
            }
        }
        if let Some(span) = span {
            frame.scroll_ends(span);
        }
        if let Some(tint) = hover_tint {
            frame.shape(r, clip, &tint);
        }
        if let Some((under, labels)) = backdrop {
            // The top edge fades in as content passes it, so a list at rest keeps a crisp
            // first row; the bottom one stays while the list scrolls at all.
            let above = fade * (offset / fade).clamp(0., 1.);
            let below = if content > r.h { fade } else { 0. };
            frame.fade_edges(&under, r, above, below, labels);
        }
        if clipping {
            frame.masks.pop();
        }
        if scroll && content > r.h {
            let h = (open * open / (content - item.under)).max(16.);
            let y = (open - h) * offset / (content - r.h);
            frame.shape(
                Rect::new(r.x + r.w - 6., r.y + y, 4., h),
                clip,
                &Ink::flat(0x77a8a8a8, 2.),
            );
        }
        Ok(())
    }
}

pub(super) struct Composition<'a> {
    root: &'a Element,
    frame: Rc<RefCell<Frame>>,
    state: Interaction<'a>,
    background: u32,
    material: i32,
    clock: Instant,
    /// Eased values of the signals named in `tween`: from, goal, elapsed ms.
    tweens: HashMap<String, (f32, f32, f32)>,
    tweened: Instant,
    design: (f32, f32),
    has_scroll: bool,
    /// The last layout, for the size of the window it was made for.
    laid: Option<((i32, i32), Item<'a>)>,
    /// The modal of that layout.
    modal: Option<usize>,
    /// When the disk was last asked about the files on view.
    looked: Instant,
    /// The signals as the last frame saw them.
    values: style::ReactiveEnv,
    /// The stamp of the values `values` was copied from, while it still holds them.
    stamp: Option<u64>,
}
impl<'a> Composition<'a> {
    fn render(&mut self, env: &Env, width: i32, height: i32) -> Result<(), String> {
        let scale = match WEB_SCALE.with(|s| s.get()) {
            Some(scale) => web_scale(scale, width, height),
            None => content_scale(),
        };
        self.render_at_scale(env, width, height, scale)?;
        #[cfg(feature = "webgpu")]
        if std::mem::take(&mut self.state.sheets.retry) {
            return self.render_at_scale(env, width, height, scale);
        }
        Ok(())
    }
    fn render_at_scale(&mut self, env: &Env, width: i32, height: i32, scale: f32) -> Result<(), String> {
        // A copy keeps the order of what it was made from, so one walk compares them.
        let same = |copy: &HashMap<String, String>| copy.len() == env.vars.len() && copy.iter().eq(env.vars.iter());
        let stamp = Some(env.vars.stamp());
        if FRAME_STAMP.with(|s| s.replace(stamp)) != stamp {
            FRAME_SIGNALS.with(|s| {
                let mut s = s.borrow_mut();
                if !same(&s) {
                    s.clone_from(&env.vars);
                }
            });
        }
        let (w, h) = (width as f32, height as f32);
        // Values on their way (`tween`) differ from the signals, so the frame after them copies again.
        let repaint = self.stamp != stamp && self.only_repaints(env, width, height);
        let mut values = std::mem::take(&mut self.values);
        let known = self.stamp.take() == stamp || same(&values.signals);
        if !known {
            values.signals.clone_from(&env.vars);
        }
        let mut ev = Eval {
            env,
            values,
            dims: style::DimEnv {
                window_w: Some(w),
                window_h: Some(h),
                design_w: Some(self.design.0),
                design_h: Some(self.design.1),
                ..Default::default()
            },
            remaining: 8192,
            comfort: Comfort { text: 1., still: false, contrast: false, accent: None },
        };
        // Signals named in `tween` reach the layout as a value on its way, so a panel whose size
        // depends on one slides instead of jumping. Handlers still see the real value.
        let mut sliding = false;
        if ev.number(self.root, "reduceMotion", 0.) == 0. {
            let took = self.tweened.elapsed().as_secs_f32() * 1000.;
            let span = lit(self.root, "tweenMs", 240.).max(1.);
            for name in style::string_ref(self.root, "tween").unwrap_or_default().split_whitespace() {
                let Some(goal) = env.vars.get(name).and_then(|v| v.parse::<f32>().ok()) else { continue };
                let t = self.tweens.entry(name.to_owned()).or_insert((goal, goal, span));
                if t.1 != goal {
                    *t = (tween_at(t, span), goal, 0.);
                } else if t.2 < span {
                    t.2 += took.clamp(1., 48.);
                }
                if t.2 < span {
                    sliding = true;
                    ev.values.signals.insert(name.to_owned(), format!("{:.4}", tween_at(t, span)));
                }
            }
        }
        self.tweened = Instant::now();
        ev.comfort = Comfort {
            text: (ev.number(self.root, "textScale", 100.) / 100.).clamp(0.7, 2.),
            still: ev.number(self.root, "reduceMotion", 0.) != 0.,
            contrast: ev.number(self.root, "contrast", 0.) != 0.,
            accent: color(self.root, "accent"),
        };
        let passing;
        if sliding {
            let mut moved = env.clone();
            (*moved.vars).clone_from(&ev.values.signals);
            passing = moved;
            ev.env = &passing;
        }
        // While a wheel scroll moves, a full-resolution frame of a large window lags the
        // wheel; labels stay vector-sharp, and the frame after the motion settles is sharp.
        let scrolling = self.state.wheeled.is_some_and(|t| t.elapsed().as_millis() < 180)
            || !self.state.glides.is_empty();
        let start = Instant::now();
        // Scrolling moves what is laid out already. The frame at rest is laid out again, so a
        // picture whose file came meanwhile still gets its size.
        // Other frames of a view in motion do that a few times a second.
        let still = (known || repaint) && !sliding;
        // The files of a browser document never change once it is mounted.
        let fresh = !still || !self.state.browser && self.looked.elapsed() > LOOK_AGAIN;
        if fresh {
            self.looked = Instant::now();
        }
        self.state.look = fresh;
        let kept = self.laid.take().filter(|(at, _)| (scrolling || !fresh) && still && *at == (width, height));
        self.drawn(scale, kept.is_none());
        let root = match kept {
            Some((_, root)) => root,
            None => {
                let mut root = Item::new(self.root, &ev)?;
                ev.expand(&self.root.children, &mut root.children, 0)?;
                root.measure(&ev, w, h, false);
                if self.has_scroll && !self.state.browser { frames::prepare(&mut root, false); }
                self.state.frames.laid(self.root, &root);
                if self.has_scroll {
                    root.measure_rows(false);
                    if self.state.browser { root.measure_rest(false); }
                }
                self.modal = root.modal_start();
                #[cfg(feature = "webgpu")]
                if self.has_scroll {
                    let plain = self.modal.is_none() && (self.root.name != "Stack" || flag(self.root, "freeLayout"));
                    self.state.sheets.laid(&root, plain);
                }
                root
            }
        };
        profile("layout", start);
        let mut frame = self.frame.borrow_mut();
        // Browser layers follow the frame scale, so the web keeps one density.
        let scale = if scrolling && WEB_SCALE.with(|s| s.get()).is_none() { 1. } else { scale };
        frame.clear_scaled(width as usize, height as usize, scale, self.background)?;
        self.state.scale = frame.scale;
        frame.wallpaper(self.material, self.state.dark);
        #[cfg(all(target_os = "linux", feature = "desktop-glass"))]
        if self.material == ffi::UI_NATIVE_MATERIAL_GLASS.0 as i32 && !super::desktop_glass::see_through() {
            frame.desktop(self.state.dark);
        }
        let s = &mut self.state;
        let now = self.clock.elapsed().as_secs_f32() * 1000.;
        if profiling() && scrolling && s.moving {
            profile("interval", self.clock + std::time::Duration::from_secs_f32(s.elapsed / 1000.));
        }
        s.delta = (now - s.elapsed).clamp(1., 64.);
        s.elapsed = now;
        s.frame_no += 1;
        s.decoding = 0.;
        s.forget_pictures();
        s.animate = sliding;
        s.still = ev.comfort.still;
        s.moving = scrolling;
        frame.scrolling.clear();
        if scrolling && !s.still {
            for ((r, _, max), id) in s.scroll.iter().zip(&s.scroll_ids) {
                if *max > 0. && (s.glides.contains_key(id) || r.contains(s.wheel_at.0, s.wheel_at.1)) {
                    frame.scrolling.push(*r);
                }
            }
        }
        #[cfg(feature = "webgpu")]
        s.sheets.begin();
        s.hits.clear();
        s.ride = None;
        s.riding = false;
        s.windows = false;
        s.menus.clear();
        s.escapes.clear();
        s.scroll_count = 0;
        let viewport = Rect::new(0., 0., w, h);
        // Reserve one capture surface below other controls, including when a
        // resize removes the overflow. DOM/HWND identity must stay stable.
        let implicit = self.root.name == "Stack" && !flag(self.root, "freeLayout");
        // The wheel reaches nested Scroll areas only through this surface.
        if implicit || self.has_scroll {
            s.target(&root, viewport, 1);
        }
        let dy = if implicit {
            s.scroll_offset(std::ptr::from_ref(self.root) as usize, viewport, root.content, false, None, GLIDE_PACE)
        } else {
            0.
        };
        let mut root = root;
        if implicit {
            root.rect.h = root.rect.h.max(root.content);
        }
        let start = Instant::now();
        s.modal_start = self.modal;
        s.modal_pointer = if s.modal_start.is_some() { s.pointer.take() } else { None };
        #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
        viewports::Layer::hide(&mut s.layers);
        s.draw(&root, &mut frame, &ev, (0., -dy), viewport, 0., 1.)?;
        #[cfg(feature = "webgpu")]
        let sheet_differs = s.end_sheet(&mut frame);
        #[cfg(not(feature = "webgpu"))]
        let sheet_differs = false;
        if let Some(pointer) = s.modal_pointer.take() { s.pointer = Some(pointer); }
        if implicit && root.content > h {
            let size = h * h / root.content;
            frame.shape(
                Rect::new(w - 6., dy * h / root.content, 4., size),
                viewport,
                &Ink::flat(0x99a8a8a8, 2.),
            );
        }
        s.carry_editors(&mut frame, &ev);
        #[cfg(feature = "webgpu")]
        if frame.lifts {
            viewports::Layer::lift(&mut s.layers, &mut frame);
        }
        // Only what changed since the last frame is painted.
        let again = frame.finish()?;
        resolve_auto_ink(&mut frame, s.dark);
        acrylic::settle(&mut frame);
        if frame.differs() || sheet_differs {
            s.shown = s.shown % 512 + 1;
        }
        s.settling = scrolling && !s.animate && !again && s.glides.is_empty();
        #[cfg(feature = "webgpu")]
        {
            frame.settle_in = if s.settling && s.browser && !frame.has_sprites() {
                s.wheeled.map_or(0, |t| 181u32.saturating_sub(t.elapsed().as_millis() as u32).max(1))
            } else {
                0
            };
        }
        s.animate |= scrolling || again;
        s.sprites = frame.has_sprites();
        s.links = std::mem::take(&mut frame.links);
        #[cfg(windows)]
        {
            let areas: Vec<i32> = s.links.iter().flat_map(|(r, _)| [r.x, r.y, r.w, r.h].map(|v| v.round() as i32)).collect();
            unsafe { UINative_Win32LinkAreas(areas.as_ptr(), (areas.len() / 4) as i32) };
        }
        profile("draw", start);
        #[cfg(all(any(windows, target_os = "linux"), feature = "desktop-glass"))]
        super::desktop_glass::publish(
            frame
                .glass
                .iter()
                .map(|c| super::desktop_glass::Region { x: c.r.x, y: c.r.y, width: c.r.w, height: c.r.h, radius: c.radius })
                .collect(),
        );
        #[cfg(all(target_os = "linux", feature = "desktop-glass"))]
        if super::desktop_glass::see_through() {
            let handle = unsafe { ffi::UINative_WindowHandle() } as isize;
            super::desktop_glass::follow(handle, desktop_changed);
            let (w, h, scale) = (frame.width as i32, frame.height as i32, frame.scale);
            super::desktop_glass::present_pill(&mut frame.pixels, w, h, scale);
            frame.spoiled = true;
        }
        if detailed_profile() {
            use std::io::Write;
            let path = std::env::temp_dir().join("mocida-profile.log");
            if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
                SELF_TIME.with(|m| {
                    for (name, (ms, n)) in m.borrow_mut().drain() {
                        let _ = writeln!(f, "agg:{name}:{n} {ms:.3}");
                    }
                });
            }
        }
        self.laid = Some(((width, height), root));
        self.values = ev.values;
        self.stamp = stamp.filter(|_| !sliding);
        let live = s.scroll_count;
        for (gone, (_, y, max)) in s.scroll_ids.drain(live..).zip(s.scroll.drain(live..)) {
            s.scroll_kept.insert(gone, (y, max));
        }
        Ok(())
    }
}

impl<'a> Form<'a> {
    pub(super) fn mount_composed(
        &mut self,
        root: &'a Element,
        cfg: &WindowConfig,
    ) -> Result<(), String> {
        let root = if root.name == "App" {
            only(
                root,
                &["title", "width", "height", "background", "backdrop"],
            )?;
            let [Node::Element(child)] = root.children.as_slice() else {
                return Err("expected one App root".into());
            };
            child
        } else {
            root
        };
        #[cfg(windows)]
        if let Some(font) = style::string_prop(root, "emojiFont").and_then(|f| std::ffi::CString::new(f).ok()) {
            extern "C" {
                fn UIWin32_SetEmojiFont(path: *const std::os::raw::c_char) -> i32;
            }
            // Missing file: the system emoji stay.
            unsafe { UIWin32_SetEmojiFont(font.as_ptr()) };
        }
        #[cfg(windows)]
        if let Some(font) = style::string_prop(root, "textFont").and_then(|f| std::ffi::CString::new(f).ok()) {
            extern "C" {
                fn UIWin32_SetTextFont(path: *const std::os::raw::c_char) -> i32;
            }
            unsafe { UIWin32_SetTextFont(font.as_ptr()) };
        }
        let (r, g, b, a) = cfg.background;
        let mut layer = Composition {
            root,
            frame: Rc::default(),
            state: Interaction {
                browser: self.assets.browser,
                dark: self.dark,
                ..Default::default()
            },
            background: u32::from_be_bytes([a, r, g, b]),
            material: self.material,
            clock: Instant::now(),
            tweens: HashMap::new(),
            tweened: Instant::now(),
            design: (cfg.width as f32, cfg.height as f32),
            laid: None,
            modal: None,
            has_scroll: root.name == "Scroll" || has_scroll(&root.children),
            looked: Instant::now(),
            values: style::ReactiveEnv { signals: HashMap::new() },
            stamp: None,
        };
        if let Some(folder) = &self.assets.root {
            DOCUMENT.with(|d| d.borrow_mut().clone_from(folder));
        }
        collect_pictures(&root.children, &self.assets, &mut layer.state.pictures)?;
        #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
        viewports::Layer::collect(root, self, &mut layer.state.layers)?;
        acrylic::prepare(root);
        layer.render(&self.env, cfg.width, cfg.height)?;
        if has_occluding_glass(&root.children) {
            paint::warm_print();
        }
        let base = ffi::UINativeControl {
            kind: ffi::UI_NATIVE_CANVAS.0 as i32,
            minimum: 1,
            ..Default::default()
        };
        let index = self.container(base, containers::root_item(), Binding::None)?;
        self.canvases
            .push(canvases::Entry::composite(index, layer.frame.clone()));
        let mut mouse = 1;
        let mut natives = Vec::new();
        let mut controls = Vec::new();
        reserve_targets(&root.children, 1, &mut mouse, &mut natives, &mut controls);
        // Every branch is validated now, not only the one shown first.
        for el in controls {
            self.mouse_binding(el, target_kind(&el.name))?;
        }
        for hit in &layer.state.hits {
            if hit.kind < 0 {
                let have = natives
                    .iter()
                    .filter(|(e, k)| std::ptr::eq(*e, hit.el) && *k == hit.kind)
                    .count();
                let need = layer
                    .state
                    .hits
                    .iter()
                    .filter(|h| std::ptr::eq(h.el, hit.el) && h.kind == hit.kind)
                    .count();
                if have < need {
                    natives.push((hit.el, hit.kind));
                }
            }
        }
        let shown = layer.state.hits.iter().filter(|h| h.kind >= 0).count();
        let budget = 1023usize.saturating_sub(natives.len());
        if shown > budget {
            return Err("composition needs more than 1024 controls".into());
        }
        // Conditional branches rarely show together: the pool needs what one frame shows,
        // and hundreds of idle windows would only slow the start.
        let mouse = mouse.min(420).max(shown).min(budget);
        layer.state.pool_start = self.controls.len();
        for _ in 0..mouse {
            let c = ffi::UINativeControl {
                kind: ffi::UI_NATIVE_MOUSE_AREA.0 as i32,
                value: 1,
                ..Default::default()
            };
            self.container(c, containers::root_item(), Binding::None)?;
        }
        layer.state.pool = vec![(0, 0); mouse];
        for (el, kind) in natives {
            let (c, binding) = self.native_control(el, kind)?;
            let index = self.container(c, containers::root_item(), binding)?;
            layer.state.natives.push((element_key(el), kind, index));
        }
        self.composed = Some(layer);
        self.place_composed().map_err(String::from)
    }
    fn native_control(
        &mut self,
        el: &'a Element,
        kind: i32,
    ) -> Result<(ffi::UINativeControl, Binding), String> {
        let mut c = ffi::UINativeControl {
            kind: -kind,
            fontSize: 15,
            ..Default::default()
        };
        let mut binding = Binding::None;
        if kind == -37 {
            c.kind = ffi::UI_NATIVE_VIDEO.0 as i32;
            only_video_props(el)?;
            if find_prop(el, "playing").is_some() {
                c.value |= ffi::UI_NATIVE_VIDEO_AUTOPLAY.0 as i32;
            }
            if find_prop(el, "muted").is_some() && flag(el, "muted") {
                c.value |= ffi::UI_NATIVE_VIDEO_MUTED.0 as i32;
            }
            if find_prop(el, "controls").is_some() && flag(el, "controls") {
                c.value |= ffi::UI_NATIVE_VIDEO_CONTROLS.0 as i32;
            }
            if find_prop(el, "onClose").is_some() {
                if c.value & ffi::UI_NATIVE_VIDEO_CONTROLS.0 as i32 == 0 {
                    return Err("Video: onClose needs controls".into());
                }
                c.value |= ffi::UI_NATIVE_VIDEO_CLOSE.0 as i32;
            }
            if find_prop(el, "loop").is_some() && flag(el, "loop") {
                c.value |= ffi::UI_NATIVE_VIDEO_REPEAT.0 as i32;
            }
            c.maximum = 1000;
            c.minimum = lit(el, "radius", 0.).max(0.) as i32;
            // The player is created with a clip even while it is hidden.
            c.assetPath = self.assets.store(&video_path(""))?;
            c.imageFit = ffi::UI_NATIVE_FIT_CONTAIN.0 as i32;
        } else if kind == -2 {
            binding = self.button_actions(el)?;
        } else {
            c.assetPath = self.assets.placeholder(el)?;
            if find_prop(el, "value").is_some() {
                let name = ident(el, "value")?;
                if self.integers.contains(name) || self.env.get(name).is_none() {
                    return Err("TextField expects a string signal".into());
                }
                if find_prop(el, "onChange").is_some() {
                    let h = handler(el, "onChange")?;
                    if !matches!(parse_str_actions(h).as_slice(),[StrAction::TwoWay{name:dest}] if dest==name)
                    {
                        return Err("expected two way text binding".into());
                    }
                }
                binding = self.input_binding(el, &mut c, name, "onSubmit")?;
                if let Some(files) = self.incoming_files(el)? {
                    self.incoming = Some(files);
                    self.dragging = self.drag_signal(el)?;
                }
                c.value = i32::from(flag(el, "password"));
            }
        }
        Ok((c, binding))
    }
    fn mouse_binding(&self, el: &'a Element, kind: i32) -> Result<Binding, String> {
        let mut binding = Binding::None;
        if kind == 7 || kind == 5 {
            binding = self.button_actions(el)?;
        }
        if kind == 3 && el.name != "Toggle" {
            binding = self.check_state(el, &mut ffi::UINativeControl::default())?;
        }
        let keys: &[&str] = match kind {
            2 => {
                if materials::slider_key(el) == "value" {
                    &["value"]
                } else {
                    &["bind"]
                }
            }
            3 if el.name == "Toggle" => &["isOn"],
            8 => &["selected"],
            5 => &["dragXSignal", "dragYSignal", "dragDySignal", "dropSignal"],
            _ => &[],
        };
        for k in keys {
            if kind == 5 && find_prop(el, k).is_none() {
                continue;
            }
            let name = signal(el, k);
            if !self.integers.contains(&name) {
                return Err(format!("{k} needs an integer signal ({name})"));
            }
        }
        Ok(binding)
    }
    fn place_composed(&mut self) -> Result<(), &'static str> {
        let count = self.controls.len();
        let layer = self.composed.as_mut().unwrap();
        let s = &mut layer.state;
        let animate = if s.animate { 1 } else if s.sprites { 2 } else { 0 };
        let shown = s.shown;
        let mut map = std::mem::take(&mut s.map);
        map.clear();
        map.resize(count, 0);
        let mut used = vec![false; s.natives.len()];
        let mut next = 0;
        for (i, hit) in s.hits.iter().enumerate() {
            let control = if hit.kind < 0 {
                let key = element_key(hit.el);
                let j = (0..s.natives.len())
                    .find(|&j| !used[j] && s.natives[j].0 == key && s.natives[j].1 == hit.kind)
                    .ok_or("native control was not reserved")?;
                used[j] = true;
                s.natives[j].2
            } else {
                // Nothing of it shows, so nothing of it can be pressed.
                if hit.visible.w <= 0. || hit.visible.h <= 0. {
                    continue;
                }
                if next >= s.pool.len() {
                    return Err("too many composed targets");
                }
                next += 1;
                s.pool_start + next - 1
            };
            map[control] = i + 1;
        }
        // Only the controls in use are copied; the idle rest of the pool is passed over below.
        let placed: Vec<(usize, &'a Element, i32, Rect, String)> = map
            .iter()
            .enumerate()
            .filter_map(|(index, &h)| {
                h.checked_sub(1).map(|h| {
                    let hit = &s.hits[h];
                    (index, hit.el, hit.kind, hit.visible, if hit.kind < 0 { hit.label.clone() } else { String::new() })
                })
            })
            .collect();
        let pool_start = s.pool_start;
        let mut rebind = Vec::new();
        for (slot, assigned) in s.pool.iter_mut().enumerate() {
            let key = map[pool_start + slot]
                .checked_sub(1)
                .map_or((0, 0), |h| (element_key(s.hits[h].el), s.hits[h].kind));
            if *assigned != key {
                *assigned = key;
                rebind.push(pool_start + slot);
            }
        }
        s.map = map;
        let lifted = s.lifted.clone();
        let find = |index: usize| placed.binary_search_by_key(&index, |p| p.0).ok().map(|i| &placed[i]);
        let base = &mut self.controls[0];
        base.width = self.client_width;
        base.height = self.client_height;
        base.value = animate;
        base.fontSize = shown;
        for index in rebind {
            let binding = match find(index) {
                Some((_, el, kind, ..)) => self.mouse_binding(*el, *kind).map_err(|e| {
                    eprintln!("mui-native: {e}");
                    "invalid composed control"
                })?,
                None => Binding::None,
            };
            self.slots[index].binding = binding;
        }
        let mut ahead = placed.iter().skip_while(|p| p.0 == 0).peekable();
        for index in 1..count {
            let mouse = self.controls[index].kind == ffi::UI_NATIVE_MOUSE_AREA.0 as i32;
            let target = ahead.next_if(|p| p.0 == index);
            let Some((_, el, kind, visible, label)) = target else {
                let c = &mut self.controls[index];
                if mouse {
                    c.minimum = 0;
                    c.maximum = 0;
                } else if c.kind == ffi::UI_NATIVE_VIDEO.0 as i32 {
                    // Nothing shows it any more, so nothing of it is heard either.
                    video_control(index, true, false, 100, -1);
                }
                c.x = 0;
                c.y = self.client_height.clamp(0, 32767);
                c.width = 1;
                c.height = 1;
                continue;
            };
            if mouse {
                let c = &mut self.controls[index];
                c.minimum = *kind;
                c.maximum = mouse_events(el, *kind);
                c.value = 1;
            } else if *kind == -5 && find_prop(el, "value").is_some() {
                self.controls[index].minimum = i32::from(lifted.iter().any(|r| r.intersection(*visible) == *visible));
                self.controls[index].textColor = match color(el, "color") {
                    Some(AUTO_INK) => pinned_ink().unwrap_or(0),
                    Some(ink) if ink >> 24 == 255 => ink,
                    _ => 0,
                };
                let name = signal_ref(el, "value");
                let updated = self.env.get(&name).unwrap_or("");
                let slot = &mut self.slots[index];
                if slot.text.as_bytes() != updated.as_bytes() {
                    slot.text = CString::new(updated).map_err(|_| "invalid input value")?;
                    self.controls[index].text = slot.text.as_ptr();
                }
            } else if *kind == -37 {
                let src = video_source(*el, &self.env);
                let path = video_path(&src);
                let slot = &mut self.slots[index];
                if slot.text.as_bytes() != path.as_bytes() {
                    slot.text = CString::new(path).map_err(|_| "invalid video path")?;
                    self.controls[index].assetPath = slot.text.as_ptr();
                }
                let read = |k: &str, other: i32| {
                    if find_prop(*el, k).is_none() { other } else { live(*el, k, other as f32, &self.env) as i32 }
                };
                let (still, muted, speed) = (read("playing", 1) == 0, read("muted", 0) != 0, read("speed", 100));
                let seek = signal(*el, "seekSignal");
                let mut to = -1;
                if !seek.is_empty() {
                    let at = self.env.get(&seek).and_then(|v| v.parse::<i32>().ok()).unwrap_or(-1);
                    // Anything outside 0..100 asks for nothing.
                    if (0..=100).contains(&at) {
                        to = at * 10;
                        self.env.vars.insert(seek, "-1".into());
                    }
                }
                video_control(index, still, muted, speed, to);
            } else if *kind == -5 {
                // An unbound editor owns its text across focus changes and repaints.
            } else if *kind < 0 && self.slots[index].text.as_bytes() != label.as_bytes() {
                let slot = &mut self.slots[index];
                slot.text = CString::new(label.as_str()).map_err(|_| "invalid label")?;
                self.controls[index].text = slot.text.as_ptr();
            }
            // Hit testing follows the visible surface. Retain the full area
            // for mapping a pointer to a segment or slider value.
            let mut r = *visible;
            if r.w <= 0. || r.h <= 0. {
                r = Rect::new(0., self.client_height as f32, 1., 1.);
            }
            let c = &mut self.controls[index];
            c.x = r.x.round().clamp(0., 32767.) as i32;
            c.y = r.y.round().clamp(0., 32767.) as i32;
            c.width = r.w.round().clamp(1., 32767.) as i32;
            c.height = r.h.round().clamp(1., 32767.) as i32;
        }
        Ok(())
    }
    // The wheel handler only changes scroll and pointer state. Reach actions
    // run later in refresh_composed, after the frame-key comparison.
    pub(super) fn wheel_target(&self, index: usize) -> bool {
        let Some(layer) = self.composed.as_ref() else { return false; };
        let s = &layer.state;
        s.map.get(index).and_then(|id| id.checked_sub(1))
            .and_then(|idx| s.hits.get(idx)).is_some_and(|hit| hit.kind == 1)
    }
    /// Everything an input event can change that affects the next frame. Equal
    /// keys before and after an event mean its repaint can be skipped.
    pub(super) fn frame_key(&self, wheel: bool) -> u64 {
        use std::hash::{Hash, Hasher};
        let mut h = std::collections::hash_map::DefaultHasher::new();
        if !wheel {
            thread_local! {
                static SIGNALS: std::cell::Cell<Option<(u64, u64)>> = const { std::cell::Cell::new(None) };
            }
            let stamp = self.env.vars.stamp();
            let signals = match SIGNALS.with(|s| s.get()) {
                Some((at, sum)) if at == stamp => sum,
                _ => {
                    let mut sum = 0u64;
                    for entry in &self.env.vars {
                        let mut h = std::collections::hash_map::DefaultHasher::new();
                        entry.hash(&mut h);
                        sum = sum.wrapping_add(h.finish());
                    }
                    SIGNALS.with(|s| s.set(Some((stamp, sum))));
                    sum
                }
            };
            signals.hash(&mut h);
        }
        if let Some(layer) = &self.composed {
            let s = &layer.state;
            s.pointer.map(|(x, y)| (x.to_bits(), y.to_bits())).hash(&mut h);
            s.previous.map(|(x, y)| (x.to_bits(), y.to_bits())).hash(&mut h);
            s.fluid.map(|(id, t)| (id, t.to_bits())).hash(&mut h);
            (s.pressed, s.active, s.focus, s.animate, s.travel.to_bits()).hash(&mut h);
            for (_, x, y) in &s.scroll {
                (x.to_bits(), y.to_bits()).hash(&mut h);
            }
            // Where the wheel wants to go: nothing else changes when the pointer rests.
            for (_, id) in s.scroll.iter().zip(&s.scroll_ids) {
                s.glides.get(id).map(|g| g.goal.to_bits()).hash(&mut h);
            }
        }
        h.finish()
    }

    /// Lets the browser host show uncovered scenes above the backing.
    #[cfg(feature = "webgpu")]
    pub(super) fn lift_scenes(&mut self) {
        if let Some(layer) = &self.composed {
            let mut frame = layer.frame.borrow_mut();
            frame.lifts = true;
            frame.keep_labels_above();
        }
    }

    #[cfg(test)]
    pub(super) fn composed_labels(&self) -> Vec<String> {
        let frame = self.composed.as_ref().unwrap().frame.borrow();
        frame.labels.iter().map(|l| l.text.clone()).collect()
    }

    pub(super) fn refresh_composed(&mut self) -> Result<(), &'static str> {
        if self.batching {
            self.refresh_pending |= self.composed.is_some();
            return Ok(());
        }
        let Some(layer) = self.composed.as_mut() else {
            return Ok(());
        };
        #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
        for camera in &self.cameras {
            camera.follow(&self.env);
        }
        let start = Instant::now();
        layer
            .render(&self.env, self.client_width, self.client_height)
            .map_err(|e| {
                eprintln!("mui-native: composition failed: {e}");
                "composition failed"
            })?;
        profile("render", start);
        let start = Instant::now();
        let placed = self.place_composed();
        if let Err(e) = &placed {
            eprintln!("mui-native: place failed: {e}");
        }
        profile("place", start);
        placed?;
        let s = &mut self.composed.as_mut().unwrap().state;
        let done = std::mem::take(&mut s.finished);
        let (start, end): (Vec<_>, Vec<_>) = std::mem::take(&mut s.reached).into_iter().partition(|(_, start)| *start);
        if done.is_empty() && start.is_empty() && end.is_empty() {
            return Ok(());
        }
        self.run_handlers(done, "onEnd")?;
        self.run_handlers(start.into_iter().map(|(el, _)| el).collect(), "onReachStart")?;
        self.run_handlers(end.into_iter().map(|(el, _)| el).collect(), "onReachEnd")?;
        self.refresh_composed()
    }
    /// Runs a handler of each element as one change.
    fn run_handlers(&mut self, from: Vec<&'a Element>, key: &str) -> Result<(), &'static str> {
        self.batching = true;
        let mut result = Ok(());
        for el in from {
            let actions = actions_of(el, key);
            result = result.and(self.apply_actions(actions));
        }
        self.batching = false;
        self.refresh_pending = false;
        result
    }
    /// Players report where they are, which needs the poll timer.
    pub(super) fn has_videos(&self) -> bool {
        self.composed.as_ref().is_some_and(|l| l.state.natives.iter().any(|n| n.1 == -37))
    }
    /// Copies the position of the players on screen into their signals.
    pub(super) fn poll_videos(&mut self) -> Result<bool, &'static str> {
        let Some(layer) = self.composed.as_mut() else {
            return Ok(false);
        };
        let s = &mut layer.state;
        let mut over = Vec::new();
        let mut shut = Vec::new();
        let mut dirty = false;
        for &(_, kind, index) in &s.natives {
            let Some(hit) = s.map.get(index).and_then(|id| id.checked_sub(1)).and_then(|h| s.hits.get(h)) else {
                continue;
            };
            if kind != -37 {
                continue;
            }
            let Some([_, now, total, ended]) = video_state(index) else {
                continue;
            };
            let share = if total > 0. { (now / total * 100.).round().clamp(0., 100.) } else { 0. };
            let clock = format!("{}:{:02}", now as i64 / 60, now as i64 % 60);
            for (key, value) in [("progressSignal", format!("{share:.0}")), ("clockSignal", clock)] {
                let name = signal(hit.el, key);
                if !name.is_empty() && self.env.get(&name) != Some(value.as_str()) {
                    self.env.vars.insert(name, value);
                    dirty = true;
                }
            }
            if ended == 2. {
                shut.push(hit.el);
                continue;
            }
            if ended == 0. {
                s.ended.retain(|&i| i != index);
            } else if !s.ended.contains(&index) {
                s.ended.push(index);
                if find_prop(hit.el, "onEnded").is_some() {
                    over.push(hit.el);
                }
            }
        }
        if !over.is_empty() {
            self.run_handlers(over, "onEnded")?;
            dirty = true;
        }
        if !shut.is_empty() {
            self.run_handlers(shut, "onClose")?;
            dirty = true;
        }
        if dirty {
            self.refresh_composed()?;
        }
        Ok(dirty)
    }
    /// Where the content of the Scroll whose targets travel together shows, and where it begins.
    #[cfg(feature = "webgpu")]
    pub(super) fn composed_ride(&self) -> Option<[f32; 6]> {
        let r = self.composed.as_ref()?.state.ride?;
        Some([r.area.x, r.area.y, r.area.w, r.area.h, r.origin.0, r.origin.1])
    }
    /// The whole place of a target that only the Scroll's edge cuts, from where its content begins.
    #[cfg(feature = "webgpu")]
    pub(super) fn composed_rider(&self, index: usize) -> Option<[i64; 4]> {
        let s = &self.composed.as_ref()?.state;
        let r = s.ride?;
        let h = s.map.get(index)?.checked_sub(1)?;
        if h < r.first || h >= r.last {
            return None;
        }
        let hit = &s.hits[h];
        if s.sheets.now.is_some() {
            // Everything on a sheet travels with it.
            let a = if hit.visible == hit.area.intersection(r.area) { hit.area } else { hit.visible };
            if a.w <= 0. || a.h <= 0. {
                return None;
            }
            let n = |v: f32| v.round() as i64;
            return Some([n(a.x - r.origin.0), n(a.y - r.origin.1), n(a.w).max(1), n(a.h).max(1)]);
        }
        if hit.kind <= 1 || hit.visible != hit.area.intersection(r.area) {
            return None;
        }
        let a = hit.area;
        let n = |v: f32| v.round() as i64;
        Some([n(a.x - r.origin.0), n(a.y - r.origin.1), n(a.w).max(1), n(a.h).max(1)])
    }
    /// What `composed_accessibility` reads besides the signals.
    #[cfg(feature = "webgpu")]
    pub(super) fn composed_target(&self, index: usize) -> Option<(usize, i32, &str)> {
        let s = &self.composed.as_ref()?.state;
        let hit = s.hits.get(s.map.get(index)?.checked_sub(1)?)?;
        Some((element_key(hit.el), hit.kind, hit.label.as_str()))
    }
    #[cfg(feature = "webgpu")]
    pub(super) fn composed_accessibility(&self, index: usize) -> Option<serde_json::Value> {
        let hit = self
            .composed
            .as_ref()?
            .state
            .hits
            .get(self.composed.as_ref()?.state.map.get(index)?.checked_sub(1)?)?;
        let el = hit.el;
        if hit.kind == -5 {
            return Some(
                serde_json::json!({"role":"textbox","name":signal(el,"value"),"disabled":!materials::enabled(el,&self.env)}),
            );
        }
        let role = match hit.kind {
            2 | 8 => "slider",
            3 if el.name == "Checkbox" => "checkbox",
            3 => "switch",
            7 if el.name == "Button" => "button",
            7 => "radio",
            5 if group_click(el) => "button",
            _ => return None,
        };
        let key = match hit.kind {
            2 => materials::slider_key(el),
            8 => "selected",
            _ => materials::switch_key(el),
        };
        let name = signal(el, key);
        let value = if hit.kind == 5 {
            "0".to_owned()
        } else if hit.kind == 3 || hit.kind == 7 {
            i32::from(materials::state(el, &self.env)).to_string()
        } else {
            self.env.get(&name)?.to_string()
        };
        let max = if hit.kind == 8 {
            el.children.len().saturating_sub(1) as f32
        } else {
            lit(el, "max", 100.)
        };
        let spoken = if hit.label.is_empty() {
            group_name(el).unwrap_or(name)
        } else {
            hit.label.clone()
        };
        let mut out = serde_json::json!({"name":spoken,"value":value,"role":role,"disabled":!materials::enabled(el,&self.env),"min":lit(el,"min",0.),"max":max});
        if let Ok(Some(href)) = navigation::button_href(el) {
            out["role"] = "link".into();
            out["href"] = href.into();
        }
        Some(out)
    }
    pub(super) fn composed_event(
        &mut self,
        index: usize,
        code: i32,
        text: &str,
    ) -> Result<bool, &'static str> {
        let Some(layer) = self.composed.as_mut() else {
            return Ok(false);
        };
        let s = &mut layer.state;
        if index == 0 {
            if code == 13 {
                let mut at = text.split(',').map(|v| v.parse::<i32>().unwrap_or(0) as f32);
                let (x, y) = (at.next().unwrap_or(0.), at.next().unwrap_or(0.));
                let Some(el) = s.menus.iter().rev().find(|(_, r)| r.contains(x, y)).map(|(el, _)| *el) else {
                    return Ok(true);
                };
                for (key, v) in [("menuXSignal", x), ("menuYSignal", y)] {
                    let name = signal(el, key);
                    if !name.is_empty() {
                        self.env.vars.insert(name, (v as i32).to_string());
                    }
                }
                let actions = actions_of(el, "onRightClick");
                self.apply_actions(actions)?;
                self.refresh_composed()?;
                return Ok(true);
            }
            if code == 15 {
                // Only what is on top closes. With nothing open the key does nothing.
                if let Some(el) = s.escapes.last().copied() {
                    self.apply_actions(actions_of(el, "onEscape"))?;
                    self.refresh_composed()?;
                }
                return Ok(true);
            }
            if code != 10 {
                return Err("invalid animation event");
            }
            // A precision wheel moves the document directly. The timer between
            // two samples need not rebuild that same frame. Do not skip the
            // end of motion, actual animations or a due sprite.
            if s.settling && s.glides.is_empty()
                && s.wheeled.is_some_and(|t| t.elapsed().as_millis() < 180)
                && (!s.sprites || layer.frame.borrow().sprites_due() == 0)
            {
                return Ok(true);
            }
            if !s.animate && s.sprites {
                let due = layer.frame.borrow().sprites_due();
                if due < 2 {
                    if due == 1 {
                        // The next paint picks their frame. Another number asks for that paint.
                        s.turn = s.turn % 512 + 1;
                        self.controls[index].fontSize = 512 + s.turn;
                    }
                    return Ok(true);
                }
            }
        } else {
            let id = s.map.get(index).copied().unwrap_or(0);
            if id == 0 {
                // A parked control can still deliver a queued pointer event.
                return Ok(true);
            }
            let hit = s.hits.get(id - 1).ok_or("invalid composed target")?;
            let el = hit.el;
            if code == 11 {
                s.focus = if text == "1" { id } else { 0 };
                s.focus_owner = std::ptr::from_ref(el) as usize;
            } else if hit.kind == -5 && code == 0 {
                self.slots[index].text = CString::new(text).map_err(|_| "invalid input")?;
                self.controls[index].text = self.slots[index].text.as_ptr();
                return Ok(find_prop(el, "value").is_none());
            } else if hit.kind < 0 {
                return Ok(false);
            } else {
                let mut coords = text
                    .split(',')
                    .map(|v| v.parse::<i32>().unwrap_or(0) as f32);
                let (x, y) = (coords.next().unwrap_or(0.), coords.next().unwrap_or(0.));
                let r = hit.area;
                let kind = hit.kind;
                if !materials::enabled(el, &self.env) {
                    return Ok(true);
                }
                if matches!(kind, 2 | 3 | 7 | 8) {
                    if code == 2 {
                        s.active = id;
                        s.pressed = true;
                    }
                    if matches!(code, 1 | 4 | 8) && s.active == id {
                        s.active = 0;
                        s.pressed = false;
                    }
                    if matches!(code, 1 | 4 | 8) && s.fluid.is_some_and(|(f, _)| f == id) {
                        s.fluid = None;
                        s.animate = true;
                    }
                }
                match (kind, code) {
                    (7, 1) => {
                        if !text.is_empty() {
                            s.pointer = Some((x, y));
                        }
                        // The browser host opens these links itself.
                        if let Ok(Some(href)) = navigation::button_href(el) {
                            rich::open(&href);
                        }
                        if matches!(self.slots[index].binding, Binding::None) {
                            self.refresh_composed()?;
                        }
                        return Ok(false);
                    }
                    (8, 1 | 12) => {
                        let name = signal(el, "selected");
                        let count = el.children.len().max(1) as i32;
                        let old = self
                            .env
                            .get(&name)
                            .and_then(|v| v.parse::<i32>().ok())
                            .unwrap_or(0);
                        let selected = if code == 1 {
                            ((x - r.x) * count as f32 / r.w.max(1.)).floor() as i32
                        } else {
                            match text {
                                "Home" => 0,
                                "End" => count - 1,
                                "ArrowLeft" | "ArrowDown" => old.saturating_sub(1),
                                _ => old.saturating_add(1),
                            }
                        };
                        self.env
                            .vars
                            .insert(name, selected.clamp(0, count - 1).to_string());
                    }
                    (8, 7) => {
                        let count = el.children.len().max(1) as f32;
                        let at = ((x - r.x) * count / r.w.max(1.) - 0.5).clamp(0., count - 1.);
                        s.fluid = Some((id, at));
                        let name = signal(el, "selected");
                        self.env.vars.insert(name, (at.round() as i32).to_string());
                    }
                    (2, 1 | 8) | (8, 2 | 8) | (3 | 7, 2) => {}
                    (2 | 3 | 7 | 8, 3..=5) => {}
                    (1, 1) => {
                        s.previous = None;
                        let link = s.links.iter().rev().find(|(r, _)| r.contains(x, y)).map(|(_, url)| url.clone());
                        if let Some(url) = link {
                            rich::open(&url);
                        }
                        return Ok(true);
                    }
                    (1, 9) if s.browser && touched(text) => {
                        let delta = coords.next().unwrap_or(0.);
                        s.touch(x, y, delta);
                    }
                    (1, 9) => {
                        let gliding = !s.glides.is_empty();
                        let delta = coords.next().unwrap_or(0.);
                        // Win32 marks coalesced partial detents. Older hosts and
                        // other platforms still send the original three fields.
                        let precise = coords.next() == Some(1.);
                        s.wheel(x, y, delta, precise);
                        // The frames of the glide are on their way: no extra one per step.
                        if gliding && !s.glides.is_empty() {
                            return Ok(false);
                        }
                    }
                    (2, 12) => {
                        let min = live(el, "min", 0., &self.env) as i32;
                        let max = (live(el, "max", 100., &self.env) as i32).max(min);
                        let key = signal(el, materials::slider_key(el));
                        let old = self
                            .env
                            .get(&key)
                            .and_then(|s| s.parse::<i32>().ok())
                            .unwrap_or(min);
                        let next = match text {
                            "Home" => min,
                            "End" => max,
                            "ArrowRight" | "ArrowUp" => old.saturating_add(1),
                            "ArrowLeft" | "ArrowDown" => old.saturating_sub(1),
                            _ => return Err("invalid slider key"),
                        };
                        self.env.vars.insert(key, next.clamp(min, max).to_string());
                    }
                    (2, 2 | 7) => {
                        let min = live(el, "min", 0., &self.env);
                        let pad = materials::slider_geometry(el, r).1;
                        let t = ((x - r.x - pad) / (r.w - 2. * pad).max(1.)).clamp(0., 1.);
                        s.fluid = Some((id, t));
                        let next = (min + t * (live(el, "max", 100., &self.env) - min)).round() as i32;
                        self.env
                            .vars
                            .insert(signal(el, materials::slider_key(el)), next.to_string());
                    }
                    (3, 1) => {
                        if el.name != "Toggle"
                            && (find_prop(el, "onChange").is_some()
                                || find_prop(el, "onClick").is_some())
                        {
                            self.refresh_composed()?;
                            return Ok(false);
                        }
                        let key = signal(el, materials::switch_key(el));
                        if key.is_empty() {
                            return Ok(true);
                        }
                        let on = self.env.get(&key) == Some("0");
                        self.env.vars.insert(key, i32::from(on).to_string());
                    }
                    (6, 2) => s.pressed = true,
                    (5 | 6, 1 | 8) => {
                        s.pressed = false;
                        let dragged = s.previous.take().is_some();
                        let drop = signal(el, "dropSignal");
                        if kind == 5 && dragged && !drop.is_empty() {
                            self.env.vars.insert(drop, "1".into());
                        }
                        let click = kind == 5 && code == 1 && dragged && s.travel < 6.;
                        if click && !matches!(self.slots[index].binding, Binding::None) {
                            self.refresh_composed()?;
                            return Ok(false);
                        }
                    }
                    (6, 7) => {}
                    (1 | 5, 2) => {
                        s.pressed = hit.kind == 5;
                        s.previous = Some((x, y));
                        s.travel = 0.;
                        let dy = signal(el, "dragDySignal");
                        if hit.kind == 5 && !dy.is_empty() {
                            self.env.vars.insert(dy, "0".into());
                        }
                    }
                    (1 | 5, 7) => {
                        if let Some((px, py)) = s.previous.replace((x, y)) {
                            s.travel += (x - px).abs() + (y - py).abs();
                            if hit.kind == 1 {
                                s.drag(px, py, py - y);
                            } else {
                                let nx = (r.x + x - px)
                                    .clamp(0., (self.client_width as f32 - r.w).max(0.));
                                let ny = (r.y + y - py)
                                    .clamp(0., (self.client_height as f32 - r.h).max(0.));
                                for (k, v) in [("dragXSignal", nx), ("dragYSignal", ny)] {
                                    let key = signal(el, k);
                                    if !key.is_empty() {
                                        self.env.vars.insert(key, v.round().to_string());
                                    }
                                }
                                // How far the pointer went since the press, for lists that
                                // reorder by dragging a row.
                                let key = signal(el, "dragDySignal");
                                if !key.is_empty() {
                                    let total = self.env.get(&key).and_then(|v| v.parse::<f32>().ok()).unwrap_or(0.) + y - py;
                                    self.env.vars.insert(key, total.round().to_string());
                                }
                            }
                        }
                    }
                    (1, 8) => {
                        s.previous = None;
                        return Ok(true);
                    }
                    (5, 5) if s.previous.is_some() => return Ok(true),
                    (4..=6, 3..=5) => {}
                    _ => return Ok(true),
                }
                if code == 4 && matches!(kind, 5 | 6) {
                    s.pressed = false;
                }
                if code == 4 || kind == 1 && code == 9 && s.browser && touched(text) {
                    s.pointer = None;
                } else if text.contains(',') {
                    s.pointer = Some((x, y));
                }
            }
        }
        self.refresh_composed()?;
        Ok(true)
    }
}

#[cfg(test)]
mod inline_png_tests {
    fn base64(bytes: &[u8]) -> String {
        const TABLE: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut out = String::new();
        for chunk in bytes.chunks(3) {
            let n = (u32::from(chunk[0]) << 16)
                | (u32::from(*chunk.get(1).unwrap_or(&0)) << 8)
                | u32::from(*chunk.get(2).unwrap_or(&0));
            out.push(TABLE[((n >> 18) & 63) as usize] as char);
            out.push(TABLE[((n >> 12) & 63) as usize] as char);
            out.push(if chunk.len() > 1 { TABLE[((n >> 6) & 63) as usize] as char } else { '=' });
            out.push(if chunk.len() > 2 { TABLE[(n & 63) as usize] as char } else { '=' });
        }
        out
    }

    #[test]
    fn png_data_url_decodes_and_other_sources_stay_paths() {
        let mut png = Vec::new();
        {
            let mut encoder = png::Encoder::new(&mut png, 2, 1);
            encoder.set_color(png::ColorType::Grayscale);
            encoder.set_depth(png::BitDepth::Eight);
            let mut writer = encoder.write_header().unwrap();
            writer.write_image_data(&[0, 255]).unwrap();
        }
        let url = format!("data:image/png;base64,{}", base64(&png));
        let picture = super::paint::Picture::decode_inline(&url).unwrap().unwrap();
        assert_eq!(picture.size(), (2., 1.));
        assert_eq!(super::paint::Picture::measure_inline(&url), Some((2., 1.)));
        assert!(super::paint::Picture::decode_inline("brand/mark.png").is_none());
        assert!(super::paint::Picture::decode_inline("data:image/png;base64,!!!!").unwrap().is_err());
        assert!(super::paint::Picture::decode_inline("data:text/plain;base64,AAAA").is_none());
    }
}
