//! Native 2.5D / 3D-aux scene widget (`UIScene3D_*`).
//!
//! Depth-sorted sprites, point lights, camera, optional meshes, and a
//! shader library — the host surface Mocidad games and MUI share.

use std::ffi::CString;
use std::ptr;

use mocida_sys as sys;

use crate::color::Color;
use crate::error::{Error, Result};
use crate::shader::ShaderLibrary;
use crate::widget::Widget;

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
                sys::UIScene3D_SetMeshSurface(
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

    /// Flat fill / wire tint of a mesh by index.
    pub fn mesh_color(&mut self, index: usize, color: Color) -> &mut Self {
        let m = unsafe { sys::UIScene3D_MeshAt(self.ptr, index as i32) };
        if !m.is_null() {
            unsafe { (*m).color = color.into_raw() };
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

impl Drop for Scene3D {
    fn drop(&mut self) {
        if !self.moved && !self.ptr.is_null() {
            unsafe { sys::UIScene3D_Destroy(self.ptr) };
            self.ptr = ptr::null_mut();
        }
    }
}
