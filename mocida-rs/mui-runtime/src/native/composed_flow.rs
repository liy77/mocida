//! Per-surface water motion. Sample the evolving slope at mesh nodes, then
//! interpolate it across the full-resolution, antialiased reflection.
use super::*;

#[derive(Default, Clone, Copy)]
struct Slope {
    u: f32,
    v: f32,
    lamp: f32,
}
impl Slope {
    #[inline]
    fn lerp(self, b: Self, t: f32) -> Self {
        Self {
            u: self.u + (b.u - self.u) * t,
            v: self.v + (b.v - self.v) * t,
            lamp: self.lamp + (b.lamp - self.lamp) * t,
        }
    }
}

// Hold the static refraction and silhouette apart from the animated normal.
#[derive(Clone, Copy)]
pub(super) struct Facet {
    pub x: u32,
    pub y: u32,
    pub u: f32,
    pub v: f32,
    pub bend: f32,
    pub strength: f32,
}
pub(super) struct Current<'a> {
    grid: Vec<Slope>,
    stride: usize,
    x: usize,
    y: usize,
    shift: u32,
    map: &'a [u32],
    width: usize,
    height: usize,
    iris: f32,
}
impl<'a> Current<'a> {
    pub(super) fn new(
        texture: (&'a [u32], usize, usize),
        area: Rect,
        bounds: Rect,
        m: motion::Response,
        light: f32,
        flow: f32,
        iris: f32,
    ) -> Self {
        let (map, width, height) = texture;
        let size = area.w.min(area.h).max(1.);
        let step = if size < 65. { 4 } else { 8 };
        let (x, y) = (bounds.x.floor() as usize, bounds.y.floor() as usize);
        let stride = (bounds.w.ceil() as usize + 1) / step + 2;
        let rows = (bounds.h.ceil() as usize + 1) / step + 2;
        let mut grid = Vec::with_capacity(rows * stride);
        let (cx, cy) = m
            .cursor
            .unwrap_or((area.x + area.w * 0.5, area.y + area.h * 0.5));
        let tilt = ((cx - area.x) / area.w - 0.5, (cy - area.y) / area.h - 0.5);
        let t = m.phase;
        let energy = m.current * if size < 60. { 0.6 } else { 1. };
        for j in 0..rows {
            for i in 0..stride {
                let px = (x + i * step) as f32 + 0.5;
                let py = (y + j * step) as f32 + 0.5;
                let u = (px - area.x) / area.w;
                let v = (py - area.y) / area.h;
                // Cross-currents with different directions and periods. The
                // harmonics meet exactly when the master phase wraps.
                let a = (5.4 * u + 3.2 * v + t).sin();
                let b = (6.1 * v - 3.3 * u - 1.3 * t).sin();
                let c = (9.7 * u + 4.2 * v + 0.7 * t + 1.5 * b).cos();
                let d = (8.2 * v - 5.6 * u + 1.1 * t + 1.2 * a).sin();
                let mut du = energy * (0.088 * b + 0.038 * c + 0.038 * (0.4 * t + v * 3.).sin());
                let mut dv = energy * (0.105 * a + 0.043 * d + 0.032 * (0.6 * t - u * 3.).cos());
                let (dx, dy) = ((px - cx) / size, (py - cy) / size);
                let near = 1. / (1. + 11. * (dx * dx + dy * dy));
                let swirl = near * (0.79 + 0.55 * m.press + 0.48 * m.wake);
                du += light * (0.61 * tilt.0 + swirl * (dx * 0.86 - dy));
                dv += light * (0.52 * tilt.1 + swirl * (dy * 0.86 + dx));
                // Expanding impulses persist at the original contact points,
                // including after the cursor has left the material.
                for wave in m.trail.iter().filter(|w| w.energy > 0.) {
                    let (qx, qy) = ((px - wave.x) / size, (py - wave.y) / size);
                    let radius = (qx * qx + qy * qy + 0.001).sqrt();
                    let z = radius - 0.81 * wave.age;
                    let power = wave.energy * (1. - wave.age / 1.05).powi(2);
                    let force = 0.086 * power * (z * 24.).sin() / (radius * (1. + 22. * z * z));
                    du += qx * force;
                    dv += qy * force;
                }
                // Pin the silhouette. The reflected horizon can slide past
                // the pointer without folding back across the edge.
                let warp = |u: f32, k: f32| 4. * u * (1. - u) * k / (1. + 2.8 * k.abs());
                grid.push(Slope {
                    u: warp(u, du * flow * size / area.w),
                    v: warp(v, dv * flow * size / area.h),
                    lamp: light * near * (0.16 + 0.2 * m.press) + flow * (du * 0.36 - dv * 0.42),
                });
            }
        }
        Self {
            grid,
            stride,
            x,
            y,
            shift: step.trailing_zeros(),
            map,
            width,
            height,
            iris,
        }
    }
    #[inline]
    pub(super) fn shade(&self, f: Facet, base: u32) -> u32 {
        let (x, y) = (f.x as usize - self.x, f.y as usize - self.y);
        let k = (y >> self.shift) * self.stride + (x >> self.shift);
        let mask = (1usize << self.shift) - 1;
        let inv = if self.shift == 3 { 0.125 } else { 0.25 };
        let tx = (x & mask) as f32 * inv;
        let ty = (y & mask) as f32 * inv;
        let line = |i: usize| self.grid[i].lerp(self.grid[i + 1], tx);
        let s = line(k).lerp(line(k + self.stride), ty);
        let u = f.u + f.bend * s.u;
        let v = f.v + f.bend * s.v;
        let mut c = sample(
            self.map,
            self.width,
            self.height,
            u * self.width as f32,
            v * self.height as f32,
        );
        let value = ((c >> 8) & 255) as f32 / 255.;
        let hue = (u + v * 0.7 + s.lamp).abs();
        let tint = mix(0x96cbff, 0xffc6b4, ((hue - hue.floor()) - 0.5).abs() * 2.);
        let prism = (1. - (2. * value - 1.).abs()) * (0.23 + 0.56 * (1. - f.bend));
        c = mix(c, tint, self.iris * prism);
        c = mix(
            c,
            if s.lamp > 0. { 0xf7fbff } else { 0x100e19 },
            s.lamp.abs(),
        );
        mix(base, c, f.strength) | 0xff000000
    }
    pub(super) fn overlay(&self, facets: &[Facet], width: usize, dst: &mut [u32]) {
        for &f in facets {
            let p = &mut dst[f.y as usize * width + f.x as usize];
            *p = self.shade(f, *p);
        }
    }
}

// Fixed point bilinear interpolation avoids three saturated float-to-integer
// conversions per pixel in WebAssembly. Keep the full subpixel footprint.
#[inline]
fn sample(data: &[u32], w: usize, h: usize, x: f32, y: f32) -> u32 {
    let px = (((x - 0.5) * 256.) as usize).min((w - 1) << 8);
    let py = (((y - 0.5) * 256.) as usize).min((h - 1) << 8);
    let i = px >> 8;
    let j = py >> 8;
    let next = (i + 1).min(w - 1);
    let blend = |a: u32, b: u32, t: u32| {
        let pair = |mask: u32| (((a & mask) * (256 - t) + (b & mask) * t) >> 8) & mask;
        pair(0xff00ff) | pair(0xff00)
    };
    let row = |j: usize| blend(data[j * w + i], data[j * w + next], (px & 255) as u32);
    blend(row(j), row((j + 1).min(h - 1)), (py & 255) as u32)
}
