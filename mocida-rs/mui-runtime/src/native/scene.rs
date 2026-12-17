//! Narrow, fail-closed Scene3D packet for the SDL-free desktop compositor.
//! Reuses the legacy primitives and Mode3DAux camera/transform conventions.
use super::{
    albedo, ffi, lighting, native_gltf, native_obj, only, pixel_shader, sprite3d, Assets, Element,
    Env, Expr, ExprKind, Literal, Node, PropValue, StrPart,
};
use crate::{find_prop, mesh3d_primitive};
use mui_syntax::style;
use std::cell::Cell;
use std::collections::HashSet;
use std::ffi::{c_char, c_void, CStr};
use std::io::Write;
use std::ops::Range;
use std::ptr;
use std::rc::Rc;
use std::time::Instant;
#[path = "scene_animation.rs"]
mod animation;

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

const OPAQUE: u32 = 0;
const MASK: u32 = 1;
const BLEND: u32 = 2;

#[repr(C)]
struct Draw {
    first_index: u32,
    index_count: u32,
    alpha_mode: u32,
    billboard: u32,
    opacity: f32,
    cutoff: f32,
    center: [f32; 3],
    flags: u32,
    metallic: f32,
    roughness: f32,
    normal_scale: f32,
    occlusion_strength: f32,
    atlas_origin: u32,
    atlas_extent: u32,
}
const _: [(); 64] = [(); std::mem::size_of::<Draw>()];
type TextureSpans = Vec<(Range<usize>, usize)>;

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
    fn UINative3D_Upload(context: *mut c_void, mesh: *const Mesh) -> i32;
    fn UINative3D_UploadMaterials(
        context: *mut c_void,
        mesh: *const Mesh,
        draws: *const Draw,
        count: u32,
    ) -> i32;
    fn UINative3D_SetPixelExpression(context: *mut c_void, src: *const c_char, bytes: usize)
        -> i32;
    fn UINative3D_SetShaderProgram(
        context: *mut c_void,
        stage: u32,
        src: *const c_char,
        bytes: usize,
    ) -> i32;
    fn UINative3D_SetTriangleSort(context: *mut c_void, enabled: i32) -> i32;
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

struct DynamicLight {
    bake: lighting::BakeCache,
    signals: lighting::LightSignals,
    uploaded: u64,
}

pub(super) struct Scene {
    index: i32,
    camera: Rc<Cell<Camera>>,
    // Fixed logical height keeps scale in DIPs across display changes.
    zoom_per_dip_height: Option<f32>,
    clear: [u8; 4],
    requested_samples: Option<u32>,
    texture_ceiling: Option<u32>,
    repeat_tiles: Vec<(usize, usize)>,
    vertices: Vec<Vertex>,
    indices: Vec<u32>,
    draws: Vec<Draw>,
    expression: Option<Vec<u8>>,
    programs: [Option<Vec<u8>>; 2],
    triangle_sort: bool,
    dynamic_light: Option<DynamicLight>,
    animations: Vec<animation::Animated>,
    clock_started: Option<Instant>,
    atlas: Option<albedo::Atlas>,
    context: *mut c_void,
    last_frame: Option<(u32, u32, Camera)>,
    pub(super) error: Option<String>,
    pub(super) submitted: u32,
    probe: bool,
}

#[derive(Clone, Copy)]
enum CameraField {
    X,
    Y,
    Z,
    Yaw,
    Pitch,
}

impl CameraField {
    fn signal_value(self, value: i32) -> Option<f32> {
        match self {
            // Angles are periodic: reduce before conversion even at i32 limits.
            Self::Yaw | Self::Pitch => Some((value % 360) as f32),
            Self::X | Self::Y | Self::Z if (-1_000_000..=1_000_000).contains(&value) => {
                Some(value as f32)
            }
            _ => None,
        }
    }

    fn set(self, camera: &mut Camera, value: f32) {
        match self {
            Self::X => camera.x = value,
            Self::Y => camera.y = value,
            Self::Z => camera.z = value,
            Self::Yaw => camera.yaw = value,
            Self::Pitch => camera.pitch = value,
        }
    }
}

pub(super) struct CameraSignals {
    camera: Rc<Cell<Camera>>,
    bindings: Vec<(CameraField, String)>,
    light: Option<lighting::LightSignals>,
    clocks: animation::Clocks,
}

impl CameraSignals {
    pub(super) fn update(&self, name: &str, env: &Env) {
        if let Some(light) = &self.light {
            light.update(name, env);
        }
        animation::update(&self.clocks, name, env);
        let fields = self.bindings.iter().filter(|(_, signal)| signal == name);
        if fields.clone().next().is_none() {
            return;
        }
        let Some(value) = env.get(name).and_then(|s| s.parse::<i32>().ok()) else {
            return;
        };
        let mut camera = self.camera.get();
        for (field, _) in fields {
            if let Some(n) = field.signal_value(value) {
                field.set(&mut camera, n);
            }
        }
        self.camera.set(camera);
    }
}

fn camera_field(
    el: &Element,
    name: &str,
    field: CameraField,
    integers: &HashSet<String>,
    env: &Env,
    bindings: &mut Vec<(CameraField, String)>,
) -> Result<f32, String> {
    if let Some(PropValue::Expr(Expr {
        kind: ExprKind::Ident(signal),
        ..
    })) = find_prop(el, name).map(|prop| &prop.value)
    {
        if integers.contains(signal) {
            if let Some(n) = env
                .get(signal)
                .and_then(|s| s.parse::<i32>().ok())
                .and_then(|value| field.signal_value(value))
            {
                bindings.push((field, signal.clone()));
                return Ok(n);
            }
        }
        return Err(format!(
            "Scene3D: {name} needs an in-range integer signal or a static number"
        ));
    }
    let limit = match field {
        CameraField::Yaw | CameraField::Pitch => 36_000.,
        _ => 1_000_000.,
    };
    number(el, name, 0., limit)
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

fn static_text(e: &Expr) -> Option<String> {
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

fn token(el: &Element, name: &str) -> Option<String> {
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => static_text(e),
        PropValue::Mui(_) => style::enum_member(el, name),
        _ => None,
    }
}

fn mesh_roughness(el: &Element) -> Result<(Option<f32>, Option<String>), String> {
    let mut map = if find_prop(el, "roughnessMap").is_some() {
        Some(token(el, "roughnessMap").ok_or("native roughnessMap needs a literal texture path")?)
    } else {
        None
    };
    let mut factor = None;
    if find_prop(el, "roughness").is_some() {
        if let Some(path) = token(el, "roughness") {
            if map.replace(path).is_some() {
                return Err(
                    "Mesh3D: specify roughness texture only once via roughness or roughnessMap"
                        .into(),
                );
            }
        } else {
            factor = Some(number(el, "roughness", 0.5, 1.)?);
        }
    }
    if find_prop(el, "roughnessFactor").is_some() {
        if map.is_none() || factor.is_some() {
            return Err(
                "Mesh3D: roughnessFactor needs a roughness map and no numeric roughness override"
                    .into(),
            );
        }
        factor = Some(number(el, "roughnessFactor", 1., 1.)?);
    }
    if factor.is_some_and(|value| value < 0.) {
        return Err("Mesh3D: roughness factor must be in 0..=1".into());
    }
    Ok((factor, map))
}

const MAX_SCENE_VERTICES: usize = 1_000_000;
const MAX_SCENE_INDICES: usize = 3_000_000;

fn texture_path(
    assets: &Assets,
    src: &str,
    detail: Option<u32>,
) -> Result<std::path::PathBuf, String> {
    let format = std::path::Path::new(src)
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase();
    match format.as_str() {
        "png" => assets.resolve_scene_asset(
            src,
            &format,
            if detail.is_some() {
                albedo::MAX_FILE_BYTES
            } else {
                albedo::MAX_BYTES
            },
        ),
        "jpeg" | "jpg" => assets.resolve_scene_asset(src, &format, super::native_jpeg::MAX_BYTES),
        _ => Err(
            "native albedo and normal maps require local, document-relative png/jpg/jpeg assets"
                .into(),
        ),
    }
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

impl Scene {
    pub(super) fn parse(
        el: &Element,
        index: usize,
        integers: &HashSet<String>,
        env: &Env,
        assets: &Assets,
    ) -> Result<(Self, CameraSignals), String> {
        if !matches!(super::compiled_backend(), "win32" | "appkit" | "gtk3") {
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
                "camX",
                "camY",
                "camZ",
                "yaw",
                "pitch",
                "zoom",
                "nearZ",
                "farZ",
                "msaa",
                "pixelShader",
                "vertexProgram",
                "pixelProgram",
                "transparencySort",
                "textureCeiling",
            ],
        )?;
        let shader = token(el, "shader");
        let pbr = shader.as_deref() == Some("pbr");
        if pbr && !matches!(super::compiled_backend(), "win32" | "gtk3") {
            return Err("native PBR currently requires Direct3D 12 or Vulkan".into());
        }
        let mut programs = [None, None];
        for (stage, name) in ["vertexProgram", "pixelProgram"].into_iter().enumerate() {
            if find_prop(el, name).is_some() {
                if super::compiled_backend() != "win32" {
                    return Err(format!("native {name} requires Direct3D 12"));
                }
                let path = token(el, name)
                    .ok_or_else(|| format!("Scene3D: {name} needs a literal .hlsl path"))?;
                programs[stage] = Some(pixel_shader::load_program(assets, &path)?);
            }
        }
        if programs[1].is_some() && find_prop(el, "pixelShader").is_some() {
            return Err("native Scene3D uses either pixelShader or pixelProgram, not both".into());
        }
        let triangle_sort = if find_prop(el, "transparencySort").is_some() {
            match token(el, "transparencySort").as_deref() {
                Some("object") => false,
                Some("triangle") => true,
                _ => return Err("Scene3D: transparencySort needs object or triangle".into()),
            }
        } else {
            false
        };
        let expression = if find_prop(el, "pixelShader").is_some() {
            if super::compiled_backend() != "win32" {
                return Err("native pixelShader requires Direct3D 12".into());
            }
            let path = token(el, "pixelShader")
                .ok_or("Scene3D: pixelShader needs a literal .hlsl asset path")?;
            Some(pixel_shader::load(assets, &path)?)
        } else {
            None
        };
        let mode = token(el, "mode");
        let affine = matches!(mode.as_deref(), Some("25d" | "2.5d" | "mode25d"))
            || (el.name == "Scene25D" && find_prop(el, "mode").is_none());
        if el.positional.is_some()
            || !(affine || matches!(mode.as_deref(), Some("3d" | "3daux" | "mode3daux")))
            || !matches!(shader.as_deref(), Some("unlit" | "hd2d" | "pbr"))
            || find_prop(el, "background").is_none()
        {
            return Err(
                "native Scene3D needs mode: \"3d\" or \"25d\", shader: \"unlit\", \"hd2d\" or \"pbr\", and an opaque background"
                    .into(),
            );
        }
        let zoom = number(el, "zoom", 1., 10.)?;
        if zoom < 0.02 {
            return Err("Scene3D: zoom must be in 0.02..=10".into());
        }
        let fov = (2. * (33_f32.to_radians().tan() / zoom).atan()).to_degrees();
        let near = number(el, "nearZ", 52., 10_000_000.)?;
        let far = number(el, "farZ", 10_000_000., 10_000_000.)?;
        if near < 0.001 || far <= near {
            return Err(
                "Scene3D: nearZ and farZ must satisfy 0.001 <= nearZ < farZ <= 10000000".into(),
            );
        }
        let samples = if find_prop(el, "msaa").is_some() {
            match style::f32_prop(el, "msaa") {
                Some(1.) => Some(1),
                Some(2.) => Some(2),
                Some(4.) => Some(4),
                _ => return Err("Scene3D: msaa needs a literal 1, 2 or 4".into()),
            }
        } else {
            None
        };
        let texture_ceiling = if find_prop(el, "textureCeiling").is_some() {
            let value = number(el, "textureCeiling", 512., 512.)?;
            if value < 64. || value.fract() != 0. {
                return Err("Scene3D: textureCeiling must be a whole number in 64..=512".into());
            }
            Some(value as u32)
        } else {
            None
        };
        let mut bindings = Vec::new();
        let mut bound = |name, field| camera_field(el, name, field, integers, env, &mut bindings);
        let camera = Rc::new(Cell::new(Camera {
            x: bound("camX", CameraField::X)?,
            y: bound("camY", CameraField::Y)?,
            z: bound("camZ", CameraField::Z)?,
            yaw: bound("yaw", CameraField::Yaw)?,
            pitch: bound("pitch", CameraField::Pitch)?,
            fov,
            near,
            far,
        }));
        let mut scene = Self {
            index: index as i32,
            camera: Rc::clone(&camera),
            zoom_per_dip_height: if affine {
                Some(zoom / super::metric(el, "height", 240, 1, 4096)? as f32)
            } else {
                None
            },
            clear: color(el, "background", [0, 0, 0, 255])?,
            requested_samples: samples,
            texture_ceiling,
            repeat_tiles: Vec::new(),
            vertices: Vec::new(),
            indices: Vec::new(),
            draws: Vec::new(),
            expression,
            programs,
            triangle_sort,
            dynamic_light: None,
            animations: Vec::new(),
            clock_started: None,
            atlas: None,
            context: ptr::null_mut(),
            last_frame: None,
            error: None,
            submitted: 0,
            probe: false,
        };
        if el.children.is_empty() || el.children.len() > 1024 {
            return Err("native Scene3D needs 1 to 1024 static mesh or sprite children".into());
        }
        let mut light = None;
        let mut spans = Vec::new();
        let mut textures = albedo::Textures::default();
        let mut objects = native_obj::Cache::default();
        let mut texture_spans = Vec::new();
        let mut clocks = Vec::new();
        let lit = shader.as_deref() == Some("hd2d");
        for child in &el.children {
            let Node::Element(element) = child else {
                return Err("native Scene3D requires static scene children".into());
            };
            match element.name.as_str() {
                "Mesh3D" | "Mesh" => {
                    if let Some(span) = scene.add_mesh(
                        element,
                        assets,
                        lit,
                        pbr,
                        &mut textures,
                        &mut objects,
                        &mut texture_spans,
                        integers,
                        env,
                        &mut clocks,
                    )? {
                        spans.push(span);
                    }
                }
                "Sprite3D" | "Sprite" if !lit => {
                    if let Some(sprite) = sprite3d::Sprite::parse(element, assets)? {
                        let tile = textures.add_rgba(sprite.path.clone(), true)?;
                        let billboard = match sprite.billboard {
                            sprite3d::Billboard::Fixed => 0,
                            sprite3d::Billboard::Spherical => 1,
                            sprite3d::Billboard::YAxis => 2,
                        };
                        let vertices = if billboard == 0 {
                            sprite.vertices(0., 0.)
                        } else {
                            sprite.local_vertices()
                        };
                        let start = scene.vertices.len();
                        scene.push_mesh(
                            vertices.into_iter(),
                            &sprite3d::INDICES,
                            BLEND,
                            sprite.opacity,
                            0.5,
                            billboard,
                            Some(sprite.origin),
                        )?;
                        texture_spans.push((start..scene.vertices.len(), tile));
                    }
                }
                "DirectionalLight" | "DirLight" if lit => {
                    if light.is_some() {
                        return Err("native hd2d accepts one DirectionalLight".into());
                    }
                    light = Some(lighting::Light::parse_reactive(element, integers, env)?);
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
        let mut light_binding = None;
        if lit {
            let (light, signals) = light.ok_or("native hd2d needs one DirectionalLight")?;
            if light.has_shadows()
                && bindings
                    .iter()
                    .any(|(field, _)| matches!(field, CameraField::Y))
            {
                return Err("native planar shadows require a static camY".into());
            }
            if signals.is_dynamic() {
                let bake =
                    light.prepare(&scene.vertices, &scene.indices, &spans, camera.get().y)?;
                bake.check_dynamic_budget()?;
                bake.bake_into(&light, &mut scene.vertices, &mut scene.indices)?;
                let (_, uploaded) = signals.current();
                light_binding = Some(signals.clone());
                scene.dynamic_light = Some(DynamicLight {
                    bake,
                    signals,
                    uploaded,
                });
            } else {
                light.bake(
                    &mut scene.vertices,
                    &mut scene.indices,
                    &spans,
                    camera.get().y,
                )?;
            }
        }
        if lit
            || scene
                .draws
                .iter()
                .all(|d| d.alpha_mode == OPAQUE && d.billboard == 0 && d.flags & (2 | 64) == 0)
        {
            scene.draws.clear();
        }
        if let Some(atlas) = textures.build()? {
            for (range, tile) in texture_spans {
                for vertex in &mut scene.vertices[range] {
                    vertex.uv = atlas.uv(tile, vertex.uv[0], vertex.uv[1]);
                }
            }
            for (draw_index, tile) in scene.repeat_tiles.drain(..) {
                let [origin, extent] = atlas.repeat_rect(tile);
                let draw = &mut scene.draws[draw_index];
                draw.atlas_origin = origin;
                draw.atlas_extent = extent;
            }
            scene.atlas = Some(atlas);
        }
        Ok((
            scene,
            CameraSignals {
                camera,
                bindings,
                light: light_binding,
                clocks,
            },
        ))
    }

    #[allow(clippy::too_many_arguments)]
    fn add_mesh(
        &mut self,
        el: &Element,
        assets: &Assets,
        lit: bool,
        pbr: bool,
        textures: &mut albedo::Textures,
        objects: &mut native_obj::Cache,
        texture_spans: &mut TextureSpans,
        integers: &HashSet<String>,
        env: &Env,
        clocks: &mut animation::Clocks,
    ) -> Result<Option<lighting::Span>, String> {
        only(
            el,
            &[
                "shape",
                "primitive",
                "source",
                "src",
                "model",
                "x",
                "y",
                "z",
                "scale",
                "yaw",
                "pitch",
                "roll",
                "color",
                "albedo",
                "castsShadow",
                "visible",
                "opacity",
                "alphaMode",
                "alphaCutoff",
                "part",
                "metallic",
                "roughness",
                "roughnessMap",
                "roughnessFactor",
                "clip",
                "timeMs",
                "looping",
                "play",
                "textureDetail",
                "textureWrap",
                "normal",
                "normalScale",
                "alphaCutout",
                "doubleSided",
            ],
        )?;
        let pos = el.positional.as_ref();
        let mut names = ["shape", "primitive", "source", "src", "model"]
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
        .ok_or("Mesh3D requires a static primitive, OBJ, glTF or GLB path")?;
        let shape_kind = shape.to_ascii_lowercase();
        let is_obj = shape_kind.ends_with(".obj");
        let is_gltf = shape_kind.ends_with(".gltf") || shape_kind.ends_with(".glb");
        let animate = animation::requested(el);
        if animate && !is_gltf {
            return Err("native Mesh3D animation requires glTF or GLB".into());
        }
        let is_plane = matches!(shape_kind.as_str(), "plane" | "quad" | "ground");
        if lit
            && (is_obj
                || is_gltf
                || [
                    "albedo",
                    "normal",
                    "alphaMode",
                    "alphaCutout",
                    "alphaCutoff",
                    "opacity",
                ]
                .iter()
                .any(|key| find_prop(el, key).is_some()))
        {
            return Err("native hd2d currently lights opaque color-only primitives".into());
        }
        if !lit && find_prop(el, "castsShadow").is_some() {
            return Err("native primitive castsShadow requires shader: hd2d".into());
        }
        let casts_shadow = lit && lighting::flag(el, "castsShadow", !is_plane)?;
        if is_plane && casts_shadow {
            return Err("native horizontal planes receive shadows; they do not cast them".into());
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
        let transform = move |p: [f32; 3]| {
            let (lx, ly, lz) = (p[0] * scale, p[1] * scale, p[2] * scale);
            let rx = lx * cr - ly * sr;
            let ry = lx * sr + ly * cr;
            let py = ry * cp - lz * sp;
            let pz = ry * sp + lz * cp;
            [rx * cy + pz * sy + x, py + y, -rx * sy + pz * cy + z]
        };
        let metallic = if find_prop(el, "metallic").is_some() {
            Some(number(el, "metallic", 0., 1.)?)
        } else {
            None
        };
        let (roughness, roughness_name) = mesh_roughness(el)?;
        if roughness_name.is_some() {
            if !is_obj {
                return Err(
                    "native roughness maps need an OBJ mesh; glTF reads its own material maps"
                        .into(),
                );
            }
            if !pbr {
                return Err("native OBJ roughness maps require shader: pbr".into());
            }
        }
        if metallic.is_some_and(|x| x < 0.) || (!pbr && (metallic.is_some() || roughness.is_some()))
        {
            return Err(
                "Mesh3D: metallic and roughness need shader: pbr and factors in 0..=1".into(),
            );
        }
        let rgba = if lit {
            color(el, "color", [255; 4])?
        } else if find_prop(el, "color").is_some() {
            let c =
                style::color_prop(el, "color").ok_or("Mesh3D: color needs a literal hex color")?;
            [c.r, c.g, c.b, c.a]
        } else {
            [255; 4]
        }
        .map(|c| f32::from(c) / 255.);
        let opacity = number(el, "opacity", 1., 1.)? * rgba[3];
        if opacity < 0. {
            return Err("Mesh3D: opacity must be in 0..=1".into());
        }
        if find_prop(el, "visible").is_some() {
            match style::bool_prop(el, "visible") {
                Some(true) => (),
                Some(false) => return Ok(None),
                None => return Err("Mesh3D: visible must be literal true or false".into()),
            }
        }

        if find_prop(el, "doubleSided").is_some()
            && style::bool_prop(el, "doubleSided") != Some(true)
        {
            return Err("native Scene3D currently renders both sides of a mesh".into());
        }
        if is_gltf {
            if [
                "alphaMode",
                "alphaCutoff",
                "albedo",
                "normal",
                "normalScale",
                "textureDetail",
                "textureWrap",
                "alphaCutout",
            ]
            .iter()
            .any(|key| find_prop(el, key).is_some())
            {
                return Err(
                    "native glTF reads alpha mode, cutoff and albedo from its materials".into(),
                );
            }
            let part = if find_prop(el, "part").is_some() {
                token(el, "part").ok_or("Mesh3D: part needs a literal glTF node name")?
            } else {
                String::new()
            };
            let mut animated = if animate {
                Some(animation::Animated::new(
                    native_gltf::load_model(&shape, assets)?,
                    el,
                    env,
                    integers,
                    clocks,
                    transform,
                )?)
            } else {
                None
            };
            let static_model = if animate {
                Vec::new()
            } else {
                native_gltf::load(&shape, assets)?
            };
            let primitives = animated
                .as_ref()
                .map_or(static_model.as_slice(), |a| a.model.primitives.as_slice());
            let mut ranges = Vec::new();
            let mut found = false;
            for (ordinal, primitive) in primitives
                .iter()
                .enumerate()
                .filter(|(_, p)| p.matches(&part))
            {
                found = true;
                // The native batch currently disables culling for all materials.
                let _authored_double_sided = primitive.double_sided;
                let ignore_texture_alpha = primitive.alpha == native_gltf::Alpha::Opaque;
                let (mode, cutoff, material_opacity) = match primitive.alpha {
                    native_gltf::Alpha::Opaque => {
                        (if opacity < 1. { BLEND } else { OPAQUE }, 0.5, 1.)
                    }
                    native_gltf::Alpha::Mask(cutoff) => (MASK, cutoff, primitive.rgba[3]),
                    native_gltf::Alpha::Blend => (BLEND, 0.5, primitive.rgba[3]),
                };
                let maps = &primitive.maps;
                let advanced = maps.has_textures() || maps.emissive_factor.iter().any(|&v| v > 0.);
                if advanced && !pbr {
                    return Err("native glTF PBR maps require Scene3D shader: pbr".into());
                }
                let (tile, map_flags) = if advanced {
                    let (tile, flags) = textures.add_pbr(
                        primitive
                            .png
                            .as_ref()
                            .map(|png| (&png.key, png.bytes.as_ref())),
                        [
                            &maps.metallic_roughness,
                            &maps.normal,
                            &maps.occlusion,
                            &maps.emissive,
                        ]
                        .map(|map| map.as_ref().map(|png| (&png.key, png.bytes.as_ref()))),
                        maps.emissive_factor,
                    )?;
                    (Some(tile), flags)
                } else {
                    (
                        primitive
                            .png
                            .as_ref()
                            .map(|png| {
                                let (key, bytes) = (&png.key, png.bytes.as_ref());
                                textures.add_encoded(key.clone(), bytes)
                            })
                            .transpose()?,
                        0,
                    )
                };
                let rgb = [
                    rgba[0] * primitive.rgba[0],
                    rgba[1] * primitive.rgba[1],
                    rgba[2] * primitive.rgba[2],
                ];
                let start = self.vertices.len();
                let positions = animated
                    .as_ref()
                    .and_then(|a| a.pose.get(ordinal))
                    .unwrap_or(&primitive.positions);
                let vertices = positions.iter().copied().enumerate().map(|(i, p)| Vertex {
                    xyz: transform(p),
                    rgb,
                    uv: primitive.uvs.as_ref().map_or([0.; 2], |uv| uv[i]),
                });
                self.push_mesh(
                    vertices,
                    &primitive.indices,
                    mode,
                    opacity * material_opacity,
                    cutoff,
                    0,
                    None,
                )?;
                if animate {
                    ranges.push((ordinal, start..self.vertices.len(), self.draws.len() - 1));
                }
                let draw = self.draws.last_mut().unwrap();
                if ignore_texture_alpha {
                    draw.flags |= 1;
                }
                if pbr && !primitive.unlit {
                    draw.flags |= 2 | map_flags;
                    draw.normal_scale = maps.normal_scale;
                    draw.occlusion_strength = maps.occlusion_strength;
                    draw.metallic = metallic.unwrap_or(primitive.metallic);
                    draw.roughness = roughness.unwrap_or(primitive.roughness);
                }
                if let Some(tile) = tile {
                    texture_spans.push((start..self.vertices.len(), tile));
                }
            }
            if !found {
                return Err(format!("native glTF has no node part {part}"));
            }
            if let Some(mut animation) = animated.take() {
                animation.parts = ranges;
                self.animations.push(animation);
            }
            return Ok(None);
        }
        if find_prop(el, "part").is_some() {
            return Err("native Mesh3D part requires a glTF or GLB asset".into());
        }
        let cutout_alias = lighting::flag(el, "alphaCutout", false)?;
        if cutout_alias && find_prop(el, "alphaMode").is_some() {
            return Err("native Mesh3D uses either alphaCutout or alphaMode, not both".into());
        }
        let mode = if cutout_alias {
            MASK
        } else if find_prop(el, "alphaMode").is_some() {
            match token(el, "alphaMode").as_deref() {
                Some("opaque") if opacity == 1. => OPAQUE,
                Some("mask") => MASK,
                Some("blend") => BLEND,
                _ => return Err("Mesh3D: alphaMode needs opaque (opacity 1), mask or blend".into()),
            }
        } else if opacity < 1. {
            BLEND
        } else {
            OPAQUE
        };
        let cutoff = number(el, "alphaCutoff", 0.5, 1.)?;
        if cutoff < 0. || (mode != MASK && find_prop(el, "alphaCutoff").is_some()) {
            return Err("Mesh3D: alphaCutoff must be in 0..=1 and needs alphaMode: mask".into());
        }
        let texture_name = if find_prop(el, "albedo").is_some() {
            Some(token(el, "albedo").ok_or("native albedo needs a literal texture path")?)
        } else {
            None
        };
        let normal_name = if find_prop(el, "normal").is_some() {
            if !pbr {
                return Err("native OBJ normal maps require shader: pbr".into());
            }
            Some(token(el, "normal").ok_or("native normal needs a literal texture path")?)
        } else {
            None
        };
        let normal_scale = number(el, "normalScale", 1., 16.)?;
        if normal_scale < 0. || (find_prop(el, "normalScale").is_some() && normal_name.is_none()) {
            return Err("Mesh3D: normalScale needs a normal map and a value in 0..=16".into());
        }
        let textured = texture_name.is_some() || normal_name.is_some() || roughness_name.is_some();
        let repeat = if find_prop(el, "textureWrap").is_some() {
            if !textured {
                return Err("Mesh3D: textureWrap needs a texture".into());
            }
            match token(el, "textureWrap").as_deref() {
                Some("clamp") => false,
                Some("repeat") => true,
                _ => return Err("native Mesh3D textureWrap must be clamp or repeat".into()),
            }
        } else {
            false
        };
        let detail = if find_prop(el, "textureDetail").is_some() {
            let requested = number(el, "textureDetail", 512., 8192.)?;
            if requested < 64. || requested.fract() != 0. || !textured {
                return Err(
                    "native Mesh3D textureDetail needs a texture and an integer in 64..=8192"
                        .into(),
                );
            }
            if requested > 512. && self.texture_ceiling.is_none() {
                return Err("native Mesh3D textureDetail above 512 needs an explicit Scene3D textureCeiling".into());
            }
            Some((requested as u32).min(self.texture_ceiling.unwrap_or(512)))
        } else {
            self.texture_ceiling
        };
        let obj;
        let primitive;
        let (positions, indices, uvs): (&[f32], &[u32], &[f32]) = if is_obj {
            obj = objects.load(&shape, assets, textured, repeat, texture_name.is_some())?;
            (&obj.positions, &obj.indices, &obj.uvs)
        } else {
            primitive = mesh3d_primitive(&shape).ok_or_else(|| {
                format!("native Scene3D does not implement the mesh asset {shape}")
            })?;
            (&primitive.0, &primitive.1, &[])
        };
        if positions.iter().any(|n| !n.is_finite() || n.abs() > 1e6) {
            return Err("native scene exceeds the geometry or coordinate budget".into());
        }
        if textured && uvs.len() != positions.len() / 3 * 2 {
            return Err("native albedo requires a valid OBJ UV index for each face corner".into());
        }
        let albedo_path = texture_name
            .as_deref()
            .map(|p| texture_path(assets, p, detail))
            .transpose()?;
        let roughness_path = roughness_name
            .as_deref()
            .map(|path| texture_path(assets, path, detail))
            .transpose()?;
        let normal_path = normal_name
            .as_deref()
            .map(|path| texture_path(assets, path, detail))
            .transpose()?;
        let (tile, map_flags) = if normal_path.is_some() || roughness_path.is_some() {
            let (tile, flags) = textures.add_obj_material(
                albedo_path.as_deref(),
                roughness_path.as_deref(),
                normal_path.as_deref(),
                mode != OPAQUE,
                detail,
                repeat,
            )?;
            (Some(tile), flags)
        } else if let Some(path) = albedo_path {
            (
                Some(textures.add_file(path, mode != OPAQUE, detail, repeat)?),
                0,
            )
        } else {
            (None, 0)
        };
        let start = self.vertices.len();
        let first_index = self.indices.len();
        let vertices = positions.chunks_exact(3).enumerate().map(|(i, p)| Vertex {
            xyz: transform([p[0], p[1], p[2]]),
            rgb: [rgba[0], rgba[1], rgba[2]],
            uv: tile.map_or([0.; 2], |_| [uvs[i * 2], uvs[i * 2 + 1]]),
        });
        self.push_mesh(vertices, indices, mode, opacity, cutoff, 0, None)?;
        if pbr {
            let draw = self.draws.last_mut().unwrap();
            draw.flags |= 2 | map_flags;
            draw.normal_scale = normal_scale;
            draw.metallic = metallic.unwrap_or(0.);
            draw.roughness = roughness.unwrap_or(if roughness_path.is_some() { 1. } else { 0.5 });
        }
        if let Some(tile) = tile {
            if repeat {
                let idx = self.draws.len() - 1;
                self.draws[idx].flags |= 64;
                self.repeat_tiles.push((idx, tile));
            } else {
                texture_spans.push((start..self.vertices.len(), tile));
            }
        }
        Ok(lit.then(|| lighting::Span {
            vertices: start..self.vertices.len(),
            indices: first_index..self.indices.len(),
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

    #[allow(clippy::too_many_arguments)]
    fn push_mesh(
        &mut self,
        vertices: impl ExactSizeIterator<Item = Vertex>,
        indices: &[u32],
        alpha_mode: u32,
        opacity: f32,
        cutoff: f32,
        billboard: u32,
        anchor: Option<[f32; 3]>,
    ) -> Result<(), String> {
        if vertices.len() == 0
            || self.vertices.len() + vertices.len() > MAX_SCENE_VERTICES
            || self.indices.len() + indices.len() > MAX_SCENE_INDICES
            || self.draws.len() >= 4096
        {
            return Err("native Scene3D exceeds the geometry or draw budget".into());
        }
        let base = self.vertices.len() as u32;
        let first_index = self.indices.len() as u32;
        let mut min = [f32::INFINITY; 3];
        let mut max = [f32::NEG_INFINITY; 3];
        for vertex in vertices {
            for (i, &point) in vertex.xyz.iter().enumerate() {
                if !point.is_finite() || point.abs() > 1e10 {
                    return Err("native scene exceeds the transformed coordinate budget".into());
                }
                min[i] = min[i].min(point);
                max[i] = max[i].max(point);
            }
            self.vertices.push(vertex);
        }
        self.indices.extend(indices.iter().map(|i| base + i));
        let center = anchor.unwrap_or_else(|| std::array::from_fn(|i| (min[i] + max[i]) * 0.5));
        self.draws.push(Draw {
            first_index,
            index_count: indices.len() as u32,
            alpha_mode,
            billboard,
            opacity,
            cutoff,
            center,
            flags: 0,
            metallic: 0.,
            roughness: 0.5,
            normal_scale: 1.,
            occlusion_strength: 1.,
            atlas_origin: 0,
            atlas_extent: 0,
        });
        Ok(())
    }

    fn upload(&self, renderer: *mut c_void) -> Result<(), String> {
        let (albedo, tex_width, tex_height, tex_bytes) =
            self.atlas.as_ref().map_or((ptr::null(), 0, 0, 0), |tex| {
                (tex.rgba.as_ptr(), tex.width, tex.height, tex.rgba.len())
            });
        let mesh = Mesh {
            vertices: self.vertices.as_ptr(),
            vertex_count: self.vertices.len() as u32,
            indices: self.indices.as_ptr(),
            index_count: self.indices.len() as u32,
            albedo,
            tex_width,
            tex_height,
            tex_bytes,
        };
        let ok = unsafe {
            if self.draws.is_empty() {
                UINative3D_Upload(renderer, &mesh)
            } else {
                UINative3D_UploadMaterials(
                    renderer,
                    &mesh,
                    self.draws.as_ptr(),
                    self.draws.len() as u32,
                )
            }
        };
        if ok != 0 {
            Ok(())
        } else {
            Err(driver_error())
        }
    }

    fn refresh_geometry(&mut self) -> Result<(), String> {
        let mut changed = false;
        let elapsed = self.clock_started.map_or(0, |clock| {
            ((clock.elapsed().as_millis().min(u128::from(u64::MAX)) as u64) / 33) * 33
        });
        for animation in &mut self.animations {
            changed |= animation.sample(elapsed, &mut self.vertices, &mut self.draws)?;
        }
        if let Some(dynamic) = &mut self.dynamic_light {
            let (light, revision) = dynamic.signals.current();
            if revision != dynamic.uploaded {
                dynamic
                    .bake
                    .bake_into(&light, &mut self.vertices, &mut self.indices)?;
                dynamic.uploaded = revision;
                changed = true;
            }
        }
        if changed {
            self.upload(self.context)?;
            self.last_frame = None;
        }
        Ok(())
    }

    pub(super) fn autoplay(&self) -> bool {
        self.animations.iter().any(|a| a.play)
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
        self.clock_started = (!probe && self.autoplay()).then(Instant::now);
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
    let renderer = unsafe { UINative3D_CreateForWindow(api, kind, handle) };
    if renderer.is_null() {
        scene.error = Some(driver_error());
        return 0;
    }
    let samples = scene.requested_samples.unwrap_or_else(|| {
        [4, 2, 1]
            .into_iter()
            .find(|&n| unsafe { UINative3D_SupportsSampleCount(renderer, n) } != 0)
            .unwrap_or(1)
    });
    let init = || -> Result<(), String> {
        let ok = unsafe { UINative3D_SetSampleCount(renderer, samples) } != 0
            && unsafe { UINative3D_SetTriangleSort(renderer, i32::from(scene.triangle_sort)) } != 0
            && scene.expression.as_ref().map_or(true, |src| unsafe {
                UINative3D_SetPixelExpression(renderer, src.as_ptr().cast(), src.len()) != 0
            })
            && scene.programs.iter().enumerate().all(|(stage, program)| {
                program.as_ref().map_or(true, |src| unsafe {
                    UINative3D_SetShaderProgram(
                        renderer,
                        stage as u32,
                        src.as_ptr().cast(),
                        src.len(),
                    ) != 0
                })
            });
        if !ok {
            return Err(driver_error());
        }
        scene.upload(renderer)
    };
    if let Err(error) = init() {
        scene.error = Some(error);
        unsafe { UINative3D_Destroy(renderer) };
        return 0;
    }
    if scene.dynamic_light.is_none() && scene.animations.is_empty() {
        scene.vertices = Vec::new();
        scene.indices = Vec::new();
        scene.draws = Vec::new();
        scene.atlas = None;
    }
    scene.expression = None;
    scene.programs = [None, None];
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
    let frame = (width, height, camera);
    if width == 0 || height == 0 {
        scene.last_frame = None;
        return 1;
    }
    if let Err(error) = scene.refresh_geometry() {
        scene.error = Some(error);
        return 0;
    }
    if scene.last_frame == Some(frame) {
        return 1;
    }
    if let Some(scale) = scene.zoom_per_dip_height {
        if unsafe { UINative3D_Set25DScale(scene.context, scale * height as f32) } == 0 {
            scene.error = Some(driver_error());
            return 0;
        }
    }
    match unsafe { UINative3D_Present(scene.context, &camera, width, height, scene.clear.as_ptr()) }
    {
        SUBMITTED => {
            scene.last_frame = Some(frame);
            scene.submitted += 1;
            HOST_PRESENTED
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
