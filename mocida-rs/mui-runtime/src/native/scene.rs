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
    clear: [u8; 4],
    vertices: Vec<Vertex>,
    indices: Vec<u32>,
    atlas: Option<albedo::Atlas>,
    context: *mut c_void,
    last_frame: Option<(u32, u32, Camera)>,
    pub(super) error: Option<String>,
    pub(super) submitted: u32,
    probe: bool,
}

pub(super) struct CameraSignals {
    camera: Rc<Cell<Camera>>,
    yaw: Option<String>,
    pitch: Option<String>,
}

impl CameraSignals {
    pub(super) fn update(&self, name: &str, env: &Env) {
        let yaw = self.yaw.as_deref() == Some(name);
        let pitch = self.pitch.as_deref() == Some(name);
        if !yaw && !pitch {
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
        self.camera.set(camera);
    }
}

fn camera_angle(
    el: &Element,
    name: &str,
    integers: &HashSet<String>,
    env: &Env,
) -> Result<(f32, Option<String>), String> {
    if let Some(PropValue::Expr(Expr {
        kind: ExprKind::Ident(signal),
        ..
    })) = find_prop(el, name).map(|prop| &prop.value)
    {
        if integers.contains(signal) {
            if let Some(n) = env.get(signal).and_then(|s| s.parse::<i32>().ok()) {
                return Ok(((n % 360) as f32, Some(signal.clone())));
            }
        }
        return Err(format!(
            "Scene3D: {name} needs an integer signal or a static angle"
        ));
    }
    Ok((number(el, name, 0., 36_000.)?, None))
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

struct Geometry {
    positions: Vec<f32>,
    indices: Vec<u32>,
    uvs: Vec<f32>,
    normals: Option<Vec<[f32; 3]>>,
}

fn obj_index(raw: Option<&str>, count: usize) -> Option<usize> {
    let raw = raw?.parse::<i32>().ok()?;
    if raw == 0 {
        return None;
    }
    let index = if raw < 0 {
        (count as i32).checked_add(raw)?
    } else {
        raw - 1
    };
    let index = usize::try_from(index).ok()?;
    (index < count).then_some(index)
}

fn obj_normal(fields: &mut std::str::SplitWhitespace<'_>) -> Option<[f32; 3]> {
    let normal: [f32; 3] = [
        fields.next()?.parse().ok()?,
        fields.next()?.parse().ok()?,
        fields.next()?.parse().ok()?,
    ];
    if fields.next().is_some() || normal.iter().any(|n| !n.is_finite() || n.abs() > 1e6) {
        return None;
    }
    lighting::normalize(normal)
}

fn load_obj(src: &str, assets: &Assets, textured: bool, lit: bool) -> Result<Geometry, String> {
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
    let mut uv_count = 0_usize;
    let mut normal_table = Vec::new();
    let mut corner_normals = Vec::new();
    for line in source.lines() {
        let mut fields = line.split_whitespace();
        match fields.next() {
            Some("vt") => uv_count += 1,
            Some("vn") if lit => {
                normal_table.push(
                    obj_normal(&mut fields)
                        .ok_or("native lit OBJ requires finite nonzero normals")?,
                );
            }
            None | Some("v" | "vn" | "o" | "g" | "s") => (),
            Some(tag) if tag.starts_with('#') => (),
            Some("f") if fields.clone().count() == 3 => {
                if textured || lit {
                    for corner in fields {
                        let mut attributes = corner.split('/');
                        let _position = attributes.next();
                        let uv = attributes.next();
                        let normal = attributes.next();
                        if attributes.next().is_some() {
                            return Err(
                                "native OBJ accepts v/vt/vn triangle corner attributes".into()
                            );
                        }
                        if textured && obj_index(uv, uv_count).is_none() {
                            return Err(
                                "native albedo requires a valid OBJ UV index for each face corner"
                                    .into(),
                            );
                        }
                        if lit {
                            let i = obj_index(normal, normal_table.len()).ok_or(
                                "native lit OBJ requires a valid normal index for each face corner",
                            )?;
                            corner_normals.push(normal_table[i]);
                        }
                    }
                }
            }
            _ => return Err("native OBJ requires triangle faces and no external materials".into()),
        }
    }
    let (positions, indices, uvs) =
        mesh3d_parse_obj(&source).ok_or_else(|| format!("invalid or empty native OBJ {src}"))?;
    if lit && corner_normals.len() != positions.len() / 3 {
        return Err("native OBJ normal and position counts differ".into());
    }
    Ok(Geometry {
        positions,
        indices,
        uvs,
        normals: lit.then_some(corner_normals),
    })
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
            ],
        )?;
        let shader = token(el, "shader");
        if el.positional.is_some()
            || !matches!(
                token(el, "mode").as_deref(),
                Some("3d" | "3daux" | "mode3daux")
            )
            || !matches!(shader.as_deref(), Some("unlit" | "hd2d"))
            || find_prop(el, "background").is_none()
        {
            return Err(
                "native Scene3D needs mode: \"3d\", shader: \"unlit\" or \"hd2d\", and an opaque background"
                    .into(),
            );
        }
        let zoom = number(el, "zoom", 1., 10.)?;
        if zoom < 0.02 {
            return Err("Scene3D: zoom must be in 0.02..=10".into());
        }
        let fov = (2. * (33_f32.to_radians().tan() / zoom).atan()).to_degrees();
        let (yaw, yaw_signal) = camera_angle(el, "yaw", integers, env)?;
        let (pitch, pitch_signal) = camera_angle(el, "pitch", integers, env)?;
        let camera = Rc::new(Cell::new(Camera {
            x: number(el, "camX", 0., 1e6)?,
            y: number(el, "camY", 0., 1e6)?,
            z: number(el, "camZ", 0., 1e6)?,
            yaw,
            pitch,
            fov,
            near: 52., // same non-FPS near plane as UIScene3D_Render
            far: 10_000_000.,
        }));
        let mut scene = Self {
            index: index as i32,
            camera: Rc::clone(&camera),
            clear: color(el, "background", [0, 0, 0, 255])?,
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
        let lit = shader.as_deref() == Some("hd2d");
        for child in &el.children {
            let Node::Element(element) = child else {
                return Err("native Scene3D requires static scene children".into());
            };
            match element.name.as_str() {
                "Mesh3D" | "Mesh" => {
                    if let Some(span) = scene.add_mesh(element, assets, lit)? {
                        spans.push(span);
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
            light.bake(
                &mut scene.vertices,
                &mut scene.indices,
                &spans,
                camera.get().y,
            )?;
        }
        Ok((
            scene,
            CameraSignals {
                camera,
                yaw: yaw_signal,
                pitch: pitch_signal,
            },
        ))
    }

    fn add_mesh(
        &mut self,
        el: &Element,
        assets: &Assets,
        lit: bool,
    ) -> Result<Option<lighting::Span>, String> {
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
        let Geometry {
            positions,
            indices,
            uvs,
            mut normals,
        } = if shape_kind.ends_with(".obj") {
            load_obj(&shape, assets, texture.is_some(), lit)?
        } else {
            let (positions, indices) = mesh3d_primitive(&shape).ok_or_else(|| {
                format!("native Scene3D does not implement the mesh asset {shape}")
            })?;
            Geometry {
                positions,
                indices,
                uvs: Vec::new(),
                normals: None,
            }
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
                Some(false) => return Ok(None),
                None => return Err("Mesh3D: visible must be literal true or false".into()),
            }
        }
        let atlas = if let Some(src) = texture {
            if uvs.len() != positions.len() / 3 * 2
                || uvs.iter().any(|&n| !(0.0..=1.0).contains(&n))
            {
                return Err(
                    "native albedo requires an OBJ with normalized UVs on all corners".into(),
                );
            }
            let path = assets.resolve_scene_asset(&src, "png", albedo::MAX_BYTES)?;
            if let Some(existing) = &self.atlas {
                if existing.path != path {
                    return Err("native Scene3D currently supports one distinct albedo PNG".into());
                }
            } else {
                self.atlas = Some(albedo::Atlas::load(path)?);
            }
            self.atlas.as_ref()
        } else {
            None
        };
        let rotate = |[lx, ly, lz]: [f32; 3]| {
            let rx = lx * cr - ly * sr;
            let ry = lx * sr + ly * cr;
            let py = ry * cp - lz * sp;
            let pz = ry * sp + lz * cp;
            [rx * cy + pz * sy, py, -rx * sy + pz * cy]
        };
        if let Some(normals) = &mut normals {
            for n in normals {
                *n = rotate(*n);
            }
        }
        let offset = self.vertices.len() as u32;
        let index_offset = self.indices.len();
        for (i, p) in positions.chunks_exact(3).enumerate() {
            let [vx, vy, vz] = rotate([p[0] * scale, p[1] * scale, p[2] * scale]);
            let xyz = [vx + x, vy + y, vz + z];
            self.vertices.push(Vertex {
                xyz,
                rgb,
                uv: atlas.map_or([0.; 2], |tex| tex.uv(uvs[i * 2], uvs[i * 2 + 1])),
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
            normals,
            casts_shadow,
        }))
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
                    view, info.as_ptr(), &self.descriptor(), canvases.as_ptr(),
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
                    view, info.as_ptr(), &self.descriptor(), canvases.as_ptr(),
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
    let samples = [4, 2, 1]
        .into_iter()
        .find(|&n| unsafe { UINative3D_SupportsSampleCount(renderer, n) } != 0)
        .unwrap_or(1);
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
