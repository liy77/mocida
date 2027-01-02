//! Declarative same-origin API bridge for browser documents.
//!
//! `mut api = bridge("/ui/sync", "email password")` declares `api_cmd`,
//! `api_busy` and `api_error`. Setting `api_cmd` sends the listed signals to
//! the endpoint, and the reply updates declared signals.
use super::*;

pub(super) const MAX_VALUE: usize = 64 * 1024;
const MAX_INPUTS: usize = 96;

#[derive(Clone, Debug, PartialEq)]
pub(super) struct Bridge {
    pub(super) name: String,
    pub(super) path: String,
    pub(super) inputs: Vec<String>,
}

fn literal(e: &Expr) -> Option<String> {
    let ExprKind::Literal(Literal::Str(t)) = &e.kind else {
        return None;
    };
    let mut out = String::new();
    for part in &t.parts {
        let StrPart::Lit(s) = part else { return None };
        out.push_str(s);
    }
    Some(out)
}

fn identifier(s: &str) -> bool {
    let b = s.as_bytes();
    !b.is_empty()
        && b.len() <= 56
        && (b[0].is_ascii_alphabetic() || b[0] == b'_')
        && b.iter().all(|c| c.is_ascii_alphanumeric() || *c == b'_')
}

/// Only absolute paths on the document's own origin.
fn same_origin_path(path: &str) -> bool {
    path.starts_with('/')
        && !path.starts_with("//")
        && path.len() <= 256
        && !path.split('/').any(|p| p == ".." || p == ".")
        && path
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"/_-.".contains(&c))
}

impl Bridge {
    pub(super) fn parse(name: &str, e: &Expr) -> Option<Result<Self, String>> {
        let ExprKind::Call { callee, args, .. } = &e.kind else {
            return None;
        };
        if !matches!(&callee.kind, ExprKind::Ident(n) if n == "bridge") {
            return None;
        }
        Some((|| {
            if !identifier(name) {
                return Err(format!("invalid bridge name {name}"));
            }
            let usage = || format!("{name}: expected bridge(\"/path\", \"signal signal\")");
            let [path, inputs] = args.as_slice() else {
                return Err(usage());
            };
            let path = literal(path).ok_or_else(usage)?;
            if !same_origin_path(&path) {
                return Err(format!("{name}: bridge path must be a same-origin absolute path"));
            }
            let inputs: Vec<String> = literal(inputs)
                .ok_or_else(usage)?
                .split_whitespace()
                .map(str::to_owned)
                .collect();
            if inputs.len() > MAX_INPUTS || !inputs.iter().all(|i| identifier(i)) {
                return Err(format!("{name}: invalid bridge inputs"));
            }
            Ok(Bridge {
                name: name.to_owned(),
                path,
                inputs,
            })
        })())
    }

    pub(super) fn cmd(&self) -> String {
        format!("{}_cmd", self.name)
    }
    pub(super) fn busy(&self) -> String {
        format!("{}_busy", self.name)
    }
    pub(super) fn error(&self) -> String {
        format!("{}_error", self.name)
    }
    fn owns(&self, name: &str) -> bool {
        name == self.cmd() || name == self.busy() || name == self.error()
    }
}

impl Form<'_> {
    pub(super) fn declare_bridge(&mut self, bridge: Bridge) -> Result<(), String> {
        if self.bridge.is_some() {
            return Err("a document declares at most one bridge".into());
        }
        for (name, integer) in [
            (bridge.cmd(), true),
            (bridge.busy(), true),
            (bridge.error(), false),
        ] {
            if self.env.get(&name).is_some() {
                return Err(format!("duplicate signal: {name}"));
            }
            if integer {
                self.integers.insert(name.clone());
                self.env.vars.insert(name, "0".into());
            } else {
                self.env.vars.insert(name, String::new());
            }
        }
        self.bridge = Some(bridge);
        Ok(())
    }

    pub(super) fn check_bridge(&self) -> Result<(), String> {
        let Some(bridge) = &self.bridge else {
            return Ok(());
        };
        for input in &bridge.inputs {
            if self.env.get(input).is_none() || bridge.owns(input) {
                return Err(format!("{}: unknown bridge input {input}", bridge.name));
            }
        }
        Ok(())
    }

    /// Takes the pending command and the values of the declared inputs.
    #[cfg_attr(not(feature = "webgpu"), allow(dead_code))]
    pub(super) fn bridge_take(&mut self) -> Result<(i32, Vec<(String, String, bool)>), &'static str> {
        let bridge = self.bridge.clone().ok_or("document has no bridge")?;
        let cmd = self
            .env
            .get(&bridge.cmd())
            .and_then(|v| v.parse::<i32>().ok())
            .unwrap_or(0);
        let values = bridge
            .inputs
            .iter()
            .map(|name| {
                (
                    name.clone(),
                    self.env.get(name).unwrap_or_default().to_owned(),
                    self.integers.contains(name),
                )
            })
            .collect();
        self.bridge_apply(vec![
            (bridge.cmd(), "0".into()),
            (bridge.busy(), "1".into()),
            (bridge.error(), String::new()),
        ])?;
        Ok((cmd, values))
    }

    /// Applies a reply as one change. Any invalid entry rejects the whole reply.
    #[cfg_attr(not(feature = "webgpu"), allow(dead_code))]
    pub(super) fn bridge_reply(
        &mut self,
        values: Vec<(String, String)>,
        error: &str,
    ) -> Result<(), &'static str> {
        let bridge = self.bridge.clone().ok_or("document has no bridge")?;
        let checked = self.bridge_check(&bridge, &values);
        let mut next = if checked.is_ok() { values } else { Vec::new() };
        next.push((bridge.busy(), "0".into()));
        next.push((
            bridge.error(),
            match checked {
                Ok(()) => error.chars().filter(|c| !c.is_control()).take(200).collect(),
                Err(e) => e.to_owned(),
            },
        ));
        self.bridge_apply(next)
    }

    fn bridge_check(&self, bridge: &Bridge, values: &[(String, String)]) -> Result<(), &'static str> {
        for (name, value) in values {
            if bridge.owns(name) || self.parameters.contains(name) || self.env.get(name).is_none() {
                return Err("bridge reply names an unknown signal");
            }
            if value.len() > MAX_VALUE || value.contains('\0') {
                return Err("bridge reply value is invalid");
            }
            if self.integers.contains(name) && value.parse::<i32>().is_err() {
                return Err("bridge reply expects an integer");
            }
            if !self.radio_value_allowed(name, value) {
                return Err("bridge reply is not a registered radio choice");
            }
        }
        Ok(())
    }

    fn bridge_apply(&mut self, values: Vec<(String, String)>) -> Result<(), &'static str> {
        self.batching = true;
        let mut result = Ok(());
        for (name, value) in values {
            if self.env.get(&name) == Some(value.as_str()) {
                continue;
            }
            result = result.and(self.update(name, value));
        }
        self.batching = false;
        self.refresh_pending = false;
        result?;
        self.refresh_composed()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn doc(bridge: &str) -> Document {
        mui_syntax::parse(&format!(
            r##"App() {{
                width: 800
                height: 400
                minWidth: 320
                entry: Test
            }}
            view Test() {{
                mut email = signal("")
                mut count = signal(0)
                {bridge}
                VStack(width: Window.width, height: Window.height, background: #101418) {{
                    Text("${{email}}", color: #ffffff)
                    if Window.width < 700 {{ Text("narrow", color: #ffffff) }} else {{ Text("wide", color: #ffffff) }}
                    if count == 2 {{ Text("two", color: #ffffff) }}
                }}
            }}"##
        ))
    }
    fn labels(f: &Form<'_>) -> Vec<String> {
        f.composed_labels()
    }

    #[test]
    fn bridge_round_trip_and_window_conditions() {
        let d = doc(r#"mut api = bridge("/ui/sync", "email count")"#);
        let cfg = crate::window_config(&d, "Test");
        let mut f = Form::prepare(&d, &cfg).unwrap();
        assert!(labels(&f).iter().any(|l| l == "wide"));
        f.layout(390, 400);
        assert!(labels(&f).iter().any(|l| l == "narrow"));
        f.update("api_cmd".into(), "3".into()).unwrap();
        let (cmd, inputs) = f.bridge_take().unwrap();
        assert_eq!(cmd, 3);
        assert_eq!(inputs[1], ("count".into(), "0".into(), true));
        assert_eq!(f.env.get("api_cmd"), Some("0"));
        assert_eq!(f.env.get("api_busy"), Some("1"));
        f.bridge_reply(vec![("email".into(), "a@b.c".into()), ("count".into(), "2".into())], "")
            .unwrap();
        assert_eq!(f.env.get("api_busy"), Some("0"));
        assert!(labels(&f).iter().any(|l| l == "two"));
        assert!(labels(&f).iter().any(|l| l == "a@b.c"));
        f.bridge_reply(vec![("count".into(), "5".into()), ("api_cmd".into(), "1".into())], "")
            .unwrap();
        assert_eq!(f.env.get("count"), Some("2"));
        assert!(!f.env.get("api_error").unwrap().is_empty());
    }

    #[test]
    fn bridge_accepts_96_inputs_and_rejects_97() {
        let names = |n: usize| (0..n).map(|i| format!("s{i}")).collect::<Vec<_>>().join(" ");
        let signals = |n: usize| (0..n).map(|i| format!("mut s{i} = signal(0)")).collect::<Vec<_>>().join("\n");
        let ok = format!(
            "App() {{\n width: 800\n height: 400\n minWidth: 320\n entry: Test\n}}\nview Test() {{\n {}\n mut api = bridge(\"/ui/sync\", \"{}\")\n Text(\"ok\")\n}}",
            signals(96),
            names(96)
        );
        let bad = format!(
            "App() {{\n width: 800\n height: 400\n minWidth: 320\n entry: Test\n}}\nview Test() {{\n {}\n mut api = bridge(\"/ui/sync\", \"{}\")\n Text(\"ok\")\n}}",
            signals(97),
            names(97)
        );
        let cfg = crate::window_config(&mui_syntax::parse(&ok), "Test");
        assert!(Form::prepare(&mui_syntax::parse(&ok), &cfg).is_ok());
        let cfg = crate::window_config(&mui_syntax::parse(&bad), "Test");
        assert!(Form::prepare(&mui_syntax::parse(&bad), &cfg).is_err());
    }

    #[test]
    fn bridge_rejects_foreign_paths_and_unknown_inputs() {
        for bad in [
            r#"mut api = bridge("//evil.test/x", "email")"#,
            r#"mut api = bridge("https://evil.test", "email")"#,
            r#"mut api = bridge("/ui/../x", "email")"#,
            r#"mut api = bridge("/ui", "missing")"#,
        ] {
            let d = doc(bad);
            let cfg = crate::window_config(&d, "Test");
            assert!(Form::prepare(&d, &cfg).is_err(), "{bad}");
        }
    }
}
