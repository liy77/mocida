//! Play Mode3DAux — imperative Scene3D sync (GPU meshes, same path as editor).
//!
//! MUI builds the initial `Scene3D` + `Mesh3D` children (GLB/primitives). Each
//! Play frame updates camera + mesh poses through `UIScene3D_*` without a
//! structural rebuild when topology is stable.

use mocida::sys;
use mocida::Color;

/// One drawable already materialized as one or more `UIMesh3D` slots.
#[derive(Clone, Debug)]
pub struct MeshPose {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub scale: f32,
    pub yaw_deg: f32,
    pub pitch_deg: f32,
    pub roll_deg: f32,
    pub r: u8,
    pub g: u8,
    pub b: u8,
    pub a: u8,
    /// How many consecutive `UIMesh3D` entries this draw owns (GLB parts).
    pub slots: u32,
}

/// Camera for the orthographic+perspective Scene3D viewport (editor convention).
#[derive(Clone, Copy, Debug)]
pub struct CamPose {
    pub target_x: f32,
    pub target_y: f32,
    pub target_z: f32,
    pub yaw_deg: f32,
    pub pitch_deg: f32,
    pub zoom: f32,
    pub perspective: f32,
}

/// Convert an eye/target/fov Cam3-style camera into Scene3D orbit params.
pub fn cam_from_eye_target(
    eye_x: f64,
    eye_y: f64,
    eye_z: f64,
    target_x: f64,
    target_y: f64,
    target_z: f64,
    fov_deg: f64,
) -> CamPose {
    let dx = eye_x - target_x;
    let dy = eye_y - target_y;
    let dz = eye_z - target_z;
    let dist = (dx * dx + dy * dy + dz * dz).sqrt().max(1e-3);
    let yaw = dx.atan2(dz).to_degrees();
    let pitch = (dy / dist).clamp(-1.0, 1.0).asin().to_degrees();
    // Editor: distance ≈ 520 / zoom when perspective is on.
    let zoom = (520.0 / dist).clamp(0.08, 12.0) * (55.0 / fov_deg.max(10.0)).clamp(0.5, 2.0);
    CamPose {
        target_x: target_x as f32,
        target_y: target_y as f32,
        target_z: target_z as f32,
        yaw_deg: yaw as f32,
        pitch_deg: pitch as f32,
        zoom: zoom as f32,
        perspective: 1.0,
    }
}

/// Write orbit camera into a live `UIScene3D`.
pub fn apply_camera(scene: *mut sys::UIScene3D, cam: &CamPose) {
    if scene.is_null() {
        return;
    }
    let c = unsafe { sys::UIScene3D_Camera(scene) };
    if c.is_null() {
        return;
    }
    unsafe {
        (*c).x = cam.target_x;
        (*c).y = cam.target_y;
        (*c).z = cam.target_z;
        (*c).yaw = cam.yaw_deg;
        (*c).pitch = cam.pitch_deg;
        (*c).zoom = cam.zoom.max(0.05);
        (*c).perspective = cam.perspective;
    }
}

/// Update mesh world poses. `poses[i].slots` advances the mesh index.
pub fn apply_mesh_poses(scene: *mut sys::UIScene3D, poses: &[MeshPose]) {
    if scene.is_null() {
        return;
    }
    let mut index = 0i32;
    for pose in poses {
        let slots = pose.slots.max(1);
        let yaw = pose.yaw_deg.to_radians();
        let color = Color::rgba(pose.r as i32, pose.g as i32, pose.b as i32, pose.a as f32 / 255.0);
        for _ in 0..slots {
            let m = unsafe { sys::UIScene3D_MeshAt(scene, index) };
            if !m.is_null() {
                unsafe {
                    (*m).x = pose.x;
                    (*m).y = pose.y;
                    (*m).z = pose.z;
                    (*m).scale = pose.scale.max(0.01);
                    (*m).previewYaw = yaw;
                    (*m).yaw = pose.yaw_deg;
                    (*m).pitch = pose.pitch_deg;
                    (*m).roll = pose.roll_deg;
                    (*m).color = color.into_raw();
                    (*m).visible = 1;
                }
            }
            index += 1;
        }
    }
}

/// Resolve `id:…` → `UIScene3D*`.
pub fn scene_from_id(id: &str) -> Option<*mut sys::UIScene3D> {
    let widget = mocida::app::find_widget(&format!("id:{id}"))?;
    let scene = unsafe { sys::UIScene3D_FromWidget(widget) };
    if scene.is_null() {
        None
    } else {
        Some(scene)
    }
}

/// Topology key for Mesh3D rebuild (ignore live pose).
pub fn topology_key(shape: &str, path: &str, billboard: bool) -> String {
    format!("{shape}|{path}|{}", if billboard { 1 } else { 0 })
}

/// How many `UIMesh3D` entries a Mesh3D row will produce (GLB parts or 1).
pub fn mesh_slot_count(shape: &str, path: &str) -> u32 {
    let model_path = if looks_like_model(path) {
        path
    } else if looks_like_model(shape) {
        shape
    } else {
        return 1;
    };
    crate::glb::project_model(model_path)
        .map(|m| m.parts.len().max(1) as u32)
        .unwrap_or(1)
}

fn looks_like_model(path: &str) -> bool {
    let low = path.to_ascii_lowercase();
    low.ends_with(".glb") || low.ends_with(".obj")
}
