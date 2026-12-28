//! Liquid Glass over the live desktop, for windows that are see-through (layered or
//! per-pixel alpha). Mocida records where each liquid-glass element of a composed view sits
//! (`regions`); `follow` tracks what is behind the window, and `paint` draws the glass in
//! those regions over it: the body shows the desktop softly blurred, the bezel bends it like a
//! lens with a touch of colour split, and a thin specular rim catches the light.
//!
//! Windows captures each window below with Windows.Graphics.Capture; X11 reads the redirected
//! window pixmaps of the compositor (or the root window while the see-through window is not
//! over the area). The pixels stay in memory for the glass and are never saved, logged or sent.
use std::sync::atomic::AtomicU64;
use std::sync::Mutex;

#[cfg(windows)]
#[path = "desktop_glass_win32.rs"]
mod platform;
#[cfg(target_os = "linux")]
#[path = "desktop_glass_linux.rs"]
mod platform;
pub use platform::{backdrop, capture_rect, follow, stop};
#[cfg(target_os = "linux")]
pub use platform::set_area;

/// The Linux pill presents like the Windows layered pill: the black backing is
/// keyed out and the live desktop is painted under the liquid-glass regions.
#[cfg(target_os = "linux")]
static SEE_THROUGH: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
#[cfg(target_os = "linux")]
static LIGHT_PILL: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
/// Painted on the pill before the Windows-style key, so listening waves sit in the glass.
#[cfg(target_os = "linux")]
static PILL_OVERLAY: Mutex<Option<fn(&mut [u32], i32, i32, f32)>> = Mutex::new(None);

/// The host draws the listening waves here, the same place the Windows pill paints them.
#[cfg(target_os = "linux")]
pub fn set_pill_overlay(paint: Option<fn(&mut [u32], i32, i32, f32)>) {
    if let Ok(mut slot) = PILL_OVERLAY.lock() {
        *slot = paint;
    }
}

/// Turns the see-through pill presentation on or off. `light` selects the light
/// theme key, the same choice the Windows pill makes from `pillTheme`.
#[cfg(target_os = "linux")]
pub fn set_see_through(on: bool, light: bool) {
    SEE_THROUGH.store(on, std::sync::atomic::Ordering::SeqCst);
    LIGHT_PILL.store(light, std::sync::atomic::Ordering::SeqCst);
    unsafe { mocida::sys::UINative_WindowSeeThrough(if on { 1 + i32::from(light) } else { 0 }) };
}

#[cfg(target_os = "linux")]
pub fn see_through() -> bool {
    SEE_THROUGH.load(std::sync::atomic::Ordering::SeqCst)
}

/// Keys the composed pill the way the Windows host does, then draws the desktop glass.
#[cfg(target_os = "linux")]
pub fn present_pill(pixels: &mut [u32], width: i32, height: i32, scale: f32) {
    if !see_through() || width <= 0 || height <= 0 || pixels.len() != (width * height) as usize {
        return;
    }
    let light = LIGHT_PILL.load(std::sync::atomic::Ordering::SeqCst);
    if let Some(overlay) = PILL_OVERLAY.lock().ok().and_then(|slot| *slot) {
        overlay(pixels, width, height, scale);
    }
    let inset = 4. * scale;
    let rad = 26. * scale;
    let (wf, hf) = (width as f32, height as f32);
    for (idx, pixel) in pixels.iter_mut().enumerate() {
        let px = (idx as i32 % width) as f32 + 0.5;
        let py = (idx as i32 / width) as f32 + 0.5;
        let cx = (px - wf * 0.5).abs() - (wf * 0.5 - inset - rad);
        let cy = (py - hf * 0.5).abs() - (hf * 0.5 - inset - rad);
        let dist = cx.max(0.).hypot(cy.max(0.)) + cx.max(cy).min(0.) - rad;
        if dist >= 1. {
            *pixel = 0;
            continue;
        }
        let mask = (0.5 - dist).clamp(0., 1.);
        let (b, g, r) = (*pixel & 0xff, (*pixel >> 8) & 0xff, (*pixel >> 16) & 0xff);
        let peak = r.max(g).max(b);
        if !light {
            let m = |c: u32| ((c as f32 * mask).round() as u32).min(255);
            *pixel = (m(peak) << 24) | (m(r) << 16) | (m(g) << 8) | m(b);
            continue;
        }
        let alpha = if peak <= 2 {
            0
        } else if peak < 40 {
            (peak - 2) * 70 / 38
        } else if peak < 110 {
            70 + (peak - 40) * 90 / 70
        } else {
            160 + (peak - 110) * 95 / 145
        };
        let alpha = ((alpha as f32 * mask).round() as u32).min(255);
        let scaled = |c: u32| (c * alpha + 127) / 255;
        *pixel = (alpha << 24) | (scaled(r) << 16) | (scaled(g) << 8) | scaled(b);
    }
    if let Some(mut back) = backdrop() {
        if back.width != width || back.height != height {
            if back.width <= 0 || back.height <= 0 || back.pixels.len() != (back.width * back.height) as usize {
                return;
            }
            let mut scaled = vec![0u32; (width * height) as usize];
            for y in 0..height {
                let sy = (y * back.height / height).min(back.height - 1);
                for x in 0..width {
                    let sx = (x * back.width / width).min(back.width - 1);
                    scaled[(y * width + x) as usize] = back.pixels[(sy * back.width + sx) as usize];
                }
            }
            back.pixels = scaled;
            back.width = width;
            back.height = height;
        }
        make_legible(&mut back.pixels, light);
        paint_composed(pixels, &back, &regions(), scale);
        return;
    }
    // No picture of the desktop (yet): a plain fill under the text instead of a hole.
    let base: [f32; 3] = if light { [238., 240., 246.] } else { [26., 28., 36.] };
    for (idx, pixel) in pixels.iter_mut().enumerate() {
        let px = (idx as i32 % width) as f32 + 0.5;
        let py = (idx as i32 / width) as f32 + 0.5;
        let cx = (px - wf * 0.5).abs() - (wf * 0.5 - inset - rad);
        let cy = (py - hf * 0.5).abs() - (hf * 0.5 - inset - rad);
        let mask = (0.5 - (cx.max(0.).hypot(cy.max(0.)) + cx.max(cy).min(0.) - rad)).clamp(0., 1.);
        if mask <= 0. {
            continue;
        }
        let over = (*pixel >> 24) as f32 / 255.;
        let mix = |shift: u32, c: f32| ((((*pixel >> shift) & 0xff) as f32 + c * (mask - over).max(0.)).round() as u32).min(255) << shift;
        *pixel = ((mask * 255.).round() as u32) << 24 | mix(16, base[0]) | mix(8, base[1]) | mix(0, base[2]);
    }
}

/// A liquid-glass element of the last composed frame, in logical pixels.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Region {
    pub x: f32,
    pub y: f32,
    pub width: f32,
    pub height: f32,
    pub radius: f32,
}

static REGIONS: Mutex<Vec<Region>> = Mutex::new(Vec::new());

pub(super) fn publish(regions: Vec<Region>) {
    if let Ok(mut slot) = REGIONS.lock() {
        *slot = regions;
    }
}

/// Where the last composed frame drew liquid glass.
pub fn regions() -> Vec<Region> {
    REGIONS.lock().map(|r| r.clone()).unwrap_or_default()
}

/// What is behind the window, in its client pixels (0x00RRGGBB).
#[derive(Clone)]
pub struct Backdrop {
    pub pixels: Vec<u32>,
    pub width: i32,
    pub height: i32,
    /// Changes whenever the picture does.
    pub generation: u64,
}

static GENERATION: AtomicU64 = AtomicU64::new(0);

static BEHIND_LIGHT: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// Whether what is behind the see-through window is light; `None` while nothing is followed.
/// The two thresholds keep a middling background from flickering between answers.
pub fn behind_is_light() -> Option<bool> {
    use std::sync::atomic::Ordering;
    let back = backdrop()?;
    let (mut sum, mut count) = (0u64, 0u64);
    for p in back.pixels.iter().step_by(61) {
        let [_, r, g, b] = p.to_be_bytes().map(u64::from);
        sum += (299 * r + 587 * g + 114 * b) / 1000;
        count += 1;
    }
    match sum.checked_div(count)? {
        mean if mean > 165 => BEHIND_LIGHT.store(true, Ordering::Relaxed),
        mean if mean < 135 => BEHIND_LIGHT.store(false, Ordering::Relaxed),
        _ => {}
    }
    Some(BEHIND_LIGHT.load(Ordering::Relaxed))
}

/// Holds back the parts of the desktop that are as light (or as dark) as the text over them:
/// one ink has to read over a picture that is dark at one end and white at the other.
pub fn make_legible(pixels: &mut [u32], dark_ink: bool) {
    for p in pixels {
        let [_, r, g, b] = p.to_be_bytes().map(|c| c as f32);
        let light = 0.299 * r + 0.587 * g + 0.114 * b;
        let (toward, much) = if dark_ink {
            if light >= 165. {
                continue;
            }
            (255., 1. - (255. - (165. - (165. - light) * 0.2)) / (255. - light))
        } else {
            if light <= 96. {
                continue;
            }
            (0., 1. - (96. + (light - 96.) * 0.2) / light)
        };
        let c = |v: f32| (v + (toward - v) * much).round().clamp(0., 255.) as u32;
        *p = (*p & 0xff00_0000) | c(r) << 16 | c(g) << 8 | c(b);
    }
}

/// Draws Liquid Glass inside any signed-distance shape `sdf(x, y) <= 0` (in physical pixels,
/// negative inside) over `back`, under `layer` (premultiplied BGRA). Supports custom shapes
/// such as speech balloons with pointer arrows.
pub fn paint_shape(
    layer: &mut [u32],
    back: &Backdrop,
    scale: f32,
    bezel_px: f32,
    sdf: impl Fn(f32, f32) -> f32,
) {
    let (w, h) = (back.width, back.height);
    if w <= 0 || h <= 0 || layer.len() != (w * h) as usize || back.pixels.len() != layer.len() {
        return;
    }
    let (wu, hu) = (w as usize, h as usize);
    let blurred = soft_blur(&back.pixels, wu, hu, (2.5 * scale).round() as usize);
    let sample = |x: f32, y: f32| -> [f32; 3] {
        let x = x.clamp(0., (w - 1) as f32);
        let y = y.clamp(0., (h - 1) as f32);
        let (x0, y0) = (x.floor() as usize, y.floor() as usize);
        let (x1, y1) = ((x0 + 1).min(wu - 1), (y0 + 1).min(hu - 1));
        let (fx, fy) = (x - x0 as f32, y - y0 as f32);
        let p = |xx: usize, yy: usize| blurred[yy * wu + xx];
        let (a, b, c, d) = (p(x0, y0), p(x1, y0), p(x0, y1), p(x1, y1));
        let mut out = [0f32; 3];
        for k in 0..3 {
            let top = a[k] + (b[k] - a[k]) * fx;
            let bottom = c[k] + (d[k] - c[k]) * fx;
            out[k] = top + (bottom - top) * fy;
        }
        out
    };
    let (lx, ly) = (-std::f32::consts::FRAC_1_SQRT_2, -std::f32::consts::FRAC_1_SQRT_2);
    let bezel = bezel_px.max(4. * scale);
    let bend = bezel * 1.1;
    let rim = 1.3 * scale;
    for y in 0..h {
        for x in 0..w {
            let (fx, fy) = (x as f32 + 0.5, y as f32 + 0.5);
            let d = sdf(fx, fy);
            let cover = (0.5 - d).clamp(0., 1.);
            if cover <= 0. {
                continue;
            }
            let gx = sdf(fx + 0.5, fy) - sdf(fx - 0.5, fy);
            let gy = sdf(fx, fy + 0.5) - sdf(fx, fy - 0.5);
            let gl = (gx * gx + gy * gy).sqrt().max(1e-4);
            let (nx, ny) = (gx / gl, gy / gl);
            let depth = -d;
            let t = (depth / bezel).clamp(0., 1.);
            let slope = 1. - (1. - (1. - t) * (1. - t)).sqrt();
            let shift = bend * slope;
            let red = sample(fx - nx * shift * 1.18, fy - ny * shift * 1.18)[0];
            let mid = sample(fx - nx * shift, fy - ny * shift);
            let blue = sample(fx - nx * shift * 0.82, fy - ny * shift * 0.82)[2];
            let mut rgb = [red, mid[1], blue];
            let grey = rgb[0] * 0.299 + rgb[1] * 0.587 + rgb[2] * 0.114;
            for v in rgb.iter_mut() {
                *v = (grey + (*v - grey) * 1.25) * 0.94 + 12.;
            }
            let facing = (nx * lx + ny * ly).abs();
            let edge = (1. - depth / rim).clamp(0., 1.);
            let glow = (1. - t) * 0.10 * (-ny).max(0.);
            let shine = edge * (0.22 + 0.6 * facing * facing) + glow + slope * 0.08 * facing;
            for v in rgb.iter_mut() {
                *v = *v + (255. - *v) * shine.min(1.);
            }
            let i = y as usize * wu + x as usize;
            let top = layer[i];
            let ta = ((top >> 24) & 0xff) as f32 / 255.;
            let inv = (1. - ta) * cover;
            let mix = |shift_bits: u32, idx: usize| {
                let fg = ((top >> shift_bits) & 0xff) as f32;
                ((fg + rgb[idx] * inv).round().clamp(0., 255.) as u32) << shift_bits
            };
            let a = ((ta + (1. - ta) * cover) * 255.).round().clamp(0., 255.) as u32;
            layer[i] = (a << 24) | mix(16, 0) | mix(8, 1) | mix(0, 2);
        }
    }
}

/// Three box passes, close to a Gaussian of about `radius` pixels.
pub(super) fn soft_blur(src: &[u32], w: usize, h: usize, radius: usize) -> Vec<[f32; 3]> {
    let mut a: Vec<[f32; 3]> = src
        .iter()
        .map(|&p| [((p >> 16) & 0xff) as f32, ((p >> 8) & 0xff) as f32, (p & 0xff) as f32])
        .collect();
    let mut b = vec![[0.0; 3]; a.len()];
    let r = radius.max(1);
    let pass = |from: &[[f32; 3]], to: &mut [[f32; 3]], len: usize, lines: usize, step: usize, stride: usize| {
        let inv = 1. / (2 * r + 1) as f32;
        for line in 0..lines {
            let at = |i: isize| from[line * stride + (i.clamp(0, len as isize - 1) as usize) * step];
            let mut sum = [0f32; 3];
            for i in -(r as isize)..=(r as isize) {
                let p = at(i);
                sum = [sum[0] + p[0], sum[1] + p[1], sum[2] + p[2]];
            }
            for i in 0..len {
                to[line * stride + i * step] = [sum[0] * inv, sum[1] * inv, sum[2] * inv];
                let (add, sub) = (at(i as isize + r as isize + 1), at(i as isize - r as isize));
                sum = [sum[0] + add[0] - sub[0], sum[1] + add[1] - sub[1], sum[2] + add[2] - sub[2]];
            }
        }
    };
    for _ in 0..3 {
        pass(&a, &mut b, w, h, 1, w);
        pass(&b, &mut a, h, w, w, 1);
    }
    a
}

/// Draws Liquid Glass in `regions` (logical pixels, `scale` physical pixels each) over `back`,
/// under `layer`: the window's premultiplied BGRA pixels, as large as `back`, which stay on
/// top of the glass.
pub fn paint(layer: &mut [u32], back: &Backdrop, regions: &[Region], scale: f32) {
    paint_regions(layer, back, regions, scale, false);
}

/// Fill an already lit, premultiplied MUI layer with the refracted desktop.
/// The composed surface supplies its own adaptive veil and specular rim.
pub fn paint_composed(layer: &mut [u32], back: &Backdrop, regions: &[Region], scale: f32) {
    paint_regions(layer, back, regions, scale, true);
}

fn paint_regions(layer: &mut [u32], back: &Backdrop, regions: &[Region], scale: f32, composed: bool) {
    let (w, h) = (back.width, back.height);
    if regions.is_empty() || w <= 0 || h <= 0 || layer.len() != (w * h) as usize || back.pixels.len() != layer.len() {
        return;
    }
    let pixels = layer;
    let (wu, hu) = (w as usize, h as usize);
    thread_local! {
        static BLURRED: std::cell::RefCell<Option<((u64, usize, usize, usize), std::rc::Rc<Vec<[f32; 3]>>)>> = const { std::cell::RefCell::new(None) };
    }
    let blurred = BLURRED.with(|cache| {
        let mut cache = cache.borrow_mut();
        let radius = ((2.5 * scale).round() as usize).max(1);
        let key = (back.generation, wu, hu, radius);
        if let Some((old, pixels)) = cache.as_ref() {
            if *old == key {
                return std::rc::Rc::clone(pixels);
            }
        }
        let pixels = std::rc::Rc::new(soft_blur(&back.pixels, wu, hu, radius));
        *cache = Some((key, std::rc::Rc::clone(&pixels)));
        pixels
    });
    let sample = |x: f32, y: f32| -> [f32; 3] {
        let x = x.clamp(0., (w - 1) as f32);
        let y = y.clamp(0., (h - 1) as f32);
        let (x0, y0) = (x.floor() as usize, y.floor() as usize);
        let (x1, y1) = ((x0 + 1).min(wu - 1), (y0 + 1).min(hu - 1));
        let (fx, fy) = (x - x0 as f32, y - y0 as f32);
        let p = |xx: usize, yy: usize| blurred[yy * wu + xx];
        let (a, b, c, d) = (p(x0, y0), p(x1, y0), p(x0, y1), p(x1, y1));
        let mut out = [0f32; 3];
        for k in 0..3 {
            let top = a[k] + (b[k] - a[k]) * fx;
            let bottom = c[k] + (d[k] - c[k]) * fx;
            out[k] = top + (bottom - top) * fy;
        }
        out
    };
    let (lx, ly) = (-std::f32::consts::FRAC_1_SQRT_2, -std::f32::consts::FRAC_1_SQRT_2);
    for g in regions {
        let px = |v: f32| (v * scale).round() as i32;
        let (left, top, right, bottom) = (px(g.x), px(g.y), px(g.x + g.width), px(g.y + g.height));
        let (cw, ch) = ((right - left) as f32, (bottom - top) as f32);
        if cw <= 0. || ch <= 0. {
            continue;
        }
        let radius = (g.radius * scale).clamp(0., cw.min(ch) * 0.5);
        let (cx, cy) = (left as f32 + cw * 0.5, top as f32 + ch * 0.5);
        let (hx, hy) = (cw * 0.5 - radius, ch * 0.5 - radius);
        let bezel = (radius * 0.95).max(4. * scale);
        let bend = bezel * 1.1;
        let rim = 1.3 * scale;
        for y in top.max(0)..bottom.min(h) {
            for x in left.max(0)..right.min(w) {
                let (px, py) = (x as f32 + 0.5 - cx, y as f32 + 0.5 - cy);
                let (qx, qy) = (px.abs() - hx, py.abs() - hy);
                let outside = (qx.max(0.).powi(2) + qy.max(0.).powi(2)).sqrt();
                let d = outside + qx.max(qy).min(0.) - radius;
                let cover = (0.5 - d).clamp(0., 1.);
                if cover <= 0. {
                    continue;
                }
                let i = y as usize * wu + x as usize;
                let top = pixels[i];
                if top >> 24 == 255 {
                    continue;
                }
                // Outward normal of the rounded box.
                let (nx, ny) = if qx > 0. && qy > 0. {
                    (qx * px.signum() / outside.max(1e-3), qy * py.signum() / outside.max(1e-3))
                } else if qx > qy {
                    (px.signum(), 0.)
                } else {
                    (0., py.signum())
                };
                let depth = -d;
                let t = (depth / bezel).clamp(0., 1.);
                // A circular bezel profile: the bend grows steeply towards the edge.
                let slope = 1. - (1. - (1. - t) * (1. - t)).sqrt();
                let shift = bend * slope;
                let mut rgb = if composed && shift == 0. {
                    blurred[i]
                } else {
                    let offset = if composed { 0. } else { 0.5 };
                    let (sx, sy) = (x as f32 + offset, y as f32 + offset);
                    let red = sample(sx - nx * shift * 1.18, sy - ny * shift * 1.18)[0];
                    let mid = sample(sx - nx * shift, sy - ny * shift);
                    let blue = sample(sx - nx * shift * 0.82, sy - ny * shift * 0.82)[2];
                    [red, mid[1], blue]
                };
                if !composed {
                    let grey = rgb[0] * 0.299 + rgb[1] * 0.587 + rgb[2] * 0.114;
                    let facing = (nx * lx + ny * ly).abs();
                    let edge = (1. - depth / rim).clamp(0., 1.);
                    let glow = (1. - t) * 0.10 * (-ny).max(0.);
                    let shine = edge * (0.22 + 0.6 * facing * facing) + glow + slope * 0.08 * facing;
                    for v in rgb.iter_mut() {
                        *v = (grey + (*v - grey) * 1.25) * 0.94 + 12.;
                        *v = *v + (255. - *v) * shine.min(1.);
                    }
                }
                let ta = ((top >> 24) & 0xff) as f32 / 255.;
                let keep = cover * (1. - ta);
                let mix = |k: u32, v: f32| -> u32 {
                    let fg = ((top >> k) & 0xff) as f32;
                    (fg + v.clamp(0., 255.) * keep).round().min(255.) as u32
                };
                let alpha = ((ta + keep) * 255.).round().min(255.) as u32;
                pixels[i] = (alpha << 24) | (mix(16, rgb[0]) << 16) | (mix(8, rgb[1]) << 8) | mix(0, rgb[2]);
            }
        }
    }
}

#[test]
fn composed_desktop_preserves_the_existing_rim_and_opaque_ink() {
    let back = Backdrop { pixels: vec![0x151515; 64 * 32], width: 64, height: 32, generation: 101 };
    let pill = Region { x: 0., y: 0., width: 64., height: 32., radius: 16. };
    let mut layer = vec![0x22222222; back.pixels.len()];
    layer[32] = 0x50505050;
    layer[16 * 64 + 32] = 0xff010203;
    paint_composed(&mut layer, &back, &[pill], 1.);
    assert_eq!(layer[0], 0x22222222);
    assert_eq!(layer[32], 0xff5e5e5e);
    assert_eq!(layer[16 * 64 + 31], 0xff343434);
    assert_eq!(layer[16 * 64 + 32], 0xff010203);
}


