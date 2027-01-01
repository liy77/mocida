use super::*;

fn form(doc: &Document) -> Form<'_> {
    let cfg = crate::window_config(doc, "Test");
    Form::prepare(doc, &cfg).unwrap()
}
fn target(f: &Form<'_>, kind: i32) -> usize {
    // Native controls have reserved slots. Only visible painted hits use the pool.
    let state = &f.composed.as_ref().unwrap().state;
    state.map.iter().position(|&id| {
        id != 0 && {
            let h = &state.hits[id - 1];
            h.kind == kind
        }
    }).unwrap()
}
fn label(f: &Form<'_>, text: &str) -> (f32, f32) {
    let frame = f.composed.as_ref().unwrap().frame.borrow();
    let l = frame
        .labels
        .iter()
        .find(|l| l.text.contains(text))
        .unwrap_or_else(|| panic!("expected {text}"));
    (l.x, l.y)
}
fn pixels(f: &Form<'_>) -> Vec<u32> {
    f.composed.as_ref().unwrap().frame.borrow().pixels.clone()
}

fn capsule(extra: &str) -> Document {
    mui_syntax::parse(&format!(r##"
        App() {{
            width: 393
            height: 116
            background: #151515
            entry: Test
        }}
        view Test() {{
            Stack(freeLayout: true, width: 393, height: 116) {{
                Glass(x: 16, y: 32, width: 361, height: 52, glassShape: "capsule",
                      effect: "liquid-glass", interactive: true, transition: 0 {extra}) {{}}
            }}
        }}"##))
}

#[test]
fn glass_capsule_is_neutral_and_lit_from_above_and_below() {
    let sample = |extra: &str| {
        let doc = capsule(extra);
        let p = pixels(&form(&doc));
        let at = |x: usize, y: usize| p[y * 393 + x] & 0xffffff;
        [at(190, 58), at(190, 32), at(190, 83), at(16, 58), at(190, 85)]
    };
    let [center, top, bottom, side, shadow] = sample("");
    assert!((50..=54).contains(&(center & 255)), "{center:x}");
    assert_eq!(center, (center & 255) * 0x010101);
    assert_eq!(top, bottom);
    assert!((85..=100).contains(&(top & 255)), "{top:x}");
    assert!(side <= center && shadow < 0x151515);
    assert_eq!(sample(", glassShadow: 0")[4], 0x151515);
    assert_eq!(sample(", glassStyle: \"identity\""), [0x151515; 5]);
    assert_eq!(sample(", glassStyle: \"clear\"")[0], 0x151515);
    assert!(sample(", glassAppearance: \"light\"")[0] > 0x909090);
}

#[test]
fn glass_union_spans_gaps_only_in_its_namespace() {
    let gap = |ns: &str| {
        let doc = mui_syntax::parse(&format!(r##"view Test() {{
            Stack(freeLayout: true, width: 220, height: 100, background: #151515) {{
                Glass(x: 10, y: 20, width: 60, height: 60, glassUnion: "actions", glassNamespace: "a") {{}}
                Glass(x: 150, y: 20, width: 60, height: 60, glassUnion: "actions", glassNamespace: "{ns}") {{}}
            }}
        }}"##));
        let mut f = form(&doc);
        f.layout(220, 100);
        pixels(&f)[50 * 220 + 110] & 255
    };
    assert_eq!(gap("b"), 21);
    assert_eq!(gap("a"), 52);
}

#[test]
fn glass_materializes_without_moving_and_identity_skips_animation() {
    for mode in ["materialize", "identity", "matchedGeometry"] {
        let doc = capsule(&format!(", glassTransition: \"{mode}\""));
        let f = form(&doc);
        assert_eq!(pixels(&f)[58 * 393 + 190] & 255, 52);
    }
    let doc = mui_syntax::parse(r##"
        view Test() {
            mut show = signal(0)
            Stack(freeLayout: true, width: 300, height: 160, background: #151515) {
                Glass(x: 10, y: 10, width: 250, height: 50, glassShape: "capsule",
                      glassTransition: "materialize", transition: 300, glassVisibility: show) {}
                Button("Show", variant: "glass", x: 10, y: 88, width: 120, height: 40, onClick: { show = 1 })
                Button("Hide", variant: "glassProminent", x: 150, y: 88, width: 120, height: 40, onClick: { show = 0 })
            }
        }"##);
    let mut f = form(&doc);
    f.layout(300, 160);
    let sample = |f: &Form<'_>| {
        let frame = f.composed.as_ref().unwrap().frame.borrow();
        frame.pixels[35 * frame.width + 55] & 255
    };
    assert_eq!(sample(&f), 21);
    assert_ne!(pixels(&f)[108 * 300 + 32], pixels(&f)[108 * 300 + 172]);
    f.event(material_button(&f, "Show"), 1, "").unwrap();
    f.composed.as_mut().unwrap().clock -= std::time::Duration::from_millis(35);
    f.refresh_composed().unwrap();
    assert!((22..52).contains(&sample(&f)));
    settle(&mut f);
    assert_eq!(sample(&f), 52);
    f.event(material_button(&f, "Hide"), 1, "").unwrap();
    settle(&mut f);
    assert_eq!(sample(&f), 21);
}

#[test]
fn glass_demo_switches_selection() {
    let doc = mui_syntax::parse(include_str!("../../../../mui/examples/native_glass_capsules.mui"));
    let mut f = form(&doc);
    let start = pixels(&f);
    f.composed.as_mut().unwrap().render_at_scale(&f.env, 393, 166, 3.).unwrap();
    let triple = pixels(&f);
    let at = |y: usize| (triple[y * 1179 + 700] & 255) as i32;
    for (y, value) in [(96, 106), (97, 90), (98, 79), (100, 61), (175, 52), (250, 90), (251, 105)] {
        assert!((at(y) - value).abs() <= 5, "row {y} was {}", at(y));
    }
    if let Some(path) = std::env::var_os("MOCIDA_CAPSULE_PREVIEW") {
        let mut frame = f.composed.as_ref().unwrap().frame.borrow_mut();
        let labels = frame.labels.clone();
        assert!(frame.words_run(&labels, Rect::new(0., 0., 1179., 498.)));
        let mut encoder = png::Encoder::new(std::fs::File::create(path).unwrap(), 1179, 498);
        encoder.set_color(png::ColorType::Rgb);
        let bytes = frame.pixels.iter().flat_map(|p| [(*p >> 16) as u8, (*p >> 8) as u8, *p as u8]).collect::<Vec<_>>();
        encoder.write_header().unwrap().write_image_data(&bytes).unwrap();
    }
    f.event(target(&f, 7), 1, "").unwrap();
    assert_eq!(f.env.get("tab"), Some("0"));
    assert_ne!(start[115 * 393 + 50], pixels(&f)[115 * 393 + 50]);
}

#[test]
#[ignore = "manual timing of a moving highlight, run with --nocapture"]
fn glass_pointer_timing() {
    let doc = capsule("");
    let mut f = form(&doc);
    let id = target(&f, 6);
    let start = Instant::now();
    for i in 0..500 {
        f.event(id, 5, &format!("{},58", 60 + i % 270)).unwrap();
    }
    eprintln!("500 moves: {:?}", start.elapsed());
    let p = pixels(&f);
    f.event(id, 5, "62,58").unwrap();
    assert!(pixels(&f) != p);
}

/// Lets time pass until no scroll glides any more.
fn rest(f: &mut Form<'_>) {
    while !f.composed.as_ref().unwrap().state.glides.is_empty() {
        f.composed.as_mut().unwrap().clock -= std::time::Duration::from_secs(1);
        f.refresh_composed().unwrap();
    }
}
#[test]
fn inline_window_nested_scroll_and_sticky_header() {
    let doc = mui_syntax::parse(include_str!("../../../../mui/examples/css_rest.mui"));
    let cfg = crate::window_config(&doc, "Fallback");
    assert_eq!(
        (cfg.width, cfg.height, cfg.title.as_str()),
        (820, 680, "CSS Rest")
    );
    let mut f = form(&doc);
    let pos = label(&f, "Sticky header");
    let initial = pixels(&f);
    let scroll = target(&f, 1);
    f.event(scroll, 9, "100,300,90").unwrap();
    rest(&mut f);
    assert_eq!(pos, label(&f, "Sticky header"));
    assert!(initial != pixels(&f));
    assert_eq!(f.composed.as_ref().unwrap().state.scroll[0].1, 0.);
    f.event(scroll, 9, "100,300,1000").unwrap();
    rest(&mut f);
    assert!(f.composed.as_ref().unwrap().state.scroll[0].1 > 0.);
    label(&f, "Rounded overflow clip");
    f.layout(640, 680);
    assert_eq!(pixels(&f).len(), 640 * 680);
}

#[test]
fn toggle_and_slider_refresh_conditional_labels_and_material() {
    for (source, text, unit) in [
        (
            include_str!("../../../../mui/examples/materials.mui"),
            "Copper alloy",
            "0 px",
        ),
        (
            include_str!("../../../../mui/examples/swift_stacks.mui"),
            "Objects move freely",
            "0 %",
        ),
    ] {
        let doc = mui_syntax::parse(source);
        let mut f = form(&doc);
        let before = pixels(&f);
        f.event(target(&f, 3), 1, "10,10").unwrap();
        label(&f, text);
        assert!(before != pixels(&f));
        f.event(target(&f, 2), 2, "0,0").unwrap();
        label(&f, unit);
    }
}

#[test]
fn workbench_changes_metal_and_captures_drag() {
    let doc = mui_syntax::parse(include_str!(
        "../../../../mui/examples/material_workbench.mui"
    ));
    let mut f = form(&doc);
    let base = pixels(&f);
    let select = material_button(&f, "Gold");
    f.event(select, 1, "").unwrap();
    label(&f, "Active alloy: Gold");
    assert_ne!(base[210 * 900 + 200], pixels(&f)[210 * 900 + 200]);
    let drag = target(&f, 5);
    f.event(drag, 2, "500,180").unwrap();
    f.event(drag, 7, "540,210").unwrap();
    assert_eq!((f.controls[drag].x, f.controls[drag].y), (510, 196));
    assert_eq!(f.env.get("lensX"), Some("510"));
    f.event(drag, 8, "540,210").unwrap();
    f.event(drag, 7, "800,490").unwrap();
    assert_eq!(f.env.get("lensX"), Some("510"));
}

#[test]
fn glass_controls_and_optical_lighting_change_pixels() {
    let doc = mui_syntax::parse(include_str!("../../../../mui/examples/glass.mui"));
    let mut f = form(&doc);
    let mut previous = pixels(&f);
    for button in ["+", "Vibrancy HUD", "Acrylic / Frost"] {
        let i = material_button(&f, button);
        f.event(i, 1, "").unwrap();
        let current = pixels(&f);
        assert!(previous != current, "{button}");
        previous = current;
    }
    f.event(target(&f, 1), 9, "80,480,300").unwrap();
    rest(&mut f);
    assert!(f.controls.last().unwrap().y + 36 <= 700);
    let doc = mui_syntax::parse(include_str!(
        "../../../../mui/examples/material_interaction.mui"
    ));
    let mut f = form(&doc);
    let before = pixels(&f);
    f.event(target(&f, 5), 5, "130,200").unwrap();
    assert!(before != pixels(&f));
}

#[test]
fn focus_and_fade_preserve_editor_state_and_stop_clock() {
    let doc = mui_syntax::parse(include_str!("../../../../mui/examples/css_polish.mui"));
    let mut f = form(&doc);
    let input = target(&f, -5);
    let before = pixels(&f);
    f.event(input, 11, "1").unwrap();
    assert!(before != pixels(&f));
    f.event(input, 0, "visão").unwrap();
    f.event(input, 11, "0").unwrap();
    assert_eq!(f.slots[input].text.to_str().unwrap(), "visão");
    let doc = mui_syntax::parse(include_str!("../../../../mui/examples/visual_fx.mui"));
    let mut f = form(&doc);
    assert_eq!(f.controls[0].value, 1);
    f.composed.as_mut().unwrap().clock -= std::time::Duration::from_secs(2);
    f.event(0, 10, "").unwrap();
    assert_eq!(f.controls[0].value, 0);
}

// Freeze just the ambient clock for exact frame comparisons. Interactive
// and transition springs must still return to their initial pixels.
fn freeze_current(source: &str) -> Document {
    mui_syntax::parse(
        &source
            .replace("flowSpeed: speed * 0.01", "flowSpeed: 0")
            .replace(
                "effect: \"liquid-metal\"",
                "effect: \"liquid-metal\", flowSpeed: 0",
            )
            .replace(
                "material: \"liquid-metal\"",
                "material: \"liquid-metal\", flowSpeed: 0",
            ),
    )
}

#[test]
fn surface_lab_sliders_control_the_material_pixels() {
    let doc = freeze_current(include_str!(
        "../../../../mui/examples/native_surface_lab.mui"
    ));
    let mut f = form(&doc);
    let first = target(&f, 2);
    let light = target(&f, 6);
    // Compare only the materials. A slider thumb or numeric label also changes.
    let crop = |f: &Form<'_>, x: usize, width: usize| {
        let frame = f.composed.as_ref().unwrap().frame.borrow();
        (139..306)
            .flat_map(|y| {
                frame.pixels[y * 900 + x..y * 900 + x + width]
                    .iter()
                    .copied()
            })
            .collect::<Vec<u32>>()
    };
    let neutral = crop(&f, 36, 350);
    f.event(light, 5, "125,185").unwrap();
    assert!(neutral != crop(&f, 36, 350));
    f.event(first, 12, "Home").unwrap();
    f.event(light, 5, "125,185").unwrap();
    assert!(neutral == crop(&f, 36, 350));
    f.event(light, 4, "").unwrap();
    for index in 1..4 {
        let before = crop(&f, 520, 164);
        f.event(first + index, 12, "Home").unwrap();
        assert!(
            before != crop(&f, 520, 164),
            "unchanged lens for slider {index}"
        );
    }
}

#[test]
fn glass_material_colors_styles_and_grouping() {
    let doc = freeze_current(include_str!(
        "../../../../mui/examples/native_surface_lab.mui"
    ));
    let mut f = form(&doc);
    let slider = target(&f, 2);
    let lens = |f: &Form<'_>| {
        let b = f.composed.as_ref().unwrap().frame.borrow();
        (166..274)
            .flat_map(|y| b.pixels[y * 900 + 520..y * 900 + 684].iter().copied())
            .collect::<Vec<_>>()
    };
    for i in 4..=6 {
        let before = lens(&f);
        f.event(slider + i, 12, "Home").unwrap();
        assert_ne!(before[54 * 164 + 80], lens(&f)[54 * 164 + 80]);
    }
    for i in [8, 9, 10] {
        let before = lens(&f);
        f.event(slider + i, 12, "Home").unwrap();
        assert!(before != lens(&f));
    }
    for name in ["Claro", "Sem vidro", "Regular"] {
        let before = lens(&f);
        let index = material_button(&f, name);
        f.event(index, 1, "").unwrap();
        settle(&mut f);
        assert!(before != lens(&f));
    }
    let drag = target(&f, 5);
    f.event(drag, 2, "580,220").unwrap();
    f.event(drag, 7, "662,220").unwrap();
    f.event(drag, 8, "662,220").unwrap();
    let toggle = target(&f, 3);
    let joined = pixels(&f)[221 * 900 + 793];
    f.event(toggle + 1, 1, "").unwrap();
    settle(&mut f);
    assert_ne!(joined, pixels(&f)[221 * 900 + 793]);
}

fn settle(f: &mut Form<'_>) {
    for _ in 0..36 {
        if f.controls[0].value == 0 {
            return;
        }
        f.composed.as_mut().unwrap().clock -= std::time::Duration::from_millis(60);
        f.event(0, 10, "").unwrap();
    }
    panic!("idle material should stop requesting frames");
}
fn material_button(f: &Form<'_>, name: &str) -> usize {
    // Native controls have reserved slots. Only visible painted hits use the pool.
    let state = &f.composed.as_ref().unwrap().state;
    state.map.iter().position(|&id| {
        id != 0 && {
            let h = &state.hits[id - 1];
            h.label == name
        }
    }).unwrap()
}

#[test]
fn control_bindings_and_interruptible_material_transitions() {
    let doc = freeze_current(include_str!(
        "../../../../mui/examples/native_liquid_controls.mui"
    ));
    let mut f = form(&doc);
    let segment = target(&f, 8);
    let first = pixels(&f);
    f.event(segment, 12, "End").unwrap();
    assert_eq!(f.env.get("shape"), Some("2"));
    assert_eq!(f.controls[0].value, 1);
    f.composed.as_mut().unwrap().clock -= std::time::Duration::from_millis(50);
    f.event(0, 10, "").unwrap();
    let middle = pixels(&f);
    assert!(first != middle);
    f.event(segment, 12, "Home").unwrap();
    settle(&mut f);
    assert!(pixels(&f) == first);
    let choose = material_button(&f, "Gold");
    f.event(choose, 2, "281,402").unwrap();
    assert_eq!(f.env.get("alloy"), Some("Chrome"));
    f.event(choose, 1, "281,402").unwrap();
    assert_eq!(f.env.get("alloy"), Some("Gold"));
    f.event(material_button(&f, "Vidro"), 1, "").unwrap();
    assert_eq!(f.env.get("kind"), Some("liquid-glass"));
    let input = target(&f, -5);
    f.event(input, 0, "Studio").unwrap();
    label(&f, "Studio");
    let slider = target(&f, 2);
    f.event(slider, 12, "Home").unwrap();
    assert_eq!(f.env.get("polish"), Some("0"));
    let check = target(&f, 3);
    f.event(check, 1, "").unwrap();
    f.event(check + 1, 1, "").unwrap();
    assert_eq!(f.env.get("buddy"), Some("0"));
    assert_eq!(f.env.get("react"), Some("0"));
    f.event(material_button(&f, "Restaurar"), 1, "").unwrap();
    settle(&mut f);
    assert_eq!(f.env.get("polish"), Some("86"));
    assert_eq!(f.env.get("react"), Some("1"));
}

#[test]
fn spring_reversal_keeps_velocity_and_settles() {
    let mut s = motion::Spring::default();
    let mut running = false;
    assert_eq!(s.advance(0., 240., 16., &mut running), 0.);
    let x = s.advance(1., 240., 16., &mut running);
    assert!(running && x > 0. && x < 1.);
    assert!(s.advance(0., 240., 1., &mut running) > x);
    for _ in 0..60 {
        running = false;
        s.advance(0., 240., 16., &mut running);
    }
    assert!(!running);
}

#[test]
fn metal_advects_at_rest_and_keeps_a_local_wake() {
    let src = r#"view Metal(){ Stack(freeLayout: true,width: 340,height: 180){
        Glass(effect: "liquid-metal", width: 320,height: 164,radius: 30) {}
    } }"#;
    let doc = mui_syntax::parse(src);
    let mut f = form(&doc);
    let tick = |f: &mut Form<'_>| {
        f.composed.as_mut().unwrap().clock -= std::time::Duration::from_millis(52);
        f.event(0, 10, "").unwrap();
    };
    let start = pixels(&f);
    assert_eq!(f.controls[0].value, 1);
    for _ in 0..6 {
        tick(&mut f);
    }
    let end = pixels(&f);
    let w = f.client_width as usize;
    let mut changed = 0;
    for y in 30..134 {
        for x in 32..288 {
            let i = y * w + x;
            if (start[i] & 255).abs_diff(end[i] & 255) > 10 {
                changed += 1;
            }
        }
    }
    assert!(changed > 1200, "only {changed} samples moved");
    let stopped = mui_syntax::parse(&src.replace("radius: 30", "radius: 30, flowSpeed: 0"));
    let mut f = form(&stopped);
    let first = pixels(&f);
    assert_eq!(f.controls[0].value, 0);
    let light = target(&f, 6);
    f.event(light, 5, "70,80").unwrap();
    f.event(light, 5, "180,80").unwrap();
    f.event(light, 4, "").unwrap();
    for _ in 0..8 {
        tick(&mut f);
    }
    assert!(first != pixels(&f));
    settle(&mut f);
    assert!(first == pixels(&f));
    let reduced = mui_syntax::parse(&src.replace("radius: 30", "radius: 30, reduceMotion: true"));
    assert_eq!(form(&reduced).controls[0].value, 0);
}

#[test]
fn text_wrap_fit_and_spacing() {
    let mut size = 16.;
    assert_eq!(
        text_lines("azul ouro", "word", &mut size, false, 50.),
        ["azul", "ouro"]
    );
    assert_eq!(
        text_lines("áó語", "char", &mut size, false, 12.),
        ["á", "ó", "語"]
    );
    assert!(text_lines("abcdef", "ellipsis", &mut size, false, 33.)[0].ends_with('…'));
    text_lines("abcdef", "shrink", &mut size, false, 33.);
    assert!(size < 16.);
    let doc = mui_syntax::parse(
        r#"view Test(){Stack(freeLayout: true,background: #141414){
        Text("azul ouro",wrap: word,width: 50,size: 16,lineSpacing: 4)
    }}"#,
    );
    let f = form(&doc);
    assert_eq!(label(&f, "ouro").1 - label(&f, "azul").1, 24.);
}

#[test]
fn wheel_reaches_a_scroll_inside_a_free_layout_root() {
    let doc = mui_syntax::parse(
        r#"view Test(){Stack(freeLayout: true,width: 300,height: 300,background: #141414){
        Scroll(x: 0,y: 50,width: 300,height: 100){
            Stack(freeLayout: true,width: 300,height: 600){ Text("fim",x: 10,y: 560) }
        }
    }}"#,
    );
    let mut f = form(&doc);
    let surface = target(&f, 1);
    f.event(surface, 9, "100,20,300").unwrap();
    rest(&mut f);
    assert_eq!(f.composed.as_ref().unwrap().state.scroll[0].1, 0.);
    f.event(surface, 9, "100,100,300").unwrap();
    rest(&mut f);
    assert_eq!(f.composed.as_ref().unwrap().state.scroll[0].1, 300.);
}

#[test]
fn auto_ink_reads_against_what_is_behind() {
    let ink = |background: &str| {
        let doc = mui_syntax::parse(&format!(
            r#"view Test(){{Stack(freeLayout: true,width: 200,height: 60,background: #000000){{
            Rectangle(x: 0,y: 0,width: 200,height: 60,background: {background})
            Text("oi",x: 10,y: 10,color: auto)
        }}}}"#
        ));
        let f = form(&doc);
        let frame = f.composed.as_ref().unwrap().frame.borrow();
        frame.labels.iter().find(|l| l.text == "oi").unwrap().color
    };
    set_auto_ink(None);
    assert_eq!(ink("#f4f6fa"), 0xff0b1326);
    assert_eq!(ink("#101828"), 0xffffffff);
    set_auto_ink(Some(true));
    assert_eq!(ink("#101828"), 0xff0b1326);
    set_auto_ink(None);
}

#[test]
fn focus_tick_glides_a_scroll_to_its_item_and_the_wheel_interrupts() {
    let rows: String = (1..=20).map(|i| format!("Text(\"linha {i}.\", width: 280, height: 40)\n")).collect();
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ mut go = signal(0)
        Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
        Scroll(x: 0,y: 0,width: 300,height: 200,anchor: "bottom",focusItem: 5,focusTick: go){{ {rows} }}
        Button("ir",x: 0,y: 250,width: 80,height: 30,onClick: {{ go += 1 }})
    }}}}"#
    ));
    let at = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0].1;
    let mut f = form(&doc);
    let end = at(&f);
    assert_eq!(end, 600.);
    let button = target(&f, 7);
    f.event(button, 2, "10,10").unwrap();
    f.event(button, 1, "10,10").unwrap();
    std::thread::sleep(std::time::Duration::from_millis(120));
    f.refresh_composed().unwrap();
    let midway = at(&f);
    assert!(midway < end && midway > 80., "{midway}");
    std::thread::sleep(std::time::Duration::from_millis(420));
    f.refresh_composed().unwrap();
    // Row 5 spans 160..200: centred in 200 points means 80 above.
    assert_eq!(at(&f), 80.);
    let button = target(&f, 7);
    f.event(button, 2, "10,10").unwrap();
    f.event(button, 1, "10,10").unwrap();
    let surface = target(&f, 1);
    f.event(surface, 9, "100,100,300").unwrap();
    std::thread::sleep(std::time::Duration::from_millis(60));
    f.refresh_composed().unwrap();
    rest(&mut f);
    assert_eq!(at(&f), 380.);
}

#[test]
fn escape_closes_only_what_is_on_top() {
    let doc = mui_syntax::parse(
        r#"view Test(){ mut photo = signal(1)
        mut menu = signal(1)
        Stack(freeLayout: true,width: 300,height: 300,background: #141414){
        if photo == 1 {
            ZStack(width: 300, height: 300, onEscape: { photo = 0 }) { Rectangle(width: 300, height: 300, fill: #000000) }
        }
        if menu == 1 {
            ZStack(width: 80, height: 80, onEscape: { menu = 0 }) { Rectangle(width: 80, height: 80) }
        }
    }}"#,
    );
    let mut f = form(&doc);
    let open = |f: &Form| (f.env.get("photo").map(str::to_owned), f.env.get("menu").map(str::to_owned));
    let is = |a: &str, b: &str| (Some(a.to_owned()), Some(b.to_owned()));
    f.event(0, 15, "").unwrap();
    assert_eq!(open(&f), is("1", "0"));
    f.event(0, 15, "").unwrap();
    assert_eq!(open(&f), is("0", "0"));
    f.event(0, 15, "").unwrap();
    assert_eq!(open(&f), is("0", "0"), "nothing is left to close");
}

#[test]
fn a_picture_takes_a_click_where_its_scroll_shows_it() {
    let doc = mui_syntax::parse(
        r#"view Test(){ mut seen = signal(0)
        mut photo = signal("a.png")
        Stack(freeLayout: true,width: 300,height: 300,background: #141414){
        Scroll(x: 0,y: 0,width: 300,height: 100){
            Rectangle(width: 200, height: 60)
            Image(photo, width: 200, height: 90, onClick: { seen += 1 })
            Rectangle(width: 200, height: 200)
        }
    }}"#,
    );
    let mut f = form(&doc);
    let at = target(&f, 5);
    assert_eq!((f.controls[at].y, f.controls[at].height), (60, 40), "cut by the Scroll");
    f.event(at, 2, "10,70").unwrap();
    f.event(at, 1, "10,70").unwrap();
    assert_eq!(f.env.get("seen"), Some("1"));

    // Now bring the whole photo into the viewport. Its hit area must move too.
    let surface = target(&f, 1);
    f.event(surface, 9, "10,70,60").unwrap();
    rest(&mut f);
    let at = target(&f, 5);
    assert_eq!((f.controls[at].y, f.controls[at].height), (0, 90));
    f.event(at, 2, "10,15").unwrap();
    f.event(at, 1, "10,15").unwrap();
    assert_eq!(f.env.get("seen"), Some("2"));
}

#[test]
fn focus_item_minus_one_glides_to_the_end_of_new_rows() {
    let rows: String = (1..=20).map(|i| format!("Text(\"linha {i}.\", width: 280, height: 40)\n")).collect();
    let more: String = (1..=5).map(|i| format!("if go > 0 {{ Text(\"nova {i}.\", width: 280, height: 40) }}\n")).collect();
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ mut go = signal(0)
        Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
        Scroll(x: 0,y: 0,width: 300,height: 200,anchor: "bottom",focusItem: 0 - 1,focusTick: go){{ {rows} {more} }}
        Button("ir",x: 0,y: 250,width: 80,height: 30,onClick: {{ go += 1 }})
    }}}}"#
    ));
    let at = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0].1;
    let mut f = form(&doc);
    let surface = target(&f, 1);
    f.event(surface, 9, "100,100,-300").unwrap();
    rest(&mut f);
    assert_eq!(at(&f), 300.);
    let button = target(&f, 7);
    f.event(button, 2, "10,10").unwrap();
    f.event(button, 1, "10,10").unwrap();
    rest(&mut f);
    assert_eq!(at(&f), 800., "25 rows of 40 in 200 points");
}

#[test]
fn a_long_chat_jump_has_a_deadline_and_precision_input_takes_over() {
    let rows = "Text(\"line\", width: 250, height: 400)\n".repeat(30);
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ mut go = signal(0)
        Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
        Scroll(x: 0,y: 0,width: 300,height: 200,anchor: "bottom",focusItem: 0 - 1,focusTick: go){{ {rows} }}
        Button("latest",x: 0,y: 250,width: 80,height: 30,onClick: {{ go += 1 }})
    }}}}"#
    ));
    let mut f = form(&doc);
    let pos = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0].1;
    let surface = target(&f, 1);
    let button = target(&f, 7);
    assert_eq!(pos(&f), 11800.);
    f.event(surface, 9, "100,100,-11000,1").unwrap();
    assert_eq!(pos(&f), 800.);
    f.event(button, 2, "10,10").unwrap();
    f.event(button, 1, "10,10").unwrap();
    f.composed.as_mut().unwrap().clock -= std::time::Duration::from_millis(400);
    f.refresh_composed().unwrap();
    assert_eq!(pos(&f), 11800.);
    f.event(surface, 9, "100,100,-120").unwrap();
    let before = pos(&f);
    f.event(surface, 9, "100,100,7,1").unwrap();
    rest(&mut f);
    assert_eq!(pos(&f), before + 7.);
}

#[test]
fn a_scroll_says_it_is_near_its_start_and_holds_what_is_read_when_rows_come() {
    // Rows 5 to 24, then 1 to 20: what was the first row becomes the fifth, and one is taller.
    let rows: String = (1..=20)
        .map(|i| format!("if back == 0 {{ Text(\"n{}.\", width: 280, height: 40) }}\nif back > 0 {{ Text(\"n{i}.\", width: 280, height: {}) }}\n", i + 4, if i == 2 { 90 } else { 40 }))
        .collect();
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ mut back = signal(0)
        mut asked = signal(0)
        mut ended = signal(0)
        Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
        Scroll(x: 0,y: 0,width: 300,height: 200,anchor: "bottom",holdItem: 5,holdFrom: 1,holdTick: back,onReachStart: {{ asked += 1 }},onReachEnd: {{ ended += 1 }}){{ {rows} }}
        Button("ir",x: 0,y: 250,width: 80,height: 30,onClick: {{ back += 1 }})
    }}}}"#
    ));
    let at = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0].1;
    let value = |f: &Form<'_>, name: &str| f.env.get(name).unwrap().to_string();
    let mut f = form(&doc);
    let surface = target(&f, 1);
    assert_eq!((at(&f), value(&f, "asked")), (600., "0".into()));
    f.event(surface, 9, "100,100,-420").unwrap();
    rest(&mut f);
    assert_eq!((at(&f), value(&f, "asked")), (180., "0".into()));
    // Within three quarters of a view, and only once.
    f.event(surface, 9, "100,100,-60").unwrap();
    rest(&mut f);
    f.event(surface, 9, "100,100,-40").unwrap();
    rest(&mut f);
    assert_eq!((at(&f), value(&f, "asked"), value(&f, "ended")), (80., "1".into(), "0".into()));
    let button = target(&f, 7);
    f.event(button, 2, "10,10").unwrap();
    f.event(button, 1, "10,10").unwrap();
    // Four rows came above, 210 points of them: the same row is still at the top.
    assert_eq!(at(&f), 290.);
    f.event(surface, 9, "100,100,-200").unwrap();
    rest(&mut f);
    assert_eq!(value(&f, "asked"), "2");
    f.event(surface, 9, "100,100,5000").unwrap();
    rest(&mut f);
    assert_eq!((at(&f), value(&f, "ended")), (650., "1".into()));
}

#[test]
fn a_scroll_runs_under_the_glass_that_follows_it_and_rests_above() {
    let rows = "Rectangle(width: 280, height: 40, fill: #FF0000)\n".repeat(19) + "ZStack(width: 280, height: 40) { Rectangle(width: 280, height: 40, fill: #FF0000) Text(\"fim.\", width: 280, height: 40) }";
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ VStack(width: 300,height: 300,spacing: 10,padding: 10,background: #141414){{
        Scroll(width: 280,height: 60,flexGrow: 1,anchor: "bottom",fadeEdges: 12,runUnder: true){{ {rows} }}
        ZStack(width: 280,height: 50){{ Glass(width: 280,height: 40,effect: "liquid-glass",blur: 10,occlude: true) {{ Rectangle(width: 280, height: 40, fill: #00000000) }} }}
        }} }}"#
    ));
    let mut f = form(&doc);
    let at = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0];
    // How much more red than green: the glass has a light of its own.
    let red = |f: &Form<'_>, y: usize| {
        let wide = f.composed.as_ref().unwrap().frame.borrow().width;
        let p = pixels(f)[y * wide + 150];
        (p >> 16 & 255) as i32 - (p >> 8 & 255) as i32
    };
    // 220 points above the glass, 70 under it, down to the edge of the column.
    let (r, y, max) = at(&f);
    assert_eq!((r.y, r.h, y, max), (10., 290., 580., 580.));
    assert_eq!(label(&f, "fim.").1, 190.);
    // At the end nothing lies under the glass, and the last row is not faded.
    assert!(red(&f, 250) < 60 && red(&f, 225) == 255, "{} {}", red(&f, 250), red(&f, 225));
    let surface = target(&f, 1);
    f.event(surface, 9, "100,100,-60").unwrap();
    rest(&mut f);
    // The rows show through the glass and fade below it.
    assert!(red(&f, 250) > 90, "{}", red(&f, 250));
    assert!(red(&f, 286) > 100 && red(&f, 298) < 30, "{} {}", red(&f, 286), red(&f, 298));
}

#[test]
fn scrolling_reuses_paint_but_observes_theme_and_opacity_changes() {
    let doc = mui_syntax::parse(r##"view Test(){
      mut tint = signal("#ff0000")
      mut alpha = signal(1)
      Stack(freeLayout: true,width: 300,height: 300,background: #262626){
        Scroll(width: 280,height: 220){
          Rectangle(width: 240,height: 470,fill: tint,opacity: alpha,radius: 8)
        }
      }
    }"##);
    let mut f = form(&doc);
    let surface = target(&f, 1);
    f.event(surface, 9, "100,100,7").unwrap();
    let red = pixels(&f);
    f.refresh_composed().unwrap();
    assert!(red == pixels(&f));
    f.env.vars.insert("tint".into(), "#0088ff".into());
    f.refresh_composed().unwrap();
    let blue = pixels(&f);
    assert!(red != blue);
    f.env.vars.insert("alpha".into(), "0.5".into());
    f.refresh_composed().unwrap();
    assert!(blue != pixels(&f));
    let mut fresh = form(&doc);
    fresh.env.vars.clone_from(&f.env.vars);
    fresh.composed.as_mut().unwrap().state.scroll[0].1 = 7.;
    fresh.refresh_composed().unwrap();
    assert!(pixels(&f) == pixels(&fresh));
}

#[test]
fn moving_glass_matches_a_fresh_paint_through_both_scroll_edges() {
    let doc = mui_syntax::parse(r##"view Test(){
      Stack(freeLayout: true,width: 300,height: 300,background: #262626){
        Scroll(width: 280,height: 220){
          Rectangle(width: 240,height: 170,fill: #00000000)
          Glass(width: 150,height: 40,effect: "liquid-glass",blur: 8,noise: 0){}
          Rectangle(width: 240,height: 260,fill: #00000000)
        }
      }
    }"##);
    let mut f = form(&doc);
    for y in [40., 55., 65., 150., 190., 80., 0.] {
        let paint = |form: &mut Form<'_>| {
            form.composed.as_mut().unwrap().state.scroll[0].1 = y;
            form.refresh_composed().unwrap();
            pixels(form)
        };
        let moved = paint(&mut f);
        let reference = paint(&mut form(&doc));
        assert!(moved == reference, "translated glass differs at offset {y}");
    }
}

#[test]
fn scrolling_under_glass_restores_the_full_detail_frame() {
    let rows = (0..24).map(|i| format!(
        r#"ZStack(width: 277,height: 37) {{
            Rectangle(width: 277,height: 37,fill: {},radius: 10)
            Text("Message {i}",width: 230,height: 24)
        }}"#, if i % 2 == 0 { "#18436a" } else { "#67143d" }
    )).collect::<Vec<_>>().join("\n");
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ Stack(freeLayout: true,width: 301,height: 257,background: #141414){{
          Scroll(x: 0,y: 0,width: 281,height: 250){{ {rows} }}
          Glass(x: 1,y: 190,width: 275,height: 49,effect: "liquid-glass",blur: 12,occlude: true){{}}
        }} }}"#
    ));
    let mut f = form(&doc);
    let surface = target(&f, 1);
    f.event(surface, 9, "100,100,120").unwrap();
    assert!(!f.composed.as_ref().unwrap().frame.borrow().scrolling.is_empty());
    rest(&mut f);
    f.composed.as_mut().unwrap().state.wheeled = None;
    f.refresh_composed().unwrap();
    let settled = pixels(&f);
    assert!(f.composed.as_ref().unwrap().frame.borrow().scrolling.is_empty());
    // A separate first paint of the same scroll position has no retained lens or sample.
    let mut reference = form(&doc);
    reference.composed.as_mut().unwrap().state.scroll[0].1 = 120.;
    reference.refresh_composed().unwrap();
    assert_eq!(settled.iter().zip(pixels(&reference)).filter(|(a, b)| **a != *b).count(), 0);
}

#[test]
fn wheel_pace_changes_only_the_glide_duration() {
    for (pace, first) in [("", 12.), (",wheelPace: 40", 27.)] {
        let doc = mui_syntax::parse(&format!(
            r#"view Test(){{ Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
            Scroll(x: 0,y: 0,width: 300,height: 200{pace}){{ Stack(width: 280,height: 800){{ Text("row") }} }} }} }}"#
        ));
        let mut f = form(&doc);
        let surface = target(&f, 1);
        let at = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0].1;
        f.event(surface, 9, "100,100,120").unwrap();
        assert_eq!(at(&f), first);
        rest(&mut f);
        assert_eq!(at(&f), 120.);
        f.event(surface, 9, "100,100,7").unwrap();
        assert_eq!(at(&f), 127.);
    }
}

#[test]
fn the_wheel_glides_adds_up_and_stops_at_the_end() {
    let rows: String = (1..=20).map(|i| format!("Text(\"linha {i}.\", width: 280, height: 40)\n")).collect();
    let doc = mui_syntax::parse(&format!(
        r#"view Test(){{ Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
        Scroll(x: 0,y: 0,width: 300,height: 200){{ {rows} }} }} }}"#
    ));
    let at = |f: &Form<'_>| f.composed.as_ref().unwrap().state.scroll[0].1;
    let mut f = form(&doc);
    let surface = target(&f, 1);
    f.event(surface, 9, "100,100,120").unwrap();
    let first = at(&f);
    assert!(first > 0. && first < 120., "{first}");
    assert!(f.composed.as_ref().unwrap().state.animate);
    // A second step on the way goes on from the first one's goal.
    f.event(surface, 9, "100,100,120").unwrap();
    assert!(at(&f) >= first);
    rest(&mut f);
    assert_eq!(at(&f), 240.);
    // A small step, as from a touchpad, follows the finger.
    f.event(surface, 9, "100,100,7").unwrap();
    assert_eq!(at(&f), 247.);
    // An idle timer between two precision samples should do no drawing.
    let state = &f.composed.as_ref().unwrap().state;
    let rendered = state.frame_no;
    assert!(state.settling);
    f.event(0, 10, "").unwrap();
    assert_eq!(f.composed.as_ref().unwrap().state.frame_no, rendered);
    f.composed.as_mut().unwrap().state.wheeled = Some(Instant::now() - std::time::Duration::from_millis(200));
    f.event(0, 10, "").unwrap();
    assert!(!f.composed.as_ref().unwrap().state.moving);
    assert!(f.composed.as_ref().unwrap().state.frame_no > rendered);
    // Ten 12-unit precision samples in one dispatch still follow the finger.
    f.event(surface, 9, "100,100,120,1").unwrap();
    assert_eq!(at(&f), 367.);
    f.event(surface, 9, "100,100,-120,1").unwrap();
    assert_eq!(at(&f), 247.);
    assert!(f.composed.as_ref().unwrap().state.glides.is_empty());
    // With the pointer at rest and nothing gliding, a step still starts by itself.
    f.event(surface, 9, "100,100,5000").unwrap();
    assert!(at(&f) > 247. && at(&f) <= 282. && f.composed.as_ref().unwrap().state.animate);
    let previous = at(&f);
    f.composed.as_mut().unwrap().clock -= std::time::Duration::from_millis(250);
    f.refresh_composed().unwrap();
    assert!(at(&f) > previous && at(&f) <= previous + 84.);
    let reverse = at(&f);
    f.event(surface, 9, "100,100,-120").unwrap();
    rest(&mut f);
    assert_eq!(at(&f), reverse - 120.);
    f.event(surface, 9, "100,100,5000").unwrap();
    rest(&mut f);
    assert_eq!(at(&f), 600.);
    f.event(surface, 9, "100,100,-120").unwrap();
    assert!(at(&f) < 600.);
}

#[test]
fn fill_width_follows_the_widest_child_of_a_hugging_column() {
    let doc = mui_syntax::parse(
        r#"view Test(){Stack(freeLayout: true,width: 600,height: 200,background: #141414){
        HStack(width: 600,spacing: 0){ VStack(alignment: start,spacing: 0){
            VStack(alignment: start,paddingLeft: 6,paddingRight: 6,fillWidth: true){
                HStack(width: 100,height: 20,fillWidth: true){ Text("a") Spacer() Text("fim") }
            }
            Rectangle(width: 300,height: 20,fill: #FFFFFF)
        } }
    }}"#,
    );
    let f = form(&doc);
    assert!(label(&f, "fim").0 > 250., "{:?}", label(&f, "fim"));
}

#[test]
fn opacity_mixes_a_shape_with_what_is_behind_it() {
    let src = r#"view Test(){Stack(freeLayout: true,width: 100,height: 100,background: #000000){
        Rectangle(x: 0,y: 0,width: 100,height: 100,fill: #FFFFFF,opacity: 0.5)
    }}"#;
    let doc = mui_syntax::parse(src);
    let f = form(&doc);
    let grey = pixels(&f)[f.client_width as usize * 50 + 50] & 255;
    assert!((120..136).contains(&grey), "{grey}");
}

/// A text that takes what is left of its row ends with an ellipsis there, not at its own width.
#[test]
fn a_text_that_grows_in_a_row_is_cut_at_the_width_it_gets() {
    let shown = |prefix: &str| {
        let doc = mui_syntax::parse(&format!(
            r#"view Test(){{VStack(background: #101010){{HStack(spacing: 4,width: 160,height: 20,overflow: clip){{
            Text("{prefix}",size: 11,height: 15)
            Text("a long message that never fits in this row at all",size: 11,width: 1,flexGrow: 1,height: 15,wrap: ellipsis)
        }}}}}}"#
        ));
        let f = form(&doc);
        let frame = f.composed.as_ref().unwrap().frame.borrow();
        let text = frame.labels.iter().find(|l| l.text.starts_with("a l")).expect("the message").text.clone();
        text
    };
    let (short, long) = (shown("Al:"), shown("Alexandra:"));
    assert!(short.ends_with('…') && long.ends_with('…'), "{short} | {long}");
    assert!(short.chars().count() > long.chars().count(), "{short} | {long}");
}

#[test]
fn a_photo_hides_the_text_under_it() {
    let file = |name: &str, alpha: u8| {
        let path = std::env::temp_dir().join(format!("mui-{name}-{}.png", std::process::id()));
        let mut png = png::Encoder::new(std::fs::File::create(&path).unwrap(), 2, 2);
        png.set_color(png::ColorType::Rgba);
        png.set_depth(png::BitDepth::Eight);
        let pixels: Vec<u8> = (0..4).flat_map(|_| [200, 40, 40, alpha]).collect();
        png.write_header().unwrap().write_image_data(&pixels).unwrap();
        path
    };
    let initials = |path: &std::path::Path| {
        let doc = mui_syntax::parse(&format!(
            r#"view Test(){{Stack(freeLayout: true,width: 200,height: 60,background: #101010){{
            Text("MS",x: 13,y: 14,size: 14,color: #FFFFFF)
            Image("{}",x: 0,y: 0,width: 46,height: 46,fillMode: cover,radius: 23)
            Text("depois",x: 4,y: 14,size: 14)
        }}}}"#,
            path.file_name().unwrap().to_str().unwrap()
        ));
        let cfg = crate::window_config(&doc, "Test");
        let f = Form::prepare_in(&doc, &cfg, path.parent()).unwrap();
        let frame = f.composed.as_ref().unwrap().frame.borrow();
        assert!(frame.labels.iter().any(|l| l.text == "depois"));
        assert!(!frame.labels.iter().filter(|l| l.text == "MS").any(|l| {
            l.layout.is_none_or(|(_, clip, _)| clip.x < 30. && clip.x + clip.w > 14.)
        }));
        // How much the letters show in the pixels.
        (16..32).flat_map(|y| (14..34).map(move |x| (x, y))).map(|(x, y)| frame.pixels[y * frame.width + x] >> 8 & 255).max().unwrap()
    };
    let (photo, veil) = (file("photo", 255), file("veil", 90));
    assert!(initials(&photo) < 60);
    assert!(initials(&veil) > 120, "seen through it");
    let _ = (std::fs::remove_file(photo), std::fs::remove_file(veil));
}

#[test]
fn what_is_drawn_over_a_text_lies_on_it() {
    let scene = |over: &str| {
        format!(
            r##"view Test(){{ Stack(freeLayout: true,width: 300,height: 300,background: #000000){{
            Text("MMMMMMMM", x: 0, y: 0, size: 40, color: #FFFFFF, width: 300, height: 60)
            {over}
            Text("claro", x: 0, y: 200, size: 14, color: #FFFFFF, width: 100, height: 20) }} }}"##
        )
    };
    // The brightest pixel where the words are, and whether they are still a label.
    let look = |over: &str| {
        let doc = mui_syntax::parse(&scene(over));
        let f = form(&doc);
        let frame = f.composed.as_ref().unwrap().frame.borrow();
        let words = frame.labels.iter().any(|l| l.text.starts_with("MMM"));
        assert!(frame.labels.iter().any(|l| l.text == "claro"), "what comes later stays a label");
        let top = (30..55).flat_map(|y| (20..200).map(move |x| (x, y))).map(|(x, y)| frame.pixels[y * frame.width + x] & 255).max();
        (words, top.unwrap())
    };
    assert_eq!(look(""), (true, 0));
    // A shade darkens the words with everything else.
    let (words, top) = look("Rectangle(x: 0, y: 0, width: 300, height: 300, fill: #000000B3)");
    assert!(!words && (60..95).contains(&top), "{words} {top}");
    // An opaque one hides them.
    assert_eq!(look("Rectangle(x: 0, y: 0, width: 300, height: 300, fill: #000000)"), (false, 0));
    // A glass blurs them, without being told to.
    let (words, top) = look(r##"Glass(x: 0, y: 0, width: 300, height: 300, effect: "liquid-glass", blur: 20) { Rectangle(width: 10, height: 10, fill: #00000000) }"##);
    assert!(!words && top > 10, "{words} {top}");
    // One that only stands beside them does not take them down.
    assert!(look("Rectangle(x: 280, y: 0, width: 20, height: 100, fill: #FF0000)").0);
}

#[test]
fn dashes_go_around_a_border_and_only_it_is_painted_again() {
    let doc = mui_syntax::parse(
        r##"view Test(){ Stack(freeLayout: true,width: 300,height: 200,background: #000000){
        Rectangle(x: 20,y: 20,width: 260,height: 160,radius: 20,fill: #00000000,borderWidth: 2,borderColor: #FFFFFF,
            borderStyle: "dashed",borderDash: 10,borderGap: 8,borderFlow: 60)
        } }"##,
    );
    let mut f = form(&doc);
    let row = |f: &Form<'_>, y: usize| -> Vec<u32> {
        let wide = f.composed.as_ref().unwrap().frame.borrow().width;
        pixels(f)[y * wide + 45..y * wide + 255].iter().map(|p| p & 255).collect()
    };
    let before = row(&f, 20);
    let lit = before.iter().filter(|v| **v > 200).count() as f32 / before.len() as f32;
    assert!((0.45..0.65).contains(&lit), "{lit}");
    let edges = before.windows(2).filter(|w| w[0] < 128 && w[1] >= 128).count();
    assert!((10..=13).contains(&edges), "{edges}");
    assert!(f.composed.as_ref().unwrap().state.animate);
    std::thread::sleep(std::time::Duration::from_millis(60));
    f.event(0, 10, "").unwrap();
    assert_ne!(before, row(&f, 20));
    assert!(row(&f, 100).iter().all(|v| *v == 0));
}

#[test]
fn the_clock_of_a_message_on_its_way_turns() {
    let shown = |state: u8| {
        let doc = mui_syntax::parse(&format!(
            r##"view Test(){{ Stack(freeLayout: true,width: 100,height: 60,background: #000000){{
            Ticks("{state}", x: 20, y: 10, width: 32, height: 22, color: #FFFFFF) }} }}"##
        ));
        let mut f = form(&doc);
        let first = pixels(&f).to_vec();
        std::thread::sleep(std::time::Duration::from_millis(150));
        if f.controls[0].value == 1 {
            f.event(0, 10, "").unwrap();
        }
        let moved = pixels(&f).to_vec() != first;
        (first.iter().any(|p| p & 255 > 150), moved)
    };
    assert_eq!([shown(4), shown(5), shown(2)], [(true, true), (true, false), (true, false)]);
}

/// Render a deterministic MUI fixture with the same canvas and text shaper as
/// the window. No desktop, live signals, credentials or sidecar processes.
#[cfg(windows)]
#[test]
#[ignore = "set MUI_FIXTURE to a .mui file and MUI_PNG to its output path"]
fn export_composed_fixture() {
    let path = std::path::PathBuf::from(std::env::var_os("MUI_FIXTURE").unwrap());
    let source = std::fs::read_to_string(&path).unwrap();
    let doc = mui_syntax::parse(&source);
    let cfg = crate::window_config(&doc, "Fixture");
    let f = Form::prepare_in(&doc, &cfg, path.parent()).unwrap();
    let frame = f.composed.as_ref().unwrap().frame.borrow();
    let pixels = paint::shown::of(&frame);
    let mut rgb = Vec::with_capacity(3 * pixels.len());
    for p in pixels {
        rgb.extend_from_slice(&[(p >> 16) as u8, (p >> 8) as u8, p as u8]);
    }
    let file = std::fs::File::create(std::env::var_os("MUI_PNG").unwrap()).unwrap();
    let mut encoder = png::Encoder::new(file, frame.width as u32, frame.height as u32);
    encoder.set_color(png::ColorType::Rgb);
    encoder.write_header().unwrap().write_image_data(&rgb).unwrap();
}

#[test]
fn modal_buttons_park_background_targets_but_keep_their_own_controls() {
    let doc = mui_syntax::parse(r#"view Test(){
        mut opened = signal(1)
        mut hit = signal(0)
        Stack(freeLayout: true, width: 300, height: 200) {
            Button("Behind", x: 20, y: 16, width: 140, height: 36, onClick: { hit = 1 })
            if opened == 1 {
                Button("", variant: "row", modal: true, width: 300, height: 200, onClick: { opened = 0 })
                Button("Front", x: 20, y: 16, width: 140, height: 36, onClick: { hit = 2 })
            }
        }
    }"#);
    let mut f = form(&doc);
    let s = &f.composed.as_ref().unwrap().state;
    assert_eq!(s.hits[0].visible.w, 0.);
    assert!(!s.map.contains(&1));
    let front = s.map.iter().position(|&id| id == 3).unwrap();
    f.event(front, 1, "26,20").unwrap();
    assert_eq!(f.env.get("hit"), Some("2"));
    let shield = target(&f, 7);
    f.event(shield, 1, "240,150").unwrap();
    assert_eq!(f.env.get("opened"), Some("0"));
    assert!(f.composed.as_ref().unwrap().state.hits[0].visible.w > 0.);
}

#[test]
fn short_model_actions_fit_and_shimmer_animates_only_on_request() {
    let doc = mui_syntax::parse(r#"view Test(){
        Stack(freeLayout: true, width: 300, height: 200, background: #141414) {
            Button("Usar", variant: "row", x: 10, y: 10, width: 56, height: 34, size: 13)
            Text("Pensando", x: 10, y: 74, size: 15, shimmer: true, shimmerColor: #ffffff)
        }
    }"#);
    let f = form(&doc);
    let x = label(&f, "Usar").0;
    assert!((10.0..38.0).contains(&x));
    let state = &f.composed.as_ref().unwrap().state;
    assert!(state.animate || state.still);
}

#[test]
fn button_hover_shares_one_hit_and_focus_does_not_follow_a_reused_menu_slot() {
    let doc = mui_syntax::parse(r#"view Test(){
        mut page = signal(0)
        Stack(freeLayout: true, width: 300, height: 200, background: #141414) {
            if page == 0 {
                Button("", variant: "row", x: 12, y: 10, width: 140, height: 38,
                       hoverBackground: #a9c7ff22, onClick: { page = 1 })
            } else {
                Button("Back", variant: "row", x: 12, y: 10, width: 140, height: 38,
                       hoverBackground: #a9c7ff22, onClick: { page = 0 })
            }
        }
    }"#);
    let mut f = form(&doc);
    let button = target(&f, 7);
    let state = &f.composed.as_ref().unwrap().state;
    assert!(!state.hits.iter().any(|hit| hit.kind == 4));
    f.event(button, 11, "1").unwrap();
    assert_ne!(f.composed.as_ref().unwrap().state.focus, 0);
    f.event(button, 5, "25,20").unwrap();
    assert_eq!(f.composed.as_ref().unwrap().state.pointer, Some((25., 20.)));
    f.event(button, 2, "25,20").unwrap();
    f.event(button, 1, "25,20").unwrap();
    assert_eq!(f.composed.as_ref().unwrap().state.focus, 0);
    assert!(label(&f, "Back").0 > 0.);
}

#[test]
fn a_stack_click_covers_its_labels_and_a_padded_button_fits_its_text() {
    let doc = mui_syntax::parse(
        r#"view Test(){ mut home = signal(0)
        Stack(freeLayout: true, width: 400, height: 80, background: #141414) {
            HStack(x: 8, y: 8, gap: 6, alignment: center, onClick: { home = 1 }) {
                Text("NexusLLM", size: 18, weight: bold)
                if true { Text("Noyevel", size: 17) }
            }
            Button("NexusLLM", x: 8, y: 48, variant: "flat", paddingLeft: 0, paddingRight: 0, size: 18)
        }
    }"#,
    );
    let mut f = form(&doc);
    let group = target(&f, 5);
    let wide = f.controls[group].width;
    assert!(wide < 220, "labels stay next to each other, got {wide}");
    f.event(group, 2, "20,16").unwrap();
    f.event(group, 1, "20,16").unwrap();
    assert_eq!(f.env.get("home"), Some("1"));
    // Only the browser host reads the accessibility tree.
    #[cfg(feature = "webgpu")]
    assert_eq!(f.composed_accessibility(group).unwrap()["name"], "NexusLLM Noyevel");
    let button = target(&f, 7);
    assert!(f.controls[button].width < 160, "padding is part of the button width");
}
