//! Captured drag over a bounded shape stage. The platform view is moved,
//! never reconstructed while it owns the pointer.
use super::*;
use std::cell::Cell;

pub(super) struct MovingLayer {
    pub(super) target: usize,
    glass: usize,
    x: String,
    y: String,
    left: i32,
    top: i32,
    stage_height: i32,
    previous: Cell<Option<[i32; 2]>>,
}

pub(super) fn requested(el: &Element) -> bool {
    el.name == "MouseArea"
        && (find_prop(el, "dragXSignal").is_some() || find_prop(el, "dragYSignal").is_some())
}

impl MovingLayer {
    pub(super) fn reads(&self, name: &str) -> bool {
        self.x == name || self.y == name
    }

    fn origin(&self, form: &Form<'_>) -> [i32; 2] {
        // A flexible spacer can anchor the entire stage to the bottom.
        [
            self.left,
            form.slots[self.target]
                .bottom
                .map_or(self.top, |bottom| (form.client_height - bottom).max(0)),
        ]
    }

    fn bounds(&self, form: &Form<'_>) -> [i32; 2] {
        let c = form.controls[self.target];
        [
            (form.client_width - 2 * self.left - c.width).max(0),
            (self.stage_height - c.height).max(0),
        ]
    }

    fn frame(&self, form: &Form<'_>) -> [i32; 2] {
        let origin = self.origin(form);
        let bounds = self.bounds(form);
        let x = form
            .env
            .get(&self.x)
            .and_then(|n| n.parse::<i32>().ok())
            .unwrap_or(0);
        let y = form
            .env
            .get(&self.y)
            .and_then(|n| n.parse::<i32>().ok())
            .unwrap_or(0);
        [
            origin[0] + x.clamp(0, bounds[0]),
            origin[1] + y.clamp(0, bounds[1]),
        ]
    }

    pub(super) fn event(
        &self,
        kind: i32,
        payload: &str,
        form: &Form<'_>,
    ) -> Result<Option<[(String, i32); 2]>, &'static str> {
        if kind == ffi::UI_NATIVE_MOUSE_DRAG_END.0 as i32 {
            self.previous.set(None);
            return Ok(None);
        }
        let press = kind == ffi::UI_NATIVE_MOUSE_PRESS.0 as i32;
        if !press && kind != ffi::UI_NATIVE_MOUSE_DRAG.0 as i32 {
            return Ok(None);
        }
        let (px, py) = payload
            .split_once(',')
            .ok_or("missing captured pointer coordinates")?;
        let root = [
            px.parse::<i32>().map_err(|_| "invalid pointer X")?,
            py.parse::<i32>().map_err(|_| "invalid pointer Y")?,
        ];
        if press {
            self.previous.set(Some(root));
            return Ok(None);
        }
        let Some(last) = self.previous.get() else {
            return Ok(None);
        };
        self.previous.set(Some(root));
        let c = form.controls[self.target];
        let origin = self.origin(form);
        let bounds = self.bounds(form);
        // Base each tick on the *visible* frame. Moving past the edge doesn't
        // accrue debt; one pixel back inside starts moving the lens again.
        let current = [c.x - origin[0], c.y - origin[1]];
        let next: [i32; 2] = std::array::from_fn(|axis| {
            current[axis]
                .saturating_add(root[axis].saturating_sub(last[axis]))
                .clamp(0, bounds[axis])
        });
        Ok(Some([(self.x.clone(), next[0]), (self.y.clone(), next[1])]))
    }
}

impl<'a> Form<'a> {
    pub(super) fn push_moving(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
        height: i32,
    ) -> Result<(), String> {
        only(
            el,
            &[
                "x",
                "y",
                "width",
                "height",
                "draggable",
                "dragXSignal",
                "dragYSignal",
            ],
        )?;
        if el.positional.is_some()
            || (find_prop(el, "draggable").is_some()
                && style::bool_prop(el, "draggable") != Some(true))
        {
            return Err("native moving Glass uses a draggable MouseArea".into());
        }
        let [Node::Element(glass)] = el.children.as_slice() else {
            return Err("a moving native MouseArea needs one Glass child".into());
        };
        if glass.name != "Glass" || self.controls.len() > 1022 {
            return Err("a moving native MouseArea needs one Glass child".into());
        }
        let x_name = ident(el, "x")?;
        let y_name = ident(el, "y")?;
        for (axis, name) in [("dragXSignal", x_name), ("dragYSignal", y_name)] {
            let Some(PropValue::Expr(expr)) = find_prop(el, axis).map(|p| &p.value) else {
                return Err(format!("native moving Glass requires {axis}"));
            };
            if !self.integers.contains(name)
                || !matches!(&expr.kind,
                ExprKind::Literal(Literal::Str(s)) if matches!(s.parts.as_slice(), [StrPart::Lit(value)] if value == name))
            {
                return Err(format!(
                    "{axis} must name the same integer signal as its position"
                ));
            }
        }
        if x_name == y_name {
            return Err("moving Glass requires distinct position signals".into());
        }
        let lens_w = metric(el, "width", 0, 1, width)?;
        let lens_h = metric(el, "height", 0, 1, height)?;
        if lens_w == 0 || lens_h == 0 {
            return Err("moving Glass needs fixed dimensions inside the stack".into());
        }
        let glass_idx = self.controls.len();
        let actual_h = self.push(glass, x, y, lens_w)?;
        if actual_h != lens_h || self.controls[glass_idx].width != lens_w {
            return Err("moving Glass and MouseArea sizes must match".into());
        }
        self.slots[glass_idx].fixed_width = Some(lens_w);
        let target = self.controls.len();
        let text = CString::default();
        self.controls.push(ffi::UINativeControl {
            kind: ffi::UI_NATIVE_MOUSE_AREA.0 as i32,
            value: ffi::UI_NATIVE_MOUSE_COORDINATES.0 as i32,
            maximum: (1 << ffi::UI_NATIVE_MOUSE_PRESS.0)
                | (1 << ffi::UI_NATIVE_MOUSE_DRAG.0)
                | (1 << ffi::UI_NATIVE_MOUSE_DRAG_END.0),
            x,
            y,
            width: lens_w,
            height: lens_h,
            text: text.as_ptr(),
            ..Default::default()
        });
        self.slots.push(Slot {
            binding: Binding::None,
            fixed_width: Some(lens_w),
            label: None,
            depends_on: Vec::new(),
            trailing: None,
            bottom: None,
            text,
        });
        self.info.push(containers::root_item());
        self.min_width = self.min_width.max(2 * x + lens_w);
        self.moving.push(MovingLayer {
            target,
            glass: glass_idx,
            x: x_name.to_owned(),
            y: y_name.to_owned(),
            left: x,
            top: y,
            stage_height: height,
            previous: Cell::new(None),
        });
        Ok(())
    }

    pub(super) fn layout_moving(&mut self) {
        for layer in &self.moving {
            let [x, y] = layer.frame(self);
            self.controls[layer.target].x = x;
            self.controls[layer.target].y = y;
            self.controls[layer.glass].x = x;
            self.controls[layer.glass].y = y;
        }
    }
}
