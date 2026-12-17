//! Exercise the real parser, C material IDs and live bindings without a window.
use mocida::{sys, BackdropMaterial as Material};
use mui_runtime::{build_view, uses_portable_backdrop, WindowConfig};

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
    assert_eq!(Material::from_raw(15), Material::PortableVibrancy);
    assert_eq!(Material::from_raw(16), Material::Auto);
    assert_eq!(
        Material::from_effect("portable-vibrancy"),
        Material::PortableVibrancy
    );
    assert_eq!(Material::from_effect("vibrancy"), Material::VibrancySidebar);
    let alpha = WindowConfig {
        background: (15, 23, 35, 80),
        ..WindowConfig::default()
    };
    assert!(uses_portable_backdrop(&alpha, Material::PortableVibrancy));
    assert!(!uses_portable_backdrop(&alpha, Material::LiquidGlass));
    assert!(!uses_portable_backdrop(&alpha, Material::VibrancySidebar));
    let doc = mui_syntax::parse(
        r#"view Materials() {
            mut amount = signal(14)
            Glass(effect: "liquid", width: 80, height: 40, blur: amount, refraction: 0, noise: 0) {}
            Glass(effect: "liquid-metal", width: 80, height: 40, pointerLight: true) {}
            Glass(effect: "portable-vibrancy", width: 80, height: 40) {}
        }"#,
    );
    assert!(doc.errors.is_empty(), "{:?}", doc.errors);
    let (tree, signals) = build_view(&doc.views[0]).expect("material tree");
    assert_eq!(tree.len(), 3);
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
        assert_eq!((*lens).pointerLight, 0);
        assert_eq!((*alloy).pointerLight, 1);
        let portable = (**root.add(2)).data.cast::<sys::UIGlass>();
        assert_eq!((*portable).material.0, 15);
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

#[test]
fn named_metal_presets_keep_optics_with_an_explicit_tint() {
    use mocida::MetalPreset;
    assert_eq!(
        MetalPreset::from_name(" Gunmetal "),
        Some(MetalPreset::Gunmetal)
    );
    assert_eq!(MetalPreset::from_name("silver"), None);
    let doc = mui_syntax::parse(
        r##"view Alloys() {
            Glass(effect: "liquid-metal", width: 80, height: 40, metalPreset: "chrome") {}
            Glass(effect: "liquid-metal", width: 80, height: 40, metalPreset: "gold") {}
            Glass(effect: "liquid-metal", width: 80, height: 40, metalPreset: "gunmetal") {}
            Glass(effect: "liquid-metal", width: 80, height: 40, metalPreset: "rose", tint: #123456) {}
        }"##,
    );
    assert!(doc.errors.is_empty(), "{:?}", doc.errors);
    let (tree, _) = build_view(&doc.views[0]).expect("named alloy tree");
    assert_eq!(tree.len(), 4);
    let expected = [
        (0xe9, 0xec, 0xf0),
        (0xf3, 0xc5, 0x6b),
        (0x8d, 0x94, 0x9e),
        (0x12, 0x34, 0x56),
    ];
    // SAFETY: the fixed fixture owns four UIGlass widgets until tree drop.
    unsafe {
        let root = (*tree.as_ptr()).children;
        for (i, color) in expected.into_iter().enumerate() {
            let g = (**root.add(i)).data.cast::<sys::UIGlass>();
            assert_eq!((*g).material.0, 14);
            assert_eq!((*g).metalPreset, i as i32);
            assert_eq!(((*g).tint.r, (*g).tint.g, (*g).tint.b), color);
        }
    }
}
