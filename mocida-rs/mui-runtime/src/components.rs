//! Resolve nonvisual MUI components once per document load.
//! The renderer still receives ordinary Let nodes and a single Timer callback.
use mui_syntax::ast::{Element, Node, Prop, PropValue, View};
use mui_syntax::loader::Loaded;
use std::collections::{HashMap, HashSet};

fn plain_call(el: &Element) -> bool {
    el.props.is_empty()
        && el.children.is_empty()
        && el.positional.is_none()
        && el.positionals_rest.is_empty()
        && el.key.is_none()
}

// Signals must exist before the game restores a snapshot or subscribes to
// structural conditions. A state view cannot depend on another widget's scope.
fn expand_state(view: &mut View, modules: &HashMap<String, Vec<Node>>) -> Result<(), String> {
    if !view
        .body
        .iter()
        .any(|n| matches!(n, Node::Element(el) if modules.contains_key(&el.name) && plain_call(el)))
    {
        return Ok(());
    }
    let mut seen = HashSet::new();
    let mut expanded = Vec::new();
    for node in std::mem::take(&mut view.body) {
        match node {
            Node::Element(el) if modules.contains_key(&el.name) && plain_call(&el) => {
                expanded.extend_from_slice(&modules[&el.name]);
            }
            other => expanded.push(other),
        }
    }
    for node in &expanded {
        if let Node::Let { name, .. } = node {
            if !seen.insert(name) {
                return Err(format!("Duplicate signal {name} in {}", view.name));
            }
        }
    }
    view.body = expanded;
    Ok(())
}

fn action_prop(action: &Element) -> Result<&Prop, String> {
    if let [prop] = action.props.as_slice() {
        if prop.name == "onTick"
            && action.children.is_empty()
            && action.positional.is_none()
            && action.positionals_rest.is_empty()
            && action.key.is_none()
            && matches!(&prop.value, PropValue::Handler(h) if h.params.is_empty())
        {
            return Ok(prop);
        }
    }
    Err("Expected Action(onTick: { ... })".into())
}

// MUI stores handler tokens in raw. Join at the same whitespace boundary as
// the parser, before the runtime compiles them. No extra clocks or frame delay.
fn compose_timers(nodes: &mut [Node], steps: &HashMap<String, Prop>) -> Result<(), String> {
    for node in nodes {
        match node {
            Node::Element(el) if el.name == "Timer" && !el.children.is_empty() => {
                if el.props.iter().any(|p| p.name == "onTick") {
                    return Err("Use either onTick or child actions on one Timer".into());
                }
                let mut combined: Option<Prop> = None;
                for child in &el.children {
                    let Node::Element(call) = child else {
                        return Err("Expected timer action".into());
                    };
                    let prop = if call.name == "Action" {
                        action_prop(call)?
                    } else {
                        if !plain_call(call) {
                            return Err(format!("Unexpected arguments to {}", call.name));
                        }
                        steps
                            .get(&call.name)
                            .ok_or_else(|| format!("Unknown timer action {}", call.name))?
                    };
                    if let Some(first) = &mut combined {
                        if let (PropValue::Handler(dst), PropValue::Handler(src)) =
                            (&mut first.value, &prop.value)
                        {
                            dst.raw.push(' ');
                            dst.raw.push_str(&src.raw);
                        }
                    } else {
                        combined = Some(prop.clone());
                    }
                }
                el.children.clear();
                el.props.push(combined.ok_or("Empty timer")?);
            }
            Node::Element(el) => compose_timers(&mut el.children, steps)?,
            Node::If { then, els, .. } => {
                compose_timers(then, steps)?;
                if let Some(other) = els {
                    compose_timers(other, steps)?;
                }
            }
            Node::For { body, .. } => compose_timers(body, steps)?,
            _ => {}
        }
    }
    Ok(())
}

/// Expand parameterless signal-only *State views and compose Timer actions
/// before obtaining the registry or seeding the entry view.
pub fn prepare(loaded: &mut Loaded) -> Result<(), String> {
    let mut states = HashMap::new();
    let mut steps = HashMap::new();
    for (name, view) in loaded
        .entry
        .views
        .iter()
        .map(|v| (&v.name, v))
        .chain(loaded.components.iter())
    {
        if !view.params.is_empty() || view.body.is_empty() {
            continue;
        }
        if name.ends_with("State") && view.body.iter().all(|n| matches!(n, Node::Let { .. })) {
            states.insert(name.clone(), view.body.clone());
        }
        if let [Node::Element(el)] = view.body.as_slice() {
            if el.name == "Action" && el.props.iter().any(|p| p.name == "onTick") {
                steps.insert(name.clone(), action_prop(el)?.clone());
            }
        }
    }
    for view in &mut loaded.entry.views {
        expand_state(view, &states)?;
        compose_timers(&mut view.body, &steps)?;
    }
    for view in loaded.components.values_mut() {
        expand_state(view, &states)?;
        compose_timers(&mut view.body, &steps)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;
    fn load(src: &str) -> Loaded {
        let game = mui_syntax::loader::load_from(src, Path::new("test.mui"));
        assert!(game.entry.errors.is_empty(), "{:?}", game.entry.errors);
        game
    }

    #[test]
    fn compose_sibling_state_and_actions_in_order() {
        let mut game = load(
            r#"
            view Game() {
                PlayerState()
                Timer(interval: 25) { Move() Action(onTick: { y = x }) }
                EmptyState()
            }
            view PlayerState() { mut x = signal(0) }
            view Move() { Action(onTick: { x = 1 }) }
            view EmptyState() { Text("empty") }
        "#,
        );
        prepare(&mut game).unwrap();
        prepare(&mut game).unwrap();
        let [Node::Let { name, .. }, Node::Element(timer), Node::Element(visual)] =
            game.entry.views[0].body.as_slice()
        else {
            panic!("unexpected roots")
        };
        assert_eq!(name, "x");
        assert_eq!(visual.name, "EmptyState");
        assert!(timer.children.is_empty());
        let PropValue::Handler(tick) = &timer.props.last().unwrap().value else {
            panic!()
        };
        assert!(tick.raw.find('1').unwrap() < tick.raw.find('y').unwrap());
    }

    #[test]
    fn reject_invalid_compositions() {
        for src in [
            "view Main() { FlagsState() FlagsState() } view FlagsState() { mut x = signal(0) }",
            "view Main() { Timer(interval: 25) { Missing() } }",
            "view Main() { Timer(onTick: { a = 1 }) { Action(onTick: { a = 2 }) } }",
            "view Main() { Timer(interval: 25) { Action(1, onTick: { a = 2 }) } }",
        ] {
            assert!(prepare(&mut load(src)).is_err(), "{src}");
        }
    }
}
