//! Material controls retain the ordinary declarative bindings. Hit rectangles
//! stay fixed while the visual surfaces expand, move or change curvature.
use super::paint::alpha;
use super::*;

pub(super) fn uses_material(el: &Element) -> bool {
    (el.name == "Button" && matches!(&*keyword(el, "variant"), "glass" | "glassprominent"))
    || matches!(
        &*keyword(el, "material"),
        "liquid-glass" | "liquid-metal" | "liquid" | "metal"
    ) || (el.name != "Glass"
        && matches!(
            &*keyword(el, "effect"),
            "liquid-glass" | "liquid-metal"
        ))
        || (el.name == "Glass"
            && matches!(&*keyword(el, "effect"), "metal" | "liquid-metal"))
        || (el.name == "Glass"
            && [
                "flow",
                "flowSpeed",
                "metalness",
                "iridescence",
                "glassVisibility",
                "glassEffectID",
                "glassStyle",
                "glassShape",
                "glassGroup",
                "glassUnion",
                "glassTransition",
                "glassShadow",
                "glassAppearance",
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
/// `variant: "capsule"` draws a thick track with the knob inside it.
pub(super) fn capsule(el: &Element) -> bool {
    el.name == "Slider" && (keyword(el, "variant") == "capsule" || keyword(el, "variant") == "stepped")
}
/// The knob's diameter and the distance from each end to its center at either extreme. The
/// pointer math must use the same numbers as the drawing, or the knob runs away from it.
pub(super) fn slider_geometry(el: &Element, r: Rect) -> (f32, f32) {
    if el.name == "Waveform" {
        return (0., 0.);
    }
    if keyword(el, "variant") == "stepped" {
        return (r.h, r.h * 0.5);
    }
    if capsule(el) {
        let knob = (r.h - 6.).max(2.);
        (knob, 3. + knob * 0.5)
    } else {
        let knob = (r.h * 0.78).min(26.);
        let knob_w = (knob * 1.45).min(38.);
        (knob, knob_w * 0.5)
    }
}
pub(super) fn state(el: &Element, env: &Env) -> bool {
    if matches!(el.name.as_str(), "Radio" | "RadioButton") {
        return radios::equality(el).is_some_and(|(n, _, v)| env.get(n) == Some(v.as_str()));
    }
    let k = switch_key(el);
    env.get(&signal_ref(el, k))
        .map_or_else(|| flag(el, k), |s| s != "0")
}
pub(super) fn enabled(el: &Element, env: &Env) -> bool {
    style::bool_prop(el, "enabled").unwrap_or_else(|| env.get(&signal_ref(el, "enabled")) != Some("0"))
}
fn face_of(el: &Element) -> String {
    face(el)
}

fn caption(
    frame: &mut Frame,
    clip: Rect,
    text: &str,
    r: Rect,
    size: f32,
    color: u32,
    center: bool,
    font: String,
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
    frame.labels.push(Label { rich: None,
        text: text.to_owned(),
        x,
        y: r.y + (r.h - size * 1.28) * 0.5,
        size,
        color,
        bold: true,
        font,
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
        if let Some(flat) = item.paint.get().and_then(|s| s.flat) {
            let id = self.target(item, r, 7);
            self.hits[id - 1].visible = r.intersection(clip);
            let radius = flat.radius.clamp(0., r.h * 0.5);
            if self.focus == id {
                let mut ring = Ink::flat(0, radius + 3.);
                ring.stroke = if item.focus == 0 {
                    ev.comfort.accent.map_or(0xcca2d5ff, |c| alpha(c, 0.8))
                } else {
                    item.focus
                };
                ring.width = 1.6;
                frame.shape(r.inset(-3.), clip, &ring);
            }
            let (press, hover) = if flat.plain && self.browser && self.moving && !self.pressed {
                self.held_response(el)
            } else {
                let fx = self.response(el, ev, r, flat.enabled)?;
                (fx.press, fx.hover)
            };
            let ink = flat.ink.unwrap_or(if self.dark { 0xffffffff } else { 0xff15171b });
            let lit = (0.08 * hover + 0.08 * press).clamp(0., 0.16);
            if lit > 0. && find_prop(el, "hoverBackground").is_none() {
                fill(frame, r, clip, radius, alpha(ink, opacity * lit));
            }
            let text = alpha(ink, opacity * if flat.enabled { 1. } else { 0.48 });
            // Invisible captions only name the button for assistive technology.
            if self.browser && ink >> 24 == 0 && ink != AUTO_INK {
                return Ok(true);
            }
            let font = item.paint.get().map(|s| s.face.clone()).unwrap_or_default();
            if let Some(lead) = flat.lead {
                let area = Rect::new(r.x + lead, r.y, (r.w - lead).max(1.), r.h);
                caption(frame, clip, &item.label, area, item.size, text, false, font);
            } else {
                caption(frame, clip, &item.label, r, item.size, text, true, font);
            }
            return Ok(true);
        }
        // `variant: "flat"` keeps the authored background and border without glass.
        if keyword(el, "variant") == "flat"
            && matches!(name, "Button" | "Input" | "TextField" | "TextInput")
        {
            let kind = if name == "Button" { 7 } else { -5 };
            let id = self.target(item, r, kind);
            self.hits[id - 1].visible = r.intersection(clip);
            if kind == -5 && find_prop(el, "value").is_some() {
                self.hits[id - 1].label = ev.text(el, "value");
            }
            let enabled = enabled(el, ev.env);
            let radius = ev.number(el, "radius", 0.).clamp(0., r.h * 0.5);
            if self.focus == id {
                let mut ring = Ink::flat(0, radius + 3.);
                ring.stroke = if item.focus == 0 {
                    ev.comfort.accent.map_or(0xcca2d5ff, |c| alpha(c, 0.8))
                } else {
                    item.focus
                };
                ring.width = 1.6;
                frame.shape(r.inset(-3.), clip, &ring);
            }
            if kind == 7 {
                let fx = self.response(el, ev, r, enabled)?;
                let ink = color(el, "textColor")
                    .or_else(|| color(el, "color"))
                    .unwrap_or(if self.dark { 0xffffffff } else { 0xff15171b });
                let lit = (0.08 * fx.hover + 0.08 * fx.press).clamp(0., 0.16);
                if lit > 0. && find_prop(el, "hoverBackground").is_none() {
                    fill(frame, r, clip, radius, alpha(ink, opacity * lit));
                }
                let text = alpha(ink, opacity * if enabled { 1. } else { 0.48 });
                if keyword(el, "align") == "left" {
                    let lead = ev.number(el, "paddingLeft", 12.);
                    let area = Rect::new(r.x + lead, r.y, (r.w - lead).max(1.), r.h);
                    caption(frame, clip, &item.label, area, item.size, text, false, face_of(el));
                } else {
                    caption(frame, clip, &item.label, r, item.size, text, true, face_of(el));
                }
            }
            return Ok(true);
        }
        let material = motion::material(ev, el);
        let glass_button = name == "Button" && !matches!(material.as_str(), "metal" | "liquid-metal")
            && matches!(&*keyword(el, "variant"), "glass" | "glassprominent");
        // A field that authors its own `background` (`#00000000` inside a composer, a solid search
        // box) is that surface; the default glass over it would hide the colour that was asked for.
        let own_surface = matches!(name, "Input" | "TextField" | "TextInput")
            && (find_prop(el, "background").is_some() || find_prop(el, "fill").is_some());
        let default_glass = material.is_empty() && !glass_button && !own_surface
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
        let painted = default_glass || glass_button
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
        let mut fx = self.response(el, ev, r, id != 0 && enabled)?;
        if self.active != id && self.pressed {
            fx.press = 0.;
        }
        let radius = ev
            .number(
                el,
                "radius",
                if !glass_button && matches!(name, "Button" | "Input" | "TextField" | "TextInput") {
                    11.
                } else {
                    r.h * 0.5
                },
            )
            .clamp(0., r.h * 0.5);
        if id != 0 && self.focus == id {
            let mut ring = Ink::flat(0, radius + 3.);
            ring.stroke = if item.focus == 0 {
                ev.comfort.accent.map_or(0xcca2d5ff, |c| alpha(c, 0.8))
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
        // Icon glyphs with no colour of their own take the one that reads on the backdrop.
        let icon = !item.label.is_empty() && item.label.chars().all(|c| ('\u{E000}'..='\u{F8FF}').contains(&c));
        let ink = if icon { frame.auto_ink(r) } else { ink };
        let text = alpha(color(el, "textColor").or_else(|| color(el, "color")).unwrap_or(ink), opacity);
        let accent = color(el, "fillColor")
            .or_else(|| color(el, "onColor"))
            .or(ev.comfort.accent)
            .unwrap_or(0xff248bfa);
        let transparent = color(el, "trackColor")
            .or_else(|| color(el, "offColor"))
            .unwrap_or(if ev.comfort.accent.is_some() { 0x33ffffff } else { 0x566b839e });
        let show = |f: &mut Frame, shape: paint::Contour, weight: f32| -> Result<(), String> {
            if painted && shape.r.w > 0. && shape.r.h > 0. {
                f.liquid(&[shape], clip, el, ev, fx, weight * opacity)?;
            }
            Ok(())
        };
        match name {
            // `variant: "row"`: a menu row on a glass panel. No surface of its own, a soft
            // highlight under the pointer, the label leading, and a check when `checked: true`.
            // Without a label it draws nothing: a layer that closes a menu when tapped outside.
            "Button" if keyword(el, "variant") == "row" && item.label.is_empty() => {}
            "Button" if keyword(el, "variant") == "row" => {
                let lit = (0.12 * fx.hover + 0.10 * fx.press).min(0.22);
                fill(frame, r.inset(1.), clip, radius, alpha(0xffffffff, opacity * lit));
                let y = r.y + (r.h - item.size * 1.28) * 0.5;
                let lead = if flag(el, "checked") {
                    frame.labels.push(Label { rich: None,
                        text: "✓".into(),
                        x: r.x + 12.,
                        y,
                        size: item.size,
                        color: alpha(color(el, "fillColor").or(ev.comfort.accent).unwrap_or(0xff8fd8ff), opacity),
                        bold: true,
                        font: face_of(el),
                        layout: Some((r, r.intersection(clip), 1)),
                    });
                    r.x + 34.
                } else if find_prop(el, "paddingLeft").is_some() {
                    // A row with an authored gutter, for an icon of its own.
                    r.x + ev.number(el, "paddingLeft", 12.)
                } else {
                    // Compact action buttons have no leading checkmark gutter.
                    let width = line_width(&item.label, item.size, item.bold);
                    if item.label.chars().count() <= 2 || width + 48. > r.w {
                        r.x + ((r.w - width) * 0.5).max(0.)
                    } else {
                        r.x + 34.
                    }
                };
                {
                    let area = Rect::new(lead, r.y, (r.x + r.w - lead).max(1.), r.h);
                    frame.labels.push(Label { rich: None,
                        text: item.label.clone(),
                        x: lead,
                        y,
                        size: item.size,
                        color: text,
                        bold: item.bold,
                        font: face_of(el),
                        layout: Some((area, area.intersection(clip), 1)),
                    });
                }
            }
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
                if glass_button {
                    let foreground = color(el, "textColor").or_else(|| color(el, "color"))
                        .unwrap_or_else(|| frame.auto_ink(b));
                    caption(frame, clip, &item.label, r, item.size, alpha(foreground, opacity), true, face_of(el));
                    return Ok(true);
                }
                // Keep a legible baseline across both the studio's white and dark lobes.
                fill(
                    frame,
                    b,
                    clip,
                    radius,
                    alpha(0xff081224, opacity * if metal { 0.59 } else { 0.15 }),
                );
                caption(frame, clip, &item.label, r, item.size, text, true, face_of(el));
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
                // A held knob follows the pointer exactly and settles on the step once released.
                let stepped = kind == 2 && keyword(el, "variant") == "stepped";
                let duration = ms;
                let t = match self.fluid {
                    Some((f, held)) if stepped && f == id && id != 0 =>
                        self.spring(el, 0, held, duration.min(95.)),
                    Some((f, held)) if f == id && id != 0 => self.spring(el, 0, held, 0.),
                    _ => self.spring(el, 0, t, ms),
                }
                .clamp(0., 1.);
                if stepped {
                    // The knob and the lit part of the track share the spring and hit geometry.
                    let (d, pad) = slider_geometry(el, r);
                    let span = (r.w - 2. * pad).max(0.);
                    let x = r.x + pad + t * span;
                    let track = Rect::new(r.x, r.y + d * 0.11, r.w, d * 0.78);
                    fill(frame, track, clip, d, transparent);
                    fill(frame, Rect::new(track.x, track.y, x - track.x + track.h * 0.5, track.h), clip, d, accent);
                    let steps = (max - min).round().clamp(1., 16.) as usize;
                    for i in 0..=steps {
                        let px = r.x + pad + span * i as f32 / steps as f32;
                        if (px - x).abs() > pad {
                            let dot = Rect::new(px - 2., r.y + pad - 2., 4., 4.);
                            fill(frame, dot, clip, 2., if px < x { 0xafffffff } else { 0x688fa5ca });
                        }
                    }
                    show(frame, cap(track, d), 0.55)?;
                    let k = Rect::new(x - pad, r.y, d, d);
                    fill(frame, k, clip, d, 0xcde5f3ff);
                    fill(frame, k.inset(1.5), clip, d, color(el, "knobColor").unwrap_or(0xf6acceff));
                    show(frame, cap(k, d), 0.72)?;
                    // Preserve the thumb's colour over the filled and the unfilled track.
                    fill(frame, k.inset(1.5), clip, d, 0x90bfdeff);
                    fill(frame, Rect::new(x - d * 0.22, r.y + d * 0.13, d * 0.44, d * 0.09), clip, d, 0x96ffffff);
                    return Ok(true);
                }
                if kind == 2 && capsule(el) {
                    let (knob, pad) = slider_geometry(el, r);
                    let x = r.x + pad + t * (r.w - 2. * pad).max(0.);
                    fill(frame, r, clip, r.h, transparent);
                    let done = Rect::new(r.x, r.y, x + knob * 0.5 + 3. - r.x, r.h);
                    fill(frame, done, clip, r.h, accent);
                    let k = Rect::new(x - knob * 0.5, r.y + 3., knob, knob).inset(-fx.hover * 0.5);
                    fill(frame, k, clip, knob, color(el, "knobColor").unwrap_or(0xf4f8faff));
                    show(frame, cap(r, r.h), 0.85)?;
                    show(frame, cap(k, knob), 1.)?;
                    return Ok(true);
                }
                let knob = if kind == 2 { slider_geometry(el, r).0 } else { 0. };
                let knob_w = if kind == 2 { (knob * 1.45).min(38.) } else { 0. };
                let knob_h = if kind == 2 { (knob * 0.82).clamp(16., 22.) } else { 0. };
                let h = if kind == 2 {
                    (r.h * 0.20).clamp(5., 7.)
                } else {
                    r.h
                };
                let bar = Rect::new(
                    r.x + knob_w * 0.5,
                    r.y + (r.h - h) * 0.5,
                    (r.w - knob_w).max(0.),
                    h,
                );
                let x = bar.x + t * bar.w;
                fill(frame, bar, clip, h, transparent);
                let done = Rect::new(bar.x, bar.y, (t * bar.w).max(h * 0.5), h);
                fill(frame, done, clip, h, accent);
                show(frame, cap(bar, h), if kind == 2 { 0.65 } else { 0.85 })?;
                if kind == 2 {
                    let k = Rect::new(x - knob_w * 0.5, r.y + (r.h - knob_h) * 0.5, knob_w, knob_h)
                        .inset(-fx.hover * 0.75);
                    fill(
                        frame,
                        k,
                        clip,
                        knob_h,
                        color(el, "knobColor").unwrap_or(0xf4f8faff),
                    );
                    show(frame, cap(k, knob_h), 1.)?;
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
                        caption(frame, clip, "✓", box_r, 16., alpha(0xffffffff, t), true, face_of(el))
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
                    face_of(el),
                );
            }
            "SegmentedControl" => {
                let count = item.children.len() as f32;
                let raw = ev.number(el, "selected", 0.);
                let none = raw < 0. || raw > count - 1.;
                let selected = raw.clamp(0., count - 1.);
                let pos = match self.fluid {
                    Some((f, held)) if f == id && id != 0 => self.spring(el, 0, held, 0.),
                    _ => self.spring(el, 0, selected, ms),
                };
                fill(frame, r, clip, radius, transparent);
                let w = r.w / count;
                if !none {
                    let active = Rect::new(r.x + w * pos, r.y, w, r.h).inset(3.);
                    fill(frame, active, clip, radius, accent);
                    show(frame, cap(active, radius), 1.)?;
                    if metal {
                        fill(frame, active, clip, radius, 0x93011122);
                    }
                }
                // Any accent can be under the chosen label: its colour follows what is painted there.
                let named = color(el, "textColor").or_else(|| color(el, "color")).is_some();
                let tinted = color(el, "fillColor").or(ev.comfort.accent).is_some();
                for (i, child) in item.children.iter().enumerate() {
                    let ink = if tinted && !named && !none && i == selected as usize {
                        let on = Rect::new(r.x + w * i as f32, r.y, w, r.h).inset(3.);
                        alpha(frame.auto_ink(on.intersection(clip)), opacity)
                    } else if default_glass
                        && !self.dark
                        && !none
                        && i == selected as usize
                        && color(el, "color").is_none()
                    {
                        alpha(0xffffffff, opacity)
                    } else {
                        text
                    };
                    let cell = Rect::new(r.x + w * i as f32, r.y, w, r.h);
                    // `icon:` on a Segment sits beside its label, the pair centred as one.
                    let icon = style::string_prop(child.el, "icon").unwrap_or_default();
                    if icon.is_empty() {
                        caption(frame, clip, &child.label, cell, item.size, ink, true, face_of(child.el));
                        continue;
                    }
                    let glyph = (item.size * 1.3).ceil();
                    let gap = if child.label.is_empty() { 0. } else { 6. };
                    let words = if child.label.is_empty() {
                        0.
                    } else {
                        line_width(&child.label, item.size, true)
                    };
                    let left = cell.x + ((cell.w - glyph - gap - words) * 0.5).max(0.);
                    caption(frame, clip, &icon, Rect::new(left, cell.y, glyph, cell.h), item.size * 1.15, ink, true, face_of(child.el));
                    caption(frame, clip, &child.label, Rect::new(left + glyph + gap, cell.y, words, cell.h), item.size, ink, false, face_of(child.el));
                }
            }
            _ => unreachable!(),
        }
        Ok(true)
    }
}
