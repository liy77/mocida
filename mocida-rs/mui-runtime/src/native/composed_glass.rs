//! Liquid Glass for composed views. A group has one optical surface, one
//! source patch and one shadow, including while its components merge.
use super::*;
#[path = "composed_flow.rs"]
mod flow;
use flow::{Current, Facet};

#[derive(Clone, Copy, PartialEq)]
pub(in crate::native::composed) struct Contour {
    pub r: Rect,
    pub radius: f32,
}

fn smooth(t: f32) -> f32 {
    let t = t.clamp(0., 1.);
    t * t * (3. - 2. * t)
}

fn field(shapes: &[Contour], x: f32, y: f32, spacing: f32) -> f32 {
    let mut d = f32::INFINITY;
    for shape in shapes {
        let s = distance(shape.r, x, y, shape.radius);
        let k = (spacing * 2.).min(shape.r.w.min(shape.r.h) * 0.85);
        if k > 0. && (s - d).abs() < k {
            let a = k - (s - d).abs();
            d = d.min(s) - a * a / (4. * k);
        } else {
            d = d.min(s);
        }
    }
    d
}

fn graded(c: u32, saturation: f32, lift: f32) -> u32 {
    let r = ((c >> 16) & 255) as f32;
    let g = ((c >> 8) & 255) as f32;
    let b = (c & 255) as f32;
    let l = r * 0.2126 + g * 0.7152 + b * 0.0722;
    let channel = |v: f32| (l + (v - l) * saturation + lift + 0.5).clamp(0., 255.) as u32;
    (channel(r) << 16) | (channel(g) << 8) | channel(b)
}

// An idle surface can be reused only on exactly the same backing pixels.
// Include the blur halo so moving content outside the rim invalidates it.
pub(super) struct Resolved {
    inputs: Vec<u32>,
    source: Vec<u32>,
    result: Vec<u32>,
    facets: Vec<Facet>,
    /// Frame that last showed this surface, so surfaces gone from view make room.
    used: u64,
}
/// Surfaces kept across frames, and the memory they may take together.
const KEPT: usize = 192;
const KEPT_BYTES: usize = 64 * 1024 * 1024;
impl Resolved {
    pub(super) fn seen(&mut self, tick: u64) {
        self.used = tick;
    }
    fn bytes(&self) -> usize {
        self.source.len() * 8 + self.facets.len() * std::mem::size_of::<Facet>()
    }
}
// Keep the original Rune-derived studio environment in a retained tile.
// Deform reflected coordinates per pixel. Pointer motion does not rebuild
// the expensive noise field or trigger another upload of static geometry.
/// Everything that decides how a surface looks over given pixels. Rects are in backing pixels.
#[derive(PartialEq)]
pub(super) struct Optics {
    id: usize,
    shapes: Vec<Contour>,
    clip: Rect,
    area: Rect,
    bounds: Rect,
    /// What the blur reads, before its halo.
    inner: Rect,
    opacity: f32,
    clear: f32,
    metal: Option<(i32, f32, f32)>,
    /// Drives the reflection on metal; at rest for glass.
    motion: motion::Response,
    cursor: Option<(f32, f32)>,
    light: f32,
    press: f32,
    spacing: f32,
    blur: f32,
    rgb: u32,
    amount: f32,
    refraction: f32,
    spec: f32,
    rim: f32,
    sat: f32,
    dispersion: f32,
    noise: f32,
    reflect: f32,
    ripple: f32,
    iris: f32,
    band: f32,
}
impl Optics {
    pub(super) fn id(&self) -> usize {
        self.id
    }
}
impl Frame {
    /// Drops retained surfaces that have not been shown for a while.
    pub(super) fn forget_unseen(&mut self) {
        if self.resolves.len() > KEPT / 2 || self.tick % 256 == 0 {
            let tick = self.tick;
            self.resolves.retain(|_, v| tick.saturating_sub(v.used) < 30);
        }
    }
    /// The metal a surface reflects: its alloy, and the size of the retained environment.
    fn alloy(area: Rect, el: &Element, ev: &Eval) -> (i32, f32, f32) {
        let alloy = match ev.text(el, "metalPreset").to_ascii_lowercase().as_str() {
            "gold" => 1,
            "gunmetal" => 2,
            "rose" => 3,
            _ => 0,
        };
        // Keep the environment fixed while the silhouette springs into place.
        // The analytic glass contour below supplies the rounded edge coverage.
        let (w, h) = if matches!(
            el.name.as_str(),
            "Toggle" | "Switch" | "Slider" | "Radio" | "RadioButton" | "Checkbox"
        ) {
            (32., 32.)
        } else {
            (
                ev.number(el, "width", area.w).round().clamp(1., 32767.),
                ev.number(el, "height", area.h).round().clamp(1., 32767.),
            )
        };
        (alloy, w, h)
    }
    fn studio(&mut self, (alloy, w, h): (i32, f32, f32)) -> Result<(Cache, bool), String> {
        let c = ffi::UINativeControl {
            kind: ffi::UI_NATIVE_MATERIAL_REGION.0 as i32,
            value: 2,
            minimum: 0,
            fontSize: 255,
            imageFit: alloy,
            ..Default::default()
        };
        let view = ffi::UINativeView::default();
        let retain = self.metal_index < 32;
        let mut cache = if retain {
            if self.metal_index == self.metals.len() {
                self.metals.push(Cache::default());
            }
            self.metal_index += 1;
            std::mem::take(&mut self.metals[self.metal_index - 1])
        } else {
            Cache::default()
        };
        let quality = if w * h <= 100000. { 1.5 } else { 1. };
        // The metal sampler is independent of backdrop pixels.
        let ok = unsafe {
            mocida_native_region_tile(
                &mut cache,
                &c,
                &view,
                0.,
                0.,
                w,
                h,
                quality,
                0,
                Light::default(),
                backdrop,
                (self as *mut Self).cast(),
                1,
            )
        };
        if ok == 0 || cache.pixels.is_null() {
            return Err("could not render metal environment".into());
        }
        Ok((cache, retain))
    }

    pub(in crate::native::composed) fn liquid(
        &mut self,
        shapes: &[Contour],
        clip: Rect,
        el: &Element,
        ev: &Eval,
        motion: motion::Response,
        opacity: f32,
    ) -> Result<(), String> {
        let start = std::time::Instant::now();
        if motion.metal <= 0. && opacity > 0. {
            self.glass.extend(shapes.iter().filter(|s| s.r.intersection(clip).w > 0.).copied());
        }
        let k = self.scale;
        let shapes: Vec<Contour> = shapes.iter().map(|s| Contour { r: self.px(s.r), radius: s.radius * k }).collect();
        let mut motion = motion;
        motion.cursor = motion.cursor.map(|(x, y)| (x * k, y * k));
        for wave in &mut motion.trail {
            (wave.x, wave.y) = (wave.x * k, wave.y * k);
        }
        let out = self.liquid_surface(&shapes, self.px(clip), el, ev, motion, opacity);
        if crate::native::composed::profiling() {
            let r = shapes.first().map(|s| s.r).unwrap_or_default();
            crate::native::composed::profile(&format!("liquid:{}:{}x{}", el.name, r.w as i32, r.h as i32), start);
        }
        out
    }
    fn liquid_surface(
        &mut self,
        shapes: &[Contour],
        clip: Rect,
        el: &Element,
        ev: &Eval,
        motion: motion::Response,
        opacity: f32,
    ) -> Result<(), String> {
        let style = ev.text(el, "glassStyle");
        if !matches!(style.as_str(), "" | "regular" | "clear" | "identity") {
            return Err(format!("unknown glassStyle {style}"));
        }
        // Materialize by increasing optical depth before the silhouette settles.
        let presence = smooth(motion.visible);
        let opacity = presence.sqrt() * opacity;
        let clear = motion.clear;
        let metal = motion.metal > 0.;
        if shapes.is_empty() || opacity <= 0. {
            return Ok(());
        }
        let mut area = shapes[0].r;
        for s in shapes.iter().skip(1) {
            let x = area.x.min(s.r.x);
            let y = area.y.min(s.r.y);
            area = Rect::new(
                x,
                y,
                (area.x + area.w).max(s.r.x + s.r.w) - x,
                (area.y + area.h).max(s.r.y + s.r.h) - y,
            );
        }
        // Shapes, clip and pointer are in backing pixels; authored lengths are logical.
        let k = self.scale;
        let spacing = ev.number(el, "glassSpacing", 12.).clamp(0., 96.) * k;
        let pad = k * if shapes.len() > 1 {
            spacing / k * 0.6 + 14.
        } else if metal && motion.press == 0. {
            10.
        } else {
            14.
        };
        let bounds = area.inset(-pad).intersection(clip);
        if bounds.w <= 0. || bounds.h <= 0. {
            return Ok(());
        }
        let blur = ev
            .number(
                el,
                "blur",
                if metal {
                    3.
                } else if el.name == "Glass" {
                    12.
                } else {
                    6.
                },
            )
            .clamp(0., 128.)
            * (1. - 0.82 * clear)
            * presence
            * k;
        let tint = color(el, "tint").unwrap_or(0xffbfdcff);
        let channel = |key: &str, shift: u32| {
            ev.number(el, key, ((tint >> shift) & 255) as f32)
                .round()
                .clamp(0., 255.) as u32
        };
        let rgb = (channel("tintRed", 16) << 16)
            | (channel("tintGreen", 8) << 8)
            | channel("tintBlue", 0);
        let tinted = ["tint", "tintRed", "tintGreen", "tintBlue"]
            .iter()
            .any(|k| find_prop(el, k).is_some());
        let amount = ev
            .number(el, "tintOpacity", if tinted { 0.35 } else { 0. })
            .clamp(0., 1.)
            * (tint >> 24) as f32
            / 255.;
        let solid = if tinted { ev.number(el, "solid", 0.).clamp(0., 100.) / 100. } else { 0. };
        let amount = amount + (1. - amount) * solid;
        let refraction = ev.number(el, "refraction", 0.86).clamp(0., 1.5) * presence;
        let spec = ev.number(el, "specular", 1.).clamp(0., 2.);
        let rim = ev.number(el, "rimWidth", 1.1).clamp(0., 6.);
        let sat = ev
            .number(el, "saturation", 1.32 - 0.28 * clear)
            .clamp(0., 2.5);
        let dispersion = ev.number(el, "dispersion", 0.42).clamp(0., 2.);
        let noise = ev.number(el, "noise", 0.).clamp(0., 1.);
        let cursor = motion.cursor;
        let light = ev.number(el, "lightStrength", 1.).clamp(0., 1.) * motion.hover;
        let press = motion.press;
        let reflect = motion.metal * ev.number(el, "metalness", 0.91).clamp(0., 1.);
        let ripple = ev.number(el, "flow", 0.85).clamp(0., 2.);
        let iris = ev.number(el, "iridescence", 0.16).clamp(0., 1.);
        let band = (ev.number(el, "bevel", 14.).clamp(1., 48.) * k)
            .min(area.w.min(area.h) * 0.42)
            .max(0.5);
        // Only pixels under the silhouette read the blur kernel. A shadow
        // outside it needs the original destination but no additional halo.
        // Including a neighbour's reflection here invalidates every tile.
        let inner = if metal && shapes.len() == 1 && press == 0. && bounds.w > 18. * k && bounds.h > 18. * k
        {
            let inset = Patch::halo(blur).min(8. * k);
            if bounds == area.inset(-pad) {
                bounds.inset(inset)
            } else {
                bounds
            }
        } else {
            bounds
        };
        let reads = Patch::reach(self, inner, blur);
        let occludes = !metal && flag(el, "occlude");
        let cover = self.logical(area.intersection(clip));
        if occludes {
            self.settle(cover);
        }
        let behind = if occludes { self.behind(reads) } else { Vec::new() };
        let slot = self.metal_index;
        self.metal_index += usize::from(metal && slot < 32);
        let optics = Optics {
            id: motion::key(el),
            shapes: shapes.to_vec(),
            clip,
            area,
            bounds,
            inner,
            opacity,
            clear,
            metal: metal.then(|| Self::alloy(area, el, ev)),
            motion: if metal { motion } else { motion::Response::default() },
            // Light on moving metal belongs to its reflection.
            cursor: if metal { None } else { cursor },
            light,
            press,
            spacing,
            blur,
            rgb,
            amount,
            refraction,
            spec,
            rim,
            sat,
            dispersion,
            noise,
            reflect,
            ripple,
            iris,
            band,
        };
        let act = Act::Liquid { optics: Box::new(optics), behind: behind.clone(), slot };
        let (x, y) = (reads.x.min(bounds.x), reads.y.min(bounds.y));
        let reads = Rect::new(
            x,
            y,
            (reads.x + reads.w).max(bounds.x + bounds.w) - x,
            (reads.y + reads.h).max(bounds.y + bounds.h) - y,
        );
        let answer = self.emit(act, bounds, Some(reads))?;
        if self.printed(&behind, answer) {
            self.occlude(cover);
        }
        Ok(())
    }
    /// Draws a surface; says whether the labels behind it were printed into what it shows.
    pub(super) fn liquid_run(&mut self, optics: &Optics, behind: &[Label]) -> Result<bool, String> {
        let &Optics {
            id, clip, area, bounds, inner, opacity, clear, motion, cursor, light, press, spacing, blur, rgb, amount,
            refraction, spec, rim, sat, dispersion, noise, reflect, ripple, iris, band, ..
        } = optics;
        let shapes = &optics.shapes[..];
        let metal = optics.metal.is_some();
        let k = self.scale;
        let environment = match optics.metal {
            Some(alloy) => Some(self.studio(alloy)?),
            None => None,
        };
        let reflection = environment.as_ref().map(|(c, _)| {
            let (w, h) = (c.width as usize, c.height as usize);
            // The owning cache stays alive until rasterization finishes.
            let map = unsafe { std::slice::from_raw_parts(c.pixels, w * h) };
            (map, w, h)
        });
        let current =
            reflection.map(|tex| Current::new(tex, area, bounds, motion, light, ripple, iris));
        let mut facets = Vec::new();
        let size = area.w.min(area.h);
        let (tx, ty) = cursor.unwrap_or((area.x + area.w * 0.5, area.y + area.h * 0.5));
        let (ux, uy) = ((tx - area.x) / area.w - 0.5, (ty - area.y) / area.h - 0.5);
        let (tilt_x, tilt_y) = (ux * light * 0.55, uy * light * 0.46);
        let swell = press * (size * 0.058).min(2.5 * k);
        let t0 = std::time::Instant::now();
        let mut frost = Patch::capture(self, inner, blur);
        let printed = frost.print(behind, k);
        crate::native::composed::profile("glass-print", t0);
        let patch = Rect::new(frost.x as f32, frost.y as f32, frost.w as f32, frost.h as f32);
        // Everything the surface can paint lies inside the patch, so its result is a
        // function of the patch, the inputs and the masks that cut it (scroll areas).
        let cacheable = cursor.is_none()
            && patch.w > 0.
            && press == 0.
            && frost.pixels.len() as f32 <= 220_000. * k * k
            && self.width <= 65535
            && self.height <= 65535
            && (self.resolves.contains_key(&id)
                || (self.resolves.len() < KEPT
                    && self.resolves.values().map(Resolved::bytes).sum::<usize>() < KEPT_BYTES));
        let pending = if cacheable {
            let mut inputs = vec![
                rgb,
                self.width as u32,
                self.height as u32,
                frost.x as u32,
                frost.y as u32,
                frost.w as u32,
                frost.h as u32,
                environment
                    .as_ref()
                    .map_or(0, |(c, _)| 1 + c.params[5] as u32),
            ];
            inputs.extend(
                [
                    opacity, clear, reflect, blur, amount, refraction, spec, rim, sat, dispersion,
                    noise, ripple, iris, band, spacing, bounds.x, bounds.y, bounds.w, bounds.h,
                ]
                .map(f32::to_bits),
            );
            for s in shapes {
                inputs.extend([s.r.x, s.r.y, s.r.w, s.r.h, s.radius].map(f32::to_bits));
            }
            for (m, radius) in &self.masks {
                inputs.extend([m.x, m.y, m.w, m.h, *radius].map(f32::to_bits));
            }
            let tick = self.tick;
            if let Some(saved) = self.resolves.get_mut(&id) {
                saved.used = tick;
                if saved.inputs == inputs && saved.source == frost.pixels {
                    // Borrow the stored copy independently while writing the frame.
                    for (j, row) in saved.result.chunks_exact(frost.w).enumerate() {
                        let offset = (j + frost.y) * self.width + frost.x;
                        self.pixels[offset..offset + frost.w].copy_from_slice(row);
                    }
                    if let Some(flow) = &current {
                        flow.overlay(&saved.facets, self.width, &mut self.pixels);
                    }
                    if let Some((cache, true)) = environment {
                        self.metals[self.metal_index - 1] = cache;
                    }
                    return Ok(printed);
                }
            }
            Some((inputs, frost.pixels.clone()))
        } else {
            None
        };
        if metal && cacheable {
            facets.reserve((area.w * area.h).min(220000. * k * k) as usize);
        }
        let t0 = std::time::Instant::now();
        frost.blur(blur);
        crate::native::composed::profile("glass-blur", t0);
        let t0 = std::time::Instant::now();
        let sample = |x: f32, y: f32| {
            bilinear(
                &frost.pixels,
                frost.w,
                frost.h,
                x - frost.x as f32,
                y - frost.y as f32,
            )
        };
        let sd = |x: f32, y: f32| field(shapes, x, y, spacing) - swell;
        let has_current = current.is_some();
        let shade = |x: f32, y: f32, dst: u32| -> (u32, Option<Facet>) {
            let d = sd(x, y);
            if d > 13. * k {
                return (dst, None);
            }
            let shadow = if d > -k {
                let drop = sd(x, y - (2.5 + press * 1.5) * k) / k;
                let d = d / k;
                mix(
                    dst,
                    0x020817,
                    (0.28 * smooth(1. - (drop + 1.) / 11.) + 0.09 * smooth(1. - d / 3.))
                        * if metal { smooth((10. - d) / 3.) } else { 1. },
                )
            } else {
                dst
            };
            if d >= 0.75 {
                return (mix(dst, shadow, opacity), None);
            }
            let depth = (-d).max(0.);
            let t = (1. - depth / band).clamp(0., 1.);
            let slope = smooth(t);
            let mut nx = 0.;
            let mut ny = 0.;
            if t > 0. {
                nx = sd(x + 0.5, y) - sd(x - 0.5, y);
                ny = sd(x, y + 0.5) - sd(x, y - 0.5);
                let length = (nx * nx + ny * ny).sqrt().max(0.01);
                nx /= length;
                ny /= length;
            }
            // Inward refraction along the curved sidewall. The flat interior
            // retains its original scale. Read only the pre-composition patch.
            let shift = refraction
                * band
                * slope
                * (1.23 - 0.49 * t * t)
                * (1. + press * 0.18 + 0.12 * (nx * tilt_x + ny * tilt_y));
            let (sx, sy) = (x - nx * shift, y - ny * shift);
            let mut c = sample(sx, sy);
            if shift > 0.05 && dispersion > 0. {
                let offset = dispersion * shift.min(12. * k) * 0.15;
                c = (sample(sx - nx * offset, sy - ny * offset) & 0xff0000)
                    | (c & 0xff00)
                    | (sample(sx + nx * offset, sy + ny * offset) & 255);
            }
            let glow = cursor.map_or(0., |(px, py)| {
                let dist = ((px - x) * (px - x) + (py - y) * (py - y)) / (1900. * k * k);
                light / ((1. + dist) * (1. + dist))
            });
            c = graded(c, sat, 5. * (1. - clear));
            // Local contrast compensation leaves bright backdrops readable
            // and gives dark ones a soft lift without flattening clear glass.
            if !metal {
                let l = (((c >> 16) & 255) * 54 + ((c >> 8) & 255) * 183 + (c & 255) * 19) as f32
                    / 65280.;
                let brightness = smooth((l - 0.38) * 2.3);
                let veil = mix(0xe2edff, 0x132039, brightness);
                c = mix(c, veil, (0.045 + 0.065 * brightness) * (1. - 0.88 * clear));
            }
            c = mix(c, rgb, amount);
            let v = ((y - area.y) / area.h).clamp(0., 1.);
            c = mix(
                c,
                0xffffff,
                (0.033 - 0.025 * clear) * (1.65 - v) + glow * (0.09 + 0.1 * press),
            );
            let mut coating = 1.;
            if t > 0. {
                // Two opposed light sources give bright arcs, a thin inner
                // falloff and a softer return reflection at grazing angles.
                let facing = (nx * (0.52 - tilt_x) + ny * (0.85 - tilt_y)).clamp(-1., 1.);
                let lobe = facing * facing;
                let edge = smooth((rim - depth / k + 0.55) / 1.1) * rim.min(1.);
                let caustic = smooth(1. - ((depth - 0.55 * band) / (0.5 * band)).abs());
                let shade = smooth(1. - ((depth / k - rim - 1.65) / 3.8).abs());
                c = mix(c, 0x071125, shade * (0.06 + 0.14 * (1. - lobe)));
                let energy = edge * (0.105 + 0.74 * lobe * lobe)
                    + slope * (0.036 + 0.11 * lobe + 0.38 * glow)
                    + caustic * (0.022 + 0.04 * (1. - lobe));
                let glint = glow * (0.34 * edge + 0.15 * caustic);
                let energy = (spec * (energy + glint)).min(1.);
                coating = 1. - energy;
                c = mix(c, 0xf8fcff, energy);
            }
            if noise > 0. {
                let seed = ((x as u32).wrapping_add((y as u32).wrapping_mul(65537)))
                    .wrapping_mul(0x9e3779b9);
                let n = ((seed ^ (seed >> 13)) & 255) as f32 / 255. - 0.5;
                c = mix(c, if n > 0. { 0xffffff } else { 0 }, noise * n.abs() * 0.42);
            }
            let coverage = if d.abs() < 0.8 {
                [(-0.25, -0.25), (0.25, -0.25), (-0.25, 0.25), (0.25, 0.25)]
                    .iter()
                    .map(|&(a, b)| (0.5 - 2. * sd(x + a, y + b)).clamp(0., 1.))
                    .sum::<f32>()
                    * 0.25
            } else {
                1.
            };
            let base = mix(dst, mix(shadow, c, coverage), opacity);
            if has_current {
                let facet = Facet {
                    x: x as u32,
                    y: y as u32,
                    u: (x - area.x - nx * shift * 0.26) / area.w,
                    v: (y - area.y - ny * shift * 0.26) / area.h,
                    bend: 1. - slope * 0.86,
                    strength: coverage
                        * opacity
                        * reflect
                        * coating
                        * (1. - 0.22 * slope)
                        * (1. - amount),
                };
                return (base, Some(facet));
            }
            (base, None)
        };
        if let Some(current) = &current {
            self.raster(bounds, clip, |x, y, dst| match shade(x, y, dst) {
                (base, Some(facet)) if cacheable => {
                    facets.push(facet);
                    base
                }
                (base, Some(facet)) => current.shade(facet, base),
                (base, None) => base,
            });
        } else {
            self.raster_par(bounds, clip, |x, y, dst| shade(x, y, dst).0);
        }
        crate::native::composed::profile("glass-raster", t0);
        if let Some((inputs, source)) = pending {
            let mut result = Vec::with_capacity(source.len());
            for j in frost.y..frost.y + frost.h {
                let off = j * self.width + frost.x;
                result.extend_from_slice(&self.pixels[off..off + frost.w]);
            }
            if let Some(current) = &current {
                current.overlay(&facets, self.width, &mut self.pixels);
            }
            self.resolves.insert(
                id,
                Resolved {
                    inputs,
                    source,
                    result,
                    facets,
                    used: self.tick,
                },
            );
        }
        if let Some((cache, true)) = environment {
            self.metals[self.metal_index - 1] = cache;
        }
        Ok(printed)
    }
}
