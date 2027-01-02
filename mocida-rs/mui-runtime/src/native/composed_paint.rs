//! Raster backing for authored decorations. The public drawing calls take
//! logical pixels; the backing holds `scale` device pixels per logical pixel.
//! Text uses the platform shaper and lives above the bitmap, in logical pixels.
use super::*;
#[path = "composed_glass.rs"]
mod liquid;
#[path = "composed_crew.rs"]
mod crew;
#[path = "composed_loading.rs"]
pub(super) mod loading;
pub(super) use liquid::Contour;
#[path = "composed_damage.rs"]
mod damage;
use damage::{Act, Record};
#[cfg(feature = "webgpu")]
#[path = "composed_paper.rs"]
mod paper;
#[derive(Default)]
pub(in crate::native) struct Frame {
    pub(super) width: usize,
    pub(super) height: usize,
    /// Backing pixels per logical pixel, 1 or more.
    pub(super) scale: f32,
    pub(super) pixels: Vec<u32>,
    pub(super) scrolling: Vec<Rect>,
    pub(super) labels: Vec<Label>,
    /// Moving pictures, drawn over the pixels each time the frame is painted.
    sprites: Vec<Sprite>,
    pub(super) gazers: Vec<super::gaze::Gazer>,
    /// Where the window's acrylic shows through, and how much of the paint stays over it.
    pub(super) veils: Vec<(Rect, u8)>,
    /// Moving pictures that this frame holds in its pixels, below other things.
    sunk: Vec<Rc<Picture>>,
    /// Clickable text and where it leads.
    pub(super) links: Vec<(Rect, String)>,
    pub(super) masks: Vec<(Rect, f32)>,
    /// Liquid-glass contours drawn this frame, for glass over the desktop.
    pub(super) glass: Vec<Contour>,
    // Unchanged metal poses reuse their resolved pixels.
    // Keep their tiles across frames, with the C cache validating all optics.
    metals: Vec<Cache>,
    metal_index: usize,
    /// Counts frames, to tell which retained surfaces are still shown.
    tick: u64,
    resolves: HashMap<usize, liquid::Resolved>,
    gradients: Vec<Gradient>,
    gradient_index: usize,
    /// The retained tiles of the other backing scale, so alternating scales reuse both.
    other: Option<Box<Retained>>,
    /// The drawing calls of this frame and of the one before.
    record: Record,
    /// The backing does not hold a finished frame, so the next one draws all of it.
    pub(super) spoiled: bool,
    /// The browser host can show scenes above the backing.
    #[cfg(feature = "webgpu")]
    pub(super) lifts: bool,
    /// Milliseconds until a scrolled page at rest needs its last frame; 0 when frames are due now.
    #[cfg(feature = "webgpu")]
    pub(super) settle_in: u32,
    /// The labels the browser holds, when its host reads runs of them.
    #[cfg(feature = "webgpu")]
    held: Option<Vec<Label>>,
    /// The content of a Scroll that the browser scrolls by itself.
    #[cfg(feature = "webgpu")]
    paper: paper::Paper,
    lenses: HashMap<usize, liquid::Lens>,
    // Scratch for the next glass capture. No previous pixels are sampled.
    glass_pixels: Vec<u32>,
}
/// Large gradients kept across frames.
const GRADIENTS: usize = 8;
#[derive(Default)]
struct Retained {
    scale: f32,
    metals: Vec<Cache>,
    resolves: HashMap<usize, liquid::Resolved>,
    gradients: Vec<Gradient>,
}
#[cfg(windows)]
extern "C" {
    fn UINative_Win32Maximized() -> i32;
}
#[derive(Clone)]
pub(super) struct Label {
    pub text: String,
    pub x: f32,
    pub y: f32,
    pub size: f32,
    pub color: u32,
    pub bold: bool,
    /// Family declared on the control. Empty uses the host default.
    pub font: String,
    pub layout: Option<(Rect, Rect, i32)>,
    /// A styled paragraph with its link color; replaces `text`.
    pub rich: Option<(Rc<rich::Rich>, u32)>,
}
/// A label as the browser receives it.
#[cfg(feature = "webgpu")]
fn write_row(out: &mut Vec<u8>, l: &Label) {
    use std::io::Write;
    out.push(b'[');
    let _ = serde_json::to_writer(&mut *out, &l.text);
    let n = |out: &mut Vec<u8>, v: f32| {
        out.push(b',');
        let _ = serde_json::to_writer(out, &v);
    };
    let (x, y) = l.place();
    n(out, x);
    n(out, y);
    n(out, l.size);
    let _ = write!(out, ",{},{}", l.color, l.bold);
    if let Some((r, c, a)) = l.layout {
        n(out, r.w);
        n(out, r.h);
        let _ = write!(out, ",{a}");
        for v in [c.x, c.y, c.w, c.h] {
            n(out, v);
        }
    }
    out.push(b',');
    let _ = serde_json::to_writer(&mut *out, &l.font);
    out.push(b']');
}

#[cfg(feature = "webgpu")]
fn alike_rows(a: &[Label], b: &[Label]) -> bool {
    a.len() == b.len() && a.iter().zip(b).all(|(a, b)| a.moved(b, 0.).is_some())
}

/// Writes `now` as runs of the labels in `held` and whole rows for the rest.
#[cfg(feature = "webgpu")]
fn write_rows(out: &mut Vec<u8>, held: &[Label], now: &[Label]) {
    use std::io::Write;
    // Sums of these stay exact on both sides.
    let exact = |v: f32| v.abs() < 16384. && (v * 64.).fract() == 0.;
    let find = |l: &Label, from: usize, hint: f32| -> Option<(usize, f32, bool)> {
        let near = (from..held.len().min(from + 12)).chain(from.saturating_sub(12)..from.min(held.len()));
        for k in near {
            let old = &held[k];
            if old.text != l.text {
                continue;
            }
            let (a, b) = (old.place().1, l.place().1);
            if !exact(a) || !exact(b) {
                if a == b && old.moved(l, 0.).is_some() {
                    return Some((k, 0., false));
                }
                continue;
            }
            let dy = if hint != 0. && b == a + hint { hint } else { b - a };
            if let Some(clipped) = old.moved(l, dy) {
                return Some((k, dy, clipped));
            }
        }
        None
    };
    out.push(b'[');
    let (mut i, mut from, mut hint) = (0, 0, 0.);
    while i < now.len() {
        if i > 0 {
            out.push(b',');
        }
        let Some((k, dy, clipped)) = find(&now[i], from, hint) else {
            write_row(out, &now[i]);
            i += 1;
            continue;
        };
        let mut count = 1;
        while k + count < held.len() && i + count < now.len() {
            let (old, l) = (&held[k + count], &now[i + count]);
            let fits = (dy == 0. || exact(old.place().1)) && old.carried(l, dy, clipped);
            if !fits {
                break;
            }
            count += 1;
        }
        let _ = write!(out, "[{k},{count},");
        let _ = serde_json::to_writer(&mut *out, &dy);
        let _ = write!(out, ",{}]", u8::from(clipped));
        if dy != 0. {
            hint = dy;
        }
        i += count;
        from = k + count;
    }
    out.push(b']');
}

#[cfg(feature = "webgpu")]
impl Label {
    fn place(&self) -> (f32, f32) {
        self.layout.map_or((self.x, self.y), |(r, ..)| (r.x, r.y))
    }
    /// Whether `b` shows this label `dy` lower, its clip moving along when `clipped`.
    fn carried(&self, b: &Label, dy: f32, clipped: bool) -> bool {
        let (p, q) = (self.place(), b.place());
        let down = |a: Rect, b: Rect, dy: f32| a.x == b.x && a.w == b.w && a.h == b.h && a.y + dy == b.y;
        p.0 == q.0
            && p.1 + dy == q.1
            && (self.size, self.color, self.bold) == (b.size, b.color, b.bold)
            && self.text == b.text
            && self.font == b.font
            && match (self.layout, b.layout) {
                (None, None) => true,
                (Some((r, c, a)), Some((s, e, z))) => {
                    a == z && down(r, s, dy) && down(c, e, if clipped { dy } else { 0. })
                }
                _ => false,
            }
    }
    /// Whether the clip moves along when `b` shows this label `dy` lower.
    fn moved(&self, b: &Label, dy: f32) -> Option<bool> {
        if self.carried(b, dy, false) {
            Some(false)
        } else if dy != 0. && self.carried(b, dy, true) {
            Some(true)
        } else {
            None
        }
    }
}

impl Label {
    /// Whether both draw the same.
    fn alike(&self, b: &Label) -> bool {
        let rich = match (&self.rich, &b.rich) {
            (Some((a, x)), Some((b, y))) => Rc::ptr_eq(a, b) && x == y,
            (None, None) => true,
            _ => false,
        };
        rich && self.text == b.text
            && (self.x, self.y, self.size, self.color, self.bold) == (b.x, b.y, b.size, b.color, b.bold)
            && self.font == b.font
            && self.layout == b.layout
    }
    /// Draws at `s` painter pixels per logical pixel, offset by (-dx, -dy) painter pixels.
    fn draw(&self, p: &mut CanvasPainter<'_>, dx: f32, dy: f32, s: f32) -> bool {
        if let (Some((rich, link)), Some((r, clip, _))) = (&self.rich, self.layout) {
            let clip = [clip.x * s - dx, clip.y * s - dy, clip.w * s, clip.h * s];
            let link = alpha(*link, (self.color >> 24) as f32 / 255.);
            return rich.draw(p, r.x * s - dx, r.y * s - dy, s, clip, self.color.rotate_left(8), link.rotate_left(8));
        }
        // Private-use code points are icon font glyphs, as Windows apps use them.
        let icon = !self.text.is_empty()
            && self.text.chars().all(|c| ('\u{E000}'..='\u{F8FF}').contains(&c));
        let font = if icon {
            "Segoe Fluent Icons"
        } else if self.bold {
            "Segoe UI Semibold"
        } else {
            "Segoe UI Variable Text"
        };
        // A platform painter may refuse an empty string, which would fail the whole frame.
        if self.text.is_empty() {
            return true;
        }
        // The maximize caption glyph turns into "restore" on a maximized window.
        #[cfg(windows)]
        let text = if self.text == "\u{E922}" && unsafe { UINative_Win32Maximized() } != 0 {
            "\u{E923}"
        } else {
            self.text.as_str()
        };
        #[cfg(not(windows))]
        let text = self.text.as_str();
        let color = self.color.rotate_left(8);
        if let Some((r, clip, align)) = self.layout {
            let bounds = [
                r.x * s - dx,
                r.y * s - dy,
                r.w * s,
                r.h * s,
                clip.x * s - dx,
                clip.y * s - dy,
                clip.w * s,
                clip.h * s,
            ];
            if let Some(ok) = p.draw_text_box(text, font, self.size * s, bounds, align, color) {
                return ok;
            }
        }
        p.draw_text(text, font, self.size * s, self.x * s - dx, self.y * s - dy, color)
    }
    /// Whether `cover` lies over some of its words.
    pub(super) fn under(&self, cover: Rect) -> bool {
        // Buttons that only show an icon are named " ".
        if self.rich.is_none() && self.text.trim().is_empty() {
            return false;
        }
        let over = |r: Rect| {
            let hit = r.intersection(cover);
            hit.w > 1. && hit.h > 1.
        };
        // Its box answers for most of them; only then are the words measured.
        self.layout.is_none_or(|(frame, clip, _)| over(clip.intersection(frame))) && over(self.bounds())
    }
    /// Where its words are: a text's box can go on far beyond them.
    fn bounds(&self) -> Rect {
        match self.layout {
            Some((frame, clip, align)) => {
                let words = match &self.rich {
                    Some((rich, _)) => rich.width,
                    None => super::line_width(&self.text, self.size, self.bold),
                }
                .min(frame.w);
                let x = if align == 2 { frame.x + (frame.w - words) * 0.5 } else { frame.x };
                clip.intersection(Rect::new(x, frame.y, words, frame.h))
            }
            None => {
                let w = self.text.chars().count() as f32 * self.size * 0.62;
                Rect::new(self.x, self.y, w, (self.size * 1.3).ceil()).inset(-2.)
            }
        }
    }
}
/// A decoded PNG in premultiplied ARGB, with its box-filtered sizes kept per target.
pub(super) struct Picture {
    pixels: Vec<u32>,
    width: usize,
    height: usize,
    scaled: RefCell<HashMap<(usize, usize), Rc<Vec<u32>>>>,
    blurred: RefCell<Vec<(usize, Rc<Picture>)>>,
    tints: RefCell<Vec<(u32, Rc<Picture>)>>,
    solid: std::cell::OnceCell<bool>,
    /// The file holds more pixels than were kept: about twice the size it was first shown at.
    reduced: bool,
    /// The frame that last drew it.
    pub(super) drawn: std::cell::Cell<u64>,
    /// The step of an animated picture that was last painted.
    step: std::cell::Cell<usize>,
    /// Modified time and length of the decoded file, so a rewritten file is decoded again.
    pub(super) stamp: Option<(std::time::SystemTime, u64)>,
    pub(super) source_path: Option<std::path::PathBuf>,
    reel: Option<std::sync::Arc<std::sync::Mutex<Reel>>>,
}
/// Pixels of a PNG, expanded to 8-bit samples.
fn png_pixels(input: impl std::io::BufRead, name: &str) -> Result<(Vec<u32>, usize, usize), String> {
    let mut decoder = png::Decoder::new(input);
    decoder.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut reader = decoder.read_info().map_err(|_| format!("unsupported PNG: {name}"))?;
    let (w, h) = (reader.info().width as usize, reader.info().height as usize);
    if w == 0 || h == 0 || w.saturating_mul(h) > 16_777_216 {
        return Err(format!("empty or oversized PNG: {name}"));
    }
    let mut data = vec![0; reader.output_buffer_size()];
    let out = reader.next_frame(&mut data).map_err(|_| format!("unsupported PNG: {name}"))?;
    let channels = out.color_type.samples();
    let pixels = data[..out.buffer_size()]
        .chunks_exact(channels)
        .take(w * h)
        .map(|p| {
            let (r, g, b, a) = match *p {
                [v] => (v, v, v, 255),
                [v, a] => (v, v, v, a),
                [r, g, b] => (r, g, b, 255),
                [r, g, b, a, ..] => (r, g, b, a),
                _ => (0, 0, 0, 0),
            };
            let pre = |c: u8| (u32::from(c) * u32::from(a) + 127) / 255;
            u32::from(a) << 24 | pre(r) << 16 | pre(g) << 8 | pre(b)
        })
        .collect();
    Ok((pixels, w, h))
}
/// Longest `data:image/png;base64` source an Image may carry.
const INLINE_PNG_LIMIT: usize = 96 * 1024;
/// Bytes of a PNG data URL, or nothing when `src` is an ordinary path.
pub(super) fn inline_png_bytes(src: &str) -> Option<Result<Vec<u8>, String>> {
    const HEAD: &str = "data:image/png;base64,";
    let body = src.strip_prefix(HEAD)?;
    if src.len() > INLINE_PNG_LIMIT {
        return Some(Err("PNG data URL is too large".into()));
    }
    Some(decode_base64(body).ok_or_else(|| "invalid PNG data URL".into()))
}
/// Standard base64. Padding is required and other characters are refused.
fn decode_base64(text: &str) -> Option<Vec<u8>> {
    if text.is_empty() || text.len() % 4 != 0 {
        return None;
    }
    let mut out = Vec::with_capacity(text.len() / 4 * 3);
    let bytes = text.as_bytes();
    for chunk in bytes.chunks_exact(4) {
        let mut vals = [0u8; 4];
        let mut pad = 0;
        for (i, b) in chunk.iter().enumerate() {
            vals[i] = match b {
                b'A'..=b'Z' => b - b'A',
                b'a'..=b'z' => b - b'a' + 26,
                b'0'..=b'9' => b - b'0' + 52,
                b'+' => 62,
                b'/' => 63,
                b'=' if i >= 2 => {
                    pad += 1;
                    0
                }
                _ => return None,
            };
        }
        if pad > 0 && chunk[3] != b'=' {
            return None;
        }
        if pad == 2 && chunk[2] != b'=' {
            return None;
        }
        let n = (u32::from(vals[0]) << 18) | (u32::from(vals[1]) << 12) | (u32::from(vals[2]) << 6) | u32::from(vals[3]);
        out.push((n >> 16) as u8);
        if pad < 2 {
            out.push((n >> 8) as u8);
        }
        if pad < 1 {
            out.push(n as u8);
        }
    }
    if out.starts_with(b"\x89PNG") { Some(out) } else { None }
}
/// What a file holds, before it belongs to the drawing thread.
struct Loaded {
    pixels: Vec<u32>,
    width: usize,
    height: usize,
    stamp: Option<(std::time::SystemTime, u64)>,
    path: Option<std::path::PathBuf>,
    reel: Option<std::sync::Arc<std::sync::Mutex<Reel>>>,
    solid: Option<bool>,
    reduced: bool,
}
impl From<Loaded> for Picture {
    fn from(file: Loaded) -> Self {
        let solid = std::cell::OnceCell::new();
        if let Some(known) = file.solid {
            let _ = solid.set(known);
        }
        Self {
            solid,
            reduced: file.reduced,
            stamp: file.stamp,
            source_path: file.path,
            reel: file.reel,
            ..Self::from_pixels(file.pixels, file.width, file.height)
        }
    }
}
#[cfg(windows)]
extern "C" {
    fn UIWin32Canvas_DrawSprite(p: *const ffi::UICanvasPainter, pixels: *const u32, w: u32, h: u32, r: *const f32, clip: *const f32, round: *const f32, tag: *const f32, tag_color: u32, opacity: f32) -> i32;
}
struct Sprite {
    r: Rect,
    clip: Rect,
    picture: Rc<Picture>,
    opacity: f32,
    /// The rounded area it is cut to, such as its message.
    round: Option<(Rect, f32)>,
    /// A pill over it, behind the text of its note.
    tag: Option<(Rect, u32)>,
}
impl Sprite {
    fn draw(&self, p: &mut CanvasPainter<'_>) -> bool {
        #[cfg(windows)]
        {
            let (r, c) = ([self.r.x, self.r.y, self.r.w, self.r.h], [self.clip.x, self.clip.y, self.clip.w, self.clip.h]);
            let round = self.round.map(|(m, radius)| [m.x, m.y, m.w, m.h, radius]);
            let tag = self.tag.map(|(t, _)| [t.x, t.y, t.w, t.h]);
            let round = round.as_ref().map_or(std::ptr::null(), |v| v.as_ptr());
            // The canvas takes RGBA.
            let ink = self.tag.map_or(0, |t| t.1.rotate_left(8));
            let tag = tag.as_ref().map_or(std::ptr::null(), |v| v.as_ptr());
            self.picture.with_frame(|pixels, w, h| unsafe {
                UIWin32Canvas_DrawSprite(p.raw(), pixels.as_ptr(), w as u32, h as u32, r.as_ptr(), c.as_ptr(), round, tag, ink, self.opacity) != 0
            })
        }
        #[cfg(not(windows))]
        {
            let _ = p;
            true
        }
    }
}
/// The frames of an animated picture, filled in by a decoding thread: pixels and milliseconds.
/// It plays what is there while the rest is on its way.
#[derive(Default)]
struct Reel {
    frames: Vec<(Vec<u32>, u32)>,
    total: u64,
    done: bool,
    /// The clock at its first frame.
    from: Option<u64>,
}
impl Reel {
    fn add(&mut self, pixels: Vec<u32>, ms: u32) {
        self.frames.push((pixels, ms));
        self.total += u64::from(ms);
    }
    /// The frame to show at `now`.
    fn step(&mut self, now: u64) -> usize {
        let from = *self.from.get_or_insert(now);
        let mut at = now.saturating_sub(from);
        if self.total == 0 {
            return 0;
        }
        if self.done {
            at %= self.total;
        } else if at >= self.total {
            // Ahead of the decoder: hold the last one, and go on from it.
            self.from = Some(now.saturating_sub(self.total - 1));
            return self.frames.len() - 1;
        }
        for (i, (_, ms)) in self.frames.iter().enumerate() {
            if at < u64::from(*ms) {
                return i;
            }
            at -= u64::from(*ms);
        }
        self.frames.len() - 1
    }
}
/// Holds back the decoding of moving pictures: a screen full of them must not take every core.
fn turn() -> Option<std::sync::MutexGuard<'static, ()>> {
    static GATES: [std::sync::Mutex<()>; 2] = [std::sync::Mutex::new(()), std::sync::Mutex::new(())];
    static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
    GATES[NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % GATES.len()].lock().ok()
}
/// Longest side kept for the frames of a clip: that of its place, between these. And its longest play.
const FILM_SIDE: (u32, u32) = (160, 400);
/// Memory the frames of one clip may take: a longer one starts over there.
const FILM_KEPT: usize = 96 << 20;
const FILM_MS: u32 = 12_000;
/// The shortest step of a clip: about 20 a second.
const FILM_STEP: u32 = 45;
/// Whether the first bytes are those of an MP4 clip.
fn is_film(head: &[u8]) -> bool {
    head.len() >= 8 && &head[4..8] == b"ftyp"
}
/// Width and height of the picture track among the MP4 boxes from `at` to `end`, turned as it is shown.
fn film_size(file: &mut (impl std::io::Read + std::io::Seek), mut at: u64, end: u64) -> Option<(f32, f32)> {
    use std::io::SeekFrom;
    while at + 8 <= end {
        file.seek(SeekFrom::Start(at)).ok()?;
        let mut head = [0u8; 16];
        file.read_exact(&mut head[..8]).ok()?;
        let mut size = u64::from(u32::from_be_bytes(head[..4].try_into().ok()?));
        let mut inner = 8;
        if size == 1 {
            file.read_exact(&mut head[8..]).ok()?;
            size = u64::from_be_bytes(head[8..].try_into().ok()?);
            inner = 16;
        } else if size == 0 {
            size = end - at;
        }
        if size < inner || size > end - at {
            return None;
        }
        match &head[4..8] {
            b"moov" | b"trak" => {
                if let Some(found) = film_size(file, at + inner, at + size) {
                    return Some(found);
                }
            }
            // It ends with a matrix of nine numbers, the width and the height, all in 1/65536.
            b"tkhd" if size >= inner + 44 => {
                let mut tail = [0u8; 44];
                file.seek(SeekFrom::Start(at + size - 44)).ok()?;
                file.read_exact(&mut tail).ok()?;
                let n = |i: usize| i32::from_be_bytes([tail[i * 4], tail[i * 4 + 1], tail[i * 4 + 2], tail[i * 4 + 3]]);
                let (w, h) = (n(9) as f32 / 65536., n(10) as f32 / 65536.);
                // Sound has a track without a size.
                if w > 0. && h > 0. {
                    return Some(if n(0) == 0 && n(1) != 0 { (h, w) } else { (w, h) });
                }
            }
            _ => {}
        }
        at += size;
    }
    None
}
/// Hands each picture of a clip (pixels, width, height, when it starts in ms) to `each` until that
/// gives false. False when there was none.
#[cfg(windows)]
fn read_film(path: &std::path::Path, side: u32, mut each: impl FnMut(&[u32], usize, usize, u32) -> bool) -> bool {
    use std::os::windows::ffi::OsStrExt;
    type Each = unsafe extern "C" fn(*mut c_void, *const u32, u32, u32, u32) -> i32;
    extern "C" {
        fn UIWin32_ReadFilm(path: *const u16, side: u32, each: Each, user: *mut c_void) -> i32;
    }
    unsafe extern "C" fn one<F: FnMut(&[u32], usize, usize, u32) -> bool>(
        user: *mut c_void,
        pixels: *const u32,
        w: u32,
        h: u32,
        at: u32,
    ) -> i32 {
        let each = &mut *user.cast::<F>();
        i32::from(each(std::slice::from_raw_parts(pixels, w as usize * h as usize), w as usize, h as usize, at))
    }
    fn trampoline<F: FnMut(&[u32], usize, usize, u32) -> bool>(_: &F) -> Each {
        one::<F>
    }
    let wide: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
    let call = trampoline(&each);
    unsafe { UIWin32_ReadFilm(wide.as_ptr(), side, call, std::ptr::addr_of_mut!(each).cast()) > 0 }
}
#[cfg(not(windows))]
fn read_film(_: &std::path::Path, _: u32, _: impl FnMut(&[u32], usize, usize, u32) -> bool) -> bool {
    false
}
/// Longest side kept for the frames of an animated picture.
const REEL_SIDE: usize = 288;
/// Longest side kept of a photo; larger ones only cost memory.
const PHOTO_SIDE: u32 = 2048;
#[cfg(windows)]
fn read_system(path: &std::path::Path, pixels: bool) -> Option<(Vec<u32>, usize, usize)> {
    use std::os::windows::ffi::OsStrExt;
    extern "C" {
        fn UIWin32_ReadPicture(path: *const u16, limit: u32, w: *mut u32, h: *mut u32, pixels: *mut *mut u32) -> i32;
        fn UIWin32_FreePicture(pixels: *mut u32);
    }
    let wide: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
    let (mut w, mut h, mut data) = (0u32, 0u32, std::ptr::null_mut::<u32>());
    unsafe {
        let out = if pixels { &mut data as *mut _ } else { std::ptr::null_mut() };
        if UIWin32_ReadPicture(wide.as_ptr(), PHOTO_SIDE, &mut w, &mut h, out) == 0 {
            return None;
        }
        let copy = if data.is_null() { Vec::new() } else { std::slice::from_raw_parts(data, w as usize * h as usize).to_vec() };
        UIWin32_FreePicture(data);
        Some((copy, w as usize, h as usize))
    }
}
#[cfg(not(windows))]
fn read_system(_: &std::path::Path, _: bool) -> Option<(Vec<u32>, usize, usize)> {
    None
}
fn clock_ms() -> u64 {
    static START: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();
    START.get_or_init(std::time::Instant::now).elapsed().as_millis() as u64
}
/// Straight RGB(A) bytes to premultiplied ARGB, averaged down to `tw` by `th`.
fn shrink(data: &[u8], channels: usize, w: usize, h: usize, tw: usize, th: usize) -> Vec<u32> {
    let mut out = Vec::with_capacity(tw * th);
    for j in 0..th {
        let (v0, v1) = (j * h / th, ((j + 1) * h).div_ceil(th).max(j * h / th + 1).min(h));
        for i in 0..tw {
            let (u0, u1) = (i * w / tw, ((i + 1) * w).div_ceil(tw).max(i * w / tw + 1).min(w));
            let mut sum = [0u32; 4];
            for v in v0..v1 {
                for u in u0..u1 {
                    let p = &data[(v * w + u) * channels..];
                    let a = if channels == 4 { u32::from(p[3]) } else { 255 };
                    sum[0] += a;
                    for c in 0..3 {
                        sum[c + 1] += u32::from(p[c]) * a / 255;
                    }
                }
            }
            let n = ((v1 - v0) * (u1 - u0)) as u32;
            out.push(sum.iter().fold(0, |acc, s| acc << 8 | (s / n).min(255)));
        }
    }
    out
}
/// Longest side a blurred picture is reduced to: blur hides the detail, and the
/// smaller copy keeps a slider-driven radius within one frame.
const BLUR_SIDE: usize = 480;
/// One box-blur pass of premultiplied ARGB along rows (or columns), edges clamped.
fn box_pass(src: &[u32], dst: &mut [u32], w: usize, h: usize, radius: usize, rows: bool) {
    let (lines, len) = if rows { (h, w) } else { (w, h) };
    let at = |line: usize, i: usize| if rows { line * w + i } else { i * w + line };
    let span = (2 * radius + 1) as u32;
    for line in 0..lines {
        let mut sum = [0u32; 4];
        let px = |i: isize| {
            let p = src[at(line, i.clamp(0, len as isize - 1) as usize)];
            [p >> 24, (p >> 16) & 255, (p >> 8) & 255, p & 255]
        };
        for i in -(radius as isize)..=radius as isize {
            let p = px(i);
            for c in 0..4 {
                sum[c] += p[c];
            }
        }
        for i in 0..len {
            let v = sum.map(|s| (s + span / 2) / span);
            dst[at(line, i)] = v[0] << 24 | v[1] << 16 | v[2] << 8 | v[3];
            let (add, sub) = (px(i as isize + radius as isize + 1), px(i as isize - radius as isize));
            for c in 0..4 {
                sum[c] = sum[c] + add[c] - sub[c];
            }
        }
    }
}
pub(super) fn file_stamp(path: &std::path::Path) -> Option<(std::time::SystemTime, u64)> {
    let meta = std::fs::metadata(path).ok()?;
    Some((meta.modified().ok()?, meta.len()))
}
impl Loaded {
    fn new(pixels: Vec<u32>, width: usize, height: usize, path: &std::path::Path) -> Self {
        Self { pixels, width, height, stamp: file_stamp(path), path: Some(path.to_path_buf()), reel: None, solid: None, reduced: false }
    }
    fn read(path: &std::path::Path) -> Result<Self, String> {
        Self::read_for(path, (0, 0))
    }
    /// `place` is the size in pixels it will be shown at.
    fn read_for(path: &std::path::Path, place: (usize, usize)) -> Result<Self, String> {
        let name = path.display();
        let stamp = file_stamp(path);
        let mut magic = [0u8; 12];
        if std::fs::File::open(path).and_then(|mut f| std::io::Read::read_exact(&mut f, &mut magic)).is_ok()
            && &magic[..4] == b"RIFF"
            && &magic[8..] == b"WEBP"
        {
            return Self::decode_webp(path);
        }
        if is_film(&magic) {
            let side = place.0.max(place.1).min(u32::MAX as usize) as u32;
            return Self::film(path, side.clamp(FILM_SIDE.0, FILM_SIDE.1));
        }
        if !magic.starts_with(b"\x89PNG") {
            // JPEG and whatever else the system reads.
            let (pixels, w, h) = read_system(path, true).ok_or_else(|| format!("unsupported picture: {}", path.display()))?;
            return Ok(Self { stamp, ..Self::new(pixels, w, h, path) });
        }
        let file = std::fs::File::open(path).map_err(|_| format!("cannot read image: {name}"))?;
        let (pixels, width, height) = png_pixels(std::io::BufReader::new(file), &name.to_string())?;
        Ok(Self {
            pixels,
            width,
            height,
            stamp,
            path: Some(path.to_path_buf()),
            reel: None,
            solid: None,
            reduced: false,
        })
    }
    /// A PNG held in memory, such as the bytes of a data URL.
    fn read_png(bytes: &[u8]) -> Result<Self, String> {
        let (pixels, width, height) = png_pixels(std::io::Cursor::new(bytes), "data URL")?;
        Ok(Self {
            pixels,
            width,
            height,
            stamp: None,
            path: None,
            reel: None,
            solid: None,
            reduced: false,
        })
    }
    /// A short clip, played without sound and over again.
    fn film(path: &std::path::Path, side: u32) -> Result<Self, String> {
        let mut first = None;
        read_film(path, side, |pixels, w, h, _| {
            first = Some((pixels.to_vec(), w, h));
            false
        });
        let (pixels, w, h) = first.ok_or_else(|| format!("unsupported clip: {}", path.display()))?;
        let shared = std::sync::Arc::new(std::sync::Mutex::new(Reel::default()));
        let (reel, file) = (shared.clone(), path.to_path_buf());
        std::thread::spawn(move || {
            let _turn = turn();
            let mut held: Option<(Vec<u32>, u32)> = None;
            let mut last = FILM_STEP;
            let most = FILM_KEPT / (w * h * 4).max(1);
            let mut kept = 0;
            read_film(&file, side, |pixels, fw, fh, at| {
                if (fw, fh) != (w, h) || at > FILM_MS || kept >= most {
                    return false;
                }
                if let Some((before, from)) = &mut held {
                    let ms = at.saturating_sub(*from);
                    if ms < FILM_STEP {
                        return true;
                    }
                    last = ms;
                    let done = std::mem::replace(before, pixels.to_vec());
                    *from = at;
                    let Ok(mut reel) = shared.lock() else { return false };
                    reel.add(done, ms);
                    kept += 1;
                } else {
                    held = Some((pixels.to_vec(), at));
                }
                // Nobody shows it any more.
                std::sync::Arc::strong_count(&shared) > 1
            });
            if let Ok(mut reel) = shared.lock() {
                if let Some((end, _)) = held {
                    reel.add(end, last.min(200));
                }
                reel.done = true;
            }
        });
        Ok(Self { reel: Some(reel), ..Self::new(pixels, w, h, path) })
    }
    /// A WebP still or sticker. An animated one keeps its first frame and decodes the
    /// others on a thread, at sticker size.
    fn decode_webp(path: &std::path::Path) -> Result<Self, String> {
        let bad = || format!("unsupported WebP: {}", path.display());
        let bytes = std::fs::read(path).map_err(|_| bad())?;
        let mut d = image_webp::WebPDecoder::new(std::io::Cursor::new(bytes)).map_err(|_| bad())?;
        let (w, h) = d.dimensions();
        let (w, h) = (w as usize, h as usize);
        if w == 0 || h == 0 || w.saturating_mul(h) > 16_777_216 {
            return Err(bad());
        }
        let channels = if d.has_alpha() { 4 } else { 3 };
        let mut data = vec![0; d.output_buffer_size().ok_or_else(bad)?];
        let moving = d.is_animated() && d.num_frames() > 1;
        let k = if moving { (REEL_SIDE as f32 / w.max(h) as f32).min(1.) } else { 1. };
        let (tw, th) = (((w as f32 * k) as usize).max(1), ((h as f32 * k) as usize).max(1));
        let mut reel = None;
        let first = if moving {
            let ms = d.read_frame(&mut data).map_err(|_| bad())?;
            let first = shrink(&data, channels, w, h, tw, th);
            let mut start = Reel::default();
            start.add(first.clone(), ms.max(20));
            let shared = std::sync::Arc::new(std::sync::Mutex::new(start));
            reel = Some(shared.clone());
            let frames = d.num_frames().min(240);
            std::thread::spawn(move || {
                let _turn = turn();
                for _ in 1..frames {
                    if std::sync::Arc::strong_count(&shared) < 2 {
                        return;
                    }
                    let Ok(ms) = d.read_frame(&mut data) else { break };
                    let next = shrink(&data, channels, w, h, tw, th);
                    let Ok(mut reel) = shared.lock() else { return };
                    reel.add(next, ms.max(20));
                }
                if let Ok(mut reel) = shared.lock() {
                    reel.done = true;
                }
            });
            first
        } else {
            d.read_image(&mut data).map_err(|_| bad())?;
            shrink(&data, channels, w, h, tw, th)
        };
        Ok(Self { reel, ..Self::new(first, tw, th, path) })
    }
}
impl Picture {
    /// The picture reduced to at most BLUR_SIDE and box-blurred three times by
    /// `radius` pixels of that copy (close to a Gaussian). Keeps the last 12 radii.
    pub(super) fn blurred(&self, radius: usize) -> Rc<Picture> {
        if let Some((_, hit)) = self.blurred.borrow().iter().find(|(r, _)| *r == radius) {
            return hit.clone();
        }
        let k = (BLUR_SIDE as f32 / self.width.max(self.height) as f32).min(1.);
        let (w, h) = (
            ((self.width as f32 * k).round() as usize).max(1),
            ((self.height as f32 * k).round() as usize).max(1),
        );
        let mut px = if (w, h) == (self.width, self.height) {
            self.pixels.clone()
        } else {
            self.at(w, h).as_ref().clone()
        };
        let mut tmp = vec![0u32; px.len()];
        for _ in 0..3 {
            box_pass(&px, &mut tmp, w, h, radius, true);
            box_pass(&tmp, &mut px, w, h, radius, false);
        }
        let pic = Rc::new(Picture {
            pixels: px,
            width: w,
            height: h,
            scaled: RefCell::default(),
            blurred: RefCell::default(),
            tints: RefCell::default(),
            solid: std::cell::OnceCell::new(),
            reduced: false,
            drawn: std::cell::Cell::new(0),
            step: std::cell::Cell::new(0),
            stamp: None,
            source_path: None,
            reel: None,
        });
        let mut cache = self.blurred.borrow_mut();
        if cache.len() >= 12 {
            cache.remove(0);
        }
        cache.push((radius, pic.clone()));
        pic
    }
    /// The picture's shape in one colour: its alpha (premultiplied) with the ink's RGB.
    pub(super) fn tinted(&self, ink: u32) -> Rc<Picture> {
        if let Some((_, hit)) = self.tints.borrow().iter().find(|(c, _)| *c == ink) {
            return hit.clone();
        }
        let [_, r, g, b] = ink.to_be_bytes().map(u32::from);
        let pixels = self.pixels.iter().map(|p| {
            let a = p >> 24;
            (a << 24) | ((r * a / 255) << 16) | ((g * a / 255) << 8) | (b * a / 255)
        });
        let pic = Rc::new(Picture {
            pixels: pixels.collect(),
            width: self.width,
            height: self.height,
            scaled: RefCell::default(),
            blurred: RefCell::default(),
            tints: RefCell::default(),
            solid: std::cell::OnceCell::new(),
            reduced: false,
            drawn: std::cell::Cell::new(0),
            step: std::cell::Cell::new(0),
            stamp: None,
            source_path: None,
            reel: None,
        });
        let mut kept = self.tints.borrow_mut();
        if kept.len() >= 4 {
            kept.remove(0);
        }
        kept.push((ink, pic.clone()));
        pic
    }
    pub(super) fn decode(path: &std::path::Path) -> Result<Self, String> {
        Loaded::read(path).map(Self::from)
    }
    /// A PNG carried by the image source itself.
    pub(super) fn decode_inline(src: &str) -> Option<Result<Self, String>> {
        Some(inline_png_bytes(src)?.and_then(|bytes| Loaded::read_png(&bytes).map(Self::from)))
    }
    /// Width and height of a PNG data URL.
    pub(super) fn measure_inline(src: &str) -> Option<(f32, f32)> {
        let bytes = inline_png_bytes(src)?.ok()?;
        if bytes.len() < 24 {
            return None;
        }
        let n = |i: usize| u32::from_be_bytes([bytes[i], bytes[i + 1], bytes[i + 2], bytes[i + 3]]) as f32;
        let size = (n(16), n(20));
        (size.0 >= 1. && size.1 >= 1.).then_some(size)
    }
    /// About how much memory it holds.
    pub(super) fn bytes(&self) -> usize {
        let reel = self.reel.as_ref().and_then(|r| r.lock().ok().map(|r| r.frames.len())).unwrap_or(0);
        let copies: usize = self.scaled.borrow().values().map(|p| p.len()).sum();
        (self.pixels.len() * (1 + reel) + copies) * 4
    }
    /// Whether the file has a better copy for a place of this many pixels.
    pub(super) fn too_small(&self, (w, h): (usize, usize)) -> bool {
        self.reduced && (w > self.width || h > self.height)
    }
    /// Whether an animated picture should show another frame than the one last painted.
    fn due(&self) -> bool {
        let Some(reel) = &self.reel else { return false };
        reel.lock().is_ok_and(|mut reel| reel.step(clock_ms()) != self.step.get())
    }
    fn from_pixels(pixels: Vec<u32>, width: usize, height: usize) -> Self {
        Self {
            pixels,
            width,
            height,
            scaled: RefCell::default(),
            blurred: RefCell::default(),
            tints: RefCell::default(),
            solid: std::cell::OnceCell::new(),
            reduced: false,
            drawn: std::cell::Cell::new(0),
            step: std::cell::Cell::new(0),
            stamp: None,
            source_path: None,
            reel: None,
        }
    }
    /// Whether nothing shows through the picture.
    pub(super) fn solid(&self) -> bool {
        !self.moves() && *self.solid.get_or_init(|| self.pixels.iter().all(|p| p >> 24 == 255))
    }
    pub(super) fn moves(&self) -> bool {
        self.reel.is_some()
    }
    /// The frame an animated picture shows now; the first one while the rest is being decoded.
    fn with_frame<T>(&self, use_it: impl FnOnce(&[u32], usize, usize) -> T) -> T {
        if let Some(reel) = &self.reel {
            if let Ok(mut reel) = reel.lock() {
                let step = reel.step(clock_ms());
                if let Some((pixels, _)) = reel.frames.get(step) {
                    self.step.set(step);
                    return use_it(pixels, self.width, self.height);
                }
            }
        }
        use_it(&self.pixels, self.width, self.height)
    }
    /// Width and height from the file header, without decoding it.
    pub(super) fn measure(path: &std::path::Path) -> Option<(f32, f32)> {
        use std::io::Read;
        let mut file = std::io::BufReader::new(std::fs::File::open(path).ok()?);
        let mut head = [0u8; 24];
        file.read_exact(&mut head).ok()?;
        if head.starts_with(b"\x89PNG") {
            let n = |i: usize| u32::from_be_bytes([head[i], head[i + 1], head[i + 2], head[i + 3]]) as f32;
            return Some((n(16), n(20)));
        }
        if is_film(&head) {
            let end = file.get_ref().metadata().ok()?.len();
            return film_size(&mut file, 0, end);
        }
        if !head.starts_with(b"RIFF") {
            return read_system(path, false).map(|(_, w, h)| (w as f32, h as f32));
        }
        use std::io::Seek;
        file.rewind().ok()?;
        let (w, h) = image_webp::WebPDecoder::new(file).ok()?.dimensions();
        Some((w as f32, h as f32))
    }
    pub(super) fn size(&self) -> (f32, f32) {
        (self.width as f32, self.height as f32)
    }
    /// Averages every source pixel under each target pixel, so a large logo stays smooth when small.
    fn at(&self, w: usize, h: usize) -> Rc<Vec<u32>> {
        if let Some(hit) = self.scaled.borrow().get(&(w, h)) {
            return hit.clone();
        }
        let out = Rc::new(reduce(&self.pixels, self.width, self.height, w, h));
        let mut cache = self.scaled.borrow_mut();
        // A page paints many sizes. Dropping the whole cache made every frame
        // scale the same pictures again.
        if cache.len() >= 48 {
            if let Some(old) = cache.keys().next().copied() {
                cache.remove(&old);
            }
        }
        cache.insert((w, h), out.clone());
        out
    }
}
/// Averages every source pixel under each target pixel.
fn reduce(pixels: &[u32], sw: usize, sh: usize, w: usize, h: usize) -> Vec<u32> {
    let mut out = Vec::with_capacity(w * h);
    for j in 0..h {
        let v0 = j * sh / h;
        let v1 = ((j + 1) * sh).div_ceil(h).clamp(v0 + 1, sh);
        for i in 0..w {
            let u0 = i * sw / w;
            let u1 = ((i + 1) * sw).div_ceil(w).clamp(u0 + 1, sw);
            let mut sum = [0u32; 4];
            for v in v0..v1 {
                for &px in &pixels[v * sw + u0..v * sw + u1] {
                    for (k, s) in sum.iter_mut().enumerate() {
                        *s += (px >> (k * 8)) & 255;
                    }
                }
            }
            let n = ((v1 - v0) * (u1 - u0)) as u32;
            out.push((0..4).fold(0, |acc, k| acc | ((sum[k] + n / 2) / n) << (k * 8)));
        }
    }
    out
}
pub(super) fn alpha(c: u32, k: f32) -> u32 {
    c & 0xffffff | ((((c >> 24) as f32 * k.clamp(0., 1.)).round() as u32) << 24)
}
pub(super) fn mix(a: u32, b: u32, t: f32) -> u32 {
    blend(a, b, share(t).into())
}
/// A part of one as `blend` takes it.
fn share(t: f32) -> u16 {
    (t.clamp(0., 1.) * 256.) as u16
}
#[inline]
fn blend(a: u32, b: u32, t: u32) -> u32 {
    let pair = |a: u32, b: u32| (((a & 0xff00ff) * (256 - t) + (b & 0xff00ff) * t) >> 8) & 0xff00ff;
    pair(a, b) | (pair(a >> 8, b >> 8) << 8)
}
fn distance(r: Rect, x: f32, y: f32, rad: f32) -> f32 {
    let a = (x - r.x - r.w * 0.5).abs() - r.w * 0.5 + rad;
    let b = (y - r.y - r.h * 0.5).abs() - r.h * 0.5 + rad;
    if a.min(b) > 0. {
        (a * a + b * b).sqrt() - rad
    } else {
        a.max(b) - rad
    }
}
struct Gradient {
    rect: Rect,
    clip: Rect,
    ink: Ink,
    input: Patch,
    output: Patch,
    /// Nothing of what was there before shows through.
    opaque: bool,
}
impl Gradient {
    /// Whether it holds the pixels of all of `area`, which lies on whole ones.
    fn covers(&self, area: Rect) -> bool {
        let out = &self.output;
        [area.x, area.y, area.w, area.h].iter().all(|v| v.fract() == 0.)
            && area.x >= out.x as f32
            && area.y >= out.y as f32
            && area.x + area.w <= (out.x + out.w) as f32
            && area.y + area.h <= (out.y + out.h) as f32
    }
}
/// Where along the border of a rounded rectangle its dashes are. A whole number of them goes
/// around, so they meet without a seam and can move for ever.
struct Dashes {
    r: Rect,
    radii: [f32; 4],
    /// Where the top, right, bottom and left edges start, clockwise from the top left corner.
    starts: [f32; 4],
    period: f32,
    dash: f32,
    shift: f32,
}
impl Dashes {
    fn new(r: Rect, radii: [f32; 4], [dash, gap, shift]: [f32; 3]) -> Self {
        let arc = std::f32::consts::FRAC_PI_2;
        let [tl, tr, br, bl] = radii;
        let top = tl * arc;
        let right = top + r.w - tl - tr + tr * arc;
        let bottom = right + r.h - tr - br + br * arc;
        let left = bottom + r.w - br - bl + bl * arc;
        let around = left + r.h - bl - tl;
        let wanted = (dash + gap).max(1.);
        let period = around.max(1.) / (around / wanted).round().max(1.);
        Self { r, radii, starts: [top, right, bottom, left], period, dash: dash * period / wanted, shift }
    }
    fn along(&self, x: f32, y: f32) -> f32 {
        let (r, [tl, tr, br, bl], [top, right, bottom, left]) = (self.r, self.radii, self.starts);
        let (x, y) = (x - r.x, y - r.y);
        // The part of a corner's arc behind the point, for one that starts towards (ox, oy).
        let turn = |dx: f32, dy: f32, radius: f32| dy.max(0.).atan2(dx.max(0.)) * radius;
        if x < tl && y < tl {
            return turn(tl - x, tl - y, tl);
        }
        if x > r.w - tr && y < tr {
            return right - tr * std::f32::consts::FRAC_PI_2 + turn(tr - y, x - (r.w - tr), tr);
        }
        if x > r.w - br && y > r.h - br {
            return bottom - br * std::f32::consts::FRAC_PI_2 + turn(x - (r.w - br), y - (r.h - br), br);
        }
        if x < bl && y > r.h - bl {
            return left - bl * std::f32::consts::FRAC_PI_2 + turn(y - (r.h - bl), bl - x, bl);
        }
        let near = [y, r.w - x, r.h - y, x];
        let edge = (0..4).min_by(|&a, &b| near[a].total_cmp(&near[b])).unwrap_or(0);
        match edge {
            0 => top + x - tl,
            1 => right + y - tr,
            2 => bottom + r.w - br - x,
            _ => left + r.h - bl - y,
        }
    }
    /// How much of the pixel at a point is dash.
    fn at(&self, x: f32, y: f32) -> f32 {
        let t = (self.along(x, y) - self.shift).rem_euclid(self.period);
        // From the middle of the dash; its ends are as soft as one pixel.
        let far = (t - self.dash * 0.5).abs().min(self.period - (t - self.dash * 0.5).abs());
        (self.dash * 0.5 - far + 0.5).clamp(0., 1.)
    }
}
#[derive(Default, Clone, PartialEq)]
pub(super) struct Ink {
    pub fill: u32,
    pub end: Option<u32>,
    pub mid: Option<u32>,
    pub direction: String,
    pub corners: [f32; 4],
    pub stroke: u32,
    pub width: f32,
    pub dashed: bool,
    /// Length of a dash, of the gap after it, and how far along the border they moved.
    pub dash: [f32; 3],
    pub blur: f32,
    pub screen: bool,
    pub sheen: f32,
    pub reflection: f32,
    pub opacity: f32,
    /// Clockwise degrees around the shape's centre.
    pub rotation: f32,
}
impl Ink {
    pub fn flat(fill: u32, radius: f32) -> Self {
        Self {
            fill,
            corners: [radius; 4],
            opacity: 1.,
            ..Default::default()
        }
    }
    pub fn from(el: &Element, opacity: f32) -> Self {
        let r = lit(el, "radius", 0.);
        Self {
            fill: color(el, "gradientFrom")
                .or_else(|| color(el, "background"))
                .or_else(|| color(el, "fill"))
                .unwrap_or(0),
            end: color(el, "gradientTo"),
            mid: color(el, "gradientMid"),
            direction: keyword(el, "gradientDir").into_owned(),
            corners: ["radiusTL", "radiusTR", "radiusBR", "radiusBL"].map(|k| lit(el, k, r)),
            stroke: color(el, "borderColor").unwrap_or(0),
            width: lit(el, "borderWidth", 0.),
            dashed: keyword(el, "borderStyle") == "dashed",
            dash: [lit(el, "borderDash", 6.).max(1.), lit(el, "borderGap", 6.).max(0.), 0.],
            blur: lit(el, "filterBlur", 0.).clamp(0., 128.),
            screen: keyword(el, "blendMode") == "screen",
            sheen: lit(el, "sheen", if flag(el, "sheen") { 0.38 } else { 0. }),
            reflection: 0.,
            opacity,
            rotation: lit(el, "rotation", 0.) % 360.,
        }
    }
}
impl Frame {
    /// Text colour that reads over what is already painted under `r`: dark over a
    /// light backdrop, light over a dark one.
    pub(super) fn auto_ink(&mut self, r: Rect) -> u32 {
        self.probe(r, false, |frame, r, _| frame.read_ink(r))
    }
    fn read_ink(&self, r: Rect) -> u32 {
        let s = self.scale;
        let x0 = (r.x * s).max(0.) as usize;
        let y0 = (r.y * s).max(0.) as usize;
        let x1 = (((r.x + r.w) * s).max(0.) as usize).min(self.width);
        let y1 = (((r.y + r.h) * s).max(0.) as usize).min(self.height);
        let (mut sum, mut count) = (0u64, 0u64);
        for y in (y0..y1).step_by(2) {
            for x in (x0..x1).step_by(2) {
                if let Some(&p) = self.pixels.get(y * self.width + x) {
                    let (red, green, blue) = ((p >> 16) & 255, (p >> 8) & 255, p & 255);
                    sum += u64::from((54 * red + 183 * green + 19 * blue) >> 8);
                    count += 1;
                }
            }
        }
        if count > 0 && sum / count > 135 {
            0xff15171b
        } else {
            0xfff6f9ff
        }
    }
    /// Starts a frame of `w` by `h` logical pixels backed at `scale` pixels each.
    pub(super) fn clear_scaled(&mut self, w: usize, h: usize, scale: f32, bg: u32) -> Result<(), String> {
        let scale = if scale.is_finite() { scale.clamp(1., 4.) } else { 1. };
        let (w, h) = ((w as f32 * scale).round() as usize, (h as f32 * scale).round() as usize);
        if w == 0 || h == 0 || w.saturating_mul(h) > 16_777_216 {
            return Err("invalid composition size".into());
        }
        if scale != self.scale && self.scale != 0. {
            let mut other = self.other.take().unwrap_or_default();
            if other.scale != scale {
                *other = Retained::default();
            }
            std::mem::swap(&mut other.metals, &mut self.metals);
            std::mem::swap(&mut other.resolves, &mut self.resolves);
            std::mem::swap(&mut other.gradients, &mut self.gradients);
            other.scale = self.scale;
            self.other = Some(other);
        }
        let whole = (w, h, scale) != (self.width, self.height, self.scale);
        self.width = w;
        self.height = h;
        self.scale = scale;
        self.pixels.resize(w * h, bg);
        self.begin(whole, bg);
        self.tick += 1;
        self.forget_unseen();
        self.metal_index = 0;
        self.gradient_index = 0;
        self.masks.clear();
        self.glass.clear();
        self.labels.clear();
        self.sprites.clear();
        self.gazers.clear();
        self.veils.clear();
        self.sunk.clear();
        self.links.clear();
        Ok(())
    }
    pub(in crate::native) fn paint(&self, p: &mut CanvasPainter<'_>) -> bool {
        let (w, h) = (self.width as u32, self.height as u32);
        let backing = if self.scale > 1. {
            p.pixels_into(&self.pixels, w, h, w as f32 / self.scale, h as f32 / self.scale)
        } else {
            p.pixels(&self.pixels, w, h)
        };
        backing
            && self.sprites.iter().all(|s| s.draw(p))
            && self.labels.iter().all(|l| l.draw(p, 0., 0., 1.))
    }
    pub(super) fn has_sprites(&self) -> bool {
        !self.sprites.is_empty() || !self.sunk.is_empty() || !self.gazers.is_empty()
    }
    /// What the clock asks of the moving pictures: 0 nothing yet, 1 another paint,
    /// 2 another frame, because one of them lies under something else.
    pub(super) fn sprites_due(&self) -> i32 {
        if self.sunk.iter().any(|p| p.due()) || self.gazers.iter().any(|g| g.due(self.scale)) {
            2
        } else {
            i32::from(self.sprites.iter().any(|s| s.picture.due()))
        }
    }
    /// Shows a moving picture. It stays above the pixels until something is drawn over it.
    pub(super) fn sprite(&mut self, r: Rect, clip: Rect, picture: &Rc<Picture>, opacity: f32) {
        let mut clip = clip.intersection(r);
        let mut round = None;
        for &(m, radius) in &self.masks {
            let m = self.logical(m);
            clip = clip.intersection(m);
            if radius > 0. {
                round = Some((m, (radius / self.scale).min(m.w.min(m.h) * 0.5)));
            }
        }
        if clip.w > 0. && clip.h > 0. && opacity > 0. {
            self.sprites.push(Sprite { r, clip, picture: picture.clone(), opacity, round, tag: None });
        }
    }
    /// A pill behind the note of the moving picture shown last.
    pub(super) fn tag(&mut self, picture: &Rc<Picture>, pill: Rect, ink: u32) {
        if let Some(s) = self.sprites.last_mut().filter(|s| Rc::ptr_eq(&s.picture, picture)) {
            s.tag = Some((pill, ink));
        }
    }
    /// Draws the moving pictures under `cover` into the pixels, so what comes next lies above them.
    pub(super) fn settle(&mut self, cover: Rect) {
        let mut i = 0;
        while i < self.sprites.len() {
            let hit = self.sprites[i].clip.intersection(cover);
            if hit.w > 0. && hit.h > 0. {
                let s = self.sprites.remove(i);
                let pill = s.tag;
                let masks = std::mem::take(&mut self.masks);
                let still = s.picture.with_frame(|pixels, w, h| Rc::new(Picture::from_pixels(pixels.to_vec(), w, h)));
                if let Some((m, radius)) = s.round {
                    self.push_mask(m, radius);
                }
                self.picture(s.r, s.clip, &still, s.opacity);
                if let Some((pill, ink)) = pill {
                    self.shape(pill, s.clip, &Ink::flat(ink, pill.h * 0.5));
                }
                self.masks = masks;
                self.sunk.push(s.picture);
            } else {
                i += 1;
            }
        }
    }
    /// A logical rect in backing pixels. Edges snap to whole pixels, so a rect
    /// on logical pixel edges stays crisp and keeps the solid fill path.
    pub(super) fn px(&self, r: Rect) -> Rect {
        if self.scale == 1. {
            return r;
        }
        let s = self.scale;
        let (x0, y0) = ((r.x * s).round(), (r.y * s).round());
        Rect::new(x0, y0, (((r.x + r.w) * s).round() - x0).max(0.), (((r.y + r.h) * s).round() - y0).max(0.))
    }
    /// A backing-pixel rect in logical pixels.
    pub(super) fn logical(&self, r: Rect) -> Rect {
        let s = self.scale;
        if s == 1. { r } else { Rect::new(r.x / s, r.y / s, r.w / s, r.h / s) }
    }
    /// Clips later drawing to a logical rounded rect, until `masks.pop()`.
    pub(super) fn push_mask(&mut self, r: Rect, radius: f32) {
        self.masks.push((self.px(r), radius * self.scale));
    }
    /// Text lives above the bitmap, so an opaque surface must cut the labels queued before it.
    /// A label keeps the larger part of its box outside the surface; its clip is a single rect.
    pub(super) fn occlude(&mut self, cover: Rect) {
        if cover.w <= 0. || cover.h <= 0. {
            return;
        }
        self.settle(cover);
        self.uncover_links(cover);
        self.labels.retain_mut(|l| {
            let (frame, clip, align) = l.layout.unwrap_or_else(|| {
                let w = l.text.chars().count() as f32 * l.size * 0.62;
                let r = Rect::new(l.x, l.y, w, (l.size * 1.3).ceil());
                (r, r.inset(-2.), 0)
            });
            let seen = clip.intersection(frame);
            if !l.under(cover) {
                return true;
            }
            // The part of the words that stays, with the room around it on the sides that are free.
            let words = l.bounds();
            let Some(kept) = outside(words, cover) else { return false };
            let from = |kept: f32, words: f32, seen: f32| if kept == words { seen } else { kept };
            let (x, y) = (from(kept.x, words.x, seen.x), from(kept.y, words.y, seen.y));
            let right = from(kept.x + kept.w, words.x + words.w, seen.x + seen.w);
            let bottom = from(kept.y + kept.h, words.y + words.h, seen.y + seen.h);
            let best = Rect::new(x, y, right - x, bottom - y);
            l.layout = Some((frame, best, align));
            true
        });
    }
    /// Whether a label queued so far shows inside `cover`.
    pub(super) fn labelled(&self, cover: Rect) -> bool {
        self.labels.iter().any(|l| l.under(cover))
    }
    /// Text lives above the bitmap. What is drawn over it needs it below: the labels under `cover`
    /// become pixels, so a shade, a tint or a picture lies on them as on everything else.
    pub(super) fn sink(&mut self, cover: Rect) {
        if cover.w <= 0. || cover.h <= 0. {
            return;
        }
        self.settle(cover);
        if self.record.prints == Some(false) || !self.labelled(cover) {
            return;
        }
        if self.record.prints.is_none() {
            // Whether printing works decides which labels stay above, so find out now.
            self.flush();
        }
        let (mut labels, mut area) = (Vec::new(), None::<Rect>);
        for l in self.labels.iter().filter(|l| l.under(cover)) {
            // Letters may reach a little out of their line.
            let b = self.px(l.bounds().inset(-3.));
            area = Some(area.map_or(b, |a| {
                let (x, y) = (a.x.min(b.x), a.y.min(b.y));
                Rect::new(x, y, (a.x + a.w).max(b.x + b.w) - x, (a.y + a.h).max(b.y + b.h) - y)
            }));
            labels.push(l.clone());
        }
        let Some(area) = area.map(|a| self.cells(a)) else { return };
        // The labels were clipped when they were queued; the masks of what comes now are not theirs.
        let masks = std::mem::take(&mut self.masks);
        let answer = self.emit(Act::Words { labels: labels.clone(), area }, area, None);
        self.masks = masks;
        match answer {
            // Out of the frame: nothing shows either way.
            Ok(None) if self.record.direct => return,
            Ok(answer) => {
                if !self.printed(&labels, answer) {
                    return;
                }
            }
            Err(e) => {
                self.record.failed.get_or_insert(e);
                return;
            }
        }
        // They keep their place in the list: a fading Scroll counts from it.
        for l in self.labels.iter_mut().filter(|l| l.under(cover)) {
            l.text.clear();
            l.rich = None;
        }
    }
    /// Prints labels into the pixels of `area`, or of the part being repainted.
    pub(super) fn words_run(&mut self, labels: &[Label], area: Rect) -> bool {
        let area = self.record.window.map_or(area, |w| w.intersection(area));
        if area.w < 1. || area.h < 1. {
            return true;
        }
        let (x, y, w, h) = (area.x as usize, area.y as usize, area.w as usize, area.h as usize);
        let mut patch = Patch { x, y, w, h, pixels: Vec::with_capacity(w * h), printed: false };
        for j in y..y + h {
            patch.pixels.extend_from_slice(&self.pixels[j * self.width + x..j * self.width + x + w]);
        }
        if !patch.print(labels, self.scale) {
            return false;
        }
        for (j, row) in patch.pixels.chunks_exact(w).enumerate() {
            let at = (y + j) * self.width + x;
            self.pixels[at..at + w].copy_from_slice(row);
        }
        true
    }
    /// Links under an opaque surface can no longer be clicked.
    pub(super) fn uncover_links(&mut self, cover: Rect) {
        self.links.retain(|(r, _)| {
            let hit = r.intersection(cover);
            hit.w <= 0. || hit.h <= 0.
        });
    }
    #[cfg(feature = "webgpu")]
    pub(in crate::native) fn packet(&self) -> serde_json::Value {
        use serde_json::{json, Value};
        let mut labels = Vec::with_capacity(self.labels.len());
        for l in &self.labels {
            let n = |v: f32| Value::from(v);
            let mut row = Vec::with_capacity(13);
            let (x, y) = l.layout.map_or((l.x, l.y), |(r, ..)| (r.x, r.y));
            row.extend([Value::from(l.text.as_str()), n(x), n(y), n(l.size), Value::from(l.color), Value::from(l.bold)]);
            if let Some((r, c, a)) = l.layout {
                row.extend([n(r.w), n(r.h), Value::from(a), n(c.x), n(c.y), n(c.w), n(c.h)]);
            }
            row.push(Value::from(l.font.as_str()));
            labels.push(Value::Array(row));
        }
        let mut frame = json!({"width":self.width,"height":self.height,"pixels":self.pixels.as_ptr() as usize,
            "dirty":self.dirty_cells(),"shift":self.shift_cells(),"why":self.record.shift_note,"tick":self.tick});
        if self.settle_in > 0 {
            frame["settle"] = Value::from(self.settle_in);
        }
        frame["labels"] = Value::Array(labels);
        let mut out = serde_json::Map::new();
        out.insert("frame".into(), frame);
        Value::Object(out)
    }
    #[cfg(feature = "webgpu")]
    fn dirty_cells(&self) -> Option<Vec<[u32; 4]>> {
        self.record.dirty.as_ref().map(|areas| areas.iter().map(|a| [a.x as u32, a.y as u32, a.w as u32, a.h as u32]).collect())
    }
    #[cfg(feature = "webgpu")]
    fn shift_cells(&self) -> Option<[i32; 5]> {
        self.record.shift.map(|(a, dy)| [a.x as i32, a.y as i32, a.w as i32, a.h as i32, dy])
    }
    /// Notes that the browser received the labels of this frame.
    #[cfg(feature = "webgpu")]
    pub(in crate::native) fn hold_labels(&mut self) {
        if let Some(held) = &mut self.held {
            held.clone_from(&self.labels);
        }
    }
    /// Sends runs of held labels from now on. The browser holds the labels of this frame.
    #[cfg(feature = "webgpu")]
    pub(in crate::native) fn send_runs(&mut self) {
        self.held = Some(self.labels.clone());
    }
    /// The tick of this frame.
    #[cfg(feature = "webgpu")]
    pub(in crate::native) fn frame_tick(&self) -> u64 {
        self.tick
    }
    /// Writes what `packet` holds as JSON, without labels when `labels` is false. Once the host
    /// asked for them, labels the browser holds come as runs `[first, count, dy, clipped]`: `count` held labels from `first`,
    /// moved down by `dy`, with their clips when `clipped` is 1.
    #[cfg(feature = "webgpu")]
    pub(in crate::native) fn write_packet(&mut self, out: &mut Vec<u8>, labels: bool) {
        use std::io::Write;
        let _ = write!(out, "{{\"frame\":{{\"width\":{},\"height\":{},\"pixels\":{},\"tick\":{},\"dirty\":",
            self.width, self.height, self.pixels.as_ptr() as usize, self.tick);
        let _ = serde_json::to_writer(&mut *out, &self.dirty_cells());
        out.extend_from_slice(b",\"shift\":");
        let _ = serde_json::to_writer(&mut *out, &self.shift_cells());
        let _ = write!(out, ",\"why\":[{},{},{},{}]", self.record.shift_note[0], self.record.shift_note[1], self.record.shift_note[2], self.record.shift_note[3]);
        if self.settle_in > 0 {
            let _ = write!(out, ",\"settle\":{}", self.settle_in);
        }
        self.write_sheet(out);
        out.extend_from_slice(b",\"labels\":");
        match &mut self.held {
            _ if !labels => out.extend_from_slice(b"null"),
            Some(held) if alike_rows(held, &self.labels) => out.extend_from_slice(b"null"),
            Some(held) => {
                write_rows(out, held, &self.labels);
                held.clone_from(&self.labels);
            }
            None => {
                out.push(b'[');
                for (i, l) in self.labels.iter().enumerate() {
                    if i > 0 {
                        out.push(b',');
                    }
                    write_row(out, l);
                }
                out.push(b']');
            }
        }
        out.extend_from_slice(b"}}");
    }
    /// Clips to the active masks. True when a mask edge or rounded corner
    /// still crosses the area, so coverage must be evaluated per pixel.
    /// For each mask, between which rows only its sides cut, as a clip does. The others pass a
    /// rounded corner.
    fn cuts(&self) -> Vec<(f32, f32)> {
        self.masks
            .iter()
            .map(|&(m, radius)| {
                let whole = [m.x, m.y, m.w, m.h].iter().all(|v| v.fract() == 0.);
                let rad = match radius {
                    _ if !whole => f32::INFINITY,
                    r if r > 0. => r.min(m.w.min(m.h) * 0.5) + 1.,
                    _ => 0.,
                };
                (m.y + rad, m.y + m.h - rad)
            })
            .collect()
    }
    pub(super) fn mask_clip(&self, area: Rect) -> (Rect, bool) {
        let mut a = area;
        let mut masked = false;
        for &(b, radius) in &self.masks {
            if [b.x, b.y, b.w, b.h].iter().any(|v| v.fract() != 0.) {
                masked = true;
                continue;
            }
            a = a.intersection(b);
            if radius > 0. {
                let rad = radius.min(b.w.min(b.h) * 0.5) + 1.;
                let corner = |x: f32, y: f32| Rect::new(x, y, rad, rad).intersection(a);
                masked |= [
                    corner(b.x, b.y),
                    corner(b.x + b.w - rad, b.y),
                    corner(b.x, b.y + b.h - rad),
                    corner(b.x + b.w - rad, b.y + b.h - rad),
                ]
                .iter()
                .any(|c| c.w > 0. && c.h > 0.);
            }
        }
        // After the masks: which path draws a shape must not depend on the part repainted.
        if let Some(window) = self.record.window {
            a = a.intersection(window);
        }
        (a, masked)
    }
    /// `raster` for pure samplers, split into row bands across cores.
    pub(super) fn raster_par(&mut self, r: Rect, clip: Rect, sample: impl Fn(f32, f32, u32) -> u32 + Sync) {
        let (area, masked) = self.mask_clip(clip.intersection(r));
        // Rounding outwards would leave a stray pixel of a shape that is fully clipped.
        if area.w <= 0. || area.h <= 0. {
            return;
        }
        let width = self.width;
        let (i0, i1) = (area.x.floor().max(0.) as usize, ((area.x + area.w).ceil() as usize).min(width));
        let (j0, j1) = (area.y.floor().max(0.) as usize, ((area.y + area.h).ceil() as usize).min(self.height));
        if i1 <= i0 || j1 <= j0 {
            return;
        }
        // A part needs enough pixels to pay for handing it over.
        // Small controls over a moving viewport reuse their rays. A thread
        // hand-off costs more than shading the few rows of a button.
        let batch = if self.scrolling.is_empty() { 800 } else { 6000 };
        let parts = crew::hands().min((i1 - i0) * (j1 - j0) / batch);
        if parts < 2 {
            return self.raster(r, clip, sample);
        }
        let masks = &self.masks;
        let rows = crew::Shared::new(&mut self.pixels[j0 * width..j1 * width]);
        let chunk = (j1 - j0).div_ceil(parts);
        crew::split((j1 - j0).div_ceil(chunk), &|k| {
            for dj in k * chunk..((k + 1) * chunk).min(j1 - j0) {
                // SAFETY: each row belongs to one part.
                let row = unsafe { rows.range(dj * width, (dj + 1) * width) };
                let y = (j0 + dj) as f32 + 0.5;
                for (i, dst) in row.iter_mut().enumerate().take(i1).skip(i0) {
                    let x = i as f32 + 0.5;
                    let mut coverage = 1f32;
                    if masked {
                        for &(bounds, radius) in masks {
                            coverage = coverage.min((0.5 - distance(bounds, x, y, radius)).max(0.));
                        }
                    }
                    if coverage == 0. {
                        continue;
                    }
                    let color = sample(x, y, *dst);
                    *dst = if coverage < 1. { mix(*dst, color, coverage) } else { color } | 0xff000000;
                }
            }
        });
    }
    fn raster(&mut self, r: Rect, clip: Rect, mut sample: impl FnMut(f32, f32, u32) -> u32) {
        let (area, masked) = self.mask_clip(clip.intersection(r));
        if area.w <= 0. || area.h <= 0. {
            return;
        }
        for j in area.y.floor() as usize..((area.y + area.h).ceil() as usize).min(self.height) {
            for i in area.x.floor() as usize..((area.x + area.w).ceil() as usize).min(self.width) {
                let (x, y) = (i as f32 + 0.5, j as f32 + 0.5);
                let mut coverage = 1f32;
                if masked {
                    for &(bounds, radius) in &self.masks {
                        coverage = coverage.min((0.5 - distance(bounds, x, y, radius)).max(0.));
                    }
                }
                if coverage == 0. {
                    continue;
                }
                let dst = &mut self.pixels[j * self.width + i];
                let color = sample(x, y, *dst);
                *dst = if coverage < 1. {
                    mix(*dst, color, coverage)
                } else {
                    color
                } | 0xff000000;
            }
        }
    }
    pub(super) fn blit(
        &mut self,
        r: Rect,
        clip: Rect,
        data: &[u32],
        w: usize,
        h: usize,
        opacity: f32,
    ) {
        let (r, clip) = (self.px(r), self.px(clip));
        let data = Rc::new(data.to_vec());
        self.put(Act::Blit { r, clip, data, w, h, opacity }, r.intersection(clip));
    }
    fn blit_px(&mut self, r: Rect, clip: Rect, data: &[u32], w: usize, h: usize, opacity: f32) {
        let sample = |x: f32, y: f32, dst: u32| {
            let u = (((x - r.x) * w as f32 / r.w) as usize).min(w - 1);
            let v = (((y - r.y) * h as f32 / r.h) as usize).min(h - 1);
            let px = data[v * w + u];
            let a = px >> 24;
            if a == 255 {
                mix(dst, px, opacity)
            } else if a == 0 {
                dst
            } else {
                // Transparent WebGPU layers arrive with premultiplied alpha.
                let channel = |shift: u32| {
                    ((((px >> shift) & 255) + ((dst >> shift) & 255) * (255 - a) / 255).min(255))
                        << shift
                };
                mix(dst, channel(0) | channel(8) | channel(16), opacity)
            }
        };
        // Unscaled pictures on whole pixels copy by row. Rows at the rounded corners of a mask go
        // the long way.
        let (area, masked) = self.mask_clip(clip.intersection(r));
        if opacity >= 1.
            && r.w == w as f32
            && r.h == h as f32
            && [r.x, r.y, area.x, area.y, area.w, area.h].iter().all(|v| v.fract() == 0.)
        {
            if area.w <= 0. || area.h <= 0. {
                return;
            }
            let (x0, x1) = (area.x as usize, ((area.x + area.w) as usize).min(self.width));
            let (y0, y1) = (area.y as usize, ((area.y + area.h) as usize).min(self.height));
            let (dx, dy) = ((area.x - r.x) as usize, (area.y - r.y) as usize);
            let cuts = self.cuts();
            for j in y0..y1 {
                if masked && cuts.iter().any(|&(top, bottom)| (j as f32) < top || (j + 1) as f32 > bottom) {
                    self.raster(r, clip.intersection(Rect::new(area.x, j as f32, area.w, 1.)), sample);
                    continue;
                }
                let from = (j - y0 + dy) * w + dx;
                let src = &data[from..from + x1.saturating_sub(x0)];
                let dst = &mut self.pixels[j * self.width + x0..j * self.width + x0 + src.len()];
                for (d, &px) in dst.iter_mut().zip(src) {
                    let a = px >> 24;
                    if a == 255 {
                        *d = px;
                    } else if a != 0 {
                        let k = 255 - a;
                        let under = *d;
                        let channel = |s: u32| (((px >> s) & 255) + ((under >> s) & 255) * k / 255).min(255) << s;
                        *d = 0xff000000 | channel(0) | channel(8) | channel(16);
                    }
                }
            }
            return;
        }
        self.raster_par(r, clip, sample);
    }
    pub(super) fn picture(&mut self, r: Rect, clip: Rect, picture: &Rc<Picture>, opacity: f32) {
        self.picture_turned(r, clip, picture, opacity, 0.);
    }
    pub(super) fn picture_turned(&mut self, r: Rect, clip: Rect, picture: &Rc<Picture>, opacity: f32, degrees: f32) {
        if opacity <= 0. {
            return;
        }
        let area = self.px(r).inset(-1.).intersection(self.px(clip));
        self.put(Act::Image { r, clip, picture: picture.clone(), opacity, degrees }, area);
    }
    fn picture_still(&mut self, r: Rect, clip: Rect, picture: &Picture, opacity: f32) {
        let (r, clip) = (self.px(r), self.px(clip));
        let (w, h) = (r.w.round() as usize, r.h.round() as usize);
        if w == 0 || h == 0 || opacity <= 0. || w.saturating_mul(h) > 16_777_216 {
            return;
        }
        let data = picture.at(w, h);
        self.blit_px(Rect::new(r.x.round(), r.y.round(), w as f32, h as f32), clip, &data, w, h, opacity);
    }
    fn picture_run(&mut self, r: Rect, clip: Rect, picture: &Picture, opacity: f32, degrees: f32) {
        let degrees = degrees.rem_euclid(360.);
        if degrees.abs() < 0.01 || (360. - degrees) < 0.01 {
            return self.picture_still(r, clip, picture, opacity);
        }
        let (r, clip) = (self.px(r), self.px(clip));
        let (w, h) = (r.w.round() as usize, r.h.round() as usize);
        if w == 0 || h == 0 || opacity <= 0. || w.saturating_mul(h) > 4_194_304 {
            return;
        }
        let src = picture.at(w, h);
        let (s, c) = degrees.to_radians().sin_cos();
        let (cx, cy) = (w as f32 * 0.5, h as f32 * 0.5);
        let fetch = |x: i64, y: i64| -> [f32; 4] {
            if x < 0 || y < 0 || x >= w as i64 || y >= h as i64 {
                return [0.; 4];
            }
            let p = src[y as usize * w + x as usize];
            [(p >> 24) as f32, (p >> 16 & 255) as f32, (p >> 8 & 255) as f32, (p & 255) as f32]
        };
        let mut out = vec![0u32; w * h];
        for y in 0..h {
            for x in 0..w {
                let (dx, dy) = (x as f32 + 0.5 - cx, y as f32 + 0.5 - cy);
                let u = c * dx + s * dy + cx - 0.5;
                let v = -s * dx + c * dy + cy - 0.5;
                let (x0, y0) = (u.floor(), v.floor());
                let (fx, fy) = (u - x0, v - y0);
                let (x0, y0) = (x0 as i64, y0 as i64);
                let (a, b, e, d) = (fetch(x0, y0), fetch(x0 + 1, y0), fetch(x0, y0 + 1), fetch(x0 + 1, y0 + 1));
                let mut px = 0u32;
                for k in 0..4 {
                    let top = a[k] + (b[k] - a[k]) * fx;
                    let bot = e[k] + (d[k] - e[k]) * fx;
                    let value = (top + (bot - top) * fy).round().clamp(0., 255.) as u32;
                    px |= value << (24 - k * 8);
                }
                out[y * w + x] = px;
            }
        }
        self.blit_px(Rect::new(r.x.round(), r.y.round(), w as f32, h as f32), clip, &out, w, h, opacity);
    }
    pub(super) fn shape(&mut self, r: Rect, clip: Rect, ink: &Ink) {
        if r.w <= 0. || r.h <= 0. || ink.opacity <= 0. || ink.fill == 0 && ink.stroke == 0 && ink.sheen == 0. {
            return;
        }
        let (r, clip) = (self.px(r), self.px(clip));
        let s = self.scale;
        let mut ink = ink.clone();
        if s != 1. {
            ink.corners = ink.corners.map(|v| v * s);
            ink.width *= s;
            ink.dash = ink.dash.map(|v| v * s);
            ink.blur *= s;
        }
        let blur = ink.blur;
        let bounds = if ink.rotation == 0. {
            r
        } else {
            let half = (r.w * r.w + r.h * r.h).sqrt() * 0.5;
            Rect::new(r.x + r.w * 0.5 - half, r.y + r.h * 0.5 - half, half * 2., half * 2.)
        };
        self.put(Act::Shape { r, clip, ink }, bounds.inset(-blur).intersection(clip));
    }
    fn shape_run(&mut self, r: Rect, clip: Rect, ink: &Ink) {
        if !super::profiling() {
            return self.shape_fill(r, clip, ink);
        }
        let start = std::time::Instant::now();
        self.shape_fill(r, clip, ink);
        let a = r.intersection(clip);
        if a.w * a.h > 20000. {
            super::profile(&format!("shape:{}x{}:b{}", a.w as i32, a.h as i32, ink.blur as i32), start);
        }
    }
    fn shape_fill(&mut self, r: Rect, clip: Rect, ink: &Ink) {
        if r.w <= 0.
            || r.h <= 0.
            || ink.opacity <= 0.
            || ink.fill == 0 && ink.stroke == 0 && ink.sheen == 0.
        {
            return;
        }
        let (clip, masked) = self.mask_clip(clip);
        // Fill solid interiors by row, evaluating the distance function only
        // along rounded corners. This also covers full-window opaque panels.
        if ink.fill >> 24 == 255
            && ink.end.is_none()
            && ink.width == 0.
            && ink.opacity == 1.
            && ink.sheen == 0.
            && ink.blur == 0.
            && !ink.screen
            && ink.reflection == 0.
            && ink.rotation == 0.
            && !masked
            && [r.x, r.y, r.w, r.h].iter().all(|x| x.fract() == 0.)
            && ink.corners.iter().all(|v| *v == ink.corners[0])
        {
            let a = r.intersection(clip);
            let radius = ink.corners[0].clamp(0., r.w.min(r.h) * 0.5);
            for j in a.y.round() as usize..((a.y + a.h).round() as usize).min(self.height) {
                let row = &mut self.pixels[j * self.width..(j + 1) * self.width];
                let inset = |y: f32| {
                    let dy = ((y - r.y - r.h * 0.5).abs() - r.h * 0.5 + radius).max(0.);
                    if dy > 0. {
                        radius - (radius * radius - dy * dy).max(0.).sqrt()
                    } else {
                        0.
                    }
                };
                let y = j as f32;
                let inside = inset(y).max(inset(y + 1.));
                let lo = (r.x + inside).max(a.x).ceil() as usize;
                let hi = ((r.x + r.w - inside).min(a.x + a.w).floor() as usize).min(row.len());
                if lo < hi {
                    row[lo..hi].fill(ink.fill);
                }
                if inside > 0. {
                    let samples = [0.125, 0.375, 0.625, 0.875].map(|v| inset(y + v));
                    let start = a.x.ceil() as usize;
                    let end = ((a.x + a.w).floor() as usize).min(row.len());
                    for i in (start..lo.min(end)).chain(hi.max(lo).max(start)..end) {
                        let dist = (i as f32 + 1. - r.x).min(r.x + r.w - i as f32);
                        let coverage = samples
                            .iter()
                            .map(|v| (dist - v).clamp(0., 1.))
                            .sum::<f32>()
                            * 0.25;
                        row[i] = mix(row[i], ink.fill, coverage);
                    }
                }
            }
            return;
        }
        // Retain large backgrounds. Compare the original backing pixels too:
        // antialiased edges and translucent stops may cover moving content.
        let visible = r.intersection(clip);
        let cache = if !masked
            && ink.rotation == 0.
            && ink.end.is_some()
            && ink.blur == 0.
            && visible.w > 0.
            && visible.h > 0.
            && (6000.0..=16_777_216.0).contains(&(visible.w * visible.h))
            && self.gradient_index < GRADIENTS
        {
            let i = self.gradient_index;
            self.gradient_index += 1;
            // An opaque square-cornered fill on whole pixels hides its backing.
            let opaque = [Some(ink.fill), ink.end, ink.mid].iter().flatten().all(|c| c >> 24 == 255)
                && ink.opacity == 1.
                && ink.width == 0.
                && !ink.screen
                && ink.reflection == 0.
                && ink.corners.iter().all(|v| *v == 0.)
                && [visible.x, visible.y, visible.w, visible.h].iter().all(|v| v.fract() == 0.);
            let input = Patch::capture(self, if opaque { Rect::default() } else { visible }, 0.);
            if let Some(saved) = self.gradients.get(i) {
                if saved.rect == r
                    && saved.clip == clip
                    && saved.ink == *ink
                    && saved.input.w == input.w
                    && saved.input.h == input.h
                    && saved.input.x == input.x
                    && saved.input.y == input.y
                    && saved.input.pixels == input.pixels
                    && saved.output.w > 0
                {
                    let out = &saved.output;
                    for (j, row) in out.pixels.chunks_exact(out.w).enumerate() {
                        let off = (out.y + j) * self.width + out.x;
                        self.pixels[off..off + out.w].copy_from_slice(row);
                    }
                    return;
                }
            }
            Some((i, input, opaque))
        } else {
            // Parts of the frame are drawn without a place of their own among the kept gradients,
            // but a whole opaque one is right for any of them.
            let known = (!masked && ink.end.is_some() && visible.w * visible.h >= 6000.)
                .then(|| self.gradients.iter().position(|g| g.opaque && g.rect == r && g.ink == *ink && g.covers(visible)))
                .flatten();
            if let Some(i) = known {
                let out = &self.gradients[i].output;
                let (x, y) = (visible.x as usize, visible.y as usize);
                let (w, h) = (visible.w as usize, visible.h as usize);
                for j in y..y + h {
                    let from = (j - out.y) * out.w + x - out.x;
                    self.pixels[j * self.width + x..][..w].copy_from_slice(&out.pixels[from..from + w]);
                }
                return;
            }
            None
        };
        let radii = ink.corners.map(|v| v.clamp(0., r.w.min(r.h) * 0.5));
        let (sin, cos) = ink.rotation.to_radians().sin_cos();
        let (cx, cy) = (r.x + r.w * 0.5, r.y + r.h * 0.5);
        let bounds = if ink.rotation == 0. {
            r
        } else {
            let hw = (r.w * 0.5 * cos).abs() + (r.h * 0.5 * sin).abs();
            let hh = (r.w * 0.5 * sin).abs() + (r.h * 0.5 * cos).abs();
            Rect::new(cx - hw, cy - hh, hw * 2., hh * 2.)
        };
        let direction = match ink.direction.as_str() {
            "horizontal" => 1,
            "diagonal" => 2,
            "radial" => 3,
            _ => 0,
        };
        let tone = |u: f32, v: f32| {
            let mut c = ink.fill;
            if let Some(end) = ink.end {
                let t = match direction {
                    1 => u,
                    2 => (u + v) * 0.5,
                    3 => ((u - 0.5).powi(2) + (v - 0.5).powi(2)).sqrt() * 2.,
                    _ => v,
                };
                c = if let Some(m) = ink.mid {
                    if t < 0.5 {
                        mix(c, m, t * 2.)
                    } else {
                        mix(m, end, t * 2. - 1.)
                    }
                } else {
                    mix(c, end, t)
                };
            }
            if ink.sheen > 0. {
                c = mix(c, 0xffffffff, ink.sheen * (1. - 2. * v).max(0.).powi(2));
            }
            c
        };
        let dashes = Dashes::new(r, radii, ink.dash);
        let pigment = |x: f32, y: f32| {
            let (x, y) = if ink.rotation == 0. {
                (x, y)
            } else {
                let (dx, dy) = (x - cx, y - cy);
                (cx + dx * cos + dy * sin, cy - dx * sin + dy * cos)
            };
            let u = (x - r.x) / r.w;
            let mut v = (y - r.y) / r.h;
            let mut opacity = ink.opacity;
            if ink.reflection > 0. {
                opacity *= 1. - v;
                v = 1. - v * ink.reflection;
            }
            let corner = if v < 0.5 {
                usize::from(u > 0.5)
            } else {
                2 + usize::from(u < 0.5)
            };
            let sd = distance(r, x, y, radii[corner]);
            let edge = (0.5 - sd / (1. + ink.blur * 2.)).clamp(0., 1.);
            if edge == 0. {
                return (0, 0.);
            }
            let mut c = tone(u, v);
            if ink.width > 0.
                && sd >= -ink.width - 0.5
            {
                let part = if ink.dashed { dashes.at(x, y) } else { 1. };
                c = mix(
                    c,
                    ink.stroke | 0xff000000,
                    (ink.stroke >> 24) as f32 / 255. * part * (0.5 + sd + ink.width).clamp(0., 1.),
                );
            }
            let a = opacity * edge * (c >> 24) as f32 / 255.;
            (c, a)
        };
        let sample = |x: f32, y: f32, dst: u32| {
            let (mut c, a) = pigment(x, y);
            if ink.screen {
                let channel = |s: u32| (255 - ((!c >> s) & 255) * ((!dst >> s) & 255) / 255) << s;
                c = channel(0) | channel(8) | channel(16);
            }
            if a >= 1. {
                c
            } else {
                mix(dst, c, a)
            }
        };
        // Pixels deeper than the corner radius and stroke see neither the
        // edge nor the stroke: blend them directly and keep the distance
        // evaluation for the border bands.
        let area = clip.intersection(bounds.inset(-ink.blur));
        let (i0, i1) = (area.x.floor().max(0.) as usize, ((area.x + area.w).ceil() as usize).min(self.width));
        let (j0, j1) = (area.y.floor().max(0.) as usize, ((area.y + area.h).ceil() as usize).min(self.height));
        let margin = ink.width + 2.;
        let radius = radii.iter().fold(0f32, |m, v| m.max(*v)).max(ink.width) + 2.;
        let at = |v: f32| v.max(0.) as usize;
        let (im0, im1) = (at((r.x + margin).ceil()), at((r.x + r.w - margin).floor()));
        let (ir0, ir1) = (at((r.x + radius).ceil()), at((r.x + r.w - radius).floor()));
        let (jm0, jm1) = (at((r.y + margin).ceil()), at((r.y + r.h - margin).floor()));
        let (jr0, jr1) = (at((r.y + radius).ceil()), at((r.y + r.h - radius).floor()));
        let cuts = if masked { self.cuts() } else { Vec::new() };
        if ink.rotation == 0.
            && ink.blur == 0.
            && !ink.screen
            && ink.reflection == 0.
            && jm0 < jm1
            && im0 + 8 < im1
            && i0 < i1
            && j0 < j1
        {
            let rowwise = ink.end.is_none() || direction == 0;
            // On a straight horizontal edge the coverage and stroke are
            // constant across the span between the two rounded corners.
            let straight = rowwise && !ink.dashed;
            for j in j0..j1 {
                let border = j < jm0 || j >= jm1;
                // A cross of two rectangles stays clear of the edge, the
                // stroke and every rounded corner.
                let (lo, hi) = if j >= jr0 && j < jr1 {
                    (im0, im1)
                } else if !border || straight {
                    (ir0, ir1)
                } else {
                    (0, 0)
                };
                let (lo, hi) = (lo.max(i0).min(i1), hi.max(i0).min(i1));
                let line = |x0: usize, x1: usize| Rect::new(x0 as f32, j as f32, x1 as f32 - x0 as f32, 1.);
                let cut = masked && cuts.iter().any(|&(top, bottom)| (j as f32) < top || (j + 1) as f32 > bottom);
                if lo + 8 > hi || cut {
                    self.raster(bounds, line(i0, i1).intersection(clip), &sample);
                    continue;
                }
                // The row is already clipped. For unmasked pixels avoid
                // repeating mask intersections for every strip of a bubble.
                let y = j as f32 + 0.5;
                let row = &mut self.pixels[j * self.width..(j + 1) * self.width];
                for i in (i0..lo).chain(hi..i1) {
                    row[i] = sample(i as f32 + 0.5, y, row[i]) | 0xff000000;
                }
                let v = (y - r.y) / r.h;
                // Rounded message tails can use different radii. Sample each
                // half separately to preserve floating point rounding at the stroke.
                let split = if border && !radii.iter().all(|r| *r == radii[0]) {
                    at((cx - 0.5).ceil()).clamp(lo, hi)
                } else {
                    hi
                };
                for (begin, end) in [(lo, split), (split, hi)] {
                    if begin == end { continue; }
                    let row = &mut row[begin..end];
                    if !rowwise {
                        for (k, p) in row.iter_mut().enumerate() {
                            let c = tone(((begin + k) as f32 + 0.5 - r.x) / r.w, v);
                            *p = mix(*p, c, ink.opacity * (c >> 24) as f32 / 255.) | 0xff000000;
                        }
                        continue;
                    }
                    let (c, a) = if border {
                        pigment(begin as f32 + 0.5, y)
                    } else {
                        let c = tone(0.5, v);
                        (c, ink.opacity * (c >> 24) as f32 / 255.)
                    };
                    if a >= 1. {
                        row.fill(c | 0xff000000);
                    } else if a > 0. {
                        let weight = share(a).into();
                        for p in row.iter_mut() {
                            *p = blend(*p, c, weight) | 0xff000000;
                        }
                    }
                }
            }
        } else {
            self.raster_par(bounds.inset(-ink.blur), clip, &sample);
        }
        if let Some((i, input, opaque)) = cache {
            let entry = Gradient {
                rect: r,
                clip,
                ink: ink.clone(),
                input,
                output: Patch::capture(self, visible, 0.),
                opaque,
            };
            if i == self.gradients.len() {
                self.gradients.push(entry);
            } else {
                self.gradients[i] = entry;
            }
        }
    }
}

// ABI of material_region.h. The cache belongs to the C material sampler and
// retained only for reusable metal tiles.
#[repr(C)]
#[derive(Default)]
struct Cache {
    pixels: *mut u32,
    width: i32,
    height: i32,
    geometry: [f32; 5],
    generation: u64,
    revision: u64,
    tint: u32,
    params: [i32; 10],
}
#[repr(C)]
#[derive(Default, Clone, Copy)]
struct Light {
    u: f32,
    v: f32,
    strength: f32,
}
extern "C" {
    fn mocida_native_region_tile(
        cache: *mut Cache,
        c: *const ffi::UINativeControl,
        view: *const ffi::UINativeView,
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        scale: f32,
        reduced: i32,
        light: Light,
        sample: unsafe extern "C" fn(*mut c_void, f32, f32) -> u32,
        context: *mut c_void,
        generation: u64,
    ) -> i32;
    fn mocida_native_region_drop(cache: *mut Cache);
}
impl Drop for Cache {
    fn drop(&mut self) {
        unsafe { mocida_native_region_drop(self) }
    }
}
// Layout of MocidaRegionWindowSource (material_region.h). With no shapes
// the engine evaluates only its portable window material.
#[repr(C)]
struct WindowSource {
    view: *const ffi::UINativeView,
    width: f32,
    height: f32,
    count: i32,
    shapes: [[u32; 10]; 32],
}
extern "C" {
    fn mocida_native_region_window(source: *mut c_void, x: f32, y: f32) -> u32;
}
impl Frame {
    /// Lays the window material under the frame, computed again only when it changes.
    pub(super) fn wallpaper(&mut self, material: i32, dark: bool) {
        let start = super::profiling().then(std::time::Instant::now);
        self.underlay(material, dark, |frame| frame.material(material, dark));
        if let Some(start) = start {
            super::profile("wallpaper", start);
        }
    }
    fn material(&self, material: i32, dark: bool) -> Vec<u32> {
        if material == 0 {
            return Vec::new();
        }
        let view = ffi::UINativeView {
            material,
            flags: if dark { 2 } else { 0 },
            ..Default::default()
        };
        let mut source = WindowSource {
            view: &view,
            width: self.width as f32,
            height: self.height as f32,
            count: 0,
            shapes: [[0; 10]; 32],
        };
        (0..self.pixels.len())
            .map(|i| {
                0xff000000
                    | unsafe {
                        mocida_native_region_window(
                            (&mut source as *mut WindowSource).cast(),
                            (i % self.width) as f32 + 0.5,
                            (i / self.width) as f32 + 0.5,
                        )
                    }
            })
            .collect()
    }
    /// Under a liquid-glass window material on X11 the window shows the desktop behind it,
    /// softly blurred and tinted, in place of the portable material. Glass elements then bend
    /// that desktop like they bend any backing. Keeps the portable material until a picture
    /// arrives, and wherever there is none (Wayland).
    #[cfg(all(target_os = "linux", feature = "desktop-glass"))]
    pub(super) fn desktop(&mut self, dark: bool) {
        use super::super::desktop_glass;
        let handle = unsafe { ffi::UINative_WindowHandle() } as isize;
        if handle == 0 {
            return;
        }
        let mut content = ffi::UINativeRect { x: 0, y: 0, width: 0, height: 0 };
        let area = (unsafe { ffi::UINative_WindowContentRect(&mut content) } != 0)
            .then_some((content.x, content.y, content.width, content.height));
        desktop_glass::set_area(area);
        desktop_glass::follow(handle, desktop_changed);
        let Some(back) = desktop_glass::backdrop() else { return };
        // The desktop changes on its own, so what is on it is drawn anew.
        self.flush();
        let (bw, bh) = (back.width.max(0) as usize, back.height.max(0) as usize);
        if bw == 0 || bh == 0 || back.pixels.len() != bw * bh || self.width == 0 || self.height == 0 {
            return;
        }
        thread_local! {
            static TINTED: RefCell<(u64, bool, Vec<u32>)> = const { RefCell::new((u64::MAX, false, Vec::new())) };
        }
        let scale = self.scale;
        TINTED.with(|cache| {
            let mut cache = cache.borrow_mut();
            if cache.0 != back.generation || cache.1 != dark || cache.2.len() != bw * bh {
                let soft = desktop_glass::soft_blur(&back.pixels, bw, bh, (12. * scale).round() as usize);
                let (tint, k) = if dark { ([28., 30., 36.], 0.46) } else { ([244., 246., 250.], 0.38) };
                let pixels = soft
                    .iter()
                    .map(|p| {
                        let c = |i: usize| ((p[i] * (1. - k) + tint[i] * k).round().clamp(0., 255.)) as u32;
                        0xff00_0000 | (c(0) << 16) | (c(1) << 8) | c(2)
                    })
                    .collect();
                *cache = (back.generation, dark, pixels);
            }
            let tinted = &cache.2;
            if (bw, bh) == (self.width, self.height) {
                self.pixels.copy_from_slice(tinted);
            } else {
                // While a resize settles the picture lags the frame by a capture.
                for y in 0..self.height {
                    let sy = (y * bh / self.height).min(bh - 1);
                    for x in 0..self.width {
                        let sx = (x * bw / self.width).min(bw - 1);
                        self.pixels[y * self.width + x] = tinted[sy * bw + sx];
                    }
                }
            }
        });
    }
}
/// The backing under a Scroll's top and bottom fade bands, before its content.
pub(super) struct Backdrop(usize);
/// The largest part of `seen` beside `cover`, all of it when they do not meet.
pub(super) fn outside(seen: Rect, cover: Rect) -> Option<Rect> {
    let hit = seen.intersection(cover);
    if hit.w <= 0. || hit.h <= 0. {
        return Some(seen);
    }
    let (right, bottom) = (cover.x + cover.w, cover.y + cover.h);
    [
        Rect::new(seen.x, seen.y, seen.w, cover.y - seen.y),
        Rect::new(seen.x, bottom, seen.w, seen.y + seen.h - bottom),
        Rect::new(seen.x, seen.y, cover.x - seen.x, seen.h),
        Rect::new(right, seen.y, seen.x + seen.w - right, seen.h),
    ]
    .into_iter()
    .filter(|p| p.w >= 1. && p.h >= 1.)
    .max_by(|a, b| (a.w * a.h).total_cmp(&(b.w * b.h)))
}
/// Smoothstep from transparent at the edge to opaque `band` logical pixels in.
fn edge_alpha(distance: f32, band: f32) -> f32 {
    if band <= 0. {
        return 1.;
    }
    let t = (distance / band).clamp(0., 1.);
    t * t * (3. - 2. * t)
}
impl Frame {
    pub(super) fn backdrop(&mut self, r: Rect, clip: Rect, band: f32) -> Backdrop {
        let bands = [Rect::new(r.x, r.y, r.w, band), Rect::new(r.x, r.y + r.h - band, r.w, band)]
            .iter()
            .map(|b| self.px(b.intersection(clip)))
            .filter(|b| b.w >= 1. && b.h >= 1.)
            .collect();
        let slot = self.back_slot();
        self.put(Act::Backdrop { bands, slot }, self.px(r));
        Backdrop(slot)
    }
    /// Blends the content drawn since `backdrop` back into it along the edges of `r`,
    /// over `top` and `bottom` logical pixels; labels from index `labels` fade with it.
    pub(super) fn fade_edges(&mut self, under: &Backdrop, r: Rect, top: f32, bottom: f32, labels: usize) {
        let s = self.scale;
        let area = self.px(r);
        self.put(Act::Fade { r: area, top: top * s, bottom: bottom * s, slot: under.0 }, area);
        let alpha_at = |y: f32| edge_alpha(y - area.y, top * s).min(edge_alpha(area.y + area.h - y, bottom * s));
        for l in self.labels.iter_mut().skip(labels) {
            let b = l.bounds();
            let k = alpha_at((b.y + b.h * 0.5) * s);
            if k < 1. {
                l.color = alpha(l.color, k);
            }
        }
    }
    fn fade_run(&mut self, saved: &[Patch], r: Rect, top: f32, bottom: f32) {
        let alpha_at = |y: f32| edge_alpha(y - r.y, top).min(edge_alpha(r.y + r.h - y, bottom));
        let area = self.record.window.map_or(r, |w| w.intersection(r));
        for p in saved {
            let x1 = (p.x + p.w).min(self.width).min((area.x + area.w).max(0.) as usize);
            let x0 = p.x.max(area.x.max(0.) as usize);
            let rows = p.y.max(area.y.max(0.) as usize)..(p.y + p.h).min(self.height).min((area.y + area.h).max(0.) as usize);
            for j in rows {
                let k = alpha_at(j as f32 + 0.5);
                if k >= 1. || x0 >= x1 {
                    continue;
                }
                let row = &mut self.pixels[j * self.width + x0..j * self.width + x1];
                let saved = &p.pixels[(j - p.y) * p.w + (x0 - p.x)..(j - p.y) * p.w + (x1 - p.x)];
                for (dst, &behind) in row.iter_mut().zip(saved) {
                    *dst = mix(behind, *dst, k) | 0xff000000;
                }
            }
        }
    }
}
// Filter only the part of the backing store sampled by this glass region.
// Sliding sums keep the cost independent of the authored blur radius.
/// See Patch::warm.
pub(super) fn warm_print() {
    Patch::warm();
}
#[derive(Clone)]
struct Patch {
    x: usize,
    y: usize,
    w: usize,
    h: usize,
    pixels: Vec<u32>,
    printed: bool,
}
impl Patch {
    fn filtered(frame: &Frame, r: Rect, blur: f32, behind: &[Label]) -> Self {
        let mut patch = Self::capture(frame, r, blur);
        patch.printed = patch.print(behind, frame.scale);
        patch.blur(blur);
        patch
    }
    /// Labels sit above the backing, so the ones behind a blurring glass are printed into
    /// its sample first. Returns whether any label was printed.
    /// `scale` is the frame's backing pixels per logical pixel of the labels.
    fn print(&mut self, behind: &[Label], scale: f32) -> bool {
        struct Job<'a> {
            patch: &'a Patch,
            labels: &'a [Label],
            scale: f32,
        }
        unsafe extern "C" fn paint(raw: *const ffi::UICanvasPainter, ctx: *mut c_void) -> i32 {
            let job = unsafe { &*ctx.cast::<Job>() };
            let mut p = CanvasPainter::borrowed(unsafe { &*raw });
            let (x, y) = (job.patch.x as f32, job.patch.y as f32);
            let (w, h) = (job.patch.w as u32, job.patch.h as u32);
            i32::from(
                p.pixels(&job.patch.pixels, w, h)
                    && job.labels.iter().all(|l| l.draw(&mut p, x, y, job.scale)),
            )
        }
        if behind.is_empty() || self.w > 8192 || self.h > 8192 {
            return false;
        }
        let mut out = vec![0u8; self.w * self.h * 4];
        let job = Job { patch: self, labels: behind, scale };
        let ok = unsafe {
            ffi::UINativeCanvas_Readback(
                self.w as i32,
                self.h as i32,
                Some(paint),
                (&job as *const Job).cast_mut().cast(),
                out.as_mut_ptr(),
                out.len(),
            )
        };
        if ok == 0 {
            return false;
        }
        for (px, b) in self.pixels.iter_mut().zip(out.chunks_exact(4)) {
            *px = 0xff000000 | u32::from_le_bytes([b[0], b[1], b[2], 0]);
        }
        true
    }
    /// Creates the readback canvas and its common text formats before the first
    /// occluding glass needs them, so opening it does not stall a frame.
    fn warm() {
        let mut patch = Patch { x: 0, y: 0, w: 64, h: 24, pixels: vec![0xff000000; 64 * 24], printed: false };
        let labels: Vec<Label> = [(12., false), (13., false), (13., true), (14., false), (14., true)]
            .iter()
            .map(|&(size, bold)| Label { text: "Ag".into(), layout: None, rich: None, x: 2., y: 2., size, bold, font: String::new(), color: 0xffffffff })
            .collect();
        patch.print(&labels, 1.);
    }
    /// While a list is moving, the blur needs ink density, not a synchronous
    /// readback of the platform text canvas. Use the measured line boxes, including
    /// the short last line of a paragraph. Visible text still uses the native painter.
    fn scroll_ink(&mut self, labels: &[Label], scale: f32) -> bool {
        for label in labels {
            let b = label.bounds();
            let x = (b.x * scale - self.x as f32).round() as usize;
            let end = ((b.x + b.w) * scale - self.x as f32).round() as usize;
            let y = (b.y * scale - self.y as f32).round() as usize;
            let bottom = ((b.y + b.h) * scale - self.y as f32).round() as usize;
            let mut tail = (bottom, end);
            if let (Some((rich, _)), Some((r, _, _))) = (&label.rich, label.layout) {
                tail = (((r.y + rich.end.1) * scale - self.y as f32).round() as usize,
                        ((r.x + rich.end.0) * scale - self.x as f32).round() as usize);
            }
            let density = if label.bold { 0.24 } else { 0.16 };
            let ink = (density * (label.color >> 24) as f32) as u32;
            for j in y..bottom.min(self.h) {
                let right = if j < tail.0 { end } else { end.min(tail.1) }.min(self.w);
                if right > x {
                    for p in &mut self.pixels[j * self.w + x..j * self.w + right] {
                        *p = blend(*p, label.color, ink);
                    }
                }
            }
        }
        !labels.is_empty()
    }

    /// Low-pass a moving backdrop on a coarse grid, then reconstruct at pixel
    /// centres. A box, a [1,2,1] kernel and linear interpolation have combined
    /// variance 3/4 in grid units. Match the normal blur's sigma of 0.57 * blur.
    /// Small controls finish on the UI thread without waiting for worker threads.
    fn scroll_blur(&mut self, blur: f32, tint: impl Fn(u32) -> u32) {
        if blur > 24. {
            return self.blur(blur);
        }
        let step = (blur * 0.66).round().clamp(1., 16.) as usize;
        let (w, h) = (self.w.div_ceil(step), self.h.div_ceil(step));
        let mut cells = vec![0u32; w * h];
        let mut sums = vec![0u64; w];
        for (y, band) in self.pixels.chunks(self.w * step).enumerate() {
            sums.fill(0);
            for row in band.chunks_exact(self.w) {
                for (sum, group) in sums.iter_mut().zip(row.chunks(step)) {
                    // Up to 256 pixels, so each colour fits in a separate 16-bit lane.
                    *sum += group.iter().map(|&p| {
                        let p = u64::from(p);
                        (p & 255) | ((p & 0xff00) << 8) | ((p & 0xff0000) << 16)
                    }).sum::<u64>();
                }
            }
            for (x, &sum) in sums.iter().enumerate() {
                let count = ((self.w - x * step).min(step) * (band.len() / self.w)) as u64;
                let channel = |shift: u32| (((sum >> shift) & 65535) / count) as u32;
                cells[y * w + x] = channel(0) | (channel(16) << 8) | (channel(32) << 16);
            }
        }
        let filter = |a, b, c| blend(b, blend(a, c, 128), 128);
        let mut line = vec![0; w];
        for row in cells.chunks_exact_mut(w) {
            line.copy_from_slice(row);
            for (x, p) in row.iter_mut().enumerate() {
                *p = filter(line[x.saturating_sub(1)], line[x], line[(x + 1).min(w - 1)]);
            }
        }
        line.copy_from_slice(&cells[..w]);
        for y in 0..h {
            for (x, previous) in line.iter_mut().enumerate() {
                let i = y * w + x;
                let current = cells[i];
                cells[i] = tint(filter(*previous, current, cells[(y + 1).min(h - 1) * w + x]));
                *previous = current;
            }
        }
        Self::expand_grid(&mut self.pixels, self.w, &cells, w, step);
    }

    // Adjacent pixels share both input columns. Group them once for every
    // scanline and keep the original fixed-point weights, even at the edges.
    fn expand_grid(pixels: &mut [u32], width: usize, cells: &[u32], w: usize, step: usize) {
        let h = cells.len() / w;
        let axis = |i: usize, n: usize| {
            let pos = ((i as f32 + 0.5) / step as f32 - 0.5).clamp(0., (n - 1) as f32);
            let lo = pos as usize;
            (lo, (lo + 1).min(n - 1), ((pos - lo as f32) * 256.) as u32)
        };
        let mut spans = Vec::with_capacity(w);
        let mut weights = Vec::with_capacity(width);
        let mut start = 0;
        for x in 0..width {
            let (l, _, t) = axis(x, w);
            if l != spans.len() {
                spans.push(start..x);
                start = x;
            }
            weights.push(t);
        }
        spans.push(start..width);
        for (y, row) in pixels.chunks_exact_mut(width).enumerate() {
            let (a, b, t) = axis(y, h);
            let source = |i| blend(cells[a * w + i], cells[b * w + i], t);
            let mut left = source(0);
            for (i, span) in spans.iter().enumerate() {
                let right = source((i + 1).min(w - 1));
                let dst = &mut row[span.clone()];
                if left == right {
                    dst.fill(left);
                } else {
                    for (p, &weight) in dst.iter_mut().zip(&weights[span.clone()]) {
                        *p = blend(left, right, weight);
                    }
                }
                left = right;
            }
        }
    }

    fn halo(blur: f32) -> f32 {
        let high = (((1. + 4. * (blur * 0.57).powi(2)).sqrt() - 1.) * 0.5).floor() + 1.;
        high * 3. + 2.
    }
    /// The whole pixels a capture of `r` takes: x, y, width, height.
    fn span(frame: &Frame, r: Rect, blur: f32) -> (usize, usize, usize, usize) {
        let area = r.inset(-Self::halo(blur));
        let x = (area.x as usize).min(frame.width - 1);
        let y = (area.y as usize).min(frame.height - 1);
        let w = ((area.x + area.w).ceil() as usize)
            .min(frame.width)
            .saturating_sub(x)
            .max(1);
        let h = ((area.y + area.h).ceil() as usize)
            .min(frame.height)
            .saturating_sub(y)
            .max(1);
        (x, y, w, h)
    }
    fn reach(frame: &Frame, r: Rect, blur: f32) -> Rect {
        let (x, y, w, h) = Self::span(frame, r, blur);
        Rect::new(x as f32, y as f32, w as f32, h as f32)
    }
    fn capture(frame: &Frame, r: Rect, blur: f32) -> Self {
        let (x, y, w, h) = Self::span(frame, r, blur);
        Self::capture_into(frame, (x, y, w, h), Vec::new())
    }
    fn capture_into(frame: &Frame, (x, y, w, h): (usize, usize, usize, usize), mut pixels: Vec<u32>) -> Self {
        pixels.clear();
        pixels.reserve(w * h);
        for j in y..y + h {
            let start = j * frame.width + x;
            pixels.extend_from_slice(&frame.pixels[start..start + w]);
        }
        Self { x, y, w, h, pixels, printed: false }
    }
    fn blur(&mut self, blur: f32) {
        let (w, h) = (self.w, self.h);
        let pixels = &mut self.pixels;
        // Approximate a Gaussian with three box kernels chosen by variance.
        // A fractional final step avoids a jump at zero and at small radii.
        let sigma = blur * 0.57;
        let low = (((1. + 4. * sigma * sigma).sqrt() - 1.) * 0.5).floor() as usize;
        let high = low + 1;
        let variance = |r: usize| (r * (r + 1)) as f32 / 3.;
        let steps =
            ((sigma * sigma - 3. * variance(low)) / (variance(high) - variance(low))).clamp(0., 3.);
        if low > 0 && high < 128 && w > 1 && h > 1 {
            let radii = [0, 1, 2].map(|i| if steps > i as f32 { high } else { low });
            return Self::soften(pixels, w, h, radii);
        }
        if blur > 0. {
            let mut temp = vec![0; w * h];
            for i in 0..3 {
                let factor = (steps - i as f32).clamp(0., 1.);
                let radius = if factor > 0. { high } else { low };
                if radius == 0 {
                    continue;
                }
                let blend = low == 0 && factor < 1.;
                Self::transpose_blur(pixels, &mut temp, w, h, radius, 1.);
                Self::transpose_blur(&temp, pixels, h, w, radius, if blend { factor } else { 1. });
            }
        }
    }
    /// Three box blurs along the rows, then three along the columns. Each part of the picture
    /// does its three in one go, in memory of its own. For radii below 128: sums stay in 16 bits.
    fn soften(pixels: &mut [u32], w: usize, h: usize, radii: [usize; 3]) {
        const BLOCK: usize = 64;
        type Px = [u16; 4];
        let open = |v: u32| -> Px { [(v & 255) as u16, (v >> 8 & 255) as u16, (v >> 16 & 255) as u16, 0] };
        let close = |v: Px| u32::from(v[0]) | u32::from(v[1]) << 8 | u32::from(v[2]) << 16;
        // `x / n`, rounded, as a product and two shifts that fit in 16 bits.
        let by = |n: usize| -> (u16, u16, u32) {
            let mut shift = n.ilog2();
            if n.is_power_of_two() {
                shift -= 1;
            }
            ((n / 2) as u16, (1usize << (16 + shift)).div_ceil(n) as u16, shift)
        };
        let mean = |sum: u16, (half, times, shift): (u16, u16, u32)| (u32::from(sum + half) * u32::from(times) >> 16) as u16 >> shift;
        assert!(w > 1 && h > 1 && pixels.len() >= w * h && radii.iter().all(|r| (1..128).contains(r)));
        let all = crew::Shared::new(pixels);
        let parts = crew::hands().min(w * h / 4_000).clamp(1, h);
        crew::split(parts, &|k| {
            let (mut from, mut to) = (vec![[0; 4]; w], vec![[0; 4]; w]);
            for y in k * h / parts..(k + 1) * h / parts {
                // SAFETY: each row belongs to one part.
                let row = unsafe { all.range(y * w, (y + 1) * w) };
                from.iter_mut().zip(row.iter()).for_each(|(d, &v)| *d = open(v));
                for radius in radii {
                    let full = by(2 * radius + 1);
                    let mut sums = [0u16; 4];
                    for v in from.iter().take(radius) {
                        (0..4).for_each(|c| sums[c] += v[c]);
                    }
                    for (x, d) in to.iter_mut().enumerate() {
                        if let Some(v) = from.get(x + radius) {
                            (0..4).for_each(|c| sums[c] += v[c]);
                        }
                        if x > radius {
                            let v = from[x - radius - 1];
                            (0..4).for_each(|c| sums[c] -= v[c]);
                        }
                        let count = (x + radius + 1).min(w) - x.saturating_sub(radius);
                        let part = if count == 2 * radius + 1 { full } else { by(count) };
                        *d = [mean(sums[0], part), mean(sums[1], part), mean(sums[2], part), 0];
                    }
                    std::mem::swap(&mut from, &mut to);
                }
                row.iter_mut().zip(&from).for_each(|(d, &v)| *d = close(v));
            }
        });
        crew::split(w.div_ceil(BLOCK), &|k| {
            let (x0, x1) = (k * BLOCK, ((k + 1) * BLOCK).min(w));
            let n = (x1 - x0) * 4;
            // SAFETY: each block of columns belongs to one part, and y < h.
            let cells = |y: usize| unsafe { all.range(y * w + x0, y * w + x1) };
            let mut from: Vec<u16> = Vec::with_capacity(n * h);
            for y in 0..h {
                from.extend(cells(y).iter().flat_map(|&v| open(v)));
            }
            let mut to = vec![0u16; n * h];
            let mut sums = vec![0u16; n];
            for radius in radii {
                sums.fill(0);
                for row in from.chunks_exact(n).take(radius) {
                    sums.iter_mut().zip(row).for_each(|(s, v)| *s += v);
                }
                for (y, out) in to.chunks_exact_mut(n).enumerate() {
                    if y + radius < h {
                        let row = &from[(y + radius) * n..][..n];
                        sums.iter_mut().zip(row).for_each(|(s, v)| *s += v);
                    }
                    if y > radius {
                        let row = &from[(y - radius - 1) * n..][..n];
                        sums.iter_mut().zip(row).for_each(|(s, v)| *s -= v);
                    }
                    let part = by((y + radius + 1).min(h) - y.saturating_sub(radius));
                    out.iter_mut().zip(&sums).for_each(|(d, s)| *d = mean(*s, part));
                }
                std::mem::swap(&mut from, &mut to);
            }
            for (y, row) in from.chunks_exact(n).enumerate() {
                cells(y).iter_mut().zip(row.chunks_exact(4)).for_each(|(d, v)| *d = close([v[0], v[1], v[2], 0]));
            }
        });
    }
    fn transpose_blur(src: &[u32], dst: &mut [u32], w: usize, h: usize, radius: usize, blend: f32) {
        for (y, row) in src.chunks_exact(w).enumerate() {
            // Three separate 20-bit lanes leave space for sums of 257 bytes.
            let channels = |v: u32| {
                let v = v as u64;
                (v & 255) | ((v & 0xff00) << 12) | ((v & 0xff0000) << 24)
            };
            let mut sums = 0u64;
            let mut end = 0;
            for x in 0..w {
                if x > radius {
                    sums -= channels(row[x - radius - 1]);
                }
                while end < w && end <= x + radius {
                    sums += channels(row[end]);
                    end += 1;
                }
                let count = (end - x.saturating_sub(radius)) as u64;
                let avg = |shift: u32| ((((sums >> shift) & 0xfffff) + count / 2) / count) as u32;
                let rgb = avg(0) | (avg(20) << 8) | (avg(40) << 16);
                let d = &mut dst[x * h + y];
                *d = if blend < 1. { mix(*d, rgb, blend) } else { rgb };
            }
        }
    }
}
// Optical offsets are continuous. Integer lookup causes stair steps in
// refracted lines, especially on the curved part of a lens.
fn bilinear(data: &[u32], w: usize, h: usize, x: f32, y: f32) -> u32 {
    let x = (x - 0.5).clamp(0., (w - 1) as f32);
    let y = (y - 0.5).clamp(0., (h - 1) as f32);
    let (i, j) = (x as usize, y as usize);
    let a = data[j * w + i];
    if x == i as f32 && y == j as f32 {
        return a;
    }
    let row = |k: usize| {
        mix(
            data[k * w + i],
            data[k * w + (i + 1).min(w - 1)],
            x - i as f32,
        )
    };
    mix(row(j), row((j + 1).min(h - 1)), y - j as f32)
}
unsafe extern "C" fn filtered_backdrop(ctx: *mut c_void, x: f32, y: f32) -> u32 {
    let p = unsafe { &*ctx.cast::<Patch>() };
    bilinear(&p.pixels, p.w, p.h, x - p.x as f32, y - p.y as f32) & 0xffffff
}
unsafe extern "C" fn backdrop(ctx: *mut c_void, x: f32, y: f32) -> u32 {
    let f = unsafe { &*ctx.cast::<Frame>() };
    bilinear(&f.pixels, f.width, f.height, x, y) & 0xffffff
}
/// A pane of the older materials, in backing pixels.
#[derive(PartialEq)]
struct Film {
    r: Rect,
    clip: Rect,
    material: i32,
    alloy: i32,
    radius: i32,
    blur: f32,
    tint: u32,
    opacity: i32,
    refraction: i32,
    pointer_light: bool,
    dark: bool,
    light: [f32; 3],
    noise: f32,
}
impl Frame {
    pub(super) fn glass(
        &mut self,
        r: Rect,
        clip: Rect,
        el: &Element,
        ev: &Eval,
        pointer: Option<(f32, f32)>,
        dark: bool,
    ) -> Result<(), String> {
        if r.w < 1. || r.h < 1. || r.intersection(clip).w == 0. || r.intersection(clip).h == 0. {
            return Ok(());
        }
        self.settle(r.intersection(clip));
        let cover = r.intersection(clip);
        let light = pointer.filter(|&(x, y)| r.contains(x, y)).map(|(x, y)| ((x - r.x) / r.w, (y - r.y) / r.h));
        let k = self.scale;
        let (r, clip) = (self.px(r), self.px(clip));
        let effect = ev.text(el, "effect");
        let material = match effect.as_str() {
            "metal" | "liquid-metal" => 2,
            "portable-vibrancy" | "vibrancy" | "vibrancy-hud" | "vibrancy-sidebar" => 3,
            "" | "liquid" | "liquid-glass" | "frost" | "acrylic" => 1,
            _ => return Err(format!("unsupported material {effect}")),
        };
        let alloy = match &*keyword(el, "metalPreset") {
            "gold" => 1,
            "gunmetal" => 2,
            "rose" => 3,
            _ => 0,
        };
        let byte = |v: f32| (v.clamp(0., 1.) * 255.).round() as i32;
        let mut tint = color(el, "tint").unwrap_or(0);
        let mut opacity = ev.number(el, "tintOpacity", if material == 2 { 1. } else { 0.45 });
        if tint != 0 {
            let solid = ev.number(el, "solid", 0.).clamp(0., 100.) / 100.;
            opacity += (1. - opacity).max(0.) * solid;
        }
        if effect == "vibrancy-hud" {
            tint = mix(tint, 0xff11172a, 0.8);
            opacity += 0.25;
        }
        let frost = matches!(effect.as_str(), "acrylic" | "frost");
        let blur = ev.number(el, "blur", 8.).clamp(0., 128.) * k;
        let film = Film {
            r,
            clip,
            material,
            alloy,
            radius: (ev.number(el, "radius", 0.).clamp(0., 512.) * k * 16.) as i32,
            blur,
            tint,
            opacity: byte(opacity),
            refraction: if frost { 0 } else { byte(ev.number(el, "refraction", 0.45)) },
            pointer_light: flag(el, "pointerLight"),
            dark,
            light: light.map_or([0.; 3], |(u, v)| [u, v, ev.number(el, "lightStrength", 1.).clamp(0., 1.)]),
            noise: ev.number(el, "noise", 0.).clamp(0., 1.) + if frost { 0.1 } else { 0. },
        };
        let blurs = material == 1 && blur > 2. * k;
        // The sampler of the thin panes looks a little past the pane.
        let reads = Patch::reach(self, if blurs { r } else { r.inset(-48. * k) }, blur);
        // What it does not blur it still tints and bends.
        if !blurs {
            self.sink(cover);
        }
        let occludes = blurs && (flag(el, "occlude") || self.labelled(cover));
        let behind = if occludes { self.behind(Patch::reach(self, r, blur)) } else { Vec::new() };
        let slot = self.metal_index;
        self.metal_index += usize::from(material == 2 && slot < 32);
        let act = Act::Film { film: Box::new(film), behind: behind.clone(), slot };
        let answer = self.emit(act, r.intersection(clip), Some((reads, 1e5)))?;
        if self.printed(&behind, answer) {
            self.occlude(cover);
        }
        Ok(())
    }
    fn film_run(&mut self, film: &Film, behind: &[Label]) -> Result<bool, String> {
        let &Film { r, clip, material, blur, noise, .. } = film;
        let patch = (material == 1 && blur > 2. * self.scale).then(|| Patch::filtered(self, r, blur, behind));
        let c = ffi::UINativeControl {
            kind: ffi::UI_NATIVE_MATERIAL_REGION.0 as i32,
            value: material,
            minimum: film.radius,
            maximum: if patch.is_some() { 0 } else { (blur * 16.) as i32 },
            textColor: film.tint,
            fontSize: film.opacity,
            imageFit: film.alloy,
            italic: film.refraction,
            bold: i32::from(film.pointer_light),
            ..Default::default()
        };
        let view = ffi::UINativeView {
            flags: if film.dark { 2 } else { 0 },
            ..Default::default()
        };
        let [u, v, strength] = film.light;
        let light = Light { u, v, strength };
        // Cache metal only. A glass tile samples the current backing pixels.
        let retained = material == 2 && self.metal_index < 32;
        let mut cache = if retained {
            if self.metal_index == self.metals.len() {
                self.metals.push(Cache::default());
            }
            self.metal_index += 1;
            std::mem::take(&mut self.metals[self.metal_index - 1])
        } else {
            Cache::default()
        };
        // The callback borrows only the immutable pre-tile frame synchronously.
        let ok = unsafe {
            mocida_native_region_tile(
                &mut cache,
                &c,
                &view,
                r.x,
                r.y,
                r.w,
                r.h,
                1.,
                0,
                light,
                if patch.is_some() {
                    filtered_backdrop
                } else {
                    backdrop
                },
                match &patch {
                    Some(p) => (p as *const Patch).cast_mut().cast(),
                    None => (self as *const Self).cast_mut().cast(),
                },
                1,
            )
        };
        if ok == 0 || cache.pixels.is_null() {
            return Err("material rasterization failed".into());
        }
        let (w, h) = (cache.width as usize, cache.height as usize);
        let tile = unsafe { std::slice::from_raw_parts(cache.pixels, w * h) };
        self.raster(r, clip, |x, y, dst| {
            let i = (((x - r.x) * w as f32 / r.w) as usize).min(w - 1);
            let j = (((y - r.y) * h as f32 / r.h) as usize).min(h - 1);
            let px = if w as f32 == r.w && h as f32 == r.h && r.x.fract() == 0. && r.y.fract() == 0.
            {
                tile[j * w + i]
            } else {
                bilinear(
                    tile,
                    w,
                    h,
                    (x - r.x) * w as f32 / r.w,
                    (y - r.y) * h as f32 / r.h,
                )
            };
            if px == 0 {
                return dst;
            }
            let a = px >> 24;
            let mut c = if a == 255 {
                px
            } else {
                (px & 0xffffff) + (mix(dst, 0, a as f32 / 255.) & 0xffffff)
            };
            if noise > 0. {
                let v = ((i + j * w) as u32).wrapping_mul(0x9e3779b9);
                let v = (v ^ (v >> 16)).wrapping_mul(0x85ebca6b);
                let d = ((v ^ (v >> 13)) & 255) as f32 / 255. - 0.5;
                c = mix(
                    c,
                    if d > 0. { 0xffffffff } else { 0xff000000 },
                    noise * d.abs() * 0.42,
                );
            }
            c
        });
        if retained {
            self.metals[self.metal_index - 1] = cache;
        }
        Ok(patch.is_some_and(|p| p.printed))
    }
}

// Bridge registered native painters into the same backing store that the
// glass sampler reads. All callbacks are synchronous, with local coordinates.
struct Sheet<'a> {
    frame: &'a mut Frame,
    area: Rect,
    clip: Rect,
    opacity: f32,
}
impl Frame {
    pub(super) fn canvas(
        &mut self,
        el: &Element,
        ev: &Eval,
        area: Rect,
        clip: Rect,
        opacity: f32,
    ) -> Result<(), String> {
        unsafe extern "C" fn rect(
            ctx: *mut c_void,
            x: f32,
            y: f32,
            w: f32,
            h: f32,
            color: u32,
        ) -> i32 {
            let s = unsafe { &mut *ctx.cast::<Sheet>() };
            s.frame.shape(
                Rect::new(s.area.x + x, s.area.y + y, w, h),
                s.clip,
                &Ink::flat(alpha(color.rotate_right(8), s.opacity), 0.),
            );
            1
        }
        unsafe extern "C" fn circle(ctx: *mut c_void, x: f32, y: f32, r: f32, color: u32) -> i32 {
            let s = unsafe { &mut *ctx.cast::<Sheet>() };
            s.frame.shape(
                Rect::new(s.area.x + x - r, s.area.y + y - r, r * 2., r * 2.),
                s.clip,
                &Ink::flat(alpha(color.rotate_right(8), s.opacity), r),
            );
            1
        }
        unsafe extern "C" fn polygon(
            ctx: *mut c_void,
            p: *const ffi::UICanvasPoint,
            n: usize,
            c: u32,
        ) -> i32 {
            if n < 3 || n > 65535 || p.is_null() {
                return 0;
            }
            let s = unsafe { &mut *ctx.cast::<Sheet>() };
            let points = unsafe { std::slice::from_raw_parts(p, n) };
            let mut xs = Vec::new();
            for row in s.clip.y.floor() as i32..(s.clip.y + s.clip.h).ceil() as i32 {
                let y = row as f32 + 0.5 - s.area.y;
                xs.clear();
                let mut last = &points[n - 1];
                for v in points {
                    if (v.y > y) != (last.y > y) {
                        xs.push(s.area.x + v.x + (last.x - v.x) * (y - v.y) / (last.y - v.y));
                    }
                    last = v;
                }
                xs.sort_unstable_by(f32::total_cmp);
                for pair in xs.chunks_exact(2) {
                    s.frame.shape(
                        Rect::new(pair[0], row as f32, pair[1] - pair[0], 1.),
                        s.clip,
                        &Ink::flat(alpha(c.rotate_right(8), s.opacity), 0.),
                    );
                }
            }
            1
        }
        unsafe extern "C" fn text(
            ctx: *mut c_void,
            line: *const c_char,
            _font: *const c_char,
            size: f32,
            x: f32,
            y: f32,
            c: u32,
        ) -> i32 {
            let s = unsafe { &mut *ctx.cast::<Sheet>() };
            if line.is_null() {
                return 0;
            }
            let text = unsafe { CStr::from_ptr(line) }
                .to_string_lossy()
                .into_owned();
            let (x, y) = (x + s.area.x, y + s.area.y);
            if s.clip.contains(x, y) && y + size <= s.clip.y + s.clip.h {
                s.frame.labels.push(Label {
                    rich: None,
                    text,
                    x,
                    y,
                    size,
                    bold: false,
                    font: String::new(),
                    layout: None,
                    color: alpha(c.rotate_right(8), s.opacity),
                });
            }
            1
        }
        unsafe extern "C" fn pixels(ctx: *mut c_void, p: *const u32, w: u32, h: u32) -> i32 {
            if p.is_null() || w == 0 || h == 0 || w > 4096 || h > 4096 {
                return 0;
            }
            let s = unsafe { &mut *ctx.cast::<Sheet>() };
            let data = unsafe { std::slice::from_raw_parts(p, (w * h) as usize) };
            s.frame.blit(
                Rect::new(s.area.x, s.area.y, w as f32, h as f32),
                s.clip,
                data,
                w as usize,
                h as usize,
                s.opacity,
            );
            1
        }
        let mut sheet = Sheet {
            frame: self,
            area,
            clip: area.intersection(clip),
            opacity,
        };
        let ops = ffi::UICanvasPainterOps {
            fillRect: Some(rect),
            fillCircle: Some(circle),
            fillPolygon: Some(polygon),
            drawText: Some(text),
            drawPixels: Some(pixels),
            drawTextBox: None,
        };
        let painter = ffi::UICanvasPainter {
            context: (&mut sheet as *mut Sheet).cast(),
            width: area.w,
            height: area.h,
            ops: &ops,
        };
        canvases::run_composed(el, ev.env, &painter)
    }
}

#[test]
fn glass_grid_matches_bilinear_expansion_pixel_for_pixel() {
    for step in 1usize..=16 {
        for (width, height) in [(1usize, 1usize), (7, 37), (48, 6), (813, 93)] {
            let (w, h) = (width.div_ceil(step), height.div_ceil(step));
            let cells: Vec<u32> = (0..w*h).map(|i| if i % 9 < 4 { 0xffab219f }
                else { (i as u32).wrapping_mul(0x47124d91) }).collect();
            let mut reference = vec![0; width * height];
            let mut actual = reference.clone();
            Patch::expand_grid(&mut actual, width, &cells, w, step);
            let mut line = vec![0; w];
            let axis = |i: usize, n: usize| {
                let pos = ((i as f32 + 0.5) / step as f32 - 0.5).clamp(0., (n - 1) as f32);
                let lo = pos as usize;
                (lo, (lo + 1).min(n - 1), ((pos - lo as f32) * 256.) as u32)
            };
            let columns: Vec<_> = (0..width).map(|x| axis(x, w)).collect();
            for (y, row) in reference.chunks_exact_mut(width).enumerate() {
                let (a, b, t) = axis(y, h);
                for (x, p) in line.iter_mut().enumerate() {
                    *p = blend(cells[a * w + x], cells[b * w + x], t);
                }
                for (p, &(l, r, t)) in row.iter_mut().zip(&columns) {
                    *p = blend(line[l], line[r], t);
                }
            }
            assert_eq!(actual, reference, "step {step}, {width}x{height}");
        }
    }
}

#[test]
fn scroll_blur_handles_partial_cells_and_keeps_uniform_colours() {
    for (w, h) in [(1, 1), (1, 17), (19, 3), (73, 31), (811, 95)] {
        for blur in [6., 12., 24.] {
            let mut patch = Patch {
                x: 0, y: 0, w, h, pixels: vec![0xff23aa51; w * h], printed: false,
            };
            patch.scroll_blur(blur, |p| p);
            assert!(patch.pixels.iter().all(|&c| c == 0x23aa51));
        }
    }
    let mut gradient = Patch {
        x: 0, y: 0, w: 151, h: 45,
        pixels: (0..151 * 45).map(|i| if i % 151 < 75 { 0 } else { 0xffffff }).collect(),
        printed: false,
    };
    let mut tinted = gradient.clone();
    tinted.scroll_blur(12., |_| 0x123456);
    assert!(tinted.pixels.iter().all(|&p| p == 0x123456));
    gradient.scroll_blur(12., |p| p);
    for line in gradient.pixels.chunks_exact(151) {
        assert_eq!((line[0], line[150]), (0, 0xffffff));
        assert!(line[75] > 0 && line[75] < 0xffffff);
        assert!(line.windows(2).all(|p| p[0] <= p[1]));
    }
}

#[cfg(all(test, windows))]
pub(super) mod shown {
    use super::*;
    use std::ffi::c_void;
    #[repr(C)]
    struct Header {
        size: u32,
        width: i32,
        height: i32,
        planes: u16,
        bits: u16,
        rest: [u32; 7],
    }
    #[link(name = "gdi32")]
    extern "system" {
        fn CreateCompatibleDC(dc: *mut c_void) -> *mut c_void;
        fn CreateDIBSection(dc: *mut c_void, info: *const Header, usage: u32, bits: *mut *mut u32, section: *mut c_void, offset: u32) -> *mut c_void;
        fn SelectObject(dc: *mut c_void, object: *mut c_void) -> *mut c_void;
        fn DeleteObject(object: *mut c_void) -> i32;
        fn DeleteDC(dc: *mut c_void) -> i32;
        fn GdiFlush() -> i32;
    }
    extern "C" {
        fn UIWin32Canvas_Create() -> *mut c_void;
        fn UIWin32Canvas_Destroy(canvas: *mut c_void);
        fn UIWin32Canvas_PaintDC(canvas: *mut c_void, dc: *mut c_void, w: i32, h: i32, paint: unsafe extern "C" fn(*const ffi::UICanvasPainter, *mut c_void) -> i32, data: *mut c_void) -> i32;
    }
    unsafe extern "C" fn paint(p: *const ffi::UICanvasPainter, data: *mut c_void) -> i32 {
        i32::from((*data.cast::<Frame>()).paint(&mut CanvasPainter::over(&*p)))
    }
    pub(in crate::native::composed) fn of(frame: &Frame) -> Vec<u32> {
        let (w, h) = (frame.width, frame.height);
        let head = Header { size: 40, width: w as i32, height: -(h as i32), planes: 1, bits: 32, rest: [0; 7] };
        unsafe {
            let dc = CreateCompatibleDC(std::ptr::null_mut());
            let mut bits = std::ptr::null_mut();
            let bitmap = CreateDIBSection(dc, &head, 0, &mut bits, std::ptr::null_mut(), 0);
            assert!(!bitmap.is_null());
            let old = SelectObject(dc, bitmap);
            let canvas = UIWin32Canvas_Create();
            let done = UIWin32Canvas_PaintDC(canvas, dc, w as i32, h as i32, paint, std::ptr::from_ref(frame).cast_mut().cast());
            GdiFlush();
            let pixels = std::slice::from_raw_parts(bits, w * h).to_vec();
            UIWin32Canvas_Destroy(canvas);
            SelectObject(dc, old);
            DeleteObject(bitmap);
            DeleteDC(dc);
            assert!(done != 0, "the frame was not drawn");
            pixels
        }
    }
}

#[test]
fn straight_edges_match_individual_samples() {
    let clip = Rect::new(7., 1., 161., 91.);
    for radius in [0., 5., 15., 19., 35.] {
        for offset in [0., 0.25, 0.75] {
            for width in [0., 1., 2.5] {
                let mut f = Frame::default();
                f.width = 180;
                f.height = 94;
                f.pixels = (0..180 * 94).map(|i| 0xff000000 | i * 157).collect();
                let r = Rect::new(4. + offset, 6. + offset, 170., 70.);
                let mut ink = Ink::flat(0x743682ab, radius);
                if radius == 15. { ink.corners = [4., 15., 4., 15.]; }
                ink.stroke = 0x916dd4ea;
                ink.width = width;
                ink.opacity = 0.78;
                let mut expected = f.pixels.clone();
                for j in 6..77 {
                    for i in 7..168 {
                        let x = i as f32 + 0.5;
                        let y = j as f32 + 0.5;
                        let tail = (x < r.x + r.w * 0.5) == (y < r.y + r.h * 0.5);
                        let sd = distance(r, x, y, if radius == 15. && tail { 4. } else { radius });
                        let edge = (0.5 - sd).clamp(0., 1.);
                        let mut c = ink.fill;
                        if width > 0. && sd >= -width - 0.5 {
                            c = mix(c, ink.stroke | 0xff000000,
                                (ink.stroke >> 24) as f32 / 255. * (0.5 + sd + width).clamp(0., 1.));
                        }
                        let dst = &mut expected[j * 180 + i];
                        *dst = mix(*dst, c, ink.opacity * edge * (c >> 24) as f32 / 255.) | 0xff000000;
                    }
                }
                f.shape_fill(r, clip, &ink);
                assert!(expected == f.pixels, "radius={radius}, offset={offset}, width={width}");
            }
        }
    }
}
