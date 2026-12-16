//! Exercise the real parser, C material IDs and live bindings without a window.
use mocida::{sys, BackdropMaterial as Material};
use mui_runtime::build_view;

#[test]
fn surface_names_live_blur_and_reduced_transparency() {
    for alias in ["metal", "liquid-metal", "liquid_metal", "LiquidMetal"] {
        assert_eq!(Material::from_effect(alias), Material::LiquidMetal);
    }
    for alias in ["liquid", "liquid-glass", "LiquidGlass"] {
        assert_eq!(Material::from_effect(alias), Material::LiquidGlass);
    }
    assert_eq!(Material::from_raw(13), Material::KdeBlurRegion);
    assert_eq!(Material::from_raw(14), Material::LiquidMetal);
    assert_eq!(Material::from_raw(15), Material::Auto);
    let doc = mui_syntax::parse(
        r#"view Materials() {
            mut amount = signal(14)
            Glass(effect: "liquid", width: 80, height: 40, blur: amount, refraction: 0, noise: 0) {}
            Glass(effect: "liquid-metal", width: 80, height: 40) {}
        }"#,
    );
    assert!(doc.errors.is_empty(), "{:?}", doc.errors);
    let (tree, signals) = build_view(&doc.views[0]).expect("material tree");
    assert_eq!(tree.len(), 2);
    // SAFETY: the tree owns both widgets for this scope; the fixture fixes
    // their types and addresses. Read fields afresh after each mutation.
    unsafe {
        let root = (*tree.as_ptr()).children;
        let lens = (**root).data.cast::<sys::UIGlass>();
        let alloy = (**root.add(1)).data.cast::<sys::UIGlass>();
        assert_eq!((*lens).material.0, 7);
        assert_eq!((*lens).refraction, 0.0);
        assert_eq!((*lens).noise, 0.0);
        assert_eq!((*lens).blurPx, 14.0);
        assert_eq!((*alloy).material.0, 14);
        assert_eq!((*alloy).blurPx, 0.0);
        signals.set_int("amount", 22);
        assert_eq!((*lens).blurPx, 22.0);
        signals.set_int("amount", -1);
        assert_eq!((*lens).blurPx, 0.0);
        let old = sys::UIGlass_GetGlobalEnabled();
        let reduced = std::env::var("MOCIDA_REDUCE_TRANSPARENCY").as_deref() == Ok("1");
        assert_eq!(old, i32::from(!reduced));
        sys::UIGlass_SetGlobalEnabled(0);
        assert_eq!(sys::UIGlass_GetGlobalEnabled(), 0);
        sys::UIGlass_SetGlobalEnabled(old);
    }
    // Safe callers may keep signals longer than the C tree. Exercise both
    // the retirement window and the fully released callback token.
    drop(tree);
    signals.set_int("amount", 2);
    unsafe { sys::UIWidget_FlushOwned() };
    signals.set_int("amount", 19);
}
