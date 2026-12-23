//! Actual grouped radio controls with a shared integer or string model.
use super::*;
use crate::BinOp;

pub(super) struct Choice {
    pub signal: String,
    pub value: String,
    pub group: i32,
    pub page: Option<(String, String)>,
}

fn value(e: &Expr) -> Option<(bool, String)> {
    match &e.kind {
        ExprKind::Literal(Literal::Int(n)) => Some((true, i32::try_from(*n).ok()?.to_string())),
        ExprKind::Literal(Literal::Str(template)) => {
            let parts: Option<Vec<&str>> = template
                .parts
                .iter()
                .map(|p| match p {
                    StrPart::Lit(s) => Some(s.as_str()),
                    _ => None,
                })
                .collect();
            let label = parts?.concat();
            (label.len() <= 256 && !label.contains(['\r', '\n', '\0'])).then_some((false, label))
        }
        _ => None,
    }
}

pub(super) fn equality(el: &Element) -> Option<(&str, bool, String)> {
    let PropValue::Expr(e) = &find_prop(el, "selected")?.value else {
        return None;
    };
    let ExprKind::Binary {
        op: BinOp::Eq,
        lhs,
        rhs,
    } = &e.kind
    else {
        return None;
    };
    let operands = [(&**lhs, &**rhs), (&**rhs, &**lhs)];
    for (id, rhs) in operands {
        if let ExprKind::Ident(id) = &id.kind {
            if let Some((integer, literal)) = value(rhs) {
                return Some((id, integer, literal));
            }
        }
    }
    None
}

impl<'a> Form<'a> {
    pub(super) fn group_for(&mut self, name: &str, signal: &str) -> Result<i32, String> {
        let next = self.radio_groups.len() as i32 + 1;
        let (id, old) = self
            .radio_groups
            .entry(name.to_owned())
            .or_insert_with(|| (next, signal.to_owned()));
        if signal != old {
            return Err("one native radio signal per group".into());
        }
        Ok(*id)
    }

    pub(super) fn radio_choice(
        &mut self,
        el: &'a Element,
        c: &mut ffi::UINativeControl,
        label: &mut Option<&'a Expr>,
    ) -> Result<Choice, String> {
        only(
            el,
            &[
                "group", "selected", "onClick", "onChange", "enabled", "label", "width", "height",
            ],
        )?;
        if let Some(prop) = find_prop(el, "label") {
            if label.is_some() {
                return Err("native radio needs a single label".into());
            }
            if let PropValue::Expr(expr) = &prop.value {
                *label = Some(expr);
            }
        }
        if label.is_none() {
            return Err("native radio needs an accessible label".into());
        }
        let name = style::enum_member(el, "group")
            .filter(|s| !s.is_empty() && s.len() <= 64)
            .ok_or("native radio requires a static group name")?;
        let (signal, integer, choice) =
            equality(el).ok_or("native radio requires selected: signal == literal")?;
        let current = self.env.get(signal).ok_or("missing native radio signal")?;
        if self.integers.contains(signal) != integer {
            return Err("native radio selection literal and signal must have the same type".into());
        }
        let action = if find_prop(el, "onClick").is_some() {
            if find_prop(el, "onChange").is_some() {
                return Err("use one native radio handler".into());
            }
            handler(el, "onClick")?
        } else {
            handler(el, "onChange")?
        };
        if !action.params.is_empty() {
            return Err("native radio handler writes its choice, without arguments".into());
        }
        let same = match action.action() {
            Some(HandlerAction::SetInt { name, value }) => {
                integer && name == signal && value.to_string() == choice
            }
            Some(HandlerAction::SetStr { name, value }) => {
                !integer && name == signal && value == choice
            }
            _ => false,
        };
        if !same {
            return Err("native radio handler must assign its selected choice".into());
        }
        c.value = i32::from(current == choice.as_str());
        c.maximum = match find_prop(el, "enabled").map(|p| &p.value) {
            None => 0,
            Some(PropValue::Expr(e)) => match e.kind {
                ExprKind::Literal(Literal::Bool(enabled)) => i32::from(!enabled),
                _ => return Err("native radio enabled requires a literal Boolean".into()),
            },
            _ => return Err("native radio enabled requires a literal Boolean".into()),
        };
        let group = self.group_for(&name, signal)?;
        c.minimum = group;
        Ok(Choice {
            signal: signal.to_owned(),
            value: choice,
            group,
            page: None,
        })
    }

    pub(super) fn validate_radios(&self) -> Result<(), String> {
        let mut selected = HashMap::<i32, usize>::new();
        let mut values = HashSet::new();
        for (slot, control) in self.slots.iter().zip(&self.controls) {
            let Binding::Radio(choice) = &slot.binding else {
                continue;
            };
            *selected.entry(choice.group).or_default() += usize::from(control.value != 0);
            if !values.insert((choice.group, choice.value.as_str())) {
                return Err("native radio choices must be unique within a group".into());
            }
        }
        if selected.values().all(|&n| n == 1) {
            Ok(())
        } else {
            Err("native radio requires one initial selection per group".into())
        }
    }

    pub(super) fn radio_value_allowed(&self, signal: &str, next: &str) -> bool {
        if self.radio_groups.is_empty() {
            return true;
        }
        self.radio_groups
            .values()
            .filter(|(_, model)| model == signal)
            .all(|(group, _)| {
                self.slots.iter().any(|slot| {
                    matches!(&slot.binding,
                Binding::Radio(choice) if choice.group == *group && choice.value == next)
                })
            })
    }
}
