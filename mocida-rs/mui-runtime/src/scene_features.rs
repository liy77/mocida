use super::{
    dim_prop, fps_trace, int_signal_prop, prop_bool, prop_string_value, Ctx, Element, Signal, Sound,
};
use mocida::sys::{self, UIScene3D};
use std::cell::{Cell, RefCell};
use std::rc::Rc;

type LiveInt = Rc<RefCell<Signal<i32>>>;
type SceneMesh = (Element, usize, Option<String>, Option<String>);

#[derive(Clone, Copy)]
enum BodyMotion {
    Torso,
    Animated,
    Arm(f32),
    Leg(f32),
}

struct BodyPart {
    mesh: usize,
    position: [f32; 3],
    scale: f32,
    angles: [f32; 3],
    visible: i32,
    motion: BodyMotion,
    animation: Option<RefCell<VertexFrames>>,
}

enum ClockMotion {
    Hour,
    Minute,
    Second,
    Pendulum(f32),
}

struct ClockPart {
    mesh: usize,
    roll: f32,
    motion: ClockMotion,
}

#[derive(Clone, Copy)]
enum ClothKind {
    Curtain,
    Sheet,
}

/// Local cloth deformation driven by two damped bending modes.
struct ClothPart {
    mesh: usize,
    kind: ClothKind,
    vertices: RefCell<(Vec<f32>, Vec<f32>)>,
    height: (f32, f32),
    phase: f32,
    amp: f32,
    pitch: Cell<f32>,
    pitch_v: Cell<f32>,
    roll: Cell<f32>,
    roll_v: Cell<f32>,
}

struct Sofa {
    request: LiveInt,
    hint: LiveInt,
    eye: [f32; 2],
    hip_x: f32,
    yaw: f32,
    progress: f32,
    seated: bool,
    start: [f32; 3],
}

impl Sofa {
    fn from_element(ctx: &Ctx, el: &Element) -> Option<Self> {
        Some(Self {
            request: int_signal_prop(ctx, el, "sofaRequest")?,
            hint: int_signal_prop(ctx, el, "sofaHint")?,
            eye: [dim_prop(ctx, el, "sofaEyeX")?, dim_prop(ctx, el, "sofaEyeZ")?],
            hip_x: dim_prop(ctx, el, "sofaHipX")?,
            yaw: dim_prop(ctx, el, "sofaYaw")?,
            progress: 0.0,
            seated: false,
            start: [0.0; 3],
        })
    }

    fn update(&mut self, camera: &mut sys::UICamera3D, fps: &mut sys::UIFpsController, dt: f32) {
        let near = fps.grounded != 0
            && (self.eye[0] - 96.0..=self.eye[0] + 3.0).contains(&camera.x)
            && (camera.z - self.eye[1]).abs() < 77.0;
        let requested = self.request.borrow().get() != 0;
        if requested {
            let _ = self.request.borrow_mut().set(0);
            if fps.paused == 0 {
                if self.seated && self.progress >= 1.0 {
                    self.seated = false;
                    fps_trace("sofa stand requested");
                } else if !self.seated && self.progress <= 0.0 && near {
                    self.start = [camera.x, camera.z, camera.yaw];
                    self.seated = true;
                    fps_trace("sofa sit requested");
                }
            }
        }
        let moving = self.seated || self.progress > 0.0;
        if moving && fps.paused == 0 {
            fps.vx = 0.0;
            fps.vz = 0.0;
            let before = self.progress;
            let rate = if self.seated { 1.0 / 1.05 } else { -1.0 / 0.85 };
            self.progress = (before + dt * rate).clamp(0.0, 1.0);
            if before < 1.0 && self.progress == 1.0 {
                fps_trace("sofa seated");
            } else if before > 0.0 && self.progress == 0.0 {
                fps_trace("sofa standing");
            }
            let blend = self.blend();
            camera.x = self.start[0] + (self.eye[0] - self.start[0]) * blend;
            camera.z = self.start[1] + (self.eye[1] - self.start[1]) * blend;
            let yaw_delta = (self.yaw - self.start[2] + 180.0).rem_euclid(360.0) - 180.0;
            let previous_blend = before * before * (3.0 - 2.0 * before);
            // Face the room when taking the seat, then let the player look around.
            if self.seated {
                camera.yaw = (camera.yaw + yaw_delta * (blend - previous_blend)).rem_euclid(360.0);
            }
            fps.eyeLive = self.eye_height(fps.eyeHeight);
            camera.y = fps.floorY - fps.eyeLive;
        }
        let hint = match (self.seated, self.progress) {
            (true, p) if p >= 1.0 => 2,
            (false, p) if p <= 0.0 && near => 1,
            _ => 0,
        };
        if self.hint.borrow().get() != hint {
            let _ = self.hint.borrow_mut().set(hint);
        }
    }

    fn eye_height(&self, standing_eye: f32) -> f32 {
        standing_eye + (112.0 - standing_eye) * self.blend()
    }

    fn blend(&self) -> f32 {
        self.progress * self.progress * (3.0 - 2.0 * self.progress)
    }

    fn clip(&self, elapsed: f32) -> Option<(usize, f32, bool, f32)> {
        let weight = (self.progress / 0.20).clamp(0.0, 1.0);
        if self.seated && self.progress >= 1.0 {
            Some((5, elapsed, true, 1.0))
        } else if self.seated {
            Some((6, self.progress, false, weight))
        } else if self.progress > 0.0 {
            Some((7, 1.0 - self.progress, false, weight))
        } else {
            None
        }
    }
}

struct ClockAudio {
    clips: [Option<Sound>; 2],
    position: [f32; 3],
    range: f32,
    range_signal: Option<LiveInt>,
    gain: f32,
    gain_signal: Option<LiveInt>,
    master: Option<LiveInt>,
    muted: Option<LiveInt>,
    last_second: Option<i32>,
}

pub(super) struct SceneFeatures {
    scene: *mut UIScene3D,
    body: Vec<BodyPart>,
    body_enabled: Option<LiveInt>,
    body_min_look: f32,
    body_scale: Option<LiveInt>,
    stride: Option<LiveInt>,
    run_setback: f32,
    crouch_setback: f32,
    look_override: Option<LiveInt>,
    hands: Vec<ClockPart>,
    cloth: Vec<ClothPart>,
    cloth_wind: Option<LiveInt>,
    daylight_cycle: bool,
    time: Option<LiveInt>,
    subsecond: Option<LiveInt>,
    audio: Option<RefCell<ClockAudio>>,
    last_look: Cell<i32>,
    animation_start: std::time::Instant,
    last_frame: Cell<Option<std::time::Instant>>,
    gait_level: Cell<f32>,
    sofa: Option<RefCell<Sofa>>,
}

fn signal_int(signal: &Option<LiveInt>, fallback: i32) -> i32 {
    signal.as_ref().map_or(fallback, |s| s.borrow().get())
}

impl SceneFeatures {
    pub(super) fn build(
        ctx: &Ctx,
        el: &Element,
        scene: *mut UIScene3D,
        meshes: &[SceneMesh],
    ) -> Option<Self> {
        let mut body = Vec::new();
        let mut hands = Vec::new();
        let mut cloth = Vec::new();
        for (mesh_el, index, _, _) in meshes {
            let ptr = unsafe { sys::UIScene3D_MeshAt(scene, *index as i32) };
            let Some(mesh) = (unsafe { ptr.as_ref() }) else {
                continue;
            };
            let body_motion = match prop_string_value(ctx, mesh_el, "bodyPart").as_deref() {
                Some("animated") => Some(BodyMotion::Animated),
                Some("torso") => Some(BodyMotion::Torso),
                Some("leftArm") => Some(BodyMotion::Arm(-1.0)),
                Some("rightArm") => Some(BodyMotion::Arm(1.0)),
                Some("leftLeg") => Some(BodyMotion::Leg(-1.0)),
                Some("rightLeg") => Some(BodyMotion::Leg(1.0)),
                _ => None,
            };
            if let Some(motion) = body_motion {
                body.push(BodyPart {
                    mesh: *index,
                    position: [mesh.x, mesh.y, mesh.z],
                    scale: mesh.scale,
                    angles: [mesh.pitch, mesh.yaw, mesh.roll],
                    visible: mesh.visible,
                    motion,
                    animation: VertexFrames::from_element(ctx, mesh_el, mesh.vertexCount)
                        .map(RefCell::new),
                });
            }
            let motion = match prop_string_value(ctx, mesh_el, "clockPart").as_deref() {
                Some("hour") => Some(ClockMotion::Hour),
                Some("minute") => Some(ClockMotion::Minute),
                Some("second") => Some(ClockMotion::Second),
                Some("pendulum") => Some(ClockMotion::Pendulum(
                    dim_prop(ctx, mesh_el, "swing")
                        .unwrap_or(8.0)
                        .clamp(0.0, 55.0),
                )),
                _ => None,
            };
            if let Some(motion) = motion {
                hands.push(ClockPart {
                    mesh: *index,
                    roll: mesh.roll,
                    motion,
                });
            }
            let cloth_kind = match prop_string_value(ctx, mesh_el, "clothPart").as_deref() {
                Some("curtain") | Some("hang") => Some(ClothKind::Curtain),
                Some("sheet") | Some("drape") | Some("linen") => Some(ClothKind::Sheet),
                _ => None,
            };
            if let Some(kind) = cloth_kind.filter(|_| mesh.vertexCount > 0 && !mesh.positions.is_null()) {
                let default_amp = match kind {
                    ClothKind::Curtain => 11.5,
                    ClothKind::Sheet => 3.2,
                };
                let rest = unsafe {
                    std::slice::from_raw_parts(mesh.positions, mesh.vertexCount as usize * 3)
                }.to_vec();
                let (top, bottom) = rest.chunks_exact(3)
                    .fold((f32::INFINITY, f32::NEG_INFINITY), |(top, bottom), v| {
                        (top.min(v[1]), bottom.max(v[1]))
                    });
                let frame = rest.clone();
                cloth.push(ClothPart {
                    mesh: *index,
                    kind,
                    vertices: RefCell::new((rest, frame)),
                    height: (top, (bottom - top).max(0.001)),
                    phase: dim_prop(ctx, mesh_el, "clothPhase").unwrap_or_else(|| {
                        (*index as f32) * 0.73
                    }),
                    amp: dim_prop(ctx, mesh_el, "clothAmp")
                        .unwrap_or(default_amp)
                        .clamp(0.2, 35.0),
                    pitch: Cell::new(0.0),
                    pitch_v: Cell::new(0.0),
                    roll: Cell::new(0.0),
                    roll_v: Cell::new(0.0),
                });
            }
        }
        if !prop_bool(el, "fpsBody").unwrap_or(true) {
            for part in body.drain(..) {
                unsafe { (*sys::UIScene3D_MeshAt(scene, part.mesh as i32)).visible = 0 };
            }
        }
        let audio = prop_string_value(ctx, el, "clockTick").map(|tick| {
            let tock = prop_string_value(ctx, el, "clockTock").unwrap_or_else(|| tick.clone());
            RefCell::new(ClockAudio {
                clips: [Sound::load_wav(&tick).ok(), Sound::load_wav(&tock).ok()],
                position: [
                    dim_prop(ctx, el, "clockX").unwrap_or_default(),
                    dim_prop(ctx, el, "clockY").unwrap_or_default(),
                    dim_prop(ctx, el, "clockZ").unwrap_or_default(),
                ],
                range: dim_prop(ctx, el, "clockRange").unwrap_or(650.0).max(1.0),
                range_signal: int_signal_prop(ctx, el, "clockRangeSignal"),
                gain: dim_prop(ctx, el, "clockGain")
                    .unwrap_or(0.55)
                    .clamp(0.0, 2.0),
                gain_signal: int_signal_prop(ctx, el, "clockGainSignal"),
                master: int_signal_prop(ctx, el, "clockMasterVolume"),
                muted: int_signal_prop(ctx, el, "clockMuted"),
                last_second: None,
            })
        });
        let look_override = int_signal_prop(ctx, el, "fpsLookOverride");
        let cloth_wind = int_signal_prop(ctx, el, "clothWind")
            .or_else(|| int_signal_prop(ctx, el, "curtainSwing"));
        let sofa = Sofa::from_element(ctx, el).map(RefCell::new);
        let daylight_cycle = prop_bool(el, "daylightCycle").unwrap_or(false);
        if !daylight_cycle && body.is_empty()
            && sofa.is_none()
            && hands.is_empty()
            && cloth.is_empty()
            && audio.is_none()
            && look_override.is_none()
        {
            return None;
        }
        Some(Self {
            scene,
            body,
            hands,
            cloth,
            cloth_wind,
            audio,
            look_override,
            body_enabled: int_signal_prop(ctx, el, "fpsBodyEnabled"),
            body_min_look: dim_prop(ctx, el, "fpsBodyMinLook")
                .unwrap_or(10.0)
                .clamp(0.0, 85.0),
            body_scale: int_signal_prop(ctx, el, "fpsBodyScale"),
            stride: int_signal_prop(ctx, el, "fpsBodySwing"),
            run_setback: dim_prop(ctx, el, "fpsBodyRunSetback").unwrap_or(0.0).clamp(0.0, 85.0),
            crouch_setback: dim_prop(ctx, el, "fpsBodyCrouchSetback").unwrap_or(30.0).clamp(0.0, 85.0),
            daylight_cycle,
            time: int_signal_prop(ctx, el, "clockTime"),
            subsecond: int_signal_prop(ctx, el, "clockSubsecond"),
            last_look: Cell::new(i32::MIN),
            animation_start: std::time::Instant::now(),
            last_frame: Cell::new(None),
            gait_level: Cell::new(0.0),
            sofa,
        })
    }

    pub(super) fn fixed_eye(&self, scene: *mut UIScene3D, standing_eye: f32) -> Option<f32> {
        if self.scene != scene {
            return None;
        }
        let sofa = self.sofa.as_ref()?.borrow();
        (sofa.seated || sofa.progress > 0.0).then(|| sofa.eye_height(standing_eye))
    }

    pub(super) fn update(&self) {
        let Some(camera) = (unsafe { sys::UIScene3D_Camera(self.scene).as_mut() }) else {
            return;
        };
        let Some(fps) = (unsafe { sys::UIScene3D_Fps(self.scene).as_mut() }) else {
            return;
        };
        let look = signal_int(&self.look_override, 1000);
        if self.last_look.replace(look) != look && (0..=89).contains(&look) && fps.enabled != 0 {
            // The native projection uses negative pitch to look down.
            camera.pitch = (-(look as f32)).clamp(fps.pitchMin, fps.pitchMax);
            fps_trace(&format!("scene-preview pitch={:.1}", camera.pitch));
        }
        let now = std::time::Instant::now();
        let dt = self.last_frame.replace(Some(now))
            .map_or(1.0 / 60.0, |previous| now.saturating_duration_since(previous).as_secs_f32())
            .min(0.05);
        let elapsed = self.animation_start.elapsed().as_secs_f32();
        let mut sofa = self.sofa.as_ref().map(|sofa| sofa.borrow_mut());
        if let Some(sofa) = sofa.as_mut() {
            sofa.update(camera, fps, dt);
        }
        let seat_clip = sofa.as_ref().and_then(|sofa| sofa.clip(elapsed));
        let seat = sofa.as_ref().filter(|_| seat_clip.is_some());

        let radians = camera.yaw.to_radians();
        let (sin, cos) = radians.sin_cos();
        let speed = fps.vx.hypot(fps.vz);
        let direction = if speed > 0.01 {
            (fps.vx * sin - fps.vz * cos) / speed
        } else {
            0.0
        };
        let phase = (fps.stepPulse.rem_euclid(2) as f32
            + fps.stepAccum / fps.stepInterval.max(1.0))
            * std::f32::consts::PI;
        let target_gait = if fps.paused == 0 && fps.grounded != 0 {
            (speed / fps.moveSpeed.max(1.0)).clamp(0.0, 1.55)
                * signal_int(&self.stride, 100).clamp(0, 180) as f32
                / 100.0
        } else {
            0.0
        };
        let previous_gait = self.gait_level.get();
        let response = if target_gait > previous_gait { 13.0 } else { 9.0 };
        let gait = previous_gait + (target_gait - previous_gait) * (1.0 - (-response * dt).exp());
        self.gait_level.set(gait);
        let body_scale = signal_int(&self.body_scale, 100).clamp(55, 145) as f32 / 100.0;
        let eye_scale = fps.eyeHeight / 165.0;
        let scale = body_scale * eye_scale;
        let feet_y = camera.y + fps.eyeLive.max(1.0);
        let crouch_eye = if fps.crouchEye > 1.0 { fps.crouchEye } else { fps.eyeHeight * 0.58 };
        let crouch = ((fps.eyeHeight - fps.eyeLive) / (fps.eyeHeight - crouch_eye).max(1.0))
            .clamp(0.0, 1.0);
        let run = ((speed - fps.moveSpeed) / (fps.sprintSpeed - fps.moveSpeed).max(1.0)).clamp(0.0, 1.0);
        let body_visible = fps.enabled != 0
            && camera.pitch <= -self.body_min_look
            && signal_int(&self.body_enabled, 1) != 0;
        for part in &self.body {
            let m = unsafe { &mut *sys::UIScene3D_MeshAt(self.scene, part.mesh as i32) };
            m.visible = part.visible * i32::from(body_visible);
            if m.visible == 0 {
                continue;
            }
            let [x, y, z] = part.position;
            let (root_x, root_z, body_yaw) = seat.map_or(
                (camera.x, camera.z, camera.yaw),
                |sofa| {
                    let blend = sofa.blend();
                    let turn = (sofa.yaw - camera.yaw + 180.0).rem_euclid(360.0) - 180.0;
                    (camera.x + (sofa.hip_x - sofa.eye[0]) * blend,
                     camera.z, camera.yaw + turn * blend)
                },
            );
            let (body_sin, body_cos) = body_yaw.to_radians().sin_cos();
            let [pitch, yaw, roll] = part.angles;
            let wave = phase.sin() * gait;
            let (dz, dy, dp, dr) = match part.motion {
                BodyMotion::Animated => (0.0, 0.0, 0.0, 0.0),
                BodyMotion::Torso => (0.0, -0.8 * wave.abs(), 0.0, wave * 1.8),
                BodyMotion::Arm(side) => (
                    -wave * side * 7.0,
                    0.0,
                    -wave * side * 13.0 * direction,
                    side * 2.5,
                ),
                BodyMotion::Leg(side) => (
                    wave * side * 4.0,
                    -((wave * side).max(0.0)) * 4.0,
                    wave * side * 13.0 * direction,
                    0.0,
                ),
            };
            let seat_height = seat.map_or(0.0, |sofa| -12.0 * sofa.blend());
            let rear_offset = seat.map_or_else(
                || -(self.crouch_setback * crouch + self.run_setback * run * (1.0 - crouch)),
                |sofa| -0.52 * self.run_setback * (std::f32::consts::PI * sofa.progress).sin(),
            );
            let stride_sway = if seat.is_none() { phase.sin() * gait.min(1.0) * 0.85 } else { 0.0 };
            let x = x + stride_sway;
            let sagittal = z + dz + rear_offset;
            m.x = root_x + (x * body_cos + sagittal * body_sin) * scale;
            m.y = feet_y + (y + seat_height) * scale + dy * eye_scale;
            m.z = root_z + (x * body_sin - sagittal * body_cos) * scale;
            m.scale = part.scale * scale;
            m.yaw = yaw - body_yaw;
            m.pitch = pitch + dp;
            m.roll = roll + dr;
            if let Some(animation) = &part.animation {
                let stance = if seat.is_some() { 0.0 } else { crouch };
                animation.borrow_mut().apply(m, elapsed, phase, gait, direction, run, stance, seat_clip);
            }
        }

        let seconds = signal_int(&self.time, 0).rem_euclid(86400);
        let precise_time =
            seconds as f32 + signal_int(&self.subsecond, 0).clamp(0, 999) as f32 / 1000.0;
        if self.daylight_cycle {
            let hour = if self.time.is_some() { precise_time / 3600.0 } else { 8.0 };
            unsafe { sys::UIScene3D_SetDaylightHour(self.scene, hour) };
        }
        for part in &self.hands {
            let m = unsafe { &mut *sys::UIScene3D_MeshAt(self.scene, part.mesh as i32) };
            m.roll = part.roll
                + match part.motion {
                    ClockMotion::Hour => precise_time.rem_euclid(43200.0) / 120.0,
                    ClockMotion::Minute => precise_time.rem_euclid(3600.0) / 10.0,
                    ClockMotion::Second => precise_time.rem_euclid(60.0) * 6.0,
                    ClockMotion::Pendulum(swing) => {
                        (precise_time.rem_euclid(2.0) * std::f32::consts::PI).cos() * swing
                    }
                };
        }
        let gust_strength = (0.55 + signal_int(&self.cloth_wind, 0) as f32 / 170.0)
            .clamp(0.15, 1.15);
        for part in &self.cloth {
            let mesh = unsafe { &mut *sys::UIScene3D_MeshAt(self.scene, part.mesh as i32) };
            let t = elapsed;
            let (stiffness, damping) = match part.kind {
                ClothKind::Curtain => (30.0, 6.8),
                ClothKind::Sheet => (54.0, 11.0),
            };
            let spring = |position: &Cell<f32>, velocity: &Cell<f32>, goal: f32| {
                let velocity_next = velocity.get()
                    + ((goal - position.get()) * stiffness - velocity.get() * damping) * dt;
                let next = position.get() + velocity_next * dt;
                position.set(next);
                velocity.set(velocity_next);
                next
            };
            let amplitude = part.amp * 0.01 * gust_strength;
            let disturbance = match part.kind {
                ClothKind::Curtain => {
                    let distance = (camera.x - mesh.x).hypot(camera.z - mesh.z + 28.0);
                    (1.0 - distance / 115.0).clamp(0.0, 1.0) * speed.min(200.0) * 0.00023
                }
                ClothKind::Sheet => seat.map_or(0.0, |sofa| {
                    0.045 * (std::f32::consts::PI * sofa.progress).sin().powi(5)
                }),
            };
            let pressure = spring(&part.pitch, &part.pitch_v,
                disturbance + amplitude * (0.65 * (t * 1.6 + part.phase).sin()
                    + 0.35 * (t * 0.7 + 1.3 * part.phase).sin()));
            let flutter = spring(&part.roll, &part.roll_v,
                amplitude * 0.38 * (t * 3.8 + part.phase).sin());
            let mut vertices = part.vertices.borrow_mut();
            let (rest, frame) = &mut *vertices;
            for (from, to) in rest.chunks_exact(3).zip(frame.chunks_exact_mut(3)) {
                let [x, y, z] = [from[0], from[1], from[2]];
                match part.kind {
                    ClothKind::Curtain => {
                        let hang = ((y - part.height.0) / part.height.1).clamp(0.0, 1.0);
                        let flex = hang * hang;
                        to[0] = x + 0.22 * flutter * flex;
                        to[1] = y - 0.25 * pressure.abs() * flex;
                        to[2] = z + flex * (pressure + flutter * (10.0 * x + 4.2 * hang).sin());
                    }
                    ClothKind::Sheet => {
                        // The seat and back are supported by the upholstery. The front
                        // hem starts beyond the cushion and is the only free section.
                        let overhang = ((z - 0.47) / 0.23).clamp(0.0, 1.0);
                        let flex = overhang * overhang;
                        to[0] = x;
                        to[1] = y - flex * (0.4 * pressure + 0.3 * flutter * (9.0 * x).sin());
                        to[2] = z + flex * (pressure + flutter * (9.0 * x + 4.0 * z).sin());
                    }
                }
            }
            unsafe { sys::UIScene3D_MeshSetVertexFrame(mesh, frame.as_ptr(), mesh.vertexCount) };
        }
        if let Some(audio) = &self.audio {
            let mut audio = audio.borrow_mut();
            let last = audio.last_second.replace(seconds);
            if last.is_some_and(|prev| (seconds - prev).rem_euclid(86400) == 1)
                && signal_int(&audio.muted, 0) == 0
            {
                let dx = audio.position[0] - camera.x;
                let dy = audio.position[1] - camera.y;
                let dz = audio.position[2] - camera.z;
                let distance = dx.hypot(dz).hypot(dy);
                let range = signal_int(&audio.range_signal, audio.range as i32).max(1) as f32;
                let falloff = (1.0 - distance / range).clamp(0.0, 1.0);
                let gain = falloff
                    * falloff
                    * audio.gain
                    * signal_int(&audio.gain_signal, 100).clamp(0, 200) as f32
                    / 100.0
                    * signal_int(&audio.master, 10).clamp(0, 10) as f32
                    / 10.0;
                let pan = (dx * cos + dz * sin) / distance.max(1.0);
                if let Some(sound) = audio.clips[(seconds & 1) as usize].as_mut() {
                    sound.set_gain(gain);
                    if gain > 0.001 {
                        sound.play_panned(pan);
                        fps_trace(&format!("clock3d seconds={seconds} gain={gain:.3} pan={pan:.3} body={body_visible}"));
                    }
                }
            }
        }
    }
}

/// Project-authored settings. The game may load them, while the editor preview
/// owns the save action. Only explicitly declared keys and their ranges count.
pub(super) fn build_tuning(ctx: &mut Ctx, el: &Element) {
    use super::{set_int_if_changed, Node};
    use std::{collections::BTreeMap, fs, path::PathBuf};

    let preview = std::env::var("MOCIDAD_EDITOR_PREVIEW").as_deref() == Ok("1");
    if let Some(out) = int_signal_prop(ctx, el, "inEditor") {
        set_int_if_changed(&out, i32::from(preview));
    }
    let Some(name) = prop_string_value(ctx, el, "file") else {
        return;
    };
    // Keep author settings at the project root and restrict the filename.
    if !name.ends_with(".conf")
        || name.is_empty()
        || name.len() > 70
        || !name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b'.'))
    {
        return;
    }
    let Ok(root) = std::env::var("MOCIDA_ASSET_ROOT")
        .map(PathBuf::from)
        .or_else(|_| std::env::current_dir())
    else {
        return;
    };
    if !root.join("mocidad.project").is_file() {
        return;
    }
    let file = root.join(name);
    let mut values = BTreeMap::new();
    for child in &el.children {
        let Node::Element(value) = child else {
            continue;
        };
        if value.name != "TuneValue" {
            continue;
        }
        let Some(name) = prop_string_value(ctx, value, "key") else {
            continue;
        };
        let Some(signal) = int_signal_prop(ctx, value, "value") else {
            continue;
        };
        if name.len() > 48
            || name.is_empty()
            || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
        {
            continue;
        }
        let min = dim_prop(ctx, value, "min").unwrap_or(0.0) as i32;
        let max = (dim_prop(ctx, value, "max").unwrap_or(100.0) as i32).max(min);
        values.insert(name, (signal, min, max));
    }
    let loaded = int_signal_prop(ctx, el, "loaded");
    if signal_int(&loaded, 0) == 0 {
        if let Ok(text) = fs::read_to_string(&file) {
            for (key, raw) in text.lines().filter_map(|line| line.split_once('=')) {
                if let Some((signal, min, max)) = values.get(key.trim()) {
                    if let Ok(value) = raw.trim().parse::<i32>() {
                        set_int_if_changed(signal, value.clamp(*min, *max));
                    }
                }
            }
        }
        if let Some(loaded) = loaded {
            set_int_if_changed(&loaded, 1);
        }
    }
    let Some(save) = int_signal_prop(ctx, el, "save") else {
        return;
    };
    if !preview {
        return;
    }
    let result = int_signal_prop(ctx, el, "result");
    if let Ok(subscription) = save.borrow_mut().subscribe(move |_| {
        let text: String = values
            .iter()
            .map(|(key, (signal, min, max))| {
                format!("{key}={}\n", signal.borrow().get().clamp(*min, *max))
            })
            .collect();
        let temporary = file.with_extension(format!("{}.tmp", std::process::id()));
        let stored = fs::write(&temporary, text).and_then(|()| fs::rename(&temporary, &file));
        if let Err(error) = &stored {
            let _ = fs::remove_file(&temporary);
            eprintln!("Mocidad scene settings: {error}");
        }
        if let Some(result) = &result {
            set_int_if_changed(result, if stored.is_ok() { 1 } else { -1 });
        }
    }) {
        ctx.reactive._subs.push(subscription);
    };
}

/// Sampled vertex animation for one fixed mesh topology. Positions are little
/// endian i16 values in tenths of a millimeter. MVA2 extends the MVA1 idle and
/// walk data with sprint, crouch idle, crouch walk, seated idle, sit and stand.
struct VertexFrames {
    samples: Vec<i16>,
    coordinates: usize,
    idle_count: usize,
    walk_count: usize,
    idle_seconds: f32,
    extra: Vec<(usize, usize, f32)>,
    scratch: Vec<f32>,
    last_trace: Option<(String, f32)>,
}

impl VertexFrames {
    fn from_element(ctx: &Ctx, el: &Element, vertices: i32) -> Option<Self> {
        let name = prop_string_value(ctx, el, "motionCache")
            .filter(|name| super::mesh3d_find_file(name).is_some())
            .or_else(|| prop_string_value(ctx, el, "animationCache"))?;
        let path = super::mesh3d_find_file(&name).unwrap_or(name);
        let file = match std::fs::read(&path) {
            Ok(file) => file,
            Err(error) => {
                eprintln!("mui-runtime: cannot read vertex animation {path}: {error}");
                return None;
            }
        };
        let number = |at: usize| {
            file.get(at..at + 4)
                .and_then(|v| v.try_into().ok())
                .map(u32::from_le_bytes)
        };
        let format = file.get(..4)?;
        if format != b"MVA1" && format != b"MVA2" {
            return None;
        }
        let coordinates = number(4)? as usize;
        let idle_count = number(8)? as usize;
        let walk_count = number(12)? as usize;
        let idle_seconds = f32::from_bits(number(16)?);
        let walk_seconds = f32::from_bits(number(20)?);
        if coordinates != vertices as usize * 3
            || !(2..=256).contains(&idle_count)
            || !(2..=256).contains(&walk_count)
            || !(0.1..=60.0).contains(&idle_seconds)
            || !(0.1..=60.0).contains(&walk_seconds)
        {
            eprintln!("mui-runtime: animation cache does not match the mesh: {path}");
            return None;
        }
        let mut end = 24;
        let mut total_frames = idle_count + walk_count;
        let mut extra = Vec::new();
        if format == b"MVA2" {
            for _ in 0..6 {
                let count = number(end)? as usize;
                let seconds = f32::from_bits(number(end + 4)?);
                if !(2..=256).contains(&count) || !(0.1..=60.0).contains(&seconds) {
                    return None;
                }
                extra.push((total_frames, count, seconds));
                total_frames += count;
                end += 8;
            }
        }
        let body = file.get(end..)?;
        if body.len()
            != coordinates
                .checked_mul(total_frames)?
                .checked_mul(2)?
        {
            return None;
        }
        let samples = body
            .chunks_exact(2)
            .map(|x| i16::from_le_bytes([x[0], x[1]]))
            .collect();
        Some(Self {
            samples,
            coordinates,
            idle_count,
            walk_count,
            idle_seconds,
            extra,
            scratch: vec![0.0; coordinates],
            last_trace: std::env::var_os("MUI_FPS_TRACE").map(|_| {
                fps_trace(&format!("body animation loaded {path} frames={total_frames}"));
                (path, -1.0)
            }),
        })
    }

    fn apply(
        &mut self,
        mesh: &mut sys::UIMesh3D,
        elapsed: f32,
        phase: f32,
        gait: f32,
        direction: f32,
        run: f32,
        crouch: f32,
        seat: Option<(usize, f32, bool, f32)>,
    ) {
        fn indices(
            fraction: f32,
            count: usize,
            offset: usize,
            width: usize,
        ) -> (usize, usize, f32) {
            let position = fraction.rem_euclid(1.0) * count as f32;
            let frame = (position as usize).min(count - 1);
            (
                (offset + frame) * width,
                (offset + (frame + 1) % count) * width,
                position.fract(),
            )
        }
        let idle = indices(
            elapsed / self.idle_seconds,
            self.idle_count,
            0,
            self.coordinates,
        );
        let travel = phase / std::f32::consts::TAU;
        let walk = indices(
            if direction < -0.15 { -travel } else { travel },
            self.walk_count,
            self.idle_count,
            self.coordinates,
        );
        let weight = gait.clamp(0.0, 1.0);
        let blend = weight * weight * (3.0 - 2.0 * weight);
        let travel = if direction < -0.15 { -travel } else { travel };
        let extra = |clip: usize, value: f32, loops: bool| {
            let (offset, count, seconds) = *self.extra.get(clip.checked_sub(2)?)?;
            if loops {
                Some(indices(if clip == 2 || clip == 4 { value } else { value / seconds },
                    count, offset, self.coordinates))
            } else {
                let frame = value.clamp(0.0, 1.0) * (count - 1) as f32;
                let index = frame as usize;
                Some(((offset + index) * self.coordinates,
                      (offset + (index + 1).min(count - 1)) * self.coordinates,
                      frame.fract()))
            }
        };
        let sprint = extra(2, travel, true).unwrap_or(walk);
        let crouch_idle = extra(3, elapsed, true).unwrap_or(idle);
        let crouch_walk = extra(4, travel, true).unwrap_or(walk);
        let seat = seat.and_then(|(clip, value, loops, weight)| {
            extra(clip, value, loops).map(|frames| (frames, weight))
        });
        let crouch_move = (gait / 0.45).clamp(0.0, 1.0);
        let interpolate = |index: usize, (a, b, t): (usize, usize, f32)| {
            let first = self.samples[a + index] as f32;
            first + (self.samples[b + index] as f32 - first) * t
        };
        for (i, coordinate) in self.scratch.iter_mut().enumerate() {
            let lerp = |a, b, weight| a + (b - a) * weight;
            let stride = lerp(interpolate(i, walk), interpolate(i, sprint), run);
            let standing = lerp(interpolate(i, idle), stride, blend);
            let low = lerp(interpolate(i, crouch_idle), interpolate(i, crouch_walk), crouch_move);
            let value = if let Some((frames, weight)) = seat {
                lerp(standing, interpolate(i, frames), weight)
            } else {
                lerp(standing, low, crouch)
            };
            *coordinate = value * 0.0001;
        }
        if let Some((path, last)) = &mut self.last_trace {
            if elapsed - *last > 0.12 {
                *last = elapsed;
                let hash = self.scratch.iter().step_by(137)
                    .fold(0_u32, |hash, value| hash.rotate_left(5) ^ value.to_bits());
                fps_trace(&format!("body animation frame {path} t={elapsed:.3} run={run:.2} crouch={crouch:.2} pose={hash:08x}"));
            }
        }
        unsafe { sys::UIScene3D_MeshSetVertexFrame(mesh, self.scratch.as_ptr(), mesh.vertexCount) };
    }
}
