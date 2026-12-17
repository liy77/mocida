//! Backend-neutral MUI canvas registration, gradients and tab-strip decoration.
use super::*;
use std::{cell::RefCell, rc::Rc};

type Callback = Rc<RefCell<dyn FnMut(&mut CanvasPainter<'_>) -> bool>>;
thread_local! {
    static PAINTERS: RefCell<HashMap<String, Callback>> = RefCell::new(HashMap::new());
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
pub struct CanvasPainter<'a>(&'a ffi::UICanvasPainter);

impl CanvasPainter<'_> {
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
    Custom(Callback),
    Gradient(Gradient),
    Tabs(Tabs),
}

struct Gradient {
    from: [u8; 4],
    to: [u8; 4],
    horizontal: bool,
}

impl Gradient {
    fn parse(el: &Element) -> Result<Self, String> {
        only(el, &["width", "height", "gradientFrom", "gradientTo", "gradientDir"])?;
        let stop = |key| {
            style::color_prop(el, key)
                .filter(|c| c.a == 255)
                .map(|c| rgba(c).to_be_bytes())
                .ok_or_else(|| format!("native Gradient requires an opaque literal {key}"))
        };
        let horizontal = match style::enum_member(el, "gradientDir").as_deref() {
            None if find_prop(el, "gradientDir").is_none() => false,
            Some("vertical") => false,
            Some("horizontal") => true,
            _ => return Err("native Gradient expects vertical or horizontal".into()),
        };
        Ok(Self { from: stop("gradientFrom")?, to: stop("gradientTo")?, horizontal })
    }

    fn paint(&self, width: f32, height: f32, mut fill: impl FnMut(f32, f32, f32, f32, u32) -> bool) -> bool {
        // Opaque, 8-bit channels. Bound work independently of the viewport and
        // overlap adjacent bands by one point to prevent seams at fractional DPI.
        let extent = if self.horizontal { width } else { height };
        let count = extent.ceil().clamp(1.0, 256.0) as u32;
        let last = (count - 1).max(1);
        (0..count).all(|i| {
            let color = u32::from_be_bytes(std::array::from_fn(|k| {
                let sum = self.from[k] as u32 * (last - i) + self.to[k] as u32 * i;
                ((sum + last / 2) / last) as u8
            }));
            let start = extent * i as f32 / count as f32;
            let end = (extent * (i + 1) as f32 / count as f32 + 1.0).min(extent);
            if self.horizontal {
                fill(start, 0.0, end - start, height, color)
            } else {
                fill(0.0, start, width, end - start, color)
            }
        })
    }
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
            let mut p = CanvasPainter(p);
            match &mut *program {
                Program::Custom(cb) => cb.try_borrow_mut().is_ok_and(|mut cb| cb(&mut p)),
                Program::Gradient(g) => g.paint(p.width(), p.height(), |x, y, w, h, color| {
                    p.fill_rect(x, y, w, h, color)
                }),
                Program::Tabs(tabs) => tabs.paint(&mut p),
            }
        }))
        .unwrap_or(false),
    )
}

impl Entry {
    pub(super) fn reads_rows(&self, name: &str) -> bool {
        matches!(&*self.program.borrow(), Program::Tabs(tabs) if tabs.rows == name)
    }

    pub(super) fn update(&self, name: &str, env: &Env) -> Result<(), &'static str> {
        let mut program = self.program.borrow_mut();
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
        let program = if el.name == "Gradient" {
            Program::Gradient(Gradient::parse(el)?)
        } else if el.name == "Canvas" && find_prop(el, "id").is_some() {
            only(el, &["id", "width", "height"])?;
            let id_prop = find_prop(el, "id").ok_or("native Canvas needs a static id")?;
            if !matches!(&id_prop.value, PropValue::Expr(e)
                if matches!(&e.kind, ExprKind::Ident(_)) ||
                matches!(&e.kind, ExprKind::Literal(Literal::Str(t))
                    if t.parts.iter().all(|p| matches!(p, StrPart::Lit(_)))))
            {
                return Err("native Canvas needs a static id".into());
            }
            let id = crate::id_name(el).ok_or("native Canvas needs a static id")?;
            let callback = PAINTERS
                .with(|map| map.borrow().get(&id).cloned())
                .ok_or("native Canvas id has no backend-neutral painter")?;
            Program::Custom(callback)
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
        assert_eq!(form.canvases.len(), 2);
        for (index, from, to) in [(0, 0x194d7eff, 0x6dd6cfff), (1, 0xffca75ff, 0xdf6946ff)] {
            let program = form.canvases[index].program.borrow();
            let Program::Gradient(g) = &*program else { panic!("expected gradient") };
            let mut bands = Vec::new();
            assert!(g.paint(552.0, 28.0, |x, y, w, h, c| {
                bands.push((x, y, w, h, c));
                true
            }));
            assert_eq!(bands.len(), if index == 0 { 256 } else { 28 });
            assert_eq!(bands[0].4, from);
            let &(x, y, w, h, last) = bands.last().unwrap();
            assert_eq!((x + w, y + h, last), (552.0, 28.0, to));
            assert!(!g.paint(1.0, 1.0, |_, _, _, _, _| false));
        }
    }

    #[test]
    fn unsupported_artwork_is_rejected_before_asset_loading() {
        for (original, replacement) in [
            ("horizontal", "radial"),
            ("#194d7e", "#194d7e80"),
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
