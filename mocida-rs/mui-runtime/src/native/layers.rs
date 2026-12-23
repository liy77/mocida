//! Static native composition. Background shapes are decoration, not input.
//! Declarative geometry is checked before an OS window is ever created.
use super::*;
use crate::{HAnchor, VAnchor};

pub(super) fn alignment(el: &Element) -> Option<String> {
    style::enum_member(
        el,
        if el.name == "Stack" {
            "align"
        } else {
            "alignment"
        },
    )
}

pub(super) fn valid_stack_style(el: &Element) -> bool {
    if el.name == "Stack" {
        find_prop(el, "alignment").is_none()
    } else {
        find_prop(el, "orientation").is_none() && find_prop(el, "align").is_none()
    }
}

pub(super) fn is_column(el: &Element) -> bool {
    el.name == "VStack"
        || (el.name == "Stack"
            && (find_prop(el, "orientation").is_none()
                || style::enum_member(el, "orientation").as_deref() == Some("vertical")))
}

pub(super) fn rectangle(el: &Element, c: &mut ffi::UINativeControl) -> Result<(), String> {
    only(el, &[
        "x","y","width", "height", "radius", "fill", "color", "background", "bg",
        "gradientFrom", "gradientTo", "gradientDir", "borderColor", "borderWidth",
    ])?;
    if el.positional.is_some() {
        return Err("native shapes expect named properties".into());
    }
    let color = |key| {
        style::color_prop(el, key)
            .map(|v| u32::from_be_bytes([v.a, v.r, v.g, v.b]))
            .ok_or_else(|| format!("{} needs a literal {key}", el.name))
    };
    c.minimum = metric(el, "radius", 0, 0, 512)?;
    let mut fills = ["fill", "color", "background", "bg"]
        .into_iter().filter(|p| find_prop(el, p).is_some());
    if let Some(key) = fills.next() {
        if el.name == "Gradient" || fills.next().is_some()
            || el.props.iter().any(|p| p.name.starts_with("gradient"))
        {
            return Err("native shapes need exactly one fill".into());
        }
        c.textColor = color(key)?;
        if c.textColor >> 24 != 255 || c.minimum > 32 {
            c.imageFit = ffi::UI_NATIVE_FILL_SOLID.0 as i32;
        }
    } else {
        c.textColor = color("gradientFrom")?;
        c.value = color("gradientTo")? as i32;
        c.imageFit = match style::enum_member(el, "gradientDir").as_deref() {
            None if find_prop(el, "gradientDir").is_none() => ffi::UI_NATIVE_FILL_VERTICAL,
            Some("vertical") => ffi::UI_NATIVE_FILL_VERTICAL,
            Some("horizontal") => ffi::UI_NATIVE_FILL_HORIZONTAL,
            Some("diagonal") => ffi::UI_NATIVE_FILL_DIAGONAL,
            Some("diagonalalt") => ffi::UI_NATIVE_FILL_DIAGONAL_ALT,
            Some("radial") => ffi::UI_NATIVE_FILL_RADIAL,
            Some("conic") => ffi::UI_NATIVE_FILL_CONIC,
            _ => return Err("unsupported native gradient direction".into()),
        }.0 as i32;
    }
    if find_prop(el, "borderWidth").is_some() || find_prop(el, "borderColor").is_some() {
        c.bold = color("borderColor")? as i32;
        let width = if find_prop(el, "borderWidth").is_some() {
            style::f32_prop(el, "borderWidth").filter(|v| (0.0..=512.0).contains(v))
                .ok_or("borderWidth must be a literal in 0..=512")?
        } else { 1.0 };
        c.maximum = (width * 16.0).round() as i32;
        if c.imageFit == 0 {
            c.imageFit = ffi::UI_NATIVE_FILL_SOLID.0 as i32;
        }
    }
    Ok(())
}

pub(super) struct LayerFrame {
    start: usize,
    end: usize,
    inset: i32,
    width: Option<i32>,
    horizontal: HAnchor,
}

fn horizontal_offset(anchor: &HAnchor, slack: i32) -> i32 {
    match anchor {
        HAnchor::Left => 0,
        HAnchor::Center => slack / 2,
        HAnchor::Right => slack,
    }
}

impl LayerFrame {
    pub(super) fn layout(&self, controls: &mut [ffi::UINativeControl], width: i32) {
        let available = (width - 2 * self.inset).max(1);
        let outer_width = self.width.unwrap_or(available);
        let left = self.inset + horizontal_offset(&self.horizontal, available - outer_width);
        let (_, payload) = controls.split_at_mut(self.start);
        let (item, children) = payload[..self.end - self.start].split_last_mut().unwrap();
        item.x = left;
        item.width = outer_width;
        for child in children {
            child.x = left + (outer_width - child.width) / 2;
        }
    }
}

const MOUSE_HANDLERS: &[(&[&str], i32)] = &[
    (
        &["onClick", "onRelease", "onMouseUp"],
        ffi::UI_NATIVE_MOUSE_CLICK.0 as i32,
    ),
    (
        &["onPress", "onMouseDown"],
        ffi::UI_NATIVE_MOUSE_PRESS.0 as i32,
    ),
    (
        &["onEnter", "onHover", "onMouseEnter"],
        ffi::UI_NATIVE_MOUSE_ENTER.0 as i32,
    ),
    (
        &["onLeave", "onExit", "onMouseLeave"],
        ffi::UI_NATIVE_MOUSE_LEAVE.0 as i32,
    ),
    (
        &["onMove", "onMouseMove"],
        ffi::UI_NATIVE_MOUSE_MOVE.0 as i32,
    ),
    (&["onDragStart"], ffi::UI_NATIVE_MOUSE_DRAG_START.0 as i32),
    (&["onDrag"], ffi::UI_NATIVE_MOUSE_DRAG.0 as i32),
    (&["onDragEnd"], ffi::UI_NATIVE_MOUSE_DRAG_END.0 as i32),
];

pub(super) fn mouse_mask(actions: &[(i32, HandlerAction)]) -> i32 {
    actions
        .iter()
        .map(|(event, _)| 1 << event)
        .fold(0, |mask, bit| mask | bit)
}

impl<'a> Form<'a> {
    pub(super) fn mouse_actions(&self, el: &Element) -> Result<Vec<(i32, HandlerAction)>, String> {
        let mut props = vec!["width", "height", "draggable"];
        props.extend(
            MOUSE_HANDLERS
                .iter()
                .flat_map(|(names, _)| names.iter().copied()),
        );
        only(el, &props)?;
        if el.positional.is_some() {
            return Err("native MouseArea expects named properties".into());
        }
        let draggable = match find_prop(el, "draggable").map(|p| &p.value) {
            None => false,
            Some(PropValue::Expr(e)) => match &e.kind {
                ExprKind::Literal(Literal::Bool(value)) => *value,
                _ => return Err("native MouseArea draggable needs a literal Boolean".into()),
            },
            _ => return Err("native MouseArea draggable needs a literal Boolean".into()),
        };
        let mut actions = Vec::new();
        for &(aliases, event) in MOUSE_HANDLERS {
            let mut names = aliases
                .iter()
                .copied()
                .filter(|name| find_prop(el, name).is_some());
            let Some(name) = names.next() else {
                continue;
            };
            if names.next().is_some() {
                return Err("duplicate native MouseArea event aliases".into());
            }
            if event >= ffi::UI_NATIVE_MOUSE_DRAG_START.0 as i32 && !draggable {
                return Err("native MouseArea drag handlers require draggable: true".into());
            }
            let handler = handler(el, name)?;
            if !handler.params.is_empty() {
                return Err("native MouseArea callbacks do not take coordinates".into());
            }
            match handler.action() {
                Some(action @ (HandlerAction::SetInt { .. } | HandlerAction::AddAssign { .. }))
                    if self.integers.contains(action.name()) =>
                {
                    actions.push((event, action))
                }
                _ => {
                    return Err(
                        "native MouseArea needs an integer signal increment or assignment".into(),
                    )
                }
            }
        }
        if actions.is_empty() {
            return Err("native MouseArea requires an event handler".into());
        }
        Ok(actions)
    }

    pub(super) fn push_mouse_area(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        if find_prop(el, "width").is_some() {
            return Err("stretch columns require automatic MouseArea widths".into());
        }
        let start = self.controls.len();
        let h = self.mouse_layer(el, x, y, width)?;
        let minimum = self.controls[start..self.controls.len() - 1]
            .iter()
            .map(|c| c.width)
            .max()
            .unwrap_or(1)
            .max(48);
        self.min_width = self.min_width.max(2 * x + minimum);
        self.layers.push(LayerFrame {
            start,
            end: self.controls.len(),
            inset: x,
            width: None,
            horizontal: HAnchor::Center,
        });
        Ok(h)
    }

    fn mouse_layer(&mut self, el: &'a Element, x: i32, y: i32, w: i32) -> Result<i32, String> {
        let actions = self.mouse_actions(el)?;
        let fixed_width = find_prop(el, "width")
            .map(|_| metric(el, "width", 0, 1, w))
            .transpose()?;
        let width = fixed_width.unwrap_or(w);
        let height = metric(el, "height", 44, 1, 32767)?;
        if el.children.len() > 1 {
            return Err("a native MouseArea accepts one decorative child".into());
        }
        for node in &el.children {
            let Node::Element(child) = node else {
                return Err("native MouseArea children must be static".into());
            };
            if !matches!(child.name.as_str(), "Text" | "Rectangle" | "Rect" | "Box" | "Gradient")
                || find_prop(child, "width").is_none()
            {
                return Err(
                    "native MouseArea expects fixed-width Text or Rectangle decoration".into(),
                );
            }
            let h = self.push(child, x, y, width)?;
            if h > height {
                return Err("native MouseArea child overflows its target".into());
            }
            let last = self.controls.last_mut().unwrap();
            last.y += (height - h) / 2;
            // Reserve the original child size; LayerFrame repositions it.
            self.slots.last_mut().unwrap().fixed_width = Some(last.width);
        }
        if self.controls.len() >= 1024 {
            return Err("native forms support at most 1024 controls".into());
        }
        let text = CString::default();
        self.controls.push(ffi::UINativeControl {
            kind: ffi::UI_NATIVE_MOUSE_AREA.0 as i32,
            maximum: mouse_mask(&actions),
            x,
            y,
            width,
            height,
            text: text.as_ptr(),
            ..Default::default()
        });
        self.slots.push(Slot {
            binding: Binding::Mouse(actions),
            fixed_width,
            label: None,
            depends_on: Vec::new(),
            trailing: None,
            bottom: None,
            text,
        });
        self.info.push(containers::root_item());
        Ok(height)
    }

    pub(super) fn push_layers(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        only(el, &["padding", "height", "alignment"])?;
        if el.positional.is_some() || el.children.is_empty() {
            return Err("native ZStack needs a nonempty static body".into());
        }
        if find_prop(el, "alignment").is_some() {
            let keyword = style::enum_member(el, "alignment").ok_or("invalid ZStack alignment")?;
            if !matches!(
                keyword.as_str(),
                "center"
                    | "topleading"
                    | "topleft"
                    | "top"
                    | "topcenter"
                    | "toptrailing"
                    | "topright"
                    | "leading"
                    | "left"
                    | "centerleft"
                    | "trailing"
                    | "right"
                    | "centerright"
                    | "bottomleading"
                    | "bottomleft"
                    | "bottom"
                    | "bottomcenter"
                    | "bottomtrailing"
                    | "bottomright"
            ) {
                return Err("invalid native ZStack alignment".into());
            }
        }
        let height = metric(el, "height", 0, 1, 32767)?;
        let pad = metric(el, "padding", 0, 0, 16383)?;
        let inner = width - 2 * pad;
        if height == 0 || height <= 2 * pad || inner <= 0 {
            return Err("native ZStack needs an explicit height and positive inner size".into());
        }
        let anchor = stack_layout::layer_anchor(el);
        let vertical = anchor.vertical.unwrap_or(VAnchor::Center);
        let horizontal = anchor.horizontal.unwrap_or(HAnchor::Center);
        let mut interactive = false;
        let mut saw_text = false;
        let mut saw_canvas = false;
        let mut saw_region = false;
        for node in &el.children {
            let Node::Element(child) = node else {
                return Err("dynamic native ZStack content requires SDL".into());
            };
            if moving::requested(child) {
                if interactive || saw_region || saw_text || saw_canvas {
                    return Err("a moving Glass must be the last layer above solid rectangles".into());
                }
                self.push_moving(child, x + pad, y + pad, inner, height - 2 * pad)?;
                interactive = true;
                continue;
            }
            let start = self.controls.len();
            let rect = matches!(child.name.as_str(), "Rectangle" | "Rect" | "Box" | "Gradient");
            // Native HWND/GTK stock components cannot be painted under a later shape.
            if interactive || saw_region
                || (!rect
                    && !matches!(
                        child.name.as_str(),
                        "MouseArea" | "Text" | "Canvas" | "TabBarCanvas" | "Glass"
                    ))
            {
                return Err("native ZStack expects shapes/text with one top-level overlay".into());
            }
            if rect && (saw_text || saw_canvas) {
                return Err("native ZStack shapes must precede overlay text".into());
            }
            let canvas = matches!(child.name.as_str(), "Canvas" | "TabBarCanvas");
            // A live Direct2D child and a Win32 text HWND do not share one
            // alpha-composited surface. Never claim their stacking is portable.
            if (canvas && (saw_text || saw_canvas))
                || (saw_canvas && (child.name == "Text" || !child.children.is_empty()))
            {
                return Err("native Canvas cannot overlap other Canvas or text surfaces".into());
            }
            if child.name == "Glass" {
                if saw_text || saw_canvas {
                    return Err("native ZStack Glass samples solid rectangles, not Canvas or text".into());
                }
                saw_region = true;
            }
            saw_text |= child.name == "Text";
            saw_canvas |= canvas;
            let h = if child.name == "MouseArea" {
                if child.children.iter().any(|n| {
                    matches!(n, Node::Element(e)
                    if matches!(e.name.as_str(), "Rectangle" | "Rect" | "Box" | "Gradient"))
                }) {
                    return Err("put ZStack shapes before its MouseArea".into());
                }
                interactive = true;
                self.mouse_layer(child, x + pad, y + pad, inner)?
            } else {
                self.push(child, x + pad, y + pad, inner)?
            };
            let slack = height - 2 * pad - h;
            if slack < 0 {
                return Err("native ZStack child overflows its height".into());
            }
            let offset = match vertical {
                VAnchor::Top => 0,
                VAnchor::Center => slack / 2,
                VAnchor::Bottom => slack,
            };
            let end = self.controls.len();
            for c in &mut self.controls[start..end] {
                c.y += offset;
            }
            let fixed_width = self.slots[end - 1].fixed_width;
            let required = self.controls[start..end]
                .iter()
                .take(end - start - 1)
                .map(|c| c.width)
                .max()
                .unwrap_or(1);
            self.min_width = self
                .min_width
                .max(2 * (x + pad) + fixed_width.unwrap_or(required.max(48)));
            self.layers.push(LayerFrame {
                start,
                end,
                width: fixed_width,
                inset: x + pad,
                horizontal,
            });
        }
        Ok(height)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const EXAMPLE: &str = include_str!("../../../../mui/examples/native_layers.mui");

    #[test]
    fn moving_glass_updates_authored_position_and_clamps_on_drag_without_click() {
        let src = include_str!("../../../../mui/examples/native_moving_glass.mui");
        let doc = mui_syntax::parse(src);
        let cfg = crate::window_config(&doc, "MovingGlass");
        let mut form = Form::prepare(&doc, &cfg).expect("moving lens should preflight");
        let mouse = form.controls.iter().position(|c| c.kind == ffi::UI_NATIVE_MOUSE_AREA.0 as i32).unwrap();
        let start = form.controls[mouse];
        assert_eq!(form.controls[mouse-1].kind, ffi::UI_NATIVE_MATERIAL_REGION.0 as i32);
        assert_eq!(start.x, 24 + 14);
        assert_eq!(form.controls[mouse-1].x, start.x);
        form.event(mouse, ffi::UI_NATIVE_MOUSE_PRESS.0 as i32, "88,115").unwrap();
        form.event(mouse, ffi::UI_NATIVE_MOUSE_DRAG.0 as i32, "140,130").unwrap();
        assert_eq!(form.controls[mouse].x, start.x + 52);
        assert_eq!(form.controls[mouse-1].y, start.y + 15);
        assert_eq!(form.env.get("lensX"), Some("66"));
        form.event(mouse, ffi::UI_NATIVE_MOUSE_DRAG.0 as i32, "999,999").unwrap();
        assert_eq!(form.controls[mouse].x + start.width, cfg.width - 24);
        assert_eq!(form.controls[mouse].y, start.y - 38 + 160 - start.height);
        form.event(mouse, ffi::UI_NATIVE_MOUSE_DRAG.0 as i32, "998,998").unwrap();
        assert_eq!(form.controls[mouse].x + start.width, cfg.width - 25);
        form.event(mouse, ffi::UI_NATIVE_MOUSE_DRAG_END.0 as i32, "998,998").unwrap();
        assert!(form.event(mouse, ffi::UI_NATIVE_MOUSE_DRAG.0 as i32, "11,22").is_ok());
        assert_eq!(form.controls[mouse].x + start.width, cfg.width - 25);
        assert_eq!(form.env.get("takes"), Some("0"));
    }

    #[test]
    fn native_layer_geometry_and_action_survive_resize() {
        let doc = mui_syntax::parse(EXAMPLE);
        let cfg = crate::window_config(&doc, "Layers");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls.len(), 6);
        assert_eq!((form.controls[1].x, form.controls[1].width), (25, 370));
        assert_eq!((form.controls[2].x, form.controls[2].width), (178, 64));
        assert_eq!((form.controls[4].x, form.controls[4].width), (138, 144));
        form.layout(520, 280);
        assert_eq!((form.controls[1].x, form.controls[1].width), (25, 470));
        assert_eq!((form.controls[2].x, form.controls[2].width), (228, 64));
        assert_eq!((form.controls[3].x, form.controls[4].x), (191, 188));
        form.event(4, 1, "").unwrap();
        assert_eq!(form.slots[0].text.to_str().unwrap(), "Hits: 1");
    }

    #[test]
    fn complex_layer_styles_do_not_silently_enter_native() {
        for (before, after) in [
            ("radius: 32", "radius: 513"),
            ("#2266aa", "hits"),
            ("height: 145", "height: 80"),
            ("onClick: { hits += 1 }", "onDrag: { hits += 1 }"),
            ("alignment: center", "alignment: typo"),
            ("width: 138", "width: 200"),
        ] {
            let doc = mui_syntax::parse(&EXAMPLE.replace(before, after));
            let cfg = crate::window_config(&doc, "Layers");
            assert!(Form::prepare(&doc, &cfg).is_err(), "{after}");
        }
    }
}
