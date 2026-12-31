//! Backend-neutral MUI canvas registration and tab-strip decoration.
use super::*;
use std::{cell::RefCell, rc::Rc};

type Callback = Rc<RefCell<dyn FnMut(&mut CanvasPainter<'_>) -> bool>>;
thread_local! {
    static PAINTERS: RefCell<HashMap<String, Callback>> = RefCell::new(HashMap::new());
}

pub(super) fn run_composed(
    el: &Element,
    env: &Env,
    raw: &ffi::UICanvasPainter,
) -> Result<(), String> {
    let id = crate::id_name(el).ok_or("composed Canvas requires an id")?;
    let callback = PAINTERS
        .with(|map| map.borrow().get(&id).cloned())
        .ok_or("unregistered composed Canvas")?;
    let signals = env
        .vars
        .iter()
        .filter_map(|(key, v)| Some((key.clone(), v.parse::<i32>().ok()?)))
        .collect();
    let mut paint = callback
        .try_borrow_mut()
        .map_err(|_| "recursive Canvas painter")?;
    if !paint(&mut CanvasPainter(raw, Some(&signals))) {
        return Err("composed Canvas failed".into());
    }
    Ok(())
}

/// Register a painter for a native Canvas with this id. It runs on paint or
/// resize on the UI thread, not on a timer. Return false to stop the view.
pub fn set_canvas_painter(
    id: &str,
    painter: impl FnMut(&mut CanvasPainter<'_>) -> bool + 'static,
) -> bool {
    if id.is_empty() || id.len() > 256 {
        return false;
    }
    PAINTERS.with(|map| {
        let mut map = map.borrow_mut();
        if map.len() >= 32 && !map.contains_key(id) {
            return false;
        }
        map.insert(id.to_owned(), Rc::new(RefCell::new(painter)));
        true
    })
}

/// Remove a registration for future mounts; active views retain their painter.
pub fn remove_canvas_painter(id: &str) {
    PAINTERS.with(|map| {
        map.borrow_mut().remove(id);
    });
}

/// A borrowed frame using logical top-left coordinates and 0xRRGGBBAA colors.
pub struct CanvasPainter<'a>(&'a ffi::UICanvasPainter, Option<&'a HashMap<String, i32>>);

impl<'a> CanvasPainter<'a> {
    pub(super) fn borrowed(raw: &'a ffi::UICanvasPainter) -> Self {
        Self(raw, None)
    }
}

impl CanvasPainter<'_> {
    /// Opaque 0xFFRRGGBB pixels in top-left order.
    pub fn pixels(&mut self, pixels: &[u32], w: u32, h: u32) -> bool {
        if w == 0 || h == 0 || (w as usize).checked_mul(h as usize) != Some(pixels.len()) {
            return false;
        }
        unsafe {
            (*self.0.ops)
                .drawPixels
                .is_some_and(|draw| draw(self.0.context, pixels.as_ptr(), w, h) != 0)
        }
    }

    /// Like `pixels`, stretched to `dw` by `dh` logical pixels from the origin.
    /// Native desktop canvases only, where a device-resolution bitmap stays sharp.
    pub(super) fn pixels_into(&mut self, pixels: &[u32], w: u32, h: u32, dw: f32, dh: f32) -> bool {
        if w == 0 || h == 0 || (w as usize).checked_mul(h as usize) != Some(pixels.len()) {
            return false;
        }
        unsafe { ffi::UINativeCanvas_DrawPixelsRect(self.0, pixels.as_ptr(), w, h, 0., 0., dw, dh) != 0 }
    }

    /// Current numeric MUI signal. String fields stay private to the form.
    pub fn signal(&self, name: &str) -> Option<i32> {
        self.1?.get(name).copied()
    }
    pub fn line(&mut self, start: (f32, f32), end: (f32, f32), width: f32, color: u32) -> bool {
        let (x, y) = start;
        let (u, v) = end;
        let len = (u - x).hypot(v - y);
        if !len.is_finite() || !width.is_finite() || width <= 0. {
            return false;
        }
        if len == 0. {
            return self.fill_circle(x, y, width * 0.5, color);
        }
        let (a, b) = ((v - y) * width / (2. * len), (x - u) * width / (2. * len));
        self.fill_polygon(
            &[
                (x + a, y + b),
                (u + a, v + b),
                (u - a, v - b),
                (x - a, y - b),
            ],
            color,
        )
    }
    pub fn width(&self) -> f32 {
        self.0.width
    }
    pub fn height(&self) -> f32 {
        self.0.height
    }
    pub fn fill_rect(&mut self, x: f32, y: f32, w: f32, h: f32, color: u32) -> bool {
        unsafe {
            (*self.0.ops)
                .fillRect
                .is_some_and(|f| f(self.0.context, x, y, w, h, color) != 0)
        }
    }
    pub fn fill_circle(&mut self, x: f32, y: f32, r: f32, color: u32) -> bool {
        unsafe {
            (*self.0.ops)
                .fillCircle
                .is_some_and(|f| f(self.0.context, x, y, r, color) != 0)
        }
    }
    pub fn fill_polygon(&mut self, pts: &[(f32, f32)], color: u32) -> bool {
        if pts.len() < 3 || pts.len() > u16::MAX as usize {
            return false;
        }
        let points: Vec<_> = pts
            .iter()
            .map(|&(x, y)| ffi::UICanvasPoint { x, y })
            .collect();
        self.polygon(&points, color)
    }
    fn polygon(&mut self, points: &[ffi::UICanvasPoint], color: u32) -> bool {
        unsafe {
            (*self.0.ops)
                .fillPolygon
                .is_some_and(|f| f(self.0.context, points.as_ptr(), points.len(), color) != 0)
        }
    }
    #[cfg(test)]
    pub(super) fn over(p: &ffi::UICanvasPainter) -> CanvasPainter<'_> {
        CanvasPainter(p, None)
    }
    pub(super) fn raw(&self) -> *const ffi::UICanvasPainter {
        self.0
    }
    pub(super) fn draw_text_box(
        &mut self,
        line: &str,
        family: &str,
        size: f32,
        bounds: [f32; 8],
        align: i32,
        color: u32,
    ) -> Option<bool> {
        let draw = unsafe { (*self.0.ops).drawTextBox }?;
        let line = CString::new(line).ok()?;
        let family = CString::new(family).ok()?;
        let [x, y, w, h, cx, cy, cw, ch] = bounds;
        Some(unsafe {
            draw(self.0.context, line.as_ptr(), family.as_ptr(), size, x, y, w, h,
                 cx, cy, cw, ch, align, color) != 0
        })
    }
    pub fn draw_text(
        &mut self,
        line: &str,
        family: &str,
        size: f32,
        x: f32,
        y: f32,
        color: u32,
    ) -> bool {
        if line.len() > u16::MAX as usize || family.len() >= 128 {
            return false;
        }
        let (Ok(line), Ok(family)) = (CString::new(line), CString::new(family)) else {
            return false;
        };
        unsafe {
            (*self.0.ops).drawText.is_some_and(|f| {
                f(
                    self.0.context,
                    line.as_ptr(),
                    family.as_ptr(),
                    size,
                    x,
                    y,
                    color,
                ) != 0
            })
        }
    }
}

struct Tab {
    active: bool,
    mark: u8,
    chip: u32,
}
struct Tabs {
    rows: String,
    scroll_name: Option<String>,
    width_name: Option<String>,
    scroll: f32,
    width: f32,
    tab_height: f32,
    overlap: f32,
    radius: f32,
    leading: f32,
    active: u32,
    bar: u32,
    divider: u32,
    accent: u32,
    dot: u32,
    close: u32,
    tabs: Vec<Tab>,
}

enum Program {
    Composite(Rc<RefCell<composed::Frame>>),
    Custom(Callback, HashMap<String, i32>),
    #[cfg(feature = "webgpu")]
    Browser(String),
    Tabs(Tabs),
    #[cfg(feature = "native-scene3d")]
    Overlay(Box<scene::overlay::Overlay>),
}

pub(super) struct Entry {
    index: usize,
    program: Box<RefCell<Program>>,
}

fn rgba(c: crate::Rgba) -> u32 {
    u32::from_be_bytes([c.r, c.g, c.b, c.a])
}

fn rows(raw: &str, accent: u32) -> Result<Vec<Tab>, &'static str> {
    if raw.len() > 65_535 {
        return Err("native tab data exceeds 65 KiB");
    }
    let mut out = Vec::new();
    for line in raw.split('\n').filter(|line| !line.is_empty()) {
        if out.len() >= 256 {
            return Err("native tab strip supports at most 256 tabs");
        }
        let mut fields = line.split('\x1f');
        let active = match fields.next() {
            Some("a") => true,
            Some("i") => false,
            _ => return Err("tab rows must begin with a or i"),
        };
        let _ = fields.next(); // Real widgets may supply label and input overlays.
        let mark = fields
            .next()
            .and_then(|s| s.as_bytes().first().copied())
            .unwrap_or(0);
        let chip = fields
            .next()
            .and_then(crate::parse_hex_color)
            .map(rgba)
            .unwrap_or(accent);
        out.push(Tab { active, mark, chip });
    }
    Ok(out)
}

fn number(env: &Env, name: &str) -> Result<f32, &'static str> {
    env.get(name)
        .and_then(|s| s.parse::<i32>().ok())
        .map(|n| n as f32)
        .ok_or("tab value is not numeric")
}

type Point = ffi::UICanvasPoint;
fn point(x: f32, y: f32) -> Point {
    Point { x, y }
}

fn bezier(points: &mut [Point; 36], count: &mut usize, p1: Point, p2: Point, p3: Point) {
    let p0 = points[*count - 1];
    for i in 1..=8 {
        let t = i as f32 / 8.0;
        let u = 1.0 - t;
        let (a, b, c, d) = (u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t);
        points[*count] = point(
            a * p0.x + b * p1.x + c * p2.x + d * p3.x,
            a * p0.y + b * p1.y + c * p2.y + d * p3.y,
        );
        *count += 1;
    }
}

fn stroke(p: &mut CanvasPainter<'_>, x: f32, y: f32, rise: f32, color: u32) -> bool {
    let (n, s) = (0.495, 3.5);
    p.polygon(
        &[
            point(x - s - rise * n, y - rise * s + n),
            point(x + s - rise * n, y + rise * s + n),
            point(x + s + rise * n, y + rise * s - n),
            point(x - s + rise * n, y - rise * s - n),
        ],
        color,
    )
}

impl Tabs {
    fn paint(&self, p: &mut CanvasPainter<'_>) -> bool {
        let (w, h) = (p.width(), p.height());
        let size = self.tab_height.min(h);
        let y = h - size;
        let x_at =
            |i: usize| self.leading + self.overlap + 4.0 + i as f32 * self.width - self.scroll;
        let active = self.tabs.iter().position(|t| t.active);
        let visible = |x| x + self.width + self.overlap > 0.0 && x < w + self.overlap;
        if !p.fill_rect(0.0, 0.0, w, h, self.bar) {
            return false;
        }
        for i in 1..self.tabs.len() {
            let x = x_at(i);
            if active != Some(i)
                && active != Some(i - 1)
                && visible(x)
                && !p.fill_rect(x - 0.5, y + size * 0.25, 1.0, size * 0.5, self.divider)
            {
                return false;
            }
        }
        if let Some(i) = active {
            let x = x_at(i);
            if visible(x) {
                let (r, f) = (self.radius.min(size / 2.0), self.overlap.min(size / 2.0));
                let e = x + self.width;
                let k = 0.5523;
                let mut path = [point(0.0, 0.0); 36];
                path[0] = point(x - f, h);
                let mut n = 1;
                bezier(
                    &mut path,
                    &mut n,
                    point(x - f + f * k, h),
                    point(x, h - f + f * k),
                    point(x, h - f),
                );
                path[n] = point(x, y + r);
                n += 1;
                bezier(
                    &mut path,
                    &mut n,
                    point(x, y + r - r * k),
                    point(x + r - r * k, y),
                    point(x + r, y),
                );
                path[n] = point(e - r, y);
                n += 1;
                bezier(
                    &mut path,
                    &mut n,
                    point(e - r + r * k, y),
                    point(e, y + r - r * k),
                    point(e, y + r),
                );
                path[n] = point(e, h - f);
                n += 1;
                bezier(
                    &mut path,
                    &mut n,
                    point(e, h - f + f * k),
                    point(e + f - f * k, h),
                    point(e + f, h),
                );
                if !p.polygon(&path[..n], self.active)
                    || !p.fill_rect(
                        x + 10.0,
                        (h - 2.0).max(0.0),
                        self.width - 20.0,
                        h.min(2.0),
                        self.tabs[i].chip,
                    )
                {
                    return false;
                }
            }
        }
        for (i, tab) in self.tabs.iter().enumerate() {
            let x = x_at(i);
            if tab.mark == b'p' || !visible(x) {
                continue;
            }
            let (cx, cy) = (x + self.width - 16.0, y + size / 2.0);
            if tab.mark == b'd' {
                if !p.fill_circle(cx, cy, 3.5, self.dot) {
                    return false;
                }
            } else if !stroke(p, cx, cy, 1.0, self.close) || !stroke(p, cx, cy, -1.0, self.close) {
                return false;
            }
        }
        true
    }
}

unsafe extern "C" fn paint(p: *const ffi::UICanvasPainter, data: *mut c_void) -> i32 {
    if p.is_null() || data.is_null() {
        return 0;
    }
    i32::from(
        catch_unwind(AssertUnwindSafe(|| {
            // Both pointers are borrowed for the synchronous paint; stable boxes
            // keep ownership in Rust. The painter type never exposes raw handles.
            let p = unsafe { &*p };
            if p.ops.is_null() {
                return false;
            }
            let state = unsafe { &*data.cast::<RefCell<Program>>() };
            let Ok(mut program) = state.try_borrow_mut() else {
                return false;
            };
            let mut p = CanvasPainter(p, None);
            match &mut *program {
                #[cfg(feature = "webgpu")]
                Program::Browser(_) => false,
                Program::Custom(cb, signals) => cb
                    .try_borrow_mut()
                    .is_ok_and(|mut cb| cb(&mut CanvasPainter(p.0, Some(signals)))),
                Program::Composite(frame) => {
                    let start = std::time::Instant::now();
                    let ok = frame.borrow().paint(&mut p);
                    composed::profile("paint", start);
                    ok
                }
                Program::Tabs(tabs) => tabs.paint(&mut p),
                #[cfg(feature = "native-scene3d")]
                Program::Overlay(overlay) => overlay.paint(&mut p),
            }
        }))
        .unwrap_or(false),
    )
}

impl Entry {
    pub(super) fn composite(index: usize, frame: Rc<RefCell<composed::Frame>>) -> Self {
        Self {
            index,
            program: Box::new(RefCell::new(Program::Composite(frame))),
        }
    }
    #[cfg(feature = "native-scene3d")]
    pub(super) fn overlay(index: usize, overlay: scene::overlay::Overlay) -> Self {
        Self {
            index,
            program: Box::new(RefCell::new(Program::Overlay(Box::new(overlay)))),
        }
    }

    #[cfg(feature = "native-scene3d")]
    pub(super) fn prepare_overlay(
        &self,
        controls: &[ffi::UINativeControl],
        probe: bool,
    ) -> Result<(), String> {
        if let Program::Overlay(overlay) = &mut *self.program.borrow_mut() {
            let c = &controls[self.index];
            overlay.prepare(c.width as u32, c.height as u32, probe)?;
        }
        Ok(())
    }

    pub(super) fn reads_rows(&self, name: &str) -> bool {
        matches!(&*self.program.borrow(), Program::Tabs(tabs) if tabs.rows == name)
    }

    pub(super) fn update(&self, name: &str, env: &Env) -> Result<(), &'static str> {
        let mut program = self.program.borrow_mut();
        #[cfg(feature = "native-scene3d")]
        if let Program::Overlay(overlay) = &mut *program {
            overlay.update(env)?;
        }
        if let Program::Custom(_, signals) = &mut *program {
            if let Some(v) = signals.get_mut(name) {
                *v = env
                    .get(name)
                    .and_then(|s| s.parse().ok())
                    .ok_or("invalid numeric signal")?;
            }
        }
        if let Program::Tabs(tabs) = &mut *program {
            if tabs.rows == name {
                tabs.tabs = rows(env.get(name).unwrap_or_default(), tabs.accent)?;
            }
            if tabs.scroll_name.as_deref() == Some(name) {
                tabs.scroll = number(env, name)?.max(0.0);
            }
            if tabs.width_name.as_deref() == Some(name) {
                let n = number(env, name)?;
                tabs.width = if n < 48.0 { 150.0 } else { n.min(32767.0) };
            }
        }
        Ok(())
    }
}

impl Form<'_> {
    pub(super) fn push_canvas(&mut self, el: &Element) -> Result<(), String> {
        let program = if el.name == "Canvas" && find_prop(el, "id").is_some() {
            only(el, &["x", "y", "id", "width", "height"])?;
            let id_prop = find_prop(el, "id").ok_or("native Canvas needs a static id")?;
            if !matches!(&id_prop.value, PropValue::Expr(e)
                if matches!(&e.kind, ExprKind::Ident(_)) ||
                matches!(&e.kind, ExprKind::Literal(Literal::Str(t))
                    if t.parts.iter().all(|p| matches!(p, StrPart::Lit(_)))))
            {
                return Err("native Canvas needs a static id".into());
            }
            let id = crate::id_name(el).ok_or("native Canvas needs a static id")?;
            if self.assets.browser {
                #[cfg(feature = "webgpu")]
                {
                    Program::Browser(id)
                }
                #[cfg(not(feature = "webgpu"))]
                {
                    unreachable!()
                }
            } else {
                let callback = PAINTERS
                    .with(|map| map.borrow().get(&id).cloned())
                    .ok_or("native Canvas id has no backend-neutral painter")?;
                let signals = self
                    .integers
                    .iter()
                    .filter_map(|name| {
                        Some((name.clone(), self.env.get(name)?.parse::<i32>().ok()?))
                    })
                    .collect();
                Program::Custom(callback, signals)
            }
        } else {
            only(
                el,
                &[
                    "width",
                    "height",
                    "tabs",
                    "scrollX",
                    "tabWidth",
                    "tabHeight",
                    "overlap",
                    "radius",
                    "leadingPad",
                    "activeColor",
                    "barColor",
                    "dividerColor",
                    "accentColor",
                    "labelActiveColor",
                    "closeColor",
                ],
            )?;
            let name = ident(el, "tabs")?;
            if self.integers.contains(name) {
                return Err("tabs must be a string signal".into());
            }
            let opts = |key| -> Result<Option<String>, String> {
                if find_prop(el, key).is_none() {
                    return Ok(None);
                }
                let n = ident(el, key)?;
                if self.integers.contains(n) {
                    Ok(Some(n.to_owned()))
                } else {
                    Err(format!("{key} needs an integer signal"))
                }
            };
            let initial_rows = self.env.get(name).ok_or("tabs signal missing")?;
            let width_src = if metric(el, "tabWidth", 150, 48, 32767).is_err() {
                opts("tabWidth")?
            } else {
                None
            };
            let scroll = opts("scrollX")?;
            let color = |key, default| {
                if find_prop(el, key).is_none() {
                    Ok(default)
                } else {
                    style::color_prop(el, key)
                        .map(rgba)
                        .ok_or("tab colors require static hex")
                }
            };
            let accent = color("accentColor", 0x3574f0ff)?;
            Program::Tabs(Tabs {
                rows: name.into(),
                scroll_name: scroll.clone(),
                width_name: width_src.clone(),
                tabs: rows(initial_rows, accent)?,
                accent,
                width: if let Some(s) = width_src {
                    let n = number(&self.env, &s)?;
                    if n < 48.0 {
                        150.0
                    } else {
                        n.min(32767.0)
                    }
                } else {
                    metric(el, "tabWidth", 150, 48, 32767)? as f32
                },
                scroll: if let Some(s) = scroll {
                    number(&self.env, &s)?.max(0.0)
                } else {
                    0.0
                },
                tab_height: metric(el, "tabHeight", 33, 8, 512)? as f32,
                overlap: metric(el, "overlap", 11, 0, 32)? as f32,
                radius: metric(el, "radius", 9, 0, 24)? as f32,
                leading: metric(el, "leadingPad", 0, 0, 32767)? as f32,
                active: color("activeColor", 0x1e1f22ff)?,
                bar: color("barColor", 0x2b2d30ff)?,
                divider: color("dividerColor", 0x3a3c41ff)?,
                dot: color("labelActiveColor", 0xffffffff)?,
                close: color("closeColor", 0x6f737aff)?,
            })
        };
        if el.positional.is_some() {
            return Err("native Canvas uses named properties".into());
        }
        self.canvases.push(Entry {
            index: self.controls.len(),
            program: Box::new(RefCell::new(program)),
        });
        Ok(())
    }

    pub(super) fn canvas_bindings(&self) -> Option<Vec<ffi::UINativeCanvasBinding>> {
        if self.canvases.is_empty() {
            return None;
        }
        let mut bindings = vec![ffi::UINativeCanvasBinding::default(); self.controls.len()];
        for entry in &self.canvases {
            bindings[entry.index] = ffi::UINativeCanvasBinding {
                paint: Some(paint),
                userData: (entry.program.as_ref() as *const RefCell<Program>)
                    .cast_mut()
                    .cast(),
            };
        }
        Some(bindings)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ARTWORK: &str = include_str!("../../../../mui/examples/native_artwork.mui");

    #[test]
    fn native_artwork_uses_stable_icons_and_repaints_both_axes() {
        let doc = mui_syntax::parse(ARTWORK);
        let cfg = crate::window_config(&doc, "Artwork");
        let mut form = Form::structure(&doc, &cfg, None).unwrap();
        let icon = &form.controls[0];
        assert_eq!(icon.kind, ffi::UI_NATIVE_IMAGE.0 as i32);
        assert_eq!(icon.imageFit, ffi::UI_NATIVE_FIT_CONTAIN.0 as i32);
        assert_eq!((icon.width, icon.height), (60, 60));
        assert_eq!(form.slots[2].text.to_str().unwrap(), "★");
        assert_eq!(form.controls[2].textColor, 0xffffc05b);
        form.layout(600, 320);
        assert_eq!(form.controls[0].width, 60);
        assert_eq!(form.controls[3].width, 552);
        assert!(form.canvases.is_empty());
        assert_eq!(form.controls[3].kind, ffi::UI_NATIVE_RECTANGLE.0 as i32);
        assert_eq!(
            form.controls[3].imageFit,
            ffi::UI_NATIVE_FILL_HORIZONTAL.0 as i32
        );
        assert_eq!(form.controls[3].textColor, 0xff194d7e);
        assert_eq!(form.controls[3].value as u32, 0xff6dd6cf);
        assert_eq!(
            form.controls[4].imageFit,
            ffi::UI_NATIVE_FILL_VERTICAL.0 as i32
        );
    }

    #[test]
    fn unsupported_artwork_is_rejected_before_asset_loading() {
        for (original, replacement) in [
            ("horizontal", "other"),
            ("#194d7e", "proofs"),
            ("gradientTo: #6dd6cf", "radius: 5"),
            ("#ffca75", "proofs"),
            ("assets/native-studio/orbit.png", "../orbit.png"),
            ("assets/native-studio/orbit.png", "play.fill"),
            ("size: 60", "size: 60, tint: #b0c0d0"),
            ("★", "abc"),
            ("#ffc05b", "#ffc05b40"),
        ] {
            let source = ARTWORK.replace(original, replacement);
            let doc = mui_syntax::parse(&source);
            let cfg = crate::window_config(&doc, "Artwork");
            assert!(Form::structure(&doc, &cfg, None).is_err(), "{replacement}");
        }
    }
}

// Record the same tab geometry as the desktop painter. The callbacks borrow
// the local command list only for the duration of Tabs::paint.
#[cfg(feature = "webgpu")]
impl Entry {
    pub(super) fn web_index(&self) -> usize {
        self.index
    }
    /// Writes a composed frame as JSON. `held` is the tick of the labels the browser has.
    pub(super) fn write_web(&self, out: &mut Vec<u8>, held: &mut Option<u64>) -> bool {
        let program = self.program.borrow();
        let Program::Composite(frame) = &*program else { return false };
        let mut frame = frame.borrow_mut();
        let tick = Some(frame.frame_tick());
        frame.write_packet(out, std::mem::replace(held, tick) != tick);
        true
    }
    /// Notes that the browser received the labels of the whole frame.
    pub(super) fn hold_web(&self) {
        if let Program::Composite(frame) = &*self.program.borrow() {
            frame.borrow_mut().hold_labels();
        }
    }
    /// Sends later labels as runs of the ones the browser holds.
    pub(super) fn send_runs(&self, held: Option<u64>) {
        if let Program::Composite(frame) = &*self.program.borrow() {
            let mut frame = frame.borrow_mut();
            if held == Some(frame.frame_tick()) {
                frame.send_runs();
            }
        }
    }
    pub(super) fn web(&self, controls: &[ffi::UINativeControl]) -> (usize, serde_json::Value) {
        use serde_json::{json, Value};
        type List = Vec<Value>;
        unsafe extern "C" fn rect(ctx: *mut c_void, x: f32, y: f32, w: f32, h: f32, c: u32) -> i32 {
            unsafe { &mut *ctx.cast::<List>() }.push(json!(["fillRect", x, y, w, h, c]));
            1
        }
        unsafe extern "C" fn circle(ctx: *mut c_void, x: f32, y: f32, r: f32, c: u32) -> i32 {
            unsafe { &mut *ctx.cast::<List>() }.push(json!(["fillCircle", x, y, r, c]));
            1
        }
        unsafe extern "C" fn polygon(ctx: *mut c_void, p: *const Point, n: usize, c: u32) -> i32 {
            let pts: Vec<_> = unsafe { std::slice::from_raw_parts(p, n) }
                .iter()
                .map(|v| [v.x, v.y])
                .collect();
            unsafe { &mut *ctx.cast::<List>() }.push(json!(["fillPolygon", pts, c]));
            1
        }
        let program = self.program.borrow();
        let packet = match &*program {
            Program::Composite(frame) => frame.borrow().packet(),
            Program::Browser(id) => json!({"id":id}),
            Program::Tabs(tabs) => {
                let mut list = List::new();
                let ops = ffi::UICanvasPainterOps {
                    fillRect: Some(rect),
                    fillCircle: Some(circle),
                    fillPolygon: Some(polygon),
                    ..Default::default()
                };
                let c = &controls[self.index];
                let frame = ffi::UICanvasPainter {
                    width: c.width as f32,
                    height: c.height as f32,
                    context: (&mut list as *mut List).cast(),
                    ops: &ops,
                };
                tabs.paint(&mut CanvasPainter(&frame, None));
                json!({"commands":list})
            }
            _ => unreachable!(),
        };
        (self.index, packet)
    }
}
