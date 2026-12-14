//! Native font fixture test. Set MOCIDA_TEST_LATIN and MOCIDA_TEST_CJK to
//! a Latin display face and a Japanese-capable face respectively.
use mocida::{
    bundle,
    text::{get_font, load_font, measure, FontStyle},
};

#[test]
#[ignore = "requires a pair of licensed font files and native SDL_ttf"]
fn bundled_font_stack() {
    let latin = std::env::var("MOCIDA_TEST_LATIN").unwrap();
    let cjk = std::env::var("MOCIDA_TEST_CJK").unwrap();
    bundle::set("mocida://display", &latin);
    let first = load_font("Display", "mocida://display").unwrap();
    assert_eq!(first, latin);
    assert!(load_font(
        "Display",
        concat!(env!("CARGO_MANIFEST_DIR"), "/Cargo.toml")
    )
    .is_err());
    assert_eq!(get_font("Display").unwrap(), first);
    let second = load_font("Japanese", &cjk).unwrap();
    let stack = get_font("Missing Face, Display, Japanese").unwrap();
    let width = |key: &str, s| measure(s, 32., Some(key), FontStyle::NORMAL).unwrap().0;
    assert_eq!(width(&stack, "ABC"), width(&first, "ABC"));
    assert_ne!(width(&first, "日本語"), width(&second, "日本語"));
    assert_eq!(width(&stack, "日本語"), width(&second, "日本語"));
    assert!(width(&stack, "ABC日本語") > width(&stack, "ABC"));
    load_font("Japanese", &latin).unwrap();
    assert_ne!(get_font("Missing Face, Display, Japanese").unwrap(), stack);
}
