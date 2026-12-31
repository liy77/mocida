//! Preflight a complete native desktop form before creating any window.
//! Unsupported trees are never partially rendered. The OS host runs its own
//! event loop and native widgets; there is no SDL video initialization here.
//! C callers can also use the same backend directly via uikit/native.h.

use super::{
    entry_view, find_prop, is_format_call, names_read, parse_str_actions, render_display_expr,
    signal_init_int, signal_init_str, stack_layout, text_value, ActionExt, Env, StackAlign,
    StrAction, WindowConfig,
};
use mikasa_syntax::expr::{Expr, ExprKind, Literal, StrPart};
use mocida::sys as ffi;
use mui_syntax::ast::{Document, Element, Handler, HandlerAction, MuiValue, Node, PropValue};
use mui_syntax::style;
use std::collections::{HashMap, HashSet};
use std::ffi::{c_char, c_void, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;
#[cfg(feature = "native-scene3d")]
use std::{cell::Cell, rc::Rc};
pub mod program;
pub mod script;
mod assets;
mod canvases;
mod bridge;
mod composed;
pub use composed::set_auto_ink;
pub mod desktop;
#[cfg(all(any(windows, target_os = "linux"), feature = "desktop-glass"))]
pub mod desktop_glass;
#[cfg(feature = "webgpu")]
pub mod web;
pub use canvases::{remove_canvas_painter, set_canvas_painter, CanvasPainter};
#[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
mod albedo;
mod containers;
mod dynamic_tabs;
mod gestures;
mod indicators;
mod layers;
#[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
mod lighting;
mod moving;
mod navigation;
mod popup;
mod radios;
mod regions;
#[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
mod scene;
mod signal_ipc;
pub use assets::image_dimensions;
use assets::Assets;
use indicators::progress_value;

/// Native desktop widgets use their platform's painter. Renderer and
/// antialiasing declarations can be carried over as preferences, but they
/// must never force a second video backend or imply a specific GPU pipeline.
fn check_window(doc: &Document, cfg: &WindowConfig, browser: bool) -> Result<(), String> {
    if let Some(host) = doc
        .app
        .as_ref()
        .and_then(|a| a.host.as_deref())
        .map(str::trim)
        .filter(|s| !s.is_empty())
    {
        return Err(format!(
            "O documento requer o host ‘{host}’. Abra-o no aplicativo correspondente."
        ));
    }
    for (axis, size, min, max) in [
        ("largura", cfg.width, cfg.min_width, cfg.max_width),
        ("altura", cfg.height, cfg.min_height, cfg.max_height),
    ] {
        if !(1..=32767).contains(&size)
            || !(0..=size).contains(&min)
            || (max != 0 && !(size..=32767).contains(&max))
        {
            return Err(format!(
                "Limites de {axis} inválidos. Tamanho inicial {size}, mínimo {min}, máximo {max}."
            ));
        }
    }
    if browser && (cfg.max_width > 0 || cfg.max_height > 0 || cfg.wants_custom_titlebar()) {
        return Err(
            "A barra personalizada e os limites máximos exigem o host nativo do Mocida."
                .into(),
        );
    }
    if let Some(renderer) = cfg.resolved_renderer() {
        match renderer.trim().to_ascii_lowercase().as_str() {
            "" | "auto" | "default" | "native" | "software" | "gpu" | "vulkan" | "opengl"
            | "opengles" | "opengles2" | "metal" | "direct3d" | "direct3d9" | "direct3d11"
            | "direct3d12" | "d3d9" | "d3d11" | "d3d12" | "webgpu" => (),
            _ => {
                return Err(format!(
                    "Renderizador desconhecido ‘{renderer}’. Use renderer: native."
                ))
            }
        }
    }
    if let Some(samples) = cfg.msaa {
        if !matches!(samples, 0 | 1 | 2 | 4 | 8) {
            return Err("MSAA inválido. Use 0, 1, 2, 4 ou 8.".into());
        }
    }
    if let Some(aa) = cfg.aa.as_deref() {
        if !matches!(
            aa.trim().to_ascii_lowercase().as_str(),
            "" | "auto"
                | "off"
                | "none"
                | "coverage"
                | "msaa"
                | "ssaa2x"
                | "ssaa4x"
                | "fxaa"
                | "taa"
        ) {
            return Err(format!("Modo de suavização desconhecido ‘{aa}’."));
        }
    }
    if let Some(quality) = cfg.render_quality.as_deref() {
        if !matches!(
            quality.trim().to_ascii_lowercase().as_str(),
            "" | "auto" | "low" | "medium" | "high" | "ultra"
        ) {
            return Err(format!(
                "Qualidade de renderização desconhecida ‘{quality}’."
            ));
        }
    }
    if cfg.taa_blend.is_some_and(|v| !(0.0..=1.0).contains(&v)) {
        return Err("O valor de taaBlend deve estar entre 0 e 1.".into());
    }
    Ok(())
}

fn report_native_painter(cfg: &WindowConfig, backend: &str) {
    if let Some(renderer) = cfg.resolved_renderer() {
        if !matches!(
            renderer.trim().to_ascii_lowercase().as_str(),
            "" | "auto" | "default" | "native"
        ) {
            eprintln!("Mocida Native ({backend}) usa o renderizador da plataforma. A preferência ‘{renderer}’ não seleciona um dispositivo gráfico.");
        }
    }
    if cfg.msaa.is_some()
        || cfg.aa.is_some()
        || cfg.render_quality.is_some()
        || cfg.taa_blend.is_some()
    {
        eprintln!("Mocida Native ({backend}) usa suavização e qualidade da plataforma. As preferências de AA, MSAA, TAA e renderQuality não se aplicam aos controles nativos.");
    }
}

/// Named signal values carried between native previews. A changed signal
/// type gets its fresh initializer rather than a coerced stale value.
#[derive(Debug, PartialEq, Eq)]
pub struct State {
    values: HashMap<String, String>,
    numbers: HashSet<String>,
}

impl State {
    /// Seed an SDL fallback with only still-declared, same-kind signals.
    pub fn values_for(&self, doc: &Document) -> HashMap<String, String> {
        let mut seed = HashMap::new();
        let Some(view) = entry_view(doc) else {
            return seed;
        };
        let env = Env::from_view(view);
        for node in &view.body {
            let Node::Let {
                name,
                value: Some(e),
                ..
            } = node
            else {
                continue;
            };
            let Some(value) = self.values.get(name) else {
                continue;
            };
            let compatible = if self.numbers.contains(name) {
                signal_init_int(e, &env).is_some()
            } else {
                signal_init_str(e, &env).is_some()
            };
            if compatible {
                seed.insert(name.clone(), value.clone());
            }
        }
        seed
    }
}

/// Only Unsupported is safe to retry on SDL. An event may already have
/// reached the application in every other case.
#[derive(Debug, PartialEq, Eq)]
pub enum Outcome {
    Unsupported(String),
    Closed { backend: String, events: usize },
    Reload(State),
}

/// The compiled candidate, not proof that a window has been created.
pub fn compiled_backend() -> &'static str {
    // SAFETY: this returns a constant NUL-terminated C string, even on stubs.
    unsafe { CStr::from_ptr(ffi::UINative_Backend()) }
        .to_str()
        .unwrap_or("none")
}

enum Binding {
    None,
    Number(String),
    Input(String, Vec<HandlerAction>),
    FileDrop(String),
    Gesture(Box<gestures::Gesture>),
    Click(HandlerAction),
    Actions(Vec<HandlerAction>),
    /// `Button(pickFile: "sig", pickFilter: "Images|*.png;*.jpg", onClick: {...})`: the
    /// chosen path lands in `sig`, then the click actions run. With `pickMany: true` several
    /// files may be chosen; their paths come together, apart by `|`.
    Pick {
        signal: String,
        filter: CString,
        many: bool,
        then: Vec<HandlerAction>,
    },
    /// `App.minimize()` / `App.maximize()` / `App.close()` from a custom title bar.
    Window(i32),
    Link(navigation::Link),
    Mouse(Vec<(i32, HandlerAction)>),
    Radio(radios::Choice),
    Progress(String, f32),
    Check {
        source: Option<String>,
        action: Option<HandlerAction>,
    },
}

struct Slot<'a> {
    label: Option<&'a Expr>,
    depends_on: Vec<String>,
    binding: Binding,
    fixed_width: Option<i32>,
    trailing: Option<i32>,
    bottom: Option<i32>,
    text: CString,
}

/// No native callback may outlive this object. Its control/slot/sidecar
/// vectors stay fixed after preflight; each slot owns the corresponding text.
struct Form<'a> {
    parameters: HashSet<String>,
    bridge: Option<bridge::Bridge>,
    conditional: HashMap<usize, (&'a str, [&'a Expr; 2], [u32; 2])>,
    background: Option<usize>,
    controls: Vec<ffi::UINativeControl>,
    slots: Vec<Slot<'a>>,
    info: Vec<ffi::UINativeContainerInfo>,
    tab_labels: Vec<containers::TabLabels>,
    dynamic_tabs: Vec<dynamic_tabs::DynamicTabs>,
    layers: Vec<layers::LayerFrame>,
    radio_groups: HashMap<String, (i32, String)>,
    composed: Option<composed::Composition<'a>>,
    /// While an input event runs, composition is deferred so a multi-statement
    /// handler paints once instead of once per assignment.
    batching: bool,
    refresh_pending: bool,
    /// Signal and follow-up actions of the open file picker, if one is open.
    picking: Option<(String, Vec<HandlerAction>)>,
    /// `TextField(filesSignal: "sig", onFiles: {...})`: files dropped on the window, or files
    /// and pictures pasted into a text field, land in `sig` like picked ones. One per window.
    incoming: Option<(String, Vec<HandlerAction>)>,
    /// `dragSignal: "n"` beside them: how many files are being dragged over the window now.
    dragging: Option<String>,
    accepting: bool,
    canvases: Vec<canvases::Entry>,
    has_tree: bool,
    env: Env,
    integers: HashSet<String>,
    enabled: HashMap<usize, String>,
    min_width: i32,
    min_height: i32,
    client_width: i32,
    client_height: i32,
    moving: Vec<moving::MovingLayer>,
    material: i32,
    dark: bool,
    assets: Assets,
    #[cfg(feature = "native-scene3d")]
    scene: Option<scene::Scene>,
    #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
    cameras: Vec<scene::CameraSignals>,
    #[cfg(feature = "webgpu")]
    web_scenes: Vec<scene::Scene>,
}

fn only(el: &Element, supported: &[&str]) -> Result<(), String> {
    if el.key.is_some() || !el.positionals_rest.is_empty() {
        return Err(format!("{}: keyed or multi-argument component", el.name));
    }
    let mut seen = HashSet::new();
    for prop in &el.props {
        if !supported.contains(&prop.name.as_str()) || !seen.insert(&prop.name) {
            return Err(format!(
                "{}: unsupported or duplicate property {}",
                el.name, prop.name
            ));
        }
    }
    Ok(())
}

fn native_web_url(url: &str) -> bool {
    if url == "about:blank" {
        return true;
    }
    let Some(rest) = url
        .strip_prefix("https://")
        .or_else(|| url.strip_prefix("http://"))
    else {
        return false;
    };
    if url.len() > 16384 || rest.bytes().any(|c| c <= 0x20 || c == 0x7f || c == b'\\') {
        return false;
    }
    let authority = rest.split(['/', '?', '#']).next().unwrap_or("");
    !authority.is_empty() && !authority.contains('@')
}

fn spacer(el: &Element, axis: &str) -> Result<(i32, bool), String> {
    only(el, &[axis, "minLength"])?;
    if el.positional.is_some() || !el.children.is_empty() {
        return Err("Spacer cannot have content".into());
    }
    let minimum = metric(el, "minLength", 0, 0, 32767)?;
    let length = metric(el, axis, minimum, 0, 32767)?;
    Ok((length.max(minimum), find_prop(el, axis).is_none()))
}

fn metric(el: &Element, name: &str, default: i32, lower: i32, upper: i32) -> Result<i32, String> {
    let Some(prop) = find_prop(el, name) else {
        return Ok(default);
    };
    if let PropValue::Expr(e) = &prop.value {
        let value = match &e.kind {
            ExprKind::Literal(Literal::Int(n)) => i32::try_from(*n).ok(),
            ExprKind::Unary {
                op: mikasa_syntax::expr::UnOp::Neg,
                expr,
            } => match &expr.kind {
                ExprKind::Literal(Literal::Int(n)) => {
                    n.checked_neg().and_then(|i| i32::try_from(i).ok())
                }
                _ => None,
            },
            _ => None,
        };
        if let Some(n) = value.filter(|n| (lower..=upper).contains(n)) {
            return Ok(n);
        }
    }
    Err(format!(
        "{}: {name} must be an integer in {lower}..={upper}",
        el.name
    ))
}

fn spacing(el: &Element) -> Result<i32, String> {
    if find_prop(el, "gap").is_some() && find_prop(el, "spacing").is_some() {
        return Err("use gap or spacing".into());
    }
    metric(
        el,
        if find_prop(el, "gap").is_some() {
            "gap"
        } else {
            "spacing"
        },
        8,
        0,
        32767,
    )
}

fn window_metric(el: &Element, name: &str) -> bool {
    match find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Mui(MuiValue::Enum {
            ty: Some(base),
            member,
        })) => base == "Window" && member == name,
        Some(PropValue::Expr(e)) => matches!(&e.kind, ExprKind::Member { base, field, .. }
            if field == name && matches!(&base.kind, ExprKind::Ident(ns) if ns == "Window")),
        _ => false,
    }
}

fn ident<'a>(el: &'a Element, prop: &str) -> Result<&'a str, String> {
    if let Some(PropValue::Expr(e)) = find_prop(el, prop).map(|p| &p.value) {
        if let ExprKind::Ident(n) = &e.kind {
            return Ok(n);
        }
    }
    Err(format!("{}: {prop} requires a signal", el.name))
}

fn handler<'a>(el: &'a Element, key: &str) -> Result<&'a Handler, String> {
    if let Some(PropValue::Handler(h)) = find_prop(el, key).map(|p| &p.value) {
        let body = h.raw.trim().trim_end_matches(';').trim_end();
        if !body.contains([';', '\n', '\r']) {
            return Ok(h);
        }
    }
    Err(format!(
        "{}: {key} requires one supported statement",
        el.name
    ))
}

fn window_command(raw: &str) -> Option<i32> {
    let body: String = raw.split_whitespace().collect();
    let body = body.trim_end_matches(';');
    let (owner, call) = body.split_once('.')?;
    if !matches!(owner, "App" | "Window") {
        return None;
    }
    Some(match call {
        "minimize()" => 1,
        "maximize()" | "toggleMaximize()" => 2,
        "close()" | "quit()" => 3,
        _ => return None,
    })
}

/// A text assignment can copy other signals: `path = "${chosen}"`.
fn fill_signals(text: &str, env: &Env) -> String {
    let mut out = String::new();
    let mut rest = text;
    while let Some(at) = rest.find("${") {
        let Some(end) = rest[at..].find('}') else { break };
        out.push_str(&rest[..at]);
        out.push_str(env.get(rest[at + 2..at + end].trim()).unwrap_or(""));
        rest = &rest[at + end + 1..];
    }
    out.push_str(rest);
    out
}
fn render_label(e: &Expr, env: &Env) -> String {
    render_display_expr(e, env, |_, _| {
        unreachable!("non-native labels fail preflight")
    })
}

fn condition(raw: &str, env: &Env, width: i32, height: i32) -> bool {
    crate::eval_condition_with(raw, env, &|key| match key {
        "Window.width" => Some(width.to_string()),
        "Window.height" => Some(height.to_string()),
        _ => None,
    })
}

fn plain_label(e: &Expr) -> bool {
    match &text_value(e).kind {
        ExprKind::Ident(_) | ExprKind::Literal(Literal::Int(_) | Literal::Bool(_)) => true,
        ExprKind::Literal(Literal::Str(template)) => template.parts.iter().all(|part| match part {
            StrPart::Lit(text) => !text.contains(['\n', '\r', '\0']),
            StrPart::Expr(inner) => matches!(&inner.kind, ExprKind::Ident(_)),
        }),
        ExprKind::Call { callee, args, .. } if is_format_call(callee) => {
            args.first()
                .is_some_and(|e| matches!(e.kind, ExprKind::Literal(Literal::Str(_))))
                && args.iter().all(plain_label)
        }
        _ => false,
    }
}

impl<'a> Form<'a> {
    fn prepare(doc: &'a Document, cfg: &WindowConfig) -> Result<Self, String> {
        Self::prepare_in(doc, cfg, None)
    }

    fn prepare_in(
        doc: &'a Document,
        cfg: &WindowConfig,
        base: Option<&Path>,
    ) -> Result<Self, String> {
        let mut form = Self::structure(doc, cfg, base)?;
        form.assets.load(&mut form.controls)?;
        Ok(form)
    }

    fn structure(
        doc: &'a Document,
        cfg: &WindowConfig,
        base: Option<&Path>,
    ) -> Result<Self, String> {
        Self::structure_for(doc, cfg, base, false)
    }

    fn structure_for(
        doc: &'a Document,
        cfg: &WindowConfig,
        base: Option<&Path>,
        browser: bool,
    ) -> Result<Self, String> {
        check_window(doc, cfg, browser)?;
        if !doc.errors.is_empty() {
            return Err(format!(
                "O documento MUI contém {} erro(s) de sintaxe.",
                doc.errors.len()
            ));
        }
        if !doc.imports.is_empty() || doc.views.len() != 1 {
            return Err("O formulário nativo exige uma única view sem importações.".into());
        }
        let dark = match Some(cfg.background) {
            None | Some((245, 247, 250, 255)) => false,
            Some((15, 23, 35, 255)) => true,
            // A browser page may leave the window clear, so a backdrop behind it shows through.
            Some((r, g, b, a)) if a == 255 || browser => {
                299 * r as u32 + 587 * g as u32 + 114 * (b as u32) < 128000 || a == 0
            }
            _ => return Err("window background must be opaque".into()),
        };
        let material = match cfg
            .backdrop
            .as_deref()
            .unwrap_or("none")
            .to_ascii_lowercase()
            .as_str()
        {
            "off" | "none" => ffi::UI_NATIVE_MATERIAL_NONE,
            "liquid-glass" | "liquidglass" | "liquid" => ffi::UI_NATIVE_MATERIAL_GLASS,
            "liquid-metal" | "liquidmetal" | "metal" => ffi::UI_NATIVE_MATERIAL_METAL,
            "portable-vibrancy" => ffi::UI_NATIVE_MATERIAL_VIBRANCY,
            other => return Err(format!("unsupported native backdrop {other}")),
        }
        .0 as i32;
        let view = entry_view(doc).ok_or("missing entry view")?;
        let defaults = Env::from_view(view);
        if defaults.vars.len() != view.params.len() {
            return Err("entry parameters need literal defaults".into());
        }
        let mut form = Form {
            parameters: defaults.vars.keys().cloned().collect(),
            bridge: None,
            conditional: HashMap::new(),
            background: None,
            controls: Vec::new(),
            enabled: HashMap::new(),
            slots: Vec::new(),
            info: Vec::new(),
            tab_labels: Vec::new(),
            dynamic_tabs: Vec::new(),
            layers: Vec::new(),
            radio_groups: HashMap::new(),
            composed: None,
            batching: false,
            refresh_pending: false,
            picking: None,
            incoming: None,
            dragging: None,
            accepting: false,
            canvases: Vec::new(),
            has_tree: false,
            env: defaults,
            integers: HashSet::new(),
            min_width: cfg.min_width,
            min_height: cfg.min_height,
            client_width: cfg.width,
            client_height: cfg.height,
            moving: Vec::new(),
            material,
            dark,
            assets: Assets::new(doc, base, browser)?,
            #[cfg(feature = "native-scene3d")]
            scene: None,
            #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
            cameras: Vec::new(),
            #[cfg(feature = "webgpu")]
            web_scenes: Vec::new(),
        };
        // The first decoration also supplies the source under portable materials.
        if material == 0
            && !matches!(view.body.last(), Some(Node::Element(el)) if composed::needed(el))
        {
            if let Some((r, g, b, 255)) = doc.app.as_ref().and_then(|a| a.background) {
                if !matches!((r, g, b), (245, 247, 250) | (15, 23, 35)) {
                    let c = ffi::UINativeControl {
                        kind: ffi::UI_NATIVE_RECTANGLE.0 as i32,
                        width: cfg.width,
                        height: cfg.height,
                        textColor: u32::from_be_bytes([255, r, g, b]),
                        ..Default::default()
                    };
                    form.background =
                        Some(form.container(c, containers::root_item(), Binding::None)?);
                }
            }
        }
        let (body, popup) = match view.body.split_last() {
            Some((Node::Element(el), rest)) if matches!(el.name.as_str(), "Popup" | "Menu") => {
                (rest, Some(el))
            }
            _ => (view.body.as_slice(), None),
        };
        let Some((Node::Element(stack), declarations)) = body.split_last() else {
            return Err("expected a top-level VStack".into());
        };
        for item in declarations {
            let Node::Let {
                name,
                value: Some(e),
                ..
            } = item
            else {
                return Err("expected signal declarations before the native form".into());
            };
            if form.env.get(name).is_some()
                || matches!(name.as_str(), "is_macos" | "is_linux" | "is_windows")
            {
                return Err(format!("duplicate or platform signal: {name}"));
            }
            if let Some(bridge) = bridge::Bridge::parse(name, e) {
                form.declare_bridge(bridge?)?;
                continue;
            }
            if !matches!(&e.kind, ExprKind::Call { args, .. } if args.len() == 1 &&
                (matches!(args[0].kind, ExprKind::Literal(_)) ||
                    matches!(&args[0].kind, ExprKind::Ident(name) if form.parameters.contains(name))))
            {
                return Err(format!("{name} needs a literal signal initializer"));
            }
            let initial = if let Some(v) = signal_init_int(e, &form.env) {
                form.integers.insert(name.clone());
                v.to_string()
            } else {
                signal_init_str(e, &form.env).ok_or_else(|| format!("unsupported signal {name}"))?
            };
            if initial.contains('\0') {
                return Err(format!("{name} contains a NUL"));
            }
            form.env.vars.insert(
                name.clone(),
                initial.replace("\r\n", "\n").replace('\r', "\n"),
            );
        }
        form.check_bridge()?;
        if popup.is_none() && composed::needed(stack) {
            form.mount_composed(stack, cfg)?;
            return Ok(form);
        }
        let needed = if stack.name == "Stack" && style::bool_prop(stack, "freeLayout") == Some(true)
        {
            form.free_stage(stack, cfg)?
        } else {
            if !layers::is_column(stack)
                || stack.positional.is_some()
                || (find_prop(stack, "width").is_some() && !window_metric(stack, "width"))
                || (find_prop(stack, "height").is_some() && !window_metric(stack, "height"))
            {
                return Err("expected a vertical root or fixed freeLayout Stack".into());
            }
            form.column(stack, 0, 0, cfg.width, 0)?
        };
        if let Some(card) = popup {
            form.push_popup(card)?;
        }
        form.check_text_signals()?;
        form.validate_radios()?;
        if form.controls.iter().enumerate().any(|(i, c)| {
            (c.kind == ffi::UI_NATIVE_GESTURE.0 as i32
                || c.kind == ffi::UI_NATIVE_CANVAS.0 as i32
                || c.kind == ffi::UI_NATIVE_FILE_DROP.0 as i32
                || c.kind == ffi::UI_NATIVE_WEBVIEW.0 as i32)
                && form.info[i].parent >= 0
        }) {
            return Err(
                "native gesture, Canvas, drop and web surfaces must be outside scroll and dialog content".into(),
            );
        }
        form.min_height = form.min_height.max(needed);
        if form.controls.is_empty() {
            return Err("native forms require a control".into());
        }
        if form.min_height > cfg.height || form.min_width > cfg.width {
            return Err("controls do not fit the native window".into());
        }
        form.layout(cfg.width, cfg.height);
        Ok(form)
    }

    fn multiline_signals(&self) -> HashSet<&str> {
        self.slots
            .iter()
            .zip(&self.controls)
            .filter_map(|(slot, control)| match &slot.binding {
                Binding::Input(name, _) if control.kind == ffi::UI_NATIVE_TEXTAREA.0 as i32 => {
                    Some(name.as_str())
                }
                _ => None,
            })
            .collect()
    }

    fn check_text_signals(&self) -> Result<(), String> {
        let multiline = self.multiline_signals();
        for (name, value) in &self.env.vars {
            if value.contains('\n')
                && !multiline.contains(name.as_str())
                && !self.canvases.iter().any(|c| c.reads_rows(name))
            {
                return Err(format!("{name} needs a single-line value"));
            }
        }
        for (slot, control) in self.slots.iter().zip(&self.controls) {
            if control.kind != ffi::UI_NATIVE_TEXTAREA.0 as i32
                && slot.depends_on.iter().any(|n| {
                    multiline.contains(n.as_str()) || self.canvases.iter().any(|c| c.reads_rows(n))
                })
            {
                return Err("native multiline signals cannot drive single-line controls".into());
            }
        }
        Ok(())
    }

    // A stretch column has equal horizontal insets. The full-window root
    // may reserve remaining vertical space at one Spacer, pinning all
    // following controls to the bottom. Nested columns still hug content.
    fn column(
        &mut self,
        stack: &'a Element,
        inset: i32,
        top: i32,
        width: i32,
        depth: u8,
    ) -> Result<i32, String> {
        if depth >= 8
            || !layers::valid_stack_style(stack)
            || stack.children.is_empty()
            || stack.positional.is_some()
            || ((find_prop(stack, "align").is_some() || find_prop(stack, "alignment").is_some())
                && !matches!(
                    layers::alignment(stack).as_deref(),
                    Some("stretch" | "leading" | "start")
                ))
        {
            return Err(
                "native columns require non-empty stretch VStacks, at most eight levels".into(),
            );
        }
        if depth == 0 {
            only(
                stack,
                &[
                    "padding",
                    "spacing",
                    "gap",
                    "alignment",
                    "align",
                    "width",
                    "height",
                    "orientation",
                ],
            )?;
        } else {
            only(
                stack,
                &[
                    "padding",
                    "spacing",
                    "gap",
                    "alignment",
                    "align",
                    "orientation",
                ],
            )?;
        }
        let pad = metric(stack, "padding", 0, 0, 16383)?;
        let gap = spacing(stack)?;
        let x = inset + pad;
        let available = stack_layout::inner_axis(width as f32, x as f32, x as f32) as i32;
        if available == 0 {
            return Err("empty native column".into());
        }
        let mut y = top + pad;
        let mut bottom_start = None;
        for item in &stack.children {
            if y > 32767 {
                return Err("column too tall".into());
            }
            if let Node::If {
                cond_raw,
                then,
                els: Some(els),
                ..
            } = item
            {
                let ([Node::Element(a)], [Node::Element(b)]) = (then.as_slice(), els.as_slice())
                else {
                    return Err("conditional requires a single Text in each branch".into());
                };
                if a.name != "Text" || b.name != "Text" {
                    return Err("conditional requires Text branches".into());
                }
                let i = self.controls.len();
                let height = self.push(a, x, y, available)?;
                self.push(b, x, y, available)?;
                let other = self.controls.pop().unwrap();
                let mut second = self.slots.pop().unwrap();
                self.info.pop();
                let c = &mut self.controls[i];
                let slot = &mut self.slots[i];
                if (
                    c.width,
                    c.height,
                    c.fontSize,
                    c.bold,
                    c.italic,
                    c.value,
                    slot.fixed_width,
                ) != (
                    other.width,
                    other.height,
                    other.fontSize,
                    other.bold,
                    other.italic,
                    other.value,
                    second.fixed_width,
                ) || !c.fontFamily.is_null()
                    || !other.fontFamily.is_null()
                {
                    return Err(
                        "conditional Text branches require matching layout and typography".into(),
                    );
                }
                self.conditional.insert(
                    i,
                    (
                        cond_raw,
                        [second.label.unwrap(), slot.label.unwrap()],
                        [other.textColor, c.textColor],
                    ),
                );
                slot.depends_on.append(&mut second.depends_on);
                if !condition(cond_raw, &self.env, self.client_width, self.client_height) {
                    slot.text = second.text;
                    c.text = slot.text.as_ptr();
                    c.textColor = other.textColor;
                }
                y += height + gap;
                continue;
            }
            let Node::Element(el) = item else {
                return Err("dynamic layout requires SDL".into());
            };
            let height = match el.name.as_str() {
                "Dialog" if depth == 0 => {
                    self.push_dialog(el)?;
                    continue; // owned modal does not consume space in this column
                }
                _ if layers::is_column(el) => self.column(el, x, y, width, depth + 1)?,
                "HStack" => self.row(el, x, y, width)?,
                "Stack"
                    if style::enum_member(el, "orientation").as_deref() == Some("horizontal") =>
                {
                    self.row(el, x, y, width)?
                }
                #[cfg(feature = "webgpu")]
                "ZStack"
                    if self.assets.browser
                        && matches!(el.children.first(), Some(Node::Element(first))
                    if matches!(first.name.as_str(), "Scene3D" | "Scene25D")) =>
                {
                    self.web_overlay(el, x, y, available)?
                }
                #[cfg(feature = "webgpu")]
                "Scene3D" | "Scene25D" if self.assets.browser => {
                    self.web_viewport(el, x, y, available)?
                }
                #[cfg(feature = "native-scene3d")]
                "ZStack"
                    if matches!(el.children.first(), Some(Node::Element(first))
                    if matches!(first.name.as_str(), "Scene3D" | "Scene25D")) =>
                {
                    self.push_scene_overlay(el, x, y, available)?
                }
                "ZStack" => self.push_layers(el, x, y, available)?,
                "NavBar" | "NavigationBar" => self.push_navigation(el, x, y, available)?,
                "MouseArea" => self.push_mouse_area(el, x, y, available)?,
                "Scroll" => self.push_scroll(el, x, y, available)?,
                "Grid" | "GridView" | "ListView" => self.push_collection(el, x, y, available)?,
                #[cfg(feature = "native-scene3d")]
                "Scene3D" | "Scene25D" => {
                    if self.cameras.len() >= 8 {
                        return Err("at most 8 GPU viewports per form".into());
                    }
                    if self.scene.is_some() {
                        self.push_extra_scene(el, x, y, available)?
                    } else {
                        let (scene, camera) = scene::Scene::parse(
                            el,
                            self.controls.len(),
                            &self.integers,
                            &self.env,
                            &self.assets,
                        )?;
                        let viewport_width = metric(el, "width", available, 1, available)?;
                        let height = metric(el, "height", 240, 1, 4096)?;
                        let index = self.container(
                            ffi::UINativeControl {
                                kind: scene::CONTROL,
                                minimum: if scene.dynamic() { 2 } else { 0 },
                                x,
                                y,
                                width: viewport_width,
                                height,
                                ..ffi::UINativeControl::default()
                            },
                            containers::root_item(),
                            Binding::None,
                        )?;
                        if find_prop(el, "width").is_some() {
                            self.slots[index].fixed_width = Some(viewport_width);
                            self.min_width = self.min_width.max(x * 2 + viewport_width);
                        }
                        self.scene = Some(scene);
                        self.cameras.push(camera);
                        height
                    }
                }
                "TabBar" | "SegmentedControl" | "Segmented" => {
                    self.push_index_bar(el, x, y, available)?
                }
                "Spacer" => {
                    let (length, flexible) = spacer(el, "height")?;
                    if flexible
                        && (depth != 0 || bottom_start.replace(self.controls.len()).is_some())
                    {
                        return Err(
                            "only one flexible Spacer in the full-window native column".into()
                        );
                    }
                    length
                }
                _ => {
                    if find_prop(el, "width").is_some() {
                        return Err("stretch columns require automatic leaf widths".into());
                    }
                    let height = self.push(el, x, y, available)?;
                    let min_leaf = match el.name.as_str() {
                        "Icon" | "Spinner" => self.controls.last().unwrap().width,
                        _ => 48,
                    };
                    self.min_width = self.min_width.max(2 * x + min_leaf);
                    height
                }
            };
            y += height + gap;
        }
        let bottom = y - gap + pad;
        if let Some(first) = bottom_start {
            for i in first..self.controls.len() {
                if self.info[i].parent < 0 {
                    self.slots[i].bottom = Some(bottom - self.controls[i].y);
                }
            }
        }
        Ok(bottom - top)
    }

    // HStack uses explicit widths (or the fixed size of an Icon or Spinner) so system font
    // differences cannot make siblings overlap. A Spacer can anchor a trailing group.
    fn row(&mut self, row: &'a Element, inset: i32, top: i32, width: i32) -> Result<i32, String> {
        only(
            row,
            &[
                "padding",
                "spacing",
                "gap",
                "alignment",
                "align",
                "orientation",
            ],
        )?;
        if !layers::valid_stack_style(row) {
            return Err("invalid native row style".into());
        }
        if row.positional.is_some() || row.children.is_empty() {
            return Err("empty or positional HStack".into());
        }
        let align = if find_prop(row, "alignment").is_some() || find_prop(row, "align").is_some() {
            layers::alignment(row)
                .as_deref()
                .and_then(stack_layout::cross_keyword)
                .ok_or("unsupported native row alignment")?
        } else {
            StackAlign::Center
        };
        let pad = metric(row, "padding", 0, 0, 16383)?;
        let gap = spacing(row)?;
        let left = inset + pad;
        let right = width - left;
        let mut x = left;
        let mut h = 0;
        let start = self.controls.len();
        let mut trailing = None;
        let mut dividers = Vec::new();
        for item in &row.children {
            if x > right {
                return Err("native row too wide".into());
            }
            let Node::Element(el) = item else {
                return Err("dynamic row requires SDL".into());
            };
            if el.name == "Spacer" {
                let (length, flexible) = spacer(el, "width")?;
                if flexible && trailing.replace(self.controls.len()).is_some() {
                    return Err("only one flexible Spacer per native row".into());
                }
                x += length;
            } else {
                let auto = find_prop(el, "width").is_none();
                let width = if auto && el.name == "Divider" {
                    Some(metric(el, "thickness", 1, 1, 64)?)
                } else if auto
                    && matches!(el.name.as_str(), "Text" | "Button" | "Toggle" | "Checkbox")
                {
                    let font = metric(el, "size", 15, 1, 512)?;
                    let chars = el
                        .positional
                        .as_ref()
                        .filter(|e| plain_label(e))
                        .map(|e| render_label(e, &self.env).chars().count())
                        .unwrap_or(0);
                    let pad = if el.name == "Text" { 4 } else { 40 };
                    Some((chars.min(32767) as i32 * font * 2 / 3 + pad).max(48))
                } else if auto && !matches!(el.name.as_str(), "Icon" | "Spinner" | "Switch") {
                    return Err(format!("{} needs a width in HStack", el.name));
                } else {
                    None
                };
                if el.name == "Divider" && find_prop(el, "height").is_none() {
                    dividers.push(self.controls.len());
                }
                h = h.max(self.push(el, x, top + pad, right - x)?);
                if let Some(width) = width {
                    self.controls.last_mut().unwrap().width = width;
                    self.slots.last_mut().unwrap().fixed_width = Some(width);
                }
                x += self.controls.last().unwrap().width;
            }
            x += gap;
        }
        for index in dividers {
            self.controls[index].height = h;
        }
        let used = x - gap - left;
        if h == 0 || left + used > right {
            return Err("native row must fit the window".into());
        }
        self.min_width = self.min_width.max(2 * left + used);
        for i in start..self.controls.len() {
            let c = &mut self.controls[i];
            c.y += match align {
                StackAlign::Start => 0,
                StackAlign::End => h - c.height,
                StackAlign::Stretch if h != c.height => {
                    return Err("stretched row requires equal heights".into())
                }
                StackAlign::Stretch => 0,
                StackAlign::Center => (h - c.height) / 2,
            };
            if trailing.is_some_and(|first| i >= first) {
                c.x += right - left - used;
                self.slots[i].trailing = Some(width - c.x);
            }
        }
        Ok(h + 2 * pad)
    }

    fn action_key(el: &Element) -> &'static str {
        if el.name == "MenuItem" {
            "onSelect"
        } else {
            "onClick"
        }
    }

    fn button_actions(&self, el: &Element) -> Result<Binding, String> {
        let click = self.click_actions(el)?;
        if find_prop(el, "pickFile").is_none() {
            return Ok(click);
        }
        let signal = self.named_signal(el, "pickFile")?;
        let filter = CString::new(self.literal_prop(el, "pickFilter")?.unwrap_or_default())
            .map_err(|_| "invalid pickFilter")?;
        let then = match click {
            Binding::None => Vec::new(),
            Binding::Click(a) => vec![a],
            Binding::Actions(actions) => actions,
            _ => return Err("pickFile buttons run plain onClick assignments".into()),
        };
        Ok(Binding::Pick {
            signal,
            filter,
            many: composed::flag(el, "pickMany"),
            then,
        })
    }

    fn literal_prop(&self, el: &Element, prop: &str) -> Result<Option<String>, String> {
        match find_prop(el, prop).map(|p| &p.value) {
            Some(PropValue::Expr(expr))
                if matches!(&expr.kind,
                    ExprKind::Literal(Literal::Str(s))
                        if s.parts.iter().all(|p| matches!(p, StrPart::Lit(_)))) =>
            {
                Ok(Some(render_label(expr, &self.env)))
            }
            Some(_) => Err(format!("{prop} must be a literal string")),
            None => Ok(None),
        }
    }

    /// The string signal a property names, written as a literal.
    fn named_signal(&self, el: &Element, prop: &str) -> Result<String, String> {
        let signal = self.literal_prop(el, prop)?.unwrap_or_default();
        if self.integers.contains(&signal) || self.env.get(&signal).is_none() {
            return Err(format!("{prop} must name a string signal"));
        }
        Ok(signal)
    }

    fn drag_signal(&self, el: &Element) -> Result<Option<String>, String> {
        let Some(signal) = self.literal_prop(el, "dragSignal")? else { return Ok(None) };
        if !self.integers.contains(&signal) {
            return Err("dragSignal must name an integer signal".into());
        }
        Ok(Some(signal))
    }

    fn incoming_files(&self, el: &Element) -> Result<Option<(String, Vec<HandlerAction>)>, String> {
        if find_prop(el, "filesSignal").is_none() {
            return Ok(None);
        }
        let signal = self.named_signal(el, "filesSignal")?;
        let then = match self.handler_actions(el, "onFiles")? {
            Binding::None => Vec::new(),
            Binding::Click(a) => vec![a],
            Binding::Actions(actions) => actions,
            _ => return Err("onFiles runs plain assignments".into()),
        };
        Ok(Some((signal, then)))
    }

    fn click_actions(&self, el: &Element) -> Result<Binding, String> {
        self.handler_actions(el, Self::action_key(el))
    }

    fn handler_actions(&self, el: &Element, key: &str) -> Result<Binding, String> {
        let Some(prop) = find_prop(el, key) else {
            return Ok(Binding::None);
        };
        let PropValue::Handler(handler) = &prop.value else {
            return Err("expected a button handler".into());
        };
        if let Some(command) = window_command(&handler.raw) {
            return Ok(Binding::Window(command));
        }
        let actions = handler.actions();
        // actions() drops unrecognised statements. Reject the whole handler if
        // any statement cannot run, including mixed native and script actions.
        let count = handler
            .raw
            .split([';', '\n', '\r'])
            .filter(|s| !s.trim().is_empty())
            .count();
        if !handler.params.is_empty() || actions.is_empty() || actions.len() != count || count > 64
        {
            return Err("unsupported button handler".into());
        }
        for a in &actions {
            let name = match a {
                HandlerAction::SetStr { name, .. } => name.as_str(),
                HandlerAction::SetInt { .. }
                | HandlerAction::AddAssign { .. }
                | HandlerAction::AddAssignFrom { .. } => a.name(),
                _ => return Err("list actions need a list binding".into()),
            };
            let valid = match a {
                HandlerAction::SetInt { .. } | HandlerAction::AddAssign { .. } => {
                    self.integers.contains(name)
                }
                HandlerAction::AddAssignFrom { from, .. } => {
                    self.integers.contains(name)
                        && (self.integers.contains(from)
                            || (self.parameters.contains(from)
                                && self
                                    .env
                                    .get(from)
                                    .and_then(|s| s.parse::<i32>().ok())
                                    .is_some()))
                }
                HandlerAction::SetStr { value, .. } => {
                    self.env.get(name).is_some()
                        && !self.parameters.contains(name)
                        && !self.integers.contains(name)
                        && !value.contains(['\0', '\r', '\n'])
                }
                _ => false,
            };
            if !valid {
                return Err(format!("unsupported button assignment to {name}"));
            }
        }
        if actions.len() == 1
            && matches!(
                actions[0],
                HandlerAction::SetInt { .. } | HandlerAction::AddAssign { .. }
            )
        {
            Ok(Binding::Click(actions.into_iter().next().unwrap()))
        } else {
            Ok(Binding::Actions(actions))
        }
    }

    fn input_binding(
        &self,
        el: &Element,
        c: &mut ffi::UINativeControl,
        name: &str,
        key: &str,
    ) -> Result<Binding, String> {
        let action = if find_prop(el, key).is_some() {
            c.maximum = 1;
            // The same statements a button's click takes.
            match self.handler_actions(el, key)? {
                Binding::Click(a) => vec![a],
                Binding::Actions(actions) => actions,
                _ => return Err(format!("{key} runs plain assignments")),
            }
        } else {
            Vec::new()
        };
        Ok(Binding::Input(name.to_owned(), action))
    }

    // Fixed-size absolute stages retain authored coordinates on resize.
    // Validate all bounds before creating any platform control.
    fn free_stage(&mut self, stack: &'a Element, cfg: &WindowConfig) -> Result<i32, String> {
        only(stack, &["width", "height", "freeLayout"])?;
        if stack.positional.is_some() || stack.children.is_empty() {
            return Err("expected positioned children".into());
        }
        let w = metric(stack, "width", cfg.width, 1, cfg.width)?;
        let h = metric(stack, "height", cfg.height, 1, cfg.height)?;
        self.min_width = self.min_width.max(w);
        for node in &stack.children {
            let Node::Element(el) = node else {
                return Err("freeLayout requires static controls".into());
            };
            if !matches!(
                el.name.as_str(),
                "Text"
                    | "Rectangle"
                    | "Gradient"
                    | "Rect"
                    | "Box"
                    | "Glass"
                    | "Canvas"
                    | "Button"
                    | "Image"
                    | "Divider"
            ) {
                return Err(format!("unsupported freeLayout child {}", el.name));
            }
            let x = metric(el, "x", 0, 0, w - 1)?;
            let y = metric(el, "y", 0, 0, h - 1)?;
            let index = self.controls.len();
            let height = self.push_leaf(el, x, y, w - x)?;
            if height > h - y {
                return Err(format!("{} exceeds its freeLayout stage", el.name));
            }
            self.slots[index].fixed_width = Some(self.controls[index].width);
        }
        Ok(h)
    }

    fn push(&mut self, el: &'a Element, x: i32, y: i32, max_width: i32) -> Result<i32, String> {
        if (find_prop(el, "x").is_some() || find_prop(el, "y").is_some()) && el.name != "MouseArea"
        {
            return Err("positioned leaf needs a freeLayout stage".into());
        }
        self.push_leaf(el, x, y, max_width)
    }

    fn push_leaf(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        max_width: i32,
    ) -> Result<i32, String> {
        if !el.children.is_empty() {
            return Err(format!("nested {} needs SDL", el.name));
        }
        if self.controls.len() >= 1024 {
            return Err("native forms support at most 1024 controls".into());
        }
        let mut c = ffi::UINativeControl::default();
        c.x = x;
        c.y = y;
        if max_width <= 0 {
            return Err("empty content area".into());
        }
        let fixed_width = if el.name == "Spinner" {
            only(el, &["radius", "width", "height"])?;
            let diameter = 2 * metric(el, "radius", 16, 8, 32)?;
            if el.positional.is_some()
                || diameter > max_width
                || metric(el, "width", diameter, 1, max_width)? != diameter
                || metric(el, "height", diameter, 1, 64)? != diameter
            {
                return Err("native Spinner needs a square box twice its radius".into());
            }
            Some(diameter)
        } else if find_prop(el, "width").is_some() {
            Some(metric(el, "width", 0, 1, max_width)?)
        } else if el.name == "Icon" {
            let size = assets::icon_size(el)?;
            if size > max_width {
                return Err("native Icon exceeds its available width".into());
            }
            Some(size)
        } else if el.name == "Switch" {
            Some((ffi::UI_APPEARANCE_SWITCH_WIDTH.0 as i32).min(max_width))
        } else if el.name == "Video" {
            Some(320.min(max_width))
        } else {
            None
        };
        c.width = fixed_width.unwrap_or(max_width);
        let mut label = el.positional.as_ref();
        let (kind, binding, default_height) = match el.name.as_str() {
            "Gradient" => {
                layers::rectangle(el, &mut c)?;
                (ffi::UI_NATIVE_RECTANGLE, Binding::None, 100)
            }
            "Canvas" | "TabBarCanvas" => {
                self.push_canvas(el)?;
                label = None;
                let default = if el.name == "Canvas" && find_prop(el, "id").is_some() {
                    300
                } else {
                    35
                };
                (ffi::UI_NATIVE_CANVAS, Binding::None, default)
            }
            "RadioButton" | "Radio" => {
                let choice = self.radio_choice(el, &mut c, &mut label)?;
                (ffi::UI_NATIVE_RADIO, Binding::Radio(choice), 32)
            }
            "Rectangle" | "Rect" | "Box" => {
                layers::rectangle(el, &mut c)?;
                label = None;
                (ffi::UI_NATIVE_RECTANGLE, Binding::None, 48)
            }
            "Divider" => {
                only(
                    el,
                    &[
                        "x",
                        "y",
                        "width",
                        "height",
                        "thickness",
                        "color",
                        "background",
                    ],
                )?;
                if el.positional.is_some() {
                    return Err("native Divider expects named properties".into());
                }
                c.textColor = match (find_prop(el, "color"), find_prop(el, "background")) {
                    (None, None) => 0x5980808c,
                    (Some(_), Some(_)) => return Err("duplicate Divider color".into()),
                    _ => {
                        let color = style::color_prop(el, "color")
                            .or_else(|| style::color_prop(el, "background"))
                            .ok_or("invalid Divider color")?;
                        u32::from_be_bytes([color.a, color.r, color.g, color.b])
                    }
                };
                if c.textColor >> 24 != 255 {
                    c.imageFit = ffi::UI_NATIVE_FILL_SOLID.0 as i32;
                }
                let thickness = metric(el, "thickness", 1, 1, 64)?;
                (ffi::UI_NATIVE_RECTANGLE, Binding::None, thickness)
            }
            "MouseArea" => {
                let actions = self.mouse_actions(el)?;
                c.maximum = layers::mouse_mask(&actions);
                label = None;
                (ffi::UI_NATIVE_MOUSE_AREA, Binding::Mouse(actions), 44)
            }
            "Glass" => {
                let count = self
                    .controls
                    .iter()
                    .filter(|control| control.kind == ffi::UI_NATIVE_MATERIAL_REGION.0 as i32)
                    .count();
                if count >= ffi::UI_NATIVE_MATERIAL_REGION_LIMIT.0 as usize {
                    return Err("too many native material regions".into());
                }
                if label.is_some() {
                    return Err("native Glass is a decoration and cannot have a label".into());
                }
                regions::style(el, &mut c)?;
                (ffi::UI_NATIVE_MATERIAL_REGION, Binding::None, 36)
            }
            "Video" => {
                self.assets.video(el, &mut c, self.controls.len())?;
                label = None;
                (ffi::UI_NATIVE_VIDEO, Binding::None, 180)
            }
            "Icon" => {
                let size = assets::icon_size(el)?;
                if let Some(glyph) = find_prop(el, "glyph") {
                    let PropValue::Expr(expr) = &glyph.value else {
                        return Err("native Icon requires a literal glyph".into());
                    };
                    self.assets.glyph(el, expr, &mut c, size)?;
                    label = Some(expr);
                    (ffi::UI_NATIVE_TEXT, Binding::None, size)
                } else {
                    only(el, &["width", "height", "size", "src", "source", "name"])?;
                    self.assets.image(el, &mut c, self.controls.len())?;
                    label = None;
                    (ffi::UI_NATIVE_IMAGE, Binding::None, size)
                }
            }
            "Image" => {
                only(
                    el,
                    &["x", "y", "width", "height", "src", "source", "fillMode"],
                )?;
                self.assets.image(el, &mut c, self.controls.len())?;
                label = None;
                (ffi::UI_NATIVE_IMAGE, Binding::None, 120)
            }
            "Text" => {
                only(
                    el,
                    &[
                        "x",
                        "y",
                        "width",
                        "height",
                        "color",
                        "align",
                        "hAlign",
                        "wrap",
                        "size",
                        "fontSize",
                        "font",
                        "fontFamily",
                        "weight",
                        "bold",
                        "italic",
                        "fontStyle",
                    ],
                )?;
                let align = if find_prop(el, "align").is_some() {
                    if find_prop(el, "hAlign").is_some() {
                        return Err("use just one horizontal alignment".into());
                    }
                    "align"
                } else {
                    "hAlign"
                };
                c.value = match style::enum_member(el, align).as_deref() {
                    None if find_prop(el, align).is_none() => 0,
                    Some("left" | "start") => 0,
                    Some("center") => ffi::UI_NATIVE_TEXT_CENTER.0 as i32,
                    Some("right" | "end") => ffi::UI_NATIVE_TEXT_RIGHT.0 as i32,
                    _ => return Err("unsupported native text alignment".into()),
                };
                match style::enum_member(el, "wrap").as_deref() {
                    None if find_prop(el, "wrap").is_none() => (),
                    Some("none") => (),
                    Some("word") if find_prop(el, "height").is_some() => {
                        c.value |= ffi::UI_NATIVE_TEXT_WORD_WRAP.0 as i32
                    }
                    _ => return Err("native Text word wrap needs an explicit height".into()),
                }
                if label.is_none() {
                    return Err("missing Text label".into());
                }
                self.assets
                    .typography(el, &mut c, ffi::UI_APPEARANCE_LABEL_SIZE.0 as i32)?;
                (
                    ffi::UI_NATIVE_TEXT,
                    Binding::None,
                    stack_layout::default_text_line(c.fontSize as f32) as i32,
                )
            }
            "Link" | "A" | "Hyperlink" => {
                let link = self.link(el, &mut c)?;
                (ffi::UI_NATIVE_LINK, Binding::Link(link), 40)
            }
            "Button" | "MenuItem" => {
                only(
                    el,
                    &[
                        "x",
                        "y",
                        "width",
                        "height",
                        Self::action_key(el),
                        "enabled",
                        "size",
                        "fontSize",
                        "font",
                        "fontFamily",
                        "weight",
                        "bold",
                        "italic",
                        "fontStyle",
                    ],
                )?;
                self.assets
                    .typography(el, &mut c, ffi::UI_APPEARANCE_BUTTON_SIZE.0 as i32)?;
                if label.is_none() {
                    return Err("Button requires a label".into());
                }
                if find_prop(el, "enabled").is_some() {
                    let enabled = if let Some(b) = style::bool_prop(el, "enabled") {
                        b
                    } else {
                        let name = ident(el, "enabled")?;
                        if !self.integers.contains(name) {
                            return Err("enabled needs a boolean or integer signal".into());
                        }
                        self.enabled.insert(self.controls.len(), name.to_owned());
                        self.env.get(name) != Some("0")
                    };
                    c.value = i32::from(!enabled);
                }
                let binding = self.button_actions(el)?;
                (
                    ffi::UI_NATIVE_BUTTON,
                    binding,
                    stack_layout::default_control_line(
                        c.fontSize as f32,
                        ffi::UI_APPEARANCE_BUTTON_HEIGHT.0 as f32,
                    ) as i32,
                )
            }
            "Switch" => {
                only(
                    el,
                    &["width", "height", "value", "checked", "onChange", "onClick"],
                )?;
                if label.is_some() || c.width < ffi::UI_APPEARANCE_SWITCH_WIDTH.0 as i32 {
                    return Err(
                        "native Switch needs a separate label and room for its track".into(),
                    );
                }
                (
                    ffi::UI_NATIVE_TOGGLE,
                    self.check_state(el, &mut c)?,
                    ffi::UI_APPEARANCE_SWITCH_HEIGHT.0 as i32,
                )
            }
            "Toggle" | "Slider" => {
                let toggle = el.name == "Toggle";
                if toggle {
                    only(el, &["width", "height", "isOn"])?;
                } else {
                    only(el, &["width", "height", "bind", "value", "min", "max"])?;
                    if find_prop(el, "bind").is_some() && find_prop(el, "value").is_some() {
                        return Err("duplicate slider signal".into());
                    }
                    if label.is_some() {
                        return Err("use a separate label for a native slider".into());
                    }
                }
                let name = ident(
                    el,
                    if toggle {
                        "isOn"
                    } else if find_prop(el, "value").is_some() {
                        "value"
                    } else {
                        "bind"
                    },
                )?;
                if !self.integers.contains(name) {
                    return Err(format!("{name} must be an integer signal"));
                }
                c.minimum = metric(el, "min", 0, -32767, 32767)?;
                c.maximum = metric(el, "max", if toggle { 1 } else { 100 }, -32767, 32767)?;
                c.value = self
                    .env
                    .get(name)
                    .and_then(|s| s.parse::<i32>().ok())
                    .ok_or("missing value")?;
                if c.minimum >= c.maximum || !(c.minimum..=c.maximum).contains(&c.value) {
                    return Err(format!("unsupported native range for {name}"));
                }
                let kind = if toggle {
                    ffi::UI_NATIVE_TOGGLE
                } else {
                    ffi::UI_NATIVE_SLIDER
                };
                (
                    kind,
                    Binding::Number(name.to_owned()),
                    if toggle {
                        ffi::UI_APPEARANCE_TOGGLE_ROW_HEIGHT.0 as i32
                    } else {
                        ffi::UI_APPEARANCE_SLIDER_HEIGHT.0 as i32
                    },
                )
            }
            "Spinner" => (ffi::UI_NATIVE_SPINNER, Binding::None, c.width),
            "ProgressBar" => (ffi::UI_NATIVE_PROGRESS, self.progress(el, &mut c)?, 8),
            "Checkbox" => (
                ffi::UI_NATIVE_CHECKBOX,
                self.checkbox(el, &mut c, &mut label)?,
                24,
            ),
            "FileDrop" => {
                only(el, &["width", "height", "prompt", "onDrop"])?;
                if label.is_some() {
                    return Err("native FileDrop uses a literal prompt property".into());
                }
                let literal = |prop| match find_prop(el, prop).map(|p| &p.value) {
                    Some(PropValue::Expr(expr))
                        if matches!(&expr.kind,
                            ExprKind::Literal(Literal::Str(s))
                                if s.parts.iter().all(|p| matches!(p, StrPart::Lit(_)))) =>
                    {
                        Ok(Some(expr))
                    }
                    Some(_) => Err(format!("native FileDrop {prop} must be a literal string")),
                    None => Ok(None),
                };
                label = literal("prompt")?;
                let name = render_label(
                    literal("onDrop")?.ok_or("native FileDrop requires onDrop")?,
                    &self.env,
                );
                if self.integers.contains(&name) || self.env.get(&name).is_none() {
                    return Err("native FileDrop onDrop must name a string signal".into());
                }
                (ffi::UI_NATIVE_FILE_DROP, Binding::FileDrop(name), 120)
            }
            "WebView" | "Webview" => {
                only(el, &["width", "height", "url", "src"])?;
                for key in ["url", "src"] {
                    if let Some(prop) = find_prop(el, key) {
                        match &prop.value {
                            PropValue::Expr(expr) if label.is_none() => label = Some(expr),
                            _ => return Err("native WebView needs one literal URL".into()),
                        }
                    }
                }
                if let Some(expr) = label {
                    if !matches!(&expr.kind, ExprKind::Literal(Literal::Str(value))
                        if value.parts.iter().all(|p| matches!(p, StrPart::Lit(_))))
                        || !native_web_url(&render_label(expr, &self.env))
                    {
                        return Err(
                            "native WebView only accepts literal HTTP(S) URLs or about:blank"
                                .into(),
                        );
                    }
                }
                (ffi::UI_NATIVE_WEBVIEW, Binding::None, 400)
            }
            "GestureArea" | "TapGesture" | "SpatialTapGesture" | "LongPressGesture"
            | "DragGesture" | "SwipeGesture" => (
                ffi::UI_NATIVE_GESTURE,
                gestures::mount(self, el, &mut c)?,
                56,
            ),
            "TextArea" if label.is_some() && find_prop(el, "value").is_none() => {
                only(el, &["width", "height"])?;
                if !matches!(&label.unwrap().kind, ExprKind::Literal(Literal::Str(_))) {
                    return Err("TextArea positional content must be literal".into());
                }
                (ffi::UI_NATIVE_TEXTAREA, Binding::None, 124)
            }
            "TextArea" => {
                only(
                    el,
                    &["width", "height", "value", "onChange", "wrap", "onSave"],
                )?;
                if label.is_some() {
                    return Err("native TextArea uses value:".into());
                }
                let name = ident(el, "value")?;
                let h = handler(el, "onChange")?;
                if self.integers.contains(name)
                    || self.env.get(name).is_none()
                    || h.params.len() != 1
                    || !matches!(parse_str_actions(h).as_slice(), [StrAction::TwoWay { name: signal }] if signal == name)
                {
                    return Err(
                        "native TextArea needs a string signal and a two-way onChange".into(),
                    );
                }
                c.value = match style::enum_member(el, "wrap").as_deref() {
                    None if find_prop(el, "wrap").is_none() => ffi::UI_NATIVE_TEXTAREA_WRAP,
                    Some("word") => ffi::UI_NATIVE_TEXTAREA_WRAP,
                    Some("none") => ffi::UI_NATIVE_TEXTAREA_NOWRAP,
                    _ => return Err("native TextArea wrap must be the literal word or none".into()),
                }
                .0 as i32;
                if let Some(PropValue::Expr(expr)) = find_prop(el, "value").map(|p| &p.value) {
                    label = Some(expr);
                }
                (
                    ffi::UI_NATIVE_TEXTAREA,
                    self.input_binding(el, &mut c, name, "onSave")?,
                    124,
                )
            }
            "TextField" | "Input" | "TextInput" => {
                only(
                    el,
                    &[
                        "width",
                        "height",
                        "value",
                        "onChange",
                        "onSubmit",
                        "password",
                        "placeholder",
                        "size",
                        "fontSize",
                        "font",
                        "fontFamily",
                        "weight",
                        "bold",
                        "italic",
                        "fontStyle",
                    ],
                )?;
                self.assets
                    .typography(el, &mut c, ffi::UI_APPEARANCE_LABEL_SIZE.0 as i32)?;
                c.assetPath = self.assets.placeholder(el)?;
                if find_prop(el, "password").is_some() {
                    c.value = i32::from(
                        style::bool_prop(el, "password")
                            .ok_or("password needs a literal boolean")?,
                    );
                }
                if label.is_some() {
                    return Err("native TextField uses value:".into());
                }
                let name = ident(el, "value")?;
                let h = handler(el, "onChange")?;
                if self.integers.contains(name)
                    || self.env.get(name).is_none()
                    || h.params.len() != 1
                    || !matches!(parse_str_actions(h).as_slice(), [StrAction::TwoWay { name: signal }] if signal == name)
                {
                    return Err(
                        "native TextField needs value: name, onChange: { |v| name = v }".into(),
                    );
                }
                if let Some(PropValue::Expr(expr)) = find_prop(el, "value").map(|p| &p.value) {
                    label = Some(expr);
                }
                (
                    ffi::UI_NATIVE_INPUT,
                    self.input_binding(el, &mut c, name, "onSubmit")?,
                    stack_layout::default_control_line(
                        c.fontSize as f32,
                        ffi::UI_APPEARANCE_TEXTFIELD_HEIGHT.0 as f32,
                    ) as i32,
                )
            }
            other => return Err(format!("unsupported native component: {other}")),
        };
        c.kind = kind.0 as i32;
        let min_height = match el.name.as_str() {
            _ if c.kind == ffi::UI_NATIVE_GESTURE.0 as i32 => 1,
            "Icon" | "Gradient" | "Image" | "Video" | "Rectangle" | "Rect" | "Box" | "Divider"
            | "MouseArea" | "Canvas" | "TabBarCanvas" | "Glass" => 1,
            "Spinner" => 16,
            "ProgressBar" => 4,
            "Checkbox" | "RadioButton" | "Radio" => 24,
            "Text" => c.fontSize + 2,
            "Switch" => ffi::UI_APPEARANCE_SWITCH_HEIGHT.0 as i32,
            "Toggle" => 28,
            "TextArea" => 56,
            _ => 36.max(c.fontSize + 10),
        };
        c.height = metric(
            el,
            "height",
            default_height.max(min_height),
            min_height,
            32767,
        )?;
        if label.is_some_and(|expr| !plain_label(expr)) {
            return Err(format!("unsupported label in {}", el.name));
        }
        let depends_on = label.map(names_read).unwrap_or_default();
        if depends_on.iter().any(|n| self.env.get(n).is_none()) {
            return Err("unresolved native label".into());
        }
        let value = label
            .map(|e| render_label(e, &self.env))
            .unwrap_or_else(|| {
                if c.kind == ffi::UI_NATIVE_WEBVIEW.0 as i32 {
                    "about:blank".to_owned()
                } else {
                    String::new()
                }
            });
        if c.kind != ffi::UI_NATIVE_TEXTAREA.0 as i32 && value.contains(['\n', '\r']) {
            return Err("native labels must be single-line".into());
        }
        let text = CString::new(value).map_err(|_| "NUL in label")?;
        c.text = text.as_ptr();
        self.slots.push(Slot {
            label,
            depends_on,
            binding,
            fixed_width,
            trailing: None,
            bottom: None,
            text,
        });
        self.controls.push(c);
        self.info.push(containers::root_item());
        Ok(c.height)
    }

    // A non-owning snapshot. Its backing strings and vectors live in self;
    // no code may resize them until the synchronous C call returns.
    fn view(&mut self, cfg: &WindowConfig) -> ffi::UINativeView {
        ffi::UINativeView {
            width: cfg.width,
            height: cfg.height,
            minWidth: self.min_width,
            minHeight: self.min_height,
            material: self.material,
            controls: self.controls.as_mut_ptr(),
            count: self.controls.len() as i32,
            fonts: self.assets.fonts.as_ptr(),
            fontCount: self.assets.fonts.len() as i32,
            ..ffi::UINativeView::default()
        }
    }

    fn layout(&mut self, width: i32, height: i32) {
        self.client_width = width;
        self.client_height = height;
        if self.composed.is_some() {
            let _ = self.refresh_composed();
            return;
        }
        for (i, (control, slot)) in self.controls.iter_mut().zip(&self.slots).enumerate() {
            if self.background == Some(i) {
                control.height = height;
            }
            if self.info[i].parent >= 0 {
                continue;
            }
            if control.kind == ffi::UI_NATIVE_DIALOG.0 as i32 {
                control.x = ((width - control.width) / 2).max(0);
                control.y = ((height - control.height) / 2).max(0);
                continue;
            }
            if let Some(right) = slot.trailing {
                control.x = (width - right).max(0);
            }
            if let Some(bottom) = slot.bottom {
                control.y = (height - bottom).max(0);
            }
            control.width = slot.fixed_width.unwrap_or_else(|| {
                stack_layout::inner_axis(width as f32, control.x as f32, control.x as f32).max(1.0)
                    as i32
            });
        }
        for layer in &self.layers {
            layer.layout(&mut self.controls, width);
        }
        self.layout_moving();
        for (&i, (raw, labels, colors)) in &self.conditional {
            let branch = usize::from(condition(raw, &self.env, width, height));
            let slot = &mut self.slots[i];
            slot.label = Some(labels[branch]);
            if let Ok(text) = CString::new(render_label(labels[branch], &self.env)) {
                slot.text = text;
                self.controls[i].text = slot.text.as_ptr();
                self.controls[i].textColor = colors[branch];
            }
        }
    }

    /// A tap of a finger: press, click and leave, drawn once.
    #[cfg(feature = "webgpu")]
    fn tap(&mut self, index: usize, text: &str) -> Result<(), &'static str> {
        self.batching = true;
        let result = self.event_inner(index, 2, text).and_then(|()| self.event_inner(index, 1, text));
        self.batching = false;
        self.refresh_pending = false;
        self.composed_release();
        result?;
        self.refresh_composed()
    }

    fn event(&mut self, index: usize, value: i32, text: &str) -> Result<(), &'static str> {
        // Index 0 is the animation tick: time moved even when no input did.
        let wheel = value == 9 && self.wheel_target(index);
        let before = (index != 0).then(|| self.frame_key(wheel));
        self.batching = true;
        let result = self.event_inner(index, value, text);
        self.batching = false;
        if std::mem::take(&mut self.refresh_pending) && before.is_none_or(|b| self.frame_key(wheel) != b)
            && !self.keeps_frame()
        {
            self.refresh_composed()?;
        }
        result
    }

    fn event_inner(&mut self, index: usize, value: i32, text: &str) -> Result<(), &'static str> {
        if self.composed_event(index, value, text)? {
            return Ok(());
        }
        if let Some(layer) = self.moving.iter().find(|layer| layer.target == index) {
            let outputs = layer.event(value, text, self)?;
            if let Some(outputs) = outputs {
                for (name, value) in outputs {
                    let value = value.to_string();
                    if self.env.get(&name) != Some(value.as_str()) {
                        self.update(name, value)?;
                    }
                }
            }
            return Ok(());
        }
        let mut follow_up = None;
        let (name, next) = match &self.slots.get(index).ok_or("invalid index")?.binding {
            Binding::Link(link) => {
                if value != 1 {
                    return Err("invalid native link activation");
                }
                let action = link.action.clone();
                if let Some(topic) = link.topic.clone() {
                    for (name, value) in [
                        ("docs_topic", topic),
                        ("page", "docs".into()),
                        ("docs_nav", "0".into()),
                    ] {
                        if self.env.get(name).is_some()
                            && (name == "docs_nav" || !self.integers.contains(name))
                        {
                            self.update(name.into(), value)?;
                        }
                    }
                }
                if let Some(a) = action {
                    let old = self
                        .env
                        .get(a.name())
                        .and_then(|s| s.parse().ok())
                        .ok_or("invalid state")?;
                    self.update(a.name().to_owned(), a.apply(old).to_string())?;
                }
                return Ok(());
            }
            Binding::Progress(..) => return Err("read-only progress does not emit events"),
            Binding::None | Binding::Check { action: None, .. } => return Ok(()),
            Binding::Input(n, _) if value == 0 => (n.clone(), text.to_owned()),
            Binding::Input(_, a) if a.is_empty() => return Err("unexpected input action"),
            Binding::Input(..) if value != 1 => return Err("invalid input action"),
            Binding::FileDrop(n) => {
                if value != 1
                    || text.is_empty()
                    || text.len() > 32768
                    || text.contains(['\r', '\n', '\0'])
                {
                    return Err("invalid native dropped path");
                }
                (n.clone(), text.to_owned())
            }
            Binding::Gesture(binding) => {
                let update = binding.update(value, text)?;
                for (name, value) in update.outputs.into_iter().flatten() {
                    let value = value.to_string();
                    if self.env.get(&name) != Some(value.as_str()) {
                        self.update(name, value)?;
                    }
                }
                if let Some(action) = update.action {
                    let old = self
                        .env
                        .get(action.name())
                        .and_then(|s| s.parse::<i32>().ok())
                        .ok_or("invalid gesture action")?;
                    self.update(action.name().to_owned(), action.apply(old).to_string())?;
                }
                return Ok(());
            }
            Binding::Number(n) => (n.clone(), value.to_string()),
            Binding::Radio(choice) => {
                follow_up = choice.page.clone();
                (choice.signal.clone(), choice.value.clone())
            }
            Binding::Mouse(actions) => {
                let Some((_, action)) = actions.iter().find(|(event, _)| *event == value) else {
                    return Ok(());
                };
                let name = action.name();
                let old = self
                    .env
                    .get(name)
                    .and_then(|s| s.parse::<i32>().ok())
                    .ok_or("invalid state")?;
                (name.to_owned(), action.apply(old).to_string())
            }
            Binding::Click(_) | Binding::Actions(_) | Binding::Window(_) | Binding::Pick { .. }
                if self.controls[index].kind == ffi::UI_NATIVE_BUTTON.0 as i32
                    && self.controls[index].value != 0 =>
            {
                return Ok(())
            }
            Binding::Window(command) => {
                // SAFETY: the command acts on the window running on this thread.
                unsafe {
                    #[cfg(target_os = "windows")]
                    ffi::UINative_Win32WindowCommand(*command);
                    #[cfg(any(target_os = "linux", target_os = "macos"))]
                    ffi::UINative_WindowCommand(*command);
                    #[cfg(not(any(target_os = "windows", target_os = "linux", target_os = "macos")))]
                    let _ = command;
                }
                return Ok(());
            }
            Binding::Pick { signal, filter, many, then } => {
                if self.picking.is_none()
                    // SAFETY: the filter outlives the call, which copies it.
                    && unsafe { ffi::UINative_OpenFilesBegin(filter.as_ptr(), i32::from(*many)) } == 1
                {
                    self.picking = Some((signal.clone(), then.clone()));
                }
                return Ok(());
            }
            Binding::Actions(actions) | Binding::Input(_, actions) => {
                let actions = actions.clone();
                return self.apply_actions(actions);
            }
            Binding::Click(a)
            | Binding::Check {
                action: Some(a), ..
            } => {
                let name = a.name();
                let old = self
                    .env
                    .get(name)
                    .and_then(|s| s.parse::<i32>().ok())
                    .ok_or("invalid state")?;
                (name.to_owned(), a.apply(old).to_string())
            }
        };
        self.update(name, next)?;
        if let Some((name, value)) = follow_up {
            self.update(name, value)?;
        }
        Ok(())
    }

    fn restore(&mut self, state: &State) -> Result<(), &'static str> {
        for (name, value) in &state.values {
            if self.parameters.contains(name)
                || self.env.get(name).is_none()
                || state.numbers.contains(name) != self.integers.contains(name)
                || (value.contains('\n')
                    && !self.multiline_signals().contains(name.as_str())
                    && !self.canvases.iter().any(|c| c.reads_rows(name)))
            {
                continue;
            }
            if self.integers.contains(name) {
                let n = value.parse::<i32>().map_err(|_| "invalid saved number")?;
                if self
                    .slots
                    .iter()
                    .zip(&self.controls)
                    .any(|(slot, control)| {
                        matches!(&slot.binding, Binding::Number(binding) if binding == name)
                            && !containers::is_index_bar(control.kind)
                            && !(control.minimum..=control.maximum).contains(&n)
                    })
                {
                    continue;
                }
            }
            self.update(name.clone(), value.clone())?;
        }
        Ok(())
    }

    fn apply_actions(&mut self, actions: Vec<HandlerAction>) -> Result<(), &'static str> {
        for action in actions {
            let key = match &action {
                HandlerAction::SetStr { name, .. } => name.clone(),
                _ => action.name().to_owned(),
            };
            let read = |n: &str| {
                self.env
                    .get(n)
                    .and_then(|v| v.parse::<i32>().ok())
                    .ok_or("invalid numeric assignment")
            };
            let next = match action {
                HandlerAction::SetStr { value, .. } => fill_signals(&value, &self.env),
                HandlerAction::AddAssignFrom { from, neg, .. } => {
                    let (a, b) = (read(&key)?, read(&from)?);
                    (if neg {
                        a.saturating_sub(b)
                    } else {
                        a.saturating_add(b)
                    })
                    .to_string()
                }
                _ => action.apply(read(&key)?).to_string(),
            };
            self.update(key, next)?;
        }
        Ok(())
    }

    /// Delivers the file picker's choice; true when it changed signals.
    fn poll_pick(&mut self) -> Result<bool, &'static str> {
        if let Some((signal, then)) = &self.incoming {
            if !self.accepting {
                // SAFETY: runs on the window's own thread.
                unsafe { ffi::UINative_AcceptFiles(1) };
                self.accepting = true;
            }
            let mut out = vec![0u8; 32768];
            // SAFETY: out is writable for its full length.
            if unsafe { ffi::UINative_TakeIncomingFiles(out.as_mut_ptr().cast(), out.len() as i32) } == 1 {
                let (signal, then) = (signal.clone(), then.clone());
                return self.deliver_files(signal, then, &out);
            }
        }
        if let Some(name) = &self.dragging {
            // SAFETY: only reads a number kept by this thread.
            let over = unsafe { ffi::UINative_DraggedFiles() };
            if self.env.vars.get(name).and_then(|v| v.parse().ok()) != Some(over) {
                self.update(name.clone(), over.to_string())?;
                return Ok(true);
            }
        }
        if self.picking.is_none() {
            return Ok(false);
        }
        let mut out = vec![0u8; 32768];
        // SAFETY: out is writable for its full length.
        let state = unsafe { ffi::UINative_OpenFilePoll(out.as_mut_ptr().cast(), out.len() as i32) };
        if state == 0 {
            return Ok(false);
        }
        let (signal, then) = self.picking.take().ok_or("no picker")?;
        if state != 1 {
            return Ok(false);
        }
        self.deliver_files(signal, then, &out)
    }

    /// Sets `signal` to the paths in `out` and runs what follows, as one change.
    fn deliver_files(&mut self, signal: String, then: Vec<HandlerAction>, out: &[u8]) -> Result<bool, &'static str> {
        let path = CStr::from_bytes_until_nul(out)
            .ok()
            .and_then(|c| c.to_str().ok())
            .ok_or("invalid picked path")?
            .to_owned();
        if path.is_empty() || path.contains(['\r', '\n']) {
            return Ok(false);
        }
        self.batching = true;
        let result = self.update(signal, path).and_then(|()| self.apply_actions(then));
        self.batching = false;
        self.refresh_pending = false;
        result?;
        self.refresh_composed()?;
        Ok(true)
    }

    fn update(&mut self, name: String, next: String) -> Result<(), &'static str> {
        if !self.radio_value_allowed(&name, &next) {
            return Err("not a registered radio choice");
        }
        for (&index, signal) in &self.enabled {
            if signal == &name {
                self.controls[index].value = i32::from(next == "0");
            }
        }
        self.env.vars.insert(name.clone(), next);
        if self.moving.iter().any(|layer| layer.reads(&name)) {
            self.layout_moving();
        }
        #[cfg(any(feature = "native-scene3d", feature = "webgpu"))]
        for camera in &self.cameras {
            camera.update(&name, &self.env);
        }
        for tabs in &mut self.dynamic_tabs {
            if tabs.listens_to(&name) {
                tabs.write_model(
                    &self.env,
                    &mut self.controls[tabs.index],
                    &mut self.info[tabs.index],
                );
            }
        }
        for (i, (slot, c)) in self.slots.iter_mut().zip(&mut self.controls).enumerate() {
            if matches!(&slot.binding, Binding::Number(n) if n == &name) {
                let n = self
                    .env
                    .get(&name)
                    .and_then(|s| s.parse::<i32>().ok())
                    .ok_or("invalid state")?;
                if containers::is_index_bar(c.kind) {
                    if (c.minimum..=c.maximum).contains(&n) {
                        c.value = n;
                    }
                } else {
                    c.value = if c.kind == ffi::UI_NATIVE_TOGGLE.0 as i32
                        || c.kind == ffi::UI_NATIVE_DIALOG.0 as i32
                        || c.kind == ffi::UI_NATIVE_POPUP.0 as i32
                    {
                        i32::from(n != 0)
                    } else {
                        n.clamp(c.minimum, c.maximum)
                    };
                }
            }
            match &slot.binding {
                Binding::Radio(choice) if choice.signal == name => {
                    c.value = i32::from(self.env.get(&name) == Some(choice.value.as_str()));
                }
                Binding::Progress(n, max) if n == &name => {
                    let n = self
                        .env
                        .get(n)
                        .and_then(|v| v.parse::<i32>().ok())
                        .ok_or("invalid progress")?;
                    c.value = progress_value(n as f32, *max);
                }
                Binding::Check {
                    source: Some(n), ..
                } if n == &name && c.kind != ffi::UI_NATIVE_MOUSE_AREA.0 as i32 => {
                    let n = self
                        .env
                        .get(n)
                        .and_then(|v| v.parse::<i32>().ok())
                        .ok_or("invalid checkbox")?;
                    c.value = i32::from(n != 0);
                }
                _ => (),
            }
            if let Some((condition, labels, colors)) = self.conditional.get(&i) {
                let branch = usize::from(self::condition(
                    condition,
                    &self.env,
                    self.client_width,
                    self.client_height,
                ));
                c.textColor = colors[branch];
                slot.label = Some(labels[branch]);
            }
            if self.conditional.contains_key(&i) || slot.depends_on.contains(&name) {
                let expr = slot.label.ok_or("missing label")?;
                let text = render_label(expr, &self.env);
                if c.kind != ffi::UI_NATIVE_TEXTAREA.0 as i32 && text.contains(['\n', '\r']) {
                    return Err("native labels must be single-line");
                }
                slot.text = CString::new(text).map_err(|_| "NUL in label")?;
                c.text = slot.text.as_ptr();
            }
        }
        for entry in &self.canvases {
            entry.update(&name, &self.env)?;
        }
        self.refresh_composed()
    }
}

/// Asks the running window for a poll (and so for `on_tick`) now, from any thread.
/// Without a window, or without a poll callback, it does nothing.
pub fn request_poll() {
    // SAFETY: every backend accepts the call from any thread at any time.
    unsafe { ffi::UINative_RequestPoll() }
}

/// Live signal access for native desktop hosts during `on_tick`.
pub struct SignalBridge<'a> {
    env: &'a mut Env,
    dirty: bool,
    animate: bool,
}

impl SignalBridge<'_> {
    pub fn get(&self, name: &str) -> Option<&str> {
        self.env.get(name)
    }

    pub fn get_i32(&self, name: &str) -> i32 {
        self.env
            .get(name)
            .and_then(|v| v.parse::<i32>().ok())
            .unwrap_or(0)
    }

    pub fn set(&mut self, name: &str, value: impl Into<String>) {
        let next = value.into();
        if self.env.get(name) != Some(next.as_str()) {
            self.env.vars.insert(name.to_owned(), next);
            self.dirty = true;
        }
    }

    pub fn set_i32(&mut self, name: &str, value: i32) {
        self.set(name, value.to_string());
    }

    /// How many signals there are.
    pub fn count(&self) -> usize {
        self.env.vars.len()
    }

    /// Every signal name, for hosts that save or mirror the whole state.
    pub fn names(&self) -> Vec<String> {
        self.env.vars.keys().cloned().collect()
    }

    /// Keep the 60fps composed animation timer alive for the next frame.
    pub fn keep_animating(&mut self) {
        self.animate = true;
    }
}

/// Optional callbacks for synchronous desktop hosts. A poll callback is
/// scheduled only for clients that need to watch for source changes.
#[derive(Default)]
pub struct Options<'a> {
    /// The .mui document directory. Required for local images and FontFace files.
    pub base_dir: Option<&'a Path>,
    pub seed: Option<&'a State>,
    pub hidden: bool,
    pub probe: bool,
    pub on_ready: Option<&'a mut dyn FnMut(&str)>,
    pub on_poll: Option<&'a mut dyn FnMut() -> bool>,
    pub on_tick: Option<&'a mut dyn FnMut(&mut SignalBridge<'_>)>,
}

struct Session<'a, 'b> {
    form: Form<'a>,
    options: Options<'b>,
    events: usize,
    failed: bool,
    reload: bool,
    signal_pipe: Option<signal_ipc::Pipe>,
    #[cfg(feature = "native-scene3d")]
    shadow_map_frame: Option<Rc<Cell<bool>>>,
}

impl Form<'_> {
    fn signal_bridge_request(
        &mut self,
        request: signal_ipc::Request,
    ) -> Result<(signal_ipc::Reply, bool), &'static str> {
        let name = request.signal_name();
        match request {
            signal_ipc::Request::Get { .. } | signal_ipc::Request::GetNamed { .. } => {
                let current = self
                    .env
                    .get(&name)
                    .filter(|_| self.integers.contains(&name))
                    .and_then(|v| v.parse::<i32>().ok());
                match current {
                    None => Ok((signal_ipc::Reply::Int { status: -2, value: 0 }, false)),
                    Some(v) => Ok((signal_ipc::Reply::Int { status: 0, value: v }, false)),
                }
            }
            signal_ipc::Request::Set { value, .. }
            | signal_ipc::Request::SetNamed { value, .. } => {
                let exists = self
                    .env
                    .get(&name)
                    .filter(|_| self.integers.contains(&name))
                    .and_then(|v| v.parse::<i32>().ok())
                    .is_some();
                if !exists {
                    return Ok((signal_ipc::Reply::Int { status: -2, value: 0 }, false));
                }
                if self
                    .slots
                    .iter()
                    .zip(&self.controls)
                    .any(|(slot, control)| {
                        matches!(&slot.binding, Binding::Number(n) if n == &name)
                            && !(control.minimum..=control.maximum).contains(&value)
                    })
                {
                    return Ok((signal_ipc::Reply::Int { status: -3, value: 0 }, false));
                }
                self.update(name.clone(), value.to_string())?;
                let actual = self
                    .env
                    .get(&name)
                    .and_then(|v| v.parse::<i32>().ok())
                    .ok_or("bridge signal lost after update")?;
                if actual != value {
                    return Err("bridge signal update mismatch");
                }
                Ok((signal_ipc::Reply::Int { status: 0, value: actual }, true))
            }
            signal_ipc::Request::GetStr { .. } | signal_ipc::Request::GetNamedStr { .. } => {
                let current = self
                    .env
                    .get(&name)
                    .filter(|_| !self.integers.contains(&name))
                    .map(|v| v.to_string());
                match current {
                    None => Ok((
                        signal_ipc::Reply::Str {
                            status: -2,
                            value: String::new(),
                        },
                        false,
                    )),
                    Some(v) => Ok((signal_ipc::Reply::Str { status: 0, value: v }, false)),
                }
            }
            signal_ipc::Request::SetStr { value, .. }
            | signal_ipc::Request::SetNamedStr { value, .. } => {
                let exists = self
                    .env
                    .get(&name)
                    .filter(|_| !self.integers.contains(&name))
                    .is_some();
                if !exists {
                    return Ok((
                        signal_ipc::Reply::Str {
                            status: -2,
                            value: String::new(),
                        },
                        false,
                    ));
                }
                self.update(name.clone(), value.clone())?;
                let actual = self
                    .env
                    .get(&name)
                    .map(|v| v.to_string())
                    .ok_or("bridge string signal lost after update")?;
                Ok((
                    signal_ipc::Reply::Str {
                        status: 0,
                        value: actual,
                    },
                    true,
                ))
            }
        }
    }
}

impl Session<'_, '_> {
    /// Runs the host tick; true when it changed a signal.
    fn run_tick(&mut self) -> Result<bool, &'static str> {
        self.tick(false)
    }
    /// With `held`, the frame of the animation tick is drawn now, together with the host's changes.
    fn tick(&mut self, held: bool) -> Result<bool, &'static str> {
        let Some(tick) = self.options.on_tick.as_mut() else {
            return Ok(false);
        };
        let mut bridge = SignalBridge {
            env: &mut self.form.env,
            dirty: false,
            animate: false,
        };
        tick(&mut bridge);
        let dirty = bridge.dirty;
        let animate = bridge.animate;
        if held {
            self.form.release_frame(dirty)?;
        } else if dirty {
            self.form.refresh_composed()?;
        }
        if animate && !self.form.controls.is_empty() {
            self.form.controls[0].value = 1;
        }
        Ok(dirty)
    }

    /// Win32 repaints a poll-time update only for a composed canvas; other
    /// results from a poll close the view.
    fn can_redraw(&self) -> bool {
        self.form
            .controls
            .first()
            .is_some_and(|c| c.kind == ffi::UI_NATIVE_CANVAS.0 as i32 && c.minimum == 1)
    }
}

// SAFETY for the three bridges: UINative_Run runs synchronously on the
// calling UI thread and drops the callbacks before returning. C suppresses
// reentrant notifications during programmatic state updates. No Rust panic
// may unwind through an OS message dispatcher.
unsafe extern "C" fn on_event(p: *mut c_void, index: i32, value: i32, text: *const c_char) -> i32 {
    let session = unsafe { &mut *p.cast::<Session<'_, '_>>() };
    let result = catch_unwind(AssertUnwindSafe(|| {
        let value_text = if text.is_null() {
            ""
        } else {
            unsafe { CStr::from_ptr(text) }
                .to_str()
                .map_err(|_| "invalid UTF-8 input")?
        };
        let start = std::time::Instant::now();
        let held = index == 0 && value == 10 && session.options.on_tick.is_some() && session.form.hold_frame();
        session.form.event(index as usize, value, value_text)?;
        composed::profile("event", start);
        session.tick(held)?;
        session.events += 1;
        Ok::<(), &str>(())
    }));
    match &result {
        Ok(Ok(())) => {}
        Ok(Err(e)) => eprintln!("mui-native: event {index} failed: {e}"),
        Err(_) => eprintln!("mui-native: event {index} panicked"),
    }
    session.failed |= !matches!(result, Ok(Ok(())));
    i32::from(session.failed)
}

unsafe extern "C" fn on_layout(p: *mut c_void, width: i32, height: i32) {
    let session = unsafe { &mut *p.cast::<Session<'_, '_>>() };
    if catch_unwind(AssertUnwindSafe(|| {
        session.form.layout(width, height);
        // A Win32 surface attaches, uploads the actual map and submits its
        // initial frame before layout. Never acknowledge an unsubmitted map.
        #[cfg(feature = "native-scene3d")]
        if session
            .shadow_map_frame
            .as_ref()
            .is_some_and(|frame| !frame.get())
        {
            session.failed = true;
            eprintln!("mui-native: directional shadow map was not submitted before readiness");
            return;
        }
        // Ready first: a hidden window may get no later tick to see what the host set up.
        if let Some(ready) = session.options.on_ready.take() {
            ready(compiled_backend());
        }
        let _ = session.run_tick();
        if let Some(pipe) = &mut session.signal_pipe {
            if pipe.ready(compiled_backend()).is_err() {
                session.failed = true;
            }
        }
    }))
    .is_err()
    {
        session.failed = true;
    }
}

unsafe extern "C" fn on_poll(p: *mut c_void) -> i32 {
    let session = unsafe { &mut *p.cast::<Session<'_, '_>>() };
    let mut redraw = false;
    let mut signal_redraw = false;
    if catch_unwind(AssertUnwindSafe(|| {
        if let Some(poll) = &mut session.options.on_poll {
            session.reload = poll();
        }
        if !session.reload && matches!(session.form.poll_pick(), Ok(true)) {
            redraw = session.can_redraw();
        }
        if !session.reload && composed::take_desktop_change() && session.can_redraw() {
            redraw |= session.form.refresh_composed().is_ok();
        }
        if !session.reload {
            // Background work (sidecars, timers) reaches signals between input events.
            redraw |= matches!(session.run_tick(), Ok(true)) && session.can_redraw();
        }
        if !session.reload {
            redraw |= matches!(session.form.poll_videos(), Ok(true)) && session.can_redraw();
        }
        if !session.reload {
            if let Some(pipe) = &mut session.signal_pipe {
                match pipe.request() {
                    Ok(Some(req)) => {
                        let seq = req.seq();
                        let (reply, did_redraw) = match session.form.signal_bridge_request(req) {
                            Ok(r) => r,
                            Err(_) => {
                                session.failed = true;
                                (signal_ipc::Reply::Int { status: -1, value: 0 }, false)
                            }
                        };
                        if pipe.reply(seq, reply).is_err() {
                            session.failed = true;
                        }
                        signal_redraw = did_redraw;
                    }
                    Ok(None) => {}
                    Err(_) => {
                        session.failed = true;
                    }
                }
            }
        }
    }))
    .is_err()
    {
        session.failed = true;
    }
    if session.failed || session.reload {
        1
    } else if signal_redraw {
        ffi::UI_NATIVE_SIGNAL_REDRAW.0 as i32
    } else if redraw {
        ffi::UI_NATIVE_CANVAS_REDRAW.0 as i32
    } else {
        0
    }
}

/// Validate an in-memory form without allowing filesystem resources.
pub fn preflight(doc: &Document, cfg: &WindowConfig) -> Result<(), String> {
    Form::prepare(doc, cfg).map(|_| ())
}

/// Check document structure and local image metadata without creating any
/// windows. Use check_reload on the UI thread before a live preview remount.
pub fn preflight_in(
    doc: &Document,
    cfg: &WindowConfig,
    base_dir: Option<&Path>,
) -> Result<(), String> {
    Form::prepare_in(doc, cfg, base_dir).map(|_| ())
}

/// Decode proposed resources before a hot reload releases the previous form.
/// In auto mode, structurally unsupported trees may still pass through to SDL.
/// Files can still change between this check and mount; this is not a lock.
///
/// # Safety
/// Only call on the main UI thread, e.g. from a synchronous on_poll callback.
pub unsafe fn check_reload(
    doc: &Document,
    cfg: &WindowConfig,
    base_dir: Option<&Path>,
    allow_sdl: bool,
) -> Result<(), String> {
    let mut form = match Form::structure(doc, cfg, base_dir) {
        Ok(f) => f,
        Err(_) if allow_sdl => return Ok(()),
        Err(reason) => return Err(reason),
    };
    form.assets.load(&mut form.controls)?;
    if form.assets.fonts.is_empty()
        && !form
            .controls
            .iter()
            .any(|c| !c.assetPath.is_null() || !c.fontFamily.is_null())
    {
        return Ok(());
    }
    let view = form.view(cfg);
    let canvases = form.canvas_bindings();
    #[cfg(feature = "native-scene3d")]
    if let Some(scene) = form.scene.as_mut() {
        return if scene.check_assets(&view, &form.info, canvases.as_deref()) == 1 {
            Ok(())
        } else {
            Err("cannot decode the proposed native scene form assets".into())
        };
    }
    // SAFETY: caller provides the UI thread. All borrowed allocations stay
    // live; this synchronous operation does not dispatch view callbacks.
    let valid = unsafe {
        if let Some(canvases) = canvases.as_ref() {
            ffi::UINative_CheckCanvasTreeAssets(&view, form.info.as_ptr(), canvases.as_ptr())
        } else if form.has_tree {
            ffi::UINative_CheckTreeAssets(&view, form.info.as_ptr())
        } else {
            ffi::UINative_CheckAssets(&view)
        }
    };
    if valid != 1 {
        return Err("cannot decode the proposed images or fonts".into());
    }
    Ok(())
}

/// Run an eligible form without opening an SDL window. Native presentation
/// is conservative: unsupported scenes, SDL-owned canvases, styles and behavior return
/// an explicit reason, never a partially functional approximation.
///
/// # Safety
/// Call exclusively on the application's main UI thread. Do not run any
/// other UINative_Run session concurrently, including through the raw C API.
/// Neither callback may pump UI events or enter a nested event loop.
pub unsafe fn try_run(
    doc: &Document,
    cfg: &WindowConfig,
    options: Options<'_>,
) -> Result<Outcome, String> {
    unsafe { try_run_inner(doc, cfg, options, None, false) }
}

/// Like [`try_run`], for hosts that switch to per-pixel alpha with UpdateLayeredWindow.
/// On Windows, the swap chain lives in a child surface that is removed as soon as the window
/// gets `WS_EX_LAYERED`, leaving the composed canvas printable. Other platforms use their
/// ordinary presentation path.
///
/// # Safety
/// The same main-thread and callback requirements as [`try_run`] apply.
pub unsafe fn try_run_layered(
    doc: &Document,
    cfg: &WindowConfig,
    options: Options<'_>,
) -> Result<Outcome, String> {
    unsafe { try_run_inner(doc, cfg, options, None, true) }
}

/// Dedicated IPC-enabled native renderer. Requests are handled on the OS UI
/// thread and ACKs report the real form signal; there is no SDL fallback.
/// # Safety
/// Same requirements as try_run. Stdout is used by the protocol.
pub unsafe fn try_run_signal_bridge(
    doc: &Document,
    cfg: &WindowConfig,
    options: Options<'_>,
) -> Result<Outcome, String> {
    if options.probe || options.on_poll.is_some() || options.on_tick.is_some() {
        return Err("signal bridge requires an ordinary native renderer session".into());
    }
    unsafe { try_run_inner(doc, cfg, options, Some(signal_ipc::Pipe::open()), false) }
}

unsafe fn try_run_inner(
    doc: &Document,
    cfg: &WindowConfig,
    options: Options<'_>,
    signal_pipe: Option<signal_ipc::Pipe>,
    layered: bool,
) -> Result<Outcome, String> {
    let backend = compiled_backend();
    if backend == "none" {
        return Ok(Outcome::Unsupported("native host not built".into()));
    }
    let mut form = match Form::prepare_in(doc, cfg, options.base_dir) {
        Ok(form) => form,
        Err(reason) => return Ok(Outcome::Unsupported(reason)),
    };
    if form
        .controls
        .iter()
        .any(|c| c.kind == ffi::UI_NATIVE_WEBVIEW.0 as i32)
        && unsafe { ffi::UINative_WebViewAvailable() } != 1
    {
        return Ok(Outcome::Unsupported(
            "optional native WebView is not available".into(),
        ));
    }
    if let Some(seed) = options.seed {
        form.restore(seed)?;
    }
    #[cfg(feature = "native-scene3d")]
    for entry in &form.canvases {
        if let Err(reason) = entry.prepare_overlay(&form.controls, options.probe) {
            return Ok(Outcome::Unsupported(reason));
        }
    }
    report_native_painter(cfg, backend);
    let title = CString::new(cfg.title.as_str()).map_err(|_| "NUL in title")?;
    let mut flags = 0;
    if cfg!(windows) && layered {
        flags |= ffi::UI_NATIVE_HOST_COMPOSITED.0 as i32;
    }
    if options.hidden {
        flags |= ffi::UI_NATIVE_HIDDEN.0 as i32;
    }
    if options.probe {
        flags |= ffi::UI_NATIVE_PROBE.0 as i32;
    }
    if form.dark {
        flags |= ffi::UI_NATIVE_DARK.0 as i32;
    }
    let probe_button = options.probe
        && form
            .controls
            .iter()
            .any(|c| c.kind == ffi::UI_NATIVE_BUTTON.0 as i32 && c.value == 0);
    #[cfg(feature = "native-scene3d")]
    let shadow_map_frame = form
        .scene
        .as_ref()
        .and_then(scene::Scene::shadow_map_readiness);
    let mut session = Session {
        #[cfg(feature = "native-scene3d")]
        shadow_map_frame,
        form,
        options,
        events: 0,
        failed: false,
        reload: false,
        signal_pipe,
    };
    let mut view = session.form.view(cfg);
    view.title = title.as_ptr();
    view.flags = flags;
    view.userData = (&mut session as *mut Session<'_, '_>).cast();
    view.onEvent = Some(on_event);
    view.onLayout = Some(on_layout);
    // A glass window on X11 repaints when the desktop behind it changes.
    let desktop_glass = cfg!(all(target_os = "linux", feature = "desktop-glass"));
    if session.options.on_poll.is_some() || session.signal_pipe.is_some() || desktop_glass || session.form.has_videos() {
        view.onPoll = Some(on_poll);
    }
    // SAFETY: every pointer refers to a stable allocation or a local kept
    // alive until this synchronous call exits. No callback resizes controls.
    #[cfg(feature = "native-scene3d")]
    let mut scene = session.form.scene.take();
    let canvases = session.form.canvas_bindings();
    let run_controls = |has_tree: bool, info: *const ffi::UINativeContainerInfo| unsafe {
        if let Some(canvases) = canvases.as_ref() {
            ffi::UINative_RunCanvasTree(&view, info, canvases.as_ptr())
        } else if has_tree {
            ffi::UINative_RunTree(&view, info)
        } else {
            ffi::UINative_Run(&view)
        }
    };
    // Scope Win32 creation options to this synchronous call. Clear even if
    // native asset validation prevents the platform from creating a window.
    #[cfg(target_os = "windows")]
    unsafe {
        ffi::UINative_Win32WindowOptions(
            i32::from(cfg.wants_custom_titlebar()),
            cfg.max_width,
            cfg.max_height,
        );
        ffi::UINative_Win32ContentZoom((cfg.max_zoom * 100.).round().clamp(0., 400.) as i32);
    }
    #[cfg(any(target_os = "linux", target_os = "macos"))]
    unsafe {
        ffi::UINative_WindowOptions(
            i32::from(cfg.wants_custom_titlebar()),
            cfg.max_width,
            cfg.max_height,
        );
    }
    #[cfg(feature = "native-scene3d")]
    let result = if let Some(renderer) = scene.as_mut() {
        renderer.run(
            &view,
            &session.form.info,
            canvases.as_deref(),
            session.options.probe,
        )
    } else {
        run_controls(session.form.has_tree, session.form.info.as_ptr())
    };
    #[cfg(not(feature = "native-scene3d"))]
    let result = run_controls(session.form.has_tree, session.form.info.as_ptr());
    #[cfg(all(target_os = "linux", feature = "desktop-glass"))]
    if desktop_glass {
        desktop_glass::stop();
    }
    #[cfg(target_os = "windows")]
    unsafe {
        ffi::UINative_Win32WindowOptions(0, 0, 0);
        ffi::UINative_Win32ContentZoom(0);
    }
    #[cfg(any(target_os = "linux", target_os = "macos"))]
    unsafe {
        ffi::UINative_WindowOptions(0, 0, 0);
    }
    #[cfg(feature = "native-scene3d")]
    if let Some(renderer) = scene {
        if let Some(reason) = renderer.error {
            let message = format!("native Scene3D: {reason}");
            return if result == ffi::UI_NATIVE_UNAVAILABLE.0 as i32 {
                Ok(Outcome::Unsupported(message))
            } else {
                Err(message)
            };
        }
        if session.options.probe && result == ffi::UI_NATIVE_COMPLETE.0 as i32 {
            if renderer.submitted == 0 {
                return Err("native Scene3D probe: no frame submitted".into());
            }
            eprintln!("native Scene3D: submitted={}", renderer.submitted);
        }
    }
    if session.failed {
        return Err("native callback failed".into());
    }
    if result == ffi::UI_NATIVE_UNAVAILABLE.0 as i32 {
        return Ok(Outcome::Unsupported(format!(
            "{backend} cannot open this form (check the display, control sizes, images and font families)"
        )));
    }
    if result != ffi::UI_NATIVE_COMPLETE.0 as i32 {
        return Err(format!("{backend} native window failed ({result})"));
    }
    if session.options.probe {
        if session.events != usize::from(probe_button) {
            return Err(format!(
                "native probe: unexpected event count {}",
                session.events
            ));
        }
    }
    if session.reload {
        return Ok(Outcome::Reload(State {
            values: session.form.env.vars.into_map(),
            numbers: session.form.integers,
        }));
    }
    Ok(Outcome::Closed {
        backend: backend.to_owned(),
        events: session.events,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    const SOURCE: &str = include_str!("../../../mui/examples/native_controls.mui");

    #[test]
    fn desktop_renderer_hints_keep_native_controls_and_validate_limits() {
        let doc = mui_syntax::parse(SOURCE);
        let mut cfg = crate::window_config(&doc, "Studio");
        cfg.renderer = Some("software".into());
        cfg.renderer_windows = Some("direct3d12".into());
        cfg.msaa = Some(2);
        cfg.aa = Some("coverage".into());
        cfg.render_quality = Some("high".into());
        cfg.taa_blend = Some(0.8);
        preflight(&doc, &cfg).unwrap();
        cfg.msaa = Some(3);
        assert!(preflight(&doc, &cfg).unwrap_err().contains("MSAA"));
        cfg.msaa = None;
        cfg.max_width = cfg.width - 1;
        assert!(preflight(&doc, &cfg).unwrap_err().contains("largura"));
        cfg.max_width = cfg.width + 120;
        cfg.max_height = cfg.height + 120;
        cfg.titlebar = Some("custom".into());
        assert_eq!(preflight(&doc, &cfg).is_ok(), cfg!(target_os = "windows"));
    }

    #[test]
    fn native_web_form_keeps_edits_and_button_state_across_actions() {
        let source = include_str!("../../../mui/examples/native_webgpu.mui");
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "Studio");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(
            form.controls[1].imageFit,
            ffi::UI_NATIVE_FILL_DIAGONAL.0 as i32
        );
        assert_eq!(form.controls[2].value, ffi::UI_NATIVE_TEXT_CENTER.0 as i32);
        assert_eq!(form.controls[10].value, 5);
        assert!(!form.controls[4].assetPath.is_null());
        form.event(4, 0, "Azul").unwrap();
        form.event(4, 1, "").unwrap();
        assert_eq!(form.env.get("name"), Some("Azul"));
        assert_eq!(form.env.get("submitted"), Some("1"));
        form.event(8, 0, "").unwrap();
        assert_eq!(form.controls[9].value, 1);
        form.event(9, 1, "").unwrap();
        assert_eq!(form.env.get("saved"), Some("0"));
        form.event(8, 1, "").unwrap();
        form.event(9, 1, "").unwrap();
        assert_eq!(form.env.get("saved"), Some("1"));
        form.layout(640, 600);
        assert_eq!(form.controls[1].width, 592);
    }

    #[test]
    fn native_save_preserves_editor_and_password_is_opt_in() {
        let src = include_str!("../../../mui/examples/native_textarea.mui")
            .replace("wrap: word", "wrap: word, onSave: { opened += 1 }");
        let doc = mui_syntax::parse(&src);
        let mut form = Form::prepare(&doc, &crate::window_config(&doc, "Scratchpad")).unwrap();
        form.event(1, 0, "first\nsecond").unwrap();
        form.event(1, 1, "").unwrap();
        assert_eq!(form.env.get("notes"), Some("first\nsecond"));
        assert_eq!(form.env.get("opened"), Some("1"));
        let doc = mui_syntax::parse(&SOURCE.replace("value: name", "password: true, value: name"));
        let form = Form::prepare(&doc, &crate::window_config(&doc, "Studio")).unwrap();
        assert_eq!(form.controls[2].value, 1);
    }

    #[cfg(feature = "native-scene3d")]
    #[test]
    fn scene_and_caption_share_one_canvas() {
        let source = include_str!("../../../mui/examples/native_scene_overlay.mui");
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "OrbitCamera");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.canvases.len(), 1);
        assert!(form.scene.is_none());
        form.event(3, 1, "").unwrap();
        assert_eq!(form.slots[1].text.to_str().unwrap(), "Orbit / 35°");
        for invalid in [
            source.replace("topLeading", "center"),
            source.replace("size: 17", "weight: bold"),
            source.replace("ZStack(height: 240", "ZStack(height: 180"),
        ] {
            assert!(Form::prepare(&mui_syntax::parse(&invalid), &cfg).is_err());
        }
    }

    #[test]
    fn native_field_aliases_and_explicit_divider_match_the_shared_route() {
        let source = include_str!("../../../mui/examples/native_aliases.mui");
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "SceneMetadata");
        let form = Form::prepare(&doc, &cfg).expect("valid native field aliases and divider");
        assert_eq!(form.controls[1].kind, ffi::UI_NATIVE_INPUT.0 as i32);
        assert_eq!(form.controls[2].kind, ffi::UI_NATIVE_RECTANGLE.0 as i32);
        assert_eq!(form.controls[2].height, 2);
        assert_eq!(form.controls[2].textColor, 0xff64748b);
        assert_eq!(form.controls[3].kind, ffi::UI_NATIVE_INPUT.0 as i32);
    }

    #[test]
    fn authored_rectangles_precede_glass_in_the_native_zstack() {
        let source = include_str!("../../../mui/examples/native_material_backdrop.mui");
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "MaterialBackdrop");
        let form = Form::prepare(&doc, &cfg).expect("valid Rectangle + Glass overlay");
        assert_eq!(form.controls[2].kind, ffi::UI_NATIVE_RECTANGLE.0 as i32);
        assert_eq!(
            form.controls[6].kind,
            ffi::UI_NATIVE_MATERIAL_REGION.0 as i32
        );
        assert!(form.controls[6].x > form.controls[2].x);
        let invalid = source.replace(
            "Rectangle(width: 112, height: 96, radius: 14, fill: #4165a2)",
            r#"Text("Not a backdrop")"#,
        );
        let doc = mui_syntax::parse(&invalid);
        assert!(Form::prepare(&doc, &cfg).is_err());
    }

    #[test]
    fn regional_materials_mount_as_independent_native_leaves() {
        let source = include_str!("../../../mui/examples/native_material_regions.mui");
        // The default effect now animates. Verify both the animated path and
        // the original portable method with independent platform regions.
        let animated = mui_syntax::parse(source);
        let live = Form::prepare(&animated, &crate::window_config(&animated, "Live")).unwrap();
        assert!(live.composed.is_some());
        assert_eq!(live.controls[0].value, 1);
        let legacy = source.replace("effect: \"liquid-metal\"", "method: \"liquid-metal\"");
        let source = legacy.as_str();
        let doc = mui_syntax::parse(source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "MaterialRegions");
        let mut form = Form::prepare(&doc, &cfg).expect("region fixture must preflight");
        assert_eq!(form.controls.len(), 10);
        for (i, slot) in form.controls[2..6].iter().enumerate() {
            assert_eq!(slot.kind, ffi::UI_NATIVE_MATERIAL_REGION.0 as i32);
            assert_eq!(slot.imageFit, i as i32);
            assert_eq!(slot.bold, 1);
        }
        assert_eq!(
            form.controls[7].kind,
            ffi::UI_NATIVE_MATERIAL_REGION.0 as i32
        );
        assert_ne!(form.controls[7].value, form.controls[8].value);
        form.event(9, 1, "").unwrap();
        assert_eq!(form.slots[9].text.to_str().unwrap(), "Takes: 1");
        for invalid in [
            source.replace(r#"metalPreset: "chrome""#, r#"metalPreset: "aluminum""#),
            source.replace("pointerLight: true", "pointerLight: 42"),
            source.replace("refraction: 1", "refraction: 3"),
            source.replace(r#"effect: "liquid""#, r#"effect: "acrylic""#),
        ] {
            let invalid = mui_syntax::parse(&invalid);
            assert!(Form::prepare(&invalid, &cfg).is_err());
        }
    }

    #[test]
    fn switch_preserves_one_way_state_and_explicit_actions() {
        let src = include_str!("../../../mui/examples/native_switch.mui");
        let doc = mui_syntax::parse(src);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Switches");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls[1].kind, ffi::UI_NATIVE_TOGGLE.0 as i32);
        assert_eq!(form.controls[1].value, 0);
        form.event(1, 1, "").unwrap();
        assert_eq!(form.env.get("changes"), Some("1"));
        assert_eq!(form.env.get("enabled"), Some("0"));
        form.event(2, 1, "").unwrap();
        assert_eq!(form.controls[1].value, 1);
        for prop in [
            "checked: true, value: enabled",
            "isOn: enabled",
            "value: missing",
            "onColor: #ff0000",
            "checked: enabled",
        ] {
            let invalid = mui_syntax::parse(&src.replace("value: enabled", prop));
            assert!(Form::prepare(&invalid, &cfg).is_err(), "{prop}");
        }
    }

    #[test]
    fn checkbox_and_progress_preserve_events_and_fail_closed() {
        let src = include_str!("../../../mui/examples/native_progress.mui");
        let doc = mui_syntax::parse(src);
        let cfg = crate::window_config(&doc, "ExportQueue");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls[2].value, 2500);
        assert_eq!(form.controls[3].kind, ffi::UI_NATIVE_CHECKBOX.0 as i32);
        assert!(form.event(2, 12, "").is_err());
        form.event(3, 1, "").unwrap();
        assert_eq!(form.controls[2].value, 5000);
        assert_eq!(form.slots[1].text.to_str().unwrap(), "Progress: 50%");
        form.event(4, 1, "").unwrap();
        assert_eq!(form.controls[2].value, 7500);
        form.update("progress".into(), "-5".into()).unwrap();
        assert_eq!(form.controls[2].value, 0);
        form.update("progress".into(), "125".into()).unwrap();
        assert_eq!(form.controls[2].value, 10000);
        for (before, after) in [
            ("max: 100", "max: 0"),
            ("max: 100", "max: 100, indeterminate: true"),
            ("checked: false", "checked: false, checkColor: #ffffff"),
            ("checked: false", "checked: 1"),
        ] {
            let incompatible = mui_syntax::parse(&src.replace(before, after));
            assert!(Form::prepare(&incompatible, &cfg).is_err(), "{after}");
        }
    }

    #[test]
    fn form_uses_existing_signal_and_text_rules_without_sdl() {
        let doc = mui_syntax::parse(SOURCE);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Studio");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls.len(), 9);
        assert_eq!(form.slots[3].text.to_str().unwrap(), "Exposure: 68 %");
        form.event(4, 43, "").unwrap();
        assert_eq!(form.slots[3].text.to_str().unwrap(), "Exposure: 43 %");
        form.event(2, 0, "Árvore").unwrap();
        form.event(6, 0, "").unwrap();
        form.event(7, 1, "").unwrap();
        assert_eq!(form.slots[8].text.to_str().unwrap(), "Árvore / Takes: 1");
        assert_eq!(form.env.get("snap"), Some("0"));
        form.layout(610, cfg.height);
        assert_eq!(form.controls[0].width, 558);
        assert!(form
            .controls
            .iter()
            .all(|c| c.x >= 0 && c.y + c.height <= cfg.height));
    }

    #[test]
    fn textarea_binds_multiline_state_and_mirrors_edits() {
        let src = include_str!("../../../mui/examples/native_textarea.mui");
        let doc = mui_syntax::parse(src);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Scratchpad");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.slots[1].text.to_str().unwrap(), "Project notes\nCafé");
        assert_eq!(form.controls[1].value, 0);
        assert_eq!(form.controls[3].value, 1);
        form.event(1, 0, "linha 1\nlinha 2 🚀").unwrap();
        assert_eq!(form.env.get("notes"), Some("linha 1\nlinha 2 🚀"));
        assert_eq!(form.slots[3].text.to_str().unwrap(), "linha 1\nlinha 2 🚀");

        for replacement in [
            "TextField(value: notes, onChange: { |v| notes = v })",
            "Text(\"${notes}\")",
            "TextArea(value: notes, onChange: { |v| notes = v }, lineNumbers: true)",
        ] {
            let source = src.replace("Text(\"Unwrapped preview\")", replacement);
            let doc = mui_syntax::parse(&source);
            assert!(doc.errors.is_empty(), "{:?}", doc.errors);
            assert!(Form::prepare(&doc, &crate::window_config(&doc, "Scratchpad")).is_err());
        }
    }

    #[test]
    fn native_gesture_routes_only_authored_actions_and_pointer_payload() {
        let src = include_str!("../../../mui/examples/native_gestures.mui");
        let doc = mui_syntax::parse(src);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let mut model = Form::prepare(&doc, &crate::window_config(&doc, "PointerLab")).unwrap();
        model.event(2, 1, "48,115,0,0,0").unwrap();
        assert_eq!(model.slots[3].text.to_bytes(), b"Taps: 1 at 48, 115");
        model.event(5, 5, "110,285,62,-13,0").unwrap();
        model.event(5, 6, "110,285,62,-13,0").unwrap();
        assert_eq!(model.slots[6].text.to_bytes(), b"Drags: 1; delta 62, -13");
        assert!(model.event(5, 6, "bad payload").is_err());
        assert!(model.event(5, 2, "110,285,62,-13,0").is_err());
    }

    #[test]
    fn file_drop_signal_preserves_unicode_path_without_loading_the_file() {
        let src = include_str!("../../../mui/examples/native_file_drop.mui");
        let doc = mui_syntax::parse(src);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let mut form = Form::prepare(&doc, &crate::window_config(&doc, "ImportPreview")).unwrap();
        let path = "/nonexistent/Café 01.png";
        assert_eq!(
            form.slots[1].text.to_bytes(),
            b"Drop local files here to show their paths"
        );
        form.event(1, 1, path).unwrap();
        assert_eq!(form.env.get("recent"), Some(path));
        assert_eq!(
            form.slots[2].text.to_str().unwrap(),
            format!("Last path: {path}")
        );
        assert!(form.event(1, 0, path).is_err());
    }

    #[test]
    fn webview_accepts_literal_web_urls_without_contacting_them_during_preflight() {
        let src = include_str!("../../../mui/examples/native_webview.mui");
        for (url, valid) in [
            ("about:blank", true),
            ("https://example.test/news?lang=pt", true),
            ("http://127.0.0.1:3000/", true),
            ("file:///etc/passwd", false),
            ("javascript:alert(1)", false),
            ("https://user:pass@example.test", false),
            ("https:///relative", false),
        ] {
            let document = src.replace("about:blank", url);
            let doc = mui_syntax::parse(&document);
            let cfg = crate::window_config(&doc, "BrowserPreview");
            let result = Form::prepare(&doc, &cfg);
            assert_eq!(result.is_ok(), valid, "URL policy {url}");
            if let Ok(form) = result {
                assert_eq!(form.controls[1].kind, ffi::UI_NATIVE_WEBVIEW.0 as i32);
                assert_eq!(form.slots[1].text.to_str().unwrap(), url);
            }
        }
    }

    #[test]
    fn shared_entry_defaults_and_reactive_counter() {
        let hello = mui_syntax::parse(include_str!("../../../mui/examples/hello.mui"));
        let hello_form = Form::prepare(&hello, &crate::window_config(&hello, "Hello")).unwrap();
        assert_eq!(hello_form.slots[0].text.to_str().unwrap(), "Hello, world!");
        let counter = mui_syntax::parse(include_str!("../../../mui/examples/counter.mui"));
        let mut form = Form::prepare(&counter, &crate::window_config(&counter, "Counter")).unwrap();
        for _ in 0..11 {
            form.event(3, 1, "").unwrap();
        }
        assert_eq!(form.slots[1].text.to_str().unwrap(), "Count: 11");
        assert_eq!(form.slots[5].text.to_str().unwrap(), "That's a lot!");
        form.event(2, 1, "").unwrap();
        assert_eq!(form.slots[5].text.to_str().unwrap(), "Keep going...");
    }

    #[test]
    fn free_stage_preserves_coordinates_and_bounds() {
        let source = include_str!("../../../mui/examples/metal_optics.mui");
        // The default effect now animates. Verify both the animated path and
        // the original portable method with independent platform regions.
        let animated = mui_syntax::parse(source);
        let live = Form::prepare(&animated, &crate::window_config(&animated, "Live")).unwrap();
        assert!(live.composed.is_some());
        assert_eq!(live.controls[0].value, 1);
        let legacy = source.replace("effect: \"liquid-metal\"", "method: \"liquid-metal\"");
        let source = legacy.as_str();
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "ChromeOptics");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        form.layout(800, 480);
        let sample = form
            .controls
            .iter()
            .find(|c| c.kind == ffi::UI_NATIVE_MATERIAL_REGION.0 as i32)
            .unwrap();
        assert_eq!(
            (sample.x, sample.y, sample.width, sample.height),
            (32, 58, 260, 160)
        );
        let too_wide = mui_syntax::parse(&source.replace("width: 260", "width: 700"));
        assert!(Form::prepare(&too_wide, &cfg).is_err());
    }

    #[test]
    fn ordered_button_writes_and_vertical_divider() {
        let doc = mui_syntax::parse(
            r##"view Chain() {
            mut label = signal("waiting")
            mut n = signal(0)
            mut step = signal(2)
            VStack() {
              HStack() { Text("${label}") Divider() Button("Add",onClick: { step += 1; n += step; label = "ok"}) }
              Slider(min: -20, max: 20, bind: n)
            }
        }"##,
        );
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let mut form = Form::prepare(&doc, &crate::window_config(&doc, "Chain")).unwrap();
        assert_eq!(form.controls[1].width, 1);
        assert_eq!(form.controls[1].height, form.controls[2].height);
        form.event(2, 1, "").unwrap();
        assert_eq!(form.controls[3].value, 3);
        assert_eq!(form.slots[0].text.to_str().unwrap(), "ok");
    }

    #[test]
    fn unsupported_document_never_partially_mounts() {
        let nul = SOURCE.replace("Scene settings", "Scene settings\0");
        assert!(crate::validate_source(&nul).unwrap_err().contains("NUL"));
        assert!(crate::validate_source(SOURCE).is_ok());
        let shadow = mui_syntax::parse(&format!("{SOURCE}\nview VStack() {{ Text(\"custom\") }}"));
        assert!(Form::prepare(&shadow, &crate::window_config(&shadow, "Studio")).is_err());
        for (before, after) in [
            ("height: 36)", "height: 36, color: #667788)"),
            ("TextField(", "TextField(autofocus: true, "),
            ("name = v", "name = v; refresh()"),
            ("takes += 1", "takes += 1; refresh()"),
            ("bind: exposure", "bind: missing"),
            ("Glasshouse", "Glasshouse\nStudio"),
            ("height: 36", "height: 1"),
            ("height: 36", "height: 36, width: 120"),
            (
                "entry: Studio",
                "renderer: \"unknown-device\"\n entry: Studio",
            ),
            ("Toggle(", "Canvas("),
            ("alignment: stretch", "alignment: center"),
            ("height: 444", "height: 240"),
        ] {
            let doc = mui_syntax::parse(&SOURCE.replace(before, after));
            assert!(
                Form::prepare(&doc, &crate::window_config(&doc, "Studio")).is_err(),
                "{before} -> {after}"
            );
        }
    }

    #[test]
    fn asset_sources_are_literal_local_and_bounded() {
        let base = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mui/examples");
        const STUDIO: &str = include_str!("../../../mui/examples/native_studio.mui");
        let doc = mui_syntax::parse(STUDIO);
        let cfg = crate::window_config(&doc, "Studio");
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        assert!(preflight(&doc, &cfg).is_err());
        for (before, after) in [
            (
                "assets/native-studio/Orbitron-Medium.ttf",
                "../malformed.ttf",
            ),
            (
                "assets/native-studio/Orbitron-Medium.ttf",
                "https://example.invalid/font.ttf",
            ),
            ("assets/native-studio/orbit.png", "../picture.png"),
            (
                "assets/native-studio/orbit.png",
                "https://example.invalid/picture.png",
            ),
            (
                "assets/native-studio/orbit.png",
                "assets/native-studio/Orbitron-Medium.ttf",
            ),
            (
                "assets/native-studio/orbit.png",
                "assets/native-studio/${scene}.png",
            ),
            ("fillMode: fit", "fillMode: tile"),
            ("#9cb0c7", "#9cb0c780"),
            ("font: \"Studio\"", "font: scene"),
        ] {
            let src = STUDIO.replace(before, after);
            assert_ne!(src, STUDIO);
            let invalid = mui_syntax::parse(&src);
            assert!(
                preflight_in(&invalid, &cfg, Some(&base)).is_err(),
                "{before} -> {after}"
            );
        }
        if compiled_backend() != "none" {
            let mut form = Form::prepare_in(&doc, &cfg, Some(&base)).unwrap();
            assert_eq!(form.assets.fonts.len(), 1);
            assert_eq!(form.controls[0].textColor, 0xff9cb0c7);
            assert_eq!(form.controls[2].fontSize, 39);
            assert_eq!(form.controls[4].kind, ffi::UI_NATIVE_IMAGE.0 as i32);
            assert_eq!(
                form.controls[4].imageFit,
                ffi::UI_NATIVE_FIT_CONTAIN.0 as i32
            );
            form.layout(640, cfg.height);
            assert_eq!(form.controls[4].width, 640 - 56);
            form.event(11, 1, "").unwrap();
            assert_eq!(form.slots[10].text.to_str().unwrap(), "TAKES / 1");
        }
    }

    #[test]
    fn nested_form_keeps_row_anchors_and_shared_bindings() {
        const SOURCE: &str = include_str!("../../../mui/examples/native_rows.mui");
        let doc = mui_syntax::parse(SOURCE);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Publish");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls.len(), 6);
        assert_eq!(form.controls[3].x, 24);
        assert_eq!(form.controls[3].y, form.controls[4].y + 7);
        assert_eq!(form.controls[4].x, 468 - 24 - 120);
        form.layout(608, cfg.height);
        assert_eq!(form.controls[2].width, 560);
        assert_eq!(form.controls[4].x, 608 - 24 - 120);
        assert_eq!(form.controls[4].width, 120);
        form.event(2, 0, "Leiria").unwrap();
        form.event(4, 1, "").unwrap();
        assert_eq!(form.slots[5].text.to_str().unwrap(), "Leiria / revision 1");
        let auto = mui_syntax::parse(&SOURCE.replace("width: 112, ", ""));
        let auto = Form::prepare(&auto, &cfg).unwrap();
        assert!(auto.controls[3].x + auto.controls[3].width < auto.controls[4].x);
        for (before, after) in [
            ("width: 112, ", "width: 0, "),
            ("width: 120", "width: 420"),
            ("Spacer(minLength: 12)", "Spacer() Spacer()"),
            ("alignment: center", "alignment: stretch"),
        ] {
            let bad = mui_syntax::parse(&SOURCE.replace(before, after));
            assert!(Form::prepare(&bad, &cfg).is_err(), "{before} -> {after}");
        }
    }

    #[test]
    fn root_flex_preserves_top_bottom_and_trailing_frames_on_both_axes() {
        let doc = mui_syntax::parse(include_str!("../../../mui/examples/native_anchors.mui"));
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Anchors");
        let mut form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls.len(), 4);
        assert_eq!(form.controls[0].y, 12);
        assert_eq!(form.controls[1].y, form.controls[2].y + 12);
        assert_eq!(
            form.controls[3].y + form.controls[3].height,
            cfg.height - 12
        );
        for (width, height) in [(320, 210), (497, 321), (801, 585), (440, 235)] {
            form.layout(width, height);
            assert_eq!((form.controls[0].x, form.controls[0].y), (12, 12));
            assert_eq!(form.controls[0].width, width - 24);
            assert_eq!(form.controls[2].x + form.controls[2].width, width - 12);
            assert_eq!(form.controls[2].height, 36);
            assert_eq!(form.controls[3].width, width - 24);
            assert_eq!(form.controls[3].y + form.controls[3].height, height - 12);
        }
        let source = include_str!("../../../mui/examples/native_anchors.mui");
        for replacement in [
            "Spacer()\n    Spacer(minLength: 13)",
            "VStack(alignment: stretch) { Spacer(minLength: 13) }",
        ] {
            let bad = mui_syntax::parse(&source.replace("Spacer(minLength: 13)", replacement));
            assert!(Form::prepare(&bad, &cfg).is_err());
        }
    }

    #[test]
    fn large_font_defaults_reserve_space_without_changing_explicit_heights() {
        let source = include_str!("../../../mui/examples/native_anchors.mui")
            .replace("size: 15, height: 24)", "fontSize: 32, weight: bold)")
            .replace(
                "Button(\"Bottom ${revisions}\", height: 36,",
                "Button(\"Bottom ${revisions}\", fontSize: 40,",
            );
        let doc = mui_syntax::parse(&source);
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let cfg = crate::window_config(&doc, "Anchors");
        let form = Form::prepare(&doc, &cfg).unwrap();
        assert_eq!(form.controls[0].fontSize, 32);
        assert_eq!(form.controls[0].height, 47);
        assert_eq!(form.controls[3].height, 62);
        let explicit = mui_syntax::parse(&source.replace(
            "fontSize: 32, weight: bold)",
            "fontSize: 32, weight: bold, height: 40)",
        ));
        let authored = Form::prepare(&explicit, &cfg).unwrap();
        assert_eq!(authored.controls[0].height, 40);
    }

    #[test]
    fn reload_carries_matching_state_and_respects_new_ranges() {
        let source = mui_syntax::parse(SOURCE);
        let cfg = crate::window_config(&source, "Studio");
        let mut original = Form::prepare(&source, &cfg).unwrap();
        original.event(2, 0, "Orchard").unwrap();
        original.event(4, 94, "").unwrap();
        original.event(7, 1, "").unwrap();
        let state = State {
            values: original.env.vars.into_map(),
            numbers: original.integers,
        };
        let narrow = mui_syntax::parse(&SOURCE.replace("max: 100", "max: 75"));
        let mut after = Form::prepare(&narrow, &cfg).unwrap();
        after.restore(&state).unwrap();
        assert_eq!(after.slots[8].text.to_str().unwrap(), "Orchard / Takes: 1");
        assert_eq!(after.controls[4].value, 68);
        assert_eq!(after.slots[3].text.to_str().unwrap(), "Exposure: 68 %");
        let changed =
            mui_syntax::parse(&SOURCE.replace("takes = signal(0)", "takes = signal(\"ok\")"));
        let values = state.values_for(&changed);
        assert!(!values.contains_key("takes"));
        assert_eq!(values.get("name").map(String::as_str), Some("Orchard"));
    }
}
