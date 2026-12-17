//! A run-stable sidecar for signal-conditional native TabBars. Every possible
//! choice is validated once. Updating a signal swaps only the visible pointers.
use super::*;
use std::ptr;

struct Condition {
    signal: String,
    pattern: i32,
    equal: bool,
}

enum Choice {
    Item(CString),
    If(Condition, Vec<Choice>, Vec<Choice>),
}

pub(super) struct DynamicTabs {
    pub(super) index: usize,
    selected: String,
    choices: Vec<Choice>,
    dependencies: HashSet<String>,
    pointers: Box<[*const c_char; ffi::UI_NATIVE_TABS_MAX.0 as usize]>,
}

impl Condition {
    fn parse(form: &Form<'_>, raw: &str) -> Result<Self, String> {
        let raw = raw.trim();
        let (signal, pattern, equal) = if let Some((signal, pattern)) = raw.split_once("==") {
            (signal.trim(), pattern.trim(), true)
        } else if let Some((signal, pattern)) = raw.split_once("!=") {
            (signal.trim(), pattern.trim(), false)
        } else if let Some(name) = raw.strip_prefix('!') {
            (name.trim(), "0", true)
        } else {
            (raw, "0", false)
        };
        let error = || {
            "native tab conditions require an integer signal or signal comparison to an integer/boolean".to_owned()
        };
        if !form.integers.contains(signal) {
            return Err(error());
        }
        let pattern = match pattern {
            "false" => 0,
            "true" => 1,
            other => {
                let n: i32 = other.parse().map_err(|_| error())?;
                if n.to_string() != other {
                    return Err(error());
                }
                n
            }
        };
        Ok(Self {
            signal: signal.to_owned(),
            pattern,
            equal,
        })
    }

    fn matches(&self, env: &Env) -> bool {
        let n = env
            .get(&self.signal)
            .and_then(|s| s.parse::<i32>().ok())
            .unwrap_or(0);
        (n == self.pattern) == self.equal
    }
}

fn parse_choices(
    form: &Form<'_>,
    nodes: &[Node],
    dependencies: &mut HashSet<String>,
    depth: u8,
) -> Result<(Vec<Choice>, usize, usize), String> {
    if depth >= 8 {
        return Err("native tab conditions may nest at most eight levels".into());
    }
    let mut choices = Vec::new();
    let (mut minimum, mut maximum) = (0usize, 0usize);
    for node in nodes {
        match node {
            Node::Element(item) if matches!(item.name.as_str(), "TabItem" | "Tab" | "Item") => {
                choices.push(Choice::Item(containers::item_title(item, &form.env)?));
                minimum += 1;
                maximum += 1;
            }
            Node::If {
                cond_raw,
                then,
                els,
                ..
            } => {
                let cond = Condition::parse(form, cond_raw)?;
                dependencies.insert(cond.signal.clone());
                let (yes, lo, hi) = parse_choices(form, then, dependencies, depth + 1)?;
                let (no, other_lo, other_hi) =
                    parse_choices(form, els.as_deref().unwrap_or(&[]), dependencies, depth + 1)?;
                choices.push(Choice::If(cond, yes, no));
                minimum += lo.min(other_lo);
                maximum += hi.max(other_hi);
            }
            _ => {
                return Err(
                    "native TabBar supports literal items and bounded if/else groups".into(),
                )
            }
        }
        if maximum > ffi::UI_NATIVE_TABS_MAX.0 as usize {
            return Err("native TabBar can never have more than eight tabs".into());
        }
    }
    Ok((choices, minimum, maximum))
}

fn visible(choices: &[Choice], env: &Env, out: &mut [*const c_char], count: &mut usize) {
    for item in choices {
        match item {
            Choice::Item(title) => {
                out[*count] = title.as_ptr();
                *count += 1;
            }
            Choice::If(condition, yes, no) => {
                visible(
                    if condition.matches(env) { yes } else { no },
                    env,
                    out,
                    count,
                );
            }
        }
    }
}

impl DynamicTabs {
    pub(super) fn prepare(
        form: &Form<'_>,
        element: &Element,
        index: usize,
        selected: &str,
    ) -> Result<(Self, usize), String> {
        let mut dependencies = HashSet::new();
        let (choices, minimum, maximum) =
            parse_choices(form, &element.children, &mut dependencies, 0)?;
        if minimum < ffi::UI_NATIVE_TABS_MIN.0 as usize {
            return Err("native TabBar needs at least two tabs in every condition".into());
        }
        Ok((
            Self {
                index,
                selected: selected.to_owned(),
                choices,
                dependencies,
                pointers: Box::new([ptr::null(); ffi::UI_NATIVE_TABS_MAX.0 as usize]),
            },
            maximum,
        ))
    }

    pub(super) fn listens_to(&self, name: &str) -> bool {
        self.dependencies.contains(name)
    }

    pub(super) fn write_model(
        &mut self,
        env: &Env,
        control: &mut ffi::UINativeControl,
        info: &mut ffi::UINativeContainerInfo,
    ) {
        let mut count = 0usize;
        visible(&self.choices, env, &mut *self.pointers, &mut count);
        info.itemCount = count as i32;
        info.items = self.pointers.as_ptr();
        control.maximum = info.itemCount - 1;
        let value = env
            .get(&self.selected)
            .and_then(|s| s.parse::<i32>().ok())
            .unwrap_or(0);
        control.value = if (0..info.itemCount).contains(&value) {
            value
        } else {
            0
        };
    }
}
