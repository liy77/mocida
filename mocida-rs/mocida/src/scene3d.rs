//! Native 2.5D / 3D-aux scene widget (`UIScene3D_*`).
//!
//! Depth-sorted sprites, point lights, camera, optional meshes, and a
//! shader library — the host surface Mocidad games and MUI share.

use std::ffi::{c_char, CString};
use std::ptr;

use mocida_sys as sys;

use crate::color::Color;
use crate::error::{Error, Result};
use crate::shader::ShaderLibrary;
use crate::widget::Widget;

/* New PBR setters — declared here until mocida-sys bindgen is regenerated. */
unsafe extern "C" {
    fn UIScene3D_MeshSetNormal(mesh: *mut sys::UIMesh3D, path: *const c_char);
    fn UIScene3D_MeshSetRoughness(mesh: *mut sys::UIMesh3D, path: *const c_char);
    fn UIScene3D_MeshSetAO(mesh: *mut sys::UIMesh3D, path: *const c_char);
    fn UIScene3D_MeshSetMetallic(mesh: *mut sys::UIMesh3D, metallic: f32);
    fn UIScene3D_SetViewportMeshNormals(scene: *mut sys::UIScene3D, index: i32, normals: *const f32, cull_back_faces: bool) -> bool;
    fn UIScene3D_FpsSetAdvanced(
        scene: *mut sys::UIScene3D,
        sprint_speed: f32,
        accel: f32,
        decel: f32,
        air_control: f32,
        pitch_min: f32,
        pitch_max: f32,
        step_interval: f32,
    );
    fn UIScene3D_FpsSetInput(
        scene: *mut sys::UIScene3D,
        forward: f32,
        strafe: f32,
        sprint: i32,
        crouch: i32,
        jump: i32,
        uncapture: i32,
        capture: i32,
    );
    fn UIScene3D_FpsSetSurface(scene: *mut sys::UIScene3D, surface: i32);
    fn UIScene3D_CapsuleBlocked(
        scene: *const sys::UIScene3D,
        x: f32,
        y: f32,
        z: f32,
        radius: f32,
        eye: f32,
    ) -> i32;
    fn UIScene3D_ResolveCapsuleXZ(
        scene: *mut sys::UIScene3D,
        x: *mut f32,
        y: f32,
        z: *mut f32,
        radius: f32,
        eye: f32,
    );
}

/// Render mode shared with the Mocidad graphics API.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum GfxMode {
    /// Flat ortho 2D.
    Mode2D = 0,
    /// HD-2D: depth sort, billboards, lights.
    Mode25D = 1,
    /// 3D props inside a 2D game.
    Mode3DAux = 2,
    /// Centered orthographic viewport with a camera that orbits world coordinates.
    Orthographic = 3,
}

/// Billboard facing mode for sprites.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum BillboardMode {
    /// Keep authored rotation.
    None = 0,
    /// Face camera on Y.
    YAxis = 1,
    /// Full spherical billboard.
    Spherical = 2,
}

/// 2.5D / 3D scene as a mocida widget.
pub struct Scene3D {
    ptr: *mut sys::UIScene3D,
    moved: bool,
}

impl Scene3D {
    /// Create a scene of the given logical size.
    pub fn new(width: f32, height: f32) -> Result<Self> {
        let ptr = unsafe { sys::UIScene3D_Create(width, height) };
        if ptr.is_null() {
            return Err(Error::Null("UIScene3D_Create"));
        }
        Ok(Self { ptr, moved: false })
    }

    /// Render mode.
    pub fn mode(self, mode: GfxMode) -> Self {
        unsafe { sys::UIScene3D_SetMode(self.ptr, sys::UIGfxMode(mode as _)) };
        self
    }

    /// Clear / backdrop color (alpha 0 = transparent).
    pub fn background(self, color: Color) -> Self {
        unsafe { sys::UIScene3D_SetBackground(self.ptr, color.into_raw()) };
        self
    }

    /// Attach a shader library (borrowed — caller keeps ownership).
    pub fn shader_library(self, lib: &ShaderLibrary) -> Self {
        unsafe { sys::UIScene3D_SetShaderLibrary(self.ptr, lib.as_ptr()) };
        self
    }

    /// Transfer ownership of a shader library to the scene.
    pub fn own_shader_library(self, lib: ShaderLibrary) -> Self {
        let lib = std::mem::ManuallyDrop::new(lib);
        let p = lib.as_ptr();
        unsafe { sys::UIScene3D_OwnShaderLibrary(self.ptr, p) };
        self
    }

    /// Select active shader program (`hd2d`, `lit_sprite`, `unlit`, …).
    pub fn use_shader(self, name: &str) -> Result<Self> {
        let n = CString::new(name)?;
        unsafe { sys::UIScene3D_UseShader(self.ptr, n.as_ptr()) };
        Ok(self)
    }

    /// Add a textured sprite. Returns the sprite index.
    pub fn add_sprite(
        &mut self,
        source: &str,
        x: f32,
        y: f32,
        z: f32,
        w: f32,
        h: f32,
    ) -> Result<usize> {
        let s = CString::new(source)?;
        let sp = unsafe { sys::UIScene3D_AddSprite(self.ptr, s.as_ptr(), x, y, z, w, h) };
        if sp.is_null() {
            return Err(Error::Null("UIScene3D_AddSprite"));
        }
        Ok(unsafe { sys::UIScene3D_SpriteCount(self.ptr) as usize - 1 })
    }

    /// Configure billboard / shadow / tint on a sprite by index.
    pub fn sprite_billboard(&mut self, index: usize, mode: BillboardMode) -> &mut Self {
        let sp = unsafe { sys::UIScene3D_SpriteAt(self.ptr, index as i32) };
        if !sp.is_null() {
            unsafe { (*sp).billboard = sys::UIBillboardMode(mode as _) };
        }
        self
    }

    /// Sprite casts a soft blob shadow.
    pub fn sprite_casts_shadow(&mut self, index: usize, casts: bool) -> &mut Self {
        let sp = unsafe { sys::UIScene3D_SpriteAt(self.ptr, index as i32) };
        if !sp.is_null() {
            unsafe { (*sp).castsShadow = casts as i32 };
        }
        self
    }

    /// Add a point light.
    pub fn add_point_light(
        &mut self,
        x: f32,
        y: f32,
        z: f32,
        radius: f32,
        intensity: f32,
        color: Color,
    ) -> Result<usize> {
        let L = unsafe {
            sys::UIScene3D_AddPointLight(
                self.ptr,
                x,
                y,
                z,
                radius,
                intensity,
                color.into_raw(),
            )
        };
        if L.is_null() {
            return Err(Error::Null("UIScene3D_AddPointLight"));
        }
        Ok(unsafe { sys::UIScene3D_LightCount(self.ptr) as usize - 1 })
    }

    /// Add a spot light aimed along `(dx, dy, dz)`.
    pub fn add_spot_light(
        &mut self,
        x: f32,
        y: f32,
        z: f32,
        dx: f32,
        dy: f32,
        dz: f32,
        radius: f32,
        intensity: f32,
        angle_deg: f32,
        color: Color,
    ) -> Result<usize> {
        let L = unsafe {
            sys::UIScene3D_AddSpotLight(
                self.ptr,
                x,
                y,
                z,
                dx,
                dy,
                dz,
                radius,
                intensity,
                angle_deg,
                color.into_raw(),
            )
        };
        if L.is_null() {
            return Err(Error::Null("UIScene3D_AddSpotLight"));
        }
        Ok(unsafe { sys::UIScene3D_LightCount(self.ptr) as usize - 1 })
    }

    /// Add a directional light (direction only).
    pub fn add_directional_light(
        &mut self,
        dx: f32,
        dy: f32,
        dz: f32,
        intensity: f32,
        color: Color,
    ) -> Result<usize> {
        let L = unsafe {
            sys::UIScene3D_AddDirectionalLight(self.ptr, dx, dy, dz, intensity, color.into_raw())
        };
        if L.is_null() {
            return Err(Error::Null("UIScene3D_AddDirectionalLight"));
        }
        Ok(unsafe { sys::UIScene3D_LightCount(self.ptr) as usize - 1 })
    }

    /// Drop every light (keeps meshes / sprites).
    pub fn clear_lights(&mut self) {
        unsafe { sys::UIScene3D_ClearLights(self.ptr) };
    }

    /// Set PBR metalness/roughness and shadow-cast flag on a mesh.
    pub fn mesh_material(
        &mut self,
        index: usize,
        metallic: f32,
        roughness: f32,
        casts_shadow: bool,
    ) -> &mut Self {
        unsafe {
            sys::UIScene3D_SetMeshMaterial(
                self.ptr,
                index as i32,
                metallic,
                roughness,
                if casts_shadow { 1 } else { 0 },
            );
        }
        self
    }

    /// Bind optional metallic-roughness / normal / occlusion maps (`None` clears).
    pub fn mesh_maps(
        &mut self,
        index: usize,
        metallic_roughness: Option<i32>,
        normal: Option<i32>,
        occlusion: Option<i32>,
    ) -> &mut Self {
        unsafe {
            sys::UIScene3D_SetMeshMaps(
                self.ptr,
                index as i32,
                metallic_roughness.unwrap_or(-1),
                normal.unwrap_or(-1),
                occlusion.unwrap_or(-1),
            );
        }
        self
    }

    /// Copy xyzw tangents (w = bitangent sign) onto a mesh.
    pub fn mesh_tangents(&mut self, index: usize, tangents: &[f32]) -> &mut Self {
        if tangents.len() >= 4 {
            unsafe {
                sys::UIScene3D_SetMeshTangents(self.ptr, index as i32, tangents.as_ptr());
            }
        }
        self
    }

    /// Copy one xyz normal per vertex and configure back-face culling.
    pub fn mesh_surface(&mut self, index: usize, normals: &[f32], cull_back_faces: bool) -> &mut Self {
        if normals.len() >= 3 {
            unsafe {
                UIScene3D_SetViewportMeshNormals(
                    self.ptr,
                    index as i32,
                    normals.as_ptr(),
                    cull_back_faces,
                );
            }
        }
        self
    }

    /// Toggle shadow casting on a light by index.
    pub fn light_shadows(&mut self, index: usize, enabled: bool) -> &mut Self {
        let L = unsafe { sys::UIScene3D_LightAt(self.ptr, index as i32) };
        if !L.is_null() {
            unsafe { (*L).shadows = enabled as i32 };
        }
        self
    }

    /// Add a triangle mesh from interleaved `xyz` positions.
    ///
    /// `positions.len()` must be `vertex_count * 3`. When `indices` is
    /// `None` or empty the vertices are treated as a triangle list.
    pub fn add_mesh(&mut self, positions: &[f32], indices: Option<&[u32]>) -> Result<usize> {
        if positions.len() < 9 || positions.len() % 3 != 0 {
            return Err(Error::Null("UIScene3D_AddMesh"));
        }
        let vertex_count = (positions.len() / 3) as i32;
        let (idx_ptr, idx_count) = match indices {
            Some(idx) if !idx.is_empty() => (idx.as_ptr(), idx.len() as i32),
            _ => (ptr::null(), 0),
        };
        let m = unsafe {
            sys::UIScene3D_AddMesh(self.ptr, positions.as_ptr(), vertex_count, idx_ptr, idx_count)
        };
        if m.is_null() {
            return Err(Error::Null("UIScene3D_AddMesh"));
        }
        Ok(unsafe { sys::UIScene3D_MeshCount(self.ptr) as usize - 1 })
    }

    /// World position of a mesh by index.
    pub fn mesh_position(&mut self, index: usize, x: f32, y: f32, z: f32) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe {
                (*m).x = x;
                (*m).y = y;
                (*m).z = z;
            }
        }
        self
    }

    /// Uniform scale of a mesh by index.
    pub fn mesh_scale(&mut self, index: usize, scale: f32) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).scale = scale };
        }
        self
    }

    /// Planar UVs, two floats per vertex, same order as positions.
    pub fn mesh_uvs(&mut self, index: usize, uvs: &[f32]) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() && uvs.len() >= 2 && uvs.len() % 2 == 0 {
            unsafe { sys::UIScene3D_MeshSetUVs(m, uvs.as_ptr(), (uvs.len() / 2) as i32) };
        }
        self
    }

    /// Photographic albedo. The path is resolved like a sprite source.
    pub fn mesh_albedo(&mut self, index: usize, path: &str) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            if let Ok(c) = CString::new(path) {
                unsafe { sys::UIScene3D_MeshSetAlbedo(m, c.as_ptr()) };
            }
        }
        self
    }

    /// Tangent-space normal map (OpenGL +Y). Sampled on CPU into face lighting.
    pub fn mesh_normal(&mut self, index: usize, path: &str) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            if let Ok(c) = CString::new(path) {
                unsafe { UIScene3D_MeshSetNormal(m, c.as_ptr()) };
            }
        }
        self
    }

    /// Roughness map (R channel) — drives Blinn-Phong shininess.
    pub fn mesh_roughness(&mut self, index: usize, path: &str) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            if let Ok(c) = CString::new(path) {
                unsafe { UIScene3D_MeshSetRoughness(m, c.as_ptr()) };
            }
        }
        self
    }

    /// Ambient occlusion map (R channel).
    pub fn mesh_ao(&mut self, index: usize, path: &str) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            if let Ok(c) = CString::new(path) {
                unsafe { UIScene3D_MeshSetAO(m, c.as_ptr()) };
            }
        }
        self
    }

    /// Metallic factor 0..1.
    pub fn mesh_metallic(&mut self, index: usize, metallic: f32) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { UIScene3D_MeshSetMetallic(m, metallic) };
        }
        self
    }

    /// Flat fill / wire tint of a mesh by index.
    pub fn mesh_color(&mut self, index: usize, color: Color) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).color = color.into_raw() };
        }
        self
    }

    /// Local yaw (degrees) of a mesh — live-animatable (door hinge, etc.).
    pub fn mesh_yaw(&mut self, index: usize, yaw_deg: f32) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).yaw = yaw_deg };
        }
        self
    }

    /// Local pitch (degrees) of a mesh.
    pub fn mesh_pitch(&mut self, index: usize, pitch_deg: f32) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).pitch = pitch_deg };
        }
        self
    }

    /// Show or hide a mesh by index.
    pub fn mesh_visible(&mut self, index: usize, visible: bool) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).visible = visible as i32 };
        }
        self
    }

    /// Number of meshes currently in the scene.
    pub fn mesh_count(&self) -> usize {
        unsafe { sys::UIScene3D_MeshCount(self.ptr) as usize }
    }

    /// Drop every mesh (Play reloads props; keeps lights / sprites / textures).
    pub fn clear_meshes(&mut self) {
        unsafe { sys::UIScene3D_ClearMeshes(self.ptr) };
    }

    /// Temporary yaw in radians applied at draw (editor gizmo / Play rotation).
    pub fn mesh_preview_yaw(&mut self, index: usize, yaw_rad: f32) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).previewYaw = yaw_rad };
        }
        self
    }

    /// Borrow from a live MUI widget (null-safe).
    pub fn from_widget(widget: *mut sys::UIWidget) -> Option<*mut sys::UIScene3D> {
        if widget.is_null() {
            return None;
        }
        let p = unsafe { sys::UIScene3D_FromWidget(widget) };
        if p.is_null() {
            None
        } else {
            Some(p)
        }
    }

    /// Camera yaw / pitch / zoom / position.
    pub fn camera_look(&mut self, x: f32, y: f32, z: f32, yaw: f32, pitch: f32, zoom: f32) {
        let cam = unsafe { sys::UIScene3D_Camera(self.ptr) };
        if cam.is_null() {
            return;
        }
        unsafe {
            (*cam).x = x;
            (*cam).y = y;
            (*cam).z = z;
            (*cam).yaw = yaw;
            (*cam).pitch = pitch;
            (*cam).zoom = zoom;
        }
    }

    /// Axis-aligned solid collider for the first-person controller.
    pub fn add_collider(
        &mut self,
        min_x: f32,
        min_y: f32,
        min_z: f32,
        max_x: f32,
        max_y: f32,
        max_z: f32,
    ) -> Result<usize> {
        let c = unsafe {
            sys::UIScene3D_AddCollider(self.ptr, min_x, min_y, min_z, max_x, max_y, max_z)
        };
        if c.is_null() {
            return Err(Error::Null("UIScene3D_AddCollider"));
        }
        Ok(unsafe { sys::UIScene3D_ColliderCount(self.ptr) as usize - 1 })
    }

    /// Enable first-person WASD + mouse look at `(x, z)` facing `yaw_deg`.
    pub fn enable_fps(&mut self, x: f32, z: f32, yaw_deg: f32) -> &mut Self {
        unsafe { sys::UIScene3D_EnableFps(self.ptr, x, z, yaw_deg) };
        self
    }

    /// Disable FPS and release relative mouse.
    pub fn disable_fps(&mut self) -> &mut Self {
        unsafe { sys::UIScene3D_DisableFps(self.ptr) };
        self
    }

    /// Configure FPS tuning knobs (no-op fields left as `None`).
    pub fn configure_fps(
        &mut self,
        eye_height: Option<f32>,
        radius: Option<f32>,
        move_speed: Option<f32>,
        mouse_sens: Option<f32>,
        gravity: Option<f32>,
        jump_speed: Option<f32>,
        floor_y: Option<f32>,
        near_exit_z: Option<f32>,
    ) -> &mut Self {
        let fp = unsafe { sys::UIScene3D_Fps(self.ptr) };
        if fp.is_null() {
            return self;
        }
        unsafe {
            if let Some(v) = eye_height {
                (*fp).eyeHeight = v;
            }
            if let Some(v) = radius {
                (*fp).radius = v;
            }
            if let Some(v) = move_speed {
                (*fp).moveSpeed = v;
            }
            if let Some(v) = mouse_sens {
                (*fp).mouseSens = v;
            }
            if let Some(v) = gravity {
                (*fp).gravity = v;
            }
            if let Some(v) = jump_speed {
                (*fp).jumpSpeed = v;
            }
            if let Some(v) = floor_y {
                (*fp).floorY = v;
            }
            if let Some(v) = near_exit_z {
                (*fp).nearExitZ = v;
            }
        }
        self
    }

    /// Configure extended FPS knobs through a stable C ABI.
    /// Any `None` value keeps the existing setting.
    pub fn configure_fps_advanced(
        &mut self,
        sprint_speed: Option<f32>,
        accel: Option<f32>,
        decel: Option<f32>,
        air_control: Option<f32>,
        pitch_min: Option<f32>,
        pitch_max: Option<f32>,
        step_interval: Option<f32>,
    ) -> &mut Self {
        let keep = f32::NAN;
        unsafe {
            UIScene3D_FpsSetAdvanced(
                self.ptr,
                sprint_speed.unwrap_or(keep),
                accel.unwrap_or(keep),
                decel.unwrap_or(keep),
                air_control.unwrap_or(keep),
                pitch_min.unwrap_or(keep),
                pitch_max.unwrap_or(keep),
                step_interval.unwrap_or(keep),
            );
        }
        self
    }

    /// Feed remapped move / capture intents for the next FPS update.
    /// Keybinds stay in the engine — call every frame while FPS is active.
    pub fn set_fps_input(
        &mut self,
        forward: f32,
        strafe: f32,
        sprint: bool,
        crouch: bool,
        jump: bool,
        uncapture: bool,
        capture: bool,
    ) -> &mut Self {
        fps_set_input(
            self.ptr, forward, strafe, sprint, crouch, jump, uncapture, capture,
        );
        self
    }

    /// Host-authored footstep surface (0=wood, 1=carpet).
    pub fn set_fps_surface(&mut self, surface: i32) -> &mut Self {
        fps_set_surface(self.ptr, surface);
        self
    }

    /// Consume into a sized [`Widget`].
    pub fn into_widget(mut self) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::new(self.ptr as *mut _) }
    }

    /// Consume into a [`Widget`] with an explicit size.
    pub fn into_widget_sized(mut self, width: f32, height: f32) -> Result<Widget> {
        self.moved = true;
        unsafe { Widget::with_size(self.ptr as *mut _, width, height) }
    }

    /// Raw pointer.
    pub fn as_ptr(&self) -> *mut sys::UIScene3D {
        self.ptr
    }

    /// Wrap an existing scene pointer without taking ownership (`Drop` is a no-op).
    ///
    /// # Safety
    /// `ptr` must stay alive for the returned handle's lifetime (e.g. a widget still owns it).
    pub unsafe fn from_raw_borrowed(ptr: *mut sys::UIScene3D) -> Self {
        Self { ptr, moved: true }
    }
}

/// Feed remapped FPS intents on a raw scene pointer (mui-runtime poll path).
pub fn fps_set_input(
    scene: *mut sys::UIScene3D,
    forward: f32,
    strafe: f32,
    sprint: bool,
    crouch: bool,
    jump: bool,
    uncapture: bool,
    capture: bool,
) {
    if scene.is_null() {
        return;
    }
    unsafe {
        UIScene3D_FpsSetInput(
            scene,
            forward,
            strafe,
            i32::from(sprint),
            i32::from(crouch),
            i32::from(jump),
            i32::from(uncapture),
            i32::from(capture),
        );
    }
}

/// Host-authored footstep surface on a raw scene pointer.
pub fn fps_set_surface(scene: *mut sys::UIScene3D, surface: i32) {
    if scene.is_null() {
        return;
    }
    unsafe {
        UIScene3D_FpsSetSurface(scene, if surface != 0 { 1 } else { 0 });
    }
}

/// Capsule vs solid AABB query for engine first-person movement.
pub fn capsule_blocked(
    scene: *mut sys::UIScene3D,
    x: f32,
    y: f32,
    z: f32,
    radius: f32,
    eye: f32,
) -> bool {
    if scene.is_null() {
        return false;
    }
    unsafe { UIScene3D_CapsuleBlocked(scene, x, y, z, radius, eye) != 0 }
}

/// Push capsule out of overlapping solids on XZ.
pub fn resolve_capsule_xz(
    scene: *mut sys::UIScene3D,
    x: &mut f32,
    y: f32,
    z: &mut f32,
    radius: f32,
    eye: f32,
) {
    if scene.is_null() {
        return;
    }
    unsafe {
        UIScene3D_ResolveCapsuleXZ(scene, x, y, z, radius, eye);
    }
}

impl Drop for Scene3D {
    fn drop(&mut self) {
        if !self.moved && !self.ptr.is_null() {
            unsafe { sys::UIScene3D_Destroy(self.ptr) };
            self.ptr = ptr::null_mut();
        }
    }
}
