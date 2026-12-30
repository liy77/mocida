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

// An idle surface can be reused only on exactly the same backing pixels.
// Include the blur halo so moving content outside the rim invalidates it.
pub(super) struct Resolved {
    origin_y: usize,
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
/// Where `inputs` says that the surface was sampled coarsely.
const COARSE: usize = 6;
impl Resolved {
    /// Whether these pixels answer `inputs`. Full detail also answers a coarse request.
    fn answers(&self, inputs: &[u32]) -> bool {
        self.inputs == inputs
            || (inputs[COARSE] == 1 && self.inputs[COARSE] == 0
                && self.inputs[..COARSE] == inputs[..COARSE] && self.inputs[COARSE + 1..] == inputs[COARSE + 1..])
    }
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
#[derive(Clone, PartialEq)]
pub(super) struct Optics {
    id: usize,
    scroll_sample: bool,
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
    shadow: f32,
    appearance: Appearance,
    sat: f32,
    dispersion: f32,
    noise: f32,
    reflect: f32,
    ripple: f32,
    iris: f32,
    band: f32,
}
#[derive(Clone, Copy, PartialEq)]
enum Appearance {
    Auto,
    Light,
    Dark,
}

// The regular material lifts a dark background without casting blue light
// on neutral greys. Clear glass keeps the scene's original tonal range.
fn veil(luma: usize, appearance: Appearance, clear: f32) -> (u32, u32) {
    // Keep the veil translucent on saturated backgrounds. A fixed appearance
    // can instead hold light or dark ink legible over a changing scene.
    let (tint, strength) = match appearance {
        Appearance::Auto => {
            let day = smooth((luma as f32 - 88.) / 100.);
            (mix(0xffffff, 0x989898, day), 0.135 + 0.015 * day)
        }
        Appearance::Dark => (0x414141, 0.71),
        Appearance::Light => (0xf7f7f7, 0.68),
    };
    (tint, share(strength * (1. - clear)).into())
}
impl Optics {
    pub(super) fn id(&self) -> usize {
        self.id
    }
    /// Whether what `self` painted still serves for `next`. Glass in full detail over pixels
    /// that stay as they are loses nothing when a scroll starts over it.
    pub(super) fn serves(&self, next: &Optics) -> bool {
        if self == next {
            return true;
        }
        if self.scroll_sample || !next.scroll_sample {
            return false;
        }
        let mut full = next.clone();
        full.scroll_sample = false;
        *self == full
    }
    pub(super) fn coarse(&self) -> bool {
        self.scroll_sample
    }
    pub(super) fn full(&mut self) {
        self.scroll_sample = false;
    }
    /// The same surface with its place counted from (x, y). How it is cut does not matter to it.
    fn from_place(&self, x: f32, y: f32) -> Self {
        let mut o = self.clone();
        for r in [&mut o.area, &mut o.bounds, &mut o.inner].into_iter().chain(o.shapes.iter_mut().map(|s| &mut s.r)) {
            *r = r.offset(-x, -y);
        }
        o.cursor = o.cursor.map(|(cx, cy)| (cx - x, cy - y));
        o.clip = Rect::default();
        o.scroll_sample = false; // Sampling resolution does not change the lens geometry.
        o
    }
}
/// What a surface does at one pixel, whatever lies behind it. Parts are as `blend` takes them.
#[derive(Clone, Copy, Default)]
struct Ray {
    /// Where in the patch the light comes from, for green, red and blue: the pixel, and how far
    /// on to the next one to the right and below.
    from: [u32; 3],
    right: [u16; 3],
    down: [u16; 3],
    /// How dark the shadow is here.
    shadow: u16,
    /// How much of the pixel the surface covers.
    cover: u16,
    white: u16,
    dark: u16,
    energy: u16,
    /// The pixel is on the surface, and red and blue part from green there.
    on: bool,
    parted: bool,
}
/// The rays of a surface that keeps its place while what lies behind it moves.
pub(super) struct Lens {
    optics: Optics,
    /// The patch: its place from the surface, and its size.
    patch: [i32; 4],
    /// Row by row over `bounds` in whole pixels. Empty until the surface is drawn a second time.
    rays: Vec<Ray>,
    used: u64,
}
/// Pixels of the largest surface whose rays are kept, and of all together.
const LENS: usize = 200_000;
const LENSES: usize = 800_000;
impl Frame {
    /// Drops retained surfaces that have not been shown for a while.
    pub(super) fn forget_unseen(&mut self) {
        if self.resolves.len() > KEPT / 2 || self.tick % 256 == 0 {
            let tick = self.tick;
            self.lenses.retain(|_, v| tick.saturating_sub(v.used) < 30);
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
        if motion.metal <= 0. && motion.visible > 0. && opacity > 0. {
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
    /// What else decides the pixels of a surface, next to those behind it.
    fn inputs(&self, o: &Optics, patch: [usize; 4], masks: &[(Rect, f32)], studio: u32) -> Vec<u32> {
        let mut inputs = vec![o.rgb, self.width as u32, self.height as u32, studio,
                              o.appearance as u32, o.shadow.to_bits(), o.scroll_sample as u32];
        // A vertical scroll can translate the entire capture by whole pixels.
        // Reuse only after comparing the complete source, including the halo.
        // Screen-space grain, reflections and clipped edges stay anchored.
        let inside = |r: Rect, pad: f32| {
            o.bounds.x >= r.x + pad && o.bounds.y >= r.y + pad
                && o.bounds.x + o.bounds.w <= r.x + r.w - pad
                && o.bounds.y + o.bounds.h <= r.y + r.h - pad
        };
        let local = o.metal.is_none() && o.noise == 0. && inside(o.clip, 0.)
            && masks.iter().all(|&(r, radius)| inside(r, radius + 1.));
        let dy = if local { patch[1] as f32 } else { 0. };
        inputs.extend([local as u32, patch[0] as u32, if local { 0 } else { patch[1] as u32 },
                       patch[2] as u32, patch[3] as u32, o.shapes.len() as u32]);
        if !local {
            inputs.extend([o.clip.x, o.clip.y, o.clip.w, o.clip.h].map(f32::to_bits));
        }
        inputs.extend(
            [
                o.opacity, o.clear, o.reflect, o.blur, o.amount, o.refraction, o.spec, o.rim, o.sat, o.dispersion,
                o.noise, o.ripple, o.iris, o.band, o.spacing, o.bounds.x, o.bounds.y - dy, o.bounds.w, o.bounds.h,
            ]
            .map(f32::to_bits),
        );
        for s in &o.shapes {
            inputs.extend([s.r.x, s.r.y - dy, s.r.w, s.r.h, s.radius].map(f32::to_bits));
        }
        if local { return inputs; }
        for (m, radius) in masks {
            inputs.extend([m.x, m.y, m.w, m.h, *radius].map(f32::to_bits));
        }
        inputs
    }
    /// The kept pixels of this surface as it was last drawn, and where they go. What is behind
    /// it must not have changed since. Metal moves by itself, and light follows the pointer.
    pub(super) fn liquid_kept(&self, o: &Optics, masks: &[(Rect, f32)]) -> Option<(&Resolved, [usize; 4])> {
        if o.metal.is_some() || o.cursor.is_some() || o.press != 0. {
            return None;
        }
        let saved = self.resolves.get(&o.id)?;
        let (x, y, w, h) = Patch::span(self, o.inner, o.blur);
        (saved.origin_y == y && saved.answers(&self.inputs(o, [x, y, w, h], masks, 0))).then_some((saved, [x, y, w, h]))
    }
    /// Whether the kept pixels of a surface asked for coarsely hold full detail.
    pub(super) fn liquid_kept_full(&self, o: &Optics, masks: &[(Rect, f32)]) -> bool {
        self.liquid_kept(o, masks).is_some_and(|(saved, _)| saved.inputs[COARSE] == 0)
    }
    /// Puts the kept pixels back where the frame is being repainted. False when there are none.
    pub(super) fn liquid_again(&mut self, o: &Optics) -> bool {
        let whole = Rect::new(0., 0., self.width as f32, self.height as f32);
        let window = self.record.window.unwrap_or(whole);
        let mut pixels = std::mem::take(&mut self.pixels);
        let kept = self.liquid_kept(o, &self.masks);
        let Some((saved, [x, y, w, h])) = kept else {
            self.pixels = pixels;
            return false;
        };
        let (x0, x1) = (x.max(window.x as usize), (x + w).min((window.x + window.w) as usize));
        let (y0, y1) = (y.max(window.y as usize), (y + h).min((window.y + window.h) as usize));
        if x0 < x1 {
            let width = self.width;
            for j in y0..y1 {
                let from = (j - y) * w + x0 - x;
                pixels[j * width + x0..j * width + x1].copy_from_slice(&saved.result[from..from + x1 - x0]);
            }
        }
        self.pixels = pixels;
        true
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
        let prominent = el.name == "Button" && keyword(el, "variant") == "glassprominent";
        let tint = color(el, "tint").unwrap_or_else(|| if prominent {
            color(el, "fillColor").or(ev.comfort.accent).unwrap_or(0xff007aff)
        } else {
            0xffbfdcff
        });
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
            .number(el, "tintOpacity", if prominent { 0.86 } else if tinted { 0.35 } else { 0. })
            .clamp(0., 1.)
            * (tint >> 24) as f32
            / 255.;
        let solid = if tinted { ev.number(el, "solid", 0.).clamp(0., 100.) / 100. } else { 0. };
        let amount = amount + (1. - amount) * solid;
        let refraction = ev.number(el, "refraction", 0.86).clamp(0., 1.5) * presence;
        let spec = ev.number(el, "specular", 1.).clamp(0., 2.);
        let rim = ev.number(el, "rimWidth", if metal { 1.1 } else { 1. }).clamp(0., 6.);
        let shadow = ev.number(el, "glassShadow", 1.).clamp(0., 2.);
        let appearance = match ev.text(el, "glassAppearance").to_ascii_lowercase().as_str() {
            "" | "auto" => Appearance::Auto,
            "light" => Appearance::Light,
            "dark" => Appearance::Dark,
            other => return Err(format!("unknown glassAppearance {other}")),
        };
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
        let cover = self.logical(area.intersection(clip));
        // Metal shows what it reflects, not what it lies on.
        if metal {
            self.sink(cover);
        }
        let occludes = !metal && (flag(el, "occlude") || self.labelled(cover));
        if occludes {
            self.settle(cover);
        }
        let behind = if occludes { self.behind(reads) } else { Vec::new() };
        let slot = self.metal_index;
        self.metal_index += usize::from(metal && slot < 32);
        let optics = Optics {
            id: motion::key(el),
            scroll_sample: !metal && blur >= 6. && self.scrolling.iter().any(|r| {
                let hit = r.intersection(cover);
                hit.w > 0. && hit.h > 0.
            }),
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
            shadow,
            appearance,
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
        // How far a pixel behind can show: the blur, then the bend at the rim.
        let bend = refraction * band * 1.23 * (1.3 + press * 0.18) + dispersion * band.min(12. * k) * 0.3;
        let far = Patch::halo(blur) + bend.ceil() + 2.;
        let answer = self.emit(act, bounds, Some((reads, far)))?;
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
        let span = Patch::span(self, inner, blur);
        let reuse = span.2 * span.3 <= 262_144;
        let scratch = if reuse { std::mem::take(&mut self.glass_pixels) } else { Vec::new() };
        let mut frost = Patch::capture_into(self, span, scratch);
        let printed = if optics.scroll_sample {
            frost.scroll_ink(behind, k)
        } else {
            frost.print(behind, k)
        };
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
            let studio = environment.as_ref().map_or(0, |(c, _)| 1 + c.params[5] as u32);
            let inputs = self.inputs(optics, [frost.x, frost.y, frost.w, frost.h], &self.masks, studio);
            let tick = self.tick;
            if let Some(saved) = self.resolves.get_mut(&id) {
                saved.used = tick;
                let answers = if behind.is_empty() { saved.answers(&inputs) } else { saved.inputs == inputs };
                if answers && saved.source == frost.pixels {
                    saved.origin_y = frost.y;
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
                    if reuse { self.glass_pixels = frost.pixels; }
                    return Ok(printed);
                }
            }
            // The buffers of the last time serve again.
            let (mut source, result) = self.resolves.remove(&id).map_or_else(Default::default, |v| (v.source, v.result));
            source.clone_from(&frost.pixels);
            Some((inputs, source, result))
        } else {
            None
        };
        if metal && cacheable {
            facets.reserve((area.w * area.h).min(220000. * k * k) as usize);
        }
        let t0 = std::time::Instant::now();
        // Test the entire capture including the halo and printed labels. Never
        // infer uniformity from a handful of samples on a scrolling backdrop.
        let flat = !metal && frost.pixels.iter().all(|&p| p == frost.pixels[0]);
        let (keep, lift) = ((sat * 256.) as i32, if metal { (1280. * (1. - clear)) as i32 } else { 0 });
        // Local contrast compensation leaves bright backdrops readable
        // and gives dark ones a soft lift without flattening clear glass.
        let veils = (!metal && !flat && clear < 1.).then(|| {
            std::array::from_fn::<_, 256, _>(|l| veil(l, optics.appearance, clear))
        });
        let (amount_part, opacity_part) = (u32::from(share(amount)), u32::from(share(opacity)));
        let transmit = |c: u32| {
            let l = ((c >> 16 & 255) * 54 + (c >> 8 & 255) * 183 + (c & 255) * 19) as i32;
            let channel = |v: u32| ((l + (((v as i32) << 8) - l) * keep / 256 + lift + 128) >> 8)
                .clamp(0, 255) as u32;
            let mut c = channel(c >> 16 & 255) << 16 | channel(c >> 8 & 255) << 8 | channel(c & 255);
            if !metal && clear < 1. {
                let index = (l >> 8) as usize;
                let (veil, part) = veils.as_ref().map_or_else(|| veil(index, optics.appearance, clear), |v| v[index]);
                c = blend(c, veil, part);
            }
            blend(c, rgb, amount_part)
        };
        let constant = flat.then(|| transmit(frost.pixels[0]));
        // During motion tint the filtered grid once before interpolation.
        // Highlights, dispersion and coverage still use the full lens.
        let tinted_grid = !flat && optics.scroll_sample && blur <= 24.;
        if tinted_grid {
            frost.scroll_blur(blur, transmit);
        } else if !flat {
            frost.blur(blur);
        }
        crate::native::composed::profile("glass-blur", t0);
        let t0 = std::time::Instant::now();
        // Count from the surface: one that scrolls along keeps its rays.
        let (x0, y0) = (bounds.x.floor(), bounds.y.floor());
        let own = optics.from_place(x0, y0);
        let at = [frost.x as i32 - x0 as i32, frost.y as i32 - y0 as i32, frost.w as i32, frost.h as i32];
        // As `bilinear`: the pixel of the patch, and the parts of the ones after it.
        let place = |x: f32, y: f32| -> (u32, u16, u16) {
            let x = (x - at[0] as f32 - 0.5).clamp(0., (frost.w - 1) as f32);
            let y = (y - at[1] as f32 - 0.5).clamp(0., (frost.h - 1) as f32);
            let (i, j) = (x as usize, y as usize);
            ((j * frost.w + i) as u32, share(x - i as f32), share(y - j as f32))
        };
        let pick = |at: u32, right: u16, down: u16| -> u32 {
            let at = at as usize;
            if right | down == 0 {
                return frost.pixels[at];
            }
            if tinted_grid && blur >= 10. {
                // The grid has already been bilinearly expanded at pixel centres.
                return frost.pixels[at + usize::from(right >= 128) + if down >= 128 { frost.w } else { 0 }];
            }
            let row = |at: usize| blend(frost.pixels[at], frost.pixels[at + usize::from(right > 0)], right.into());
            blend(row(at), row(at + if down > 0 { frost.w } else { 0 }), down.into())
        };
        // Ease the ends into a long capsule's straight sides. A circular arc
        // meeting a line abruptly produces a visible kink in the highlight.
        let single = (own.shapes.len() == 1 && !metal).then(|| own.shapes[0]);
        let cap = single.filter(|s| s.radius > 0. && s.radius * 2. == s.r.h && s.r.w >= 1.6 * s.r.h);
        let shoulder = |s: Contour, x: f32| {
            let a = (x - s.r.x - s.r.w * 0.5).abs() - s.r.w * 0.5 + s.radius;
            let width = s.radius * 0.54;
            let t = (0.5 + 0.5 * a / width).clamp(0., 1.);
            (if a > width { a } else { width * t * t }, t)
        };
        let sd = |x: f32, y: f32| {
            let d = if let Some(s) = cap {
                let (a, _) = shoulder(s, x);
                let b = y - s.r.y - s.radius;
                (if a == 0. { b.abs() } else { (a * a + b * b).sqrt() }) - s.radius
            } else if let Some(s) = single {
                distance(s.r, x, y, s.radius)
            } else {
                field(&own.shapes, x, y, spacing)
            };
            d - swell
        };
        let has_current = current.is_some();
        // The way of the light at one pixel, counted from the surface, and how the surface leans there (for metal).
        let trace = |x: f32, y: f32| -> (Ray, [f32; 6]) {
            let d = sd(x, y);
            if d > 13. * k {
                return (Ray::default(), [0.; 6]);
            }
            let shadow = if d > -k && optics.shadow > 0. {
                let drop = sd(x, y - (2.5 + press * 1.5) * k) / k;
                let d = d / k;
                let base = 0.28 * smooth(1. - (drop + 1.) / 11.) + 0.09 * smooth(1. - d / 3.);
                optics.shadow * if metal {
                    base * smooth((10. - d) / 3.)
                } else {
                    let side = 1. - ((drop - d) / (2.5 + press * 1.5)).abs().min(1.);
                    base * 0.16 + 0.86 * side * smooth(1. - d / 0.85)
                }
            } else {
                0.
            };
            if d >= 0.75 {
                return (Ray { shadow: share(shadow), ..Default::default() }, [0.; 6]);
            }
            let depth = (-d).max(0.);
            let t = (1. - depth / band).clamp(0., 1.);
            let slope = smooth(t);
            let mut nx = 0.;
            let mut ny = 0.;
            if let Some(s) = single.filter(|_| t > 0.) {
                // Analytic normal of a rounded rectangle. Only a merged
                // contour needs four extra distance-field evaluations.
                let dx = x - s.r.x - s.r.w * 0.5;
                let dy = y - s.r.y - s.r.h * 0.5;
                let a = dx.abs() - s.r.w * 0.5 + s.radius;
                let b = dy.abs() - s.r.h * 0.5 + s.radius;
                if cap.is_some() && a.abs() < s.radius * 0.54 {
                    let (u, slope) = shoulder(s, x);
                    let ax = u * slope;
                    let inv = (ax * ax + dy * dy).sqrt().max(0.0001).recip();
                    nx = (ax * inv).copysign(dx);
                    ny = dy * inv;
                } else if a.min(b) > 0. {
                    let inv = (d + swell + s.radius).max(0.0001).recip();
                    nx = (a * inv).copysign(dx);
                    ny = (b * inv).copysign(dy);
                } else if a > b {
                    nx = dx.signum();
                } else {
                    ny = dy.signum();
                }
            } else if t > 0. {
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
            let parted = !flat && shift > 0.05 && dispersion > 0.;
            let offset = if parted { dispersion * shift.min(12. * k) * 0.15 } else { 0. };
            let green = if flat { (0, 0, 0) } else { place(sx, sy) };
            let (red, blue) = if parted {
                (place(sx - nx * offset, sy - ny * offset), place(sx + nx * offset, sy + ny * offset))
            } else {
                (green, green)
            };
            let glow = own.cursor.map_or(0., |(px, py)| {
                let dist = ((px - x) * (px - x) + (py - y) * (py - y)) / (1900. * k * k);
                light / ((1. + dist) * (1. + dist))
            });
            let v = ((y - own.area.y) / area.h).clamp(0., 1.);
            let white = if metal { (0.033 - 0.025 * clear) * (1.65 - v) } else { 0. }
                + glow * (0.09 + 0.1 * press);
            let (mut dark, mut energy) = (0., 0.);
            if t > 0. && !metal {
                // Broad overhead light and its return below. Integrate the
                // narrow highlight in logical points, including at 2x/3x.
                let facing = (ny * (1. - tilt_y) - nx * tilt_x).clamp(-1., 1.);
                let lobe = facing * facing;
                let u = depth / k;
                let edge = (0.5 + (rim - u) * k).clamp(0., 1.)
                    * (1. - 0.78 * u / rim.max(0.01)).max(0.) * rim.min(1.);
                let return_light = smooth(1. - depth / (band * 0.49));
                // A little occlusion under the lip survives even with the
                // specular light switched off.
                dark = (1. - lobe) * (0.014 * slope + 0.018 * edge);
                energy = spec * (lobe * (0.236 * edge + 0.056 * return_light)
                    + glow * (0.38 * slope + 0.34 * edge));
            } else if t > 0. {
                // Two opposed light sources give bright arcs, a thin inner
                // falloff and a softer return reflection at grazing angles.
                let facing = (nx * (0.52 - tilt_x) + ny * (0.85 - tilt_y)).clamp(-1., 1.);
                let lobe = facing * facing;
                let edge = smooth((rim - depth / k + 0.55) / 1.1) * rim.min(1.);
                let caustic = smooth(1. - ((depth - 0.55 * band) / (0.5 * band)).abs());
                let shade = smooth(1. - ((depth / k - rim - 1.65) / 3.8).abs());
                dark = shade * (0.06 + 0.14 * (1. - lobe));
                let sum = edge * (0.105 + 0.74 * lobe * lobe)
                    + slope * (0.036 + 0.11 * lobe + 0.38 * glow)
                    + caustic * (0.022 + 0.04 * (1. - lobe));
                let glint = glow * (0.34 * edge + 0.15 * caustic);
                energy = (spec * (sum + glint)).min(1.);
            }
            let cover = if d.abs() < 0.8 {
                [(-0.25, -0.25), (0.25, -0.25), (-0.25, 0.25), (0.25, 0.25)]
                    .iter()
                    .map(|&(a, b)| (0.5 - 2. * sd(x + a, y + b)).clamp(0., 1.))
                    .sum::<f32>()
                    * 0.25
            } else {
                1.
            };
            let ray = Ray {
                from: [green.0, red.0, blue.0],
                right: [green.1, red.1, blue.1],
                down: [green.2, red.2, blue.2],
                shadow: share(shadow),
                cover: share(cover),
                white: share(white),
                dark: share(dark),
                energy: share(energy),
                on: true,
                parted,
            };
            (ray, [nx, ny, shift, slope, cover, energy])
        };
        // The colour that a ray brings from the patch.
        let tone = |ray: &Ray, x: f32, y: f32, dst: u32| -> u32 {
            let shadow = if ray.shadow > 0 { blend(dst, if metal { 0x020817 } else { 0 }, ray.shadow.into()) } else { dst };
            if !ray.on {
                return if ray.shadow > 0 { blend(dst, shadow, opacity_part) } else { dst };
            }
            let part = |i: usize| pick(ray.from[i], ray.right[i], ray.down[i]);
            let mut c = constant.unwrap_or_else(|| {
                let source = if ray.parted {
                    (part(1) & 0xff0000) | (part(0) & 0xff00) | (part(2) & 255)
                } else {
                    part(0)
                };
                if tinted_grid { source } else { transmit(source) }
            });
            if ray.white > 0 {
                c = blend(c, 0xffffff, ray.white.into());
            }
            if ray.dark | ray.energy > 0 {
                c = if metal {
                    blend(blend(c, 0x071125, ray.dark.into()), 0xf8fcff, ray.energy.into())
                } else {
                    blend(blend(c, 0, ray.dark.into()), 0xffffff, ray.energy.into())
                };
            }
            if noise > 0. {
                let seed = ((x as u32).wrapping_add((y as u32).wrapping_mul(65537)))
                    .wrapping_mul(0x9e3779b9);
                let n = ((seed ^ (seed >> 13)) & 255) as f32 / 255. - 0.5;
                c = mix(c, if n > 0. { 0xffffff } else { 0 }, noise * n.abs() * 0.42);
            }
            blend(dst, blend(shadow, c, ray.cover.into()), opacity_part)
        };
        let shade = |x: f32, y: f32, dst: u32| -> (u32, Option<Facet>) {
            let (ray, [nx, ny, shift, slope, cover, energy]) = trace(x - x0, y - y0);
            let base = tone(&ray, x, y, dst);
            let facet = (has_current && ray.on).then(|| Facet {
                x: x as u32,
                y: y as u32,
                u: (x - area.x - nx * shift * 0.26) / area.w,
                v: (y - area.y - ny * shift * 0.26) / area.h,
                bend: 1. - slope * 0.86,
                strength: cover
                    * opacity
                    * reflect
                    * (1. - energy)
                    * (1. - 0.22 * slope)
                    * (1. - amount),
            });
            (base, facet)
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
        } else if flat && !self.lenses.get(&id).is_some_and(|l| {
            !l.rays.is_empty() && l.optics == own && l.patch == at
        }) {
            // A blank gap between messages can reuse an existing lens. Never
            // build a map with zero UVs for the next detailed frame.
            self.raster_par(bounds, clip, |x, y, dst| tone(&trace(x - x0, y - y0).0, x, y, dst));
        } else {
            let wide = ((bounds.x + bounds.w).ceil() - x0) as usize;
            let high = ((bounds.y + bounds.h).ceil() - y0) as usize;
            let mut lens = self.lenses.remove(&id).filter(|l| l.optics == own && l.patch == at);
            let room = LENSES.saturating_sub(self.lenses.values().map(|l| l.rays.len()).sum());
            if let Some(l) = lens.as_mut().filter(|l| l.rays.is_empty() && wide * high <= LENS.min(room)) {
                l.rays = vec![Ray::default(); wide * high];
                let rays = crew::Shared::new(&mut l.rays);
                crew::split(high, &|j| {
                    // SAFETY: each row belongs to one part.
                    let row = unsafe { rays.range(j * wide, (j + 1) * wide) };
                    for (i, ray) in row.iter_mut().enumerate() {
                        *ray = trace(i as f32 + 0.5, j as f32 + 0.5).0;
                    }
                });
            }
            match lens.as_ref().filter(|l| !l.rays.is_empty()) {
                Some(l) => self.raster_par(bounds, clip, |x, y, dst| {
                    tone(&l.rays[(y - y0) as usize * wide + (x - x0) as usize], x, y, dst)
                }),
                None => self.raster_par(bounds, clip, |x, y, dst| tone(&trace(x - x0, y - y0).0, x, y, dst)),
            }
            // Light that follows the pointer changes the rays with every move.
            if cacheable {
                let mut lens = lens.unwrap_or_else(|| Lens { optics: own.clone(), patch: at, rays: Vec::new(), used: 0 });
                lens.used = self.tick;
                self.lenses.insert(id, lens);
            }
        }
        crate::native::composed::profile("glass-raster", t0);
        if let Some((mut inputs, source, mut result)) = pending {
            // Without the coarse grid and with no labels behind, both ways paint the same.
            if !tinted_grid && behind.is_empty() {
                inputs[COARSE] = 0;
            }
            result.clear();
            result.reserve(source.len());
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
                    origin_y: frost.y,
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
        if reuse { self.glass_pixels = frost.pixels; }
        Ok(printed)
    }
}
