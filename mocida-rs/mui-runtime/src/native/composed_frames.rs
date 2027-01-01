//! Work a frame can leave out: laying out again when only what is painted changed, drawing rows
//! of a list that are out of view, and composing the same frame twice or for nothing.
use super::*;

/// Props that only `draw` reads. Layout never looks at them.
const PAINTED: &[&str] = &[
    "opacity", "seen", "progress", "solid", "fill", "background", "color", "gradientFrom", "gradientTo",
    "gradientMid", "borderColor", "hoverBackground", "fillColor", "trackColor", "textColor",
];

/// What the tree of a view reads from the signals.
#[derive(Default)]
pub(super) struct Reads {
    /// Names that may decide the layout.
    layout: HashSet<String>,
    /// Something in the tree could not be followed, so every change lays out again.
    unknown: bool,
    /// Pictures of a fixed size whose source is a signal.
    pictures: HashSet<usize>,
    /// Elements whose cached paint follows a signal.
    styled: HashSet<usize>,
    /// Drawing a frame may ask the host for pixels.
    live: bool,
    /// Some element of the tree runs a handler when drawn.
    handles: bool,
}

fn words(text: &str, out: &mut HashSet<String>) {
    for word in text.split(|c: char| !(c.is_alphanumeric() || c == '_')) {
        if !word.is_empty() && !out.contains(word) {
            out.insert(word.to_owned());
        }
    }
}

/// Every name `e` could read. False for an expression this does not follow.
fn names(e: &Expr, out: &mut HashSet<String>) -> bool {
    match &e.kind {
        ExprKind::Literal(Literal::Str(t)) => t.parts.iter().all(|p| match p {
            StrPart::Lit(s) => {
                words(s, out);
                true
            }
            StrPart::Expr(e) => names(e, out),
        }),
        ExprKind::Literal(_) => true,
        ExprKind::Ident(n) => {
            out.insert(n.clone());
            true
        }
        ExprKind::Member { base, field, .. } => {
            out.insert(field.clone());
            names(base, out)
        }
        ExprKind::Call { callee, args, .. } => names(callee, out) && args.iter().all(|a| names(a, out)),
        ExprKind::Unary { expr, .. } => names(expr, out),
        ExprKind::Binary { lhs, rhs, .. } | ExprKind::NullCoalesce { lhs, rhs } => names(lhs, out) && names(rhs, out),
        ExprKind::Ternary { cond, then, els } => names(cond, out) && names(then, out) && names(els, out),
        _ => false,
    }
}

const HANDLED: [&str; 3] = ["onEnd", "onReachStart", "onReachEnd"];

/// Whether drawing this layout may run a handler.
fn handles(item: &Item<'_>) -> bool {
    HANDLED.iter().any(|name| find_prop(item.el, name).is_some()) || item.children.iter().any(handles)
}

fn fixed(el: &Element, key: &str) -> bool {
    find_prop(el, key).is_some()
}

impl Reads {
    fn of(root: &Element) -> Self {
        let mut reads = Self::default();
        reads.element(root, true, false);
        reads
    }
    fn follow(&mut self, e: &Expr) {
        if !names(e, &mut self.layout) {
            self.unknown = true;
        }
    }
    fn element(&mut self, el: &Element, root: bool, repeated: bool) {
        if is_viewport(el) {
            self.live = true;
            self.unknown = true;
            return;
        }
        let plain = !root && !repeated;
        if let Some(e) = &el.positional {
            let picture = plain && el.name == "Image" && fixed(el, "width") && fixed(el, "height")
                && el.children.is_empty() && !literal_label(e);
            let mut read = HashSet::new();
            if picture && names(e, &mut read) {
                self.pictures.insert(element_key(el));
            } else {
                self.follow(e);
            }
        }
        for prop in &el.props {
            let name = prop.name.as_str();
            match &prop.value {
                PropValue::Handler(_) => {
                    self.handles |= HANDLED.contains(&name);
                }
                PropValue::Expr(e) => {
                    let mut read = HashSet::new();
                    // A video's props and anything named like a signal binding stay with the layout.
                    if plain && el.name != "Video" && PAINTED.contains(&name) && names(e, &mut read) {
                        if !read.is_empty() {
                            self.styled.insert(element_key(el));
                        }
                    } else {
                        self.follow(e);
                    }
                }
                PropValue::Mui(mui_syntax::ast::MuiValue::Enum { ty, member }) => {
                    self.layout.insert(member.clone());
                    self.layout.extend(ty.iter().cloned());
                }
                PropValue::Mui(_) => {}
            }
        }
        self.nodes(&el.children, repeated);
    }
    fn nodes(&mut self, nodes: &[Node], repeated: bool) {
        for node in nodes {
            match node {
                Node::Element(el) => self.element(el, false, repeated),
                Node::If { cond_raw, then, els, .. } => {
                    words(cond_raw, &mut self.layout);
                    self.nodes(then, repeated);
                    self.nodes(els.as_deref().unwrap_or_default(), repeated);
                }
                Node::For { body, .. } => self.nodes(body, true),
                _ => self.unknown = true,
            }
        }
    }
    /// Brings a kept layout up to date with the signals. False when a label is not valid.
    fn patch(&self, item: &mut Item<'_>, env: &Env) -> bool {
        let key = element_key(item.el);
        if self.styled.contains(&key) {
            item.paint.take();
        }
        if self.pictures.contains(&key) {
            if let Some(e) = &item.el.positional {
                let label = render_label(e, env);
                if label.contains('\0') || label.len() > 65535 {
                    return false;
                }
                if label != item.label {
                    item.label = label;
                    return true;
                }
            }
        }
        item.children.iter_mut().all(|c| self.patch(c, env))
    }
}

/// What a view remembers between frames to leave work out.
#[derive(Default)]
pub(super) struct Frames {
    reads: Option<Reads>,
    /// The ink and scale the last frame was drawn with.
    drawn: (Option<u32>, u32),
    /// The frame an animation tick asks for waits for the host's tick.
    holding: bool,
    held: bool,
    /// Drawing the kept layout may run a handler.
    handles: bool,
    /// Layouts made, for tests.
    pub(super) layouts: u32,
}

impl Frames {
    fn reads(&mut self, root: &Element) -> &Reads {
        self.reads.get_or_insert_with(|| Reads::of(root))
    }
    /// Notes whether drawing a new layout may run handlers. Those of hidden branches wait.
    pub(super) fn laid(&mut self, tree: &Element, root: &Item<'_>) {
        self.handles = self.reads(tree).handles && handles(root);
    }
    fn live(&mut self, root: &Element) -> bool {
        self.reads(root).live || self.handles
    }
}

/// Whether two copies of the signals hold the same values.
fn alike(copy: &HashMap<String, String>, now: &HashMap<String, String>) -> bool {
    copy.len() == now.len() && (copy.iter().eq(now.iter()) || copy == now)
}

impl Composition<'_> {
    /// True when the signals that changed since the last frame leave the kept layout as it is.
    /// The layout then shows their new values.
    pub(super) fn only_repaints(&mut self, env: &Env, width: i32, height: i32) -> bool {
        let Some((at, root)) = self.laid.as_mut() else { return false };
        let (was, now): (&HashMap<String, String>, &HashMap<String, String>) = (&self.values.signals, &env.vars);
        if *at != (width, height) || was.len() != now.len() || was.iter().eq(now.iter()) {
            return false;
        }
        let reads = self.state.frames.reads(self.root);
        if reads.unknown {
            return false;
        }
        let mut changed = false;
        for (name, value) in now {
            match was.get(name) {
                Some(old) if old == value => {}
                Some(_) if !reads.layout.contains(name) => changed = true,
                _ => return false,
            }
        }
        changed && reads.patch(root, env)
    }
    /// Notes what the frame being drawn depends on besides the signals.
    pub(super) fn drawn(&mut self, scale: f32, laid: bool) {
        let frames = &mut self.state.frames;
        frames.drawn = (pinned_ink(), scale.to_bits());
        frames.layouts += u32::from(laid);
    }
    /// Whether drawing now would give the frame already shown.
    fn unchanged(&mut self, env: &Env, width: i32, height: i32) -> bool {
        let s = &mut self.state;
        let scale = content_scale();
        if s.browser || s.animate || s.sprites || s.lift || !s.glides.is_empty()
            || self.looked.elapsed() > LOOK_AGAIN
            || s.frames.drawn != (pinned_ink(), scale.to_bits())
            || self.frame.borrow().spoiled
            || self.laid.as_ref().is_none_or(|(at, _)| *at != (width, height))
            || s.frames.live(self.root)
            || !alike(&self.values.signals, &env.vars)
        {
            return false;
        }
        // Motion that starts next must count from now, as if this frame had been drawn.
        s.elapsed = self.clock.elapsed().as_secs_f32() * 1000.;
        self.tweened = Instant::now();
        true
    }
}

impl Form<'_> {
    /// Keeps the frame of the coming animation tick until the host has ticked too.
    pub(in crate::native) fn hold_frame(&mut self) -> bool {
        let Some(layer) = self.composed.as_mut() else { return false };
        if layer.laid.is_none() || layer.state.frames.live(layer.root) {
            return false;
        }
        layer.state.frames.holding = true;
        true
    }
    /// True when the frame asked for now is kept for `release_frame`.
    pub(in crate::native) fn keeps_frame(&mut self) -> bool {
        match self.composed.as_mut() {
            Some(layer) if layer.state.frames.holding => {
                layer.state.frames.held = true;
                true
            }
            _ => false,
        }
    }
    /// Draws the kept frame together with what the host changed.
    pub(in crate::native) fn release_frame(&mut self, dirty: bool) -> Result<(), &'static str> {
        let Some(layer) = self.composed.as_mut() else { return Ok(()) };
        layer.state.frames.holding = false;
        let held = std::mem::take(&mut layer.state.frames.held);
        if dirty {
            return self.refresh_composed();
        }
        if !held {
            return Ok(());
        }
        if layer.unchanged(&self.env, self.client_width, self.client_height) {
            // The host asks again if it wants another tick.
            self.controls[0].value = 0;
            return Ok(());
        }
        self.refresh_composed()
    }
}

/// A target or menu inside a row out of view.
struct Mark<'a> {
    el: &'a Element,
    label: String,
    at: Rect,
    /// 4 for a hover area, 7 for a button, 0 for a right-click menu.
    kind: i32,
    hover: bool,
}

/// A subtree inside a Scroll that, out of view, only keeps its targets.
pub(super) struct Away<'a> {
    top: f32,
    bottom: f32,
    marks: Vec<Mark<'a>>,
}

/// Room around a row for what it draws past its edges.
const ROOM: f32 = 24.;

/// Finds the rows of every Scroll that can be left out while out of view.
pub(super) fn prepare(item: &mut Item<'_>, inside: bool) {
    let inside = inside && lit(item.el, "scale", 1.) == 1. && find_prop(item.el, "hoverScale").is_none();
    let inside = inside || item.el.name == "Scroll";
    for child in &mut item.children {
        if inside && !child.sticky {
            let mut marks = Vec::new();
            if let Some((top, bottom)) = measure(child, (0., 0.), &mut marks) {
                child.away = Some(Box::new(Away { top, bottom, marks }));
                continue;
            }
        }
        prepare(child, inside);
    }
}

fn measure<'a>(item: &Item<'a>, origin: (f32, f32), marks: &mut Vec<Mark<'a>>) -> Option<(f32, f32)> {
    let el = item.el;
    let name = el.name.as_str();
    let button = name == "Button";
    if button {
        if !matches!(&*keyword(el, "variant"), "row" | "flat") {
            return None;
        }
    } else if !matches!(name, "VStack" | "HStack" | "ZStack" | "Stack" | "Grid" | "Text" | "Rectangle" | "Spacer" | "Image" | "Divider" | "Ring") {
        return None;
    }
    if item.sticky || item.ticks == 4 || el.props.iter().any(|p| match p.name.as_str() {
        "onClick" | "ticks" => !button && !(name == "Image" && p.name == "onClick"),
        "onEscape" | "modal" | "interactive" | "scale" | "hoverScale" | "rotation" | "shadow" | "textShadow" | "rich"
        | "reflect" | "filterBlur" | "animateIn" | "fadeIn" | "onEnd" | "pointerLight" | "material" | "effect" | "spin"
        | "gaze" | "blink" | "hoverRotate" | "borderFlow" | "shimmer" | "glassEffectID" | "glassTransition" | "glassStyle" => true,
        _ => false,
    }) {
        return None;
    }
    let r = item.rect.offset(origin.0, origin.1);
    let hover = find_prop(el, "hoverBackground").is_some();
    let leaf = matches!(name, "Text" | "Image");
    if !leaf {
        if find_prop(el, "onRightClick").is_some() {
            marks.push(Mark { el, label: String::new(), at: r, kind: 0, hover: false });
        }
        if button {
            marks.push(Mark { el, label: item.label.clone(), at: r, kind: 7, hover });
        } else if hover {
            marks.push(Mark { el, label: item.label.clone(), at: r, kind: 4, hover });
        }
    }
    let room = ROOM + if name == "Ring" { lit(el, "thickness", 2.5).abs() } else { 0. };
    let tall = r.h.max(item.pad.1 + item.size * 1.5);
    let mut span = (r.y - room, r.y + tall + room);
    if !button {
        for child in &item.children {
            let (top, bottom) = measure(child, (r.x, r.y), marks)?;
            span = (span.0.min(top), span.1.max(bottom));
        }
    }
    Some(span)
}

impl<'a> Interaction<'a> {
    /// Keeps the targets of a row out of view, in the order and with the areas `draw` gives them.
    pub(super) fn pass_over(&mut self, away: &Away<'a>, origin: (f32, f32), clip: Rect) -> bool {
        if origin.1 + away.bottom >= clip.y && origin.1 + away.top <= clip.y + clip.h {
            return false;
        }
        if self.pressed || self.modal_start.is_some() {
            return false;
        }
        let mut id = self.hits.len();
        for mark in away.marks.iter().filter(|m| m.kind != 0) {
            id += 1;
            let r = mark.at.offset(origin.0, origin.1);
            let key = element_key(mark.el);
            if self.pointer.is_some_and(|(x, y)| r.contains(x, y))
                || mark.hover && self.hover.get(&(key, id)).is_some_and(|v| *v != 0.)
                || mark.kind == 7 && self.feedback.get(&key).is_some_and(|f| !f.at_rest())
            {
                return false;
            }
        }
        for mark in &away.marks {
            let r = mark.at.offset(origin.0, origin.1);
            if mark.kind == 0 {
                self.menus.push((mark.el, r.intersection(clip)));
                continue;
            }
            if self.focus == self.hits.len() + 1 && self.focus_owner != element_key(mark.el) {
                self.focus = 0;
            }
            self.hits.push(Hit {
                el: mark.el,
                area: r,
                visible: if mark.kind == 7 { r.intersection(clip) } else { r },
                kind: mark.kind,
                label: mark.label.clone(),
            });
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn form(doc: &Document) -> Form<'_> {
        let cfg = crate::window_config(doc, "Test");
        Form::prepare(doc, &cfg).unwrap()
    }
    fn layer<'f, 'a>(f: &'f mut Form<'a>) -> &'f mut Composition<'a> {
        f.composed.as_mut().unwrap()
    }
    fn pixels(f: &Form<'_>) -> Vec<u32> {
        f.composed.as_ref().unwrap().frame.borrow().pixels.clone()
    }

    #[test]
    fn glass_behind_a_list_keeps_its_detail_while_the_list_moves() {
        let doc = mui_syntax::parse(r##"view Test(){ Stack(freeLayout: true,width: 300,height: 300,background: #141414){
          Rectangle(x: 0,y: 0,width: 150,height: 300,fill: #305080)
          Glass(x: 10,y: 10,width: 280,height: 280,effect: "liquid-glass",blur: 12){}
          Scroll(x: 20,y: 20,width: 260,height: 200){ Stack(width: 240,height: 900){ Text("row") } }
        } }"##);
        let mut f = form(&doc);
        let before = pixels(&f);
        let surface = layer(&mut f).state.map.iter().position(|&id| id != 0).unwrap();
        f.event(surface, 9, "100,100,7").unwrap();
        assert!(!layer(&mut f).frame.borrow().scrolling.is_empty());
        assert!(!layer(&mut f).frame.borrow().coarse_glass());
        layer(&mut f).state.wheeled = None;
        f.refresh_composed().unwrap();
        let mut fresh = form(&doc);
        layer(&mut fresh).state.scroll[0].1 = 7.;
        fresh.refresh_composed().unwrap();
        assert!(pixels(&f) == pixels(&fresh));
        assert!(before != pixels(&f));
    }

    #[test]
    fn paint_only_signals_keep_the_layout() {
        let doc = mui_syntax::parse(r##"view Test(){
          mut photo = signal("a.png")
          mut done = signal(1)
          mut tint = signal("#ff0000")
          mut wide = signal(100)
          mut hidden = signal(0)
          Stack(freeLayout: true,width: 300,height: 200,background: #141414){
            Image("${photo}",x: 0,y: 0,width: 40,height: 40)
            Ring(x: 50,y: 0,width: 40,height: 40,count: 10,seen: done)
            Rectangle(x: 0,y: 60,width: wide,height: 40,fill: tint)
            Button("go",x: 0,y: 120,width: 80,height: 30,onClick: { hidden = 1 })
          } }"##);
        let mut f = form(&doc);
        let start = layer(&mut f).state.frames.layouts;
        let first = pixels(&f);
        for (name, value) in [("photo", "b.png"), ("done", "6"), ("tint", "#00ff00"), ("hidden", "1")] {
            f.env.vars.insert(name.into(), value.into());
            f.refresh_composed().unwrap();
        }
        assert_eq!(layer(&mut f).state.frames.layouts, start);
        assert_eq!(layer(&mut f).laid.as_ref().unwrap().1.children[0].label, "b.png");
        assert!(first != pixels(&f));
        let mut fresh = form(&doc);
        fresh.env.vars.clone_from(&f.env.vars);
        fresh.refresh_composed().unwrap();
        assert!(pixels(&f) == pixels(&fresh));
        f.env.vars.insert("wide".into(), "150".into());
        f.refresh_composed().unwrap();
        assert_eq!(layer(&mut f).state.frames.layouts, start + 1);
    }

    #[test]
    fn a_host_tick_and_its_frame_are_drawn_once() {
        let doc = mui_syntax::parse(r##"view Test(){ mut wide = signal(100)
          Stack(freeLayout: true,width: 300,height: 200,background: #141414){
            Rectangle(x: 0,y: 0,width: wide,height: 40,fill: #ff0000)
          } }"##);
        let mut f = form(&doc);
        f.refresh_composed().unwrap();
        let count = layer(&mut f).state.frame_no;
        // Nothing moved: the tick draws nothing and lets the timer stop.
        f.controls[0].value = 1;
        assert!(f.hold_frame());
        f.event(0, 10, "").unwrap();
        f.release_frame(false).unwrap();
        assert_eq!(layer(&mut f).state.frame_no, count);
        assert_eq!(f.controls[0].value, 0);
        // A moving frame and a change by the host share one drawing.
        layer(&mut f).state.animate = true;
        assert!(f.hold_frame());
        f.event(0, 10, "").unwrap();
        assert_eq!(layer(&mut f).state.frame_no, count);
        f.env.vars.insert("wide".into(), "200".into());
        f.release_frame(true).unwrap();
        assert_eq!(layer(&mut f).state.frame_no, count + 1);
        assert_eq!(layer(&mut f).laid.as_ref().unwrap().1.children[0].rect.w, 200.);
    }

    #[test]
    fn only_shown_handlers_keep_frames_from_waiting() {
        let doc = mui_syntax::parse(r##"view Test(){ mut open = signal(0)
          mut asked = signal(0)
          Stack(freeLayout: true,width: 300,height: 200,background: #141414){
            if open == 1 {
              Scroll(x: 0,y: 0,width: 300,height: 100,onReachEnd: { asked += 1 }){ Text("row",height: 400) }
            }
          } }"##);
        let mut f = form(&doc);
        f.refresh_composed().unwrap();
        assert!(f.hold_frame());
        f.release_frame(false).unwrap();
        f.env.vars.insert("open".into(), "1".into());
        f.refresh_composed().unwrap();
        assert!(!f.hold_frame());
        f.env.vars.insert("open".into(), "0".into());
        f.refresh_composed().unwrap();
        assert!(f.hold_frame());
    }

    #[test]
    fn rows_out_of_view_keep_their_targets() {
        let rows: String = (0..30).map(|i| format!(
            r##"ZStack(width: 240,height: 40,hoverBackground: #ffffff20,transition: 100){{
              Button("",variant: "row",width: 240,height: 40,onClick: {{ pick = {i} }},onRightClick: {{ pick = {i} }})
              Text("row {i}",width: 200,height: 20)
            }}
"##)).collect();
        let doc = mui_syntax::parse(&format!(
            r##"view Test(){{ mut pick = signal(0)
            Stack(freeLayout: true,width: 300,height: 300,background: #141414){{
            Scroll(x: 10,y: 10,width: 260,height: 200){{ {rows} }} }} }}"##));
        let mut f = form(&doc);
        layer(&mut f).state.scroll[0].1 = 400.;
        f.refresh_composed().unwrap();
        let seen = |f: &mut Form<'_>| {
            let s = &layer(f).state;
            (s.hits.iter().map(|h| (h.kind, h.area, h.visible)).collect::<Vec<_>>(),
             s.menus.iter().map(|m| m.1).collect::<Vec<_>>())
        };
        let (quick, drawn) = (seen(&mut f), pixels(&f));
        fn forget(item: &mut Item<'_>) {
            item.away = None;
            item.children.iter_mut().for_each(forget);
        }
        assert!(layer(&mut f).laid.as_ref().unwrap().1.children[0].children[0].away.is_some());
        forget(&mut layer(&mut f).laid.as_mut().unwrap().1);
        f.refresh_composed().unwrap();
        assert_eq!(quick, seen(&mut f));
        assert!(drawn == pixels(&f));
    }
}
