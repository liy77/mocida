//! Scalar MUI expressions and event actions. No native or external calls.
use mikasa_syntax::expr::{
    parse_expr, parse_stmts, AssignOp, BinOp, Block, Expr, ExprKind as E, Literal, Stmt, StrPart,
    UnOp,
};
use mui_syntax::ast::Handler;
use std::{cell::RefCell, collections::HashMap, sync::Arc};
use Value::{Num, Str};

#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    Num(f64),
    Str(String),
}
impl Default for Value {
    fn default() -> Self {
        Num(0.)
    }
}
impl Value {
    pub fn num(&self) -> f64 {
        let n = match self {
            Num(x) => *x,
            Str(s) => s.trim().parse().unwrap_or_default(),
        };
        if n.is_finite() {
            n
        } else {
            0.
        }
    }
    pub fn text(&self) -> String {
        match self {
            Num(x) if *x == 0. => "0".into(),
            Num(x) => x.to_string(),
            Str(s) => s.clone(),
        }
    }
    pub fn truth(&self) -> bool {
        match self {
            Num(n) => n.is_finite() && *n != 0.,
            Str(s) => !matches!(s.as_str(), "" | "0" | "false"),
        }
    }
}
fn flag(b: bool) -> Value {
    Num(if b { 1. } else { 0. })
}
fn name(e: &Expr) -> Option<String> {
    match &e.kind {
        E::Ident(n) => Some(n.clone()),
        E::Member { base, field, .. } => Some(format!("{}.{field}", name(base)?)),
        E::Path { segments } => Some(segments.join(".")),
        _ => None,
    }
}

#[derive(Default, Clone)]
pub struct Vm {
    pub values: HashMap<String, Value>,
    pub close_requested: bool,
    pub diagnostics: Vec<String>,
    // MUI captures actions and conditions as token text. Parse each once.
    actions: HashMap<String, Arc<Block>>,
    conditions: RefCell<HashMap<String, Option<Arc<Expr>>>>,
}

impl Vm {
    fn lookup(&self, n: &str) -> Value {
        if let Some(v) = self.values.get(n) {
            return v.clone();
        }
        match n {
            "true" => flag(true),
            "false" | "null" | "None" => flag(false),
            "is_windows" => flag(cfg!(windows)),
            "is_macos" => flag(cfg!(target_os = "macos")),
            "is_linux" => flag(cfg!(target_os = "linux")),
            "event" => self.values.get("event.key").cloned().unwrap_or_default(),
            // Unqualified options like fillMode: cover are also identifiers.
            _ => Str(n.into()),
        }
    }
    fn test(&self, e: &Expr) -> bool {
        if let E::Ident(k) = &e.kind {
            if !self.values.contains_key(k)
                && !matches!(
                    k.as_str(),
                    "true" | "is_macos" | "is_windows" | "is_linux" | "event"
                )
            {
                return false;
            }
        }
        self.eval(e).truth()
    }
    pub fn condition(&self, e: &Expr, raw: &str) -> bool {
        if raw.is_empty() {
            return self.test(e);
        }
        let parsed = {
            let mut m = self.conditions.borrow_mut();
            if let Some(e) = m.get(raw) {
                e.clone()
            } else {
                let (expr, errors) = parse_expr(raw);
                let val = expr.filter(|_| errors.is_empty()).map(Arc::new);
                m.insert(raw.into(), val.clone());
                val
            }
        };
        parsed.is_some_and(|e| self.test(&e))
    }
    pub fn eval(&self, e: &Expr) -> Value {
        let v = match &e.kind {
            E::Ident(n) => self.lookup(n),
            E::Member { field, .. } => {
                let Some(k) = name(e) else { return Num(0.) };
                if let Some(v) = self.values.get(&k) {
                    v.clone()
                } else if matches!(field.as_str(), "key" | "ctrl" | "shift" | "alt" | "cmd") {
                    self.values
                        .get(&format!("event.{field}"))
                        .cloned()
                        .unwrap_or_default()
                } else {
                    Str(field.clone())
                }
            }
            E::Path { segments } => self.lookup(&segments.join(".")),
            E::Literal(Literal::Int(i)) => Num(*i as f64),
            E::Literal(Literal::Float(n)) => Num(*n),
            E::Literal(Literal::Bool(b)) => flag(*b),
            E::Literal(Literal::Str(s)) => {
                let mut out = String::new();
                for p in &s.parts {
                    match p {
                        StrPart::Lit(t) => out.push_str(t),
                        StrPart::Expr(e) => out.push_str(&self.eval(e).text()),
                    }
                }
                Str(out)
            }
            E::Unary { op, expr } => match op {
                UnOp::Neg => Num(-self.eval(expr).num()),
                UnOp::Not => flag(!self.test(expr)),
                _ => self.eval(expr),
            },
            E::Binary { op, lhs, rhs } => match op {
                BinOp::And => flag(self.test(lhs) && self.test(rhs)),
                BinOp::Or => flag(self.test(lhs) || self.test(rhs)),
                _ => binary(*op, self.eval(lhs), self.eval(rhs)),
            },
            E::Ternary { cond, then, els } => self.eval(if self.test(cond) { then } else { els }),
            E::If { cond, then, els } => {
                if self.test(cond) {
                    self.eval(then)
                } else {
                    els.as_ref().map(|x| self.eval(x)).unwrap_or_default()
                }
            }
            E::Block(b) => b.tail.as_ref().map(|x| self.eval(x)).unwrap_or_default(),
            E::Call { callee, args, .. } => self.call(&name(callee).unwrap_or_default(), args),
            E::Cast { expr, .. } | E::Try { expr } => self.eval(expr),
            E::Index { base, index } => {
                let i = self.eval(index).num() as usize;
                if let E::Array(xs) | E::Tuple(xs) = &base.kind {
                    xs.get(i).map(|x| self.eval(x)).unwrap_or_default()
                } else {
                    Str(self
                        .eval(base)
                        .text()
                        .chars()
                        .nth(i)
                        .map(|c| c.to_string())
                        .unwrap_or_default())
                }
            }
            E::Raw(s) => self.lookup(s.trim()),
            _ => Num(0.),
        };
        if matches!(v,Num(n) if !n.is_finite()) {
            Num(0.)
        } else {
            v
        }
    }
    fn call(&self, n: &str, args: &[Expr]) -> Value {
        let v = |i: usize| args.get(i).map(|e| self.eval(e)).unwrap_or_default();
        let a = || v(0).num();
        let b = || v(1).num();
        Num(match n.strip_prefix("Math.").unwrap_or(n) {
            "signal" | "computed" => return v(0),
            "format" | "format!" => {
                return Str(self.format_args(&v(0).text(), args.get(1..).unwrap_or_default()))
            }
            "abs" => a().abs(),
            "min" => a().min(b()),
            "max" => a().max(b()),
            "clamp" => a().max(b()).min(v(2).num()),
            "floor" => a().floor(),
            "ceil" => a().ceil(),
            "round" => a().round(),
            "sqrt" => a().sqrt(),
            "sin" => a().sin(),
            "cos" => a().cos(),
            "tan" => a().tan(),
            "pow" => a().powf(b()),
            "int" => a().trunc(),
            "float" => a(),
            "str" | "string" => return Str(v(0).text()),
            _ => 0.,
        })
    }
    fn format_args(&self, fmt: &str, args: &[Expr]) -> String {
        let mut out = String::with_capacity(fmt.len());
        let mut it = fmt.chars().peekable();
        let mut next = 0;
        while let Some(c) = it.next() {
            if (c == '{' || c == '}') && it.peek() == Some(&c) {
                it.next();
                out.push(c)
            } else if c == '{' {
                let mut key = String::new();
                while matches!(it.peek(), Some(c) if *c!='}') {
                    key.push(it.next().unwrap())
                }
                if it.next().is_none() {
                    out.push('{');
                    out.push_str(&key);
                    break;
                }
                let (index, spec) = key.split_once(':').unwrap_or((&key, ""));
                let val = if index.is_empty() {
                    next += 1;
                    args.get(next - 1).map(|a| self.eval(a))
                } else if let Ok(i) = index.parse::<usize>() {
                    args.get(i).map(|a| self.eval(a))
                } else {
                    self.values.get(index).cloned()
                };
                if let Some(v) = val {
                    if let Some(p) = spec
                        .strip_prefix('.')
                        .and_then(|s| s.parse::<usize>().ok())
                        .filter(|&p| p <= 16)
                    {
                        out.push_str(&format!("{:.p$}", v.num()));
                    } else if let Some(p) = spec
                        .strip_prefix('0')
                        .and_then(|s| s.parse::<usize>().ok())
                        .filter(|&p| p <= 32)
                    {
                        out.push_str(&format!("{:0p$}", v.num() as i64));
                    } else {
                        out.push_str(&v.text())
                    }
                } else {
                    out.push('{');
                    out.push_str(&key);
                    out.push('}')
                }
            } else {
                out.push(c)
            }
        }
        out
    }

    pub fn handler(&mut self, h: &Handler) {
        if h.raw.trim().is_empty() {
            self.run_block(&h.body);
        } else {
            self.run_raw(&h.raw)
        }
    }
    pub fn run_raw(&mut self, raw: &str) {
        let b = if let Some(b) = self.actions.get(raw) {
            b.clone()
        } else {
            // A line break before |event| keeps those tokens in the raw
            // handler instead of the separate Handler.params array.
            let t = raw.trim_start_matches(|c: char| c == ';' || c.is_whitespace());
            let body = t
                .strip_prefix('|')
                .and_then(|s| s.split_once('|'))
                .map_or(t, |(_, body)| body.trim_start());
            let (mut block, errors) = parse_stmts(body);
            if let Some(error) = errors.first() {
                self.diagnostics.push(format!(
                    "MUI handler at {}: {}",
                    error.span.start, error.message
                ));
                block.stmts.clear();
                block.tail = None;
            }
            let b = Arc::new(block);
            self.actions.insert(raw.into(), b.clone());
            b
        };
        self.run_block(&b);
    }
    // True propagates a return through nested conditional blocks.
    fn run_block(&mut self, block: &Block) -> bool {
        if block.stmts.iter().any(|s| self.run_stmt(s)) {
            return true;
        }
        block.tail.as_ref().is_some_and(|e| self.run_expr(e))
    }
    fn run_stmt(&mut self, mut s: &Stmt) -> bool {
        // Dialogue trees can be long. Walk else-if chains iteratively.
        loop {
            match s {
                Stmt::If {
                    cond, then, els, ..
                } => {
                    if self.test(cond) {
                        return self.run_block(then);
                    }
                    if let Some(next) = els {
                        s = next;
                        continue;
                    }
                }
                Stmt::Return { .. } => return true,
                Stmt::BlockStmt(b) => return self.run_block(b),
                Stmt::Expr(e) => return self.run_expr(e),
                Stmt::Let {
                    name,
                    value: Some(v),
                    ..
                } => self.assign(name, AssignOp::Plain, self.eval(v)),
                Stmt::IncDec { target, inc, .. } => {
                    if let Some(n) = name(target) {
                        self.assign(
                            &n,
                            if *inc { AssignOp::Add } else { AssignOp::Sub },
                            Num(1.),
                        )
                    }
                }
                _ => {}
            }
            return false;
        }
    }
    fn run_expr(&mut self, e: &Expr) -> bool {
        match &e.kind {
            E::Assign { target, op, value } => {
                if let Some(n) = name(target) {
                    self.assign(&n, *op, self.eval(value))
                }
            }
            E::Block(b) => return self.run_block(b),
            E::If { cond, then, els } => {
                if self.test(cond) {
                    return self.run_expr(then);
                } else if let Some(other) = els {
                    return self.run_expr(other);
                }
            }
            E::Call { callee, .. }
                if matches!(name(callee).as_deref(), Some("App.close" | "Window.close")) =>
            {
                self.close_requested = true
            }
            _ => {}
        }
        false
    }
    fn assign(&mut self, key: &str, op: AssignOp, v: Value) {
        let old = self.values.get(key);
        let a = old.map_or(0., Value::num);
        let b = v.num();
        let out = match op {
            AssignOp::Plain => v,
            AssignOp::Add => {
                if let Some(Str(s)) = old {
                    Str(s.clone() + &v.text())
                } else {
                    Num(a + b)
                }
            }
            AssignOp::Sub => Num(a - b),
            AssignOp::Mul => Num(a * b),
            AssignOp::Div if b != 0. => Num(a / b),
            AssignOp::Rem if b != 0. => Num(a % b),
            AssignOp::BitAnd => Num((a as i64 & b as i64) as f64),
            AssignOp::BitOr => Num((a as i64 | b as i64) as f64),
            AssignOp::BitXor => Num((a as i64 ^ b as i64) as f64),
            _ => return,
        };
        // Int signals truncate on write. Dimensions retain fractional
        // values during expression evaluation.
        let out = match old {
            Some(Num(_)) => Num(out.num() as i32 as f64),
            Some(Str(_)) => Str(out.text()),
            None => out,
        };
        if let Some(slot) = self.values.get_mut(key) {
            *slot = out
        } else {
            self.values.insert(key.into(), out);
        }
    }
}

fn binary(op: BinOp, l: Value, r: Value) -> Value {
    let (a, b) = (l.num(), r.num());
    use BinOp::*;
    Num(match op {
        Add if matches!(l, Str(_)) || matches!(r, Str(_)) => return Str(l.text() + &r.text()),
        Add => a + b,
        Sub => a - b,
        Mul => a * b,
        Div if b != 0. => a / b,
        Rem if b != 0. => a % b,
        BitAnd => (a as i64 & b as i64) as f64,
        BitOr => (a as i64 | b as i64) as f64,
        BitXor => (a as i64 ^ b as i64) as f64,
        Eq | Ne => {
            let same = match (&l, &r) {
                (Num(_), Num(_)) | (Str(_), Str(_)) => l == r,
                _ => l.text() == r.text(),
            };
            return flag(same == (op == Eq));
        }
        Ge => return flag(a >= b),
        Gt => return flag(a > b),
        Le => return flag(a <= b),
        Lt => return flag(a < b),
        _ => 0.,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use mui_syntax::ast::{Node, PropValue};

    #[test]
    fn reactive_props() {
        let mut vm = Vm::default();
        vm.values.insert("Window.width".into(), Num(720.));
        vm.run_raw("n = signal(1)");
        assert!(vm.condition(&parse_expr("0").0.unwrap(), "n == 1 && Window.width > 300"));
        let expr = parse_expr("Window.width / 8 + (n == 1 ? 4 : 10)")
            .0
            .unwrap();
        assert_eq!(vm.eval(&expr), Num(94.));
        vm.run_raw("n += 1");
        assert_eq!(vm.eval(&expr), Num(100.));
    }
    #[test]
    fn events_and_timers() {
        let doc = mui_syntax::parse(
            r#"view Main() {
           Stack(onKeyInput: {
             |event|
             if event.key == "Enter" || event.key == "Return" {
               active = 1 ; elapsed = 0
             } else if event.key == "Escape" { App.close() }
           }) {
             Action(onTick: {
               if active == 1 && elapsed < 100 { elapsed += 25 }
               label = format("吸気 {} / {}", elapsed, 100)
             })
           }
        }"#,
        );
        let Node::Element(root) = &doc.views[0].body[0] else {
            panic!()
        };
        let PropValue::Handler(key) = &root.props[0].value else {
            panic!()
        };
        let Node::Element(action) = &root.children[0] else {
            panic!()
        };
        let PropValue::Handler(tick) = &action.props[0].value else {
            panic!()
        };
        let mut vm = Vm::default();
        vm.values.insert("event.key".into(), Str("Return".into()));
        vm.handler(key);
        for _ in 0..3 {
            vm.handler(tick)
        }
        assert!(vm.diagnostics.is_empty(), "{:?}", vm.diagnostics);
        assert_eq!(vm.values["elapsed"], Num(75.));
        assert_eq!(vm.values["label"].text(), "吸気 75 / 100");
        vm.values.insert("event.key".into(), Str("Escape".into()));
        vm.handler(key);
        assert!(vm.close_requested);
    }
}
