//! Narrow, fail-closed Scene3D packet for the SDL-free desktop compositor.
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
    index: i32,
    camera: Rc<Cell<Camera>>,
    // Fixed logical height keeps scale in DIPs across display changes.
    zoom_per_dip_height: Option<f32>,
    clear: [u8; 4],
    requested_samples: Option<u32>,
    vertices: Vec<Vertex>,
    indices: Vec<u32>,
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
}

impl CameraSignals {
    pub(super) fn update(&self, name: &str, env: &Env) {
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
            ],
        )?;
        let shader = token(el, "shader");
        let mode = token(el, "mode");
        let affine = matches!(mode.as_deref(), Some("25d" | "2.5d" | "mode25d"))
            || (el.name == "Scene25D" && find_prop(el, "mode").is_none());
        if el.positional.is_some()
            || !(affine || matches!(mode.as_deref(), Some("3d" | "3daux" | "mode3daux")))
            || !matches!(shader.as_deref(), Some("unlit" | "hd2d"))
            || find_prop(el, "background").is_none()
        {
            return Err(
                "native Scene3D needs mode: \"3d\" or \"25d\", shader: \"unlit\" or \"hd2d\", and an opaque background"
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
            vertices: Vec::new(),
            indices: Vec::new(),
            atlas: None,
            context: ptr::null_mut(),
            last_frame: None,
            error: None,
            submitted: 0,
            probe: false,
        };
        if el.children.is_empty() || el.children.len() > 128 {
            return Err("native Scene3D needs 1 to 128 static Mesh3D children".into());
        }
        let mut light = None;
        let mut spans = Vec::new();
        let mut textures = albedo::Textures::default();
        let mut texture_spans = Vec::new();
        let lit = shader.as_deref() == Some("hd2d");
        for child in &el.children {
            let Node::Element(element) = child else {
                return Err("native Scene3D requires static scene children".into());
            };
            match element.name.as_str() {
                "Mesh3D" | "Mesh" => {
                    let start = scene.vertices.len();
                    let (span, texture) = scene.add_mesh(element, assets, lit, &mut textures)?;
                    if let Some(span) = span {
                        spans.push(span);
                    }
                    if let Some(tile) = texture {
                        texture_spans.push((start..scene.vertices.len(), tile));
                    }
                }
                "DirectionalLight" | "DirLight" if lit => {
                    if light.is_some() {
                        return Err("native hd2d accepts one DirectionalLight".into());
                    }
                    light = Some(lighting::Light::parse(element)?);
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
        if lit {
            let light = light.ok_or("native hd2d needs one DirectionalLight")?;
            if light.has_shadows()
                && bindings
                    .iter()
                    .any(|(field, _)| matches!(field, CameraField::Y))
            {
                return Err("native planar shadows require a static camY".into());
            }
            light.bake(
                &mut scene.vertices,
                &mut scene.indices,
                &spans,
                camera.get().y,
            )?;
        }
        if let Some(atlas) = textures.build() {
            for (range, tile) in texture_spans {
                for vertex in &mut scene.vertices[range] {
                    vertex.uv = atlas.uv(tile, vertex.uv[0], vertex.uv[1]);
                }
            }
            scene.atlas = Some(atlas);
        }
        Ok((scene, CameraSignals { camera, bindings }))
    }

    fn add_mesh(
        &mut self,
        el: &Element,
        assets: &Assets,
        lit: bool,
        textures: &mut albedo::Textures,
    ) -> Result<(Option<lighting::Span>, Option<usize>), String> {
        only(
            el,
            &[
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
                "albedo",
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
        if lit && (shape_kind.ends_with(".obj") || find_prop(el, "albedo").is_some()) {
            return Err("native hd2d currently lights opaque color-only primitives".into());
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
        let (positions, indices, uvs) = if shape_kind.ends_with(".obj") {
            load_obj(&shape, assets, texture.is_some())?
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
        let [r, g, b, _] = color(el, "color", [255; 4])?;
        let rgb = [r, g, b].map(|c| f32::from(c) / 255.);
        if find_prop(el, "visible").is_some() {
            match style::bool_prop(el, "visible") {
                Some(true) => (),
                Some(false) => return Ok((None, None)),
                None => return Err("Mesh3D: visible must be literal true or false".into()),
            }
        }
        let tile = if let Some(src) = texture {
            if uvs.len() != positions.len() / 3 * 2
                || uvs.iter().any(|&n| !(0.0..=1.0).contains(&n))
            {
                return Err(
                    "native albedo requires an OBJ with normalized UVs on all corners".into(),
                );
            }
            let path = assets.resolve_scene_asset(&src, "png", albedo::MAX_BYTES)?;
            Some(textures.add(path)?)
        } else {
            None
        };
        let offset = self.vertices.len() as u32;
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
                rgb,
                uv: tile.map_or([0.; 2], |_| [uvs[i * 2], uvs[i * 2 + 1]]),
            });
        }
        self.indices.extend(indices.iter().map(|&i| i + offset));
        let span = lit.then(|| lighting::Span {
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
        });
        Ok((span, tile))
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
    let (albedo, tex_width, tex_height, tex_bytes) =
        scene.atlas.as_ref().map_or((ptr::null(), 0, 0, 0), |tex| {
            (tex.rgba.as_ptr(), tex.width, tex.height, tex.rgba.len())
        });
    let mesh = Mesh {
        vertices: scene.vertices.as_ptr(),
        vertex_count: scene.vertices.len() as u32,
        indices: scene.indices.as_ptr(),
        index_count: scene.indices.len() as u32,
        albedo,
        tex_width,
        tex_height,
        tex_bytes,
    };
    if unsafe { UINative3D_SetSampleCount(renderer, samples) } == 0
        || unsafe { UINative3D_Upload(renderer, &mesh) } == 0
    {
        scene.error = Some(driver_error());
        unsafe { UINative3D_Destroy(renderer) };
        return 0;
    }
    // The successful driver upload owns the mesh and texture bytes. This
    // scene is mounted once, so release CPU staging rather than holding a
    // duplicate of static geometry and decoded pixels for the window lifetime.
    scene.vertices = Vec::new();
    scene.indices = Vec::new();
    scene.atlas = None;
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
