//! Native tree checks; no window or graphics device is needed.
use mocida::{sys, Children, HorizontalAlign, StackAlign, StackOrientation, VerticalAlign};
use mui_runtime::{build_view, build_view_with};
use std::sync::Mutex;

// Native widget creation shares the UI toolkit's process-wide registries.
static UI: Mutex<()> = Mutex::new(());

fn view(source: &str) -> mui_syntax::ast::View {
    let doc = mui_syntax::parse(source);
    assert!(doc.errors.is_empty(), "{:?}", doc.errors);
    doc.views.into_iter().next().unwrap()
}

fn root(children: &Children) -> &sys::UIWidget {
    assert_eq!(children.len(), 1);
    // The native collection owns the widget for the duration of this borrow.
    unsafe { &**(*children.as_ptr()).children }
}

fn size(w: &sys::UIWidget) -> (f32, f32) {
    assert!(!w.width.is_null() && !w.height.is_null());
    unsafe { (*w.width, *w.height) }
}

fn stack(w: &sys::UIWidget) -> &sys::UIStack {
    unsafe {
        let base = &*w.data.cast::<sys::UIWidgetBase>();
        assert_eq!(
            std::ffi::CStr::from_ptr(base.__widget_type).to_bytes(),
            b"@uikit/stack"
        );
        &*w.data.cast::<sys::UIStack>()
    }
}

fn item(parent: &sys::UIStack, index: usize) -> &sys::UIWidget {
    unsafe {
        let items = &*parent.items;
        assert!(index < items.count as usize);
        &**items.children.add(index)
    }
}

#[test]
fn rows_columns_and_flexible_separators_use_native_widgets() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let (tree, _signals) = build_view(&view(
        r#"view V() {
        VStack(alignment: leading, width: 240, padding: 10, spacing: 6) {
            HStack(spacing: 4) {
                Rectangle(width: 20, height: 30)
                Spacer(minLength: 12)
                Divider(thickness: 2)
                Rectangle(width: 30, height: 12)
            }
            Divider()
            HStack(alignment: bottom, spacing: 5) {
                Rectangle(width: 40, height: 20)
                Spacer(width: 7)
                Rectangle(width: 10, height: 10)
            }
        }
    }"#,
    ))
    .unwrap();
    let column = stack(root(&tree));
    assert_eq!(size(root(&tree)), (240.0, 83.0));
    assert_eq!(column.orientation, StackOrientation::Vertical as i32);
    assert_eq!(column.align, StackAlign::Start as i32);
    assert_eq!(size(item(column, 0)), (220.0, 30.0));
    let row = stack(item(column, 0));
    assert_eq!(row.orientation, StackOrientation::Horizontal as i32);
    assert_eq!(row.spacing, 4.0);
    assert_eq!(row.align, StackAlign::Center as i32);
    let spacer = item(row, 1);
    assert_eq!(size(spacer), (12.0, 0.0));
    assert_eq!(spacer.flexGrow, 1.0);
    assert_eq!(spacer.minWidth, 12.0);
    assert_ne!(spacer.propagatingEvents, 0);
    assert_eq!(size(item(row, 2)), (2.0, 0.0));
    assert_eq!(item(row, 2).selfAlign, StackAlign::Stretch as i32 + 1);
    assert_eq!(size(item(column, 1)), (0.0, 1.0));
    assert_eq!(size(item(column, 2)), (67.0, 20.0));
    let fixed = stack(item(column, 2));
    assert_eq!(fixed.align, StackAlign::End as i32);
    assert_eq!(item(fixed, 1).flexGrow, 0.0);
}

#[test]
fn layers_measure_union_and_keep_child_coordinates_and_anchors() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let (tree, _signals) = build_view(&view(
        r#"view V() {
        ZStack(alignment: topTrailing, padding: 4) {
            Rectangle(width: 80, height: 30)
            Rectangle(width: 20, height: 50, anchor: bottomLeft)
            Rectangle(width: 10, height: 10, x: 90, y: 0)
        }
    }"#,
    ))
    .unwrap();
    assert_eq!(size(root(&tree)), (108.0, 58.0));
    let layers = stack(root(&tree));
    assert_eq!(layers.freeLayout, 1);
    assert_eq!(layers.spacing, 0.0);
    let check = |i, v: VerticalAlign, h: HorizontalAlign| {
        let ptr = item(layers, i).alignment;
        assert!(!ptr.is_null());
        let a = unsafe { &*ptr };
        assert_eq!(a.vertical.value, v.bits());
        assert_eq!(a.horizontal.value, h.bits());
    };
    check(0, VerticalAlign::Top, HorizontalAlign::Right);
    check(1, VerticalAlign::Bottom, HorizontalAlign::Left);
    assert!(item(layers, 2).alignment.is_null());
    assert_eq!(item(layers, 2).x, 90.0);
}

#[test]
fn classic_stack_metrics_reactive_insets_and_custom_components_still_work() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let mut registry = mui_syntax::loader::Registry::new();
    registry.insert(
        "Spacer".to_string(),
        view("view Spacer() { Rectangle(width: 21, height: 13) }"),
    );
    let (tree, _signals) = build_view_with(
        &view(
            r#"view V() {
        mut is_macos = signal("1")
        Stack(orientation: horizontal, gap: 2, padding: [1,2,3,4],
              paddingLeft: ${is_macos == "1" ? 80 : 14}) {
            Spacer()
            Rectangle(width: 7, height: 7, margin: 2, marginLeft: 4)
        }
    }"#,
        ),
        &registry,
    )
    .unwrap();
    let row = stack(root(&tree));
    assert_eq!((row.paddingLeft, row.paddingRight), (80.0, 2.0));
    assert_eq!(row.align, StackAlign::Start as i32);
    assert_eq!(size(item(row, 0)), (21.0, 13.0));
    assert_eq!(size(root(&tree)), (118.0, 17.0));
}

#[test]
fn bound_toggle_follows_host_updates_and_preserves_sibling_values() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let (tree, signals) = build_view(&view(
        r#"view V() {
        mut snap = signal(true)
        mut level = signal(68)
        VStack() {
            Toggle(isOn: snap)
            Slider(bind: level, min: 0, max: 100)
        }
    }"#,
    ))
    .unwrap();
    let column = stack(root(&tree));
    // The controls are opaque. Use only public FFI to read the switch;
    // pointer/drag dispatch is covered by the headless example script.
    unsafe {
        let data = item(column, 0).data;
        let tag = (*data.cast::<sys::UIWidgetBase>()).__widget_type;
        assert_eq!(std::ffi::CStr::from_ptr(tag).to_bytes(), b"@uikit/switch");
        let toggle = item(column, 0).data.cast::<sys::UISwitch>();
        assert_eq!(sys::UISwitch_IsOn(toggle), 1);
        signals.set_int("snap", 0);
        assert_eq!(sys::UISwitch_IsOn(toggle), 0);
        assert_eq!(signals.get("level"), Some(68));
        signals.set_int("snap", 1);
        signals.set_int("level", 52);
        assert_eq!(sys::UISwitch_IsOn(toggle), 1);
        assert_eq!(signals.get("level"), Some(52));
    }
}

#[test]
fn invalid_bindings_do_not_silently_render_dead_controls() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    for control in [
        "Toggle(isOn: missing)",
        "Toggle(isOn: value == 1)",
        "Slider(bind: value, value: 1)",
        "Slider(bind: value, onChange: { value += 1 })",
    ] {
        let source = format!("view V() {{ mut value = signal(1)\n {control} }}");
        assert!(build_view(&view(&source)).is_err(), "{control}");
    }
}

/// Use the original Stack spelling so the same benchmark runs on both sides
/// of a layout change. Time native widget construction and teardown, not parsing.
#[test]
#[ignore = "run in release mode with --ignored --nocapture to compare layout changes"]
fn inspector_build_benchmark() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let mut source = String::from(
        r#"view Inspector() {
            mut is_windows = signal("1")
            mut is_macos = signal("0")
            mut is_linux = signal("0")
            Stack(orientation: vertical, gap: 0, width: 360) {
        "#,
    );
    for _ in 0..100 {
        source.push_str(
            r#"Stack(orientation: horizontal, gap: 8, padding: 4, align: center, width: 360) {
                Rectangle(width: 16, height: 16, radius: 4, background: #5577cc)
                Rectangle(width: 200, height: 12, radius: 5, background: #202735)
                Rectangle(width: 52, height: 20, radius: 6, background: #314056)
            }
            "#,
        );
    }
    source.push_str("} }");
    let view = view(&source);
    let once = || {
        let (children, _signals) = build_view(std::hint::black_box(&view)).unwrap();
        assert_eq!(children.len(), 1);
    };
    for _ in 0..5 {
        once();
    }
    let mut samples = [0; 15];
    for t in &mut samples {
        let start = std::time::Instant::now();
        for _ in 0..20 {
            once();
        }
        *t = start.elapsed().as_micros() / 20;
    }
    samples.sort_unstable();
    eprintln!(
        "401 widgets, median build + drop: {} us ({samples:?})",
        samples[7]
    );
}

#[test]
fn bare_vertical_toggle_retains_compact_track_and_control_id() {
    let _ui = UI.lock().unwrap_or_else(|e| e.into_inner());
    let (tree, _signals) = build_view(&view(
        r#"view DefaultAppearance() {
            mut snap = signal(1)
            VStack(width: 240, alignment: stretch) {
                Toggle(id: snap_track, isOn: snap)
            }
        }"#,
    ))
    .unwrap();
    let column = stack(root(&tree));
    let track = item(column, 0);
    assert_eq!(size(root(&tree)), (240.0, 28.0));
    assert_eq!(size(track), (40.0, 24.0));
    assert_eq!(track.selfAlign, StackAlign::End as i32 + 1);
    assert_eq!(track.marginTop, 2.0);
    assert_eq!(track.marginBottom, 2.0);
    // The toggle itself retains its semantic id, not a decoration wrapper.
    unsafe {
        let base = &*track.data.cast::<sys::UIWidgetBase>();
        assert_eq!(std::ffi::CStr::from_ptr(base.__widget_type).to_bytes(), b"@uikit/switch");
        assert!(!track.id.is_null());
        assert_eq!(std::ffi::CStr::from_ptr(track.id).to_bytes(), b"snap_track");
    }
}
