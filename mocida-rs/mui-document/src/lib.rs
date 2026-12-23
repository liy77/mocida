//! AOT lowering of the static part of a MocidaUI document. Signal views
//! are mounted by the interactive Web host at the matching component slots.
use mikasa_syntax::expr::{Expr, ExprKind, Literal, StrPart};
use mui_syntax::ast::{Node, PropValue};
use serde_json::{json, Map, Value};
use std::cell::RefCell;

fn literal(expr: &Expr) -> Result<String, String> {
    match &expr.kind {
        ExprKind::Literal(Literal::Str(s)) => {
            let mut text = String::new();
            for part in &s.parts {
                match part {
                    StrPart::Lit(value) => text.push_str(value),
                    _ => return Err("interpolation belongs in a signal view".into()),
                }
            }
            Ok(text)
        }
        _ => Err("expected static string".into()),
    }
}

fn lower(node: &Node) -> Result<Value, String> {
    let Node::Element(el) = node else {
        return Err("expected a component".into());
    };
    if el.key.is_some() || !el.positionals_rest.is_empty() {
        return Err(format!("unsupported arguments on {}", el.name));
    }
    let mut props = Map::new();
    for p in &el.props {
        let PropValue::Expr(expr) = &p.value else {
            return Err(format!("dynamic {}", p.name));
        };
        props.insert(p.name.clone(), Value::String(literal(expr)?));
    }
    let text = el.positional.as_ref().map(literal).transpose()?;
    let children = el
        .children
        .iter()
        .map(lower)
        .collect::<Result<Vec<_>, _>>()?;
    Ok(json!([el.name, props, text, children]))
}

fn page(source: &str) -> Result<Value, String> {
    let doc = mui_syntax::parse(source);
    if !doc.errors.is_empty() {
        return Err(format!("{:?}", doc.errors.first()));
    }
    let [view] = doc.views.as_slice() else {
        return Err("expected one page view".into());
    };
    let [root] = view.body.as_slice() else {
        return Err("expected one root".into());
    };
    lower(root)
}

// Synchronous, single-owner ABI. The returned bytes are valid until the next
// compilation. Reuse both buffers across a large documentation build.
thread_local! {
    static SOURCE: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
    static OUTPUT: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
}

#[no_mangle]
pub extern "C" fn reserve(len: usize) -> *mut u8 {
    SOURCE.with(|buf| {
        let mut buf = buf.borrow_mut();
        buf.resize(len, 0);
        buf.as_mut_ptr()
    })
}

#[no_mangle]
pub extern "C" fn compile() -> usize {
    let result = SOURCE.with(|buf| {
        let bytes = buf.borrow();
        page(std::str::from_utf8(&bytes).unwrap_or_default())
            .unwrap_or_else(|error| json!({"error":error}))
    });
    OUTPUT.with(|buf| {
        let mut buf = buf.borrow_mut();
        buf.clear();
        serde_json::to_writer(&mut *buf, &result).unwrap();
        buf.len()
    })
}

#[no_mangle]
pub extern "C" fn output() -> *const u8 {
    OUTPUT.with(|buf| buf.borrow().as_ptr())
}
