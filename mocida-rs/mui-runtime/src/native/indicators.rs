//! Fail-closed MUI adapters for determinate progress and native checkboxes.
use super::*;

const PROGRESS_MAX: i32 = 10_000;

fn literal_number(e: &Expr) -> Option<f32> {
    let n = match &e.kind {
        ExprKind::Literal(Literal::Int(n)) => *n as f32,
        ExprKind::Literal(Literal::Float(n)) => *n as f32,
        _ => return None,
    };
    n.is_finite().then_some(n)
}

pub(super) fn progress_value(value: f32, max: f32) -> i32 {
    ((value / max).clamp(0.0, 1.0) * PROGRESS_MAX as f32).round() as i32
}

impl<'a> Form<'a> {
    pub(super) fn progress(
        &self,
        el: &'a Element,
        c: &mut ffi::UINativeControl,
    ) -> Result<Binding, String> {
        only(el, &["width", "height", "value", "max"])?;
        if el.positional.is_some() {
            return Err("use a separate label for native progress".into());
        }
        let max = match find_prop(el, "max").map(|p| &p.value) {
            None => 1.0,
            Some(PropValue::Expr(e)) => literal_number(e)
                .filter(|v| *v > 0.0)
                .ok_or("native progress max must be a positive number")?
                .max(0.0001),
            _ => return Err("invalid native progress maximum".into()),
        };
        let mut binding = Binding::None;
        let value = match find_prop(el, "value").map(|p| &p.value) {
            None => 0.0,
            Some(PropValue::Expr(e)) => {
                if let ExprKind::Ident(name) = &e.kind {
                    if !self.integers.contains(name) {
                        return Err("native progress must reference an integer signal".into());
                    }
                    binding = Binding::Progress(name.clone(), max);
                    self.env
                        .get(name)
                        .and_then(|v| v.parse::<i32>().ok())
                        .ok_or("missing progress signal")? as f32
                } else {
                    literal_number(e).ok_or("native progress expects a number or direct signal")?
                }
            }
            _ => return Err("invalid native progress value".into()),
        };
        c.maximum = PROGRESS_MAX;
        c.value = progress_value(value, max);
        Ok(binding)
    }

    pub(super) fn checkbox(
        &self,
        el: &'a Element,
        c: &mut ffi::UINativeControl,
        label: &mut Option<&'a Expr>,
    ) -> Result<Binding, String> {
        only(el, &["label", "value", "checked", "onChange", "onClick"])?;
        if let Some(prop) = find_prop(el, "label") {
            if label.is_some() {
                return Err("choose a positional or named native checkbox label".into());
            }
            match &prop.value {
                PropValue::Expr(e) => *label = Some(e),
                _ => return Err("invalid native checkbox label".into()),
            }
        }
        c.fontSize = 14;
        self.check_state(el, c)
    }

    // Checkbox and Switch both read value one-way. A click only changes
    // a signal through the authored action, unlike a two-way Toggle.
    pub(super) fn check_state(
        &self,
        el: &'a Element,
        c: &mut ffi::UINativeControl,
    ) -> Result<Binding, String> {
        let model = find_prop(el, "value");
        let fallback = find_prop(el, "checked");
        if model.is_some() && fallback.is_some() {
            return Err("choose value or checked for a native check control".into());
        }
        let mut source = None;
        c.maximum = 1;
        if let Some(prop) = model.or(fallback) {
            let PropValue::Expr(e) = &prop.value else {
                return Err("invalid native check value".into());
            };
            c.value = match &e.kind {
                ExprKind::Literal(Literal::Bool(b)) => i32::from(*b),
                ExprKind::Ident(n) if model.is_some() && self.integers.contains(n) => {
                    source = Some(n.clone());
                    i32::from(
                        self.env
                            .get(n)
                            .and_then(|v| v.parse::<i32>().ok())
                            .ok_or("missing check value")?
                            != 0,
                    )
                }
                _ => return Err("unsupported native check binding".into()),
            };
        }
        let change = find_prop(el, "onChange").is_some();
        let click = find_prop(el, "onClick").is_some();
        if change && click {
            return Err("choose onChange or onClick for a native check control".into());
        }
        let action = if change || click {
            let h = handler(el, if change { "onChange" } else { "onClick" })?;
            if !h.params.is_empty() {
                return Err("native check callbacks cannot accept parameters".into());
            }
            let a = h.action().ok_or("unsupported native check action")?;
            match &a {
                HandlerAction::SetInt { name, .. } | HandlerAction::AddAssign { name, .. }
                    if self.integers.contains(name) =>
                {
                    Some(a)
                }
                _ => return Err("native check callback must update an integer signal".into()),
            }
        } else {
            None
        };
        Ok(Binding::Check { source, action })
    }
}
