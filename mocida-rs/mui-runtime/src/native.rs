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
mod assets;
mod canvases;
pub use canvases::{remove_canvas_painter, set_canvas_painter, CanvasPainter};
mod containers;
mod dynamic_tabs;
mod gestures;
mod indicators;
mod layers;
mod links;
mod moving;
mod radios;
mod navigation;
mod regions;
#[cfg(feature = "native-scene3d")]
mod albedo;
#[cfg(feature = "native-scene3d")]
mod lighting;
#[cfg(feature = "native-scene3d")]
mod scene;
pub use assets::image_dimensions;
use assets::Assets;
use indicators::progress_value;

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
        let env = Env::default();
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
    Input(String),
    FileDrop(String),
    Link(CString),
    Gesture(Box<gestures::Gesture>),
    Click(HandlerAction),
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
    controls: Vec<ffi::UINativeControl>,
    slots: Vec<Slot<'a>>,
    info: Vec<ffi::UINativeContainerInfo>,
    tab_labels: Vec<containers::TabLabels>,
    dynamic_tabs: Vec<dynamic_tabs::DynamicTabs>,
    layers: Vec<layers::LayerFrame>,
    radio_groups: HashMap<String, (i32, String)>,
    canvases: Vec<canvases::Entry>,
    has_tree: bool,
    env: Env,
    integers: HashSet<String>,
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
    #[cfg(feature = "native-scene3d")]
    camera: Option<scene::CameraSignals>,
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
        if let ExprKind::Literal(Literal::Int(n)) = &e.kind {
            if let Ok(n) = i32::try_from(*n) {
                if (lower..=upper).contains(&n) {
                    return Ok(n);
                }
            }
        }
    }
    Err(format!(
        "{}: {name} must be an integer in {lower}..={upper}",
        el.name
    ))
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

fn render_label(e: &Expr, env: &Env) -> String {
    render_display_expr(e, env, |_, _| {
        unreachable!("non-native labels fail preflight")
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
        if !doc.errors.is_empty() || !doc.imports.is_empty() || doc.views.len() != 1 {
            return Err(
                "native forms require a valid document with one self-contained view".into(),
            );
        }
        if cfg.wants_custom_titlebar()
            || cfg.max_width > 0
            || cfg.max_height > 0
            || cfg.resolved_renderer().is_some()
            || cfg.id.is_some()
            || cfg.msaa.is_some()
            || cfg.aa.is_some()
            || cfg.render_quality.is_some()
            || cfg.taa_blend.is_some()
            || doc.app.as_ref().is_some_and(|a| a.host.is_some())
        {
            return Err("custom window, renderer or host settings require SDL".into());
        }
        if !(1..=32767).contains(&cfg.width)
            || !(1..=32767).contains(&cfg.height)
            || !(0..=cfg.width).contains(&cfg.min_width)
            || !(0..=cfg.height).contains(&cfg.min_height)
        {
            return Err("unsupported window bounds".into());
        }
        let dark = match doc.app.as_ref().and_then(|a| a.background) {
            None | Some((245, 247, 250, 255)) => false,
            Some((15, 23, 35, 255)) => true,
            _ => return Err("custom background requires SDL".into()),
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
        if !view.params.is_empty() {
            return Err("view parameters require SDL".into());
        }
        let mut form = Form {
            controls: Vec::new(),
            slots: Vec::new(),
            info: Vec::new(),
            tab_labels: Vec::new(),
            dynamic_tabs: Vec::new(),
            layers: Vec::new(),
            radio_groups: HashMap::new(),
            canvases: Vec::new(),
            has_tree: false,
            env: Env::default(),
            integers: HashSet::new(),
            min_width: cfg.min_width,
            min_height: cfg.min_height,
            client_width: cfg.width,
            client_height: cfg.height,
            moving: Vec::new(),
            material,
            dark,
            assets: Assets::new(doc, base)?,
            #[cfg(feature = "native-scene3d")]
            scene: None,
            #[cfg(feature = "native-scene3d")]
            camera: None,
        };
        let Some((Node::Element(stack), declarations)) = view.body.split_last() else {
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
            if !matches!(&e.kind, ExprKind::Call { args, .. } if args.len() == 1 &&
                matches!(args[0].kind, ExprKind::Literal(_)))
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
        if !layers::is_column(stack)
            || stack.positional.is_some()
            || layers::alignment(stack).as_deref() != Some("stretch")
            || !window_metric(stack, "width")
            || !window_metric(stack, "height")
        {
            return Err("expected a full-window VStack with alignment: stretch".into());
        }
        let needed = form.column(stack, 0, 0, cfg.width, 0)?;
        form.check_text_signals()?;
        form.validate_radios()?;
        if form.controls.iter().enumerate().any(|(i, c)| {
            (c.kind == ffi::UI_NATIVE_GESTURE.0 as i32
                || c.kind == ffi::UI_NATIVE_FILE_DROP.0 as i32
                || c.kind == ffi::UI_NATIVE_WEBVIEW.0 as i32)
                && form.info[i].parent >= 0
        }) {
            return Err(
                "native gesture, drop and web surfaces must be outside scroll and dialog content".into(),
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
                Binding::Input(name) if control.kind == ffi::UI_NATIVE_TEXTAREA.0 as i32 => {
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
            || layers::alignment(stack).as_deref() != Some("stretch")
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
                &["padding", "spacing", "alignment", "align", "orientation"],
            )?;
        }
        let pad = metric(stack, "padding", 0, 0, 16383)?;
        let gap = metric(stack, "spacing", 8, 0, 32767)?;
        let x = inset + pad;
        let available = stack_layout::inner_axis(width as f32, x as f32, x as f32) as i32;
        if available == 0 {
            return Err("empty native column".into());
        }
        let mut y = top + pad;
        let mut bottom_start = None;
        let mut popup = None;
        for item in &stack.children {
            if y > 32767 {
                return Err("column too tall".into());
            }
            let Node::Element(el) = item else {
                return Err("dynamic or conditional layout requires SDL".into());
            };
            let height = match el.name.as_str() {
                "Popup" if depth == 0 => {
                    if popup.replace(el).is_some() {
                        return Err("native forms support one floating Popup".into());
                    }
                    continue; // attaches after normal controls, independent of source order
                }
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
                "ZStack" => self.push_layers(el, x, y, available)?,
                "NavBar" | "NavigationBar" => self.push_navigation(el, x, y, available)?,
                "MouseArea" => self.push_mouse_area(el, x, y, available)?,
                "Scroll" => self.push_scroll(el, x, y, available)?,
                "Grid" | "GridView" | "ListView" => self.push_collection(el, x, y, available)?,
                #[cfg(feature = "native-scene3d")]
                "Scene3D" | "Scene25D" => {
                    if self.scene.is_some() {
                        return Err("native forms support one Scene3D viewport".into());
                    }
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
                    self.camera = Some(camera);
                    height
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
                    self.min_width = self.min_width.max(2 * x + 48);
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
        if let Some(popup) = popup {
            self.push_popup(popup)?;
        }
        Ok(bottom - top)
    }

    // HStack uses explicit widths so system font differences cannot make
    // siblings overlap. One flexible Spacer may anchor a group to the right.
    fn row(&mut self, row: &'a Element, inset: i32, top: i32, width: i32) -> Result<i32, String> {
        only(
            row,
            &["padding", "spacing", "alignment", "align", "orientation"],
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
        let gap = metric(row, "spacing", 8, 0, 32767)?;
        let left = inset + pad;
        let right = width - left;
        let mut x = left;
        let mut h = 0;
        let start = self.controls.len();
        let mut trailing = None;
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
                if el.name == "Divider" {
                    return Err("native Divider in a horizontal stack requires SDL".into());
                }
                if find_prop(el, "width").is_none() {
                    return Err(format!(
                        "{} in a native HStack needs an explicit width",
                        el.name
                    ));
                }
                h = h.max(self.push(el, x, top + pad, right - x)?);
                x += self.controls.last().expect("pushed control").width;
            }
            x += gap;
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

    fn push(&mut self, el: &'a Element, x: i32, y: i32, max_width: i32) -> Result<i32, String> {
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
        let icon_size = if el.name == "Icon" {
            let base = if find_prop(el, "width").is_some() {
                metric(el, "width", 18, 1, 32767)?
            } else { metric(el, "height", 18, 1, 32767)? };
            Some(metric(el, "size", base, 1, 512)?)
        } else { None };
        let fixed_width = if find_prop(el, "width").is_some() {
            Some(metric(el, "width", 0, 1, max_width)?)
        } else if let Some(size) = icon_size {
            Some(size.min(max_width))
        } else if el.name == "Video" {
            Some(320.min(max_width))
        } else {
            None
        };
        c.width = fixed_width.unwrap_or(max_width);
        let mut label = el.positional.as_ref();
        let (kind, binding, default_height) = match el.name.as_str() {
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
            "Rectangle" | "Rect" | "Box" | "Gradient" => {
                layers::rectangle(el, &mut c)?;
                if c.value != ffi::UI_NATIVE_SHAPE_SOLID.0 as i32 && self.controls.iter()
                    .filter(|item| item.kind == ffi::UI_NATIVE_RECTANGLE.0 as i32 && item.value != 0)
                    .count() >= ffi::UI_NATIVE_SHAPE_GRADIENT_LIMIT.0 as usize
                {
                    return Err("too many native gradient shapes".into());
                }
                label = None;
                (ffi::UI_NATIVE_RECTANGLE, Binding::None, 48)
            }
            "Divider" => {
                only(el, &["width", "height", "thickness", "color", "background"])?;
                if el.positional.is_some() {
                    return Err("native Divider expects named properties".into());
                }
                let key = match (
                    find_prop(el, "color").is_some(),
                    find_prop(el, "background").is_some(),
                ) {
                    (true, false) => "color",
                    (false, true) => "background",
                    _ => return Err("native Divider needs one explicit opaque color".into()),
                };
                let color = style::color_prop(el, key)
                    .filter(|color| color.a == 255)
                    .ok_or("native Divider needs an opaque static color")?;
                c.textColor = u32::from_be_bytes([255, color.r, color.g, color.b]);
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
                let size = icon_size.ok_or("missing Icon size")?;
                label = self.assets.icon(el, &mut c, self.controls.len(), size)?;
                if label.is_some() {
                    let glyph_height = metric(el, "height", size, 1, 32767)?;
                    if glyph_height < size + 4 {
                        return Err("native glyph Icon needs explicit height for the font line box".into());
                    }
                    (ffi::UI_NATIVE_TEXT, Binding::None, glyph_height)
                } else {
                    let count = self.controls.iter().filter(|c| c.kind == ffi::UI_NATIVE_ICON.0 as i32).count();
                    if count >= 32 { return Err("too many native Icon images or symbols".into()); }
                    (ffi::UI_NATIVE_ICON, Binding::None, size)
                }
            }
            "Image" => {
                only(el, &["width", "height", "src", "source", "fillMode"])?;
                self.assets.image(el, &mut c, self.controls.len())?;
                label = None;
                (ffi::UI_NATIVE_IMAGE, Binding::None, 120)
            }
            "Text" => {
                only(
                    el,
                    &[
                        "width",
                        "height",
                        "color",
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
                let url = links::url(el)?;
                c.assetPath = url.as_ptr();
                (ffi::UI_NATIVE_LINK, Binding::Link(url), 38)
            }
            "Button" => {
                only(
                    el,
                    &[
                        "width",
                        "height",
                        "onClick",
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
                let h = handler(el, "onClick")?;
                if !h.params.is_empty() || label.is_none() {
                    return Err("Button requires a label and a simple click action".into());
                }
                let action = h.action().ok_or("unsupported button action")?;
                match &action {
                    HandlerAction::SetInt { name, .. } | HandlerAction::AddAssign { name, .. }
                        if self.integers.contains(name) =>
                    {
                        ()
                    }
                    _ => {
                        return Err(
                            "native clicks require an integer signal increment or assignment"
                                .into(),
                        )
                    }
                }
                (
                    ffi::UI_NATIVE_BUTTON,
                    Binding::Click(action),
                    stack_layout::default_control_line(
                        c.fontSize as f32,
                        ffi::UI_APPEARANCE_BUTTON_HEIGHT.0 as f32,
                    ) as i32,
                )
            }
            "Switch" => {
                only(el, &["width", "height", "value", "checked", "onChange", "onClick"])?;
                if el.positional.is_some() || find_prop(el, "width").is_none() {
                    return Err("native Switch needs explicit width and no caption".into());
                }
                if find_prop(el, "value").is_some() && find_prop(el, "checked").is_some()
                    || find_prop(el, "onChange").is_some() && find_prop(el, "onClick").is_some()
                {
                    return Err("native Switch accepts just one value and one handler".into());
                }
                for key in ["value", "checked"] {
                    if let Some(prop) = find_prop(el, key) {
                        let PropValue::Expr(expr) = &prop.value else {
                            return Err("native Switch needs a literal Boolean".into());
                        };
                        let ExprKind::Literal(Literal::Bool(on)) = &expr.kind else {
                            return Err("native Switch needs a literal Boolean".into());
                        };
                        c.value = i32::from(*on);
                    }
                }
                let mut binding = Binding::None;
                for key in ["onChange", "onClick"] {
                    if find_prop(el, key).is_some() {
                        let h = handler(el, key)?;
                        let Some(action @ (HandlerAction::SetInt { .. } | HandlerAction::AddAssign { .. })) =
                            h.action().filter(|a| h.params.is_empty() && self.integers.contains(a.name()))
                        else {
                            return Err("native Switch needs one integer signal action".into());
                        };
                        binding = Binding::Click(action);
                    }
                }
                (ffi::UI_NATIVE_TOGGLE, binding, 28)
            }
            "Toggle" | "Slider" => {
                let toggle = el.name == "Toggle";
                if toggle {
                    only(el, &["width", "height", "isOn"])?;
                } else {
                    only(el, &["width", "height", "bind", "min", "max"])?;
                    if label.is_some() {
                        return Err("use a separate label for a native slider".into());
                    }
                }
                let name = ident(el, if toggle { "isOn" } else { "bind" })?;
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
            "TextArea" => {
                only(el, &["width", "height", "value", "onChange", "wrap"])?;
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
                    Binding::Input(name.to_owned()),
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
                    Binding::Input(name.to_owned()),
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
            "Icon" | "Image" | "Video" | "Rectangle" | "Rect" | "Box" | "Gradient" | "Divider" | "MouseArea" | "Canvas" | "TabBarCanvas"
            | "Glass" => 1,
            "ProgressBar" => 4,
            "Checkbox" | "RadioButton" | "Radio" => 24,
            "Text" => c.fontSize + 2,
            "Toggle" | "Switch" => 28,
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
        for (i, (control, slot)) in self.controls.iter_mut().zip(&self.slots).enumerate() {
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
    }

    fn event(&mut self, index: usize, value: i32, text: &str) -> Result<(), &'static str> {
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
            Binding::Progress(..) => return Err("read-only progress does not emit events"),
            Binding::None | Binding::Check { action: None, .. } => return Ok(()),
            Binding::Input(n) => (n.clone(), text.to_owned()),
            Binding::Link(uri) => {
                return links::activate(uri, value, text, |url| {
                    // SAFETY: synchronous, validated activation on the main UI thread.
                    if unsafe { ffi::UINative_OpenLink(url.as_ptr()) } != 1 {
                        eprintln!("native Link could not open the default browser");
                    }
                });
            }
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
            if self.env.get(name).is_none()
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

    fn update(&mut self, name: String, next: String) -> Result<(), &'static str> {
        if !self.radio_value_allowed(&name, &next) {
            return Err("not a registered radio choice");
        }
        self.env.vars.insert(name.clone(), next);
        if self.moving.iter().any(|layer| layer.reads(&name)) {
            self.layout_moving();
        }
        #[cfg(feature = "native-scene3d")]
        if let Some(camera) = &self.camera {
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
        for (slot, c) in self.slots.iter_mut().zip(&mut self.controls) {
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
                } if n == &name => {
                    let n = self
                        .env
                        .get(n)
                        .and_then(|v| v.parse::<i32>().ok())
                        .ok_or("invalid checkbox")?;
                    c.value = i32::from(n != 0);
                }
                _ => (),
            }
            if slot.depends_on.contains(&name) {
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
        Ok(())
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
}

struct Session<'a, 'b> {
    form: Form<'a>,
    options: Options<'b>,
    events: usize,
    failed: bool,
    reload: bool,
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
        session.form.event(index as usize, value, value_text)?;
        session.events += 1;
        Ok::<(), &str>(())
    }));
    session.failed |= !matches!(result, Ok(Ok(())));
    i32::from(session.failed)
}

unsafe extern "C" fn on_layout(p: *mut c_void, width: i32, height: i32) {
    let session = unsafe { &mut *p.cast::<Session<'_, '_>>() };
    if catch_unwind(AssertUnwindSafe(|| {
        session.form.layout(width, height);
        if let Some(ready) = session.options.on_ready.take() {
            ready(compiled_backend());
        }
    }))
    .is_err()
    {
        session.failed = true;
    }
}

unsafe extern "C" fn on_poll(p: *mut c_void) -> i32 {
    let session = unsafe { &mut *p.cast::<Session<'_, '_>>() };
    if catch_unwind(AssertUnwindSafe(|| {
        if let Some(poll) = &mut session.options.on_poll {
            session.reload = poll();
        }
    }))
    .is_err()
    {
        session.failed = true;
    }
    i32::from(session.failed || session.reload)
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
    let title = CString::new(cfg.title.as_str()).map_err(|_| "NUL in title")?;
    let mut flags = 0;
    if options.hidden {
        flags |= ffi::UI_NATIVE_HIDDEN.0 as i32;
    }
    if options.probe {
        flags |= ffi::UI_NATIVE_PROBE.0 as i32;
    }
    if form.dark {
        flags |= ffi::UI_NATIVE_DARK.0 as i32;
    }
    let mut session = Session {
        form,
        options,
        events: 0,
        failed: false,
        reload: false,
    };
    let mut view = session.form.view(cfg);
    view.title = title.as_ptr();
    view.flags = flags;
    view.userData = (&mut session as *mut Session<'_, '_>).cast();
    view.onEvent = Some(on_event);
    view.onLayout = Some(on_layout);
    if session.options.on_poll.is_some() {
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
        let has_button = session
            .form
            .controls
            .iter()
            .any(|c| c.kind == ffi::UI_NATIVE_BUTTON.0 as i32);
        if session.events != usize::from(has_button) {
            return Err(format!(
                "native probe: unexpected event count {}",
                session.events
            ));
        }
    }
    if session.reload {
        return Ok(Outcome::Reload(State {
            values: session.form.env.vars,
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
    fn legacy_switch_keeps_its_initial_value_and_runs_its_stock_action() {
        let source = include_str!("../../../mui/examples/native_legacy_switch.mui");
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "LegacySwitch");
        let mut form = Form::prepare(&doc, &cfg).expect("valid native legacy Switch form");
        assert_eq!(form.controls[2].kind, ffi::UI_NATIVE_TOGGLE.0 as i32);
        assert_eq!(form.controls[2].value, 1);
        form.event(2, 0, "").expect("legacy action");
        assert_eq!(form.env.get("switches"), Some("1"));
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
    fn native_gradients_support_four_static_directions_and_reject_other_styles() {
        let source = include_str!("../../../mui/examples/native_gradients.mui");
        let doc = mui_syntax::parse(source);
        let cfg = crate::window_config(&doc, "NativeGradients");
        let form = Form::prepare(&doc, &cfg).expect("native gradient fixture");
        let modes: Vec<_> = form.controls.iter()
            .filter(|c| c.kind == ffi::UI_NATIVE_RECTANGLE.0 as i32)
            .map(|c| c.value).collect();
        assert_eq!(modes, [2, 1, 3, 4, 2]);
        assert_eq!(form.controls[1].textColor, 0xff243b7a);
        assert_eq!(form.controls[1].maximum, 0x39c0ae);
        for invalid in [
            source.replace("gradientDir: horizontal", "gradientDir: radial"),
            source.replace("gradientDir: horizontal", "gradientDir: conic"),
            source.replace("gradientFrom: #243b7a", "gradientFrom: #243b7a, gradientMid: #ffffff"),
            source.replace("gradientFrom: #243b7a", "gradientStart: #243b7a, gradientFrom: #ffffff"),
            source.replace("gradientFrom: #243b7a", "gradientFrom: takes"),
        ] {
            let invalid = mui_syntax::parse(&invalid);
            assert!(Form::prepare(&invalid, &cfg).is_err());
        }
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
            ("entry: Studio", "renderer: \"software\"\n entry: Studio"),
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
        for (before, after) in [
            ("width: 112, ", ""),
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
            values: original.env.vars,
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
