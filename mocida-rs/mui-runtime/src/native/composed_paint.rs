//! Raster backing for authored decorations. Coordinates are logical pixels.
//! Text uses the platform shaper and lives above the bitmap.
use super::*;
#[path = "composed_glass.rs"]
mod liquid;
pub(super) use liquid::Contour;
#[derive(Default)]
pub(in crate::native) struct Frame {
    pub(super) width: usize,
    pub(super) height: usize,
    pub(super) pixels: Vec<u32>,
    pub(super) labels: Vec<Label>,
    pub(super) masks: Vec<(Rect, f32)>,
    // Unchanged metal poses reuse their resolved pixels.
    // Keep their tiles across frames, with the C cache validating all optics.
    metals: Vec<Cache>,
    metal_index: usize,
    resolves: HashMap<usize, liquid::Resolved>,
    gradients: Vec<Gradient>,
    gradient_index: usize,
}
pub(super) struct Label {
    pub text: String,
    pub x: f32,
    pub y: f32,
    pub size: f32,
    pub color: u32,
    pub bold: bool,
    pub layout: Option<(Rect, Rect, i32)>,
}
pub(super) fn alpha(c: u32, k: f32) -> u32 {
    c & 0xffffff | ((((c >> 24) as f32 * k.clamp(0., 1.)).round() as u32) << 24)
}
pub(super) fn mix(a: u32, b: u32, t: f32) -> u32 {
    let t = (t.clamp(0., 1.) * 256.) as u32;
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
    pub blur: f32,
    pub screen: bool,
    pub sheen: f32,
    pub reflection: f32,
    pub opacity: f32,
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
            direction: keyword(el, "gradientDir"),
            corners: ["radiusTL", "radiusTR", "radiusBR", "radiusBL"].map(|k| lit(el, k, r)),
            stroke: color(el, "borderColor").unwrap_or(0),
            width: lit(el, "borderWidth", 0.),
            dashed: keyword(el, "borderStyle") == "dashed",
            blur: lit(el, "filterBlur", 0.).clamp(0., 128.),
            screen: keyword(el, "blendMode") == "screen",
            sheen: lit(el, "sheen", if flag(el, "sheen") { 0.38 } else { 0. }),
            reflection: 0.,
            opacity,
        }
    }
}
impl Frame {
    pub(super) fn clear(&mut self, w: usize, h: usize, bg: u32) -> Result<(), String> {
        if w == 0 || h == 0 || w.saturating_mul(h) > 16_777_216 {
            return Err("invalid composition size".into());
        }
        self.width = w;
        self.height = h;
        self.pixels.resize(w * h, bg);
        self.pixels.fill(bg);
        self.metal_index = 0;
        self.gradient_index = 0;
        self.masks.clear();
        self.labels.clear();
        Ok(())
    }
    pub(in crate::native) fn paint(&self, p: &mut CanvasPainter<'_>) -> bool {
        p.pixels(&self.pixels, self.width as u32, self.height as u32)
            && self.labels.iter().all(|l| {
                let font = if l.bold {
                    "Segoe UI Semibold"
                } else {
                    "Segoe UI"
                };
                if let Some((r, clip, align)) = l.layout {
                    if let Some(ok) = p.draw_text_box(
                        &l.text,
                        font,
                        l.size,
                        [r.x, r.y, r.w, r.h, clip.x, clip.y, clip.w, clip.h],
                        align,
                        l.color.rotate_left(8),
                    ) {
                        return ok;
                    }
                }
                p.draw_text(&l.text, font, l.size, l.x, l.y, l.color.rotate_left(8))
            })
    }
    #[cfg(feature = "webgpu")]
    pub(in crate::native) fn packet(&self) -> serde_json::Value {
        use serde_json::json;
        let labels: Vec<_> = self
            .labels
            .iter()
            .map(|l| match l.layout {
                Some((r, c, a)) => json!([
                    l.text, r.x, r.y, l.size, l.color, l.bold, r.w, r.h, a, c.x, c.y, c.w, c.h
                ]),
                None => json!([l.text, l.x, l.y, l.size, l.color, l.bold]),
            })
            .collect();
        json!({"frame":{"width":self.width,"height":self.height,"pixels":self.pixels.as_ptr() as usize,"labels":labels}})
    }
    fn raster(&mut self, r: Rect, clip: Rect, mut sample: impl FnMut(f32, f32, u32) -> u32) {
        let area = clip.intersection(r);
        for j in area.y.floor() as usize..((area.y + area.h).ceil() as usize).min(self.height) {
            for i in area.x.floor() as usize..((area.x + area.w).ceil() as usize).min(self.width) {
                let (x, y) = (i as f32 + 0.5, j as f32 + 0.5);
                let mut coverage = 1f32;
                for &(bounds, radius) in &self.masks {
                    coverage = coverage.min((0.5 - distance(bounds, x, y, radius)).max(0.));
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
        self.raster(r, clip, |x, y, dst| {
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
        });
    }
    pub(super) fn shape(&mut self, r: Rect, clip: Rect, ink: &Ink) {
        if r.w <= 0.
            || r.h <= 0.
            || ink.opacity <= 0.
            || ink.fill == 0 && ink.stroke == 0 && ink.sheen == 0.
        {
            return;
        }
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
            && self.masks.is_empty()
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
        let cache = if self.masks.is_empty()
            && ink.end.is_some()
            && ink.blur == 0.
            && visible.w > 0.
            && visible.h > 0.
            && (6000.0..=350000.0).contains(&(visible.w * visible.h))
            && self.gradient_index < 8
        {
            let i = self.gradient_index;
            self.gradient_index += 1;
            let input = Patch::capture(self, visible, 0.);
            if let Some(saved) = self.gradients.get(i) {
                if saved.rect == r
                    && saved.clip == clip
                    && saved.ink == *ink
                    && saved.input.w == input.w
                    && saved.input.h == input.h
                    && saved.input.x == input.x
                    && saved.input.y == input.y
                    && saved.input.pixels == input.pixels
                {
                    for (j, row) in saved.output.pixels.chunks_exact(input.w).enumerate() {
                        let off = (input.y + j) * self.width + input.x;
                        self.pixels[off..off + input.w].copy_from_slice(row);
                    }
                    return;
                }
            }
            Some((i, input))
        } else {
            None
        };
        let radii = ink.corners.map(|v| v.clamp(0., r.w.min(r.h) * 0.5));
        self.raster(r.inset(-ink.blur), clip, |x, y, dst| {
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
                return dst;
            }
            let mut c = ink.fill;
            if let Some(end) = ink.end {
                let t = match ink.direction.as_str() {
                    "horizontal" => u,
                    "diagonal" => (u + v) * 0.5,
                    "radial" => ((u - 0.5).powi(2) + (v - 0.5).powi(2)).sqrt() * 2.,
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
            if ink.width > 0.
                && sd >= -ink.width - 0.5
                && (!ink.dashed || ((x + y) / 6.).floor() as i32 % 2 == 0)
            {
                c = mix(
                    c,
                    ink.stroke | 0xff000000,
                    (ink.stroke >> 24) as f32 / 255. * (0.5 + sd + ink.width).clamp(0., 1.),
                );
            }
            let a = opacity * edge * (c >> 24) as f32 / 255.;
            if ink.screen {
                let channel = |s: u32| (255 - ((!c >> s) & 255) * ((!dst >> s) & 255) / 255) << s;
                c = channel(0) | channel(8) | channel(16);
            }
            if a >= 1. {
                c
            } else {
                mix(dst, c, a)
            }
        });
        if let Some((i, input)) = cache {
            let entry = Gradient {
                rect: r,
                clip,
                ink: ink.clone(),
                input,
                output: Patch::capture(self, visible, 0.),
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
    pub(super) fn wallpaper(&mut self, material: i32, dark: bool, cache: &mut Vec<u32>) {
        if material == 0 {
            return;
        }
        if cache.len() != self.pixels.len() {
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
            cache.resize(self.pixels.len(), 0);
            for (i, pixel) in cache.iter_mut().enumerate() {
                *pixel = 0xff000000
                    | unsafe {
                        mocida_native_region_window(
                            (&mut source as *mut WindowSource).cast(),
                            (i % self.width) as f32 + 0.5,
                            (i / self.width) as f32 + 0.5,
                        )
                    };
            }
        }
        self.pixels.copy_from_slice(cache);
    }
}
// Filter only the part of the backing store sampled by this glass region.
// Sliding sums keep the cost independent of the authored blur radius.
struct Patch {
    x: usize,
    y: usize,
    w: usize,
    h: usize,
    pixels: Vec<u32>,
}
impl Patch {
    fn filtered(frame: &Frame, r: Rect, blur: f32) -> Self {
        let mut patch = Self::capture(frame, r, blur);
        patch.blur(blur);
        patch
    }
    fn halo(blur: f32) -> f32 {
        let high = (((1. + 4. * (blur * 0.57).powi(2)).sqrt() - 1.) * 0.5).floor() + 1.;
        high * 3. + 2.
    }
    fn capture(frame: &Frame, r: Rect, blur: f32) -> Self {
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
        let mut pixels = Vec::with_capacity(w * h);
        for j in y..y + h {
            let start = j * frame.width + x;
            pixels.extend_from_slice(&frame.pixels[start..start + w]);
        }
        Self { x, y, w, h, pixels }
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
        let effect = ev.text(el, "effect");
        let material = match effect.as_str() {
            "metal" | "liquid-metal" => 2,
            "portable-vibrancy" | "vibrancy" | "vibrancy-hud" | "vibrancy-sidebar" => 3,
            "" | "liquid" | "liquid-glass" | "frost" | "acrylic" => 1,
            _ => return Err(format!("unsupported material {effect}")),
        };
        let alloy = match keyword(el, "metalPreset").as_str() {
            "gold" => 1,
            "gunmetal" => 2,
            "rose" => 3,
            _ => 0,
        };
        let byte = |v: f32| (v.clamp(0., 1.) * 255.).round() as i32;
        let mut tint = color(el, "tint").unwrap_or(0);
        let mut opacity = ev.number(el, "tintOpacity", if material == 2 { 1. } else { 0.45 });
        if effect == "vibrancy-hud" {
            tint = mix(tint, 0xff11172a, 0.8);
            opacity += 0.25;
        }
        let frost = matches!(effect.as_str(), "acrylic" | "frost");
        let blur = ev.number(el, "blur", 8.).clamp(0., 128.);
        let patch = if material == 1 && blur > 2. {
            Some(Patch::filtered(self, r, blur))
        } else {
            None
        };
        let c = ffi::UINativeControl {
            kind: ffi::UI_NATIVE_MATERIAL_REGION.0 as i32,
            value: material,
            minimum: (ev.number(el, "radius", 0.).clamp(0., 512.) * 16.) as i32,
            maximum: if patch.is_some() {
                0
            } else {
                (blur * 16.) as i32
            },
            textColor: tint,
            fontSize: byte(opacity),
            imageFit: alloy,
            italic: if frost {
                0
            } else {
                byte(ev.number(el, "refraction", 0.45))
            },
            bold: i32::from(flag(el, "pointerLight")),
            ..Default::default()
        };
        let view = ffi::UINativeView {
            flags: if dark { 2 } else { 0 },
            ..Default::default()
        };
        let light = pointer
            .filter(|&(x, y)| r.contains(x, y))
            .map(|(x, y)| Light {
                u: (x - r.x) / r.w,
                v: (y - r.y) / r.h,
                strength: ev.number(el, "lightStrength", 1.).clamp(0., 1.),
            })
            .unwrap_or_default();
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
        let noise = ev.number(el, "noise", 0.).clamp(0., 1.) + if frost { 0.1 } else { 0. };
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
        Ok(())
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
                    text,
                    x,
                    y,
                    size,
                    bold: false,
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
