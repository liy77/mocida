//! Polled input for games: held keys, mouse buttons and the active gamepad.
//! Key and mouse state follows the window's events (and the automation
//! API's `keydown` / `keyup`).

use std::ffi::{CStr, CString};

use mocida_sys as sys;

/// True while the key named `name` is held (SDL key names: "Space", "A",
/// "Left", "Left Shift", "Return", "Escape").
pub fn key_down(name: &str) -> bool {
    let Ok(c) = CString::new(name) else { return false };
    unsafe { sys::UIInput_KeyDown(c.as_ptr()) != 0 }
}

/// True while mouse button `button` (1 = left, 2 = middle, 3 = right) is held.
pub fn mouse_down(button: u8) -> bool {
    unsafe { sys::UIInput_MouseDown(button as i32) != 0 }
}


// Available in the native input ABI even with a previously generated SDK header.
unsafe extern "C" {
    fn UIInput_PadActive() -> i32;
    fn UIInput_PadId() -> u32;
    fn UIInput_PadModel() -> *const std::ffi::c_char;
}

/// Last intentional input came from a pad, even when a mouse is also attached.
pub fn pad_active() -> bool {
    unsafe { UIInput_PadActive() != 0 }
}

pub fn pad_id() -> u32 {
    unsafe { UIInput_PadId() }
}

pub fn pad_model() -> String {
    unsafe { CStr::from_ptr(UIInput_PadModel()).to_string_lossy().into_owned() }
}

/// Radial dead zone with continuous speed and a circular outer limit.
pub fn pad_stick(right: bool) -> (f32, f32) {
    let first = if right { 2 } else { 0 };
    let (x, y) = (pad_axis(first), pad_axis(first + 1));
    let radius = x.hypot(y);
    let dead = if right { 0.16 } else { 0.21 };
    if radius <= dead { return (0.0, 0.0); }
    let speed = (radius.min(1.0) - dead) / (1.0 - dead);
    let gain = if right { speed * (0.35 + 0.65 * speed) } else { speed };
    (x * gain / radius, y * gain / radius)
}

/// Tracks the last used gamepad; true when one is available.
pub fn poll_gamepad() -> bool {
    unsafe { sys::UIInput_PollGamepad() != 0 }
}

/// True while gamepad button `button` (SDL_GamepadButton order: 0 south,
/// 1 east, 2 west, 3 north, 4 back, 5 guide, 6 start, 7 left stick,
/// 8 right stick, 9 left shoulder, 10 right shoulder, 11..14 d-pad up,
/// down, left, right) is held.
pub fn pad_button(button: i32) -> bool {
    unsafe { sys::UIInput_PadButton(button) != 0 }
}

/// Gamepad axis (SDL_GamepadAxis order: 0 left x, 1 left y, 2 right x,
/// 3 right y in -1..1; 4 left trigger, 5 right trigger in 0..1).
pub fn pad_axis(axis: i32) -> f32 {
    unsafe { sys::UIInput_PadAxis(axis) }
}

/// The connected gamepad's name, or "".
pub fn pad_name() -> String {
    unsafe {
        let p = sys::UIInput_PadName();
        if p.is_null() { String::new() } else { CStr::from_ptr(p).to_string_lossy().into_owned() }
    }
}

/// Coarse family: `"playstation"`, `"xbox"`, `"nintendo"`, `"generic"`, or `""`.
pub fn pad_kind() -> String {
    unsafe {
        let p = sys::UIInput_PadKind();
        if p.is_null() { String::new() } else { CStr::from_ptr(p).to_string_lossy().into_owned() }
    }
}

/// SDL_GamepadButton indices (shared across PS / Xbox / Switch via SDL DB).
pub mod btn {
    pub const SOUTH: i32 = 0;
    pub const EAST: i32 = 1;
    pub const WEST: i32 = 2;
    pub const NORTH: i32 = 3;
    pub const BACK: i32 = 4;
    pub const GUIDE: i32 = 5;
    pub const START: i32 = 6;
    pub const LEFT_STICK: i32 = 7;
    pub const RIGHT_STICK: i32 = 8;
    pub const LEFT_SHOULDER: i32 = 9;
    pub const RIGHT_SHOULDER: i32 = 10;
    pub const DPAD_UP: i32 = 11;
    pub const DPAD_DOWN: i32 = 12;
    pub const DPAD_LEFT: i32 = 13;
    pub const DPAD_RIGHT: i32 = 14;
}

/// Scales later rumbles. `scale` is 0..1. Returns the stored scale.
pub fn set_rumble_scale(scale: f32) -> f32 {
    unsafe { sys::UIInput_SetRumbleScale(scale) }
}

/// The scale applied on top of every rumble intensity.
pub fn rumble_scale() -> f32 {
    unsafe { sys::UIInput_RumbleScale() }
}

/// Vibrates the connected pad.
///
/// `low` and `high` are the heavy and light motors, 0..1.
/// `left_trigger` and `right_trigger` are the trigger motors, 0..1.
/// `duration_ms` is how long it lasts; 0 stops it.
/// Returns whether a pad accepted the effect.
pub fn rumble(low: f32, high: f32, left_trigger: f32, right_trigger: f32, duration_ms: i32) -> bool {
    unsafe { sys::UIInput_Rumble(low, high, left_trigger, right_trigger, duration_ms) != 0 }
}

/// Stops every rumble motor.
pub fn stop_rumble() {
    unsafe { sys::UIInput_StopRumble() };
}

/// Adaptive trigger side: left (L2) or right (R2).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AdaptiveTriggerSide {
    Left = 0,
    Right = 1,
}

/// DualSense adaptive trigger modes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AdaptiveTriggerMode {
    /// No resistance.
    Off = 0,
    /// Continuous resistance from `start`.
    Feedback = 1,
    /// Resistance between `start` and `end` (weapon-click feel).
    Weapon = 2,
    /// Vibrates the trigger at `frequency` / `amplitude`.
    Vibration = 3,
}

impl AdaptiveTriggerSide {
    pub fn from_name(name: &str) -> Self {
        match name.trim().to_ascii_lowercase().as_str() {
            "right" | "r2" | "rt" | "1" => Self::Right,
            _ => Self::Left,
        }
    }
}

impl AdaptiveTriggerMode {
    pub fn from_name(name: &str) -> Self {
        match name.trim().to_ascii_lowercase().as_str() {
            "feedback" | "rigid" | "1" => Self::Feedback,
            "weapon" | "pulse" | "2" => Self::Weapon,
            "vibration" | "vibrate" | "3" => Self::Vibration,
            _ => Self::Off,
        }
    }
}

/// True when the connected pad supports DualSense adaptive triggers.
pub fn has_adaptive_triggers() -> bool {
    unsafe { sys::UIInput_HasAdaptiveTriggers() != 0 }
}

/// Configures one DualSense adaptive trigger.
///
/// `start` / `end` / `force` / `frequency` / `amplitude` are 0..1.
/// Unused parameters for a mode are ignored. Returns whether a DualSense
/// accepted the effect.
pub fn set_adaptive_trigger(
    side: AdaptiveTriggerSide,
    mode: AdaptiveTriggerMode,
    start: f32,
    end: f32,
    force: f32,
    frequency: f32,
    amplitude: f32,
) -> bool {
    unsafe {
        sys::UIInput_SetAdaptiveTrigger(
            side as i32,
            mode as i32,
            start,
            end,
            force,
            frequency,
            amplitude,
        ) != 0
    }
}

/// Turns both adaptive triggers off.
pub fn clear_adaptive_triggers() {
    unsafe { sys::UIInput_ClearAdaptiveTriggers() };
}

/// Holds or releases `name` as if its key event had arrived.
pub fn set_key(name: &str, down: bool) {
    if let Ok(c) = CString::new(name) {
        unsafe { sys::UIInput_SetKey(c.as_ptr(), down as i32) };
    }
}

unsafe extern "C" {
    fn UIInput_SetRelativeMouse(enabled: i32) -> i32;
    fn UIInput_RelativeMouse() -> i32;
    fn UIInput_ConsumeMouseDelta(dx: *mut f32, dy: *mut f32);
}

/// Enable/disable relative mouse (FPS look). Returns whether it succeeded.
pub fn set_relative_mouse(enabled: bool) -> bool {
    unsafe { UIInput_SetRelativeMouse(i32::from(enabled)) != 0 }
}

/// True while relative mouse mode is active.
pub fn relative_mouse() -> bool {
    unsafe { UIInput_RelativeMouse() != 0 }
}

/// Accumulated mouse motion since the last consume, then clears it.
pub fn consume_mouse_delta() -> (f32, f32) {
    let mut dx = 0.0f32;
    let mut dy = 0.0f32;
    unsafe { UIInput_ConsumeMouseDelta(&mut dx, &mut dy) };
    (dx, dy)
}
