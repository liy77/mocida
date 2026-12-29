//! The browser owns one module per document. Only validated form data crosses the ABI.
use super::*;
use serde_json::{json, Value};
use std::cell::RefCell;

thread_local! {
    static DOC: std::cell::OnceCell<&'static Document> = const { std::cell::OnceCell::new() };
    static FORM: RefCell<Option<Form<'static>>> = const { RefCell::new(None) };
    static OUTPUT: RefCell<CString> = RefCell::default();
}

fn output(result: Result<Value, String>) -> *const c_char {
    let snapshot = result.unwrap_or_else(|error| json!({ "error": error }));
    OUTPUT.with(|slot| {
        let mut s = slot.borrow_mut();
        *s = CString::new(snapshot.to_string()).unwrap();
        s.as_ptr()
    })
}

fn snapshot(form: &Form<'_>) -> Value {
    let mut nodes = Vec::new();
    for (i, c) in form.controls.iter().enumerate() {
        let info = &form.info[i];
        // All of these strings and the item pointer table are owned by the
        // mounted Form. No pointers escape the synchronous snapshot.
        let string = |p: *const c_char| {
            if p.is_null() {
                String::new()
            } else {
                unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
            }
        };
        let items: Vec<_> = (0..info.itemCount as usize)
            .map(|j| string(unsafe { *info.items.add(j) }))
            .collect();
        nodes.push(json!({
            "kind": c.kind, "parent": info.parent, "content": info.contentHeight, "items": items,
            "x": c.x, "y": c.y, "w": c.width, "h": c.height, "text": string(c.text),
            "size": c.fontSize, "bold": c.bold, "italic": c.italic, "font": string(c.fontFamily),
            "color": c.textColor, "mode": c.imageFit, "value": c.value,
            "min": c.minimum, "max": c.maximum, "asset": string(c.assetPath),
        }));
        if let Some(a) = form.composed_accessibility(i) {
            nodes[i]["accessibility"] = a;
        }
    }
    for scene in &form.web_scenes {
        let (i, packet) = scene.web_packet();
        nodes[i]["scene"] = packet;
    }
    for canvas in &form.canvases {
        let (i, packet) = canvas.web(&form.controls);
        nodes[i]["canvas"] = packet;
    }
    let signals: HashMap<_, _> = form
        .integers
        .iter()
        .filter_map(|name| Some((name, form.env.get(name)?.parse::<i32>().ok()?)))
        .collect();
    json!({"layers":form.web_layers(),"signals":signals,"width": form.client_width, "height": form.client_height, "dark": form.dark,
           "minWidth": form.min_width, "minHeight": form.min_height, "nodes": nodes})
}

pub fn mount(source: &str) -> *const c_char {
    output(FORM.with(|state| {
        if state.borrow().is_some() {
            return Err("use a new WebAssembly instance for another document".into());
        }
        crate::validate_source(source)?;
        let doc = Box::new(mui_syntax::parse(source));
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
        let mut model = snapshot(&form);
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
        if let Some(b) = &form.bridge {
            model["bridge"] = json!({"path": b.path, "cmd": b.cmd()});
        }
        *state.borrow_mut() = Some(form);
        Ok(model)
    }))
}

fn update(f: impl FnOnce(&mut Form<'_>) -> Result<(), &'static str>) -> *const c_char {
    output(FORM.with(|state| {
        let mut state = state.borrow_mut();
        let form = state.as_mut().ok_or("missing web document")?;
        f(form)?;
        for s in &mut form.web_scenes {
            s.advance().map_err(|_| "invalid scene animation")?;
        }
        Ok(snapshot(form))
    }))
}

pub fn event(index: usize, value: i32, text: &str) -> *const c_char {
    update(|form| {
        if index == 0 && value == 14 {
            return form.advance_layers();
        }
        if index == 0 && value == 13 && form.composed.is_some() {
            return form.refresh_composed();
        }
        let c = form.controls.get_mut(index).ok_or("invalid control")?;
        // Desktop hosts update local toggle state before dispatch, even when
        // the control has no signal binding (e.g. a standalone Checkbox).
        if matches!(c.kind, 3 | 8) && matches!(value, 0 | 1) {
            c.value = value;
        }
        form.event(index, value, text)?;
        form.advance_layers()
    })
}

/// Starts a bridge request. The snapshot carries the request body.
pub fn bridge_take() -> *const c_char {
    output(FORM.with(|state| {
        let mut state = state.borrow_mut();
        let form = state.as_mut().ok_or("missing web document")?;
        let (cmd, values) = form.bridge_take()?;
        let mut inputs = serde_json::Map::new();
        for (name, value, integer) in values {
            let value = match value.parse::<i32>() {
                Ok(n) if integer => json!(n),
                _ => json!(value),
            };
            inputs.insert(name, value);
        }
        let mut model = snapshot(form);
        model["request"] = json!({"cmd": cmd, "state": inputs});
        Ok(model)
    }))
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
                        if paths.len() > 64 {
                            return Err("too many shader assets".into());
                        }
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
                    if paths.len() > 64 {
                        return Err("too many web assets".into());
                    }
                }
            }
            walk(&el.children, paths)?;
        }
        Ok(())
    }
    output((|| {
        crate::validate_source(source)?;
        let doc = mui_syntax::parse(source);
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
                if paths.len() > 64 {
                    return Err("too many web assets".into());
                }
            }
        }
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
