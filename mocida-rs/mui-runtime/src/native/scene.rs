//! Validated Scene3D geometry shared by native presentation and WebGPU.
#![cfg_attr(not(feature = "native-scene3d"), allow(dead_code))]
//! Reuses the legacy primitives and Mode3DAux camera/transform conventions.
use super::{
    albedo, ffi, lighting, only, Assets, Element, Env, Expr, ExprKind, Literal, Node, PropValue,
    StrPart,
};
use crate::{find_prop, mesh3d_parse_obj, mesh3d_primitive};
use mui_syntax::style;
use std::cell::Cell;
use std::collections::HashSet;
use std::ffi::{c_char, c_void, CStr};
use std::io::{Read, Write};
use std::ptr;
use std::rc::Rc;

#[path = "scene_effects.rs"]
mod effects;
#[path = "scene_motion.rs"]
mod motion;
#[path = "scene_shadow_map.rs"]
mod shadow_map;
#[path = "scene_transparency.rs"]
mod transparency;
#[cfg(feature = "webgpu")]
pub(super) use motion::shader_path;
pub(super) const CONTROL: i32 = 100; // UI_NATIVE_SURFACE
const WIN32: i32 = 1; // UI_NATIVE_SURFACE_HWND / UI_NATIVE_3D_WINDOW_WIN32
const METAL_LAYER: i32 = 2; // UI_NATIVE_SURFACE_METAL_LAYER / UI_NATIVE_3D_WINDOW_METAL_LAYER
const XLIB: i32 = 3; // UI_NATIVE_SURFACE_XLIB / UI_NATIVE_3D_WINDOW_XLIB
const WAYLAND: i32 = 4; // UI_NATIVE_SURFACE_WAYLAND / UI_NATIVE_3D_WINDOW_WAYLAND
const D3D12: i32 = 1; // UI_NATIVE_3D_D3D12
const VULKAN: i32 = 2; // UI_NATIVE_3D_VULKAN
const METAL: i32 = 3; // UI_NATIVE_3D_METAL
const SUBMITTED: i32 = 1;
const SKIPPED: i32 = 2;
const HOST_PRESENTED: i32 = 2; // UI_NATIVE_SURFACE_PRESENTED

// These small FFI structs mirror uikit/native_surface.h and
// uikit/native_scene3d.h. Older mocida installs still compile when the Cargo
// feature is off; they do not need the new archive or symbols.
#[repr(C)]
struct Surface {
    index: i32,
    context: *mut c_void,
    attach: unsafe extern "C" fn(*mut c_void, i32, *mut c_void) -> i32,
    resize: unsafe extern "C" fn(*mut c_void, u32, u32) -> i32,
    detach: unsafe extern "C" fn(*mut c_void),
}

#[repr(C)]
#[derive(Copy, Clone, PartialEq)]
struct Camera {
    x: f32,
    y: f32,
    z: f32,
    yaw: f32,
    pitch: f32,
    fov: f32,
    near: f32,
    far: f32,
}

#[repr(C)]
#[derive(Copy, Clone)]
pub(super) struct Vertex {
    pub xyz: [f32; 3],
    pub rgb: [f32; 3],
    pub uv: [f32; 2],
}

#[repr(C)]
struct Mesh {
    vertices: *const Vertex,
    vertex_count: u32,
    indices: *const u32,
    index_count: u32,
    albedo: *const u8,
    tex_width: u32,
    tex_height: u32,
    tex_bytes: usize,
}

extern "C" {
    fn UINative_RunSurface(
        view: *const ffi::UINativeView,
        controls: *const ffi::UINativeContainerInfo,
        surface: *const Surface,
    ) -> i32;
    fn UINative_CheckSurfaceAssets(
        view: *const ffi::UINativeView,
        controls: *const ffi::UINativeContainerInfo,
        surface: *const Surface,
    ) -> i32;
    fn UINative_RunCanvasSurfaceTree(
        view: *const ffi::UINativeView,
        controls: *const ffi::UINativeContainerInfo,
        surface: *const Surface,
        canvases: *const ffi::UINativeCanvasBinding,
    ) -> i32;
    fn UINative_CheckCanvasSurfaceTreeAssets(
        view: *const ffi::UINativeView,
        controls: *const ffi::UINativeContainerInfo,
        surface: *const Surface,
        canvases: *const ffi::UINativeCanvasBinding,
    ) -> i32;
    fn UINative3D_CreateForWindow(api: i32, kind: i32, handle: *mut c_void) -> *mut c_void;
    fn UINative3D_SetShaderPass(
        context: *mut c_void,
        vertex: *const c_char,
        fragment: *const c_char,
    ) -> i32;
    fn UINative3D_SetPostChain(
        renderer: *mut c_void,
        count: u32,
        values: *const f32,
        sources: *const *const c_char,
    ) -> i32;
    fn UINative3D_SetMappedEffects(
        context: *mut c_void,
        data: *const f32,
        attributes: *const f32,
        count: u32,
        opaque: u32,
        tree: *const f32,
        rows: u32,
    ) -> i32;
    fn UINative3D_UpdateGeometry(context: *mut c_void, mesh: *const Mesh) -> i32;
    fn UINative3D_Upload(context: *mut c_void, mesh: *const Mesh) -> i32;
    fn UINative3D_SupportsSampleCount(context: *const c_void, samples: u32) -> i32;
    fn UINative3D_SetSampleCount(context: *mut c_void, samples: u32) -> i32;
    fn UINative3D_Set25DScale(context: *mut c_void, scale: f32) -> i32;
    fn UINative3D_Present(
        context: *mut c_void,
        camera: *const Camera,
        width: u32,
        height: u32,
        clear: *const u8,
    ) -> i32;
    fn UINative3D_Destroy(context: *mut c_void);
    fn UINative3D_Error() -> *const c_char;
    fn UINative3D_Adapter(context: *const c_void) -> *const c_char;
}

pub(super) struct Scene {
    fx: effects::Effects,
    timeline: motion::Timeline,
    pass: motion::Pass,
    index: i32,
    camera: Rc<Cell<Camera>>,
    // Fixed logical height keeps scale in DIPs across display changes.
    zoom_per_dip_height: Option<Rc<Cell<f32>>>,
    clear: [u8; 4],
    vertices: Vec<Vertex>,
    indices: Vec<u32>,
    atlas: Option<albedo::Atlas>,
    charts: albedo::Charts,
    context: *mut c_void,
    last_frame: Option<(u32, u32, Camera)>,
    pub(super) error: Option<String>,
    pub(super) submitted: u32,
    first_shadow_frame: Rc<Cell<bool>>,
    probe: bool,
}

pub(super) struct CameraSignals {
    bindings: Vec<(String, Rc<Cell<f32>>)>,
    camera: Rc<Cell<Camera>>,
    yaw: Option<String>,
    pitch: Option<String>,
    position: [Option<String>; 3],
    zoom: Option<String>,
    scale: Option<(Rc<Cell<f32>>, f32)>,
}

impl CameraSignals {
    /// Reads every signal the scene follows.
    pub(super) fn follow(&self, env: &Env) {
        let names = self.bindings.iter().map(|(name, _)| name);
        for name in names.chain(self.yaw.iter()).chain(self.pitch.iter()).chain(self.position.iter().flatten()).chain(self.zoom.iter()) {
            self.update(name, env);
        }
    }
    pub(super) fn update(&self, name: &str, env: &Env) {
        for (key, cell) in &self.bindings {
            if key == name {
                if let Some(v) = env.get(name).and_then(|s| s.parse::<i32>().ok()) {
                    cell.set(v as f32);
                }
            }
        }
        let yaw = self.yaw.as_deref() == Some(name);
        let pitch = self.pitch.as_deref() == Some(name);
        let [x, y, z] = self.position.each_ref().map(|s| s.as_deref() == Some(name));
        let zoom = self.zoom.as_deref() == Some(name);
        if !yaw && !pitch && !x && !y && !z && !zoom {
            return;
        }
        let Some(value) = env.get(name).and_then(|s| s.parse::<i32>().ok()) else {
            return;
        };
        let mut camera = self.camera.get();
        // Angles differing by 360 degrees give the same view. Reduce before
        // conversion; even i32::MAX converts to an exact, bounded angle.
        let angle = (value % 360) as f32;
        if yaw {
            camera.yaw = angle;
        }
        if pitch {
            camera.pitch = angle;
        }
        let coordinate = value.clamp(-1_000_000, 1_000_000) as f32;
        if x {
            camera.x = coordinate;
        }
        if y {
            camera.y = coordinate;
        }
        if z {
            camera.z = coordinate;
        }
        if zoom {
            let value = value.clamp(1, 10) as f32;
            camera.fov = vertical_fov(value);
            if let Some((scale, h)) = &self.scale {
                scale.set(value / h);
            }
        }
        self.camera.set(camera);
    }
}

fn vertical_fov(zoom: f32) -> f32 {
    (2. * (33_f32.to_radians().tan() / zoom).atan()).to_degrees()
}

fn camera_angle(
    el: &Element,
    name: &str,
    integers: &HashSet<String>,
    env: &Env,
) -> Result<(f32, Option<String>), String> {
    let angle = matches!(name, "yaw" | "pitch");
    if let Some(PropValue::Expr(Expr {
        kind: ExprKind::Ident(signal),
        ..
    })) = find_prop(el, name).map(|prop| &prop.value)
    {
        if integers.contains(signal) {
            if let Some(n) = env.get(signal).and_then(|s| s.parse::<i32>().ok()) {
                return Ok((
                    if angle {
                        (n % 360) as f32
                    } else {
                        n.clamp(-1_000_000, 1_000_000) as f32
                    },
                    Some(signal.clone()),
                ));
            }
        }
        return Err(format!(
            "Scene3D: {name} needs an integer signal or a static number"
        ));
    }
    Ok((
        number(el, name, 0., if angle { 36_000. } else { 1e6 })?,
        None,
    ))
}

pub(super) fn number(el: &Element, name: &str, default: f32, limit: f32) -> Result<f32, String> {
    if find_prop(el, name).is_none() {
        return Ok(default);
    }
    match style::f32_prop(el, name) {
        Some(n) if n.is_finite() && n.abs() <= limit => Ok(n),
        _ => Err(format!(
            "{}: {name} needs a finite literal within ±{limit}",
            el.name
        )),
    }
}

pub(super) fn static_text(e: &Expr) -> Option<String> {
    if let ExprKind::Call { callee, args, .. } = &e.kind {
        if crate::is_format_call(callee) && args.len() == 1 {
            return static_text(&args[0]);
        }
    }
    let ExprKind::Literal(Literal::Str(text)) = &e.kind else {
        return None;
    };
    text.parts
        .iter()
        .map(|part| match part {
            StrPart::Lit(s) => Some(s.as_str()),
            _ => None,
        })
        .collect()
}

pub(super) fn token(el: &Element, name: &str) -> Option<String> {
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => static_text(e),
        PropValue::Mui(_) => style::enum_member(el, name),
        _ => None,
    }
}

const MAX_OBJ_BYTES: u64 = 2 * 1024 * 1024;
const MAX_SCENE_VERTICES: usize = 250_000;

fn load_obj(
    src: &str,
    assets: &Assets,
    textured: bool,
) -> Result<(Vec<f32>, Vec<u32>, Vec<f32>), String> {
    let path = assets.resolve_scene_asset(src, "obj", MAX_OBJ_BYTES)?;
    let mut source = String::new();
    std::fs::File::open(path)
        .and_then(|f| f.take(MAX_OBJ_BYTES + 1).read_to_string(&mut source))
        .map_err(|_| format!("cannot read native OBJ {src}"))?;
    if source.len() as u64 > MAX_OBJ_BYTES {
        return Err("native OBJ exceeds 2 MiB".into());
    }
    // Prevent the legacy geometry-only parser from ignoring or interpreting
    // unsupported surface records. Only triangle faces are guaranteed here.
    let mut uv_count = 0_i32;
    for line in source.lines() {
        let mut fields = line.split_whitespace();
        match fields.next() {
            Some("vt") => uv_count += 1,
            None | Some("v" | "vn" | "o" | "g" | "s") => (),
            Some(tag) if tag.starts_with('#') => (),
            Some("f") if fields.clone().count() == 3 => {
                if textured
                    && fields.any(|corner| {
                        let uv = corner.split('/').nth(1).and_then(|n| n.parse::<i32>().ok());
                        !matches!(uv, Some(n) if n != 0 && n >= -uv_count && n <= uv_count)
                    })
                {
                    return Err(
                        "native albedo requires a valid OBJ UV index for each face corner".into(),
                    );
                }
            }
            _ => return Err("native OBJ requires triangle faces and no external materials".into()),
        }
    }
    mesh3d_parse_obj(&source).ok_or_else(|| format!("invalid or empty native OBJ {src}"))
}

pub(super) fn color(el: &Element, name: &str, default: [u8; 4]) -> Result<[u8; 4], String> {
    if find_prop(el, name).is_none() {
        return Ok(default);
    }
    match style::color_prop(el, name) {
        Some(c) if c.a == 255 => Ok([c.r, c.g, c.b, 255]),
        _ => Err(format!("{}: {name} must be an opaque hex color", el.name)),
    }
}

/// Clear color of a scene. Browser scenes accept an alpha channel and store
/// the color premultiplied, so the page shows through behind the meshes.
fn backdrop(el: &Element, name: &str, browser: bool) -> Result<[u8; 4], String> {
    if !browser || find_prop(el, name).is_none() {
        return color(el, name, [0, 0, 0, 255]);
    }
    let c = style::color_prop(el, name)
        .ok_or_else(|| format!("{}: {name} must be a hex color", el.name))?;
    let premultiply = |v: u8| ((u16::from(v) * u16::from(c.a) + 127) / 255) as u8;
    Ok([premultiply(c.r), premultiply(c.g), premultiply(c.b), c.a])
}

impl Scene {
    pub(super) fn parse(
        el: &Element,
        index: usize,
        integers: &HashSet<String>,
        env: &Env,
        assets: &Assets,
    ) -> Result<(Self, CameraSignals), String> {
        if !assets.browser && !matches!(super::compiled_backend(), "win32" | "appkit" | "gtk3") {
            return Err("native Scene3D needs a compatible compositor host".into());
        }
        only(
            el,
            &[
                "width",
                "height",
                "mode",
                "shader",
                "background",
                "cameraX",
                "cameraY",
                "cameraZ",
                "color",
                "useShader",
                "camX",
                "camY",
                "camZ",
                "yaw",
                "pitch",
                "zoom",
            ],
        )?;
        let shader = token(el, "shader")
            .or_else(|| token(el, "useShader"))
            .or_else(|| style::enum_member(el, "shader"))
            .or_else(|| Some("hd2d".into()));
        let mode = token(el, "mode");
        let affine = matches!(mode.as_deref(), Some("25d" | "2.5d" | "mode25d"))
            || find_prop(el, "mode").is_none();
        if el.positional.is_some()
            || !(affine || matches!(mode.as_deref(), Some("3d" | "3daux" | "mode3daux")))
        {
            return Err("native Scene3D needs 3d or 25d mode".into());
        }
        let (zoom, zoom_signal) = if find_prop(el, "zoom").is_some() {
            camera_angle(el, "zoom", integers, env)?
        } else {
            (1., None)
        };
        if !(0.02..=10.).contains(&zoom) {
            return Err("Scene3D: zoom must be in 0.02..=10".into());
        }
        let fov = vertical_fov(zoom);
        let height = super::metric(el, "height", 240, 1, 4096)? as f32;
        let scale = affine.then(|| Rc::new(Cell::new(zoom / height)));
        let (yaw, yaw_signal) = camera_angle(el, "yaw", integers, env)?;
        let (pitch, pitch_signal) = camera_angle(el, "pitch", integers, env)?;
        let coordinate = |short, long| {
            camera_angle(
                el,
                if find_prop(el, short).is_some() {
                    short
                } else {
                    long
                },
                integers,
                env,
            )
        };
        let (x, sx) = coordinate("camX", "cameraX")?;
        let (y, sy) = coordinate("camY", "cameraY")?;
        let (z, sz) = coordinate("camZ", "cameraZ")?;
        let camera = Rc::new(Cell::new(Camera {
            x,
            y,
            z,
            yaw,
            pitch,
            fov,
            near: 52., // same non-FPS near plane as UIScene3D_Render
            far: 10_000_000.,
        }));
        let mut scene = Self {
            pass: motion::Pass::parse(el, shader.as_deref().unwrap(), assets)?,
            fx: effects::Effects::default(),
            timeline: motion::Timeline::default(),
            index: index as i32,
            camera: Rc::clone(&camera),
            zoom_per_dip_height: scale.clone(),
            clear: backdrop(
                el,
                if find_prop(el, "background").is_some() {
                    "background"
                } else {
                    "color"
                },
                assets.browser,
            )?,
            vertices: Vec::new(),
            indices: Vec::new(),
            atlas: None,
            charts: Default::default(),
            context: ptr::null_mut(),
            last_frame: None,
            error: None,
            submitted: 0,
            first_shadow_frame: Rc::new(Cell::new(false)),
            probe: false,
        };
        if el.children.is_empty() || el.children.len() > 128 {
            return Err("native Scene3D needs 1 to 128 child declarations".into());
        }
        let mut lights = Vec::new();
        let mut spans = Vec::new();
        let lit = shader.as_deref() != Some("unlit");
        for child in &el.children {
            let Node::Element(element) = child else {
                return Err("native Scene3D requires static scene children".into());
            };
            match element.name.as_str() {
                "ShaderPass" => {}
                "Mesh3D" | "Mesh" => {
                    if let Some(span) = scene.add_mesh(element, assets, lit, env)? {
                        spans.push(span);
                    }
                }
                "DirectionalLight" | "DirLight" | "PointLight" | "Light" | "SpotLight" if lit => {
                    lights.push(element)
                }
                "PostProcess" | "PostFX" => {
                    scene
                        .fx
                        .postprocess(assets, element, env, &mut scene.timeline)?
                }
                name => {
                    return Err(format!(
                        "native Scene3D does not implement {name} for this shader"
                    ))
                }
            }
        }
        if scene.indices.is_empty() {
            return Err("native Scene3D needs a visible mesh".into());
        }
        scene.fx.trans_texture = scene.charts.blended_vertices(scene.vertices.len());
        scene.fx.enabled |= scene.fx.trans_texture.contains(&true);
        scene.atlas = scene.charts.pack(&mut scene.vertices, &mut scene.fx.base)?;
        if lights.len() == 1
            && matches!(lights[0].name.as_str(), "DirectionalLight" | "DirLight")
            && !scene.fx.enabled
            && [
                "shadowMap",
                "shadowMapSize",
                "shadowMapBias",
                "shadowMapRadius",
                "shadowMapStrength",
            ]
            .iter()
            .all(|key| find_prop(lights[0], key).is_none())
            && find_prop(lights[0], "intensitySignal").is_none()
            && ["dx", "dy", "dz", "intensity"].iter().all(|k| {
                find_prop(lights[0], k).is_none() || style::f32_prop(lights[0], k).is_some()
            })
            && lighting::flag(
                lights[0],
                "castsShadow",
                spans.iter().any(|s| s.plane.is_some()),
            )?
        {
            let light = lighting::Light::parse(lights.remove(0))?;
            if scene.indices.len() > MAX_SCENE_VERTICES {
                return Err("too many lit triangles".into());
            }
            if scene.dynamic() {
                scene.light_motion(light, std::mem::take(&mut spans));
            } else {
                light.bake(
                    &mut scene.vertices,
                    &mut scene.indices,
                    &spans,
                    camera.get().y,
                )?;
                if scene.vertices.len() > MAX_SCENE_VERTICES {
                    return Err("too many shadow triangles".into());
                }
            }
        }
        for light in lights {
            scene.fx.light(light, env, &mut scene.timeline)?;
        }
        if scene.fx.uses_shadow_map() {
            if assets.browser || super::compiled_backend() != "win32" {
                return Err("directional shadow maps require native Win32 D3D12; WebGPU, Metal and Vulkan are unsupported".into());
            }
            if scene.pass.vertex.is_some() || scene.pass.fragment.is_some() {
                return Err("directional shadow maps require the built-in D3D12 effects shader, not a custom ShaderPass".into());
            }
        }
        scene.fx.casters(&spans, &scene.indices)?;
        scene.fx.prepare(&scene.indices, !affine);
        if scene.fx.enabled && !assets.browser && super::compiled_backend() != "win32" {
            return Err("advanced scene requires D3D12 or WebGPU".into());
        }
        scene.advance()?;
        let bindings = scene.timeline.bindings.clone();
        Ok((
            scene,
            CameraSignals {
                bindings,
                camera,
                yaw: yaw_signal,
                pitch: pitch_signal,
                position: [sx, sy, sz],
                zoom: zoom_signal,
                scale: scale.map(|s| (s, height)),
            },
        ))
    }

    pub(in crate::native) fn uses_shadow_map(&self) -> bool {
        self.fx.uses_shadow_map()
    }
    pub(in crate::native) fn shadow_map_readiness(&self) -> Option<Rc<Cell<bool>>> {
        self.uses_shadow_map()
            .then(|| self.first_shadow_frame.clone())
    }

    fn add_mesh(
        &mut self,
        el: &Element,
        assets: &Assets,
        lit: bool,
        env: &Env,
    ) -> Result<Option<lighting::Span>, String> {
        only(
            el,
            &[
                "part",
                "node",
                "anim",
                "clip",
                "time",
                "animTime",
                "morphSignal",
                "morphIndex",
                "playing",
                "speed",
                "loop",
                "repeat",
                "shape",
                "primitive",
                "source",
                "src",
                "x",
                "y",
                "z",
                "scale",
                "yaw",
                "pitch",
                "roll",
                "color",
                "opacity",
                "opacitySignal",
                "alphaCutout",
                "alphaCutoff",
                "roughness",
                "metallic",
                "albedo",
                "normalMap",
                "metallicRoughnessMap",
                "occlusionMap",
                "emissiveMap",
                "castsShadow",
                "visible",
            ],
        )?;
        let pos = el.positional.as_ref();
        let mut names = ["shape", "primitive", "source", "src"]
            .into_iter()
            .filter(|p| find_prop(el, p).is_some());
        let named = names.next();
        if names.next().is_some() {
            return Err("Mesh3D needs a single source or shape".into());
        }
        let shape = match (pos, named) {
            (Some(_), Some(_)) => None,
            (Some(expr), None) => static_text(expr),
            (None, Some(p)) => token(el, p),
            (None, None) => Some("box".into()),
        }
        .ok_or("Mesh3D requires a static primitive or OBJ path")?;
        let shape_kind = shape.to_ascii_lowercase();
        if !shape_kind.ends_with(".glb") && find_prop(el, "part").is_some() {
            return Err("part requires a GLB".into());
        }
        if !lit && find_prop(el, "castsShadow").is_some() {
            return Err("native primitive castsShadow requires shader: hd2d".into());
        }
        let is_plane = matches!(shape_kind.as_str(), "plane" | "quad" | "ground");
        let casts_shadow = lit && lighting::flag(el, "castsShadow", !is_plane)?;
        if is_plane && casts_shadow {
            return Err("native horizontal planes receive shadows; they do not cast them".into());
        }
        let texture = if find_prop(el, "albedo").is_some() {
            Some(token(el, "albedo").ok_or("native albedo requires a literal PNG asset name")?)
        } else {
            None
        };
        let mut clip = None;
        let anim = token(el, "clip")
            .or_else(|| token(el, "anim"))
            .or_else(|| find_prop(el, "morphSignal").map(|_| String::new()));
        if anim.is_some() && !shape_kind.ends_with(".glb") {
            return Err("clip requires a GLB".into());
        }
        let mut material = Vec::new();
        let mut glb_alpha = Vec::new();
        if find_prop(el, "visible").is_some() {
            match style::bool_prop(el, "visible") {
                Some(true) => (),
                Some(false) => return Ok(None),
                None => return Err("Mesh3D: visible must be literal true or false".into()),
            }
        }
        let mut factors = vec![];
        let extras = [
            "normalMap",
            "metallicRoughnessMap",
            "occlusionMap",
            "emissiveMap",
        ];
        let extra = extras.iter().any(|name| find_prop(el, name).is_some());
        let (positions, indices, uvs) = if shape_kind.ends_with(".glb") {
            let path = assets.resolve_scene_asset(&shape, "glb", 8 * 1024 * 1024)?;
            let part = token(el, "part")
                .or_else(|| token(el, "node"))
                .unwrap_or_default();
            let model = if let Some(name) = anim {
                let (model, motion) = crate::glb::animation::Clip::load(&path, &name, &part)?;
                clip = Some(motion);
                model
            } else {
                crate::glb::read_model(&path).ok_or("invalid GLB")?
            };
            let (mut points, mut faces, mut uv) = (Vec::new(), Vec::new(), Vec::new());
            for mesh in model.parts.into_iter().filter(|p| p.matches(&part)) {
                let count = mesh.positions.len();
                if count + material.len() > MAX_SCENE_VERTICES
                    || mesh.indices.len() + faces.len() > 750000
                {
                    return Err("GLB exceeds geometry budget".into());
                }
                let offset = material.len() as u32;
                let tint = [mesh.color.r, mesh.color.g, mesh.color.b].map(|c| c as f32 / 255.);
                glb_alpha.extend(std::iter::repeat_n(mesh.color.a.clamp(0., 1.), count));
                material.extend(std::iter::repeat_n(tint, count));
                points.extend(mesh.positions.into_iter().flatten());
                faces.extend(mesh.indices.into_iter().map(|i| i + offset));
                let first = self.vertices.len() + offset as usize;
                let mut cutoff = 0.;
                if let Some(tex) = &mesh.texture {
                    if tex.cutoff >= 0. {
                        cutoff = 0.5;
                    }
                }
                factors.extend(std::iter::repeat_n(
                    [mesh.roughness, mesh.metallic, cutoff],
                    count,
                ));
                if texture.is_some() || extra {
                    if mesh.uv.len() != count * 2 {
                        return Err("mesh map needs TEXCOORD_0".into());
                    }
                    uv.extend(mesh.uv);
                }
                let emissive_missing = mesh.emissive_map.is_none();
                for (slot, map) in [
                    mesh.texture,
                    mesh.normal_map,
                    mesh.metallic_roughness,
                    mesh.occlusion,
                    mesh.emissive_map,
                ]
                .into_iter()
                .enumerate()
                {
                    if slot == 0 && texture.is_some()
                        || slot > 0 && find_prop(el, extras[slot - 1]).is_some()
                    {
                        continue;
                    }
                    let Some(tex) = map else {
                        continue;
                    };
                    if tex.uv.len() != count * 2 {
                        return Err("inconsistent material UV count".into());
                    }
                    let image = albedo::Atlas::decode(&tex.image)?;
                    let tint = if slot == 4 { mesh.emissive } else { [1.; 3] };
                    self.charts.add(
                        first,
                        slot,
                        image,
                        tex.uv,
                        tex.force_opaque,
                        tex.cutoff,
                        tint,
                    )?;
                    if slot > 0 {
                        self.fx.data[118] = 1.;
                        self.fx.enabled = true;
                    }
                }
                if emissive_missing
                    && mesh.emissive.iter().any(|&x| x > 0.)
                    && find_prop(el, "emissiveMap").is_none()
                {
                    self.charts.add(
                        first,
                        4,
                        albedo::Atlas {
                            width: 2,
                            height: 1,
                            rgba: vec![255; 8],
                        },
                        vec![0.; 2 * count],
                        true,
                        -1.,
                        mesh.emissive,
                    )?;
                    self.fx.data[118] = 1.;
                    self.fx.enabled = true;
                }
            }
            if faces.is_empty() {
                return Err("GLB part contains no triangles".into());
            }
            (points, faces, uv)
        } else if shape_kind.ends_with(".obj") {
            load_obj(&shape, assets, texture.is_some() || extra)?
        } else {
            let (pos, ind) = mesh3d_primitive(&shape).ok_or_else(|| {
                format!("native Scene3D does not implement the mesh asset {shape}")
            })?;
            (pos, ind, Vec::new())
        };
        if positions.len() / 3 + self.vertices.len() > MAX_SCENE_VERTICES
            || positions.iter().any(|n| !n.is_finite() || n.abs() > 1e6)
            || uvs.iter().any(|n| !n.is_finite())
        {
            return Err("native scene exceeds the geometry or coordinate budget".into());
        }
        let x = number(el, "x", 0., 1e6)?;
        let y = number(el, "y", 0., 1e6)?;
        let z = number(el, "z", 0., 1e6)?;
        let scale = number(el, "scale", 48., 1e5)?;
        if scale <= 0. {
            return Err("Mesh3D: scale must be positive".into());
        }
        let yaw = number(el, "yaw", 0., 36_000.)?;
        let pitch = number(el, "pitch", 0., 36_000.)?;
        let roll = number(el, "roll", 0., 36_000.)?;
        let (sy, cy) = yaw.to_radians().sin_cos();
        let (sp, cp) = pitch.to_radians().sin_cos();
        let (sr, cr) = roll.to_radians().sin_cos();
        let [r, g, b, a] = if find_prop(el, "color").is_some() {
            let c = style::color_prop(el, "color").ok_or("Mesh3D needs a hex color")?;
            [c.r, c.g, c.b, c.a]
        } else {
            [255; 4]
        };
        let rgb = [r, g, b].map(|c| f32::from(c) / 255.);
        if texture.is_some() || extra {
            if uvs.len() != positions.len() / 3 * 2 || uvs.iter().any(|v| !(0.0..=1.0).contains(v))
            {
                return Err(
                    "native albedo requires an OBJ with normalized UVs on all corners".into(),
                );
            }
            for (slot, key) in [
                "albedo",
                "normalMap",
                "metallicRoughnessMap",
                "occlusionMap",
                "emissiveMap",
            ]
            .iter()
            .enumerate()
            {
                if find_prop(el, key).is_none() {
                    continue;
                }
                let name = token(el, key).ok_or("material map needs a PNG path")?;
                let path = assets.resolve_scene_asset(&name, "png", albedo::MAX_BYTES)?;
                self.charts.add(
                    self.vertices.len(),
                    slot,
                    albedo::Atlas::load(path)?,
                    uvs.clone(),
                    slot != 0,
                    -1.,
                    [1.; 3],
                )?;
            }
            if extra {
                self.fx.data[118] = 1.;
                self.fx.enabled = true;
            }
        }
        self.fx.material(
            el,
            env,
            &mut self.timeline,
            positions.len() / 3,
            a as f32 / 255.,
            &glb_alpha,
        )?;
        let offset = self.vertices.len() as u32;
        for (attr, [rough, metal, mask]) in self.fx.base[offset as usize..].iter_mut().zip(factors)
        {
            if find_prop(el, "roughness").is_none() {
                attr[2] = rough;
            }
            if find_prop(el, "metallic").is_none() {
                attr[3] = metal;
            }
            if mask > 0. {
                attr[1] = mask;
                self.fx.enabled = true;
            }
        }
        if let Some(clip) = clip {
            self.timeline.attach(
                clip,
                el,
                offset as usize,
                [
                    [
                        (cy * cr + sy * sp * sr) * scale,
                        (-cy * sr + sy * sp * cr) * scale,
                        sy * cp * scale,
                        x,
                    ],
                    [cp * sr * scale, cp * cr * scale, -sp * scale, y],
                    [
                        (-sy * cr + cy * sp * sr) * scale,
                        (sy * sr + cy * sp * cr) * scale,
                        cy * cp * scale,
                        z,
                    ],
                ],
                env,
            )?;
        }
        let index_offset = self.indices.len();
        for (i, p) in positions.chunks_exact(3).enumerate() {
            let (lx, ly, lz) = (p[0] * scale, p[1] * scale, p[2] * scale);
            let rx = lx * cr - ly * sr;
            let ry = lx * sr + ly * cr;
            let py = ry * cp - lz * sp;
            let pz = ry * sp + lz * cp;
            let xyz = [rx * cy + pz * sy + x, py + y, -rx * sy + pz * cy + z];
            self.vertices.push(Vertex {
                xyz,
                rgb: material
                    .get(i)
                    .map_or(rgb, |tint| std::array::from_fn(|j| rgb[j] * tint[j])),
                uv: [0.; 2],
            });
        }
        self.indices.extend(indices.iter().map(|&i| i + offset));
        Ok(lit.then(|| lighting::Span {
            vertices: offset as usize..self.vertices.len(),
            indices: index_offset..self.indices.len(),
            plane: (is_plane && yaw == 0. && pitch == 0. && roll == 0.).then_some(
                lighting::Plane {
                    x,
                    y,
                    z,
                    size: scale,
                },
            ),
            is_plane,
            casts_shadow,
        }))
    }

    // The browser re-reads the slices when the geometry revision changes.
    #[cfg(feature = "webgpu")]
    pub(super) fn web_packet(&self) -> (usize, serde_json::Value) {
        self.web_packet_with(true)
    }

    #[cfg(feature = "webgpu")]
    pub(super) fn web_index(&self) -> usize {
        self.index as usize
    }

    /// As `web_packet`, with `true` in place of effects the browser holds already.
    #[cfg(feature = "webgpu")]
    pub(super) fn web_packet_with(&self, effects: bool) -> (usize, serde_json::Value) {
        use serde_json::json;
        let c = self.camera.get();
        let atlas = self.atlas.as_ref().map(|a| {
            json!({
                "offset": a.rgba.as_ptr() as usize, "width": a.width, "height": a.height
            })
        });
        let effects = match (self.fx.enabled, effects) {
            (false, _) => serde_json::Value::Null,
            (true, false) => serde_json::Value::Bool(true),
            (true, true) => json!({"layout":self.fx.layout,"data":self.fx.data.as_slice(),"tree":self.fx.tree.as_ptr() as usize,"rows":self.fx.tree.len(),"buffer":self.fx.attributes.as_ptr() as usize,"opaque":self.fx.opaque,"post":self.fx.post,"passes":self.fx.passes.iter().map(|p|json!({"values":p.values,"fragment":p.fragment.as_ref().map(|s|s.to_string_lossy())})).collect::<Vec<_>>()}),
        };
        let mut packet = json!({
                "version":self.timeline.version,"moving":self.moving(),
                "vertexShader":self.pass.vertex.as_ref().map(|s|s.to_string_lossy()),
                "fragmentShader":self.pass.fragment.as_ref().map(|s|s.to_string_lossy()),
                "vertices": self.vertices.as_ptr() as usize, "vertexCount":self.vertices.len(),
                "indices": self.indices.as_ptr() as usize, "indexCount":self.indices.len(),
                "atlas": atlas, "clear": self.clear, "parallax": self.zoom_per_dip_height.as_ref().map(|s|s.get()),
                "camera":[c.x,c.y,c.z,c.yaw,c.pitch,c.fov,c.near,c.far]
            });
        packet["effects"] = effects;
        (self.index as usize, packet)
    }

    /// Names what `web_packet` would send.
    #[cfg(feature = "webgpu")]
    pub(super) fn web_key(&self) -> [u32; 12] {
        let c = self.camera.get();
        let p = self.zoom_per_dip_height.as_ref().map_or(f32::NAN, |s| s.get());
        let mut key = [self.timeline.version, u32::from(self.moving()), self.fx.layout, p.to_bits(), 0, 0, 0, 0, 0, 0, 0, 0];
        for (k, v) in key[4..].iter_mut().zip([c.x, c.y, c.z, c.yaw, c.pitch, c.fov, c.near, c.far]) {
            *k = v.to_bits();
        }
        key
    }

    /// Names the effects `web_packet` would send, which only change with a new version.
    #[cfg(feature = "webgpu")]
    pub(super) fn effects_key(&self) -> Option<[u32; 3]> {
        self.fx.enabled.then_some([self.timeline.version, self.fx.layout, self.vertices.len() as u32])
    }

    fn send_effects(&self, renderer: *mut c_void) -> bool {
        if self.fx.post {
            let sources: Vec<*const c_char> = self
                .fx
                .passes
                .iter()
                .map(|p| p.fragment.as_ref().map_or(ptr::null(), |s| s.as_ptr()))
                .collect();
            let values: Vec<f32> = self.fx.passes.iter().flat_map(|p| p.values).collect();
            if unsafe {
                UINative3D_SetPostChain(
                    renderer,
                    sources.len() as u32,
                    values.as_ptr(),
                    sources.as_ptr(),
                )
            } == 0
            {
                return false;
            }
        }
        !self.fx.enabled
            || unsafe {
                UINative3D_SetMappedEffects(
                    renderer,
                    self.fx.data.as_ptr(),
                    self.fx.attributes.as_ptr().cast(),
                    self.fx.attributes.len() as u32,
                    self.fx.opaque as u32,
                    self.fx.tree.as_ptr().cast(),
                    self.fx.tree.len() as u32,
                ) != 0
            }
    }
    fn mesh(&self) -> Mesh {
        let (albedo, tex_width, tex_height, tex_bytes) =
            self.atlas.as_ref().map_or((ptr::null(), 0, 0, 0), |tex| {
                (tex.rgba.as_ptr(), tex.width, tex.height, tex.rgba.len())
            });
        Mesh {
            vertices: self.vertices.as_ptr(),
            vertex_count: self.vertices.len() as u32,
            indices: self.indices.as_ptr(),
            index_count: self.indices.len() as u32,
            albedo,
            tex_width,
            tex_height,
            tex_bytes,
        }
    }
    fn descriptor(&mut self) -> Surface {
        Surface {
            index: self.index,
            context: (self as *mut Self).cast(),
            attach,
            resize,
            detach,
        }
    }

    pub(super) fn check_assets(
        &mut self,
        view: &ffi::UINativeView,
        info: &[ffi::UINativeContainerInfo],
        canvases: Option<&[ffi::UINativeCanvasBinding]>,
    ) -> i32 {
        // This synchronous call validates without invoking any callbacks.
        unsafe {
            match canvases {
                Some(canvases) => UINative_CheckCanvasSurfaceTreeAssets(
                    view,
                    info.as_ptr(),
                    &self.descriptor(),
                    canvases.as_ptr(),
                ),
                None => UINative_CheckSurfaceAssets(view, info.as_ptr(), &self.descriptor()),
            }
        }
    }

    pub(super) fn run(
        &mut self,
        view: &ffi::UINativeView,
        info: &[ffi::UINativeContainerInfo],
        canvases: Option<&[ffi::UINativeCanvasBinding]>,
        probe: bool,
    ) -> i32 {
        self.probe = probe;
        // Scene allocation is independent of the host Session borrowed in
        // its own callbacks. Only this UI thread dereferences these pointers.
        unsafe {
            match canvases {
                Some(canvases) => UINative_RunCanvasSurfaceTree(
                    view,
                    info.as_ptr(),
                    &self.descriptor(),
                    canvases.as_ptr(),
                ),
                None => UINative_RunSurface(view, info.as_ptr(), &self.descriptor()),
            }
        }
    }
}

fn driver_error() -> String {
    // The driver returns a stable thread-local, NUL-terminated diagnostic.
    unsafe { CStr::from_ptr(UINative3D_Error()) }
        .to_string_lossy()
        .into_owned()
}

unsafe extern "C" fn attach(context: *mut c_void, kind: i32, handle: *mut c_void) -> i32 {
    let scene = unsafe { &mut *context.cast::<Scene>() };
    let (api, name, surface) = match kind {
        WIN32 => (D3D12, "d3d12", "hwnd"),
        METAL_LAYER => (METAL, "metal", "metal-layer"),
        XLIB => (VULKAN, "vulkan", "xlib"),
        WAYLAND => (VULKAN, "vulkan", "wayland"),
        _ => {
            scene.error = Some("unsupported native Scene3D window type".into());
            return 0;
        }
    };
    if scene.uses_shadow_map() && api != D3D12 {
        scene.error = Some("directional shadow map requires D3D12 window surface".into());
        return 0;
    }
    let renderer = unsafe { UINative3D_CreateForWindow(api, kind, handle) };
    upload_renderer(scene, renderer, name, surface)
}

// Both compositor routes consume the same validated mesh packet. On
// success the caller owns the uploaded renderer through scene.context.
fn upload_renderer(scene: &mut Scene, renderer: *mut c_void, name: &str, surface: &str) -> i32 {
    if renderer.is_null() {
        scene.error = Some(driver_error());
        return 0;
    }
    let samples = [4, 2, 1]
        .into_iter()
        .find(|&n| unsafe { UINative3D_SupportsSampleCount(renderer, n) } != 0)
        .unwrap_or(1);
    let mesh = scene.mesh();
    let pass = &scene.pass;
    if (pass.vertex.is_some() || pass.fragment.is_some())
        && unsafe {
            UINative3D_SetShaderPass(
                renderer,
                pass.vertex.as_ref().map_or(ptr::null(), |s| s.as_ptr()),
                pass.fragment.as_ref().map_or(ptr::null(), |s| s.as_ptr()),
            )
        } == 0
    {
        scene.error = Some(driver_error());
        unsafe { UINative3D_Destroy(renderer) };
        return 0;
    }
    if unsafe { UINative3D_SetSampleCount(renderer, samples) } == 0
        || unsafe { UINative3D_Upload(renderer, &mesh) } == 0
        || !scene.send_effects(renderer)
    {
        scene.error = Some(driver_error());
        unsafe { UINative3D_Destroy(renderer) };
        return 0;
    }
    // The successful driver upload owns the mesh and texture bytes. This
    // scene is mounted once, so release CPU staging rather than holding a
    // duplicate of static geometry and decoded pixels for the window lifetime.
    if !scene.dynamic() && !scene.fx.enabled {
        scene.vertices = Vec::new();
        scene.indices = Vec::new();
        scene.atlas = None;
    }
    scene.context = renderer;
    if scene.probe {
        let adapter = unsafe { CStr::from_ptr(UINative3D_Adapter(renderer)) }.to_string_lossy();
        let _ = writeln!(
            std::io::stderr(),
            "native Scene3D: api={name} samples={samples} surface={surface} adapter={adapter}"
        );
    }
    1
}

unsafe extern "C" fn resize(context: *mut c_void, width: u32, height: u32) -> i32 {
    let scene = unsafe { &mut *context.cast::<Scene>() };
    let camera = scene.camera.get();
    if let Err(e) = scene.advance() {
        scene.error = Some(e);
        return 0;
    }
    let frame = (width, height, camera);
    if width == 0 || height == 0 {
        scene.last_frame = None;
        if scene.uses_shadow_map() && !scene.first_shadow_frame.get() {
            scene.error = Some("directional shadow map needs a visible initial surface".into());
            return 0;
        }
        return 1;
    }
    if scene.last_frame == Some(frame) {
        return 1;
    }
    if let Some(scale) = &scene.zoom_per_dip_height {
        if unsafe { UINative3D_Set25DScale(scene.context, scale.get() * height as f32) } == 0 {
            scene.error = Some(driver_error());
            return 0;
        }
    }
    match unsafe { UINative3D_Present(scene.context, &camera, width, height, scene.clear.as_ptr()) }
    {
        SUBMITTED => {
            scene.last_frame = Some(frame);
            scene.submitted += 1;
            if scene.uses_shadow_map() {
                scene.first_shadow_frame.set(true);
            }
            HOST_PRESENTED
        }
        SKIPPED if scene.uses_shadow_map() && !scene.first_shadow_frame.get() => {
            scene.error = Some("directional shadow map first frame was not submitted".into());
            0
        }
        SKIPPED => 1,
        _ => {
            scene.error = Some(driver_error());
            0
        }
    }
}

unsafe extern "C" fn detach(context: *mut c_void) {
    let scene = unsafe { &mut *context.cast::<Scene>() };
    unsafe { UINative3D_Destroy(scene.context) };
    scene.context = ptr::null_mut();
    scene.last_frame = None;
}

#[cfg(feature = "native-scene3d")]
#[path = "scene_overlay.rs"]
pub(super) mod overlay;
