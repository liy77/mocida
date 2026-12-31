//! The browser owns one module per document. Only validated form data crosses the ABI.
use super::*;
use serde_json::{json, Value};
use std::cell::RefCell;

thread_local! {
    static DOC: std::cell::OnceCell<&'static Document> = const { std::cell::OnceCell::new() };
    static FORM: RefCell<Option<Form<'static>>> = const { RefCell::new(None) };
    static OUTPUT: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
    /// The document `resources` parsed, which `mount` takes over.
    static PARSED: RefCell<Option<(String, Box<Document>)>> = const { RefCell::new(None) };
    /// What the browser last received of each control.
    static SENT: RefCell<Vec<Sent>> = const { RefCell::new(Vec::new()) };
    /// The signals the accessibility sent was read from.
    static SIGNALS: RefCell<(u64, HashMap<String, String>)> = RefCell::default();
    /// The effects of each embedded scene as the browser last received them.
    static EFFECTS: RefCell<Vec<Option<([u32; 12], bool)>>> = const { RefCell::new(Vec::new()) };
    /// The labels the browser holds, by the tick of the frame they came with.
    static LABELS: std::cell::Cell<Option<u64>> = const { std::cell::Cell::new(None) };
}

/// State of a control as the browser holds it.
#[derive(PartialEq)]
struct Sent {
    numbers: [i64; 16],
    /// Whether the place is counted from where the content of a Scroll begins.
    rides: bool,
    texts: [Vec<u8>; 3],
    items: Vec<Vec<u8>>,
    accessibility: Option<Value>,
    target: Option<(usize, i32, String)>,
}

fn bytes(p: *const c_char) -> &'static [u8] {
    if p.is_null() {
        &[]
    } else {
        // SAFETY: control strings are owned by the mounted Form and read
        // only during the synchronous snapshot.
        unsafe { CStr::from_ptr(p) }.to_bytes()
    }
}

fn string(p: *const c_char) -> String {
    String::from_utf8_lossy(bytes(p)).into_owned()
}

impl Sent {
    fn numbers(form: &Form<'_>, i: usize) -> ([i64; 16], bool) {
        let (c, info) = (&form.controls[i], &form.info[i]);
        let rider = form.composed_rider(i);
        let [x, y, w, h] = rider.unwrap_or([c.x.into(), c.y.into(), c.width.into(), c.height.into()]);
        let numbers = [
            c.kind.into(), info.parent.into(), info.contentHeight.into(), x, y,
            w, h, c.fontSize.into(), c.bold.into(), c.italic.into(),
            c.textColor.into(), c.imageFit.into(), c.value.into(), c.minimum.into(),
            c.maximum.into(), info.itemCount.into(),
        ];
        (numbers, rider.is_some())
    }

    fn target(form: &Form<'_>, i: usize) -> Option<(usize, i32, String)> {
        form.composed_target(i).map(|(el, kind, label)| (el, kind, label.to_owned()))
    }

    fn of(form: &Form<'_>, i: usize, accessibility: Option<Value>) -> Self {
        let (c, info) = (&form.controls[i], &form.info[i]);
        let (numbers, rides) = Self::numbers(form, i);
        Sent {
            numbers,
            rides,
            texts: [c.text, c.fontFamily, c.assetPath].map(|p| bytes(p).to_vec()),
            items: (0..info.itemCount as usize)
                .map(|j| bytes(unsafe { *info.items.add(j) }).to_vec())
                .collect(),
            accessibility,
            target: Self::target(form, i),
        }
    }

    /// Whether the accessibility sent still holds while the signals stay.
    fn same_target(&self, form: &Form<'_>, i: usize) -> bool {
        match (&self.target, form.composed_target(i)) {
            (None, None) => true,
            (Some((el, kind, label)), Some((e, k, l))) => *el == e && *kind == k && label == l,
            _ => false,
        }
    }

    fn same_texts(&self, form: &Form<'_>, i: usize) -> bool {
        let (c, info) = (&form.controls[i], &form.info[i]);
        [c.text, c.fontFamily, c.assetPath].iter().zip(&self.texts).all(|(&p, t)| bytes(p) == t.as_slice())
            && self.items.len() == info.itemCount as usize
            && self.items.iter().enumerate().all(|(j, t)| bytes(unsafe { *info.items.add(j) }) == t.as_slice())
    }

    /// What the browser needs of control `i` now, or nothing when it holds it already.
    fn update(&mut self, form: &Form<'_>, i: usize, still: bool) -> Option<Value> {
        let (now, rides) = Self::numbers(form, i);
        let texts = self.same_texts(form, i);
        let holds = texts && now == self.numbers && rides == self.rides;
        if !still || !self.same_target(form, i) {
            let accessibility = form.composed_accessibility(i);
            if accessibility != self.accessibility {
                *self = Sent::of(form, i, accessibility);
                return Some(node(form, i, self.accessibility.clone()));
            }
            self.target = Sent::target(form, i);
        }
        if holds {
            return None;
        }
        if texts && now[..3] == self.numbers[..3] && now[7..] == self.numbers[7..] {
            self.numbers = now;
            self.rides = rides;
            let mut place: Vec<Value> = now[3..7].iter().map(|&v| Value::from(v)).collect();
            if rides {
                place.push(Value::from(1));
            }
            return Some(Value::Array(place));
        }
        let accessibility = self.accessibility.take();
        *self = Sent::of(form, i, accessibility);
        Some(node(form, i, self.accessibility.clone()))
    }
}

fn node(form: &Form<'_>, i: usize, accessibility: Option<Value>) -> Value {
    let (c, info) = (&form.controls[i], &form.info[i]);
    // All of these strings and the item pointer table are owned by the
    // mounted Form. No pointers escape the synchronous snapshot.
    let items: Vec<_> = (0..info.itemCount as usize)
        .map(|j| string(unsafe { *info.items.add(j) }))
        .collect();
    let rider = form.composed_rider(i);
    let [x, y, w, h] = rider.unwrap_or([c.x.into(), c.y.into(), c.width.into(), c.height.into()]);
    let mut node = json!({
        "kind": c.kind, "parent": info.parent, "content": info.contentHeight, "items": items,
        "x": x, "y": y, "w": w, "h": h, "text": string(c.text),
        "size": c.fontSize, "bold": c.bold, "italic": c.italic, "font": string(c.fontFamily),
        "color": c.textColor, "mode": c.imageFit, "value": c.value,
        "min": c.minimum, "max": c.maximum, "asset": string(c.assetPath),
    });
    if rider.is_some() {
        node["ride"] = Value::Bool(true);
    }
    if let Some(a) = accessibility {
        node["accessibility"] = a;
    }
    node
}

fn output(result: Result<Value, String>) -> *const c_char {
    let snapshot = result.unwrap_or_else(|error| json!({ "error": error }));
    written(|text| serde_json::to_writer(text, &snapshot).unwrap())
}

/// Hands the browser the JSON that `fill` writes.
fn written(fill: impl FnOnce(&mut Vec<u8>)) -> *const c_char {
    OUTPUT.with(|slot| {
        let mut s = slot.borrow_mut();
        let mut text = std::mem::take(&mut *s);
        text.clear();
        fill(&mut text);
        text.push(0);
        *s = text;
        s.as_ptr().cast()
    })
}

fn signals(form: &Form<'_>) -> Value {
    json!(form
        .integers
        .iter()
        .filter_map(|name| Some((name, form.env.get(name)?.parse::<i32>().ok()?)))
        .collect::<HashMap<_, _>>())
}

/// The whole document.
fn snapshot(form: &Form<'_>, mut nodes: Vec<Value>, layers: Vec<Value>) -> Value {
    let mut attach = |i: usize, key: &str, packet: Value| {
        nodes[i][key] = packet;
    };
    for scene in &form.web_scenes {
        let (i, packet) = scene.web_packet();
        attach(i, "scene", packet);
    }
    for canvas in &form.canvases {
        let (i, packet) = canvas.web(&form.controls);
        attach(i, "canvas", packet);
    }
    let mut model = json!({"width": form.client_width, "height": form.client_height, "dark": form.dark,
           "minWidth": form.min_width, "minHeight": form.min_height, "ride": form.composed_ride()});
    model["signals"] = signals(form);
    model["layers"] = Value::Array(layers);
    model["nodes"] = Value::Array(nodes);
    model
}

#[cfg(test)]
fn whole(form: &Form<'_>) -> Value {
    let nodes = (0..form.controls.len()).map(|i| node(form, i, form.composed_accessibility(i))).collect();
    snapshot(form, nodes, form.web_layers())
}

/// The whole document the first time, and afterwards only what changed: `changed` lists
/// `[index, control]`, where `[x, y, w, h]` is a control that only moved (with a fifth `1`
/// when it rides the Scroll), and `null` stands for signals and labels the browser holds.
fn changes(form: &Form<'_>, out: &mut Vec<u8>) {
    use std::io::Write;
    let first = SENT.with(|sent| sent.borrow().len() != form.controls.len());
    let still = SIGNALS.with(|seen| {
        let mut seen = seen.borrow_mut();
        let vars = &form.env.vars;
        if !first && (seen.0 == vars.stamp() || seen.1.len() == vars.len() && seen.1.iter().eq(vars.iter())) {
            seen.0 = vars.stamp();
            return true;
        }
        seen.0 = vars.stamp();
        seen.1.clone_from(vars);
        false
    });
    if first {
        EFFECTS.with(|e| e.borrow_mut().clear());
        LABELS.with(|l| l.set(None));
        let nodes = SENT.with(|sent| {
            let mut sent = sent.borrow_mut();
            *sent = (0..form.controls.len()).map(|i| Sent::of(form, i, form.composed_accessibility(i))).collect();
            sent.iter().enumerate().map(|(i, s)| node(form, i, s.accessibility.clone())).collect()
        });
        let model = snapshot(form, nodes, layer_changes(form));
        for canvas in &form.canvases {
            if let Some(tick) = model["nodes"][canvas.web_index()]["canvas"]["frame"]["tick"].as_u64() {
                LABELS.with(|l| l.set(Some(tick)));
                canvas.hold_web();
            }
        }
        serde_json::to_writer(out, &model).unwrap();
        return;
    }
    let _ = write!(out, "{{\"width\":{},\"height\":{},\"dark\":{},\"minWidth\":{},\"minHeight\":{},\"ride\":",
        form.client_width, form.client_height, form.dark, form.min_width, form.min_height);
    serde_json::to_writer(&mut *out, &form.composed_ride()).unwrap();
    out.extend_from_slice(b",\"signals\":");
    if still {
        out.extend_from_slice(b"null");
    } else {
        serde_json::to_writer(&mut *out, &signals(form)).unwrap();
    }
    out.extend_from_slice(b",\"layers\":");
    serde_json::to_writer(&mut *out, &layer_changes(form)).unwrap();
    out.extend_from_slice(b",\"changed\":[");
    SENT.with(|sent| {
        let mut sent = sent.borrow_mut();
        let mut any = false;
        for (i, s) in sent.iter_mut().enumerate() {
            let mut change = s.update(form, i, still);
            let scene = form.web_scenes.iter().find(|scene| scene.web_index() == i);
            let canvas = form.canvases.iter().find(|canvas| canvas.web_index() == i);
            if change.is_none() && scene.is_none() && canvas.is_none() {
                continue;
            }
            if any {
                out.push(b',');
            }
            any = true;
            let _ = write!(out, "[{i},");
            if scene.is_none() && canvas.is_none() {
                serde_json::to_writer(&mut *out, &change).unwrap();
                out.push(b']');
                continue;
            }
            let mut control = match change.take() {
                Some(v) if v.is_object() => v,
                _ => node(form, i, s.accessibility.clone()),
            };
            if let Some(scene) = scene {
                control["scene"] = scene.web_packet().1;
            }
            serde_json::to_writer(&mut *out, &control).unwrap();
            if let Some(canvas) = canvas {
                out.pop();
                out.extend_from_slice(b",\"canvas\":");
                let mut held = LABELS.with(|l| l.get());
                if canvas.write_web(out, &mut held) {
                    LABELS.with(|l| l.set(held));
                } else {
                    serde_json::to_writer(&mut *out, &canvas.web(&form.controls).1).unwrap();
                }
                out.push(b'}');
            }
            out.push(b']');
        }
    });
    out.extend_from_slice(b"]}");
}

/// The embedded scenes, without the effects the browser already holds.
fn layer_changes(form: &Form<'_>) -> Vec<Value> {
    EFFECTS.with(|sent| form.web_layers_since(Some(&mut sent.borrow_mut())))
}

pub fn mount(source: &str) -> *const c_char {
    output(FORM.with(|state| {
        if state.borrow().is_some() {
            return Err("use a new WebAssembly instance for another document".into());
        }
        crate::validate_source(source)?;
        let doc = match PARSED.with(|p| p.borrow_mut().take()) {
            Some((text, doc)) if text == source => doc,
            _ => Box::new(mui_syntax::parse(source)),
        };
        let entry = entry_view(&doc).ok_or("missing entry view")?;
        let config = crate::window_config(&doc, &entry.name);
        // Keep the AST and all scene buffers alive until this module is released.
        let doc = DOC.with(|slot| {
            if slot.get().is_some() {
                return Err("create a new module to retry a failed mount");
            }
            Ok(*slot.get_or_init(|| Box::leak(doc)))
        })?;
        let mut form = Form::structure_for(doc, &config, Some(Path::new("/mui")), true)?;
        form.assets.browser_paths(&mut form.controls)?;
        form.lift_scenes();
        SENT.with(|sent| sent.borrow_mut().clear());
        let mut model = first_frame(&form);
        model["background"] = json!(doc.app.as_ref().and_then(|a| a.background));
        model["material"] = json!(form.material);
        model["fonts"] = json!(form
            .assets
            .fonts
            .iter()
            .map(|f| unsafe {
                [
                    CStr::from_ptr(f.family).to_string_lossy(),
                    CStr::from_ptr(f.path).to_string_lossy(),
                ]
            })
            .collect::<Vec<_>>());
        model["title"] = json!(config.title);
        // Hosts that read runs of labels ask for them; older ones keep whole rows.
        model["runs"] = json!(true);
        // Hosts that scroll the content of a Scroll by themselves ask for sheets.
        model["sheets"] = json!(true);
        if let Some(b) = &form.bridge {
            model["bridge"] = json!({"path": b.path, "cmd": b.cmd()});
        }
        *state.borrow_mut() = Some(form);
        Ok(model)
    }))
}

/// The whole document, which later frames build on.
fn first_frame(form: &Form<'_>) -> Value {
    SENT.with(|sent| sent.borrow_mut().clear());
    let mut text = Vec::new();
    changes(form, &mut text);
    serde_json::from_slice(&text).unwrap()
}

fn update(f: impl FnOnce(&mut Form<'_>) -> Result<(), &'static str>) -> *const c_char {
    FORM.with(|state| {
        let mut state = state.borrow_mut();
        let Some(form) = state.as_mut() else {
            return output(Err("missing web document".into()));
        };
        if let Err(e) = f(form) {
            return output(Err(e.into()));
        }
        for s in &mut form.web_scenes {
            if s.advance().is_err() {
                return output(Err("invalid scene animation".into()));
            }
        }
        written(|text| changes(form, text))
    })
}

/// The host reads runs of labels. It holds the labels of the frame it last received.
fn send_runs(form: &Form<'_>) {
    let held = LABELS.with(|l| l.get());
    for canvas in &form.canvases {
        canvas.send_runs(held);
    }
}

pub fn event(index: usize, value: i32, text: &str) -> *const c_char {
    if index == 0 && value == 17 {
        return output(FORM.with(|state| {
            let state = state.borrow();
            send_runs(state.as_ref().ok_or("missing web document")?);
            Ok(json!({}))
        }));
    }
    // Embedded scenes that only moved need no snapshot of the document.
    if index == 0 && value == 16 {
        return output(FORM.with(|state| {
            let mut state = state.borrow_mut();
            let form = state.as_mut().ok_or("missing web document")?;
            form.advance_layers()?;
            Ok(json!({"layers": layer_changes(form)}))
        }));
    }
    update(|form| {
        if index == 0 && value == 14 {
            return form.advance_layers();
        }
        if index == 0 && value == 18 {
            return form.use_sheets();
        }
        if index == 0 && value == 19 {
            return form.follow_sheet(text.parse().unwrap_or(f32::NAN));
        }
        if index == 0 && value == 13 && form.composed.is_some() {
            return form.refresh_composed();
        }
        if index != 0 && value == 20 && form.composed.is_some() {
            form.tap(index, text)?;
            return form.settle_layers();
        }
        let c = form.controls.get_mut(index).ok_or("invalid control")?;
        // Desktop hosts update local toggle state before dispatch, even when
        // the control has no signal binding (e.g. a standalone Checkbox).
        if matches!(c.kind, 3 | 8) && matches!(value, 0 | 1) {
            c.value = value;
        }
        form.event(index, value, text)?;
        form.settle_layers()
    })
}

/// Starts a bridge request. The snapshot carries the request body.
pub fn bridge_take() -> *const c_char {
    FORM.with(|state| {
        let mut state = state.borrow_mut();
        let Some(form) = state.as_mut() else {
            return output(Err("missing web document".into()));
        };
        let (cmd, values) = match form.bridge_take() {
            Ok(taken) => taken,
            Err(e) => return output(Err(e.into())),
        };
        let mut inputs = serde_json::Map::new();
        for (name, value, integer) in values {
            let value = match value.parse::<i32>() {
                Ok(n) if integer => json!(n),
                _ => json!(value),
            };
            inputs.insert(name, value);
        }
        written(|text| {
            changes(form, text);
            text.pop();
            text.extend_from_slice(b",\"request\":");
            serde_json::to_writer(&mut *text, &json!({"cmd": cmd, "state": inputs})).unwrap();
            text.push(b'}');
        })
    })
}

/// Applies a bridge reply `{"state": {...}}`, or records a transport error.
pub fn bridge_reply(body: &str, error: &str) -> *const c_char {
    update(|form| {
        if !error.is_empty() {
            return form.bridge_reply(Vec::new(), error);
        }
        let parsed = (body.len() <= 256 * 1024)
            .then(|| serde_json::from_str::<Value>(body).ok())
            .flatten();
        let Some(Value::Object(state)) = parsed.as_ref().and_then(|v| v.get("state")) else {
            return form.bridge_reply(Vec::new(), "invalid bridge reply");
        };
        let mut values = Vec::with_capacity(state.len());
        for (name, value) in state {
            let value = match value {
                Value::String(s) => s.replace("\r\n", "\n").replace('\r', "\n"),
                Value::Bool(b) => i32::from(*b).to_string(),
                Value::Number(n) if n.is_i64() => n.to_string(),
                _ => return form.bridge_reply(Vec::new(), "invalid bridge reply"),
            };
            values.push((name.clone(), value));
        }
        form.bridge_reply(values, "")
    })
}

/// Sets the device pixel ratio used by the next frames.
pub fn density(scale: f32) {
    composed::set_web_scale(scale);
}

pub fn resize(width: i32, height: i32) -> *const c_char {
    update(|form| {
        form.layout(
            width.clamp(form.min_width, 32767),
            height.clamp(form.min_height, 32767),
        );
        Ok(())
    })
}

pub fn resources(source: &str) -> *const c_char {
    fn walk(nodes: &[Node], paths: &mut HashSet<String>) -> Result<(), String> {
        for node in nodes {
            if let Node::If { then, els, .. } = node {
                walk(then, paths)?;
                if let Some(els) = els {
                    walk(els, paths)?;
                }
                continue;
            }
            let Node::Element(el) = node else { continue };
            if matches!(el.name.as_str(), "ShaderPass" | "PostProcess" | "PostFX") {
                for key in ["vertex", "fragment", "vert", "frag"] {
                    if let Some(src) = scene::token(el, key) {
                        let path = scene::shader_path(&src, true)?;
                        Assets::supported(&path, &["wgsl"])?;
                        paths.insert(path);
                    }
                }
            }
            if matches!(el.name.as_str(), "Mesh" | "Mesh3D") {
                for path in [
                    "shape",
                    "primitive",
                    "source",
                    "src",
                    "albedo",
                    "normalMap",
                    "metallicRoughnessMap",
                    "occlusionMap",
                    "emissiveMap",
                ]
                .iter()
                .filter_map(|key| scene::token(el, key))
                .chain(el.positional.as_ref().and_then(scene::static_text))
                {
                    if !path.contains('.') {
                        continue;
                    }
                    Assets::supported(&path, &["png", "obj", "glb"])?;
                    if path.contains(['\\', '%', '?', '#']) {
                        return Err("invalid web scene path".into());
                    }
                    paths.insert(path);
                }
            }
            walk(&el.children, paths)?;
        }
        Ok(())
    }
    output((|| {
        crate::validate_source(source)?;
        let doc = Box::new(mui_syntax::parse(source));
        let mut paths = HashSet::new();
        let body = &entry_view(&doc).ok_or("missing entry view")?.body;
        walk(body, &mut paths)?;
        if matches!(body.last(), Some(Node::Element(root)) if composed::needed(root)) {
            let mut pictures = Vec::new();
            composed::picture_paths(body, &mut pictures);
            for path in pictures {
                Assets::supported(&path, &["png"])?;
                if path.contains(['\\', '%', '?', '#']) {
                    return Err("invalid web image path".into());
                }
                paths.insert(path);
            }
        }
        PARSED.with(|p| *p.borrow_mut() = Some((source.to_owned(), doc)));
        Ok(json!(paths))
    })())
}

impl<'a> Form<'a> {
    pub(super) fn web_viewport(
        &mut self,
        el: &Element,
        x: i32,
        y: i32,
        available: i32,
    ) -> Result<i32, String> {
        if self.web_scenes.len() >= 8 {
            return Err("at most eight scene viewports".into());
        }
        let (scene, camera) = scene::Scene::parse(
            el,
            self.controls.len(),
            &self.integers,
            &self.env,
            &self.assets,
        )?;
        let width = metric(el, "width", available, 1, available)?;
        let height = metric(el, "height", 240, 1, 4096)?;
        let index = self.container(
            ffi::UINativeControl {
                kind: scene::CONTROL,
                x,
                y,
                width,
                height,
                ..Default::default()
            },
            containers::root_item(),
            Binding::None,
        )?;
        if find_prop(el, "width").is_some() {
            self.slots[index].fixed_width = Some(width);
            self.min_width = self.min_width.max(x * 2 + width);
        }
        self.web_scenes.push(scene);
        self.cameras.push(camera);
        Ok(height)
    }

    pub(super) fn web_overlay(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        only(el, &["alignment", "height"])?;
        let [Node::Element(scene), labels @ ..] = el.children.as_slice() else {
            return Err("missing scene".into());
        };
        if style::enum_member(el, "alignment").is_some_and(|s| s != "topleading") {
            return Err("scene overlays use topLeading".into());
        }
        let h = self.web_viewport(scene, x, y, width)?;
        if metric(el, "height", h, 1, 4096)? != h {
            return Err("scene overlay height mismatch".into());
        }
        let mut top = y;
        for node in labels {
            let Node::Element(label) = node else {
                return Err("expected a scene label".into());
            };
            if label.name != "Text" {
                return Err("expected a scene label".into());
            }
            top += self.push(label, x, top, width)?;
            if top > y + h {
                return Err("scene label exceeds viewport".into());
            }
        }
        Ok(h)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn page(mesh: &str) -> String {
        format!(
            r##"App() {{
                width: 800
                height: 600
                entry: Test
            }}
            view Test() {{
                mut open = signal(0)
                VStack(width: Window.width, height: Window.height, background: #101418) {{
                    Text("page", color: #ffffff)
                    if open == 1 {{
                        Scene3D(width: 320, height: 200, mode: "3d", shader: "hd2d") {{
                            {mesh}
                            DirectionalLight(dy: 1)
                        }}
                    }} else {{
                        Text("closed", color: #ffffff)
                    }}
                }}
            }}"##
        )
    }

    #[test]
    fn conditional_scenes_follow_their_branch() {
        let doc = mui_syntax::parse(&page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#));
        let config = crate::window_config(&doc, "Test");
        let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.layout(800, 600);
        let layers = form.web_layers();
        assert_eq!(layers.len(), 1);
        assert_eq!(layers[0]["w"], 0);
        assert_eq!(layers[0]["scene"]["moving"], false);

        form.update("open".into(), "1".into()).unwrap();
        form.refresh_composed().unwrap();
        let layers = form.web_layers();
        assert_eq!(
            (layers[0]["w"].as_u64(), layers[0]["h"].as_u64()),
            (Some(320), Some(200))
        );

        form.update("open".into(), "0".into()).unwrap();
        form.refresh_composed().unwrap();
        assert_eq!(form.web_layers()[0]["w"], 0);
    }

    #[test]
    fn uncovered_scenes_are_shown_above_the_backing() {
        let source = r##"App() {
                width: 800
                height: 600
                entry: Test
            }
            view Test() {
                mut cover = signal(0)
                Stack(freeLayout: true, width: Window.width, height: Window.height, background: #101418) {
                    VStack(x: 40, y: 30, width: 320, height: 200) {
                        Scene3D(width: 320, height: 200, mode: "3d", shader: "hd2d") {
                            Mesh3D(shape: "box", z: -100, scale: 20)
                            DirectionalLight(dy: 1)
                        }
                    }
                    if cover == 1 {
                        Rectangle(x: 50, y: 40, width: 60, height: 60, background: #ff0000)
                    }
                }
            }"##;
        let doc = mui_syntax::parse(source);
        let config = crate::window_config(&doc, "Test");
        let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.lift_scenes();
        form.layout(800, 600);
        form.refresh_composed().unwrap();
        let above = form.web_layers()[0]["above"].clone();
        assert_eq!(above, json!([40., 30., 320., 200., 40., 30., 320., 200., 1.]));
        form.update("cover".into(), "1".into()).unwrap();
        form.refresh_composed().unwrap();
        assert!(form.web_layers()[0]["above"].is_null());
        form.update("cover".into(), "0".into()).unwrap();
        form.refresh_composed().unwrap();
        assert_eq!(form.web_layers()[0]["above"], above);
    }

    #[test]
    fn documents_may_list_many_images() {
        let images = |count: usize| {
            (0..count)
                .map(|i| format!(r#"Image("icons/i{i}.png", width: 16, height: 16)"#))
                .collect::<Vec<_>>()
                .join("\n")
        };
        let source = |count: usize| {
            format!(
                r##"App() {{
                width: 800
                height: 600
                entry: Test
            }}
            view Test() {{
                VStack(width: Window.width, height: Window.height, background: #101418) {{
                    {}
                }}
            }}"##,
                images(count)
            )
        };
        let reply = resources(&source(200));
        let reply: Value =
            serde_json::from_str(unsafe { CStr::from_ptr(reply) }.to_str().unwrap()).unwrap();
        assert_eq!(reply.as_array().map(Vec::len), Some(200));
    }

    #[test]
    fn conditional_scene_assets_are_listed() {
        let reply = resources(&page(r#"Mesh3D(source: "scene/model.glb", z: -100)"#));
        let reply: Value =
            serde_json::from_str(unsafe { CStr::from_ptr(reply) }.to_str().unwrap()).unwrap();
        assert_eq!(reply, json!(["scene/model.glb"]));
    }

    #[test]
    fn browser_scenes_accept_transparent_backgrounds() {
        let clear = |background: &str| {
            let source = page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#)
                .replace("mode: \"3d\"", &format!("mode: \"3d\", background: {background}"));
            let doc = mui_syntax::parse(&source);
            let config = crate::window_config(&doc, "Test");
            let mut form =
                Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
            form.layout(800, 600);
            form.web_layers()[0]["scene"]["clear"].clone()
        };
        assert_eq!(clear("#00000000"), json!([0, 0, 0, 0]));
        assert_eq!(clear("#FF000080"), json!([128, 0, 0, 128]));
        assert_eq!(clear("#102030"), json!([16, 32, 48, 255]));
    }

    #[test]
    fn composed_buttons_expose_external_links() {
        let link = |href: &str| -> Result<Value, String> {
            let source = page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#).replace(
                r##"Text("page", color: #ffffff)"##,
                &format!(r#"Button("Open", variant: "flat", href: "{href}")"#),
            );
            let doc = mui_syntax::parse(&source);
            let config = crate::window_config(&doc, "Test");
            let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true)?;
            form.layout(800, 600);
            (0..form.controls.len())
                .find_map(|i| form.composed_accessibility(i))
                .ok_or_else(|| "no button".to_string())
        };
        let web = link("https://example.org/terms").unwrap();
        assert_eq!((&web["role"], &web["href"]), (&json!("link"), &json!("https://example.org/terms")));
        assert_eq!(link("mailto:hello@example.org").unwrap()["href"], "mailto:hello@example.org");
        for bad in ["javascript:alert(1)", "file:///etc/passwd", "https://user@example.org", "about:blank", "mailto:x"] {
            assert!(link(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn browser_frames_follow_the_display_density() {
        let doc = mui_syntax::parse(&page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#));
        let config = crate::window_config(&doc, "Test");
        density(2.);
        let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.layout(800, 600);
        form.update("open".into(), "1".into()).unwrap();
        form.refresh_composed().unwrap();
        let shot = whole(&form);
        let frame = &shot["nodes"][0]["canvas"]["frame"];
        assert_eq!((&frame["width"], &frame["height"]), (&json!(1600), &json!(1200)));
        assert_eq!((&shot["layers"][0]["w"], &shot["layers"][0]["h"]), (&json!(640), &json!(400)));
        assert_eq!(shot["width"], 800);
        form.layout(2048, 2048);
        assert_eq!(whole(&form)["nodes"][0]["canvas"]["frame"]["width"], 2048);
        density(1.);
    }

    #[test]
    fn later_frames_carry_only_changed_controls() {
        let doc = mui_syntax::parse(&page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#));
        let config = crate::window_config(&doc, "Test");
        let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.layout(800, 600);
        let first = first_frame(&form);
        assert_eq!(first, whole(&form));
        let held = first["nodes"][0]["canvas"]["frame"]["labels"].as_array().unwrap().clone();
        let again = next(&form);
        assert_eq!(again["changed"].as_array().unwrap().len(), 1);
        assert!(again["signals"].is_null());
        assert!(change(&again, 0)["canvas"]["frame"]["labels"].is_null());
        assert_eq!(again["layers"][0]["scene"], json!(true));
        form.controls[1].x += 3;
        let moved = next(&form);
        let c = &form.controls[1];
        assert_eq!(change(&moved, 1), json!([c.x, c.y, c.width, c.height]));
        form.controls[1].value += 1;
        let changed = next(&form);
        assert_eq!(change(&changed, 1), whole(&form)["nodes"][1]);
        form.update("open".into(), "1".into()).unwrap();
        form.refresh_composed().unwrap();
        let opened = next(&form);
        assert_eq!(opened["signals"]["open"], 1);
        let frame = change(&opened, 0)["canvas"]["frame"].clone();
        assert!(frame["labels"].is_array());
        let expected = whole(&form)["nodes"][0]["canvas"]["frame"].clone();
        let rows = unfold(&held, &frame["labels"]);
        assert_eq!(rows.len(), expected["labels"].as_array().unwrap().len());
        for (a, b) in rows.iter().zip(expected["labels"].as_array().unwrap()) {
            let (a, b) = (a.as_array().unwrap(), b.as_array().unwrap());
            assert_eq!(a.len(), b.len());
            for (a, b) in a.iter().zip(b) {
                match (a.as_f64(), b.as_f64()) {
                    (Some(a), Some(b)) => assert!((a - b).abs() < 1e-3),
                    _ => assert_eq!(a, b),
                }
            }
        }
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    /// The labels a browser rebuilds from the ones it holds and the runs of a later frame.
    fn unfold(held: &[Value], rows: &Value) -> Vec<Value> {
        let Some(rows) = rows.as_array() else { return held.to_vec() };
        let mut out = Vec::new();
        for row in rows {
            let Some(first) = row[0].as_u64() else {
                out.push(row.clone());
                continue;
            };
            let (first, count, dy) = (first as usize, row[1].as_u64().unwrap() as usize, row[2].as_f64().unwrap());
            for old in &held[first..first + count] {
                let mut l = old.clone();
                l[2] = json!(l[2].as_f64().unwrap() + dy);
                if row[3] == 1 && l.as_array().unwrap().len() > 7 {
                    l[10] = json!(l[10].as_f64().unwrap() + dy);
                }
                out.push(l);
            }
        }
        out
    }

    fn scrolling(rows: &str, height: &str) -> Form<'static> {
        let source = page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#).replace(
            r##"Text("page", color: #ffffff)"##,
            &format!("Scroll(width: 400, height: {height}) {{ VStack(width: 400) {{ {rows} }} }}"),
        );
        let doc: &'static Document = Box::leak(Box::new(mui_syntax::parse(&source)));
        let config = crate::window_config(doc, "Test");
        let mut form = Form::structure_for(doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.layout(800, 600);
        form
    }

    fn rows_of(form: &Form<'_>) -> Vec<Value> {
        whole(form)["nodes"][0]["canvas"]["frame"]["labels"].as_array().unwrap().clone()
    }

    #[test]
    fn scrolled_labels_travel_as_runs() {
        let rows: String = (0..40)
            .map(|i| format!(r##"Text("Line {i}", color: #ffffff, height: 30) Button("Go {i}", variant: "flat", width: 200, height: 40)"##))
            .collect();
        let mut form = scrolling(&rows, "300");
        let mut held = first_frame(&form)["nodes"][0]["canvas"]["frame"]["labels"].as_array().unwrap().clone();
        send_runs(&form);
        for dy in [10, 25, -7, 120, -60] {
            form.event(1, 9, &format!("20,20,{dy},2")).unwrap();
            let frame = change(&next(&form), 0)["canvas"]["frame"].clone();
            let sent = frame["labels"].as_array().expect("moved labels");
            assert!(sent.iter().any(|r| r[0].is_u64() && r[2].as_f64() == Some(-dy as f64)), "{sent:?}");
            assert!(sent.len() < held.len() + 8);
            held = unfold(&held, &frame["labels"]);
            let expected = rows_of(&form);
            assert_eq!(held.len(), expected.len());
            for (a, b) in held.iter().zip(&expected) {
                for (a, b) in a.as_array().unwrap().iter().zip(b.as_array().unwrap()) {
                    match (a.as_f64(), b.as_f64()) {
                        (Some(a), Some(b)) => assert!((a - b).abs() < 1e-3, "{a} {b}"),
                        _ => assert_eq!(a, b),
                    }
                }
            }
        }
        // A frame that shows the same labels sends none.
        form.refresh_composed().unwrap();
        assert!(change(&next(&form), 0)["canvas"]["frame"]["labels"].is_null());
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    #[test]
    fn hosts_that_did_not_ask_for_runs_get_whole_labels() {
        let rows: String = (0..40).map(|i| format!(r##"Text("Line {i}", color: #ffffff, height: 30)"##)).collect();
        let mut form = scrolling(&rows, "300");
        first_frame(&form);
        for dy in [10, 25] {
            form.event(1, 9, &format!("20,20,{dy},2")).unwrap();
            let frame = change(&next(&form), 0)["canvas"]["frame"].clone();
            let sent = frame["labels"].as_array().expect("moved labels");
            assert_eq!(sent.len(), rows_of(&form).len());
            assert!(sent.iter().all(|r| r[0].is_string()), "{sent:?}");
        }
        // A host that asks later builds on the frame it holds.
        send_runs(&form);
        let held = rows_of(&form);
        form.event(1, 9, "20,20,10,2").unwrap();
        let frame = change(&next(&form), 0)["canvas"]["frame"].clone();
        assert!(frame["labels"].as_array().unwrap().iter().any(|r| r[0].is_u64()));
        let now = rows_of(&form);
        let got = unfold(&held, &frame["labels"]);
        assert_eq!(got.len(), now.len());
        for (a, b) in got.iter().zip(&now) {
            assert_eq!((&a[0], a[2].as_f64()), (&b[0], b[2].as_f64()));
        }
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    #[test]
    fn a_finger_scrolls_without_hover_and_says_when_to_settle() {
        let rows: String = (0..20)
            .map(|i| format!(r##"VStack(width: 300, height: 60, hoverBackground: #ff0000, transition: 200, onClick: {{ open = 1 }}) {{ Text("Card {i}", color: #ffffff) }}"##))
            .collect();
        let mut form = scrolling(&rows, "300");
        let before = first_frame(&form);
        assert!(before["nodes"][0]["canvas"]["frame"].get("settle").is_none());
        let card = (0..form.controls.len()).find(|&i| form.composed_target(i).is_some_and(|t| t.1 == 5)).expect("a card");
        form.event(card, 2, "20,20").unwrap();
        form.event(1, 9, "20,20,200,2").unwrap();
        let after = next(&form);
        assert_eq!(after["ride"][5].as_f64().unwrap(), before["ride"][5].as_f64().unwrap() - 200.);
        let settle = change(&after, 0)["canvas"]["frame"]["settle"].as_u64().expect("only the settling frame is due");
        assert!((1..=181).contains(&settle));
        // Cards that came into view keep their order and their targets.
        let names: Vec<String> = (0..form.controls.len())
            .filter_map(|i| form.composed_accessibility(i))
            .filter_map(|a| a["name"].as_str().map(str::to_owned))
            .collect();
        let cards: Vec<usize> = names.iter().filter_map(|n| n.strip_prefix("Card ")?.parse().ok()).collect();
        assert!(cards.contains(&4) && cards.windows(2).all(|w| w[0] + 1 == w[1]), "{names:?}");
        std::thread::sleep(std::time::Duration::from_millis(settle + 20));
        form.event(0, 10, "").unwrap();
        assert_eq!(form.controls[0].value, 0);
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    fn sheet_of(model: &Value) -> Value {
        change(model, 0)["canvas"]["frame"]["sheet"].clone()
    }
    fn at(sheet: &Value, i: usize) -> f64 {
        sheet["at"][i].as_f64().unwrap()
    }

    #[test]
    fn sheets_carry_the_content_beyond_the_view() {
        let rows: String = (0..100)
            .map(|i| format!(r##"Button("Row {i}", variant: "flat", width: 300, height: 50, background: #334455)"##))
            .collect();
        let mut form = scrolling(&rows, "400");
        first_frame(&form);
        send_runs(&form);
        form.refresh_composed().unwrap();
        assert!(sheet_of(&next(&form)).is_null(), "only hosts that ask get sheets");
        form.use_sheets().unwrap();
        let model = next(&form);
        let sheet = sheet_of(&model);
        let (top, height, margin) = (at(&sheet, 7), at(&sheet, 8), at(&sheet, 9));
        assert_eq!((at(&sheet, 4), at(&sheet, 5), at(&sheet, 6), top), (400., 0., 4600., 0.));
        assert!(height >= 800. && margin > 0.);
        let held = sheet["labels"].as_array().unwrap().clone();
        assert!(held.iter().any(|l| l[0] == "Row 12" && l[2].as_f64() == Some(600.)), "{held:?}");
        assert!(!rows_of(&form).iter().any(|l| l[0] == "Row 0"));
        let row = |form: &Form<'_>, name: &str| (0..form.controls.len()).find(|&i| form.composed_accessibility(i).is_some_and(|a| a["name"] == name));
        let i = row(&form, "Row 12").expect("a target beyond the view");
        assert_eq!(form.composed_rider(i).unwrap()[1], 600);

        // A short way keeps the sheet as it is.
        form.follow_sheet(100.).unwrap();
        let kept = sheet_of(&next(&form));
        assert_eq!((at(&kept, 5), at(&kept, 7)), (100., 0.));
        assert_eq!(kept["dirty"], json!([]));
        assert!(kept["labels"].is_null());
        assert_eq!(form.controls[0].value, 0, "nothing is left to settle");

        // Near its end the next sheet comes, and labels stay in place.
        let far = height - 400. - margin + 20.;
        form.follow_sheet(far as f32).unwrap();
        let moved = sheet_of(&next(&form));
        assert!(at(&moved, 7) > 0. && at(&moved, 7) < far);
        let now = unfold(&held, &moved["labels"]);
        let l = now.iter().find(|l| l[0] == "Row 20").expect("a later row");
        assert_eq!(l[2].as_f64(), Some(1000.));
        assert_eq!(form.composed_rider(row(&form, "Row 20").unwrap()).unwrap()[1], 1000);

        form.follow_sheet(99999.).unwrap();
        let end = sheet_of(&next(&form));
        assert_eq!(at(&end, 5), 4600.);
        assert!(at(&end, 7) + at(&end, 8) >= 5000.);
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    #[test]
    fn fields_and_scenes_ride_the_sheet() {
        let rows: String = (0..40).map(|i| format!(r##"Text("Line {i}", color: #ffffff, height: 50)"##)).collect();
        let source = page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#)
            .replace("mut open = signal(0)", r#"mut open = signal(0)
 mut name = signal("")"#)
            .replace(r##"Text("page", color: #ffffff)"##, &format!(r##"Scroll(width: 400, height: 400) {{ VStack(width: 400) {{
                TextField(value: name, variant: "flat", width: 200, height: 40)
                Scene3D(width: 320, height: 200, mode: "3d", shader: "hd2d") {{ Mesh3D(shape: "box", z: -100, scale: 20) DirectionalLight(dy: 1) }}
                {rows} }} }}"##));
        let doc: &'static Document = Box::leak(Box::new(mui_syntax::parse(&source)));
        let config = crate::window_config(doc, "Test");
        let mut form = Form::structure_for(doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.lift_scenes();
        form.layout(800, 600);
        first_frame(&form);
        form.use_sheets().unwrap();
        let model = next(&form);
        assert!(!sheet_of(&model).is_null());
        let field = (0..form.controls.len()).find(|&i| form.composed_target(i).is_some_and(|t| t.1 == -5)).unwrap();
        assert_eq!(form.composed_rider(field).unwrap()[1], 0);
        let layer = &model["layers"][0];
        assert_eq!(layer["ride"], true);
        assert_eq!(layer["above"][1].as_f64(), Some(40.));
        form.follow_sheet(150.).unwrap();
        let layer = next(&form)["layers"][0].clone();
        assert_eq!(layer["above"][1].as_f64(), Some(40.));
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    #[test]
    fn content_that_needs_the_frame_stays_in_it() {
        let rows: String = (0..40).map(|i| format!(r##"Text("Line {i}", color: #ffffff, height: 50)"##)).collect();
        for odd in [r#"Slider(bind: open, width: 200)"#, r#"Text("Auto", color: auto)"#] {
            let mut form = scrolling(&format!("{odd}{rows}"), "400");
            first_frame(&form);
            form.use_sheets().unwrap();
            assert!(sheet_of(&next(&form)).is_null(), "{odd}");
            assert!(rows_of(&form).iter().any(|l| l[0] == "Line 0"));
        }
        // Something laid over the area later takes the content back into the frame.
        let source = format!(r##"App() {{
                width: 800
                height: 600
                entry: Test
            }}
            view Test() {{
                mut cover = signal(0)
                Stack(freeLayout: true, width: Window.width, height: Window.height, background: #101418) {{
                    Scroll(x: 0, y: 0, width: 400, height: 400) {{ VStack(width: 400) {{ {rows} }} }}
                    if cover == 1 {{ Rectangle(x: 50, y: 40, width: 60, height: 60, background: #ff0000) }}
                }}
            }}"##);
        let doc: &'static Document = Box::leak(Box::new(mui_syntax::parse(&source)));
        let config = crate::window_config(doc, "Test");
        let mut form = Form::structure_for(doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.layout(800, 600);
        first_frame(&form);
        form.use_sheets().unwrap();
        assert!(!sheet_of(&next(&form)).is_null());
        form.update("cover".into(), "1".into()).unwrap();
        form.refresh_composed().unwrap();
        assert!(sheet_of(&next(&form)).is_null());
        assert!(rows_of(&form).iter().any(|l| l[0] == "Line 0"));
        form.update("cover".into(), "0".into()).unwrap();
        form.refresh_composed().unwrap();
        let back = sheet_of(&next(&form));
        assert!(back["labels"][0][0].is_string() && back["dirty"].is_null(), "a sheet that returns comes whole");
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    #[test]
    fn a_tap_clicks_once_and_leaves_no_hover() {
        for target in [r#"Button("Go", variant: "flat", width: 200, height: 40, onClick: { open = open + 1 })"#,
            r##"VStack(width: 200, height: 40, hoverBackground: #ff0000, transition: 200, onClick: { open = open + 1 }) { Text("Go", color: #ffffff) }"##] {
            let mut form = scrolling(target, "300");
            let i = (0..form.controls.len()).find(|&i| form.composed_accessibility(i).is_some()).unwrap();
            form.tap(i, "20,20").unwrap();
            assert_eq!(form.env.get("open"), Some("1"), "{target}");
            assert_eq!(form.controls[0].value, 0, "{target}");
        }
    }

    #[test]
    fn sizes_may_mix_the_window_and_conditions() {
        let rows: String = (0..40).map(|i| format!(r##"Text("Line {i}", color: #ffffff, height: 30)"##)).collect();
        let mut form = scrolling(&rows, "Window.height - 60 - (open == 1 ? 60 : 0)");
        assert_eq!(form.composed_ride().unwrap()[3], 540.);
        form.update("open".into(), "1".into()).unwrap();
        form.refresh_composed().unwrap();
        assert_eq!(form.composed_ride().unwrap()[3], 480.);
    }

    #[test]
    fn invisible_captions_stay_accessible() {
        let form = scrolling(r##"Button("Hidden", variant: "flat", color: #00000000, width: 200, height: 40)"##, "300");
        assert!(!rows_of(&form).iter().any(|l| l[0] == "Hidden"));
        assert!((0..form.controls.len()).filter_map(|i| form.composed_accessibility(i)).any(|a| a["name"] == "Hidden"));
    }

    fn next(form: &Form<'_>) -> Value {
        let mut text = Vec::new();
        changes(form, &mut text);
        serde_json::from_slice(&text).unwrap()
    }

    fn change(model: &Value, i: usize) -> Value {
        model["changed"].as_array().unwrap().iter().find(|c| c[0] == i).map_or(Value::Null, |c| c[1].clone())
    }

    #[test]
    fn targets_of_a_scroll_ride_its_content() {
        let rows: String = (0..30).map(|i| format!(r#"Button("Row {i}", variant: "flat", width: 300, height: 60)"#)).collect();
        let source = page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#).replace(
            r##"Text("page", color: #ffffff)"##,
            &format!("Scroll(width: 400, height: 300) {{ VStack(width: 400) {{ {rows} }} }}"),
        );
        let doc = mui_syntax::parse(&source);
        let config = crate::window_config(&doc, "Test");
        let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
        form.layout(800, 600);
        let before = first_frame(&form);
        let ride = before["ride"].as_array().expect("a Scroll to ride").clone();
        let riders: Vec<usize> = (0..form.controls.len()).filter(|&i| before["nodes"][i]["ride"] == true).collect();
        assert!(riders.len() > 2);
        let last = *riders.last().unwrap();
        assert_eq!(before["nodes"][last]["h"], 60);
        let (x, y) = (ride[0].as_f64().unwrap() + 10., ride[1].as_f64().unwrap() + 10.);
        form.event(1, 9, &format!("{x},{y},10")).unwrap();
        form.refresh_composed().unwrap();
        let after = next(&form);
        assert!(after["ride"][5].as_f64().unwrap() < ride[5].as_f64().unwrap());
        assert!(change(&after, riders[1]).is_null());
        SENT.with(|sent| sent.borrow_mut().clear());
    }

    #[test]
    fn stacks_keep_their_least_height() {
        let foot = |least: i32| {
            let source = page(r#"Mesh3D(shape: "box", z: -100, scale: 20)"#).replace(
                r##"Text("page", color: #ffffff)"##,
                &format!(
                    r#"VStack(width: 400, minHeight: {least}, gap: 0) {{
                        Text("top", height: 20)
                        Spacer()
                        Button("Foot", variant: "flat", height: 30)
                    }}"#
                ),
            );
            let doc = mui_syntax::parse(&source);
            let config = crate::window_config(&doc, "Test");
            let mut form = Form::structure_for(&doc, &config, Some(Path::new("/mui")), true).unwrap();
            form.layout(800, 600);
            let i = (0..form.controls.len()).find(|&i| form.composed_accessibility(i).is_some()).unwrap();
            form.controls[i].y
        };
        assert_eq!(foot(300), 270);
        assert_eq!(foot(10), 20);
    }
}

#[cfg(target_os = "emscripten")]
pub fn material(index: i32, u: f32, v: f32, scale: f32, reduced: i32) -> *const u32 {
    extern "C" {
        fn mocida_web_material(
            view: *const ffi::UINativeView,
            index: i32,
            u: f32,
            v: f32,
            scale: f32,
            reduced: i32,
        ) -> *const u32;
    }
    FORM.with(|state| {
        let mut state = state.borrow_mut();
        let Some(form) = state.as_mut() else {
            return std::ptr::null();
        };
        let view = ffi::UINativeView {
            width: form.client_width,
            height: form.client_height,
            material: form.material,
            flags: if form.dark {
                ffi::UI_NATIVE_DARK.0 as i32
            } else {
                0
            },
            controls: form.controls.as_mut_ptr(),
            count: form.controls.len() as i32,
            ..Default::default()
        };
        // The C renderer reads the validated tree synchronously and returns
        // its own bounded scratch tile. No pointer to the view is retained.
        unsafe { mocida_web_material(&view, index, u, v, scale, reduced) }
    })
}
