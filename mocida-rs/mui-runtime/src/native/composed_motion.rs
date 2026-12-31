//! Motion lives in the view instance so gestures can reverse in mid-flight.
use super::*;
#[derive(Default)]
pub(super) struct Spring {
    value: f32,
    velocity: f32,
    initialized: bool,
}

impl Spring {
    pub(super) fn advance(&mut self, target: f32, ms: f32, delta: f32, animate: &mut bool) -> f32 {
        if ms <= 0. || !self.initialized {
            self.initialized = true;
            self.value = target;
            self.velocity = 0.;
            return target;
        }
        // Exact damped oscillator step. Keep velocity when the target changes.
        let omega = 6.2 / ms.max(32.);
        let damping = omega * 0.79;
        let freq = omega * 0.613107;
        let t = delta.clamp(1., 64.);
        let decay = (-damping * t).exp();
        let (s, c) = (freq * t).sin_cos();
        let x = self.value - target;
        let v = self.velocity;
        self.value = target + decay * (x * c + (v + damping * x) * s / freq);
        self.velocity = decay * (v * c - (damping * v + omega * omega * x) * s / freq);
        if (self.value - target).abs() < 0.0008 && self.velocity.abs() < 0.00004 {
            self.value = target;
            self.velocity = 0.;
        } else {
            *animate = true;
        }
        self.value
    }
}

#[derive(Default)]
pub(super) struct Feedback {
    last_frame: u64,
    press: Spring,
    hover: Spring,
    clear: Spring,
    visible: Spring,
    metal: Spring,
    last: Option<(f32, f32)>,
    wake: f32,
    trail: [Wave; 4],
    last_drop: Option<(f32, f32)>,
    down: bool,
    phase: f32,
}
impl Feedback {
    /// Neither pressed nor under the pointer, and done moving.
    pub(super) fn at_rest(&self) -> bool {
        self.press.value == 0. && self.hover.value == 0. && self.press.velocity == 0. && self.hover.velocity == 0.
            && self.last.is_none()
    }
}
#[derive(Clone, Copy, Default, PartialEq)]
pub(super) struct Wave {
    pub x: f32,
    pub y: f32,
    pub age: f32,
    pub energy: f32,
}

#[derive(Clone, Copy, Default, PartialEq)]
pub(super) struct Response {
    pub trail: [Wave; 4],
    pub current: f32,
    pub press: f32,
    pub hover: f32,
    pub clear: f32,
    pub visible: f32,
    pub metal: f32,
    pub cursor: Option<(f32, f32)>,
    pub phase: f32,
    pub wake: f32,
}
pub(super) fn material(ev: &Eval, el: &Element) -> String {
    if find_prop(el, "material").is_some() {
        ev.text(el, "material")
    } else {
        ev.text(el, "effect")
    }
}
pub(super) fn key(el: &Element) -> usize {
    el as *const Element as usize
}
#[derive(Clone, Copy, PartialEq)]
pub(super) enum Transition {
    Matched,
    Materialize,
    Identity,
}
pub(super) fn transition(ev: &Eval, el: &Element) -> Result<Transition, String> {
    match ev.text(el, "glassTransition").to_ascii_lowercase().as_str() {
        "" | "matchedgeometry" => Ok(Transition::Matched),
        "materialize" => Ok(Transition::Materialize),
        "identity" => Ok(Transition::Identity),
        other => Err(format!("unknown glassTransition {other}")),
    }
}
impl<'a> Interaction<'a> {
    pub(super) fn glass_track(&mut self, el: &Element, transition: Transition) -> usize {
        let id = keyword(el, "glassEffectID");
        if id.is_empty() || transition != Transition::Matched {
            return key(el);
        }
        let next = self.matched.len() + 1;
        *self.matched.entry((keyword(el, "glassNamespace").into_owned(), id.into_owned())).or_insert(next)
    }
    pub(super) fn spring(&mut self, el: &Element, lane: u8, target: f32, ms: f32) -> f32 {
        self.springs.entry((key(el), lane)).or_default().advance(
            target,
            ms,
            self.delta,
            &mut self.animate,
        )
    }
    /// Press and hover of a plain flat button, held while the page scrolls.
    pub(super) fn held_response(&mut self, el: &Element) -> (f32, f32) {
        let f = self.feedback.entry(key(el)).or_default();
        f.last_frame = self.frame_no;
        (f.press.value, f.hover.value)
    }
    pub(super) fn response(
        &mut self,
        el: &Element,
        ev: &Eval,
        area: Rect,
        allow: bool,
    ) -> Result<Response, String> {
        let mode = transition(ev, el)?;
        let track = self.glass_track(el, mode);
        let f = self.feedback.entry(track).or_default();
        let inserted = f.last_frame == 0 || f.last_frame + 1 < self.frame_no;
        f.last_frame = self.frame_no;
        // Flat buttons only show press and hover, which wait while the page scrolls.
        if self.browser && self.moving && !self.pressed && el.name == "Button" && keyword(el, "variant") == "flat" {
            return Ok(Response { press: f.press.value, hover: f.hover.value, visible: 1., ..Default::default() });
        }
        let style = ev.text(el, "glassStyle");
        let is_metal = matches!(material(ev, el).as_str(), "metal" | "liquid-metal");
        let enabled = allow && style != "identity" && style::bool_prop(el, "interactive") != Some(false)
            && ev.number(
                el,
                "interactive",
                if is_metal
                    || flag(el, "interactive")
                    || flag(el, "pointerLight")
                    || el.name != "Glass"
                {
                    1.
                } else {
                    0.
                },
            ) > 0.
            && ev.number(el, "lightStrength", 1.) > 0.;
        let cursor = self
            .pointer
            .filter(|&(x, y)| enabled && area.contains(x, y));
        let down = cursor.is_some() && self.pressed;
        let time = ev
            .number(
                el,
                "transition",
                if el.name == "Glass" && !is_metal && find_prop(el, "interactive").is_none() {
                    0.
                } else {
                    210.
                },
            )
            .clamp(0., 3000.);
        let anim = if flag(el, "reduceMotion") { 0. } else { time };
        let mut sample = |spring: &mut Spring, yes: bool, duration: f32| {
            spring.advance(
                if yes { 1. } else { 0. },
                duration,
                self.delta,
                &mut self.animate,
            )
        };
        let press = sample(
            &mut f.press,
            down,
            if down { anim * 0.6 } else { anim * 1.35 },
        );
        let hover = sample(&mut f.hover, cursor.is_some(), anim);
        let clear = sample(&mut f.clear, style == "clear", anim).clamp(0., 1.);
        let metal = sample(&mut f.metal, is_metal, anim).clamp(0., 1.);
        let visible = if mode == Transition::Materialize {
            let goal = if style == "identity" { 0. } else {
                ev.number(el, "glassVisibility", 1.).clamp(0., 1.)
            };
            if inserted {
                f.visible = Spring { initialized: true, ..Spring::default() };
            }
            f.visible.advance(goal, anim, self.delta, &mut self.animate).clamp(0., 1.)
        } else {
            sample(&mut f.visible, style != "identity", if mode == Transition::Identity { 0. } else { anim })
                .clamp(0., 1.)
        };
        if let Some((x, y)) = cursor {
            if let Some((px, py)) = f.last {
                let movement = ((px - x).powi(2) + (py - y).powi(2)).sqrt();
                f.wake = (f.wake + movement * 0.022).min(1.);
            }
            f.last = cursor;
        }
        if !enabled || (hover <= 0. && cursor.is_none()) {
            f.last = None;
            f.wake = 0.;
        }
        let mut current = 0.;
        if is_metal
            && visible > 0.
            && !flag(el, "reduceMotion")
            && ev.number(el, "metalness", 0.91) > 0.
            && ev.number(el, "flow", 0.85) > 0.
        {
            // Ambient motion is independent of hover, press and transition duration.
            let speed = ev
                .number(
                    el,
                    "flowSpeed",
                    if el.name == "Glass" { 0.48 } else { 0.24 },
                )
                .clamp(-3., 3.);
            current = (speed.abs() * 2.5).min(1.);
            if !enabled {
                f.trail = Default::default();
            }
            for wave in &mut f.trail {
                wave.age += self.delta * 0.001;
                if wave.age > 1.05 {
                    wave.energy = 0.;
                }
                self.animate |= wave.energy > 0.;
            }
            if let Some((x, y)) = cursor {
                let dist = f.last_drop.map_or(0., |(a, b)| (x - a).hypot(y - b));
                if (down && !f.down) || dist >= (area.h.min(area.w) * 0.095).clamp(6., 20.) {
                    f.trail.rotate_right(1);
                    f.trail[0] = Wave {
                        x,
                        y,
                        age: 0.,
                        energy: if down {
                            1.
                        } else {
                            (dist / 35.).clamp(0.3, 0.85)
                        },
                    };
                    f.last_drop = Some((x, y));
                    self.animate = true;
                } else if f.last_drop.is_none() {
                    f.last_drop = Some((x, y));
                }
            } else {
                f.last_drop = None;
            }
            f.wake *= (-self.delta / 230.).exp();
            if f.wake < 0.005 {
                f.wake = 0.;
            }
            self.animate |= speed != 0. || f.wake != 0.;
            f.phase =
                (f.phase + self.delta * 0.0024 * speed).rem_euclid(std::f32::consts::TAU * 10.);
        } else {
            f.wake = 0.;
            f.trail = Default::default();
            f.last_drop = None;
        }
        f.down = down;
        Ok(Response {
            trail: f.trail,
            current,
            press,
            metal,
            hover: if enabled { hover.clamp(0., 1.) } else { 0. },
            clear,
            visible,
            cursor: f.last,
            phase: f.phase,
            wake: f.wake,
        })
    }
    pub(super) fn surface(
        &mut self,
        frame: &mut Frame,
        shapes: &[paint::Contour],
        clip: Rect,
        el: &Element,
        ev: &Eval,
        opacity: f32,
    ) -> Result<(), String> {
        let Some(s) = shapes.first() else {
            return Ok(());
        };
        let active = shapes
            .iter()
            .find(|s| self.pointer.is_some_and(|(x, y)| s.r.contains(x, y)))
            .unwrap_or(s);
        let response = self.response(el, ev, active.r, true)?;
        if response.visible > 0. {
            for shape in shapes {
                frame.settle(shape.r.intersection(clip));
            }
        }
        frame.liquid(shapes, clip, el, ev, response, opacity)
    }
}
