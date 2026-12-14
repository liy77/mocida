//! Engine-owned first-person walk controller for MUI `Scene3D(fps: true)`.
//!
//! mocida only renders the camera and answers capsule queries; this module
//! owns move / look / crouch / sprint / jump / footsteps / nearExit.

use mocida::sys::{UICamera3D, UIFpsController, UIScene3D};

/// Tunables seeded from Scene3D MUI props (and mirrored onto `UIFpsController`).
#[derive(Clone, Debug)]
pub struct FirstPersonConfig {
    pub eye_height: f32,
    pub radius: f32,
    pub move_speed: f32,
    pub sprint_speed: f32,
    pub mouse_sens: f32,
    pub gravity: f32,
    pub jump_speed: f32,
    pub pitch_min: f32,
    pub pitch_max: f32,
    pub floor_y: f32,
    pub house_stairs: bool,
    pub near_exit_z: f32,
    pub accel: f32,
    pub decel: f32,
    pub air_control: f32,
    pub step_interval: f32,
    pub sprint_fov_mul: f32,
    pub crouch_eye: f32,
}

impl Default for FirstPersonConfig {
    fn default() -> Self {
        Self {
            eye_height: 170.0,
            radius: 28.0,
            move_speed: 260.0,
            sprint_speed: 360.0,
            mouse_sens: 0.10,
            gravity: 1600.0,
            jump_speed: 420.0,
            pitch_min: -89.0,
            pitch_max: 89.0,
            floor_y: 500.0,
            house_stairs: false,
            near_exit_z: 0.0,
            accel: 8.0,
            decel: 10.0,
            air_control: 0.30,
            step_interval: 95.0,
            sprint_fov_mul: 1.05,
            crouch_eye: 0.0,
        }
    }
}

/// Per-frame wish / capture intents from remappable binds.
#[derive(Clone, Copy, Debug, Default)]
pub struct FirstPersonInput {
    pub forward: f32,
    pub strafe: f32,
    pub sprint: bool,
    pub crouch: bool,
    pub jump: bool,
    pub uncapture: bool,
    pub capture: bool,
    pub fixed_eye: Option<f32>,
}

/// Live first-person state driven each frame by the engine.
#[derive(Clone, Debug)]
pub struct FirstPersonController {
    pub cfg: FirstPersonConfig,
    pub vx: f32,
    pub vz: f32,
    pub vy: f32,
    pub grounded: bool,
    pub crouching: bool,
    pub eye_live: f32,
    pub look_fov: f32,
    pub step_accum: f32,
    pub step_pulse: i32,
    pub near_exit: i32,
    pub surface: i32,
    pub captured: bool,
    pub want_capture: bool,
    pub look_settle: i32,
    pub uncapture_latch: bool,
    pub last_pc: u64,
}

impl FirstPersonController {
    pub fn new(cfg: FirstPersonConfig) -> Self {
        let eye = cfg.eye_height;
        Self {
            cfg,
            vx: 0.0,
            vz: 0.0,
            vy: 0.0,
            grounded: true,
            crouching: false,
            eye_live: eye,
            look_fov: 78.0,
            step_accum: 0.0,
            step_pulse: 0,
            near_exit: 0,
            surface: 0,
            captured: false,
            want_capture: false,
            look_settle: 0,
            uncapture_latch: false,
            last_pc: 0,
        }
    }

    /// Seed pose after `EnableFps` (camera already placed by mocida).
    pub fn reset_motion(&mut self) {
        self.vx = 0.0;
        self.vz = 0.0;
        self.vy = 0.0;
        self.grounded = true;
        self.step_accum = 0.0;
        self.eye_live = self.cfg.eye_height;
        self.look_fov = 78.0;
        self.captured = false;
        self.want_capture = false;
        self.look_settle = 0;
        self.uncapture_latch = false;
        self.last_pc = 0;
        let _ = mocida::input::consume_mouse_delta();
    }

    fn dt_from_clock(&mut self) -> f32 {
        let now = unsafe { mocida::sys::SDL_GetTicks() } as u64;
        let dt = if self.last_pc == 0 {
            1.0 / 60.0
        } else {
            ((now.saturating_sub(self.last_pc)) as f32 / 1000.0).clamp(0.0, 0.05)
        };
        self.last_pc = now;
        if dt < 1e-4 {
            1.0 / 60.0
        } else {
            dt
        }
    }

    /// Step simulation and write camera + mirrored `UIFpsController` fields.
    pub fn step(
        &mut self,
        scene: *mut UIScene3D,
        cam: &mut UICamera3D,
        fp: &mut UIFpsController,
        input: FirstPersonInput,
        paused: bool,
        surface: i32,
    ) {
        self.surface = if surface != 0 { 1 } else { 0 };
        fp.surface = self.surface;
        let dt = self.dt_from_clock();

        if paused {
            if self.captured {
                let _ = mocida::input::set_relative_mouse(false);
                self.captured = false;
            }
            self.want_capture = false;
            let _ = mocida::input::consume_mouse_delta();
            if self.cfg.near_exit_z != 0.0 {
                self.near_exit = i32::from(cam.z <= self.cfg.near_exit_z);
            } else {
                self.near_exit = 0;
            }
            self.mirror_to_fps(fp);
            fp.paused = 1;
            fp.captured = 0;
            return;
        }
        fp.paused = 0;

        if self.want_capture && !self.captured {
            let _ = mocida::input::consume_mouse_delta();
            if mocida::input::set_relative_mouse(true) {
                self.captured = true;
                self.want_capture = false;
                let _ = mocida::input::consume_mouse_delta();
                self.look_settle = 20;
            }
        }

        let unc = input.uncapture;
        if unc && !self.uncapture_latch && self.captured {
            let _ = mocida::input::set_relative_mouse(false);
            self.captured = false;
        }
        self.uncapture_latch = unc;
        if !self.captured && input.capture {
            self.want_capture = true;
        }

        let (mut mdx, mut mdy) = mocida::input::consume_mouse_delta();
        if self.look_settle > 0 {
            self.look_settle -= 1;
            mdx = 0.0;
            mdy = 0.0;
        }
        let (stick_x, stick_y) = mocida::input::pad_stick(true);
        if self.captured || stick_x != 0.0 || stick_y != 0.0 {
            // Pad look is angular velocity, independent of mouse capture and frame rate.
            cam.yaw += stick_x * 180.0 * dt;
            cam.pitch -= stick_y * 126.0 * dt;
            if self.captured && mdx.is_finite() && mdy.is_finite() {
                cam.yaw += mdx * self.cfg.mouse_sens;
                cam.pitch -= mdy * self.cfg.mouse_sens;
            }
            if !cam.pitch.is_finite() {
                cam.pitch = -4.0;
            }
            if !cam.yaw.is_finite() {
                cam.yaw = 0.0;
            }
            cam.pitch = cam.pitch.clamp(self.cfg.pitch_min, self.cfg.pitch_max);
            while cam.yaw >= 360.0 {
                cam.yaw -= 360.0;
            }
            while cam.yaw < 0.0 {
                cam.yaw += 360.0;
            }
        }
        /* Guard against NaN camera after bad mouse/delta frames (explodes render). */
        if !(cam.x.is_finite() && cam.y.is_finite() && cam.z.is_finite()) {
            cam.x = 526.0;
            cam.y = self.cfg.floor_y - self.cfg.eye_height;
            cam.z = 123.0;
            self.vx = 0.0;
            self.vz = 0.0;
            self.vy = 0.0;
        }

        if let Some(eye) = input.fixed_eye {
            // Look still uses the normal capture path while a scene controls the pose.
            self.vx = 0.0;
            self.vz = 0.0;
            self.vy = 0.0;
            self.grounded = true;
            self.crouching = false;
            self.eye_live = eye;
            self.step_accum = 0.0;
            self.near_exit = 0;
            self.look_fov += (78.0 - self.look_fov) * (8.0 * dt).clamp(0.0, 1.0);
            cam.y = self.cfg.floor_y - eye;
            self.mirror_to_fps(fp);
            fp.captured = i32::from(self.captured);
            fp.wantCapture = i32::from(self.want_capture);
            return;
        }

        let yaw_r = cam.yaw.to_radians();
        let (fx, fz) = (yaw_r.sin(), -yaw_r.cos());
        let (rx, rz) = (yaw_r.cos(), yaw_r.sin());

        let wish_f = input.forward.clamp(-1.0, 1.0);
        let wish_s = input.strafe.clamp(-1.0, 1.0);
        let mut tx = fx * wish_f + rx * wish_s;
        let mut tz = fz * wish_f + rz * wish_s;

        let crouch_held = input.crouch;
        self.crouching = crouch_held;
        if self.eye_live <= 1.0 {
            self.eye_live = self.cfg.eye_height;
        }
        let crouch_eye = if self.cfg.crouch_eye > 1.0 {
            self.cfg.crouch_eye
        } else {
            self.cfg.eye_height * 0.58
        };
        let want_eye = if crouch_held {
            crouch_eye
        } else {
            self.cfg.eye_height
        };
        let ew = (14.0 * dt).clamp(0.0, 1.0);
        self.eye_live += (want_eye - self.eye_live) * ew;
        let eye = if self.eye_live > 1.0 {
            self.eye_live
        } else {
            self.cfg.eye_height
        };

        let tlen = (tx * tx + tz * tz).sqrt();
        let mut target_speed = self.cfg.move_speed;
        let mut is_sprint = false;
        if self.cfg.sprint_speed > 0.0
            && self.grounded
            && input.sprint
            && !crouch_held
            && tlen > 0.0001
        {
            target_speed = self.cfg.sprint_speed;
            is_sprint = true;
        } else if crouch_held {
            target_speed = self.cfg.move_speed * 0.45;
        }
        if tlen > 0.0001 {
            let scale = target_speed / tlen.max(1.0);
            tx *= scale;
            tz *= scale;
        } else {
            tx = 0.0;
            tz = 0.0;
        }

        let hvx = self.vx;
        let hvz = self.vz;
        let dot = tx * hvx + tz * hvz;
        let mut a = if dot > 0.0 {
            if self.cfg.accel > 0.1 {
                self.cfg.accel
            } else {
                8.0
            }
        } else if self.cfg.decel > 0.1 {
            self.cfg.decel
        } else {
            10.0
        };
        if !self.grounded {
            a *= self.cfg.air_control.clamp(0.0, 1.0);
        }
        // Integrate both velocity and distance under constant input, including
        // coasting with zero air control. Endpoint Euler changes travel with FPS.
        let w = -(-a * dt).exp_m1();
        let response = if a > 1e-5 { w / a } else { dt };
        self.vx = hvx + (tx - hvx) * w;
        self.vz = hvz + (tz - hvz) * w;

        let previous_x = cam.x;
        let previous_z = cam.z;
        let was_grounded = self.grounded;
        let mx = tx * dt + (hvx - tx) * response;
        let mz = tz * dt + (hvz - tz) * response;
        // Subdivide fast diagonals and stop only the blocked component.
        let steps = (mx.hypot(mz) / (self.cfg.radius * 0.5).max(1.)).ceil().clamp(1., 32.) as i32;
        let (mut dx, mut dz) = (mx / steps as f32, mz / steps as f32);
        for _ in 0..steps {
            if !mocida::capsule_blocked(scene, cam.x + dx, cam.y, cam.z, self.cfg.radius, eye) {
                cam.x += dx;
            } else {
                self.vx = 0.;
                dx = 0.;
            }
            if !mocida::capsule_blocked(scene, cam.x, cam.y, cam.z + dz, self.cfg.radius, eye) {
                cam.z += dz;
            } else {
                self.vz = 0.;
                dz = 0.;
            }
        }
        mocida::resolve_capsule_xz(scene, &mut cam.x, cam.y, &mut cam.z, self.cfg.radius, eye);

        // The west kitchen stairwell rises to the second floor. Keep the
        // upper landing active while the player walks away from the stairs.
        if self.cfg.house_stairs && cam.x < -350.0 && cam.z > -320.0 && cam.z < 250.0 {
            let progress = ((250.0 - cam.z) / 570.0).clamp(0.0, 1.0);
            self.cfg.floor_y = 500.0 - 360.0 * progress;
        } else if self.cfg.house_stairs && cam.x < 145.0 && cam.z < -320.0 && (self.cfg.floor_y < 300.0 || cam.y < 100.0) {
            self.cfg.floor_y = 140.0;
        } else if self.cfg.house_stairs && (self.cfg.floor_y < 300.0 || cam.y < 100.0) && cam.x > -350.0 && cam.x < 145.0 {
            self.cfg.floor_y = 140.0;
        } else if self.cfg.house_stairs && (cam.x > 145.0 || cam.z > 250.0) {
            self.cfg.floor_y = 500.0;
        }

        if self.grounded && !crouch_held && input.jump {
            self.vy = -self.cfg.jump_speed;
            self.grounded = false;
        }
        cam.y += (self.vy + 0.5 * self.cfg.gravity * dt) * dt;
        self.vy += self.cfg.gravity * dt;
        let stand_y = self.cfg.floor_y - eye;
        if cam.y > stand_y {
            cam.y = stand_y;
            self.vy = 0.0;
            self.grounded = true;
        } else if cam.y < stand_y - 400.0 {
            cam.y = stand_y;
            self.vy = 0.0;
        }
        if self.grounded {
            cam.y = stand_y;
        }

        let traveled = (cam.x - previous_x).hypot(cam.z - previous_z);
        if was_grounded && self.grounded && traveled > 0.5 * dt {
            self.step_accum += traveled;
            let interval = if self.cfg.step_interval > 4.0 {
                self.cfg.step_interval
            } else {
                24.0
            };
            if self.step_accum >= interval {
                self.step_accum -= interval;
                self.step_pulse = self.step_pulse.wrapping_add(1);
            }
        }

        self.near_exit = if self.cfg.near_exit_z != 0.0 {
            i32::from(cam.z <= self.cfg.near_exit_z)
        } else {
            0
        };

        let base_fov = 78.0;
        let mul = if self.cfg.sprint_fov_mul < 1.0 {
            1.05
        } else {
            self.cfg.sprint_fov_mul
        };
        let want = if is_sprint {
            base_fov * mul
        } else {
            base_fov
        };
        if self.look_fov < 1.0 {
            self.look_fov = base_fov;
        }
        let fw = (8.0 * dt).clamp(0.0, 1.0);
        self.look_fov += (want - self.look_fov) * fw;

        self.mirror_to_fps(fp);
        fp.captured = i32::from(self.captured);
        fp.wantCapture = i32::from(self.want_capture);
    }

    fn mirror_to_fps(&self, fp: &mut UIFpsController) {
        fp.vx = self.vx;
        fp.vz = self.vz;
        fp.vy = self.vy;
        fp.grounded = i32::from(self.grounded);
        fp.crouching = i32::from(self.crouching);
        fp.eyeLive = self.eye_live;
        fp.lookFov = self.look_fov;
        fp.stepAccum = self.step_accum;
        fp.stepPulse = self.step_pulse;
        fp.nearExit = self.near_exit;
        fp.surface = self.surface;
        fp.eyeHeight = self.cfg.eye_height;
        fp.radius = self.cfg.radius;
        fp.moveSpeed = self.cfg.move_speed;
        fp.sprintSpeed = self.cfg.sprint_speed;
        fp.mouseSens = self.cfg.mouse_sens;
        fp.gravity = self.cfg.gravity;
        fp.jumpSpeed = self.cfg.jump_speed;
        fp.pitchMin = self.cfg.pitch_min;
        fp.pitchMax = self.cfg.pitch_max;
        fp.floorY = self.cfg.floor_y;
        fp.nearExitZ = self.cfg.near_exit_z;
        fp.accel = self.cfg.accel;
        fp.decel = self.cfg.decel;
        fp.airControl = self.cfg.air_control;
        fp.stepInterval = self.cfg.step_interval;
        fp.sprintFovMul = self.cfg.sprint_fov_mul;
        fp.crouchEye = self.cfg.crouch_eye;
    }
}
