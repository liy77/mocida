//! Material controls retain the ordinary declarative bindings. Hit rectangles
//! stay fixed while the visual surfaces expand, move or change curvature.
use super::paint::alpha;
use super::*;

pub(super) fn uses_material(el: &Element) -> bool {
    matches!(
        keyword(el, "material").as_str(),
        "liquid-glass" | "liquid-metal" | "liquid" | "metal"
    ) || (el.name != "Glass"
        && matches!(
            keyword(el, "effect").as_str(),
            "liquid-glass" | "liquid-metal"
        ))
        || (el.name == "Glass"
            && matches!(keyword(el, "effect").as_str(), "metal" | "liquid-metal"))
        || (el.name == "Glass"
            && [
                "flow",
                "flowSpeed",
                "metalness",
                "iridescence",
                "glassVisibility",
                "glassEffectID",
            ]
            .iter()
            .any(|k| find_prop(el, k).is_some()))
        || el
            .children
            .iter()
            .any(|n| matches!(n,Node::Element(child) if uses_material(child)))
}
pub(super) fn switch_key(el: &Element) -> &'static str {
    if el.name == "Toggle" {
        "isOn"
    } else if find_prop(el, "value").is_some() {
        "value"
    } else {
        "checked"
    }
}
pub(super) fn slider_key(el: &Element) -> &'static str {
    if find_prop(el, "value").is_some() {
        "value"
    } else {
        "bind"
    }
}
pub(super) fn state(el: &Element, env: &Env) -> bool {
    if matches!(el.name.as_str(), "Radio" | "RadioButton") {
        return radios::equality(el).is_some_and(|(n, _, v)| env.get(n) == Some(v.as_str()));
    }
    let k = switch_key(el);
    env.get(&signal(el, k))
        .map_or_else(|| flag(el, k), |s| s != "0")
}
pub(super) fn enabled(el: &Element, env: &Env) -> bool {
    style::bool_prop(el, "enabled").unwrap_or_else(|| env.get(&signal(el, "enabled")) != Some("0"))
}
fn caption(
    frame: &mut Frame,
    clip: Rect,
    text: &str,
    r: Rect,
    size: f32,
    color: u32,
    center: bool,
) {
    let visible = r.intersection(clip);
    if text.is_empty() || visible.w <= 0. || visible.h <= 0. {
        return;
    }
    let x = if center {
        r.x + ((r.w - line_width(text, size, true)) * 0.5).max(0.)
    } else {
        r.x
    };
    frame.labels.push(Label {
        text: text.to_owned(),
        x,
        y: r.y + (r.h - size * 1.28) * 0.5,
        size,
        color,
        bold: true,
        layout: Some((r, visible, if center { 2 } else { 1 })),
    });
}
fn cap(r: Rect, radius: f32) -> paint::Contour {
    paint::Contour {
        r,
        radius: radius.min(r.w.min(r.h) * 0.5).max(0.),
    }
}
fn fill(frame: &mut Frame, r: Rect, clip: Rect, radius: f32, c: u32) {
    frame.shape(
        r,
        clip,
        &Ink::flat(c, radius.min(r.w.min(r.h) * 0.5).max(0.)),
    )
}
impl<'a> Interaction<'a> {
    pub(super) fn material_control(
        &mut self,
        item: &Item<'a>,
        frame: &mut Frame,
        ev: &Eval,
        r: Rect,
        clip: Rect,
        opacity: f32,
    ) -> Result<bool, String> {
        let el = item.el;
        let name = el.name.as_str();
        if matches!(name, "Glass" | "Canvas" | "Scene3D" | "Scene25D") {
            return Ok(false);
        }
        let material = motion::material(ev, el);
        let default_glass = material.is_empty()
            && matches!(
                name,
                "Button"
                    | "Input"
                    | "TextField"
                    | "TextInput"
                    | "Slider"
                    | "Toggle"
                    | "Switch"
                    | "Checkbox"
                    | "Radio"
                    | "RadioButton"
                    | "ProgressBar"
                    | "SegmentedControl"
            );
        let painted = default_glass
            || matches!(
                material.as_str(),
                "liquid-glass" | "liquid" | "liquid-metal" | "metal"
            );
        let metal = matches!(material.as_str(), "liquid-metal" | "metal");
        if !painted
            && !matches!(
                name,
                "Radio"
                    | "RadioButton"
                    | "Checkbox"
                    | "Switch"
                    | "ProgressBar"
                    | "SegmentedControl"
                    | "TextInput"
            )
        {
            return Ok(false);
        }
        let kind = match name {
            "Button" | "Radio" | "RadioButton" => 7,
            "Slider" => 2,
            "Switch" | "Toggle" | "Checkbox" => 3,
            "Input" | "TextField" | "TextInput" => -5,
            "SegmentedControl" => 8,
            "ProgressBar" => 0,
            _ => {
                if painted {
                    let radius = ev.number(el, "radius", 10.);
                    self.surface(frame, &[cap(r, radius)], clip, el, ev, opacity)?;
                }
                return Ok(false);
            }
        };
        let hit = if kind == -5 && painted {
            r.inset((r.h * 0.15).min(7.))
        } else {
            r
        };
        let id = if kind != 0 {
            let id = self.target(item, hit, kind);
            self.hits[id - 1].visible = hit.intersection(clip);
            id
        } else {
            0
        };
        if kind == 8 {
            if item.children.is_empty() || item.children.iter().any(|s| s.el.name != "Segment") {
                return Err("SegmentedControl requires Segment children".into());
            }
            self.hits[id - 1].label = item
                .children
                .iter()
                .map(|s| s.label.as_str())
                .collect::<Vec<_>>()
                .join(" / ");
        }
        if kind == -5 && find_prop(el, "value").is_some() {
            self.hits[id - 1].label = ev.text(el, "value");
        }
        let enabled = enabled(el, ev.env);
        let opacity = opacity * if enabled { 1. } else { 0.48 };
        let ms = if flag(el, "reduceMotion") {
            0.
        } else {
            ev.number(el, "transition", 220.)
        };
        let mut fx = self.response(el, ev, r, id != 0 && enabled);
        if self.active != id && self.pressed {
            fx.press = 0.;
        }
        let radius = ev
            .number(
                el,
                "radius",
                if matches!(name, "Button" | "Input" | "TextField" | "TextInput") {
                    11.
                } else {
                    r.h * 0.5
                },
            )
            .clamp(0., r.h * 0.5);
        if id != 0 && self.focus == id {
            let mut ring = Ink::flat(0, radius + 3.);
            ring.stroke = if item.focus == 0 {
                0xcca2d5ff
            } else {
                item.focus
            };
            ring.width = 1.6;
            frame.shape(r.inset(-3.), clip, &ring);
        }
        let ink = if !self.dark && default_glass && name != "Button" {
            0xff15223b
        } else {
            0xfff6f9ff
        };
        let text = alpha(color(el, "color").unwrap_or(ink), opacity);
        let accent = color(el, "fillColor")
            .or_else(|| color(el, "onColor"))
            .unwrap_or(0xff248bfa);
        let transparent = color(el, "trackColor")
            .or_else(|| color(el, "offColor"))
            .unwrap_or(0x566b839e);
        let show = |f: &mut Frame, shape: paint::Contour, weight: f32| -> Result<(), String> {
            if painted && shape.r.w > 0. && shape.r.h > 0. {
                f.liquid(&[shape], clip, el, ev, fx, weight * opacity)?;
            }
            Ok(())
        };
        match name {
            "Button" => {
                let inset = -0.95 * fx.press - 0.65 * fx.hover;
                let b = r.inset(inset);
                if default_glass
                    && find_prop(el, "background").is_none()
                    && find_prop(el, "fill").is_none()
                {
                    let tint = color(el, "fillColor").unwrap_or(if self.dark {
                        0xff4075be
                    } else {
                        0xff125db2
                    });
                    fill(
                        frame,
                        b,
                        clip,
                        radius,
                        alpha(tint, opacity * if self.dark { 0.53 } else { 0.95 }),
                    );
                }
                show(frame, cap(b, radius), 1.)?;
                // Keep a legible baseline across both the studio's white and dark lobes.
                fill(
                    frame,
                    b,
                    clip,
                    radius,
                    alpha(0xff081224, opacity * if metal { 0.59 } else { 0.15 }),
                );
                caption(frame, clip, &item.label, r, item.size, text, true);
            }
            "TextInput" | "Input" | "TextField" => {
                show(frame, cap(r, radius), 1.)?;
            }
            "Slider" | "ProgressBar" => {
                let min = ev.number(el, "min", 0.);
                let max = ev.number(el, "max", 100.);
                if max <= min {
                    return Err("invalid range".into());
                }
                let t = ((ev.number(el, slider_key(el), min) - min) / (max - min)).clamp(0., 1.);
                let t = self
                    .spring(el, 0, t, if self.active == id && id != 0 { 0. } else { ms })
                    .clamp(0., 1.);
                let knob = if kind == 2 { (r.h * 0.78).min(26.) } else { 0. };
                let h = if kind == 2 {
                    (r.h * 0.25).clamp(4., 10.)
                } else {
                    r.h
                };
                let bar = Rect::new(
                    r.x + knob * 0.5,
                    r.y + (r.h - h) * 0.5,
                    (r.w - knob).max(0.),
                    h,
                );
                let x = bar.x + t * bar.w;
                fill(frame, bar, clip, h, transparent);
                let done = Rect::new(bar.x, bar.y, t * bar.w, h);
                fill(frame, done, clip, h, accent);
                if kind == 2 {
                    let k = Rect::new(x - knob * 0.5, r.y + (r.h - knob) * 0.5, knob, knob)
                        .inset(-fx.hover * 0.75);
                    fill(
                        frame,
                        k,
                        clip,
                        knob,
                        color(el, "knobColor").unwrap_or(0x9ad6eaff),
                    );
                    show(frame, cap(k, knob), 1.)?;
                } else {
                    show(frame, cap(bar, h), 0.85)?;
                }
            }
            "Toggle" | "Switch" => {
                let value = if state(el, ev.env) { 1. } else { 0. };
                let t = self.spring(el, 0, value, ms).clamp(-0.04, 1.04);
                fill(frame, r, clip, r.h, paint::mix(transparent, accent, t));
                let k = r.h - 6.;
                let stretch = 4. * t * (1. - t) * 0.32 * k;
                let knob = Rect::new(
                    r.x + 3. + (r.w - r.h - stretch) * t,
                    r.y + 3.,
                    k + stretch,
                    k,
                );
                fill(
                    frame,
                    knob,
                    clip,
                    k,
                    color(el, "knobColor").unwrap_or(0xc8f0f8ff),
                );
                show(frame, cap(knob, k), 1.)?;
            }
            "Checkbox" | "Radio" | "RadioButton" => {
                let t = self.spring(el, 0, if state(el, ev.env) { 1. } else { 0. }, ms);
                let w = r.h.min(24.);
                let box_r = Rect::new(r.x, r.y + (r.h - w) * 0.5, w, w);
                let round = if name == "Checkbox" { 6. } else { w * 0.5 };
                fill(
                    frame,
                    box_r,
                    clip,
                    round,
                    paint::mix(transparent, accent, t),
                );
                show(frame, cap(box_r, round), 0.75)?;
                if t > 0.02 {
                    if name == "Checkbox" {
                        caption(frame, clip, "✓", box_r, 16., alpha(0xffffffff, t), true)
                    } else {
                        fill(
                            frame,
                            box_r.inset(w * (0.5 - t * 0.22)),
                            clip,
                            w,
                            0xffffffff,
                        );
                    }
                }
                caption(
                    frame,
                    clip,
                    &item.label,
                    Rect::new(r.x + w + 9., r.y, r.w - w - 9., r.h),
                    item.size,
                    text,
                    false,
                );
            }
            "SegmentedControl" => {
                let count = item.children.len() as f32;
                let selected = ev.number(el, "selected", 0.).clamp(0., count - 1.);
                let pos = self.spring(el, 0, selected, ms);
                fill(frame, r, clip, radius, transparent);
                let w = r.w / count;
                let active = Rect::new(r.x + w * pos, r.y, w, r.h).inset(3.);
                fill(frame, active, clip, radius, accent);
                show(frame, cap(active, radius), 1.)?;
                if metal {
                    fill(frame, active, clip, radius, 0x93011122);
                }
                for (i, child) in item.children.iter().enumerate() {
                    caption(
                        frame,
                        clip,
                        &child.label,
                        Rect::new(r.x + w * i as f32, r.y, w, r.h),
                        item.size,
                        if default_glass
                            && !self.dark
                            && i == selected as usize
                            && color(el, "color").is_none()
                        {
                            alpha(0xffffffff, opacity)
                        } else {
                            text
                        },
                        true,
                    )
                }
            }
            _ => unreachable!(),
        }
        Ok(true)
    }
}
