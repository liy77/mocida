//! Mirror the live platform environment used by MUI's reactive insets.
//! No window or renderer is required.

use mui_runtime::{build_reactive_env, build_view, Reactive};
use mui_syntax::ast::Node;
use mui_syntax::style::box_spacing_reactive;

const FIXTURE_STATIC: &str = "view V() { Stack(paddingLeft: 14) {} }";
const FIXTURE_REACTIVE: &str = "view V() { Stack(paddingLeft: ${is_macos == \"1\" ? 80 : 14}) {} }";

/// Host writes only update declared signals. Build the same signal slot as
/// a real view before calling set_str, rather than writing to an empty map.
fn platform_signals() -> Reactive {
    let doc = mui_syntax::parse(r#"view V() { mut is_macos = signal("unset") }"#);
    assert!(doc.errors.is_empty(), "{:?}", doc.errors);
    let (_tree, signals) = build_view(&doc.views[0]).unwrap();
    assert_eq!(signals.get_str("is_macos").as_deref(), Some("unset"));
    signals
}

/// Parse `src`, return the first Element in the first view's body.
fn first_element(src: &str) -> mui_syntax::ast::Element {
    let doc = mui_syntax::parse(src);
    assert!(
        doc.errors.is_empty(),
        "parse errors in fixture: {:?}",
        doc.errors
    );
    let view = doc
        .views
        .into_iter()
        .next()
        .expect("fixture has at least one view");
    for node in view.body {
        if let Node::Element(el) = node {
            return el;
        }
    }
    panic!("fixture had no Element nodes: {src}");
}

#[test]
fn static_padding_left_resolves_to_14() {
    // A static inset needs no platform signals.
    let reactive = Reactive::new();
    let env = build_reactive_env(&reactive);
    let el = first_element(FIXTURE_STATIC);
    let (pl, _pt, _pr, _pb) =
        box_spacing_reactive(&el, "padding", Some(&env)).expect("padding is set on the Stack");
    assert_eq!(pl, 14.0, "static paddingLeft: 14 should resolve to 14.0");
}

#[test]
fn reactive_padding_left_is_14_on_non_macos() {
    // The macOS topbar is the only place this matters, but the runtime
    // builds the env unconditionally — so a non-macOS host must still
    // see the spec-mandated `14.0` baseline (the static path's value).
    let reactive = platform_signals();
    reactive.set_str("is_macos", "0");
    let env = build_reactive_env(&reactive);
    assert_eq!(
        env.signals.get("is_macos").map(String::as_str),
        Some("0"),
        "env must mirror the live signal"
    );
    let el = first_element(FIXTURE_REACTIVE);
    let (pl, _pt, _pr, _pb) =
        box_spacing_reactive(&el, "padding", Some(&env)).expect("padding is set on the Stack");
    assert_eq!(
        pl, 14.0,
        "reactive paddingLeft with is_macos=0 should resolve to 14.0"
    );
}

#[test]
fn reactive_padding_left_is_80_on_macos() {
    // The actual fix: on macOS the host sets `is_macos = "1"`, the
    // runtime's `build_reactive_env` mirrors it into the env, and
    // `box_spacing_reactive` evaluates the ternary to `80.0` — the
    // value the topbar needs to clear the macOS traffic lights.
    let reactive = platform_signals();
    reactive.set_str("is_macos", "1");
    let env = build_reactive_env(&reactive);
    let el = first_element(FIXTURE_REACTIVE);
    let (pl, _pt, _pr, _pb) =
        box_spacing_reactive(&el, "padding", Some(&env)).expect("padding is set on the Stack");
    assert_eq!(
        pl, 80.0,
        "reactive paddingLeft with is_macos=1 should resolve to 80.0"
    );
}
