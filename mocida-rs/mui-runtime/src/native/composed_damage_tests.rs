//! A frame that repaints only what changed holds the same pixels as one drawn whole.
use super::*;

fn pixels(f: &Form<'_>) -> Vec<u32> {
    f.composed.as_ref().unwrap().frame.borrow().pixels.clone()
}
/// Draws the present state whole and compares it with what the partial frames left.
fn check(f: &mut Form<'_>, (w, h): (i32, i32), step: &str) {
    let part = pixels(f);
    f.composed.as_ref().unwrap().frame.borrow_mut().spoiled = true;
    f.layout(w, h);
    let whole = pixels(f);
    let wrong = part.iter().zip(&whole).filter(|(a, b)| a != b).count();
    assert_eq!(wrong, 0, "{step}: {wrong} pixels differ");
}
fn target(f: &Form<'_>, kind: i32, nth: usize) -> usize {
    let c = f.composed.as_ref().unwrap();
    c.state.hits.iter().enumerate().filter(|(_, h)| h.kind == kind).nth(nth).unwrap().0 + 1
}

#[test]
fn partial_frames_match_whole_ones() {
    let rows: String = (1..=30)
        .map(|i| format!("Stack(width: 260, height: 40, background: {}, radius: 9){{ Text(\"linha {i}\", width: 200, height: 20) }}\n", if i % 2 == 0 { "#224466" } else { "#884422" }))
        .collect();
    let doc = mui_syntax::parse(&format!(
        r##"view Test(){{ mut n = signal(0)
        mut k = signal(0)
        Stack(freeLayout: true, width: 400, height: 320, background: #141414, reduceMotion: 1){{
            Rectangle(x: 0, y: 0, width: 400, height: 320, gradientFrom: #102030, gradientTo: #503010)
            Rectangle(x: 5, y: 5, width: 290, height: 250, background: #ffffff66, radius: 18)
            Rectangle(x: 296, y: 5, width: 100, height: 200, background: #00000044, radius: 18)
            Scroll(x: 10, y: 10, width: 280, height: 240, fadeEdges: 24, radius: 12){{ {rows} }}
            Glass(x: 20, y: 180, width: 240, height: 48, radius: 24, occlude: true){{ Text("vidro", x: 10, y: 10) }}
            if k == 1 {{ Rectangle(x: 200, y: 40, width: 120, height: 60, background: #ff336680, radius: 14, rotation: 12) }}
            if k == 3 {{ Rectangle(x: 200, y: 40, width: 120, height: 60, background: #ff336680, radius: 14, rotation: 12) }}
            Text("n = ${{n}}", x: 300, y: 20, color: auto)
            Button("mais", x: 300, y: 250, width: 80, height: 30, onClick: {{ n += 1 }})
            Button("caixa", x: 300, y: 285, width: 80, height: 30, onClick: {{ k += 1 }})
        }}}}"##
    ));
    let cfg = crate::window_config(&doc, "Test");
    let mut f = Form::prepare(&doc, &cfg).unwrap();
    let size = (400, 320);
    f.layout(size.0, size.1);
    f.layout(size.0, size.1);
    let first = pixels(&f);
    assert!(first.iter().collect::<std::collections::HashSet<_>>().len() > 500, "the scene is drawn");
    check(&mut f, size, "still");
    let wheel = target(&f, 1, 0);
    for (step, y) in [("scroll", 33), ("scroll on", 170), ("glide", 90), ("scroll back", -60), ("wheel burst", 1200), ("reverse", -950), ("settle", 23)] {
        f.event(wheel, 9, &format!("100,100,{y}")).unwrap();
        check(&mut f, size, step);
    }
    assert!(first != pixels(&f));
    let buttons: Vec<usize> = {
        let c = f.composed.as_ref().unwrap();
        c.state.hits.iter().enumerate().filter(|(_, h)| h.el.name == "Button").map(|(i, _)| i + 1).collect()
    };
    for (step, at) in [("count", 0), ("box", 1), ("count again", 0), ("no box", 1)] {
        f.event(buttons[at], 1, "").unwrap();
        check(&mut f, size, step);
    }
    f.event(wheel, 9, "100,100,60").unwrap();
    f.event(buttons[1], 1, "").unwrap();
    f.event(wheel, 9, "100,100,-20").unwrap();
    check(&mut f, size, "several frames");
    // Frames in a row share the pixels of the still calls under what moves.
    for y in [31, 32, 33, -20, 35, -30] {
        f.event(wheel, 9, &format!("100,100,{y}")).unwrap();
    }
    assert!(f.composed.as_ref().unwrap().frame.borrow().keeps_ground());
    check(&mut f, size, "frames in a row");
    // The host paints a frame again only when its number changes.
    while f.controls[0].value == 1 {
        f.event(0, 10, "").unwrap();
    }
    f.refresh_composed().unwrap();
    let shown = f.controls[0].fontSize;
    f.refresh_composed().unwrap();
    assert_eq!(f.controls[0].fontSize, shown);
    f.event(buttons[0], 1, "").unwrap();
    assert_ne!(f.controls[0].fontSize, shown);
}

#[test]
fn scrolled_pixels_are_carried_along() {
    let rows: String = (1..=24)
        .map(|i| format!("Stack(width: 300, height: 48, background: {}, radius: 10, borderColor: #ffffff40, borderWidth: 1){{ Text(\"linha {i}\", width: 200, height: 20) Rectangle(width: 40, height: 12, gradientFrom: #ff0000, gradientTo: #0000ff, gradientDir: diagonal) }}\n", if i % 2 == 0 { "#224466" } else { "#884422" }))
        .collect();
    let doc = mui_syntax::parse(&format!(
        r##"view Test(){{
        Stack(freeLayout: true, width: 400, height: 320, background: #141414, reduceMotion: 1){{
            Rectangle(x: 0, y: 0, width: 400, height: 40, background: #202020)
            Rectangle(x: 300, y: 6, width: 80, height: 28, background: #ff541f, radius: 8, shadow: "0 4 16 #FF541F33")
            Scroll(x: 0, y: 40, width: 400, height: 280){{ VStack(width: 400, spacing: 8){{ {rows} }} }}
        }}}}"##
    ));
    let cfg = crate::window_config(&doc, "Test");
    let mut f = Form::prepare(&doc, &cfg).unwrap();
    let size = (400, 320);
    f.layout(size.0, size.1);
    f.layout(size.0, size.1);
    let wheel = target(&f, 1, 0);
    for y in [30, 45, -20, 60, -35] {
        f.event(wheel, 9, &format!("100,100,{y}")).unwrap();
    }
    assert!(f.composed.as_ref().unwrap().frame.borrow().shifts() >= 3, "scrolling carries its pixels");
    // A short step must not repaint the cards the shift already carried.
    let share = f.composed.as_ref().unwrap().frame.borrow().dirty_share();
    assert!(share < 0.45, "a carried scroll repainted {share} of the frame");
    check(&mut f, size, "carried");
    for y in [25, -15, 50] {
        f.event(wheel, 9, &format!("100,100,{y}")).unwrap();
        check(&mut f, size, "carried step");
        f.layout(size.0, size.1);
    }
}