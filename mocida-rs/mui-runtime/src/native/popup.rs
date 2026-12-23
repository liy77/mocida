//! One non-modal overlay, positioned in client coordinates.
use super::*;

impl<'a> Form<'a> {
    pub(super) fn push_popup(&mut self, el: &'a Element) -> Result<(), String> {
        only(
            el,
            &[
                "visible",
                "x",
                "y",
                "width",
                "height",
                "background",
                "padding",
                "gap",
            ],
        )?;
        if el.positional.is_some() || el.children.is_empty() {
            return Err("native Popup needs a nonempty static body".into());
        }
        if self.controls.iter().any(|c| {
            c.kind == ffi::UI_NATIVE_VIDEO.0 as i32
                || c.kind == ffi::UI_NATIVE_WEBVIEW.0 as i32
                || c.kind == ffi::UI_NATIVE_CANVAS.0 as i32
                || c.kind == ffi::UI_NATIVE_DIALOG.0 as i32
        }) {
            return Err("a native Popup cannot overlap a separate surface or dialog".into());
        }
        #[cfg(feature = "native-scene3d")]
        if self.scene.is_some() {
            return Err("a native Popup cannot overlap a Scene3D viewport".into());
        }
        let x = metric(el, "x", 0, 0, 32767)?;
        let y = metric(el, "y", 0, 0, 32767)?;
        let width = metric(el, "width", 0, 1, 32767)?;
        let height = metric(el, "height", 0, 1, 32767)?;
        let menu = el.name == "Menu";
        let pad = metric(el, "padding", if menu { 12 } else { 0 }, 0, 16383)?;
        let gap = metric(el, "gap", if menu { 6 } else { 0 }, 0, 32767)?;
        if width <= 2 * pad
            || height <= 2 * pad
            || find_prop(el, "x").is_none()
            || find_prop(el, "y").is_none()
        {
            return Err(
                "native Popup needs explicit x, y, width and height with space for content".into(),
            );
        }
        let fill = if find_prop(el, "background").is_some() {
            let c = style::color_prop(el, "background")
                .filter(|c| c.a == 255)
                .ok_or("a glass panel tint must be an opaque color")?;
            u32::from_be_bytes([255, c.r, c.g, c.b])
        } else if self.dark {
            0xff24354e
        } else {
            0xffe1edfc
        };
        let (visible, binding) = match find_prop(el, "visible").map(|p| &p.value) {
            None => (true, Binding::None),
            Some(PropValue::Expr(e)) => match &e.kind {
                ExprKind::Literal(Literal::Bool(flag)) => (*flag, Binding::None),
                ExprKind::Ident(name) if self.integers.contains(name) => (
                    self.env.get(name) != Some("0"),
                    Binding::Number(name.clone()),
                ),
                _ => return Err("native Popup visible needs a boolean or integer signal".into()),
            },
            _ => return Err("unsupported native Popup visibility".into()),
        };
        let index = self.container(
            ffi::UINativeControl {
                kind: ffi::UI_NATIVE_POPUP.0 as i32,
                x,
                y,
                width,
                height,
                textColor: fill,
                value: i32::from(visible),
                maximum: 1,
                ..Default::default()
            },
            containers::root_item(),
            binding,
        )?;
        self.slots[index].fixed_width = Some(width);
        let mut row = pad;
        for node in &el.children {
            let Node::Element(child) = node else {
                return Err("native Popup needs static child controls".into());
            };
            if menu {
                if child.name != "MenuItem" || find_prop(child, "onSelect").is_none() {
                    return Err("Menu needs MenuItem children with onSelect actions".into());
                }
            } else if !matches!(child.name.as_str(), "Text" | "Button")
                || find_prop(child, "width").is_none()
            {
                return Err("native Popup expects fixed-width Text or Button children".into());
            }
            let slot = self.slots.len();
            row += self.push(child, pad, row, width - 2 * pad)?;
            if row > height - pad {
                return Err("native Popup content exceeds card height".into());
            }
            row += gap;
            self.info[slot].parent = index as i32;
            self.slots[slot].fixed_width = Some(self.controls[slot].width);
        }
        self.min_width = self.min_width.max(x + width);
        self.min_height = self.min_height.max(y + height);
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const EXAMPLE: &str = include_str!("../../../../mui/examples/native_popup.mui");

    #[test]
    fn menu_items_update_the_selection_and_dismiss_the_panel() {
        let doc = mui_syntax::parse(include_str!("../../../../mui/examples/native_menu.mui"));
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "GlassMenu");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        let panel = form
            .controls
            .iter()
            .position(|c| c.kind == ffi::UI_NATIVE_POPUP.0 as i32)
            .unwrap();
        let trigger = form
            .slots
            .iter()
            .position(|s| s.text.as_bytes() == b"Choose finish")
            .unwrap();
        form.event(trigger, 1, "").unwrap();
        assert_eq!(form.controls[panel].value, 1);
        form.layout(720, 490);
        assert_eq!(form.controls[panel + 2].width, 264);
        form.event(panel + 2, 1, "").unwrap();
        assert_eq!(form.env.get("finish"), Some("Gold"));
        assert_eq!(form.controls[panel].value, 0);
    }

    #[test]
    fn popup_toggles_and_preserves_fixed_coordinates_while_spinner_stays_square() {
        let doc = mui_syntax::parse(EXAMPLE);
        let cfg = crate::window_config(&doc, "ExportStatus");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls[0].kind, ffi::UI_NATIVE_SPINNER.0 as i32);
        assert_eq!(form.controls[4].kind, ffi::UI_NATIVE_POPUP.0 as i32);
        assert_eq!(form.controls[4].value, 0);
        assert_eq!(form.info[6].parent, 4);
        form.event(2, 1, "").unwrap();
        assert_eq!(form.controls[4].value, 1);
        form.layout(640, 480);
        let c = &form.controls;
        assert_eq!((c[0].width, c[0].height), (32, 32));
        assert_eq!((c[4].x, c[4].y, c[4].width), (64, 120, 292));
        assert_eq!((c[6].x, c[6].y), (16, 52));
        form.event(6, 1, "").unwrap();
        assert_eq!(form.controls[4].value, 0);
    }

    #[test]
    fn popup_and_spinner_reject_unsupported_layout_and_styles() {
        for (old, new) in [
            ("radius: 16", "radius: 2"),
            ("radius: 16", "speed: 8"),
            ("radius: 16", "radius: 16, width: 52"),
            ("x: 64", "x: 600"),
            ("height: 104", "height: 68"),
            ("width: 260", "width: 300"),
            ("#e1edfc", "#e1edfcaa"),
            ("visible: details", "visible: missing"),
            ("gap: 8", "shadow: 4"),
        ] {
            assert!(EXAMPLE.contains(old));
            let doc = mui_syntax::parse(&EXAMPLE.replace(old, new));
            let cfg = crate::window_config(&doc, "ExportStatus");
            assert!(Form::prepare(&doc, &cfg).is_err(), "{new}");
        }
    }
}
