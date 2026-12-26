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
        .map(|i| format!("Stack(width: 260, height: 40, background: \"{}\", radius: 9){{ Text(\"linha {i}\", width: 200, height: 20) }}\n", if i % 2 == 0 { "#224466" } else { "#884422" }))
        .collect();
    let doc = mui_syntax::parse(&format!(
        r##"view Test(){{ mut n = signal(0)
        mut k = signal(0)
        Stack(freeLayout: true, width: 400, height: 320, background: "#141414", reduceMotion: 1){{
            Rectangle(x: 0, y: 0, width: 400, height: 320, gradientFrom: "#102030", gradientTo: "#503010")
            Scroll(x: 10, y: 10, width: 280, height: 240, fadeEdges: 24, radius: 12){{ {rows} }}
            Glass(x: 20, y: 180, width: 240, height: 48, radius: 24, occlude: true){{ Text("vidro", x: 10, y: 10) }}
            if k == 1 {{ Rectangle(x: 200, y: 40, width: 120, height: 60, background: "#80ff3366", radius: 14, rotation: 12) }}
            if k == 3 {{ Rectangle(x: 200, y: 40, width: 120, height: 60, background: "#80ff3366", radius: 14, rotation: 12) }}
            Text("n = {{n}}", x: 300, y: 20, color: auto)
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
    check(&mut f, size, "still");
    let wheel = target(&f, 1, 0);
    for (step, y) in [("scroll", 33), ("scroll on", 170), ("scroll back", -60)] {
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
}
