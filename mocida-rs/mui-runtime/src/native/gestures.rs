//! Resolves the SDL-free primary-pointer recognizer's events onto MUI signals.
use super::*;

const ROUTES: &[(&[&str], u32)] = &[
    (&["onTap", "onClick"], ffi::UI_NATIVE_TAP.0 as u32),
    (
        &["onDoubleTap", "onDoubleClick"],
        ffi::UI_NATIVE_DOUBLE_TAP.0 as u32,
    ),
    (&["onLongPress"], ffi::UI_NATIVE_LONG_PRESS.0 as u32),
    (&["onDragStart"], ffi::UI_NATIVE_DRAG_START.0 as u32),
    (
        &["onDragChanged", "onDrag"],
        ffi::UI_NATIVE_DRAG_CHANGE.0 as u32,
    ),
    (
        &["onDragEnded", "onDragEnd"],
        ffi::UI_NATIVE_DRAG_END.0 as u32,
    ),
    (&["onSwipe"], ffi::UI_NATIVE_SWIPE.0 as u32),
    (
        &["onEnter", "onHover"],
        ffi::UI_NATIVE_GESTURE_ENTER.0 as u32,
    ),
    (
        &["onLeave", "onExit"],
        ffi::UI_NATIVE_GESTURE_LEAVE.0 as u32,
    ),
];

pub(super) struct Gesture {
    mask: u32,
    actions: Vec<Option<HandlerAction>>,
    tap: [Option<String>; 2],
    drag: [Option<String>; 2],
    swipe: [Option<String>; 2],
}

pub(super) struct GestureUpdate {
    pub(super) outputs: [Option<(String, i32)>; 2],
    pub(super) action: Option<HandlerAction>,
}

fn choose_prop<'a>(el: &'a Element, names: &[&str]) -> Result<Option<&'a str>, String> {
    let mut matches = el.props.iter().filter(|p| names.contains(&p.name.as_str()));
    let first = matches.next().map(|p| p.name.as_str());
    if matches.next().is_some() {
        Err(format!(
            "{} uses multiple aliases for {}",
            el.name, names[0]
        ))
    } else {
        Ok(first)
    }
}

fn signal_prop(form: &Form<'_>, el: &Element, keys: &[&str]) -> Result<Option<String>, String> {
    let Some(key) = choose_prop(el, keys)? else {
        return Ok(None);
    };
    if let Some(PropValue::Expr(expr)) = find_prop(el, key).map(|p| &p.value) {
        if matches!(&expr.kind, ExprKind::Literal(Literal::Str(literal))
            if literal.parts.iter().all(|p| matches!(p, StrPart::Lit(_))))
        {
            let name = render_label(expr, &form.env);
            if form.integers.contains(&name) {
                return Ok(Some(name));
            }
        }
    }
    Err(format!(
        "native {} {key} needs a literal integer signal name",
        el.name
    ))
}

impl Gesture {
    fn prepare(form: &Form<'_>, el: &Element) -> Result<Self, String> {
        let mut result = Self {
            mask: 0,
            actions: vec![None; ROUTES.len()],
            tap: [
                signal_prop(form, el, &["tapXSignal"])?,
                signal_prop(form, el, &["tapYSignal"])?,
            ],
            drag: [
                signal_prop(form, el, &["dragXSignal"])?,
                signal_prop(form, el, &["dragYSignal"])?,
            ],
            swipe: [
                signal_prop(form, el, &["swipeDirSignal", "directionSignal"])?,
                None,
            ],
        };
        for &(names, kind) in ROUTES {
            let Some(key) = choose_prop(el, names)? else {
                continue;
            };
            let handler = handler(el, key)?;
            if kind == ffi::UI_NATIVE_SWIPE.0 as u32 && handler.params.len() == 1 {
                if let [StrAction::TwoWay { name }] = parse_str_actions(handler).as_slice() {
                    if form.integers.contains(name) {
                        result.swipe[1] = Some(name.clone());
                        continue;
                    }
                }
            }
            let Some(action) = handler.action() else {
                return Err(format!("native {} requires one integer action", el.name));
            };
            if !handler.params.is_empty()
                || !matches!(&action, HandlerAction::SetInt { name, .. } | HandlerAction::AddAssign { name, .. }
                    if form.integers.contains(name))
            {
                return Err(format!("native {} requires one integer action", el.name));
            }
            result.actions[kind as usize - 1] = Some(action);
            result.mask |= 1 << (kind - 1);
        }
        for (signals, kind) in [
            (&result.tap, ffi::UI_NATIVE_TAP.0),
            (&result.drag, ffi::UI_NATIVE_DRAG_CHANGE.0),
            (&result.swipe, ffi::UI_NATIVE_SWIPE.0),
        ] {
            if signals.iter().any(Option::is_some) {
                result.mask |= 1 << (kind as u32 - 1);
            }
        }
        if result.mask == 0 {
            return Err(format!("native {} needs at least one action", el.name));
        }
        Ok(result)
    }

    pub(super) fn update(&self, kind: i32, payload: &str) -> Result<GestureUpdate, &'static str> {
        if kind < 1 || kind as usize > ROUTES.len() || self.mask & (1 << (kind - 1)) == 0 {
            return Err("unexpected native gesture");
        }
        let mut values = payload.split(',');
        let mut fields = [0; 5];
        for field in &mut fields {
            *field = values
                .next()
                .and_then(|part| part.parse::<i32>().ok())
                .ok_or("invalid native gesture payload")?;
        }
        if values.next().is_some() || !(0..=4).contains(&fields[4]) {
            return Err("invalid native gesture payload");
        }
        let [x, y, dx, dy, dir] = fields;
        let outputs = |names: &[Option<String>; 2], numbers: [i32; 2]| {
            std::array::from_fn(|i| names[i].as_ref().map(|name| (name.to_owned(), numbers[i])))
        };
        let outputs = if kind == ffi::UI_NATIVE_TAP.0 as i32 {
            outputs(&self.tap, [x, y])
        } else if kind == ffi::UI_NATIVE_DRAG_CHANGE.0 as i32 {
            outputs(&self.drag, [dx, dy])
        } else if kind == ffi::UI_NATIVE_SWIPE.0 as i32 {
            outputs(&self.swipe, [dir, dir])
        } else {
            [None, None]
        };
        Ok(GestureUpdate {
            outputs,
            action: self.actions[kind as usize - 1].clone(),
        })
    }
}

pub(super) fn mount(
    form: &Form<'_>,
    el: &Element,
    control: &mut ffi::UINativeControl,
) -> Result<Binding, String> {
    only(
        el,
        &[
            "width",
            "height",
            "tapXSignal",
            "tapYSignal",
            "dragXSignal",
            "dragYSignal",
            "swipeDirSignal",
            "directionSignal",
            "longPressMs",
            "minimumDuration",
            "dragMinDistance",
            "minimumDistance",
            "onTap",
            "onClick",
            "onDoubleTap",
            "onDoubleClick",
            "onLongPress",
            "onDragStart",
            "onDragChanged",
            "onDrag",
            "onDragEnded",
            "onDragEnd",
            "onSwipe",
            "onEnter",
            "onHover",
            "onLeave",
            "onExit",
        ],
    )?;
    if el.positional.is_some() || find_prop(el, "height").is_none() {
        return Err("native gestures need an explicit height".into());
    }
    let hold = choose_prop(el, &["longPressMs", "minimumDuration"])?.unwrap_or("longPressMs");
    let drag =
        choose_prop(el, &["dragMinDistance", "minimumDistance"])?.unwrap_or("dragMinDistance");
    let binding = Gesture::prepare(form, el)?;
    control.minimum = metric(el, hold, 500, 50, 10000)?;
    control.maximum = metric(el, drag, 8, 1, 128)?;
    control.value = binding.mask as i32;
    Ok(Binding::Gesture(Box::new(binding)))
}
