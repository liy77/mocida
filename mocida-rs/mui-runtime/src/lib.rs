//! MUI runtime — builds a **reactive** mocida widget tree from the MUI
//! component AST.
//!
//! Covers M1 (static structure) **and** the M3 reactivity core: `mut x =
//! signal(n)` becomes a real mocida [`Signal`], `${x}` interpolation
//! subscribes the text widget to its signals (so it re-renders on change), and
//! event handlers (`onClick: { x += 1 }`) mutate the signal — which fires the
//! subscriptions synchronously. The counter example is fully live.
//!
//! Scope of the live subset (everything else still renders statically):
//! - State: `signal(<int>)` / `signal(<param>)` — integer signals.
//! - Interpolation: `"… ${x} …"` text, one-way reactive.
//! - Handlers: `x += n`, `x -= n`, `x++`, `x--`, `x = x ± n`, `x = <int>`
//!   (see [`mui_syntax::ast::HandlerAction`]).
//! - `Button(label, onClick: {…})` is a real button wired to its handler.
//! - `Timer(interval:, clock:, onTick:)` — host-polled periodic ticker
//!   ([`Reactive::poll_timers`]); `clock:` advances an `HH:MM:SS` string signal.
//! Richer expressions / control-flow re-evaluation come later.
//!
//! ```no_run
//! # fn demo() -> Result<(), Box<dyn std::error::Error>> {
//! let source = r#"view Hi() { Text("hello", size: 24) }"#;
//! let doc = mui_syntax::parse(source);
//! let view = &doc.views[0];
//! let mut app = mocida::App::new(&view.name, 800, 600)?;
//! let (children, _reactive) = mui_runtime::build_view(view)?;
//! app.set_children(children);
//! // keep `_reactive` alive for the whole app loop — it owns the signals.
//! app.show().run();
//! # Ok(())
//! # }
//! ```

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::ffi::CString;
use std::ptr::NonNull;
use std::rc::Rc;
use std::sync::{Mutex, OnceLock};

use crate::device_profiles::DeviceProfile;
use crate::device_simulator::DeviceOrientation;
use mikasa_syntax::expr::{BinOp, Expr, ExprKind, Literal, StrPart, StrTemplate, UnOp};
use mocida::sys as msys;
use mocida::text::by_ptr;
use mocida::canvas::Canvas;
use mocida::{
    BackdropMaterial, BillboardMode, Button, Checkbox, Children, Color, Cursor, Dialog, FillMode,
    FontStyle, GestureArea, GestureKind, GfxMode, Glass, GlassThickness, Grid, GridView,
    HorizontalAlign, Image, ListView, MetalPreset, MouseArea, MouseAreaEvent, NavBar, ProgressBar, RadioButton,
    Rectangle, Scene3D, Scroll, SegmentedControl, Shadow, ShaderLang, ShaderLibrary, Signal, Slider,
    Sound, Spinner, Stack, StackAlign, StackJustify, StackOrientation, Switch, TabBar, Text,
    TextArea, TextField, TextHAlign, TextVAlign, VerticalAlign, VibrancyState, Video, WebView,
    Widget, WrapMode,
};
use mui_syntax::ast::{
    Element, Handler, HandlerAction, MuiValue, Node, Prop, PropValue, View,
};
use mui_syntax::loader::Registry;
use mui_syntax::style::{self, Anchor, HAnchor, ReactiveEnv, Rgba, ShadowSpec, VAnchor};

/// Build a `ReactiveEnv` from the live signal slot. Only platform-related
/// signals (`is_macos`, `is_windows`, `is_linux`) are mirrored into the env;
/// the full signal table would be wasteful and would change the invalidation
/// graph (every text rendering would then depend on every signal).
///
/// Returns an empty env if the slot has none of the platform signals set —
/// the reactive evaluators treat a missing entry the same as a present-but-
/// unparseable one, so this is safe to call unconditionally.
///
/// Exposed (not `pub(crate)`) because the integration tests in
/// `tests/reactive_padding.rs` drive this directly to validate the
/// runtime→mui-syntax contract end-to-end without going through the C-side
/// render pipeline.
pub fn build_reactive_env(reactive: &Reactive) -> ReactiveEnv {
    let mut env = ReactiveEnv::default();
    for name in ["is_macos", "is_windows", "is_linux"] {
        if let Some(v) = reactive.get_str(name) {
            env.signals.insert(name.to_string(), v);
        }
    }
    env
}

pub mod mui_loading;
pub mod device_profiles;
pub mod device_simulator;
pub mod device_frames;
pub mod platform;
pub mod native;
pub mod play3d;
mod device_frame_catalog;
mod glb;
mod image_source;
mod highlight;
mod stack_layout;
mod layout;
mod field_audio;
pub mod world_audio;
pub mod world_systems;
pub mod world_query;
mod world_audio_bind;
pub mod components;
mod first_person;
mod world_scene;
mod scene_features;
use layout::Layout;

/// High-level runtime handle that owns a `UIApp`.
///
/// This is intentionally a thin wrapper: it keeps the raw app pointer
/// accessible so the device-simulator wrappers can pass it straight to the
/// C API.
pub struct Runtime {
    pub app: NonNull<msys::UIApp>,
    pub(crate) drop_app: bool,
}

impl Runtime {
    /// Create a new runtime with a fresh `UIApp` window.
    pub fn new(title: &str, width: i32, height: i32) -> std::result::Result<Self, mocida::Error> {
        let title_c = CString::new(title)?;
        let ptr = unsafe { msys::UIApp_Create(title_c.as_ptr(), width, height) };
        if ptr.is_null() {
            return Err(mocida::Error::Null("UIApp_Create"));
        }
        Ok(Self {
            app: NonNull::new(ptr).expect("UIApp_Create returned a null pointer"),
            drop_app: true,
        })
    }

    /// Wrap a raw `UIApp*` that is owned elsewhere.
    ///
    /// # Safety
    /// `ptr` must be a valid, non-null `UIApp*` that outlives this `Runtime`.
    /// The constructed `Runtime` uses `drop_app: false`, so the caller keeps
    /// ownership of `UIApp`; this wrapper will not destroy or double-free it.
    pub unsafe fn from_raw(ptr: *mut msys::UIApp) -> Self {
        Self {
            app: NonNull::new(ptr).expect("null UIApp pointer passed to Runtime::from_raw"),
            drop_app: false,
        }
    }

    /// Borrow the raw `UIApp*` for C interop.
    pub fn as_ptr(&self) -> *mut msys::UIApp {
        self.app.as_ptr()
    }

    /// Enable the device simulator for this runtime.
    ///
    /// See [`device_simulator::enable`] for details.
    pub fn enable_device_simulator(
        &mut self,
        profile: &DeviceProfile,
        frame_png_path: Option<&str>,
        host_scale: f32,
        orientation: DeviceOrientation,
    ) -> std::result::Result<(), mocida::Error> {
        crate::device_simulator::enable(self, profile, frame_png_path, host_scale, orientation)
    }

    /// Simulate a real device from the frame catalog (`iphone-17-pro`,
    /// `pixel-9-pro`, …) in `color` (its first color when `None`). The frame
    /// is downloaded into the cache the first time; returns the profile in
    /// use. See [`device_frames`].
    pub fn enable_device_frames(
        &mut self,
        device: &crate::device_frames::FrameDevice,
        color: Option<&str>,
        host_scale: f32,
        orientation: DeviceOrientation,
    ) -> std::result::Result<DeviceProfile, String> {
        let variant = device.variant(color);
        let (frame, mask) = crate::device_frames::ensure_files(device, variant)?;
        let profile = device.profile();
        crate::device_simulator::enable_frames(self, &profile, &frame, &mask, host_scale, orientation)
            .map_err(|e| e.to_string())?;
        Ok(profile)
    }

    /// Disable the device simulator for this runtime.
    ///
    /// See [`device_simulator::disable`] for details.
    pub fn disable_device_simulator(&mut self) {
        crate::device_simulator::disable(self);
    }

    /// Returns whether the device simulator is currently enabled.
    ///
    /// See [`device_simulator::is_enabled`] for details.
    pub fn is_device_simulator_enabled(&self) -> bool {
        crate::device_simulator::is_enabled(self)
    }

    /// Returns the current simulator orientation.
    ///
    /// See [`device_simulator::orientation`] for details.
    pub fn device_simulator_orientation(&self) -> DeviceOrientation {
        crate::device_simulator::orientation(self)
    }

    /// Set the simulator orientation.
    ///
    /// See [`device_simulator::set_orientation`] for details.
    pub fn set_device_simulator_orientation(&mut self, orientation: DeviceOrientation) {
        crate::device_simulator::set_orientation(self, orientation);
    }

    /// Toggle the simulator orientation between portrait and landscape.
    ///
    /// See [`device_simulator::toggle_orientation`] for details.
    pub fn toggle_device_simulator_orientation(&mut self) {
        crate::device_simulator::toggle_orientation(self);
    }

    /// Convert a window-coordinate point to simulated device coordinates.
    ///
    /// See [`device_simulator::window_to_device`] for details.
    pub fn device_simulator_window_to_device(&self, wx: f32, wy: f32) -> (f32, f32) {
        crate::device_simulator::window_to_device(self, wx, wy)
    }

    /// Convert a simulated device-coordinate point to window coordinates.
    ///
    /// See [`device_simulator::device_to_window`] for details.
    pub fn device_simulator_device_to_window(&self, dx: f32, dy: f32) -> (f32, f32) {
        crate::device_simulator::device_to_window(self, dx, dy)
    }
}

impl Drop for Runtime {
    fn drop(&mut self) {
        if self.drop_app {
            unsafe {
                msys::UIApp_Destroy(self.app.as_ptr());
            }
        }
    }
}

/// Anything that can go wrong while turning the AST into widgets.
#[derive(Debug)]
pub enum BuildError {
    /// A `mocida` wrapper call failed (allocation / FFI).
    Mocida(mocida::Error),
    /// The element/feature isn't implemented in the runtime yet.
    Unsupported(String),
}

impl std::fmt::Display for BuildError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            BuildError::Mocida(e) => write!(f, "mocida error: {e}"),
            BuildError::Unsupported(what) => write!(f, "unsupported in runtime: {what}"),
        }
    }
}

impl std::error::Error for BuildError {}

impl From<mocida::Error> for BuildError {
    fn from(e: mocida::Error) -> Self {
        BuildError::Mocida(e)
    }
}

type Result<T> = std::result::Result<T, BuildError>;


/// A live `Timer(interval:, onTick:, clock:)` registered during build. The host
/// must call [`Reactive::poll_timers`] once per frame (see mui-dev's
/// `mui_host_frame_poll` / `App::on_tick`).
struct TimerEntry {
    interval_ms: u64,
    /// Wall time of the last fire (`SDL_GetTicks`).
    last_ms: Cell<u64>,
    elapsed_ms: Option<Rc<RefCell<Signal<i32>>>>,
    /// Game seconds added to `clock` each fire (default 1).
    step_secs: u32,
    /// When false, the timer is armed but silent (e.g. `running: false`).
    running: bool,
    /// Optional int signal that gates running (`running: flag` where flag is 0/1).
    running_sig: Option<Rc<RefCell<Signal<i32>>>>,
    on_tick: Option<RefCell<Box<dyn FnMut()>>>,
    /// Optional string signal holding `HH:MM:SS` — advanced by `step_secs` each fire.
    clock: Option<Rc<RefCell<Signal<String>>>>,
    /// Majora-style dial: int seconds-since-midnight → sun/moon/hand positions.
    orbit_secs: Option<Rc<RefCell<Signal<i32>>>>,
    /// Dial size in px (default 148). Icon size for centering overlays (default 28).
    orbit_size: f32,
    orbit_icon: f32,
    /// Top-left of the dial in the root freeLayout (added to every orbit coord).
    orbit_origin_x: f32,
    orbit_origin_y: f32,
    /// Fixed-point scale for orbit signals (1 = px, 10 = deci-px). Use
    /// `x: sunX / orbitUnit` in MUI so sub-pixel motion stays visible on small dials.
    orbit_unit: f32,
    /// Game-seconds advanced per timer fire (for smooth orbit interp between ticks).
    /// Should match `onTick`’s `clockSec += N` (Majora default 24).
    orbit_step: f32,
    sun_x: Option<Rc<RefCell<Signal<i32>>>>,
    sun_y: Option<Rc<RefCell<Signal<i32>>>>,
    moon_x: Option<Rc<RefCell<Signal<i32>>>>,
    moon_y: Option<Rc<RefCell<Signal<i32>>>>,
    hand_x: Option<Rc<RefCell<Signal<i32>>>>,
    hand_y: Option<Rc<RefCell<Signal<i32>>>>,
    /// Analog dial frames 0..11 (30°). Derived from `orbit_secs` each poll.
    hour_hand: Option<Rc<RefCell<Signal<i32>>>>,
    min_hand: Option<Rc<RefCell<Signal<i32>>>>,
    /// Continuous hand angles in degrees (0..359). Prefer these over frames:
    /// bind `rotation: hourRot` on a single Image — no structural rebuild/spinner.
    hour_rot: Option<Rc<RefCell<Signal<i32>>>>,
    min_rot: Option<Rc<RefCell<Signal<i32>>>>,
    /// Optional one-shot WAV replayed on every fire (typewriter clicks, etc.).
    tick_sound: RefCell<Option<Sound>>,
    /// Path used to (re)load `tick_sound` after a failed first try (lazy MEMFS).
    tick_sound_path: Option<String>,
    /// Optional pendulum "tac" — alternates with `tickSound` when set.
    tock_sound: RefCell<Option<Sound>>,
    tock_sound_path: Option<String>,
    tick_sound_gain: f32,
    /// When set with `stop_when`, only play tickSound if the character at
    /// index `stop_when` (1-based after the tick) is non-whitespace — so
    /// pauses/`\\n\\n` in a typewriter don't keep clicking.
    tick_text: Option<String>,
    /// Play `tickSound` only when `orbit_secs` (or `stop_when`) `% tick_every == 0`.
    /// `1` = every fire (default). Use `60` for a once-per-game-minute clock tick.
    tick_every: i32,
    /// Real-time pendulum cadence in ms (`tickPeriodMs:`). When > 0, plays
    /// tick/tock on wall-clock time while the Timer is running (independent of
    /// game-second `tickEvery`). Classic grandfather ≈ 500–700.
    tick_period_ms: u64,
    /// Optional int signal (`tickWhen: flag`). Pendulum audio plays only while
    /// the signal is non-zero. The timer itself still advances on `running`.
    tick_when: Option<Rc<RefCell<Signal<i32>>>>,
    /// Optional int signal (`tickVol: n`, 0..10). Live master gain for the tick.
    tick_vol: Option<Rc<RefCell<Signal<i32>>>>,
    /// 0 = next SFX is tick, 1 = tock.
    sfx_phase: Cell<u32>,
    last_sfx_ms: Cell<u64>,
    /// When `stop_when.get() >= stop_at`, the timer skips fires (typewriter cap).
    stop_when: Option<Rc<RefCell<Signal<i32>>>>,
    stop_at: i32,
    /// Stable key so rebuilds can reuse the previous `last_ms` (avoids 1 Hz crawl
    /// when structural rebuilds recreate every Timer).
    persist_key: u64,
}

/// Non-visual `Gamepad` poller: hotplug + edge-triggered virtual keys.
/// Confirm/Cancel follow the pad family (Nintendo A = East; Xbox/PS A/✕ = South).
struct GamepadEntry {
    left_trigger: Option<Rc<RefCell<Signal<i32>>>>,
    active: Option<Rc<RefCell<Signal<i32>>>>,
    model: Option<Rc<RefCell<Signal<String>>>>,
    device: u32,
    connected: Option<Rc<RefCell<Signal<i32>>>>,
    kind: Option<Rc<RefCell<Signal<String>>>>,
    name: Option<Rc<RefCell<Signal<String>>>>,
    prev_btns: [bool; 15],
    /// Bit0=Up,1=Down,2=Left,3=Right — stick + d-pad combined, edge-fired.
    prev_dir: u8,
    was_connected: bool,
    on_input: Option<RefCell<Box<dyn FnMut(&str, i32)>>>,
    on_confirm: Option<RefCell<Box<dyn FnMut()>>>,
    on_cancel: Option<RefCell<Box<dyn FnMut()>>>,
    on_up: Option<RefCell<Box<dyn FnMut()>>>,
    on_down: Option<RefCell<Box<dyn FnMut()>>>,
    on_left: Option<RefCell<Box<dyn FnMut()>>>,
    on_right: Option<RefCell<Box<dyn FnMut()>>>,
    on_start: Option<RefCell<Box<dyn FnMut()>>>,
}

impl GamepadEntry {
    fn fire_input(&mut self, key: &str) {
        if let Some(h) = &self.on_input {
            if let Ok(mut f) = h.try_borrow_mut() {
                f(key, 0);
            }
        }
    }

    fn fire_simple(slot: &Option<RefCell<Box<dyn FnMut()>>>) {
        if let Some(h) = slot {
            if let Ok(mut f) = h.try_borrow_mut() {
                f();
            }
        }
    }

    fn poll(&mut self) {
        let connected = mocida::input::poll_gamepad();
        let device = mocida::input::pad_id();
        let changed = device != self.device;
        if let Some(sig) = &self.left_trigger {
            let held = connected && mocida::input::pad_axis(4) >= 0.5;
            set_int_if_changed(sig, i32::from(held));
        }
        self.device = device;
        if let Some(sig) = &self.active {
            let value = i32::from(mocida::input::pad_active());
            if sig.borrow().get() != value { let _ = sig.borrow_mut().set(value); }
        }
        if let Some(sig) = &self.model {
            let value = mocida::input::pad_model();
            if sig.borrow().get() != value { let _ = sig.borrow_mut().set(value); }
        }
        if changed && connected && self.was_connected {
            // Switching devices is not a disconnect. Keep the first press on the new one.
            self.prev_btns.fill(false);
            self.prev_dir = 0;

        }
        if connected != self.was_connected {
            self.was_connected = connected;
            if let Some(sig) = &self.connected {
                let _ = sig.borrow_mut().set(if connected { 1 } else { 0 });
            }
            if connected {
                let kind = mocida::input::pad_kind();
                let name = mocida::input::pad_name();
                if let Some(sig) = &self.kind {
                    let _ = sig.borrow_mut().set(kind.clone());
                }
                if let Some(sig) = &self.name {
                    let _ = sig.borrow_mut().set(name);
                }
                self.fire_input("Connect");
                // Clear edges so a held button at plug-in doesn't instantly fire.
                for b in &mut self.prev_btns {
                    *b = false;
                }
                self.prev_dir = 0;
            } else {
                if let Some(sig) = &self.kind {
                    let _ = sig.borrow_mut().set(String::new());
                }
                if let Some(sig) = &self.name {
                    let _ = sig.borrow_mut().set(String::new());
                }
                self.fire_input("Disconnect");
                for b in &mut self.prev_btns {
                    *b = false;
                }
                self.prev_dir = 0;
            }
        }
        if !connected {
            return;
        }
        // Refresh kind/name in case SDL refined the type after open.
        let kind = mocida::input::pad_kind();
        if let Some(sig) = &self.kind {
            if sig.borrow().get() != kind {
                let _ = sig.borrow_mut().set(kind.clone());
            }
        }
        if let Some(sig) = &self.name {
            let n = mocida::input::pad_name();
            if sig.borrow().get() != n {
                let _ = sig.borrow_mut().set(n);
            }
        }
        let nintendo = kind == "nintendo";
        let confirm_btn = if nintendo {
            mocida::input::btn::EAST
        } else {
            mocida::input::btn::SOUTH
        };
        let cancel_btn = if nintendo {
            mocida::input::btn::SOUTH
        } else {
            mocida::input::btn::EAST
        };

        let mut cur = [false; 15];
        for i in 0..15 {
            cur[i] = mocida::input::pad_button(i as i32);
        }
        let edge = |i: usize, cur: &[bool; 15], prev: &[bool; 15]| cur[i] && !prev[i];

        if edge(confirm_btn as usize, &cur, &self.prev_btns) {
            self.fire_input("Confirm");
            Self::fire_simple(&self.on_confirm);
        }
        if edge(cancel_btn as usize, &cur, &self.prev_btns) {
            self.fire_input("Cancel");
            Self::fire_simple(&self.on_cancel);
        }
        if edge(mocida::input::btn::START as usize, &cur, &self.prev_btns) {
            self.fire_input("Start");
            Self::fire_simple(&self.on_start);
        }
        if edge(mocida::input::btn::SOUTH as usize, &cur, &self.prev_btns) {
            self.fire_input("South");
        }
        if edge(mocida::input::btn::EAST as usize, &cur, &self.prev_btns) {
            self.fire_input("East");
        }
        if edge(mocida::input::btn::WEST as usize, &cur, &self.prev_btns) {
            self.fire_input("West");
        }
        if edge(mocida::input::btn::NORTH as usize, &cur, &self.prev_btns) {
            self.fire_input("North");
        }
        if edge(mocida::input::btn::LEFT_SHOULDER as usize, &cur, &self.prev_btns) {
            self.fire_input("L1");
        }
        if edge(mocida::input::btn::RIGHT_SHOULDER as usize, &cur, &self.prev_btns) {
            self.fire_input("R1");
        }

        for (index, key) in [(11, "DpadUp"), (12, "DpadDown"), (13, "DpadLeft"),
                             (14, "DpadRight"), (4, "Back")] {
            if edge(index, &cur, &self.prev_btns) { self.fire_input(key); }
        }

        // D-pad + left stick → virtual directions (edge on enter).
        const DEAD: f32 = 0.55;
        let ax = mocida::input::pad_axis(0);
        let ay = mocida::input::pad_axis(1);
        let mut dir: u8 = 0;
        if cur[mocida::input::btn::DPAD_UP as usize] || ay < -DEAD {
            dir |= 1;
        }
        if cur[mocida::input::btn::DPAD_DOWN as usize] || ay > DEAD {
            dir |= 2;
        }
        if cur[mocida::input::btn::DPAD_LEFT as usize] || ax < -DEAD {
            dir |= 4;
        }
        if cur[mocida::input::btn::DPAD_RIGHT as usize] || ax > DEAD {
            dir |= 8;
        }
        if dir & 1 != 0 && self.prev_dir & 1 == 0 {
            self.fire_input("Up");
            Self::fire_simple(&self.on_up);
        }
        if dir & 2 != 0 && self.prev_dir & 2 == 0 {
            self.fire_input("Down");
            Self::fire_simple(&self.on_down);
        }
        if dir & 4 != 0 && self.prev_dir & 4 == 0 {
            self.fire_input("Left");
            Self::fire_simple(&self.on_left);
        }
        if dir & 8 != 0 && self.prev_dir & 8 == 0 {
            self.fire_input("Right");
            Self::fire_simple(&self.on_right);
        }
        self.prev_dir = dir;
        self.prev_btns = cur;
    }
}

/// Owns the live reactive state for one rendered view: the signals and their
/// subscriptions. It **must outlive** `App::run()` — dropping it tears down the
/// signals (and the text-update closures that capture widget pointers), so keep
/// it bound until the window closes.
pub struct Reactive {
    /// Integer state signals by name. Shared (`Rc`) so button handlers can
    /// mutate the same signal a text widget subscribes to. `RefCell` because
    /// handlers take `&mut` while subscriptions only read.
    signals: HashMap<String, Rc<RefCell<Signal<i32>>>>,
    /// String state signals by name (`signal("config")`). Drives text inputs
    /// (two-way), `${str}` interpolation, and `selected: x == "y"` radios.
    strings: HashMap<String, Rc<RefCell<Signal<String>>>>,
    /// List state by name (`signal([])`). Drives `for item in list { ... }`.
    /// Pushing to one flags the tree dirty (the loop's item count drives layout),
    /// so a host loop rebuilds — e.g. a streaming install log.
    lists: HashMap<String, Rc<RefCell<Vec<String>>>>,
    /// Live subscriptions — kept alive so the text widgets keep updating.
    _subs: Vec<mocida::Subscription>,
    /// Loaded `Audio` clips — kept alive so a one-shot sound finishes playing
    /// (dropping a `Sound` stops it). They live for the document's lifetime.
    world_track: Option<world_audio_bind::Track>,
    field_voices: Vec<field_audio::Emitter>,
    _sounds: Vec<Sound>,
    /// Button `clickSound:` slots (path + lazy Sound) kept alive across rebuilds.
    _click_slots: Vec<Rc<RefCell<(Option<Sound>, String, f32)>>>,
    /// Active `Timer` entries (polled by the host each frame).
    timers: Vec<TimerEntry>,
    /// Scene3D FPS binders — sync pause / nearExit / camZ each frame.
    fps_binds: Vec<FpsBindEntry>,
    worlds: Vec<RefCell<world_scene::World>>,
    scene_features: Vec<scene_features::SceneFeatures>,
    /// Active `Gamepad` pollers (hotplug + edge-triggered buttons each frame).
    gamepads: Vec<RefCell<GamepadEntry>>,
    /// Preloaded wood footstep one-shots (Kenney-style / synthesized).
    footstep_wood: RefCell<Vec<Sound>>,
    /// Preloaded carpet footstep one-shots.
    footstep_carpet: RefCell<Vec<Sound>>,
    /// Soft room ambience (looped by re-triggering when idle).
    room_ambience: RefCell<Option<Sound>>,
    /// Flipped whenever a *structural* signal (one read by an `if`/`for`) changes,
    /// so a host loop knows to rebuild + swap the tree. Shared so the per-signal
    /// subscriptions can set it.
    dirty: Rc<std::cell::Cell<bool>>,
}

/// Remappable FPS action → SDL key names (engine owns these, not mocida).
/// Override per Scene3D with `fpsBindForward: "W,Up"` etc.
struct FpsKeyBinds {
    forward: Vec<String>,
    back: Vec<String>,
    left: Vec<String>,
    right: Vec<String>,
    sprint: Vec<String>,
    crouch: Vec<String>,
    jump: Vec<String>,
    /// Release mouse capture (InputMap `pause` default: Escape).
    uncapture: Vec<String>,
}

impl FpsKeyBinds {
    fn defaults() -> Self {
        Self {
            forward: vec!["W".into(), "Up".into()],
            back: vec!["S".into(), "Down".into()],
            left: vec!["A".into(), "Left".into()],
            right: vec!["D".into(), "Right".into()],
            sprint: vec![
                "Left Shift".into(),
                "Right Shift".into(),
                "LShift".into(),
                "RShift".into(),
                "Shift".into(),
            ],
            crouch: vec!["C".into(), "Left Ctrl".into(), "LCtrl".into()],
            jump: vec!["Space".into()],
            uncapture: vec!["Escape".into()],
        }
    }
}

fn parse_fps_bind_list(raw: Option<String>, fallback: &[String]) -> Vec<String> {
    let Some(text) = raw.filter(|t| !t.trim().is_empty()) else {
        return fallback.to_vec();
    };
    let keys: Vec<String> = text
        .split(',')
        .map(|p| p.trim().to_string())
        .filter(|p| !p.is_empty())
        .collect();
    if keys.is_empty() {
        fallback.to_vec()
    } else {
        keys
    }
}

fn fps_any_key(keys: &[String]) -> bool {
    keys.iter().any(|k| mocida::input::key_down(k))
}

/// Live link between a Scene3D walk camera and Mikasa int signals.
struct FpsBindEntry {
    scene: *mut mocida::sys::UIScene3D,
    /// Engine-owned first-person simulation (mocida only renders).
    controller: RefCell<first_person::FirstPersonController>,
    /// When set and value==0, FPS is paused (menus / dialogue).
    pause_sig: Option<Rc<RefCell<Signal<i32>>>>,
    /// Written each frame from controller nearExit.
    near_exit_sig: Option<Rc<RefCell<Signal<i32>>>>,
    exit_x: Option<[f32; 2]>,
    exit_focus: Option<[f32; 2]>,
    interaction_sig: Option<Rc<RefCell<Signal<i32>>>>,
    interaction_zones: Vec<(i32, [f32; 4])>,
    sound_volume: Option<Rc<RefCell<Signal<i32>>>>,
    ambience_enabled: bool,
    /// Written each frame from camera Z (for debug / proximity scripts).
    out_z_sig: Option<Rc<RefCell<Signal<i32>>>>,
    /// Written each frame from camera X.
    out_x_sig: Option<Rc<RefCell<Signal<i32>>>>,
    /// Written when a footstep fires (`stepPulse`) — optional.
    step_sig: Option<Rc<RefCell<Signal<i32>>>>,
    /// Last observed stepPulse (engine-side footstep playback, no tree dirty).
    last_step: std::cell::Cell<i32>,
    /// Lightweight cadence for optional FPS telemetry.
    trace_tick: std::cell::Cell<i32>,
    /// Remappable keybinds (defaults match mocidad-engine InputMap).
    keys: FpsKeyBinds,
    /// Footstep surface AABBs `[minX, maxX, minZ, maxZ]` — engine-owned, not mocida.
    carpets: Vec<[f32; 4]>,
}

impl Reactive {
    /// Create an empty signal slot. Tests / external drivers use this to
    /// instantiate a slot before pushing values via [`Reactive::set_str`] /
    /// [`Reactive::set_int`]. The internal build pipeline uses
    /// [`Reactive::default`] via [`Ctx::new`].
    pub fn new() -> Self {
        Reactive {
            signals: HashMap::new(),
            strings: HashMap::new(),
            lists: HashMap::new(),
            _subs: Vec::new(),
            world_track: None,
            field_voices: Vec::new(),
            _sounds: Vec::new(),
            _click_slots: Vec::new(),
            timers: Vec::new(),
            fps_binds: Vec::new(),
            worlds: Vec::new(),
            scene_features: Vec::new(),
            gamepads: Vec::new(),
            footstep_wood: RefCell::new(Vec::new()),
            footstep_carpet: RefCell::new(Vec::new()),
            room_ambience: RefCell::new(None),
            dirty: Rc::new(std::cell::Cell::new(false)),
        }
    }

    fn ensure_footsteps(&self) {
        if self.footstep_wood.borrow().is_empty() {
            let mut v = self.footstep_wood.borrow_mut();
            for i in 0..5 {
                let path = format!("assets/audio/footstep_wood_{i:03}.wav");
                if let Ok(mut s) = Sound::load_wav(&path) {
                    s.set_gain(0.92);
                    v.push(s);
                }
            }
        }
        if self.footstep_carpet.borrow().is_empty() {
            let mut v = self.footstep_carpet.borrow_mut();
            for i in 0..3 {
                let path = format!("assets/audio/footstep_carpet_{i:03}.wav");
                if let Ok(mut s) = Sound::load_wav(&path) {
                    s.set_gain(0.62);
                    v.push(s);
                }
            }
        }
    }

    fn update_room_ambience(&self, enabled: bool) {
        let mut ambience = self.room_ambience.borrow_mut();
        if enabled && ambience.is_none() {
            if let Ok(mut sound) = Sound::load_wav("assets/audio/room_ambience.wav") {
                sound.set_gain(0.18);
                *ambience = Some(sound);
            }
        }
        if let Some(sound) = ambience.as_mut() {
            if enabled && !sound.is_playing() {
                sound.play();
            } else if !enabled && sound.is_playing() {
                sound.stop();
            }
        }
    }

    /// Read an integer signal's current value (used by tests / introspection).
    pub fn get(&self, name: &str) -> Option<i32> {
        self.signals.get(name).map(|s| s.borrow().get())
    }

    /// Read a string signal's current value (tests / introspection).
    pub fn get_str(&self, name: &str) -> Option<String> {
        self.strings.get(name).map(|s| s.borrow().get())
    }

    /// Read one integer signal without allocating a snapshot of the whole view.
    pub fn get_int(&self, name: &str) -> Option<i32> {
        self.signals.get(name).map(|signal| signal.borrow().get())
    }

    /// Set a string signal's value (notifies its subscribers). No-op if the name
    /// isn't a string signal. Used by a host controller to push backend results
    /// into the live tree (e.g. streaming an install log).
    pub fn set_str(&self, name: &str, value: &str) {
        if let Some(sig) = self.strings.get(name) {
            let _ = sig.borrow_mut().set(value.to_string());
        }
    }

    /// Set an integer signal's value (notifies subscribers). No-op if absent.
    pub fn set_int(&self, name: &str, value: i32) {
        if let Some(sig) = self.signals.get(name) {
            let _ = sig.borrow_mut().set(value);
        }
    }

    /// Snapshot every signal's current value as `name → string` (ints stringified).
    /// Used to seed the next build so a rebuild preserves live state.
    pub fn values(&self) -> HashMap<String, String> {
        let mut m = HashMap::new();
        for (n, s) in &self.signals {
            m.insert(n.clone(), s.borrow().get().to_string());
        }
        for (n, s) in &self.strings {
            m.insert(n.clone(), s.borrow().get());
        }
        // Lists snapshot as their items joined by '\n' (log lines never contain
        // newlines), so a rebuild seed can split them back — preserving e.g. the
        // streaming install log across a phase rebuild.
        for (n, l) in &self.lists {
            m.insert(n.clone(), l.borrow().join("\n"));
        }
        m
    }

    /// Ask the host to rebuild the tree on its next check (e.g. once a panel
    /// resize settles, so `justify:` layouts are recomputed for the new size).
    pub fn mark_dirty(&self) {
        self.dirty.set(true);
    }

    /// Take + clear the structural-dirty flag (a structural signal changed since
    /// the last check, so the host should rebuild the tree).
    pub fn take_dirty(&self) -> bool {
        self.dirty.replace(false)
    }

    /// Play `tickSound` or `tockSound` (lazy MEMFS load). `tock` picks the
    /// pendulum "tac"; falls back to tick if tock is unset.
    fn play_timer_tick_sfx(t: &TimerEntry, tock: bool) {
        let (slot, path) = if tock && t.tock_sound_path.is_some() {
            (&t.tock_sound, t.tock_sound_path.as_ref())
        } else {
            (&t.tick_sound, t.tick_sound_path.as_ref())
        };
        if let Ok(mut g) = slot.try_borrow_mut() {
            if g.is_none() {
                if let Some(p) = path {
                    if let Ok(mut s) = Sound::load_wav(p) {
                        s.set_gain(t.tick_sound_gain);
                        *g = Some(s);
                    }
                }
            }
            if let Some(snd) = g.as_mut() {
                if let Some(sig) = &t.tick_vol {
                    let steps = sig.borrow().get().clamp(0, 10);
                    snd.set_gain(steps as f32 / 10.0);
                }
                snd.play();
            }
        }
    }

    /// Fire due `Timer` entries. Call once per UI frame from the host loop
    /// (before checking [`Reactive::take_dirty`]). Safe to call when empty.
    pub fn poll_timers(&self) {
        self.poll_fps_binds();
        for scene in &self.scene_features {
            scene.update();
        }
        let now = unsafe { mocida::sys::SDL_GetTicks() } as u64;
        for world in &self.worlds { world.borrow_mut().update(); }
        if let Some(track) = &self.world_track { track.update(); }
        for voice in &self.field_voices { voice.update(now); }
        for t in &self.timers {
            let running = if let Some(sig) = &t.running_sig {
                sig.borrow().get() != 0
            } else {
                t.running
            };
            if !running {
                if t.elapsed_ms.is_some() { t.last_ms.set(now); }
                continue;
            }
            if let Some(sig) = &t.stop_when {
                if sig.borrow().get() >= t.stop_at {
                    // Hard-stop: clear cadence + silence any queued click so the
                    // last typewriter hits don't keep ringing after the text ends.
                    TIMER_LAST_MS.with(|m| {
                        m.borrow_mut().remove(&t.persist_key);
                    });
                    if let Ok(mut slot) = t.tick_sound.try_borrow_mut() {
                        if let Some(snd) = slot.as_mut() {
                            snd.stop();
                        }
                    }
                    continue;
                }
            }
            let last = t.last_ms.get();
            let due = now.wrapping_sub(last) >= t.interval_ms;
            let mut clock_changed = false;
            if due {
                // Snapshot counter before tick — only play SFX if we actually
                // advanced (avoids "animation frozen, click still looping" when
                // onTick's RefCell is already borrowed mid-rebuild).
                let before = t.stop_when.as_ref().map(|s| s.borrow().get());
                if let Some(elapsed) = &t.elapsed_ms {
                    set_int_if_changed(elapsed, now.saturating_sub(last).min(i32::MAX as u64) as i32);
                }
                let mut ticked = t.on_tick.is_none();
                if let Some(cb) = &t.on_tick {
                    if let Ok(mut f) = cb.try_borrow_mut() {
                        f();
                        ticked = true;
                    }
                }
                // Borrow busy: do NOT advance last_ms — retry next frame.
                if !ticked {
                    continue;
                }
                // Commit the fire only after a successful tick.
                t.last_ms.set(now);
                TIMER_LAST_MS.with(|m| {
                    let mut map = m.borrow_mut();
                    /* Bound process-lifetime timer cadence map (rebuilds re-seed). */
                    const TIMER_LAST_MAX: usize = 128;
                    if map.len() >= TIMER_LAST_MAX && !map.contains_key(&t.persist_key) {
                        let cutoff = now.saturating_sub(120_000);
                        map.retain(|_, ts| *ts >= cutoff);
                        if map.len() >= TIMER_LAST_MAX {
                            map.clear();
                        }
                    }
                    map.insert(t.persist_key, now);
                });
                if let Some(clock) = &t.clock {
                    let next = advance_hhmmss(&clock.borrow().get(), t.step_secs);
                    let prev = clock.borrow().get();
                    if next != prev {
                        let _ = clock.borrow_mut().set(next);
                        clock_changed = true;
                    }
                }
                let after = t.stop_when.as_ref().map(|s| s.borrow().get());
                let advanced = match (before, after) {
                    (Some(b), Some(a)) => a > b,
                    _ => true,
                };
                // Past the cap after this tick — don't click on the finishing frame.
                if let Some(a) = after {
                    if a > t.stop_at {
                        continue;
                    }
                }
                let modulo_ok = if t.tick_every > 1 {
                    let v = t
                        .orbit_secs
                        .as_ref()
                        .or(t.stop_when.as_ref())
                        .map(|s| s.borrow().get());
                    match v {
                        Some(n) => n % t.tick_every == 0,
                        None => true,
                    }
                } else {
                    true
                };
                let play_sfx = advanced
                    && modulo_ok
                    && match (&t.tick_text, after) {
                        (Some(text), Some(i)) => {
                            if i <= 0 {
                                false
                            } else {
                                text.chars()
                                    .nth((i as usize).saturating_sub(1))
                                    .map(|c| !c.is_whitespace())
                                    .unwrap_or(false)
                            }
                        }
                        (Some(text), None) => text.chars().any(|c| !c.is_whitespace()),
                        (None, _) => true,
                    };
                // tickEvery-gated SFX (typewriter / sparse ticks). Skipped when
                // tickPeriodMs drives a real-time pendulum instead.
                let hear = match &t.tick_when {
                    Some(sig) => sig.borrow().get() != 0,
                    None => true,
                };
                if play_sfx && hear && t.tick_period_ms == 0 {
                    Self::play_timer_tick_sfx(t, /*tock=*/ false);
                }
            }
            // Real-time pendulum: tic…tac…tic…tac while the timer runs.
            if t.tick_period_ms > 0 {
                let running_now = match &t.running_sig {
                    Some(sig) => sig.borrow().get() != 0,
                    None => t.running,
                };
                let hear = match &t.tick_when {
                    Some(sig) => sig.borrow().get() != 0,
                    None => true,
                };
                if running_now && hear {
                    let last = t.last_sfx_ms.get();
                    if now.wrapping_sub(last) >= t.tick_period_ms {
                        t.last_sfx_ms.set(now);
                        let tock = t.sfx_phase.get() & 1 == 1;
                        Self::play_timer_tick_sfx(t, tock);
                        t.sfx_phase.set(t.sfx_phase.get().wrapping_add(1));
                    }
                }
            }
            // Orbit every frame (smooth frac between ticks). Do NOT dirty the tree:
            // rebuilds reload Images (spinners). Reactive x/y + HH:MM:SS update in place.
            let _ = apply_timer_orbit(t, now);
            // `clock:` string signal advances in place via Text subscribers —
            // never mark dirty here (that remounted every Image every tick).
            let _ = clock_changed;
        }
        // Gamepads share the host frame poll (web + desktop) — hotplug + buttons.
        self.poll_gamepads();
    }

    /// Preserve a playing scene's camera when the author saves source or an asset.
    pub fn carry_preview_camera_to(&self, next: &Self) {
        if self.fps_binds.len() != next.fps_binds.len() { return; }
        for (old, new) in self.fps_binds.iter().zip(&next.fps_binds) {
            unsafe {
                let old_camera = mocida::sys::UIScene3D_Camera(old.scene);
                let new_camera = mocida::sys::UIScene3D_Camera(new.scene);
                if let (Some(old), Some(new)) = (old_camera.as_ref(), new_camera.as_mut()) {
                    new.x = old.x;
                    new.y = old.y;
                    new.z = old.z;
                    new.yaw = old.yaw;
                    new.pitch = old.pitch;
                }
            }
            *new.controller.borrow_mut() = old.controller.borrow().clone();
        }
    }

    /// Forget on-disk assets cached across scene instances.
    pub fn invalidate_preview_assets() {
        glb::clear_model_cache();
        if let Ok(mut cache) = gltf_door_cache().lock() { cache.clear(); }
        if let Ok(mut order) = gltf_door_order().lock() { order.clear(); }
        if let Ok(mut cache) = glb_bounds_cache().lock() { cache.clear(); }
        clear_canvas_painters();
        unsafe { mocida::sys::UIGpuMesh_Shutdown() };
    }

    /// Drop TLS maps that should not outlive a source hot-reload.
    /// (`TIMER_LAST_MS` is keyed partly by source span — edits orphan old keys.)
    pub fn reset_reload_caches() {
        TIMER_LAST_MS.with(|m| m.borrow_mut().clear());
    }

    /// Drive engine FirstPersonController + sync Mikasa signals.
    fn poll_fps_binds(&self) {
        let mut ambience_enabled = false;
        for b in &self.fps_binds {
            if b.scene.is_null() {
                continue;
            }
            let fp = unsafe { mocida::sys::UIScene3D_Fps(b.scene) };
            let cam = unsafe { mocida::sys::UIScene3D_Camera(b.scene) };
            if fp.is_null() || cam.is_null() {
                continue;
            }
            let paused = if let Some(sig) = &b.pause_sig {
                sig.borrow().get() == 0
            } else {
                false
            };

            let mut input = first_person::FirstPersonInput::default();
            if !paused {
                if fps_any_key(&b.keys.forward) {
                    input.forward += 1.0;
                }
                if fps_any_key(&b.keys.back) {
                    input.forward -= 1.0;
                }
                if fps_any_key(&b.keys.right) {
                    input.strafe += 1.0;
                }
                if fps_any_key(&b.keys.left) {
                    input.strafe -= 1.0;
                }
                input.sprint = fps_any_key(&b.keys.sprint);
                input.crouch = fps_any_key(&b.keys.crouch);
                input.jump = fps_any_key(&b.keys.jump);
                input.uncapture = fps_any_key(&b.keys.uncapture);
                input.capture = mocida::input::mouse_down(1);
                if mocida::input::poll_gamepad() {
                    let (ax, ay) = mocida::input::pad_stick(false);
                    input.strafe += ax;
                    input.forward -= ay;
                    if mocida::input::pad_button(mocida::input::btn::LEFT_STICK) {
                        input.sprint = true;
                    }
                    if mocida::input::pad_button(mocida::input::btn::RIGHT_STICK) {
                        input.crouch = true;
                    }
                    if mocida::input::pad_button(mocida::input::btn::SOUTH) {
                        input.jump = true;
                    }
                    if mocida::input::pad_button(mocida::input::btn::START) {
                        input.uncapture = true;
                    }
                }
                input.forward = input.forward.clamp(-1.0, 1.0);
                input.strafe = input.strafe.clamp(-1.0, 1.0);
            }

            let surface = {
                let (x, z) = unsafe { ((*cam).x, (*cam).z) };
                i32::from(b.carpets.iter().any(|[min_x, max_x, min_z, max_z]| {
                    (*min_x..=*max_x).contains(&x) && (*min_z..=*max_z).contains(&z)
                }))
            };

            input.fixed_eye = self.scene_features.iter().find_map(|features| {
                features.fixed_eye(b.scene, unsafe { (*fp).eyeHeight })
            });
            {
                let mut ctrl = b.controller.borrow_mut();
                let cam_mut = unsafe { &mut *cam };
                let fp_mut = unsafe { &mut *fp };
                ctrl.step(b.scene, cam_mut, fp_mut, input, paused, surface);
            }

            if let Some(sig) = &b.near_exit_sig {
                let x = unsafe { (*cam).x };
                let in_exit = b.exit_x.map_or(true, |[min, max]| (min..=max).contains(&x));
                let facing_exit = b.exit_focus.map_or(true, |[target_x, target_z]| {
                    let (z, yaw) = unsafe { ((*cam).z, (*cam).yaw.to_radians()) };
                    let (dx, dz) = (target_x - x, target_z - z);
                    let length = dx.hypot(dz);
                    length > 0.0 && (dx * yaw.sin() - dz * yaw.cos()) / length >= 0.75
                });
                let v = if in_exit && facing_exit { unsafe { (*fp).nearExit } } else { 0 };
                if sig.borrow().get() != v {
                    let _ = sig.borrow_mut().set(v);
                }
            }
            if let Some(sig) = &b.interaction_sig {
                let (x, z) = unsafe { ((*cam).x, (*cam).z) };
                let interaction = if paused {
                    0
                } else {
                    b.interaction_zones.iter().find_map(|&(value, [min_x, max_x, min_z, max_z])| {
                        ((min_x..=max_x).contains(&x) && (min_z..=max_z).contains(&z)).then_some(value)
                    }).unwrap_or_default()
                };
                if sig.borrow().get() != interaction {
                    let _ = sig.borrow_mut().set(interaction);
                }
            }
            let pulse = unsafe { (*fp).stepPulse };
            if let Some(sig) = &b.step_sig {
                if sig.borrow().get() != pulse {
                    let _ = sig.borrow_mut().set(pulse);
                }
            }
            /* Engine-side footsteps — no tree dirty / no Scene3D rebuild. */
            if pulse != b.last_step.get() {
                b.last_step.set(pulse);
                self.ensure_footsteps();
                let surface = unsafe { (*fp).surface };
                let mut bank = if surface == 1 {
                    self.footstep_carpet.borrow_mut()
                } else {
                    self.footstep_wood.borrow_mut()
                };
                if !bank.is_empty() {
                    let idx = (pulse.unsigned_abs() as usize) % bank.len();
                    let volume = b.sound_volume.as_ref().map_or(1.0, |signal| {
                        signal.borrow().get().clamp(0, 10) as f32 / 10.0
                    });
                    let gain = if surface == 1 { 0.62 } else { 0.92 };
                    bank[idx].set_gain(gain * volume);
                    if volume > 0.0 {
                        bank[idx].play();
                    }
                }
                let cx = unsafe { (*cam).x };
                let cz = unsafe { (*cam).z };
                let vx = unsafe { (*fp).vx };
                let vz = unsafe { (*fp).vz };
                let speed = (vx * vx + vz * vz).sqrt();
                fps_trace(&format!(
                    "step pulse={} surface={} x={:.1} z={:.1} speed={:.2} grounded={} nearExit={}",
                    pulse,
                    surface,
                    cx,
                    cz,
                    speed,
                    unsafe { (*fp).grounded },
                    unsafe { (*fp).nearExit }
                ));
            }
            if unsafe { (*fp).enabled == 1 && (*fp).paused == 0 } {
                ambience_enabled |= b.ambience_enabled;
                let tick = b.trace_tick.get() + 1;
                b.trace_tick.set(tick);
                if tick % 20 == 0 {
                    let cx = unsafe { (*cam).x };
                    let cz = unsafe { (*cam).z };
                    let vx = unsafe { (*fp).vx };
                    let vz = unsafe { (*fp).vz };
                    let speed = (vx * vx + vz * vz).sqrt();
                    fps_trace(&format!(
                        "tick x={:.1} z={:.1} vx={:.2} vz={:.2} speed={:.2} grounded={} surface={} nearExit={} pulse={}",
                        cx,
                        cz,
                        vx,
                        vz,
                        speed,
                        unsafe { (*fp).grounded },
                        unsafe { (*fp).surface },
                        unsafe { (*fp).nearExit },
                        unsafe { (*fp).stepPulse }
                    ));
                }
            }
            /* Do NOT write walkX/walkZ every frame — Signal::set dirties the
               MUI tree, rebuilds Scene3D, and EnableFps resets capture/pitch
               so you can never actually walk. */
            let _ = (&b.out_z_sig, &b.out_x_sig, cam);
        }
        self.update_room_ambience(ambience_enabled);
    }

    /// Poll connected pads (PS / Xbox / Switch via SDL). Edge-triggers
    /// `Gamepad` handlers and updates `connected` / `kind` / `name` signals.
    pub fn poll_gamepads(&self) {
        for g in &self.gamepads {
            if let Ok(mut gp) = g.try_borrow_mut() {
                gp.poll();
            }
        }
    }

    /// Append a value to a list signal (`for item in list`) and flag the tree
    /// dirty so the host rebuilds with the new item. No-op if absent.
    pub fn push_list(&self, name: &str, value: &str) {
        if let Some(list) = self.lists.get(name) {
            list.borrow_mut().push(value.to_string());
            trace_dirty(&format!("push_list {name}"));
            self.dirty.set(true);
        }
    }

    /// Replace a list signal's contents. Only marks the tree dirty when the
    /// content actually changes — avoids spurious every-frame rebuilds when the
    /// host writes the same list repeatedly (e.g. an empty canvas_nodes list
    /// during a game tick with no physics objects in the scene).
    pub fn set_list(&self, name: &str, values: Vec<String>) {
        if let Some(list) = self.lists.get(name) {
            let mut l = list.borrow_mut();
            if *l != values {
                *l = values;
                trace_dirty(&format!("set_list {name}"));
                self.dirty.set(true);
            }
        }
    }

    /// Replace a list without requesting a structural rebuild. Use when the host
    /// applies the new rows through a live API (editor Scene3D pose sync).
    pub fn set_list_quiet(&self, name: &str, values: Vec<String>) {
        if let Some(list) = self.lists.get(name) {
            let mut l = list.borrow_mut();
            if *l != values {
                *l = values;
            }
        }
    }

    /// Current rows of a list signal (cloned), or empty when missing.
    pub fn list_values(&self, name: &str) -> Vec<String> {
        self.lists
            .get(name)
            .map(|list| list.borrow().clone())
            .unwrap_or_default()
    }
}

/// Resolved window + bundle settings for a runnable MUI document, merged from
/// its optional `app { ... }` block with sensible defaults. `mui-dev` (and the
/// codegen `main`) use this to create and name the window.
#[derive(Debug, Clone)]
pub struct WindowConfig {
    /// App / bundle display name (also used to set the mocida bundle name).
    pub name: Option<String>,
    /// Bundle identifier.
    pub id: Option<String>,
    /// Window title (resolved: `title` → `name` → entry view name).
    pub title: String,
    pub width: i32,
    pub height: i32,
    /// Optional min/max window size (logical px, desktop only). `0` = unset.
    pub min_width: i32,
    pub min_height: i32,
    pub max_width: i32,
    pub max_height: i32,
    /// How far content grows with the window past `width`/`height` (`1.6` = 160%).
    /// `0` = off (Win32 native only).
    pub max_zoom: f32,
    /// Render tuning (desktop). Empty/None = leave the engine default.
    pub renderer: Option<String>,
    /// Per-OS renderer overrides (from the `.mui` `rendererWindows`/`rendererMacos`/
    /// `rendererLinux` keys). When the running OS's key is set it wins over
    /// `renderer`. Resolve with [`WindowConfig::resolved_renderer`].
    pub renderer_windows: Option<String>,
    pub renderer_macos: Option<String>,
    pub renderer_linux: Option<String>,
    pub msaa: Option<i32>,
    pub aa: Option<String>,
    pub render_quality: Option<String>,
    pub taa_blend: Option<f32>,
    /// Window background as 0-255 RGBA.
    pub background: (u8, u8, u8, u8),
    /// Optional OS window backdrop (`auto`/`off`/`mica`/`acrylic`/…). `None` =
    /// opaque window.
    pub backdrop: Option<String>,
    /// `"custom"` = client-side decorations (borderless; the app paints its own
    /// title bar). `None`/other = native OS chrome.
    pub titlebar: Option<String>,
}

impl Default for WindowConfig {
    fn default() -> Self {
        let paper = mocida::Theme::light().background;
        WindowConfig {
            name: None,
            id: None,
            title: "MUI".to_string(),
            width: 900,
            height: 600,
            min_width: 0,
            min_height: 0,
            max_width: 0,
            max_height: 0,
            max_zoom: 0.,
            renderer: None,
            renderer_windows: None,
            renderer_macos: None,
            renderer_linux: None,
            msaa: None,
            aa: None,
            render_quality: None,
            taa_blend: None,
            background: (paper.r as u8, paper.g as u8, paper.b as u8, 255),
            backdrop: None,
            titlebar: None,
        }
    }
}

impl WindowConfig {
    /// True when the document asked for a custom (client-side) title bar.
    pub fn wants_custom_titlebar(&self) -> bool {
        self.titlebar
            .as_deref()
            .map(|t| {
                matches!(
                    t.to_ascii_lowercase().as_str(),
                    "custom" | "client" | "none"
                )
            })
            .unwrap_or(false)
    }

    /// The renderer the `.mui` asks for on the CURRENT OS: the per-OS override
    /// (`rendererWindows`/`rendererMacos`/`rendererLinux`) if set, else the
    /// cross-platform `renderer`. `None` = leave SDL's default. The `.mui` is
    /// authoritative — the host does not override this.
    pub fn resolved_renderer(&self) -> Option<String> {
        let per_os = if cfg!(target_os = "windows") {
            &self.renderer_windows
        } else if cfg!(target_os = "macos") {
            &self.renderer_macos
        } else {
            &self.renderer_linux
        };
        per_os.clone().or_else(|| self.renderer.clone())
    }
}

/// Reject embedded NUL before passing source to the MUI parser or loader.
/// NUL is a lexer sentinel; older parsers may stop advancing mid-argument.
pub fn validate_source(source: &str) -> std::result::Result<(), &'static str> {
    if source.contains('\0') {
        return Err("MUI source contains an embedded NUL byte");
    }
    Ok(())
}

/// Resolve the window/bundle settings from a document's `app { }` block (if
/// any), falling back to defaults. `entry_view_name` seeds the default title.
pub fn window_config(doc: &mui_syntax::ast::Document, entry_view_name: &str) -> WindowConfig {
    let mut cfg = WindowConfig {
        title: entry_view_name.to_string(),
        ..Default::default()
    };
    if let Some(app) = &doc.app {
        cfg.name = app.name.clone();
        cfg.id = app.id.clone();
        cfg.title = app
            .title
            .clone()
            .or_else(|| app.name.clone())
            .unwrap_or_else(|| entry_view_name.to_string());
        if let Some(w) = app.width {
            cfg.width = w;
        }
        if let Some(h) = app.height {
            cfg.height = h;
        }
        if let Some(v) = app.min_width {
            cfg.min_width = v;
        }
        if let Some(v) = app.min_height {
            cfg.min_height = v;
        }
        if let Some(v) = app.max_width {
            cfg.max_width = v;
        }
        if let Some(v) = app.max_height {
            cfg.max_height = v;
        }
        if let Some(v) = app.max_zoom {
            cfg.max_zoom = v;
        }
        cfg.renderer = app.renderer.clone();
        cfg.renderer_windows = app.renderer_windows.clone();
        cfg.renderer_macos = app.renderer_macos.clone();
        cfg.renderer_linux = app.renderer_linux.clone();
        cfg.msaa = app.msaa;
        cfg.aa = app.aa.clone();
        cfg.render_quality = app.render_quality.clone();
        cfg.taa_blend = app.taa_blend;
        if let Some(bg) = app.background {
            cfg.background = bg;
        }
        cfg.backdrop = app.backdrop.clone();
        cfg.titlebar = app.titlebar.clone();
    } else if let Some(Node::Element(app)) = entry_view(doc).and_then(|v| v.body.last()) {
        // Older single-view documents declare their window around the root.
        if app.name == "App" {
            if let Some(title) = style::string_prop(app, "title") {
                cfg.title = title;
            }
            if let Some(w) = style::f32_prop(app, "width") {
                cfg.width = w as i32;
            }
            if let Some(h) = style::f32_prop(app, "height") {
                cfg.height = h as i32;
            }
            if let Some(bg) = style::color_prop(app, "background") {
                cfg.background = (bg.r, bg.g, bg.b, bg.a);
            }
            cfg.backdrop = style::string_prop(app, "backdrop");
        }
    }
    cfg
}

/// Apply `App() { fonts: [FontFace(...), …] }` like CSS `@font-face`.
///
/// Resolves relative `src` paths against `base_dir` (the entry `.mui` directory
/// or VFS root). Call after the window exists / TTF is up, before the first
/// `Text(font: …)` build. Idempotent per face (last registration wins).
pub fn apply_app_fonts(doc: &mui_syntax::ast::Document, base_dir: Option<&std::path::Path>) {
    let Some(app) = doc.app.as_ref() else { return };
    if app.fonts.is_empty() {
        return;
    }
    mocida::text::search_fonts();
    for face in &app.fonts {
        let src = resolve_font_src(&face.src, base_dir);
        if !mocida::text::register_font(&face.family, &src) {
            eprintln!(
                "mui: font face '{}' from '{}' failed to register",
                if face.family.is_empty() {
                    "(embedded name)"
                } else {
                    face.family.as_str()
                },
                src
            );
        }
    }
}

fn resolve_font_src(src: &str, base_dir: Option<&std::path::Path>) -> String {
    if src.starts_with("mocida://") || src.starts_with("http://") || src.starts_with("https://") || src.starts_with('/') {
        return src.to_string();
    }
    if let Some(base) = base_dir {
        return base.join(src).to_string_lossy().replace('\\', "/");
    }
    src.to_string()
}

/// Request a custom (client-side) title bar BEFORE the app/window is created,
/// when the document's `app { titlebar: custom }` asked for one. Must be called
/// before [`mocida::App::new`] (it sets the borderless window flag at creation).
/// No-op when native chrome is requested.
pub fn prefer_custom_titlebar(cfg: &WindowConfig) {
    if cfg.wants_custom_titlebar() {
        mocida::app::request_custom_titlebar(true);
    }
}

/// Pick the view a document should mount as its root: the `app { entry: }`
/// named view if present and found, else the first view.
pub fn entry_view(doc: &mui_syntax::ast::Document) -> Option<&View> {
    if let Some(app) = &doc.app {
        if let Some(name) = &app.entry {
            if let Some(v) = doc.views.iter().find(|v| &v.name == name) {
                return Some(v);
            }
        }
    }
    doc.views.first()
}

/// The default MUI window icon (a rounded "block"), embedded so any host can
/// apply it without shipping a separate file.
pub const DEFAULT_ICON_PNG: &[u8] = include_bytes!("../assets/default-icon.png");

/// Give `app`'s window the default MUI icon — a rounded square — so a dev
/// window or a host that didn't set its own isn't stuck with the bare SDL
/// icon. The PNG is embedded and extracted to a temp file (mocida loads the
/// icon from a path). Cosmetic: every failure is ignored.
pub fn set_default_window_icon(app: &mut mocida::App) {
    let path = std::env::temp_dir().join("mui-default-icon.png");
    let _ = std::fs::write(&path, DEFAULT_ICON_PNG);
    if let Some(p) = path.to_str() {
        let _ = app.set_window_icon(p);
    }
}

/// Map a MUI `renderer:` value to the SDL render-driver name SDL expects in
/// `SDL_HINT_RENDER_DRIVER`. `None` for an unknown name.
fn renderer_sdl_name(r: &str) -> Option<&'static str> {
    Some(match r.to_ascii_lowercase().as_str() {
        "software" | "sw" => "software",
        "opengl" | "gl" => "opengl",
        "vulkan" | "vk" => "vulkan",
        "gpu" => "gpu",
        "d3d12" | "direct3d12" => "direct3d12",
        "d3d11" | "direct3d11" | "direct3d" => "direct3d11",
        "d3d9" | "direct3d9" => "direct3d",
        "metal" => "metal",
        _ => return None,
    })
}

/// Select the SDL render backend from `cfg.renderer` — BEFORE the window is
/// created. The driver can't be swapped after the renderer exists (SDL ties one
/// renderer to a window), so this sets the `SDL_RENDER_DRIVER` env var that SDL
/// reads when it creates the renderer. Call before `App::new`.
///
/// Also prepares the native transparent window when a backdrop is requested.
/// Call this before `App::new`, then call [`apply_backdrop`] after creation.
/// Windows prefers Direct3D 12, with Direct3D 11 available as a glass fallback.
pub fn prefer_renderer(cfg: &WindowConfig) {
    // Native glass needs a composition-capable window before App::new.
    // Keep unset/none opaque, and let unsupported platforms use their fallback.
    #[cfg(any(target_os = "windows", target_os = "macos"))]
    if let Some(effect) = cfg.backdrop.as_deref() {
        let token = effect.trim();
        if !token.is_empty() && !token.eq_ignore_ascii_case("none") && !token.eq_ignore_ascii_case("off") {
            mocida::app::request_transparent(true);
        }
    }
    // KDE's X11 blur protocol needs an alpha window. Wayland and non-KDE
    // compositors do not yet expose this path; keep their opaque fallback.
    #[cfg(target_os = "linux")]
    if let Some(effect) = cfg.backdrop.as_deref() {
        let token = effect.trim();
        if !token.is_empty() && !token.eq_ignore_ascii_case("none") && !token.eq_ignore_ascii_case("off")
            && std::env::var_os("WAYLAND_DISPLAY").is_none()
            && unsafe { msys::UIBackdrop_NativeAvailable() != 0 }
        {
            mocida::app::request_transparent(true);
        }
    }
    #[cfg(target_os = "windows")]
    {
        let requested = cfg
            .resolved_renderer()
            .unwrap_or_default()
            .to_ascii_lowercase();
        let want_d3d11 = requested.contains("direct3d11")
            || requested == "d3d11"
            || requested == "direct3d";
        if want_d3d11 {
            eprintln!(
                "[mocida] using Direct3D 11 (acrylic / composition swap chain)"
            );
            std::env::set_var("SDL_RENDER_DRIVER", "direct3d11");
        } else {
            std::env::set_var("SDL_RENDER_DRIVER", "direct3d12");
        }
        return;
    }
    #[cfg(not(target_os = "windows"))]
    {
        // Honour the .mui's per-OS choice (rendererWindows/Macos/Linux) else its
        // cross-platform `renderer`. The document is authoritative.
        if let Some(name) = cfg
            .resolved_renderer()
            .as_deref()
            .and_then(renderer_sdl_name)
        {
            std::env::set_var("SDL_RENDER_DRIVER", name);
        }
    }
}

/// Apply a [`WindowConfig`]'s post-creation render tuning (MSAA samples, AA
/// pipeline, quality preset, TAA blend) to `app`. The renderer BACKEND is not
/// here — use [`prefer_renderer`] before `App::new` for that. Unset fields are
/// left at the engine default; unknown strings are ignored.
pub fn apply_render_config(app: &mut mocida::App, cfg: &WindowConfig) {
    use mocida::{AAMode, RenderQuality};
    if let Some(q) = cfg.render_quality.as_deref() {
        let quality = match q.to_ascii_lowercase().as_str() {
            "low" | "none" => Some(RenderQuality::Low),
            "medium" | "med" => Some(RenderQuality::Medium),
            "high" => Some(RenderQuality::High),
            "ultra" => Some(RenderQuality::Ultra),
            _ => None,
        };
        if let Some(q) = quality {
            app.set_render_quality(q);
        }
    }
    if let Some(m) = cfg.msaa {
        if m > 0 {
            app.set_msaa_samples(m);
        }
    }
    if let Some(a) = cfg.aa.as_deref() {
        let mode = match a.to_ascii_lowercase().replace(['-', '_'], "").as_str() {
            "none" | "off" => Some(AAMode::None),
            "coverage" | "on" => Some(AAMode::Coverage),
            "ssaa2x" | "ssaa2" => Some(AAMode::Ssaa2x),
            "ssaa4x" | "ssaa4" => Some(AAMode::Ssaa4x),
            "fxaa" => Some(AAMode::Fxaa),
            "taa" => Some(AAMode::Taa),
            _ => None,
        };
        if let Some(m) = mode {
            app.set_aa_mode(m);
        }
    }
    if let Some(b) = cfg.taa_blend {
        app.set_taa_blend(b);
    }
}

/// True when the window can use the shared opaque material instead of the
/// OS compositor. Use before window creation to avoid requesting unnecessary
/// desktop transparency.
pub fn uses_portable_backdrop(cfg: &WindowConfig, material: BackdropMaterial) -> bool {
    // An explicit portable choice never asks the OS for a transparent window.
    // Treat its authored RGB as opaque paper; reduced transparency uses solid paper.
    if material == BackdropMaterial::PortableVibrancy {
        return true;
    }
    cfg.background.3 == 255
        && matches!(material, BackdropMaterial::LiquidGlass | BackdropMaterial::LiquidMetal)
        && std::env::var_os("MOCIDA_UI_APPEARANCE").as_deref() != Some(std::ffi::OsStr::new("system"))
}

/// Apply the authored portable material or the explicit OS compositor backdrop.
pub fn apply_backdrop(cfg: &WindowConfig) {
    let Some(spec) = cfg.backdrop.as_deref() else {
        return;
    };
    let material = BackdropMaterial::from_effect(spec);
    if material == BackdropMaterial::None {
        return;
    }
    if let Some(mut w) = mocida::window::Window::active() {
        if uses_portable_backdrop(cfg, material) {
            if w.set_appearance_backdrop(material) || material == BackdropMaterial::PortableVibrancy {
                return;
            }
        }
        // White/zero-opacity tint = let the OS pick the backdrop's own color;
        // a tinted window backdrop can be set later via the C API if needed.
        w.set_backdrop(material, Color::rgba(255, 255, 255, 0.0), 0.0);
    }
}

/// Build a [`View`] into a mocida [`Children`] tree plus its live [`Reactive`]
/// state. Hand the children to `App::set_children` and keep the `Reactive`
/// bound for the app's lifetime.
pub fn build_view(view: &View) -> Result<(Children, Reactive)> {
    build_view_with(view, &Registry::new())
}

/// Walk the view tree and record the literal `width` / `height` of every
/// `id:`-tagged widget, so `width: left_panel.width` on a sibling resolves to
/// that widget's declared size. Only literal dimensions are captured (an `id`
/// widget sized by another expression contributes `None` for that axis).
fn collect_id_dims(nodes: &[Node], out: &mut HashMap<String, (Option<f32>, Option<f32>)>) {
    for node in nodes {
        match node {
            Node::Element(el) => {
                if let Some(id) = id_name(el) {
                    out.insert(
                        id,
                        (style::f32_prop(el, "width"), style::f32_prop(el, "height")),
                    );
                }
                collect_id_dims(&el.children, out);
            }
            Node::If { then, els, .. } => {
                collect_id_dims(then, out);
                if let Some(e) = els {
                    collect_id_dims(e, out);
                }
            }
            Node::For { body, .. } => collect_id_dims(body, out),
            _ => {}
        }
    }
}

/// Build a view with a component [`Registry`] in scope, so elements whose name
/// matches an imported view (`Card(...)`) are instantiated by inlining that
/// view's body with the call's args bound to its params. Use
/// [`mui_syntax::loader::load`] to produce the registry.
pub fn build_view_with(view: &View, components: &Registry) -> Result<(Children, Reactive)> {
    build_view_seeded(view, components, &HashMap::new())
}

thread_local! {
    /// Scrolls built by the last (outermost) build, keyed by source span.
    static SCROLLS_BUILT: RefCell<Vec<(String, usize)>> = RefCell::new(Vec::new());
    /// The previous tree's scrolls while a rebuild runs (offsets to carry over).
    static SCROLLS_PREV: RefCell<HashMap<String, usize>> = RefCell::new(HashMap::new());
    static BUILD_DEPTH: std::cell::Cell<u32> = std::cell::Cell::new(0);
    /// Survives structural rebuilds so typewriter / clock Timers keep cadence.
    static TIMER_LAST_MS: RefCell<HashMap<u64, u64>> = RefCell::new(HashMap::new());
    /// Button `clickSound:` clips keyed by path. MUST outlive the widget tree:
    /// an onClick that mutates state rebuilds immediately and would Drop the
    /// Sound mid-play (silent buttons) if it only lived in `_click_slots`.
    static CLICK_SFX: RefCell<HashMap<String, Rc<RefCell<(Option<Sound>, String, f32)>>>> =
        RefCell::new(HashMap::new());
}

/// Scroll offset the previous tree had for the Scroll at `key`, if that
/// widget still exists.
fn previous_scroll_offset(key: &str) -> Option<(f32, f32)> {
    let p = SCROLLS_PREV.with(|m| m.borrow().get(key).copied())? as *mut mocida::sys::UIScroll;
    unsafe {
        if mocida::sys::UIScroll_IsLive(p) == 0 {
            return None;
        }
        Some(((*p).scrollX, (*p).scrollY))
    }
}

/// Like [`build_view_with`] but seeds each signal's initial value from `seed`
/// (`name → value`), overriding the `signal(...)` default. This is what makes a
/// **reactive rebuild** preserve live state: snapshot the old [`Reactive`] via
/// [`Reactive::values`], then rebuild with that snapshot as the seed.
///
/// It also subscribes every *structural* signal (one referenced by an `if`
/// condition or `for` iterator) to the returned [`Reactive`]'s dirty flag, so a
/// host loop can cheaply detect when a screen-switch / list change needs a
/// rebuild — without rebuilding on every keystroke into a text input.
pub fn build_view_seeded(
    view: &View,
    components: &Registry,
    seed: &HashMap<String, String>,
) -> Result<(Children, Reactive)> {
    build_view_seeded_with_image_root(view, components, seed, None)
}

/// Build with a local fallback for Image paths that cannot be found through
/// the legacy working directory or executable directory lookup. The root is
/// the entry document directory; it only applies to relative local images.
pub fn build_view_seeded_with_image_root(
    view: &View,
    components: &Registry,
    seed: &HashMap<String, String>,
    image_root: Option<&std::path::Path>,
) -> Result<(Children, Reactive)> {
    // A structural rebuild recreates every Scroll; the outermost build carries
    // each one's offset over (matched by source position) so lists don't jump
    // back to the top whenever their content changes.
    let outer = BUILD_DEPTH.with(|d| {
        let depth = d.get();
        d.set(depth + 1);
        depth == 0
    });
    let previous_editor = outer.then(|| EDITOR_TA.with(|p| p.replace(0)));
    if outer {
        let built = SCROLLS_BUILT.with(|v| std::mem::take(&mut *v.borrow_mut()));
        SCROLLS_PREV.with(|m| *m.borrow_mut() = built.into_iter().collect());
    }
    let result = build_view_seeded_inner(view, components, seed, image_root);
    BUILD_DEPTH.with(|d| d.set(d.get().saturating_sub(1)));
    if outer {
        SCROLLS_PREV.with(|m| m.borrow_mut().clear());
    }
    if let Some(ptr) = previous_editor {
        if result.is_err() {
            EDITOR_TA.with(|p| p.set(ptr));
        }
    }
    result
}

fn build_view_seeded_inner(
    view: &View,
    components: &Registry,
    seed: &HashMap<String, String>,
    image_root: Option<&std::path::Path>,
) -> Result<(Children, Reactive)> {
    let mut ctx = Ctx::new(components);
    ctx.image_root = image_root;
    ctx.env = Env::from_view(view);
    // Clear the game-canvas pointer: it is re-set during this build only if a
    // `game-host` rect is actually present, so a tree without the Game tab leaves
    // it null (the host won't inject into a freed canvas).
    GAME_HOST.with(|c| c.set(0));
    PALETTE_SEARCH.with(|c| c.set(0));
    // Seed the static env first so `signal(name)` initialisers and any
    // env-resolved defaults see the preserved value.
    for (k, v) in seed {
        ctx.env.vars.insert(k.clone(), v.clone());
    }
    ctx.declare_signals(&view.body);
    // Apply the seed to the freshly-created signals (override `signal(...)`).
    for (name, val) in seed {
        if let Some(sig) = ctx.reactive.signals.get(name) {
            if let Ok(n) = val.parse::<i32>() {
                let _ = sig.borrow_mut().set(n);
            }
        } else if let Some(sig) = ctx.reactive.strings.get(name) {
            let _ = sig.borrow_mut().set(val.clone());
        } else if let Some(list) = ctx.reactive.lists.get(name) {
            *list.borrow_mut() = if val.is_empty() {
                Vec::new()
            } else {
                val.split('\n').map(String::from).collect()
            };
        }
    }
    // Subscribe structural signals (read by an `if`/`for`) to the dirty flag.
    subscribe_structural(&mut ctx, &view.body);

    // Seed the available content box with the live window size so a top-level
    // stack with `align`/`justify` fills the window and can center its content.
    if let Some(w) = screen_metric("Window", "width") {
        ctx.avail_w = w as f32;
    }
    if let Some(h) = screen_metric("Window", "height") {
        ctx.avail_h = h as f32;
    }

    // Collect each `id:`-tagged widget's literal size so a sibling can size
    // against it (`width: left_panel.width`).
    collect_id_dims(&view.body, &mut ctx.id_dims);

    let mut children = Children::new(16)?;
    let mut layout = Layout::root();
    for node in &view.body {
        if let Some(widget) = build_node(&mut ctx, node, &mut layout)? {
            children.add(widget)?;
        }
    }
    for tooltip in std::mem::take(&mut ctx.tooltips) {
        children.add(tooltip)?;
    }
    Ok((children, ctx.reactive))
}

/// Subscribe to the signals that drive structure, flagging the reactive tree
/// dirty only when a branch actually flips — not on every change. So a counter's
/// `if count > 10` rebuilds once (at the 10→11 boundary), and `count 0→1` updates
/// only its `${count}` text (fine-grained), keeping rapid clicks responsive.
///
/// Each `if` condition gets ONE updater that re-evaluates the condition against
/// the live signal values (read via raw ptr, re-entrancy-safe) and sets dirty
/// iff the boolean result changed. `for` iterators (rare; no list-signal type
/// yet) fall back to flagging dirty on any change.
/// `MUI_TRACE_HANDLERS=1`: log each `onClick`-style handler as it runs.
fn trace_handlers_on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("MUI_TRACE_HANDLERS").is_some())
}

/// `MUI_TRACE_DIRTY=1`: log which `if` condition / `for` list forced a rebuild.
fn trace_dirty(what: &str) {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    if *ON.get_or_init(|| std::env::var_os("MUI_TRACE_DIRTY").is_some()) {
        eprintln!("[mui] structural change: {what}");
    }
}

/// Optional FPS telemetry dump target. Set `MUI_FPS_TRACE=<absolute-path.log>`.
fn fps_trace_path() -> Option<&'static str> {
    static PATH: std::sync::OnceLock<Option<String>> = std::sync::OnceLock::new();
    PATH.get_or_init(|| {
        std::env::var("MUI_FPS_TRACE")
            .ok()
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
    })
    .as_deref()
}

/// Append one FPS telemetry line when `MUI_FPS_TRACE` is configured.
fn fps_trace(line: &str) {
    use std::io::Write;
    if let Some(path) = fps_trace_path() {
        if let Ok(mut f) = std::fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(path)
        {
            let _ = writeln!(f, "{line}");
        }
    }
}

fn subscribe_structural(ctx: &mut Ctx, nodes: &[Node]) {
    let mut conds: Vec<String> = Vec::new();
    let mut for_names: Vec<String> = Vec::new();
    let mut visited: Vec<String> = Vec::new();
    collect_structural(
        nodes,
        &mut conds,
        &mut for_names,
        ctx.components,
        &mut visited,
    );
    conds.sort();
    conds.dedup();
    for cond in &conds {
        subscribe_condition(ctx, cond);
    }
    for_names.sort();
    for_names.dedup();
    for name in for_names {
        if let Some(sig) = ctx.reactive.signals.get(&name) {
            let dirty = ctx.reactive.dirty.clone();
            let n = name.clone();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<i32>| {
                trace_dirty(&format!("for {n}"));
                dirty.set(true)
            }) {
                ctx.reactive._subs.push(sub);
            }
        } else if let Some(sig) = ctx.reactive.strings.get(&name) {
            let dirty = ctx.reactive.dirty.clone();
            let n = name.clone();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| {
                trace_dirty(&format!("for {n}"));
                dirty.set(true)
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }
}

/// Subscribe one `if` condition: re-evaluate on any of its signals changing, and
/// flag dirty only when the boolean result flips.
fn subscribe_condition(ctx: &mut Ctx, cond_raw: &str) {
    let mut names: Vec<String> = Vec::new();
    push_idents(cond_raw, &mut names);
    names.sort();
    names.dedup();
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = names
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = names
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    if int_ptrs.is_empty() && str_ptrs.is_empty() {
        return;
    }
    let base = ctx.env.clone();
    let cond = cond_raw.to_string();
    let last = Rc::new(std::cell::Cell::new(eval_condition_env(
        &cond,
        &ctx.snapshot(names.clone()),
    )));
    let dirty = ctx.reactive.dirty.clone();
    // One shared re-evaluator, fanned out to every dependency signal.
    let updater = Rc::new(move || {
        let mut live = base.clone();
        for (n, p) in &int_ptrs {
            live.vars.insert(
                n.clone(),
                unsafe { mocida::sys::UISignal_GetInt(*p) }.to_string(),
            );
        }
        for (n, p) in &str_ptrs {
            live.vars.insert(n.clone(), unsafe { str_from_signal(*p) });
        }
        let now = eval_condition_env(&cond, &live);
        if now != last.get() {
            last.set(now);
            trace_dirty(&format!("if {cond} -> {now}"));
            dirty.set(true);
        }
    });
    for n in &names {
        let u = updater.clone();
        if let Some(sig) = ctx.reactive.signals.get(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<i32>| u()) {
                ctx.reactive._subs.push(sub);
            }
        } else if let Some(sig) = ctx.reactive.strings.get(n) {
            let u = updater.clone();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| u()) {
                ctx.reactive._subs.push(sub);
            }
        }
    }
}

/// Walk the tree collecting `if` condition strings + `for` iterator names,
/// recursing through branches / bodies / element children — AND into the
/// bodies of imported components, so a structural `if`/`for` declared INSIDE a
/// component (e.g. `if editing != ""` in `ui/editor.mui`) still subscribes its
/// signals to the dirty flag. Without the component recursion, a host/UI signal
/// that only an in-component `if` reads never flags dirty, so the host never
/// rebuilds and the branch (e.g. the opened file's editor) never appears.
/// `visited` guards against a component that references itself (cycle).
fn collect_structural(
    nodes: &[Node],
    conds: &mut Vec<String>,
    for_names: &mut Vec<String>,
    components: &Registry,
    visited: &mut Vec<String>,
) {
    for n in nodes {
        match n {
            Node::If {
                cond_raw,
                then,
                els,
                ..
            } => {
                conds.push(cond_raw.clone());
                collect_structural(then, conds, for_names, components, visited);
                if let Some(els) = els {
                    collect_structural(els, conds, for_names, components, visited);
                }
            }
            Node::For { iter, body, .. } => {
                collect_idents(iter, for_names);
                collect_structural(body, conds, for_names, components, visited);
            }
            Node::Element(el) => {
                collect_structural(&el.children, conds, for_names, components, visited);
                // Recurse into an imported component's own view body too.
                if let Some(view) = components.get(&el.name) {
                    if !visited.iter().any(|v| v == &el.name) {
                        visited.push(el.name.clone());
                        collect_structural(&view.body, conds, for_names, components, visited);
                        visited.pop();
                    }
                }
            }
            _ => {}
        }
    }
}

/// Pull bare identifiers out of a raw condition string (`scope == "local"` →
/// `scope`), skipping quoted literals and keywords.
fn push_idents(raw: &str, out: &mut Vec<String>) {
    let mut cur = String::new();
    let mut in_str = false;
    for c in raw.chars() {
        if c == '"' {
            in_str = !in_str;
            cur.clear();
            continue;
        }
        if in_str {
            continue;
        }
        if c == '_' || c.is_alphanumeric() {
            cur.push(c);
        } else {
            flush_ident(&mut cur, out);
        }
    }
    flush_ident(&mut cur, out);
}

fn flush_ident(cur: &mut String, out: &mut Vec<String>) {
    if !cur.is_empty() {
        let first = cur.chars().next().unwrap();
        if !first.is_ascii_digit() && !matches!(cur.as_str(), "true" | "false" | "if" | "else") {
            out.push(cur.clone());
        }
        cur.clear();
    }
}

struct HandlerBindings {
    ints: HashMap<String, Rc<RefCell<Signal<i32>>>>,
    strings: HashMap<String, Rc<RefCell<Signal<String>>>>,
}

/// Build context threaded through the tree: the static string env (param
/// defaults), the live signals, the component registry, and accumulating
/// subscriptions.
struct Ctx<'a> {
    bindings: RefCell<Option<Rc<HandlerBindings>>>,
    env: Env,
    reactive: Reactive,
    /// Imported components, instantiable as elements.
    components: &'a Registry,
    image_root: Option<&'a std::path::Path>,
    /// Recursion guard against a component that (directly or transitively)
    /// instantiates itself — names currently being expanded.
    expanding: Vec<String>,
    /// Available content box (width, height) of the current container, so a
    /// child stack with `align`/`justify` can fill the corresponding axis and
    /// have room to center/distribute. Seeded with the window size at the root;
    /// each sized container narrows it for its children. 0 == unknown (no fill).
    avail_w: f32,
    avail_h: f32,
    /// Orientation of the enclosing stack: `Some(true)` horizontal, `Some(false)`
    /// vertical, `None` at a block container (root / Rectangle). An axis is only
    /// fillable when the parent doesn't pack along it — a vertical stack may fill
    /// width unless its parent is horizontal (where width is the main axis).
    parent_horizontal: Option<bool>,
    /// Literal `width` / `height` of every `id:`-tagged widget in the view, so a
    /// sibling can size against it (`width: left_panel.width`). Collected once
    /// before the build from the source props.
    id_dims: HashMap<String, (Option<f32>, Option<f32>)>,
    /// Tooltips from `tooltip:` props. They float above everything, so they're
    /// appended to the root children after the build instead of nesting.
    tooltips: Vec<Widget>,
    /// Call-site `onClick:` while expanding a custom component (e.g.
    /// `GameBtn("OK", onClick: { … })`). Consumed by the first Button in the
    /// component body that doesn't declare its own onClick.
    pending_click: Option<Handler>,
}

impl<'a> Ctx<'a> {
    fn new(components: &'a Registry) -> Self {
        Ctx {
            bindings: RefCell::new(None),
            env: Env::default(),
            reactive: Reactive::new(),
            components,
            image_root: None,
            expanding: Vec::new(),
            avail_w: 0.0,
            avail_h: 0.0,
            parent_horizontal: None,
            id_dims: HashMap::new(),
            tooltips: Vec::new(),
            pending_click: None,
        }
    }

    /// Scan a node list for `mut name = signal(init)` bindings and create a
    /// real `Signal<i32>` for each (initial value resolved through the env, so
    /// `signal(start)` picks up the param default). Idempotent per name.
    fn declare_signals(&mut self, nodes: &[Node]) {
        for n in nodes {
            if let Node::Let {
                name,
                value: Some(expr),
                ..
            } = n
            {
                // Record the binding's initial value (string or int, incl. the
                // value inside `signal(...)`) so `${name}` and `if` conditions
                // can read it — e.g. `mut phase = signal("config")`.
                if let Some(disp) = binding_display(expr, &self.env) {
                    self.env.vars.entry(name.clone()).or_insert(disp);
                }
                if self.reactive.signals.contains_key(name)
                    || self.reactive.strings.contains_key(name)
                    || self.reactive.lists.contains_key(name)
                {
                    continue;
                }
                // A list signal: `signal([])` → `for item in name { ... }`.
                if signal_init_is_list(expr) {
                    self.reactive
                        .lists
                        .insert(name.clone(), Rc::new(RefCell::new(Vec::new())));
                    continue;
                }
                // Integer signal first (`signal(0)`), else a string signal
                // (`signal("config")`).
                if let Some(init) = signal_init_int(expr, &self.env) {
                    if let Ok(sig) = Signal::new(init) {
                        self.reactive
                            .signals
                            .insert(name.clone(), Rc::new(RefCell::new(sig)));
                    }
                } else if let Some(s) = signal_init_str(expr, &self.env) {
                    if let Ok(sig) = Signal::<String>::new(s) {
                        self.reactive
                            .strings
                            .insert(name.clone(), Rc::new(RefCell::new(sig)));
                    }
                }
            }
        }
    }

    fn signal(&self, name: &str) -> Option<&Rc<RefCell<Signal<i32>>>> {
        self.reactive.signals.get(name)
    }

    fn string_signal(&self, name: &str) -> Option<&Rc<RefCell<Signal<String>>>> {
        self.reactive.strings.get(name)
    }

    fn list_signal(&self, name: &str) -> Option<&Rc<RefCell<Vec<String>>>> {
        self.reactive.lists.get(name)
    }

    // Snapshot only the values an expression reads. Screen members resolve
    // through screen_member. Raw conditions share the dependency scanner.
    fn expression_env(&self, expr: &Expr) -> Env {
        self.snapshot(names_read(expr))
    }

    fn condition_env(&self, raw: &str) -> Env {
        let mut names = Vec::new();
        push_idents(raw, &mut names);
        self.snapshot(names)
    }

    fn snapshot(&self, names: Vec<String>) -> Env {
        let mut env = Env::default();
        for name in names {
            let value = if let Some(s) = self.signal(&name) {
                s.borrow().get().to_string()
            } else if let Some(s) = self.string_signal(&name) {
                s.borrow().get()
            } else if let Some(value) = self.env.get(&name) {
                value.to_owned()
            } else {
                continue;
            };
            env.vars.insert(name, value);
        }
        env
    }

    // The registry only grows while constructing a tree. Earlier callbacks
    // keep the exact bindings in scope at their declaration site.
    fn handler_bindings(&self) -> Rc<HandlerBindings> {
        let mut cached = self.bindings.borrow_mut();
        if let Some(snapshot) = cached.as_ref() {
            if snapshot.ints.len() == self.reactive.signals.len()
                && snapshot.strings.len() == self.reactive.strings.len()
            {
                return Rc::clone(snapshot);
            }
        }
        let snapshot = Rc::new(HandlerBindings {
            ints: self.reactive.signals.clone(),
            strings: self.reactive.strings.clone(),
        });
        *cached = Some(Rc::clone(&snapshot));
        snapshot
    }
}

/// Build a single node. Returns `None` for nodes that don't produce a widget
/// directly (state bindings, effects).
fn build_node(ctx: &mut Ctx, node: &Node, layout: &mut Layout) -> Result<Option<Widget>> {
    match node {
        // `Audio` is non-visual: it loads + plays a clip and contributes no
        // widget (so it doesn't disturb the layout cursor).
        Node::Element(el) if el.name == "Audio" || el.name == "Sound" => {
            build_audio(ctx, el)?;
            Ok(None)
        }
        Node::Element(el) if el.name == "Timer" => {
            build_timer(ctx, el)?;
            Ok(None)
        }
        Node::Element(el) if el.name == "SceneTuning" => {
            scene_features::build_tuning(ctx, el);
            Ok(None)
        }
        Node::Element(el) if el.name == "WindowPolicy" => {
            let locked = prop_bool(el, "lockSize").unwrap_or(false) as i32;
            let initial = dim_prop(ctx, el, "mode").unwrap_or(1.0) as i32;
            unsafe { mocida::sys::UIApp_SetResizePolicyG(initial, locked) };
            if let Some(signal) = int_signal_prop(ctx, el, "mode") {
                let ptr = signal.borrow().as_ptr();
                if let Ok(sub) = signal.borrow_mut().subscribe(move |_| unsafe {
                    mocida::sys::UIApp_SetResizePolicyG(mocida::sys::UISignal_GetInt(ptr), locked);
                }) {
                    ctx.reactive._subs.push(sub);
                };
            }
            Ok(None)
        }
        Node::Element(el) if el.name == "GraphicsInfo" => {
            if let Some(signal) = int_signal_prop(ctx, el, "fsr1") {
                let available = unsafe { mocida::sys::UIGpuMesh_FsrAvailable() };
                set_int_if_changed(&signal, available);
            }
            Ok(None)
        }
        Node::Element(el) if el.name == "Gamepad" => {
            build_gamepad(ctx, el)?;
            Ok(None)
        }
        // A `Popup` with `visible: false` renders nothing (and doesn't disturb
        // the layout). Otherwise it builds like a floating card.
        Node::Element(el) if el.name == "Popup" && prop_bool(el, "visible") == Some(false) => {
            Ok(None)
        }
        Node::Element(el) => {
            let Some(w) = build_element(ctx, el, layout)? else { return Ok(None); };
            // `tooltip: "text"` on any element: a hover label after a short delay.
            if let Some(text) = prop_string_value(ctx, el, "tooltip").filter(|t| !t.is_empty()) {
                if let Ok(tt) = mocida::Tooltip::new(&w, &text, 12.0) {
                    let tt = tt
                        .delay(450)
                        .colors(Color::rgba(44, 44, 46, 0.96), Color::rgb(245, 245, 247));
                    if let Ok(widget) = tt.into_widget() {
                        ctx.tooltips.push(widget);
                    }
                }
            }
            // Live width/height: a signal-bound dimension updates the widget in
            // place (no rebuild) — see subscribe_reactive_size.
            subscribe_reactive_size(ctx, el, w.as_ptr());
            // Live x/y: a signal-bound position updates the widget in place too —
            // used by the color-swatch overlay to follow editor scroll without a
            // structural rebuild (which would steal the editor's focus).
            subscribe_reactive_position(ctx, el, w.as_ptr());
            // Live visibility: `visible: <signal>` shows/hides without a rebuild
            // (the color picker toggles this instead of a structural `if`).
            subscribe_reactive_visible(ctx, el, w.as_ptr());
            // Live rotation: `rotation: hourRot` updates in place (clock hands).
            subscribe_reactive_rotation(ctx, el, w.as_ptr());
            // `clip: true` clips children to this widget's box (UIWidget_SetClipChildren)
            // — the swatch overlay clips so scrolled-out swatches don't paint over the
            // toolbar/gutter.
            if prop_bool(el, "clip") == Some(true) && !w.as_ptr().is_null() {
                unsafe {
                    mocida::sys::UIWidget_SetClipChildren(w.as_ptr(), 1);
                }
            }
            Ok(Some(w))
        }
        // Bindings created their signals in `declare_signals`; no widget here.
        Node::Let { .. } => Ok(None),
        // `effect { ... }` — run its interpretable statements once on mount, and
        // re-run when a signal it references changes (the int-signal subset).
        Node::Effect { raw, .. } => {
            run_effect(ctx, raw);
            Ok(None)
        }
        // Evaluate the condition (against current binding values) and render the
        // matching branch — `else if` chains nest in `els`.
        Node::If {
            cond_raw,
            then,
            els,
            ..
        } => {
            if eval_condition(ctx, cond_raw) {
                build_group(ctx, then, layout)
            } else if let Some(els) = els {
                build_group(ctx, els, layout)
            } else {
                Ok(None)
            }
        }
        Node::For {
            pattern,
            iter,
            body,
            ..
        } => build_for(ctx, pattern, iter, body, layout),
        Node::Match { .. } => Ok(None),
        Node::Expr(_) => Ok(None),
    }
}

/// Build a group of sibling nodes (an `if`/`else` branch or a `for`-body) into a
/// SINGLE widget. One renderable child is returned as-is; several are wrapped in a
/// content-sized Stack that flows the same way as the enclosing container. This is
/// what lets an `if`/`for` body hold more than one widget without the author
/// hand-wrapping them in a Stack — historically only the first child rendered,
/// which silently dropped the rest (a frequent foot-gun).
fn build_group(ctx: &mut Ctx, nodes: &[Node], layout: &mut Layout) -> Result<Option<Widget>> {
    // Absolute children (element root with both x and y) want free layout so the
    // wrapper keeps each child's own coordinates instead of flowing them.
    let absolute = nodes.iter().any(|n| matches!(n,
        Node::Element(el) if find_prop(el, "x").is_some() && find_prop(el, "y").is_some()));
    let horizontal = ctx.parent_horizontal == Some(true);

    // Build each child into its own layout so we can measure it independently,
    // then size the wrapper to the accumulated content (mirrors build_for).
    let mut built: Vec<Widget> = Vec::new();
    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    // Largest hidden child, reserved only if nothing is visible: siblings that
    // swap via `visible: <signal>` (scene preview / code editor) share one slot
    // instead of adding up — the C stack skips hidden items when laying out, so
    // counting them made the wrapper twice as wide as what it shows.
    let (mut hidden_w, mut hidden_h) = (0.0f32, 0.0f32);
    let mut any_visible = false;
    for n in nodes {
        let mut child_layout = Layout::root();
        if let Some(w) = build_node(ctx, n, &mut child_layout)? {
            let cw = child_layout.content_width().max(0.0);
            let ch = child_layout.placed_height();
            let shown = unsafe { (*w.as_ptr()).visible } != 0;
            if !shown {
                hidden_w = hidden_w.max(cw);
                hidden_h = hidden_h.max(ch);
            } else if horizontal {
                any_visible = true;
                content_w += cw;
                content_h = content_h.max(ch);
            } else {
                any_visible = true;
                content_w = content_w.max(cw);
                content_h += ch;
            }
            built.push(w);
        }
    }
    if !any_visible {
        content_w = content_w.max(hidden_w);
        content_h = content_h.max(hidden_h);
    } else if horizontal {
        content_h = content_h.max(hidden_h);
    } else {
        content_w = content_w.max(hidden_w);
    }

    match built.len() {
        0 => Ok(None),
        // A single child needs no wrapper — return it and advance the caller's
        // layout exactly as before (keeps existing one-child if/for unchanged).
        1 => {
            let w = built.pop().unwrap();
            layout.next_sized(content_w, content_h);
            Ok(Some(w))
        }
        _ => {
            // Match the layout cursor's ROW_GAP so multi-widget `if`/`for`
            // bodies don't pack Text lines on top of each other (spacing 0
            // was the docs "text inside text" bug on the web host).
            let gap = if absolute { 0.0 } else { layout::ROW_GAP };
            let mut stack = Stack::new(if horizontal {
                StackOrientation::Horizontal
            } else {
                StackOrientation::Vertical
            })?
            .spacing(gap);
            if absolute {
                stack = stack.free_layout(true);
            }
            let n = built.len();
            // Absolute overlays: bounding box must cover each child's x/y + size.
            // Using only intrinsic content_w left a 148px wrapper at (0,0) that
            // clipped HUD widgets placed at `Window.width - 156` (right edge).
            let (mut abs_r, mut abs_b) = (content_w, content_h);
            if absolute {
                for w in &built {
                    let p = w.as_ptr();
                    unsafe {
                        let wx = (*p).x;
                        let wy = (*p).y;
                        let ww = if (*p).width.is_null() {
                            0.0
                        } else {
                            *(*p).width
                        };
                        let wh = if (*p).height.is_null() {
                            0.0
                        } else {
                            *(*p).height
                        };
                        abs_r = abs_r.max(wx + ww);
                        abs_b = abs_b.max(wy + wh);
                    }
                }
                // Prefer full window so right-edge HUDs never clip.
                if let Some(sw) =
                    screen_metric("Window", "width").or_else(|| screen_metric("Screen", "width"))
                {
                    abs_r = abs_r.max(sw as f32);
                }
                if let Some(sh) =
                    screen_metric("Window", "height").or_else(|| screen_metric("Screen", "height"))
                {
                    abs_b = abs_b.max(sh as f32);
                }
            }
            for w in built {
                stack.add(w)?;
            }
            // Recompute height with real inter-item gaps (placed_height already
            // baked a trailing ROW_GAP per child — strip those, then add gap).
            let gh = if absolute {
                abs_b.max(1.0)
            } else if horizontal {
                content_h.max(1.0)
            } else {
                let stripped = (content_h - layout::ROW_GAP * n as f32).max(0.0);
                (stripped + gap * n.saturating_sub(1) as f32).max(1.0)
            };
            // Horizontal wrappers must include inter-item gaps in the reported
            // width. Omitting them undersized the box so the next sibling (e.g.
            // toolbar Agents after an `if { File…Settings }`) sat under the
            // last child of the group.
            let gw = if absolute {
                abs_r.max(1.0)
            } else if horizontal {
                (content_w + gap * n.saturating_sub(1) as f32).max(1.0)
            } else {
                content_w.max(1.0)
            };
            layout.next_sized(gw, gh);
            Ok(Some(stack.into_widget_sized(gw, gh)?))
        }
    }
}

/// `for item in list { body }` — iterate a list signal, binding `item` to each
/// value (as a string in the env) and rendering the body's first node per item
/// into a vertical Stack. Reactivity comes from `push_list`/`set_list` flagging
/// the tree dirty (the host rebuilds with the new item count).
/// Bind one `for`-loop item's fields into the env: the loop var = key, and the
/// aux vars (`_label`/`_kind`/`_depth`/`_icon`/`_data1`..`_data5`) = the
/// ␁-separated remainder. A plain string (no ␁) binds only the loop var.
fn bind_loop_item(ctx: &mut Ctx, pattern: &str, aux: &[String], item: &str) {
    match item.split_once('\u{1}') {
        Some((key, rest)) => {
            let mut f = rest.split('\u{1}');
            ctx.env.vars.insert(pattern.to_string(), key.to_string());
            ctx.env.vars.insert(aux[0].clone(), f.next().unwrap_or("").to_string());
            ctx.env.vars.insert(aux[1].clone(), f.next().unwrap_or("").to_string());
            ctx.env.vars.insert(aux[2].clone(), f.next().unwrap_or("0").to_string());
            ctx.env.vars.insert(aux[3].clone(), f.next().unwrap_or("").to_string());
            ctx.env.vars.insert(aux[4].clone(), f.next().unwrap_or("").to_string());
            ctx.env.vars.insert(aux[5].clone(), f.next().unwrap_or("").to_string());
            ctx.env.vars.insert(aux[6].clone(), f.next().unwrap_or("").to_string());
            ctx.env.vars.insert(aux[7].clone(), f.next().unwrap_or("").to_string());
            if aux.len() > 8 {
                ctx.env.vars.insert(aux[8].clone(), f.next().unwrap_or("").to_string());
            }
        }
        None => {
            ctx.env.vars.insert(pattern.to_string(), item.to_string());
        }
    }
}

fn build_for(
    ctx: &mut Ctx,
    pattern: &str,
    iter: &Expr,
    body: &[Node],
    layout: &mut Layout,
) -> Result<Option<Widget>> {
    let ExprKind::Ident(name) = &iter.kind else {
        return Ok(None);
    };
    let items: Vec<String> = ctx
        .list_signal(name)
        .map(|l| l.borrow().clone())
        .unwrap_or_default();
    if items.is_empty() {
        return Ok(None);
    }

    // If the loop body positions items absolutely (its root element has both
    // `x:` and `y:`), use free layout so the stack keeps each item's own x/y
    // (canvas game objects) instead of flowing them top-to-bottom.
    let absolute = body
        .iter()
        .find_map(|n| match n {
            Node::Element(el) => Some(el),
            _ => None,
        })
        .map(|el| find_prop(el, "x").is_some() && find_prop(el, "y").is_some())
        .unwrap_or(false);
    // The loop normally flows items top-to-bottom (vertical). A `for` whose body
    // root carries `flow: horizontal` (an explicit opt-in, e.g. a VSCode-style
    // tab strip) lays the items out left-to-right instead, with no inter-item gap
    // (the body element owns its own spacing). This is opt-in so existing loops
    // whose body happens to be a horizontal Stack (the file tree) keep flowing
    // vertically as before.
    let body_root = body.iter().find_map(|n| match n {
        Node::Element(el) => Some(el),
        _ => None,
    });
    let horizontal = body_root
        .and_then(|el| style::enum_member(el, "flow"))
        .map(|o| o == "horizontal")
        .unwrap_or(false);
    // A horizontal `flow` loop lays its items left-to-right using a real
    // horizontal Stack (each item flows after the previous), exactly like a
    // hand-written `Stack(orientation: horizontal)` — the items keep their
    // natural width and the parent (e.g. a horizontal `Scroll`) can scroll the
    // overflowing strip. Default (vertical) loops keep their top-to-bottom Stack.
    let mut stack = Stack::new(if horizontal {
        StackOrientation::Horizontal
    } else {
        StackOrientation::Vertical
    })?
    .spacing(if horizontal { 0.0 } else { 4.0 });
    // `absolute` items (canvas objects with both x/y) still need free layout so
    // their own positions are honoured; a horizontal flow does NOT.
    if absolute {
        stack = stack.free_layout(true);
    }
    // While building the items of a horizontal flow, the parent IS horizontal —
    // so a child Stack sizes/aligns against the cross (height) axis correctly.
    let saved_orient = ctx.parent_horizontal;
    if horizontal {
        ctx.parent_horizontal = Some(true);
    }
    let saved = ctx.env.vars.get(pattern).cloned();
    // Aux bindings a structured item adds (cleared after the loop).
    let aux = [
        format!("{pattern}_label"),
        format!("{pattern}_kind"),
        format!("{pattern}_depth"),
        format!("{pattern}_icon"),
        // Fields 6-10: generic data slots for dense per-row payloads (canvas nodes,
        // shape lists, hierarchy visibility, etc.) without a separate signal per property.
        format!("{pattern}_data1"),
        format!("{pattern}_data2"),
        format!("{pattern}_data3"),
        format!("{pattern}_data4"),
        format!("{pattern}_data5"),
    ];

    // `flow: grid` — lay items in a wrapping grid (GridView) instead of a stack.
    // `columns:` (default 4), `cellWidth:`/`cellHeight:` (default 120) come from
    // the loop body's root element. Each item becomes one fixed-size cell.
    let grid = body_root
        .and_then(|el| style::enum_member(el, "flow"))
        .map(|o| o == "grid")
        .unwrap_or(false);
    if grid {
        let cols = body_root
            .and_then(|el| dim_prop(ctx, el, "columns"))
            .map(|c| (c as i32).max(1))
            .unwrap_or(4);
        let cell_w = body_root.and_then(|el| style::f32_prop(el, "cellWidth")).unwrap_or(120.0);
        let cell_h = body_root.and_then(|el| style::f32_prop(el, "cellHeight")).unwrap_or(120.0);
        let mut gv = GridView::new(cols, cell_w, cell_h)?;
        let mut n: i32 = 0;
        for item in &items {
            bind_loop_item(ctx, pattern, &aux, item);
            let mut il = Layout::root();
            if let Some(w) = build_group(ctx, body, &mut il)? {
                gv.add(w)?;
                n += 1;
            }
        }
        match saved {
            Some(v) => { ctx.env.vars.insert(pattern.to_string(), v); }
            None => { ctx.env.vars.remove(pattern); }
        }
        for a in &aux { ctx.env.vars.remove(a); }
        ctx.parent_horizontal = saved_orient;
        // Match UIGridView's own gap (10) and padding (12 per side), so the
        // box fits the cells exactly (no inner scrollbar, no clipped row).
        let (gap, pad) = (10.0, 12.0);
        let rows = ((n + cols - 1) / cols).max(1);
        // Size to the ITEMS, not the full column count, so a half-empty last
        // row (or a grid with fewer items than columns) doesn't reserve a wide
        // band of empty cells — keeps the grid compact + centerable.
        let eff_cols = cols.min(n.max(1));
        let w = cell_w * eff_cols as f32 + gap * (eff_cols - 1) as f32 + pad * 2.0;
        let h = cell_h * rows as f32 + gap * (rows - 1) as f32 + pad * 2.0;
        let (x, y) = layout.next_sized(w, h);
        return Ok(Some(gv.into_widget_sized(w, h)?.position(x, y)));
    }

    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    let mut count: usize = 0;
    for item in &items {
        // A "structured" row encodes several fields separated by U+0001 (SOH,
        // which can't occur in a normal string/filename): `key␁label␁kind␁depth`.
        // The loop var binds to `key` (the stable click target), and three aux
        // vars `<var>_label` / `<var>_kind` / `<var>_depth` bind the rest — so a
        // `for` body can vary its icon (`if row_kind == "dir"`), indentation
        // (`width: row_depth * 14`) and click target per item. A plain string
        // (no U+0001) binds only the loop var, exactly as before — fully
        // back-compatible with existing `for x in list` loops.
        bind_loop_item(ctx, pattern, &aux, item);
        let mut item_layout = Layout::root();
        if let Some(w) = build_group(ctx, body, &mut item_layout)? {
            if horizontal {
                // Horizontal flow: let the horizontal Stack flow the item after
                // the previous one (its own width/height come from `place`). Widths
                // sum; height is the tallest item.
                let iw = item_layout.content_width().max(0.0);
                let ih = item_layout.content_height().max(0.0);
                stack.add(w)?;
                content_w += iw;
                content_h = content_h.max(ih);
            } else {
                // Vertical (default) flow: add the item to the stack so it
                // actually paints. (The refactor that added the horizontal
                // branch accidentally dropped this `stack.add` from the vertical
                // path, making every for-loop row build but never render.)
                stack.add(w)?;
                content_w = content_w.max(item_layout.content_width());
                content_h += (item_layout.content_height() - layout::ROW_GAP).max(0.0);
            }
            count += 1;
        }
    }
    // Restore the loop variable's prior binding (if any) and drop the aux vars.
    match saved {
        Some(v) => {
            ctx.env.vars.insert(pattern.to_string(), v);
        }
        None => {
            ctx.env.vars.remove(pattern);
        }
    }
    for a in &aux {
        ctx.env.vars.remove(a);
    }
    ctx.parent_horizontal = saved_orient;

    let (w, h) = if horizontal {
        (content_w.max(1.0), content_h.max(1.0))
    } else {
        (
            content_w.max(1.0),
            (content_h + 4.0 * (count.saturating_sub(1) as f32)).max(1.0),
        )
    };
    let (x, y) = layout.next_sized(w, h);
    let widget = stack.into_widget_sized(w, h)?.position(x, y);
    Ok(Some(widget))
}

/// A child widget's own cross-axis alignment from its `align` prop, overriding
/// the parent Stack's `align` for that child (1=start, 2=center, 3=end). Works
/// for ANY widget. The `align` value is the enum member, so `align: center`,
/// `align: left`, and `align: header.center` (anchor-style — the `header.` part
/// names the intended container, the member is the position) all resolve here.
/// A container still aligns its OWN children via its `align` too; this only adds
/// self-positioning.
fn child_self_align(node: &Node) -> Option<i32> {
    let Node::Element(el) = node else {
        return None;
    };
    match style::enum_member(el, "align")?.as_str() {
        "left" | "start" | "top" => Some(1),
        "center" | "middle" => Some(2),
        "right" | "end" | "bottom" => Some(3),
        _ => None,
    }
}

/// A child's outer margins `(left, top, right, bottom)` from `margin:` /
/// `marginTop:` / `marginX:` … — honoured by the parent Stack's layout (it
/// offsets the item and advances its cursor past the margin). `(0,0,0,0)` for
/// a node without margins.
///
/// `child_margin` runs *before* the reactive signal store is built
/// (during the pre-layout id-dims pass / early in `build_*`), so there is no
/// `Ctx` in scope. We pass `None` for the reactive env — child margins are
/// always a pure function of the literal `.mui` source. A future migration
/// to support reactive `margin:` would need to thread `reactive` through
/// every child-positioning site.
fn child_margin(node: &Node) -> (f32, f32, f32, f32) {
    match node {
        Node::Element(el) => {
            stack_layout::spacing(el, "margin", None).unwrap_or((0.0, 0.0, 0.0, 0.0))
        }
        _ => (0.0, 0.0, 0.0, 0.0),
    }
}

/// Build one element, recursing into children. An imported component (a view
/// in the registry) is instantiated; built-ins map to mocida widgets.
/// Advance the layout cursor for a widget, then honor explicit `x:` / `y:`
/// overrides. Every widget accepts these common props; each given axis replaces
/// the stacked-cursor value while a missing axis keeps the auto-flow position,
/// so `x: 100` alone pins the column but the widget still flows down vertically.
fn place(el: &Element, layout: &mut Layout, w: f32, h: f32) -> (f32, f32) {
    let (mut x, mut y) = layout.next_sized(w, h);
    if let Some(px) = style::f32_prop(el, "x") {
        x = px;
    }
    if let Some(py) = style::f32_prop(el, "y") {
        y = py;
    }
    (x, y)
}

fn build_element(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Option<Widget>> {
    // A user/imported component takes precedence over the built-in fallbacks
    // (but not over a core widget name, which can't be shadowed).
    let widget = if !is_builtin(&el.name)
        && ctx.components.contains_key(&el.name)
        && !ctx.expanding.contains(&el.name)
    {
        let Some(widget) = build_component(ctx, el, layout)? else { return Ok(None); };
        widget
    } else {
        match el.name.as_str() {
            "Rectangle" | "Rect" | "Box" | "Gradient" => build_rectangle(ctx, el, layout)?,
            // Shorthand names are fallbacks: a project's existing custom
            // Spacer, Divider, HStack etc. still wins in the registry above.
            "Stack" | "HStack" | "VStack" | "ZStack" => build_stack(ctx, el, layout)?,
            "Spacer" => stack_layout::spacer(ctx, el, layout)?,
            "Divider" => stack_layout::divider(ctx, el, layout)?,
            "Glass" => build_glass(ctx, el, layout)?,
            "Grid" => build_grid(ctx, el, layout)?,
            "Scroll" => build_scroll(ctx, el, layout)?,
            "ListView" => build_listview(ctx, el, layout)?,
            "GridView" => build_gridview(ctx, el, layout)?,
            "Text" => build_text(ctx, el, layout)?,
            "Button" => build_button(ctx, el, layout)?,
            "Link" | "A" | "Hyperlink" => build_link(ctx, el, layout)?,
            "TextField" | "Input" | "TextInput" => build_textfield(ctx, el, layout)?,
            "TextArea" => build_textarea(ctx, el, layout)?,
            "Checkbox" => build_checkbox(ctx, el, layout)?,
            "RadioButton" | "Radio" => build_radio(ctx, el, layout)?,
            "Switch" | "Toggle" => build_switch(ctx, el, layout)?,
            "SegmentedControl" | "Segmented" => build_segmented(ctx, el, layout)?,
            "TabBar" => build_tabbar(ctx, el, layout)?,
            "NavBar" | "NavigationBar" => build_navbar(ctx, el, layout)?,
            "Slider" => build_slider(ctx, el, layout)?,
            "ProgressBar" => build_progressbar(ctx, el, layout)?,
            "Spinner" => build_spinner(ctx, el, layout)?,
            "Image" => build_image(ctx, el, layout)?,
            "Icon" => build_icon(ctx, el, layout)?,
            "Video" => build_video(ctx, el, layout)?,
            "Canvas" if find_prop(el, "tabs").is_none() && id_name(el).is_some() => {
                build_painted_canvas(ctx, el, layout)?
            }
            "Canvas" | "TabBarCanvas" => build_canvas(ctx, el, layout)?,
            "Scene3D" | "Scene25D" => build_scene3d(ctx, el, layout)?,
            "WebView" | "Webview" => build_webview(ctx, el, layout)?,
            "Dialog" => build_dialog(ctx, el, layout)?,
            "Popup" => build_popup(ctx, el, layout)?,
            "MouseArea" => build_mouse_area(ctx, el, layout)?,
            "GestureArea" | "TapGesture" | "LongPressGesture" | "DragGesture" | "SwipeGesture"
            | "SpatialTapGesture" => build_gesture_area(ctx, el, layout)?,
            "FileDrop" => build_filedrop(ctx, el, layout)?,
            _ if !el.children.is_empty() => build_stack(ctx, el, layout)?,
            other => build_placeholder(ctx, other, el, layout)?,
        }
    };
    // `id: name` (a bare ident or string) sets the widget's mocida lookup id so
    // `UIWidget_GetById("name")` finds it (and it's the handle the id-as-variable
    // sugar binds to).
    let widget = match id_name(el) {
        Some(id) => widget.id(&id)?,
        None => widget,
    };
    // `onKeyInput: { |event| if event.key == "A" { … } }` — a key-down handler
    // on ANY widget. Fires for every key press (keyboard isn't spatial); the
    // body decides which key matters. Wired here so it works on every element.
    let widget = match key_handler_closure(ctx, el, "onKeyInput") {
        Some(mut f) => widget.on_key_down(move |k, mods| f(k, mods as i32)),
        None => widget,
    };
    // `propagatingEvents: true` makes the widget transparent to input events
    // (wheel/click/hover pass THROUGH to widgets behind it). The default is
    // false: a widget OCCLUDES events, so an overlay (e.g. the Settings modal)
    // consumes the event and it never leaks to the editor underneath. Applied
    // here so it works on every element type.
    let widget = match prop_bool(el, "propagatingEvents") {
        Some(p) => widget.propagating_events(p),
        None => widget,
    };
    // Universal polish: gradient fill / reflection / sheen / fade on ANY element.
    Ok(Some(apply_visual_fx(ctx, el, widget)))
}

/// `gradientDir` → mocida mode: 0=V, 1=H, 2=diag TL→BR, 3=diag TR→BL.
fn gradient_mode_of(el: &Element) -> i32 {
    match style::enum_member(el, "gradientDir")
        .or_else(|| style::enum_member(el, "gradientDirection"))
        .as_deref()
    {
        Some("horizontal") | Some("h") | Some("x") | Some("leftRight") => 1,
        Some("diagonal") | Some("diag") | Some("tlbr") | Some("\\\\") => 2,
        Some("diagonalAlt") | Some("diagAlt") | Some("trbl") | Some("//") => 3,
        Some("radial") | Some("circle") => 4,
        Some("conic") | Some("angle") => 5,
        _ => 0,
    }
}

fn is_radial_gradient(el: &Element) -> bool {
    gradient_mode_of(el) == 4
}

fn blend_mode_of(el: &Element) -> Option<i32> {
    style::enum_member(el, "blendMode")
        .or_else(|| style::enum_member(el, "blend"))
        .and_then(|s| {
            match s.as_str() {
                "normal" | "srcover" => Some(0),
                "add" | "plus" | "lighter" => Some(1),
                "multiply" => Some(2),
                "screen" => Some(3),
                _ => None,
            }
        })
}

fn border_style_of(el: &Element) -> Option<i32> {
    style::enum_member(el, "borderStyle").and_then(|s| match s.as_str() {
        "solid" => Some(0),
        "dashed" => Some(1),
        "dotted" => Some(2),
        _ => None,
    })
}

fn transform_origin_of(el: &Element) -> Option<(f32, f32)> {
    let ox = style::f32_prop(el, "transformOriginX")
        .or_else(|| style::f32_prop(el, "originX"));
    let oy = style::f32_prop(el, "transformOriginY")
        .or_else(|| style::f32_prop(el, "originY"));
    if let (Some(x), Some(y)) = (ox, oy) {
        return Some((x, y));
    }
    if let Some(s) = style::string_prop(el, "transformOrigin") {
        let parts: Vec<f32> = s
            .split_whitespace()
            .filter_map(|t| t.trim_end_matches('%').parse::<f32>().ok())
            .collect();
        if parts.len() >= 2 {
            let x = if s.contains('%') {
                parts[0] / 100.0
            } else {
                parts[0]
            };
            let y = if s.contains('%') {
                parts[1] / 100.0
            } else {
                parts[1]
            };
            return Some((x, y));
        }
    }
    None
}

fn widget_scale_of(el: &Element) -> (f32, f32) {
    let sx = style::f32_prop(el, "scaleX")
        .or_else(|| style::f32_prop(el, "scale"))
        .unwrap_or(1.0);
    let sy = style::f32_prop(el, "scaleY")
        .or_else(|| style::f32_prop(el, "scale"))
        .unwrap_or(1.0);
    (sx, sy)
}

fn shadow_spec_from_prop(el: &Element, name: &str) -> Option<ShadowSpec> {
    if find_prop(el, name).is_none() {
        return None;
    }
    if let Some(s) = style::string_prop(el, name) {
        return style::parse_css_shadow(&s).or(Some(ShadowSpec::DEFAULT));
    }
    if prop_bool(el, name) == Some(true) {
        return Some(ShadowSpec::DEFAULT);
    }
    None
}

/// Resolve `gradientFrom`/`gradientTo` (with top/bottom aliases).
fn gradient_stops(ctx: &Ctx<'_>, el: &Element) -> Option<(Rgba, Rgba, i32)> {
    let c1 = color_eval(ctx, el, "gradientFrom")
        .or_else(|| color_eval(ctx, el, "gradientTop"))
        .or_else(|| color_eval(ctx, el, "gradientStart"))?;
    let c2 = color_eval(ctx, el, "gradientTo")
        .or_else(|| color_eval(ctx, el, "gradientBottom"))
        .or_else(|| color_eval(ctx, el, "gradientEnd"))?;
    Some((c1, c2, gradient_mode_of(el)))
}

/// Apply fill-gradient / reflection / sheen / fadeIn to any built widget.
fn apply_visual_fx(ctx: &Ctx<'_>, el: &Element, mut widget: Widget) -> Widget {
    // Skip types that already own a typed gradient (rect/stack/text glyphs).
    let owns_gradient = matches!(
        el.name.as_str(),
        "Rectangle" | "Rect" | "Box" | "Gradient" | "Stack" | "HStack" | "VStack" | "ZStack"
            | "Text" | "Label"
    );
    let reflect = prop_bool(el, "reflect")
        .or_else(|| prop_bool(el, "reflection"))
        .unwrap_or(false);
    if reflect || style::f32_prop(el, "reflectHeight").is_some() {
        let h = style::f32_prop(el, "reflectHeight")
            .or_else(|| style::f32_prop(el, "reflection"))
            .unwrap_or(0.35);
        let o = style::f32_prop(el, "reflectOpacity")
            .or_else(|| style::f32_prop(el, "reflectionOpacity"))
            .unwrap_or(0.35);
        widget = widget.reflection(h, o);
    }
    if let Some(s) = style::f32_prop(el, "sheen") {
        widget = widget.sheen(s);
    } else if prop_bool(el, "sheen").unwrap_or(false) {
        widget = widget.sheen(0.35);
    }
    // `fadeIn: 400` — start transparent and ease to current opacity.
    if let Some(ms) = style::f32_prop(el, "fadeIn").map(|v| v as u32) {
        let target = style::f32_prop(el, "opacity").unwrap_or(1.0);
        widget = widget.opacity(0.0).fade_from_to(0.0, target, ms, 0, 2); // OutQuad
    }
    if let Some(ms) = style::f32_prop(el, "fadeOut").map(|v| v as u32) {
        let from = style::f32_prop(el, "opacity").unwrap_or(1.0);
        widget = widget.fade_from_to(from, 0.0, ms, 0, 2);
    }
    let (sx, sy) = widget_scale_of(el);
    if (sx - 1.0).abs() > f32::EPSILON || (sy - 1.0).abs() > f32::EPSILON {
        widget = widget.scale(sx, sy);
    }
    let tx = style::f32_prop(el, "translateX")
        .or_else(|| style::f32_prop(el, "xTranslate"));
    let ty = style::f32_prop(el, "translateY")
        .or_else(|| style::f32_prop(el, "yTranslate"));
    if tx.is_some() || ty.is_some() {
        widget = widget.translate(tx.unwrap_or(0.0), ty.unwrap_or(0.0));
    }
    if let Some((ox, oy)) = transform_origin_of(el) {
        widget = widget.transform_origin(ox, oy);
    }
    let overflow = style::enum_member(el, "overflow");
    let clip = overflow.as_deref() == Some("hidden")
        || overflow.as_deref() == Some("clip")
        || prop_bool(el, "overflowClip") == Some(true);
    if clip {
        let rad = style::f32_prop(el, "clipRadius")
            .or_else(|| style::f32_prop(el, "radius"))
            .unwrap_or(0.0);
        widget = widget.overflow_clip(true, rad);
    }
    if let Some(blur) = style::f32_prop(el, "backdropBlur")
        .or_else(|| style::f32_prop(el, "backdropFilter"))
        .or_else(|| style::f32_prop(el, "backdrop-filter"))
    {
        if blur >= 1.0 {
            widget = widget.backdrop_blur(blur);
        }
    }
    // CSS-style content blur. Do NOT treat bare `blur:` as filterBlur on Glass —
    // Glass already owns `blur:` as its backdrop-frost strength. Mapping both
    // made every Glass run DrawWidgetContentBlur (ReadPixels + CreateTexture)
    // every frame on top of the glass path → giant mui-dev memory growth.
    let filter_blur = style::f32_prop(el, "filterBlur").or_else(|| {
        if el.name == "Glass" {
            None
        } else {
            style::f32_prop(el, "blur")
        }
    });
    if let Some(blur) = filter_blur {
        if blur >= 1.0 {
            widget = widget.filter_blur(blur);
        }
    }
    if !owns_gradient {
        let mode = gradient_mode_of(el);
        if let Some(arr) = gradient_colors_array(ctx, el) {
            if arr.len() >= 2 && arr.len() <= 4 {
                widget = widget.fill_gradient_stops(&arr, mode);
            }
        } else if let Some((c1, c2, gm)) = gradient_stops(ctx, el) {
            let mut stops = vec![to_color(c1), to_color(c2)];
            if let Some(c3) = color_eval(ctx, el, "gradientMid") {
                stops.insert(1, to_color(c3));
            }
            if let Some(c4) = color_eval(ctx, el, "gradientMid2") {
                if stops.len() >= 3 {
                    stops.insert(2, to_color(c4));
                } else {
                    stops.push(to_color(c4));
                }
            }
            if stops.len() == 2 {
                widget = widget.fill_gradient(stops[0], stops[1], gm);
            } else if stops.len() <= 4 {
                widget = widget.fill_gradient_stops(&stops, gm);
            }
        }
    }
    if let Some(mode) = blend_mode_of(el) {
        widget = widget.blend_mode(mode);
    }
    let min_w = style::f32_prop(el, "minWidth");
    let min_h = style::f32_prop(el, "minHeight");
    if min_w.is_some() || min_h.is_some() {
        widget = widget.min_size(min_w.unwrap_or(0.0), min_h.unwrap_or(0.0));
    }
    let max_w = style::f32_prop(el, "maxWidth");
    let max_h = style::f32_prop(el, "maxHeight");
    if max_w.is_some() || max_h.is_some() {
        widget = widget.max_size(max_w.unwrap_or(0.0), max_h.unwrap_or(0.0));
    }
    if let Some(r) = style::f32_prop(el, "aspectRatio") {
        widget = widget.aspect_ratio(r);
    }
    let grow = style::f32_prop(el, "flexGrow").or_else(|| style::f32_prop(el, "grow"));
    let shrink = style::f32_prop(el, "flexShrink").or_else(|| style::f32_prop(el, "shrink"));
    if grow.is_some() || shrink.is_some() {
        widget = widget.flex(grow.unwrap_or(0.0), shrink.unwrap_or(1.0));
    }
    let hover_bg = color_eval(ctx, el, "hoverBackground");
    let hover_op = style::f32_prop(el, "hoverOpacity").unwrap_or(-1.0);
    let hover_sc = style::f32_prop(el, "hoverScale").unwrap_or(-1.0);
    if hover_bg.is_some() || hover_op >= 0.0 || hover_sc >= 0.0 {
        widget = widget.hover_style(hover_bg.map(to_color), hover_op, hover_sc);
    }
    let ring_c = color_eval(ctx, el, "focusRing")
        .or_else(|| color_eval(ctx, el, "focusRingColor"));
    let ring_w = style::f32_prop(el, "focusRingWidth").unwrap_or(2.0);
    if let Some(c) = ring_c {
        widget = widget.focus_ring(to_color(c), ring_w);
    }
    let trans_ms = style::f32_prop(el, "transition")
        .or_else(|| style::f32_prop(el, "transitionMs"))
        .map(|v| v as u32)
        .or_else(|| {
            prop_string_value(ctx, el, "transition").and_then(|s| {
                s.split(',')
                    .filter_map(|part| part.split_whitespace().last())
                    .filter_map(|n| n.parse::<f32>().ok())
                    .map(|v| v as u32)
                    .next()
            })
        });
    if let Some(ms) = trans_ms {
        let ease = style::f32_prop(el, "transitionEase")
            .map(|v| v as i32)
            .unwrap_or(2);
        widget = widget.transition(ms, ease);
    }
    if let Some(pos) = style::enum_member(el, "position") {
        match pos.as_str() {
            "fixed" => widget = widget.position_mode(2),
            "sticky" => widget = widget.position_mode(3),
            "absolute" => widget = widget.position_mode(1),
            _ => {}
        }
        let inset = |n: &str| dim_prop(ctx, el, n).unwrap_or(-1.0);
        widget = widget.sticky_insets(inset("top"), inset("right"), inset("bottom"), inset("left"));
    }
    let anim_preset = prop_string_value(ctx, el, "animateIn")
        .or_else(|| prop_string_value(ctx, el, "keyframes"));
    if let Some(preset) = anim_preset {
        let ms = trans_ms.unwrap_or(320);
        let target_op = style::f32_prop(el, "opacity").unwrap_or(1.0);
        let p = preset.to_ascii_lowercase().replace([' ', '-'], "");
        let wptr = widget.as_ptr();
        match p.as_str() {
            "fadein" | "fade" => {
                widget = widget.opacity(0.0);
                widget = widget.fade_from_to(0.0, target_op, ms, 0, 2);
            }
            "popin" | "pop" => {
                widget = widget.opacity(0.0).scale(0.92, 0.92);
                widget = widget.fade_from_to(0.0, target_op, ms, 0, 3);
                if !wptr.is_null() {
                    unsafe {
                        use mocida::anim::{self, Ease};
                        anim::from_to(
                            &mut (*wptr).scaleX as *mut f32,
                            0.92,
                            1.0,
                            ms,
                            0,
                            Ease::OutBack,
                            None::<fn()>,
                        );
                        anim::from_to(
                            &mut (*wptr).scaleY as *mut f32,
                            0.92,
                            1.0,
                            ms,
                            0,
                            Ease::OutBack,
                            None::<fn()>,
                        );
                    }
                }
            }
            "slideup" => {
                let from_y = style::f32_prop(el, "translateY").unwrap_or(24.0);
                widget = widget.translate(0.0, from_y);
                if !wptr.is_null() {
                    unsafe {
                        use mocida::anim::{self, Ease};
                        anim::from_to(
                            &mut (*wptr).translateY as *mut f32,
                            from_y,
                            0.0,
                            ms,
                            0,
                            Ease::OutQuad,
                            None::<fn()>,
                        );
                    }
                }
            }
            _ => {}
        }
    }
    let col_span = style::f32_prop(el, "colSpan")
        .or_else(|| style::f32_prop(el, "gridColumnSpan"))
        .map(|v| v as i32);
    let row_span = style::f32_prop(el, "rowSpan")
        .or_else(|| style::f32_prop(el, "gridRowSpan"))
        .map(|v| v as i32);
    if col_span.is_some() || row_span.is_some() {
        widget = widget.grid_span(col_span.unwrap_or(1), row_span.unwrap_or(1));
    }
    widget
}

/// The `id:` value as a name — a bare ident (`id: rect`) or a string
/// (`id: "rect"`). `None` when there's no `id` prop.
fn id_name(el: &Element) -> Option<String> {
    match &find_prop(el, "id")?.value {
        PropValue::Expr(e) => match &e.kind {
            ExprKind::Ident(n) => Some(n.clone()),
            ExprKind::Literal(Literal::Str(t)) => Some(render_template_raw(t).replace("{}", "")),
            _ => None,
        },
        _ => None,
    }
}

/// Names that map to a built-in mocida widget (can't be shadowed by a
/// component import).
fn is_builtin(name: &str) -> bool {
    matches!(
        name,
        "Rectangle"
            | "Rect"
            | "Box"
            | "Stack"
            | "Glass"
            | "Grid"
            | "Scroll"
            | "ListView"
            | "GridView"
            | "Text"
            | "Button"
            | "Link"
            | "A"
            | "Hyperlink"
            | "TextField"
            | "Input"
            | "TextInput"
            | "TextArea"
            | "Checkbox"
            | "RadioButton"
            | "Radio"
            | "Switch"
            | "SegmentedControl"
            | "Segmented"
            | "Segment"
            | "TabBar"
            | "TabItem"
            | "NavBar"
            | "NavigationBar"
            | "NavItem"
            | "NavBrand"
            | "Slider"
            | "ProgressBar"
            | "Spinner"
            | "Image"
            | "Icon"
            | "Video"
            | "Canvas"
            | "TabBarCanvas"
            | "Scene3D"
            | "Scene25D"
            | "Sprite3D"
            | "Mesh3D"
            | "Mesh"
            | "PointLight"
            | "SpotLight"
            | "DirectionalLight"
            | "DirLight"
            | "ShaderPass"
            | "WebView"
            | "Webview"
            | "Dialog"
            | "Popup"
            | "Audio"
            | "Sound"
            | "Timer"
            | "SceneTuning"
            | "Gamepad"
            | "MouseArea"
            | "GestureArea"
            | "TapGesture"
            | "LongPressGesture"
            | "DragGesture"
            | "SwipeGesture"
            | "SpatialTapGesture"
    )
}

/// Instantiate an imported component: bind the call's args to the component
/// view's params, then build its body as a sub-tree (wrapped in a Stack so a
/// multi-node component lays out and sizes cleanly). String/int param values
/// from the call flow into the component's `${param}` interpolation.
fn build_component(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Option<Widget>> {
    // Borrow the immutable registry. A district can contain thousands of meshes.
    let components = ctx.components;
    let view = &components[&el.name];

    // Seed an env for the component: each param = the call's arg (a prop or the
    // positional), else the param default. Read the live int/string signals
    // at the call site (`PrologueText(typeI: typeI)`) pass their current value
    // — plain `ctx.env` only has static defaults and left params empty, so
    // in-component `if typeI == N` never matched and the body rendered blank.
    let mut comp_env = Env::default();
    if !view.params.is_empty() {
        let mut names = Vec::new();
        if let Some(expr) = &el.positional {
            collect_idents(expr, &mut names);
        }
        for arg in el
            .positionals_rest
            .iter()
            .chain(el.props.iter().map(|p| &p.value))
        {
            if let PropValue::Expr(expr) = arg {
                collect_idents(expr, &mut names);
            }
        }
        let live = ctx.snapshot(names);
        for (i, p) in view.params.iter().enumerate() {
            let val = call_arg_string(el, &p.name, i, &live)
                .or_else(|| p.default.as_ref().and_then(literal_display));
            if let Some(v) = val {
                comp_env.vars.insert(p.name.clone(), v);
            }
        }
    }

    // Build the component's body under its own env, guarding against recursion.
    // A component's body is the root element(s) of its view — typically a single
    // root Stack that already sizes itself (build_stack measures + advances the
    // parent `layout`). So build the body's first renderable node DIRECTLY into
    // the parent layout, rather than re-wrapping in another Stack (an extra
    // wrapper with no real size is exactly what made sibling components overlap).
    let saved_env = std::mem::replace(&mut ctx.env, comp_env);
    // Forward call-site onClick into the first Button that has none of its own.
    let saved_click = ctx.pending_click.take();
    ctx.pending_click = match find_prop(el, "onClick").map(|p| &p.value) {
        Some(PropValue::Handler(h)) => Some(h.clone()),
        _ => None,
    };
    ctx.expanding.push(el.name.clone());
    ctx.declare_signals(&view.body);

    // Render the first renderable root node into the parent layout. (A view with
    // multiple top-level roots is uncommon; the first is the component's root.)
    let mut result = None;
    for node in &view.body {
        if let Some(widget) = build_node(ctx, node, layout)? {
            result = Some(widget);
            break;
        }
    }

    ctx.expanding.pop();
    ctx.pending_click = saved_click;
    ctx.env = saved_env;

    // Signal, audio and timer components must not occupy a layout slot.
    Ok(result.map(|widget| finish_placed(ctx, el, widget)))
}

/// Resolve the call-site value for a component param: a matching named prop, or
/// the positional arg for the first param. Returns the display string.
fn call_arg_string(el: &Element, param: &str, index: usize, outer: &Env) -> Option<String> {
    if let Some(p) = el.props.iter().find(|p| p.name == param) {
        return prop_value_string(&p.value, outer);
    }
    if index == 0 {
        if let Some(e) = &el.positional {
            return Some(render_text_expr_env(e, outer));
        }
    } else if let Some(v) = el.positionals_rest.get(index - 1) {
        // A later positional arg (`Row("a", "b", #fff, "c")`) binds to the
        // param at this index. Resolved through the caller's env like a prop.
        return prop_value_string(v, outer);
    }
    None
}

/// Display string for a prop value at a component call site, resolving names
/// through the caller's env (so `Card(title: name)` passes the caller's
/// `name`).
fn prop_value_string(value: &PropValue, outer: &Env) -> Option<String> {
    match value {
        // A boolean expression passed as a component arg (`ok: source_dir != ""`)
        // must be evaluated to `"true"`/`"false"`, not rendered as text (which
        // would yield an empty string → the param reads as falsy). A plain string
        // / interpolation still renders normally.
        PropValue::Expr(e) if is_bool_expr(e) => {
            Some(eval_bool_expr_env(e, outer).unwrap_or(false).to_string())
        }
        // Numeric exprs (`Window.width - 80`) must evaluate to a number string.
        // Text-render drops arithmetic (`_ => ""`), which left component float
        // params empty and Image/MouseArea fell back to the 120×120 default.
        PropValue::Expr(e) => {
            if let Some(n) = eval_f32_env(e, outer) {
                Some(if n.fract() == 0.0 {
                    format!("{}", n as i64)
                } else {
                    n.to_string()
                })
            } else {
                Some(render_text_expr_env(e, outer))
            }
        }
        // A color / enum literal passed as a component arg (`badge_color: #a5b4fc`,
        // or positionally). Stringify so it lands in the component env as a usable
        // value — `#rrggbbaa` for a color, the bare member for an enum — instead of
        // being dropped (which left e.g. an unbound `badge_color` rendering blank).
        PropValue::Mui(MuiValue::Color { r, g, b, a }) => {
            Some(format!("#{r:02x}{g:02x}{b:02x}{a:02x}"))
        }
        PropValue::Mui(MuiValue::Enum { member, .. }) => Some(member.clone()),
        PropValue::Handler(_) => None,
    }
}

/// True when `e` is a boolean-shaped expression (a comparison / logical op or a
/// bool literal) — i.e. should be evaluated with [`eval_bool_expr_env`] rather
/// than rendered as text.
fn is_bool_expr(e: &Expr) -> bool {
    match &e.kind {
        ExprKind::Literal(Literal::Bool(_)) => true,
        ExprKind::Binary { op, .. } => matches!(
            op,
            BinOp::Eq
                | BinOp::Ne
                | BinOp::And
                | BinOp::Or
                | BinOp::Lt
                | BinOp::Le
                | BinOp::Gt
                | BinOp::Ge
        ),
        _ => false,
    }
}

/// `Stack(orientation:, gap:, padding:) { children }` → `mocida::Stack`.
/// Map a parsed [`ShadowSpec`] onto a mocida [`Shadow`].
fn to_shadow(s: ShadowSpec) -> Shadow {
    Shadow {
        offset_x: s.dx,
        offset_y: s.dy,
        blur: s.blur,
        spread: s.spread,
        color: to_color(s.color),
        inset: s.inset,
    }
}

/// `Rectangle(...)` → `mocida::Rectangle`. The most basic widget and the most
/// basic container: a filled, optionally rounded/bordered/shadowed box that can
/// also hold children (laid out top-to-bottom inside its padding box). Accepts
/// every visual knob the C rectangle exposes: `fill`/`background`/`bg`/`color`,
/// `radius`, `borderWidth`, `borderColor`, `shadow`, `padding`, `gap`,
/// `opacity`, `rotation`, explicit `width`/`height`, and `anchor`.
fn build_rectangle(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut rect = Rectangle::new()?;

    // Fill color: `fill` is the natural name on a rectangle; `background`/`bg`/
    // `color` also accepted. `color_eval` resolves a literal OR an expression/
    // bound variable (e.g. `background: cell_color` in a game-object loop).
    let fill = color_eval(ctx, el, "fill")
        .or_else(|| color_eval(ctx, el, "background"))
        .or_else(|| color_eval(ctx, el, "bg"))
        .or_else(|| color_eval(ctx, el, "color"))
        .unwrap_or(Rgba {
            r: 255,
            g: 255,
            b: 255,
            a: 255,
        });
    rect = rect.color(to_color(fill));

    // `gradientFrom:`/`gradientTo:` (aliases gradientTop/Bottom) — 2-stop fill.
    // `gradientDir:` vertical|horizontal|diagonal|diagonalAlt|radial (default vertical).
    if let Some((c1, c2, mode)) = gradient_stops(ctx, el) {
        if mode == 4 {
            rect = rect.gradient_radial(to_color(c1), to_color(c2));
        } else if mode == 5 {
            rect = rect.gradient_mode(to_color(c1), to_color(c2), 5);
        } else {
            rect = rect.gradient_mode(to_color(c1), to_color(c2), mode);
        }
    } else if let Some(g2) = color_eval(ctx, el, "gradientTo") {
        if is_radial_gradient(el) {
            rect = rect.gradient_radial(to_color(fill), to_color(g2));
        } else {
            let mode = gradient_mode_of(el);
            rect = rect.gradient_mode(to_color(fill), to_color(g2), mode);
        }
    }

    let tl = style::f32_prop(el, "radiusTL");
    let tr = style::f32_prop(el, "radiusTR");
    let br = style::f32_prop(el, "radiusBR");
    let bl = style::f32_prop(el, "radiusBL");
    if tl.is_some() || tr.is_some() || br.is_some() || bl.is_some() {
        rect = rect.corner_radii(
            tl.unwrap_or(0.0),
            tr.unwrap_or(0.0),
            br.unwrap_or(0.0),
            bl.unwrap_or(0.0),
        );
    } else if let Some(r) = style::f32_prop(el, "radius") {
        rect = rect.radius(r);
    }
    if let Some(bw) = style::f32_prop(el, "borderWidth") {
        rect = rect.border_width(bw);
    }
    let (bt, brw, bb, blw) = (
        style::f32_prop(el, "borderTopWidth"),
        style::f32_prop(el, "borderRightWidth"),
        style::f32_prop(el, "borderBottomWidth"),
        style::f32_prop(el, "borderLeftWidth"),
    );
    if bt.is_some() || brw.is_some() || bb.is_some() || blw.is_some() {
        rect = rect.border_widths(
            bt.unwrap_or(0.0),
            brw.unwrap_or(0.0),
            bb.unwrap_or(0.0),
            blw.unwrap_or(0.0),
        );
    }
    if let Some(st) = border_style_of(el) {
        rect = rect.border_style(st);
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        rect = rect.border_color(to_color(bc));
    }
    if let Some(sh) = style::shadow(el) {
        rect = rect.shadow(to_shadow(sh));
    }
    if let Some(sh2) = shadow_spec_from_prop(el, "shadow2") {
        rect = rect.shadow2(to_shadow(sh2));
    }
    let (pl, pt, pr, pb) = stack_layout::spacing(el, "padding", Some(&ctx.reactive))
        .unwrap_or((0.0, 0.0, 0.0, 0.0));
    if pl != 0.0 || pt != 0.0 || pr != 0.0 || pb != 0.0 {
        rect = rect.padding(pl, pt, pr, pb);
    }
    let gap = style::f32_prop(el, "gap").unwrap_or(0.0);
    if gap > 0.0 {
        rect = rect.gap(gap);
    }

    // Build children into the rect, measuring them so we can auto-size when no
    // explicit width/height is given (mirrors build_stack's measurement). An
    // explicit size also becomes the children's available box (− padding) so a
    // child stack with `align`/`justify` can fill the rect and center.
    ctx.declare_signals(&el.children);
    let explicit_w = dim_prop(ctx, el, "width");
    let explicit_h = dim_prop(ctx, el, "height");
    let saved_avail = (ctx.avail_w, ctx.avail_h);
    let saved_orient = ctx.parent_horizontal;
    ctx.avail_w = (explicit_w.unwrap_or(ctx.avail_w) - pl - pr).max(0.0);
    ctx.avail_h = (explicit_h.unwrap_or(ctx.avail_h) - pt - pb).max(0.0);
    ctx.parent_horizontal = None; // a Rectangle is a block container
    let mut child_layout = Layout::root();
    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    let mut count: usize = 0;
    for node in &el.children {
        let before_h = child_layout.content_height();
        if let Some(mut widget) = build_node(ctx, node, &mut child_layout)? {
            // Outer margins push the child away from the rect's edges/neighbours
            // (the C rect render honours them); count them toward the size.
            let (ml, mt, mr, mb) = child_margin(node);
            if ml != 0.0 || mt != 0.0 || mr != 0.0 || mb != 0.0 {
                widget = widget.margin(ml, mt, mr, mb);
            }
            rect.add_child(widget);
            content_w = content_w.max(child_layout.content_width() + ml + mr);
            content_h += (child_layout.content_height() - before_h).max(0.0) + mt + mb;
            count += 1;
        }
    }
    ctx.avail_w = saved_avail.0;
    ctx.avail_h = saved_avail.1;
    ctx.parent_horizontal = saved_orient;
    let gaps = gap * (count.saturating_sub(1) as f32);

    // Explicit size wins; otherwise size to content + padding (+ gaps). A
    // childless rect with no size falls back to a small visible square.
    let w = explicit_w.unwrap_or_else(|| {
        if count > 0 {
            (content_w + pl + pr).max(1.0)
        } else {
            100.0
        }
    });
    let h = explicit_h.unwrap_or_else(|| {
        if count > 0 {
            (content_h + gaps + pt + pb).max(1.0)
        } else {
            100.0
        }
    });

    // Absolute placement: `x:`/`y:` override the flow position. Resolved via
    // dim_prop so they can be *expressions/bound vars* (e.g. `x: cell` in a
    // game-object loop), not just literals like the plain `place()` honours.
    // TODO(macos-topbar): migrate to `dim_prop_reactive` when `Window.width`
    // becomes a reactive signal — for now this path is static-only and the
    // metric-ref `width: Window.width` style isn't supported.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let rect_ptr = rect.as_ptr();
    // Expose the game canvas host so Mocidad's Play mode can inject the live
    // `main.mui` tree into it (see [`game_host_ptr`]).
    if id_name(el).as_deref() == Some("game-host") {
        GAME_HOST.with(|c| c.set(rect_ptr as usize));
    }
    let mut widget = rect.into_widget_sized(w, h)?.position(x, y);
    if let Some(op) = style::f32_prop(el, "opacity") {
        widget = widget.opacity(op);
    }
    if let Some(rot) = style::f32_prop(el, "rotation") {
        widget = widget.rotation(rot);
    }
    // Live fill/gradient: when `background`/`gradientTo` are bound to string signals
    // (the color picker), update the rect's color/gradient in place on change — no
    // rebuild, so the picker's bars + preview track the drag smoothly.
    subscribe_reactive_rect_color(ctx, el, rect_ptr);
    Ok(finish_placed(ctx, el, widget))
}

/// Parse `#rgb`/`#rgba`/`#rrggbb`/`#rrggbbaa` into an Rgba (a 0-255).
fn rgba_from_hex(s: &str) -> Option<Rgba> {
    let h = s.trim().trim_start_matches('#');
    let exp = |c: &str| u8::from_str_radix(c, 16).ok();
    let (r, g, b, a) = match h.len() {
        3 => (
            exp(&h[0..1])? * 17,
            exp(&h[1..2])? * 17,
            exp(&h[2..3])? * 17,
            255,
        ),
        4 => (
            exp(&h[0..1])? * 17,
            exp(&h[1..2])? * 17,
            exp(&h[2..3])? * 17,
            exp(&h[3..4])? * 17,
        ),
        6 => (
            u8::from_str_radix(&h[0..2], 16).ok()?,
            u8::from_str_radix(&h[2..4], 16).ok()?,
            u8::from_str_radix(&h[4..6], 16).ok()?,
            255,
        ),
        8 => (
            u8::from_str_radix(&h[0..2], 16).ok()?,
            u8::from_str_radix(&h[2..4], 16).ok()?,
            u8::from_str_radix(&h[4..6], 16).ok()?,
            u8::from_str_radix(&h[6..8], 16).ok()?,
        ),
        _ => return None,
    };
    Some(Rgba { r, g, b, a })
}

/// The string-signal a color prop is bound to (a bare ident), if any.
fn color_prop_signal(
    ctx: &Ctx,
    el: &Element,
    names: &[&str],
) -> Option<Rc<RefCell<Signal<String>>>> {
    for name in names {
        if let Some(p) = find_prop(el, name) {
            if let PropValue::Expr(e) = &p.value {
                if let ExprKind::Ident(n) = &e.kind {
                    if let Some(s) = ctx.string_signal(n) {
                        return Some(s.clone());
                    }
                }
            }
        }
    }
    None
}

/// Reactively update a Rectangle's flat color / 2-stop gradient when its
/// `background`/`gradientTo` are bound to string signals (the color picker).
fn subscribe_reactive_rect_color(ctx: &mut Ctx, el: &Element, ptr: *mut mocida::sys::UIRectangle) {
    if ptr.is_null() {
        return;
    }
    let bg_sig = color_prop_signal(ctx, el, &["background", "fill", "bg", "color"]);
    let to_sig = color_prop_signal(ctx, el, &["gradientTo"]);
    if bg_sig.is_none() && to_sig.is_none() {
        return;
    }
    // Static fallbacks for whichever side ISN'T signal-bound.
    let static_bg = color_eval(ctx, el, "background")
        .or_else(|| color_eval(ctx, el, "fill"))
        .or_else(|| color_eval(ctx, el, "bg"))
        .or_else(|| color_eval(ctx, el, "color"))
        .unwrap_or(Rgba {
            r: 0,
            g: 0,
            b: 0,
            a: 255,
        });
    let static_to = color_eval(ctx, el, "gradientTo");
    let horizontal = matches!(
        style::enum_member(el, "gradientDir").as_deref(),
        Some("horizontal") | Some("h") | Some("x")
    );
    let has_grad = to_sig.is_some() || static_to.is_some();
    let bg_ptr = bg_sig.as_ref().map(|s| s.borrow().as_ptr());
    let to_ptr = to_sig.as_ref().map(|s| s.borrow().as_ptr());
    let updater = move || unsafe {
        let c1 = match bg_ptr {
            Some(p) => rgba_from_hex(&str_from_signal(p)).unwrap_or(static_bg),
            None => static_bg,
        };
        if has_grad {
            let c2 = match to_ptr {
                Some(p) => {
                    rgba_from_hex(&str_from_signal(p)).unwrap_or(static_to.unwrap_or(static_bg))
                }
                None => static_to.unwrap_or(static_bg),
            };
            mocida::sys::UIRectangle_SetGradient(
                ptr,
                to_color(c1).into_raw(),
                to_color(c2).into_raw(),
                horizontal as i32,
            );
        } else {
            mocida::sys::UIRectangle_SetColor(ptr, to_color(c1).into_raw());
        }
    };
    for sig in [bg_sig, to_sig].into_iter().flatten() {
        let u = updater.clone();
        if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| u()) {
            ctx.reactive._subs.push(sub);
        }
    }
}

/// Update text fill from string signals without rebuilding the glyph texture.
fn subscribe_reactive_text_color(ctx: &mut Ctx, el: &Element, ptr: *mut mocida::sys::UIText) {
    if ptr.is_null() { return; }
    let color_sig = color_prop_signal(ctx, el, &["color"]);
    let from_sig = color_prop_signal(ctx, el, &["gradientFrom", "gradientTop", "gradientStart"]);
    let to_sig = color_prop_signal(ctx, el, &["gradientTo", "gradientBottom", "gradientEnd"]);
    if color_sig.is_none() && from_sig.is_none() && to_sig.is_none() { return; }
    let fallback = color_eval(ctx, el, "color").unwrap_or(Rgba { r: 15, g: 23, b: 42, a: 255 });
    let stops = gradient_stops(ctx, el);
    let mode = if prop_bool(el, "gradientHorizontal").unwrap_or(false) { 1 }
               else { match gradient_mode_of(el) { 0..=3 => gradient_mode_of(el), _ => 0 } };
    let color_ptr = color_sig.as_ref().map(|s| s.borrow().as_ptr());
    let from_ptr = from_sig.as_ref().map(|s| s.borrow().as_ptr());
    let to_ptr = to_sig.as_ref().map(|s| s.borrow().as_ptr());
    let updater = move || unsafe {
        if let Some((from, to, _)) = stops {
            let a = from_ptr.and_then(|p| rgba_from_hex(&str_from_signal(p))).unwrap_or(from);
            let b = to_ptr.and_then(|p| rgba_from_hex(&str_from_signal(p))).unwrap_or(to);
            mocida::sys::UIText_SetGradient(ptr, to_color(a).into_raw(), to_color(b).into_raw(), mode);
        } else {
            let c = color_ptr.and_then(|p| rgba_from_hex(&str_from_signal(p))).unwrap_or(fallback);
            mocida::sys::UIText_SetColor(ptr, to_color(c).into_raw());
        }
    };
    for sig in [color_sig, from_sig, to_sig].into_iter().flatten() {
        let u = updater.clone();
        if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| u()) {
            ctx.reactive._subs.push(sub);
        }
    }
}

fn build_stack(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let horizontal = match el.name.as_str() {
        "HStack" => true,
        "VStack" | "ZStack" => false,
        _ => style::enum_member(el, "orientation").as_deref() == Some("horizontal"),
    };
    let layer = (el.name == "ZStack").then(|| stack_layout::layer_anchor(el));
    let orientation = if horizontal {
        StackOrientation::Horizontal
    } else {
        StackOrientation::Vertical
    };
    let mut gap = style::f32_prop(el, "gap")
        .or_else(|| style::f32_prop(el, "spacing"))
        .unwrap_or(8.0);
    if horizontal {
        if let Some(cg) = style::f32_prop(el, "columnGap") {
            gap = cg;
        }
    } else if let Some(rg) = style::f32_prop(el, "rowGap") {
        gap = rg;
    }
    if layer.is_some() {
        gap = 0.0;
    }
    // Per-side padding: `padding: N` | `[t,r,b,l]` | `paddingTop:`/`paddingX:` …
    let (pl, pt, pr, pb) = stack_layout::spacing(el, "padding", Some(&ctx.reactive))
        .unwrap_or((0.0, 0.0, 0.0, 0.0));

    let mut stack = Stack::new(orientation)?.spacing(gap);
    let wrap_on = prop_bool(el, "wrap").unwrap_or(false)
        || matches!(
            style::enum_member(el, "wrap").as_deref(),
            Some("wrap" | "true")
        );
    if wrap_on {
        stack = stack.wrap(true);
    }
    if let Some(rg) = style::f32_prop(el, "rowGap") {
        stack = stack.row_gap(rg);
    }
    if pl != 0.0 || pt != 0.0 || pr != 0.0 || pb != 0.0 {
        stack = stack.padding(pl, pt, pr, pb);
    }
    // Cross-axis alignment of children (`align: center` / `end` / `start`).
    let align = stack_layout::cross_alignment(el);
    if let Some(al) = align {
        stack = stack.align(al);
    }
    // Main-axis distribution of children (`justify: center`/`end`/`spaceBetween`).
    // `enum_member` lowercases the token, so match lowercased keywords — otherwise
    // `spaceBetween` arrives as `spacebetween` and silently falls through to start
    // (the long-standing right-pin bug in the Agents header).
    let justify = style::enum_member(el, "justify").and_then(|a| match a.as_str() {
        "center" | "middle" => Some(StackJustify::Center),
        "end" => Some(StackJustify::End),
        "spacebetween" | "between" | "space-between" => Some(StackJustify::SpaceBetween),
        "start" => Some(StackJustify::Start),
        _ => None,
    });
    if let Some(j) = justify {
        stack = stack.justify(j);
    }
    // Free layout: if any direct child positions itself absolutely (`x:`+`y:`,
    // e.g. a floating popup card anchored at the caret), render children at their
    // own x/y instead of flowing them — otherwise this stack's normal layout
    // would overwrite the child's position with the flow cursor. Mirrors the
    // for-loop's free-layout detection.
    // Look through `if`/`else` (and `for`) branches too: an overlay is authored
    // as `if open == "1" { Stack(x: …, y: …) { … } }`, so the absolutely-placed
    // node is the FIRST element of a conditional branch, not a direct child. A
    // parent that hosts such overlays (e.g. the editor root) must therefore be
    // free-layout, or the conditional wrapper gets flowed off-screen by the
    // parent's normal vertical layout and its absolute children never show.
    let child_absolute = el.children.iter().any(|n| match n {
        Node::Element(child) => {
            (find_prop(child, "x").is_some() && find_prop(child, "y").is_some())
                || matches!(
                    style::enum_member(child, "position").as_deref(),
                    Some("absolute" | "fixed")
                )
        }
        _ => false,
    });
    // Auto-detection only sees DIRECT element children, not ones nested in `if`/`for`
    // blocks. `freeLayout: true` forces it on so absolute children behind conditionals
    // (e.g. an editor background layer) are honoured. Flow children (no x:/y:) keep
    // their auto-flow cursor position either way.
    if layer.is_some() || child_absolute || prop_bool(el, "freeLayout") == Some(true) {
        stack = stack.free_layout(true);
    }
    // A non-start `align` fills the cross axis; a non-start `justify` fills the
    // main axis — so the stack is bigger than its content and has room to
    // center/distribute. Cross axis: width for a vertical stack, height for a
    // horizontal one. Main axis is the opposite. But an axis may only fill when
    // the *parent* doesn't pack along it (else a vertical stack inside a
    // horizontal one would wrongly stretch to the full width): width is free
    // unless the parent is horizontal; height is free unless the parent is
    // vertical (a block parent — root/Rectangle — leaves both free).
    // Shorthand stacks hug their contents by default. The legacy align:
    // spelling still opts into cross-axis fill, as does alignment: stretch.
    let cross_fill = layer.is_none()
        && match align {
            Some(StackAlign::Stretch) => true,
            Some(StackAlign::Center | StackAlign::End) => find_prop(el, "align").is_some(),
            _ => false,
        };
    let has_spacer = layer.is_none()
        && el.children.iter().any(|node| {
            matches!(node, Node::Element(child) if child.name == "Spacer"
                && find_prop(child, if horizontal { "width" } else { "height" }).is_none())
        })
        && !ctx.components.contains_key("Spacer");
    let main_fill = has_spacer
        || matches!(
            justify,
            Some(StackJustify::Center | StackJustify::End | StackJustify::SpaceBetween)
        );
    let width_free = ctx.parent_horizontal != Some(true);
    let height_free = ctx.parent_horizontal != Some(false);
    let fill_w = (if horizontal { main_fill } else { cross_fill }) && width_free;
    let fill_h = (if horizontal { cross_fill } else { main_fill }) && height_free;
    // Native background / border / gradient behind the items.
    if let Some((c1, c2, mode)) = gradient_stops(ctx, el) {
        if mode == 4 {
            stack = stack.background_gradient_radial(to_color(c1), to_color(c2));
        } else if mode == 5 {
            stack = stack.background_gradient(to_color(c1), to_color(c2), 5);
        } else {
            stack = stack.background_gradient(to_color(c1), to_color(c2), mode);
        }
    } else if let Some(bg) = style::fill_only(el) {
        stack = stack.background(to_color(bg));
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        stack = stack.radius(r);
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        stack = stack.border(
            to_color(bc),
            style::f32_prop(el, "borderWidth").unwrap_or(1.0),
        );
    } else if let Some(bw) = style::f32_prop(el, "borderWidth") {
        stack = stack.border(Color::rgb(0, 0, 0), bw);
    }
    // Signals declared inside this block are visible to its children.
    ctx.declare_signals(&el.children);

    // Resolve the stack's own size on each axis *before* building children when
    // it's knowable up front (an explicit `width`/`height`, or a fill driven by
    // align/justify against the available box). The children then see this box
    // as their available space, so nested fills resolve correctly.
    let explicit_w = dim_prop(ctx, el, "width");
    let explicit_h = dim_prop(ctx, el, "height");
    let self_w_known = explicit_w.or(if fill_w && ctx.avail_w > 0.0 {
        Some(ctx.avail_w)
    } else {
        None
    });
    let self_h_known = explicit_h.or(if fill_h && ctx.avail_h > 0.0 {
        Some(ctx.avail_h)
    } else {
        None
    });

    // Narrow the available box for the children to this stack's inner content
    // box (known size − padding, else inherit the parent's box − padding), and
    // tell them this stack's orientation so their own fill decisions are correct.
    let saved_avail = (ctx.avail_w, ctx.avail_h);
    let saved_orient = ctx.parent_horizontal;
    ctx.avail_w = stack_layout::inner_axis(self_w_known.unwrap_or(ctx.avail_w), pl, pr);
    ctx.avail_h = stack_layout::inner_axis(self_h_known.unwrap_or(ctx.avail_h), pt, pb);
    ctx.parent_horizontal = layer.is_none().then_some(horizontal);

    // Measure each child in isolation (fresh cursor per child), dropping the
    // trailing ROW_GAP so the box matches what mocida draws (spacing comes from
    // the stack's own `gap`).
    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    let mut count: usize = 0;

    // `dismiss: "signal"` turns this container into a dismissible popup: a full-window
    // click-catcher is inserted BEHIND the content; a press OUTSIDE the first child's
    // bounds sets the signal to "0" (closing the `if signal == "1"` that gates it).
    // Clicks on the popup's own widgets capture first (dispatch stops); clicks on the
    // popup's empty padding fall to the catcher but test inside-bounds → no close.
    let dismiss_sig =
        prop_string_value(ctx, el, "dismiss").and_then(|n| ctx.string_signal(&n).cloned());
    let card_ptr = if let Some(sig) = &dismiss_sig {
        let card_ptr = Rc::new(Cell::new(0usize));
        let cp = card_ptr.clone();
        let s = sig.clone();
        let catcher_ma = MouseArea::new()?.on(MouseAreaEvent::MouseDown, move |ev| {
            let p = cp.get() as *mut mocida::sys::UIWidget;
            if p.is_null() {
                return;
            }
            let inside = unsafe {
                let wx = (*p).x;
                let wy = (*p).y;
                let ww = if (*p).width.is_null() {
                    0.0
                } else {
                    *(*p).width
                };
                let wh = if (*p).height.is_null() {
                    0.0
                } else {
                    *(*p).height
                };
                ev.x >= wx && ev.x < wx + ww && ev.y >= wy && ev.y < wy + wh
            };
            if !inside {
                let _ = s.borrow_mut().set("0".to_string());
            }
        });
        // The popup is ALWAYS rendered (hidden via `visible`), so this full-window
        // catcher persists and would eat every editor click. Enable it only while the
        // popup is shown (signal == "1"). Safe: the catcher isn't freed on close
        // (always-rendered); on an EditorScreen rebuild the old subscription drops with
        // the old reactive before it could fire on a stale pointer.
        let catcher_ptr = catcher_ma.as_ptr();
        let truthy = |v: &str| !(v.is_empty() || v == "0" || v == "false");
        let sp = sig.borrow().as_ptr();
        unsafe {
            mocida::sys::UIMouseArea_SetEnabled(
                catcher_ptr,
                if truthy(&str_from_signal(sp)) { 1 } else { 0 },
            );
        }
        let upd = move || unsafe {
            mocida::sys::UIMouseArea_SetEnabled(
                catcher_ptr,
                if truthy(&str_from_signal(sp)) { 1 } else { 0 },
            );
        };
        if let Ok(sub) = sig.borrow_mut().subscribe(move |_| upd()) {
            ctx.reactive._subs.push(sub);
        }
        // The catcher is a click SENSOR, not an occluder. It must still receive its
        // own outside-click (to close the popup) but must NOT blanket-occlude every
        // other widget behind it. Without `propagatingEvents`, this full-window
        // MouseArea — always rendered as the LAST sibling of the editor root, so it
        // sits in front of EVERY earlier sibling — would block hover+click to ALL of
        // them whenever its popup is open. That meant a picker left open (e.g. a color
        // swatch picker) silently killed hover/click on the Settings modal, the
        // Agents/Git panels and the toolbar, because their buttons all live in earlier
        // siblings (proven: with picker_open=1 + settings_open=1, every Settings button
        // reported occAllows=0). The genuine modal dim/backdrop (a separate sized
        // Stack/Rectangle inside the popup) still occludes the editor body it overlays;
        // the catcher only needs to detect the outside click. Marking it propagating
        // makes the click/hover occluder (BranchCovers / PickHoverCursorImpl) see
        // straight through it to the real UI, while the dispatcher still delivers the
        // catcher its own MouseDown — so dismiss keeps working and nothing else gets
        // blanket-blocked. This generalizes the earlier disabled-catcher fix to the
        // ENABLED case.
        let catcher = catcher_ma
            .into_widget_sized(100000.0, 100000.0)?
            .position(0.0, 0.0)
            .propagating_events(true);
        stack.add(catcher)?;
        Some(card_ptr)
    } else {
        None
    };

    for node in &el.children {
        let mut child_layout = Layout::root();
        if let Some(mut widget) = build_node(ctx, node, &mut child_layout)? {
            // Record the first child's widget so the dismiss catcher can bounds-test it.
            if let Some(card) = &card_ptr {
                if card.get() == 0 {
                    card.set(widget.as_ptr() as usize);
                }
            }
            // A child with its own `align` positions itself on the cross axis,
            // overriding the stack's `align` for that child.
            if let Some(a) = child_self_align(node) {
                widget = widget.self_align(a);
            }
            // Outer margins push the child away from its neighbours/edges; the
            // C stack honours them (and they count toward the content size).
            let (ml, mt, mr, mb) = child_margin(node);
            if ml != 0.0 || mt != 0.0 || mr != 0.0 || mb != 0.0 {
                widget = widget.margin(ml, mt, mr, mb);
            }
            let cw = child_layout.content_width();
            let ch = child_layout.placed_height();
            if let Some(anchor) = layer {
                let (placed, dx, dy) = stack_layout::place_layer(node, widget, anchor);
                widget = placed;
                content_w = content_w.max(cw + ml + mr + dx);
                content_h = content_h.max(ch + mt + mb + dy);
            } else if horizontal {
                content_w += cw + ml + mr;
                content_h = content_h.max(ch + mt + mb);
            } else {
                content_h += ch + mt + mb;
                content_w = content_w.max(cw + ml + mr);
            }
            stack.add(widget)?;
            count += 1;
        }
    }
    ctx.avail_w = saved_avail.0;
    ctx.avail_h = saved_avail.1;
    ctx.parent_horizontal = saved_orient;

    let gaps = gap * (count.saturating_sub(1) as f32);
    let (inner_w, inner_h) = if horizontal {
        (content_w + gaps, content_h)
    } else {
        (content_w, content_h + gaps)
    };
    // A filled axis takes the available size; otherwise size to content +
    // padding (explicit width/height already folded into `self_*_known`).
    let w = self_w_known.unwrap_or((inner_w + pl + pr).max(1.0));
    let h = self_h_known.unwrap_or((inner_h + pt + pb).max(1.0));
    // Absolute placement: `x:`/`y:` override the flow position, resolved via
    // dim_prop so they can be bound vars/signals (e.g. a floating popup container
    // positioned from `ac_x`/`ac_y`), not just literals like plain `place()`.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let mut widget = stack.into_widget_sized(w, h)?.position(x, y);
    if let Some(op) = style::f32_prop(el, "opacity") {
        widget = widget.opacity(op);
    }
    Ok(finish_placed(ctx, el, widget))
}

/// `Glass(effect:, method:, radius:, tint:, tintOpacity:, blur:, …)`
/// → `mocida::Glass`.
///
/// A region-backdrop container: lays children exactly like a `Stack` but
/// paints a glass background. Native OS region effects aren't wired
/// per-widget (the window-wide backdrop is — see `app { backdrop }`);
/// the widget renders the in-app tinted approximation, which is also
/// the universal fallback.
///
/// Two equivalent ways to pick the material:
///   - `effect: "liquid"` (or `effect: "liquid-metal"` / `"vibrancy-sidebar"`
///     / `"acrylic"` / `"kde-region"`, …) — the broad picker.
///   - `method: "liquid"` selects the same portable region recipe and
///     takes precedence over `effect:` when both are present.
fn build_glass(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    // --- material + glass styling ---
    // Prefer `method:` when set (explicit liquid-glass opt-in); fall back
    // to `effect:` for the broad material picker. Both share the C-side
    // resolver so the values round-trip identically.
    let effect_token = style::enum_member(el, "method")
        .or_else(|| style::enum_member(el, "effect"))
        .unwrap_or_else(|| "auto".to_string());
    let effect = effect_token;
    let material = BackdropMaterial::from_effect(&effect);
    if material.is_window_wide() {
        eprintln!(
            "Glass: effect \"{effect}\" is a window-wide material — it belongs in \
             `app {{ backdrop: \"{effect}\" }}`, not a Glass widget. Rendering the \
             in-app fallback instead."
        );
    }

    let mut glass = Glass::new(material)?;
    if find_prop(el, "metalPreset").is_some() {
        if material == BackdropMaterial::LiquidMetal {
            let preset = style::enum_member(el, "metalPreset")
                .and_then(|name| MetalPreset::from_name(&name))
                .or_else(|| prop_string_value(ctx, el, "metalPreset").and_then(|name| MetalPreset::from_name(&name)));
            if let Some(preset) = preset {
                // Apply before tint: a customized color keeps the preset optics.
                glass = glass.metal_preset(preset);
            } else {
                eprintln!("Glass: metalPreset expects chrome, gold, gunmetal or rose; keeping the default Chrome");
            }
        } else {
            eprintln!("Glass: metalPreset is only supported with effect: liquid-metal");
        }
    }
    if prop_bool(el, "pointerLight").unwrap_or(false) {
        glass = glass.pointer_light(true);
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        glass = glass.radius(r);
    }
    // tint + tintOpacity are the two universal knobs.
    if let Some(t) = style::color_prop(el, "tint").or_else(|| style::fill_only(el)) {
        glass = glass.tint(to_color(t));
    }
    if let Some(o) = style::f32_prop(el, "tintOpacity") {
        glass = glass.tint_opacity(o);
    }
    if let Some(th) = style::enum_member(el, "thickness") {
        let thickness = match th.as_str() {
            "thin" => Some(GlassThickness::Thin),
            "thick" => Some(GlassThickness::Thick),
            "regular" | "medium" => Some(GlassThickness::Regular),
            _ => None,
        };
        if let Some(t) = thickness {
            glass = glass.thickness(t);
        }
    }
    // Effect-specific knobs (applied best-effort; the C side ignores those the
    // active material doesn't understand).
    let blur_signal = int_signal_prop(ctx, el, "blur");
    if let Some(signal) = &blur_signal {
        glass = glass.blur(signal.borrow().get().max(0) as f32);
    } else if let Some(b) = dim_prop(ctx, el, "blur") {
        glass = glass.blur(b.max(0.0));
    }
    if let Some(r) = style::f32_prop(el, "refraction") {
        glass = glass.refraction(r);
    }
    if let Some(n) = style::f32_prop(el, "noise") {
        glass = glass.noise(n);
    }
    if let Some(s) = style::enum_member(el, "state") {
        let st = match s.as_str() {
            "inactive" => Some(VibrancyState::Inactive),
            "pressed" => Some(VibrancyState::Pressed),
            "active" => Some(VibrancyState::Active),
            _ => None,
        };
        if let Some(v) = st {
            glass = glass.vibrancy_state(v);
        }
    }

    // --- layout (identical model to build_stack) ---
    let horizontal = matches!(
        style::enum_member(el, "orientation").as_deref(),
        Some("horizontal")
    );
    let gap = style::f32_prop(el, "gap").unwrap_or(8.0);
    let (pl, pt, pr, pb) = stack_layout::spacing(el, "padding", Some(&ctx.reactive))
        .unwrap_or((0.0, 0.0, 0.0, 0.0));
    glass = glass.horizontal(horizontal).spacing(gap);
    if pl != 0.0 || pt != 0.0 || pr != 0.0 || pb != 0.0 {
        glass = glass.padding(pl, pt, pr, pb);
    }

    let align = style::enum_member(el, "align").and_then(|a| match a.as_str() {
        "center" | "middle" => Some(1),
        "end" | "right" | "bottom" => Some(2),
        "start" | "left" | "top" => Some(0),
        _ => None,
    });
    if let Some(al) = align {
        glass = glass.align(al);
    }
    let justify = style::enum_member(el, "justify").and_then(|a| match a.as_str() {
        "center" | "middle" => Some(1),
        "end" => Some(2),
        "spacebetween" | "between" | "space-between" => Some(3),
        "start" => Some(0),
        _ => None,
    });
    if let Some(j) = justify {
        glass = glass.justify(j);
    }

    let child_absolute = el.children.iter().any(|n| match n {
        Node::Element(child) => find_prop(child, "x").is_some() && find_prop(child, "y").is_some(),
        _ => false,
    });
    if child_absolute {
        glass = glass.free_layout(true);
    }

    let cross_fill = matches!(align, Some(1) | Some(2));
    let main_fill = matches!(justify, Some(1) | Some(2) | Some(3));
    let width_free = ctx.parent_horizontal != Some(true);
    let height_free = ctx.parent_horizontal != Some(false);
    let fill_w = (if horizontal { main_fill } else { cross_fill }) && width_free;
    let fill_h = (if horizontal { cross_fill } else { main_fill }) && height_free;

    ctx.declare_signals(&el.children);

    let explicit_w = dim_prop(ctx, el, "width");
    let explicit_h = dim_prop(ctx, el, "height");
    let self_w_known = explicit_w.or(if fill_w && ctx.avail_w > 0.0 {
        Some(ctx.avail_w)
    } else {
        None
    });
    let self_h_known = explicit_h.or(if fill_h && ctx.avail_h > 0.0 {
        Some(ctx.avail_h)
    } else {
        None
    });

    let saved_avail = (ctx.avail_w, ctx.avail_h);
    let saved_orient = ctx.parent_horizontal;
    ctx.avail_w = stack_layout::inner_axis(self_w_known.unwrap_or(ctx.avail_w), pl, pr);
    ctx.avail_h = stack_layout::inner_axis(self_h_known.unwrap_or(ctx.avail_h), pt, pb);
    ctx.parent_horizontal = Some(horizontal);

    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    let mut count: usize = 0;
    for node in &el.children {
        let mut child_layout = Layout::root();
        if let Some(mut widget) = build_node(ctx, node, &mut child_layout)? {
            if let Some(a) = child_self_align(node) {
                widget = widget.self_align(a);
            }
            let (ml, mt, mr, mb) = child_margin(node);
            if ml != 0.0 || mt != 0.0 || mr != 0.0 || mb != 0.0 {
                widget = widget.margin(ml, mt, mr, mb);
            }
            glass.add(widget)?;
            let cw = child_layout.content_width();
            let ch = (child_layout.content_height() - layout::ROW_GAP).max(0.0);
            if horizontal {
                content_w += cw + ml + mr;
                content_h = content_h.max(ch + mt + mb);
            } else {
                content_h += ch + mt + mb;
                content_w = content_w.max(cw + ml + mr);
            }
            count += 1;
        }
    }
    ctx.avail_w = saved_avail.0;
    ctx.avail_h = saved_avail.1;
    ctx.parent_horizontal = saved_orient;

    let gaps = gap * (count.saturating_sub(1) as f32);
    let (inner_w, inner_h) = if horizontal {
        (content_w + gaps, content_h)
    } else {
        (content_w, content_h + gaps)
    };
    let w = self_w_known.unwrap_or((inner_w + pl + pr).max(1.0));
    let h = self_h_known.unwrap_or((inner_h + pt + pb).max(1.0));
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let ptr = glass.as_ptr();
    let mut widget = glass.into_widget_sized(w, h)?.position(x, y);
    if let Some(signal) = blur_signal {
        // Reactive and the widget tree have independent owners. Keep a unique
        // identity token on both sides: a retired hook must not match even
        // before it is flushed or if the allocator reuses the widget address.
        unsafe extern "C" fn release_token(data: *mut std::ffi::c_void) {
            // SAFETY: C receives exactly one Rc::into_raw reference below.
            unsafe { drop(Rc::from_raw(data.cast::<u8>())) };
        }
        let token = Rc::new(0u8);
        let raw = Rc::into_raw(Rc::clone(&token));
        // SAFETY: widget owns ptr now; its C hook releases the shared token.
        unsafe {
            mocida::sys::UIWidget_AttachOwned(ptr.cast(), raw.cast_mut().cast(), Some(release_token));
        }
        let sub = signal.borrow_mut().subscribe(move |v| {
            // SAFETY: lookup never reads ptr and both calls run on the UI
            // thread. No widget can retire between the lookup and setter.
            unsafe {
                if mocida::sys::UIWidget_HasOwned(ptr.cast(), Rc::as_ptr(&token).cast()) != 0 {
                    mocida::sys::UIGlass_SetBlur(ptr, v.get().max(0) as f32);
                }
            }
        })?;
        ctx.reactive._subs.push(sub);
    }
    if let Some(op) = style::f32_prop(el, "opacity") {
        widget = widget.opacity(op);
    }
    Ok(finish_placed(ctx, el, widget))
}

/// `Text(label, size:, color:)` → `mocida::Text`. When the label interpolates
/// signals (`${count}`), subscribe the widget so it re-renders on change.
fn build_text(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let theme = mocida::Theme::global();
    let size = stack_layout::authored_font_size(el).unwrap_or(theme.font_size_medium);
    let color = color_eval(ctx, el, "color")
        .map(to_color)
        .unwrap_or(theme.on_surface);

    // Names this text reads that are live signals (int OR string) → reactive.
    let reads: Vec<String> = el
        .positional
        .as_ref()
        .map(names_read)
        .unwrap_or_default()
        .into_iter()
        .filter(|n| ctx.signal(n).is_some() || ctx.string_signal(n).is_some())
        .collect();

    // `format: "HH:MM:SS"` / `format: "time"` — treat an int signal positional as
    // seconds-since-midnight and render a live clock string.
    let time_format = style::enum_member(el, "format")
        .or_else(|| prop_string_value(ctx, el, "format"))
        .map(|s| s.to_ascii_lowercase())
        .filter(|s| s == "hh:mm:ss" || s == "time" || s == "clock");

    let label = if time_format.is_some() {
        if let Some(name) = reads.first() {
            if let Some(sig) = ctx.signal(name) {
                format_hhmmss(sig.borrow().get())
            } else {
                el.positional
                    .as_ref()
                    .map(|e| render_text_expr(e, ctx))
                    .unwrap_or_default()
            }
        } else {
            el.positional
                .as_ref()
                .map(|e| render_text_expr(e, ctx))
                .unwrap_or_default()
        }
    } else {
        el.positional
            .as_ref()
            .map(|e| render_text_expr(e, ctx))
            .unwrap_or_default()
    };

    let single_line = !label.contains(['\n', '\r']) && find_prop(el, "wrap").is_none();

    // `visibleChars:` / `typewriter:` — show only the first N unicode scalars
    // (typewriter / reveal). Prefer a bound int signal so ticks update the
    // label in place without a structural rebuild. Layout still sizes against
    // the FULL string so the box doesn't jump as characters appear.
    let visible_chars_sig = int_signal_prop(ctx, el, "visibleChars")
        .or_else(|| int_signal_prop(ctx, el, "typewriter"));
    let visible_chars_n = dim_prop(ctx, el, "visibleChars")
        .or_else(|| dim_prop(ctx, el, "typewriter"))
        .map(|v| v.max(0.0) as usize);
    let full_label = label;
    let label = {
        // Prefer the live signal so a coinciding dim snapshot can't freeze the
        // typewriter at a stale N (or skip binding entirely).
        let n = visible_chars_sig
            .as_ref()
            .map(|s| s.borrow().get().max(0) as usize)
            .or(visible_chars_n);
        match n {
            Some(n) => full_label.chars().take(n).collect::<String>(),
            None => full_label.clone(),
        }
    };

    // Size from the *current* text; mocida re-measures on update. The label
    // may contain explicit line breaks (`\n`, already unescaped by the
    // parser) — size against the WIDEST line for width and the line COUNT
    // for height, so a multi-line Text reserves the right box (otherwise it
    // would claim one line's height and overflow into the next item).
    // An explicit `width:` bounds the line; with `wrap:` set, a line wider
    // than that box wraps, adding to the height estimate.
    //
    // CRITICAL: C-side render uses `lineH = fontSize * lineHeight` (default
    // 1.25 when unset). Layout MUST use the same multiplier, or wrapped /
    // multi-line Text paints taller than its widget box and overlaps the
    // next sibling — exactly the docs "text inside text" bug.
    let line_mul = style::f32_prop(el, "lineHeight")
        .filter(|v| *v > 0.0)
        .unwrap_or(1.25);
    let letter_sp = style::f32_prop(el, "letterSpacing").unwrap_or(0.0).max(0.0);
    // Prefer full_label for box size when typewriter is active (stable layout).
    let size_src = if visible_chars_sig.is_some() || visible_chars_n.is_some() {
        &full_label
    } else {
        &label
    };
    let widest_line = size_src
        .lines()
        .map(|ln| text_width(el, ln, size) + letter_sp * ln.chars().count().saturating_sub(1) as f32)
        .fold(0.0_f32, f32::max);
    let natural_w = if widest_line > 0.0 {
        widest_line
    } else {
        text_width(el, size_src, size)
    };
    let wrap_mode = style::enum_member(el, "wrap").and_then(|s| wrap_from(&s));
    let w = dim_prop(ctx, el, "width").unwrap_or(natural_w);
    let line_h = (size * line_mul).ceil();
    let h = dim_prop(ctx, el, "height").unwrap_or_else(|| {
        if single_line && find_prop(el, "lineHeight").is_none() {
            return stack_layout::default_text_line(size).max(line_h);
        }
        let lines = match wrap_mode {
            Some(WrapMode::Word) if w > 0.0 => {
                estimate_wrapped_lines(el, size_src, size, w, letter_sp, false)
            }
            Some(WrapMode::Char) if w > 0.0 => {
                estimate_wrapped_lines(el, size_src, size, w, letter_sp, true)
            }
            _ => size_src.lines().count().max(1) as f32,
        };
        (line_h * lines).max(line_h)
    });
    let mut text = Text::new(&label, size)?.color(color);
    // Glyph gradient: `gradientFrom:`/`gradientTo:` (+ top/bottom aliases).
    // `gradientDir` supports vertical, horizontal and both diagonals.
    if let Some((c1, c2, mode)) = gradient_stops(ctx, el) {
        let mode = if prop_bool(el, "gradientHorizontal").unwrap_or(false) { 1 } else { mode };
        text = text.gradient_mode(to_color(c1), to_color(c2), if mode <= 3 { mode } else { 0 });
    }
    // Typography: weight / fontStyle / font family.
    text = apply_text_font(text, el)?;
    if let Some(sh) = shadow_spec_from_prop(el, "textShadow")
        .or_else(|| shadow_spec_from_prop(el, "shadow"))
    {
        text = text.shadow(to_shadow(sh));
    }
    if let Some(width) = style::f32_prop(el, "textStrokeWidth")
        .or_else(|| style::f32_prop(el, "strokeWidth"))
    {
        let stroke_color = color_eval(ctx, el, "textStrokeColor")
            .or_else(|| color_eval(ctx, el, "strokeColor"))
            .unwrap_or(Rgba { r: 0, g: 0, b: 0, a: 255 });
        text = text.stroke(to_color(stroke_color), width);
    }
    // Alignment + wrapping within the widget bounds.
    if let Some(a) = style::enum_member(el, "align")
        .or_else(|| style::enum_member(el, "hAlign"))
        .and_then(|s| text_h_align(&s))
    {
        text = text.h_align(a);
    }
    if let Some(a) = style::enum_member(el, "vAlign").and_then(|s| text_v_align(&s)) {
        text = text.v_align(a);
    } else if single_line || ctx.parent_horizontal == Some(true) {
        text = text.v_align(mocida::text::TextVAlign::Center);
    }
    if let Some(wm) = style::enum_member(el, "wrap").and_then(|s| wrap_from(&s)) {
        // `wrap_to_bounds` makes the wrap width follow the widget's own `width:`
        // box; without it mocida wraps at `wrapWidth` (0 by default = no wrap),
        // so a `wrap: word` text wouldn't actually break at the width given.
        text = text.wrap_mode(wm).wrap_to_bounds(true);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        text = text.cursor(cursor_from(&c));
    }
    if let Some((l, t, r, b)) = stack_layout::spacing(el, "padding", Some(&ctx.reactive)) {
        text = text.padding(l, t, r, b);
    }
    if let Some((l, t, r, b)) = stack_layout::spacing(el, "margin", Some(&ctx.reactive)) {
        text = text.margins(l, t, r, b);
    }
    let text_ptr = text.as_ptr();
    // `place` only honors literal x/y. HUD text uses `y: Window.height - 56`.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let widget = text.into_widget_sized(w, h)?.position(x, y);
    subscribe_reactive_text_color(ctx, el, text_ptr);

    if !reads.is_empty() {
        // Snapshot what we need to recompute the label inside the subscription:
        // the positional expr + each dependency signal's *raw pointer* (name +
        // `*mut UISignal`). We read values through the raw pointer, NOT by
        // re-borrowing the `Rc<RefCell<Signal>>` — the subscription fires
        // *synchronously inside* a button handler's `borrow_mut().set(...)`, so
        // re-borrowing would panic with "already mutably borrowed". The signal
        // value is already updated in C by the time the subscription runs, and
        // the owning Rc keeps the pointer alive (it lives in `Reactive`).
        let tmpl_expr = el.positional.clone();
        let env = ctx.env.clone();
        // Raw `*mut UISignal` of each dependency, split by value kind so the
        // updater reads int via `UISignal_GetInt` and string via
        // `UISignal_GetString` (the re-entrancy-safe path — never re-borrows the
        // RefCell, which the synchronous subscription would deadlock).
        let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
            .iter()
            .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
            .collect();
        let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
            .iter()
            .filter_map(|n| {
                ctx.string_signal(n)
                    .map(|s| (n.clone(), s.borrow().as_ptr()))
            })
            .collect();
        let vis_ptr = visible_chars_sig
            .as_ref()
            .map(|s| s.borrow().as_ptr());

        // The updater reads current values via raw ptr, re-renders, sets text.
        let use_time = time_format.is_some();
        let updater = move || {
            let mut live = env.clone();
            for (name, ptr) in &int_ptrs {
                // SAFETY: `*ptr` is a live UISignal owned by a signal kept in
                // `Reactive` (outlives these subscriptions). UI loop is single-
                // threaded. We only read — no aliasing with the writer's &mut.
                let val = unsafe { mocida::sys::UISignal_GetInt(*ptr) };
                live.vars.insert(name.clone(), val.to_string());
            }
            for (name, ptr) in &str_ptrs {
                let val = unsafe { str_from_signal(*ptr) };
                live.vars.insert(name.clone(), val);
            }
            let mut s = if use_time {
                if let Some((_, ptr)) = int_ptrs.first() {
                    let val = unsafe { mocida::sys::UISignal_GetInt(*ptr) };
                    format_hhmmss(val)
                } else if let Some(e) = &tmpl_expr {
                    render_text_expr_env(e, &live)
                } else {
                    String::new()
                }
            } else if let Some(e) = &tmpl_expr {
                render_text_expr_env(e, &live)
            } else {
                String::new()
            };
            if let Some(vp) = vis_ptr {
                let n = unsafe { mocida::sys::UISignal_GetInt(vp) }.max(0) as usize;
                s = s.chars().take(n).collect();
            }
            // SAFETY: text_ptr points at a live UIText owned by the widget
            // tree, which outlives these subscriptions. Single-threaded.
            let _ = unsafe { by_ptr::set_text(text_ptr, &s) };
        };

        // Subscribe to every dependency signal (int + string). The `borrow_mut()`
        // here is at build time (no handler running), so it can't conflict.
        let mut new_subs = Vec::new();
        for n in &reads {
            let updater = updater.clone();
            if let Some(sig) = ctx.signal(n) {
                if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                    new_subs.push(sub);
                }
            } else if let Some(sig) = ctx.string_signal(n) {
                if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                    new_subs.push(sub);
                }
            }
        }
        if let Some(sig) = &visible_chars_sig {
            let updater = updater.clone();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                new_subs.push(sub);
            }
        }
        ctx.reactive._subs.extend(new_subs);
    } else if let Some(sig) = &visible_chars_sig {
        // Static label + live visibleChars (typewriter) — no ${} deps.
        let full = std::rc::Rc::new(full_label.clone());
        let vis_ptr = sig.borrow().as_ptr();
        {
            let full = full.clone();
            let n = unsafe { mocida::sys::UISignal_GetInt(vis_ptr) }.max(0) as usize;
            let s: String = full.chars().take(n).collect();
            let _ = unsafe { by_ptr::set_text(text_ptr, &s) };
        }
        if let Ok(sub) = sig.borrow_mut().subscribe(move |_| {
            let n = unsafe { mocida::sys::UISignal_GetInt(vis_ptr) }.max(0) as usize;
            let s: String = full.chars().take(n).collect();
            let _ = unsafe { by_ptr::set_text(text_ptr, &s) };
        }) {
            ctx.reactive._subs.push(sub);
        }
    }

    Ok(finish_placed(ctx, el, widget))
}

/// Resolve a Link `to`/`href` into an optional in-app docs topic + the URL to
/// hand to [`mocida::app::open_url`] (web hash rewrite / system browser).
fn resolve_link_href(raw: &str) -> (Option<String>, String) {
    let s = raw.trim();
    if s.is_empty() {
        return (None, String::new());
    }
    let lower = s.to_ascii_lowercase();
    if lower.starts_with("http://")
        || lower.starts_with("https://")
        || lower.starts_with("mailto:")
        || lower.starts_with("tel:")
    {
        return (None, s.to_string());
    }
    if let Some(rest) = s.strip_prefix("docs:") {
        let topic = rest.trim().trim_start_matches('/').to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if let Some(rest) = s.strip_prefix("mocidad://guide/") {
        let topic = rest.trim().trim_end_matches('/').to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if let Some(rest) = s.strip_prefix("mocidad://api/") {
        // API resources land on the packages / engine-api docs surface.
        let topic = match rest.trim() {
            "blocks" => "packages".to_string(),
            other => other.to_string(),
        };
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if let Some(rest) = s.strip_prefix("mocidad://") {
        let topic = rest.trim().trim_end_matches('/').to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if let Some(rest) = s.strip_prefix("#/docs/") {
        let topic = rest.trim().to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if let Some(rest) = s.strip_prefix("#docs/") {
        let topic = rest.trim().to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if let Some(rest) = s.strip_prefix("/docs/") {
        let topic = rest.trim().to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    if s.starts_with('#') {
        let topic = s.trim_start_matches('#').trim_start_matches('/').to_string();
        return (Some(topic.clone()), format!("docs:{topic}"));
    }
    // Bare topic id (install, api-ctx, …) — treat as internal docs link.
    if !s.contains("://") && !s.contains('.') {
        return (Some(s.to_string()), format!("docs:{s}"));
    }
    (None, s.to_string())
}

/// `Link("Install", to: "docs:install")` / `Link("https://…")` /
/// `Link("MCP guide", href: "mocidad://guide/mcp")`.
///
/// Chrome-less underlined button that looks like link text. On click:
/// 1. Internal `docs:` / `mocidad://` / `#/docs/…` → sets `docs_topic` (+
///    `page = "docs"`, closes `docs_nav`) when those signals exist.
/// 2. Always calls [`mocida::app::open_url`] so web gets a hash deep-link and
///    http(s) opens in the system / browser tab.
fn build_link(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let label = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .unwrap_or_default();
    let href = prop_string_value(ctx, el, "to")
        .or_else(|| prop_string_value(ctx, el, "href"))
        .or_else(|| prop_string_value(ctx, el, "url"))
        .unwrap_or_else(|| label.clone());
    let size = style::f32_prop(el, "size")
        .or_else(|| style::f32_prop(el, "fontSize"))
        .unwrap_or(15.0);
    let link_color = color_eval(ctx, el, "color")
        .or_else(|| style::color_prop(el, "textColor"))
        .unwrap_or(Rgba {
            r: 0x7e,
            g: 0xb6,
            b: 0xff,
            a: 0xff,
        });

    let natural_w = text_width(el, &label, size) + 4.0;
    let (_fw, line_h) = text_extent(&label, size);
    let w = dim_prop(ctx, el, "width").unwrap_or(natural_w.max(24.0));
    let h = dim_prop(ctx, el, "height").unwrap_or((line_h + 4.0).max(20.0));

    let mut button = Button::new(&label, size)?;
    // Transparent fill — reads as text, not a chrome button.
    let clear = Color::rgba(0, 0, 0, 0.0);
    button = button.colors(clear, to_color(link_color));
    button = button.border_width(0.0).radius(0.0);
    button = button.cursor(Cursor::Pointer);
    button = button.text_align(1); // left
    button = button.text_inset(0.0);
    let mut bits = style::font_style_bits(el);
    if bits == 0 {
        bits = FontStyle::UNDERLINE.bits();
    }
    button = button.font_style(FontStyle::from_bits(bits));
    if let Some(fam) = style::font_family(el) {
        if let Some(path) = mocida::text::get_font(&fam) {
            button = button.font_family(&path)?;
        }
    }

    let (topic, open) = resolve_link_href(&href);
    let docs_topic = ctx.string_signal("docs_topic").cloned();
    let page = ctx.string_signal("page").cloned();
    // Prefer bool/int `docs_nav` (signal(false)); fall back to legacy string "0"/"1".
    let docs_nav_i = ctx.signal("docs_nav").cloned();
    let docs_nav_s = ctx.string_signal("docs_nav").cloned();
    let mut user_click = handler_apply_closure(ctx, el, "onClick");
    button = button.on_click(move |_btn| {
        if let Some(ref t) = topic {
            if let Some(ref sig) = docs_topic {
                let _ = sig.borrow_mut().set(t.clone());
            }
            if let Some(ref sig) = page {
                let _ = sig.borrow_mut().set("docs".to_string());
            }
            if let Some(ref sig) = docs_nav_i {
                let _ = sig.borrow_mut().set(0);
            } else if let Some(ref sig) = docs_nav_s {
                let _ = sig.borrow_mut().set("0".to_string());
            }
        }
        if !open.is_empty() {
            mocida::app::open_url(&open);
        }
        if let Some(ref mut f) = user_click {
            f();
        }
    });

    let (x, y) = place(el, layout, w, h);
    let widget = button.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `Button(label, onClick:, ...)` → a real styled `mocida::Button`. Honors the
/// common styling props: `size`, `radius`, `borderWidth`, `cursor`, the
/// `background`/`bg`/`colors` fill + `textColor`, and `anchor:`. If the handler
/// is a recognised action over a signal, wires the click to mutate it.
fn build_button(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let label = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .unwrap_or_else(|| "Button".to_string());
    let size = stack_layout::authored_font_size(el)
        .unwrap_or(mocida::sys::UI_APPEARANCE_BUTTON_SIZE.0 as f32);

    let mut button = Button::new(&label, size)?;
    let theme = mocida::Theme::global();
    let authored_bg = style::background(el).map(to_color);
    let authored_text = style::color_prop(el, "textColor").map(to_color);
    let text_col = authored_text.unwrap_or_else(|| match authored_bg {
        Some(bg) if bg.a >= 0.7 => mocida::Theme::for_background(bg).on_surface,
        Some(_) => theme.on_surface,
        None => theme.on_primary,
    });
    if authored_bg.is_some() || authored_text.is_some() {
        button = button.colors(authored_bg.unwrap_or(theme.primary), text_col);
    }
    // `hoverBackground:` overrides the derived hover/pressed fills (otherwise a
    // 15% white blend of `background`), e.g. a flat menu item that only lights
    // up under the pointer.
    if let Some(hv) = style::color_prop(el, "hoverBackground") {
        let st = mocida::button::ButtonStyle {
            background: to_color(hv),
            border: mocida::Color::TRANSPARENT,
            text: text_col,
        };
        button = button
            .state_style(mocida::button::ButtonState::Hover, st)
            .state_style(mocida::button::ButtonState::Pressed, st);
    }

    if let Some(radius) = style::f32_prop(el, "radius") {
        button = button.radius(radius);
    }
    if let Some(bw) = style::f32_prop(el, "borderWidth") {
        button = button.border_width(bw);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        button = button.cursor(cursor_from(&c));
    }
    // `textAlign: left | center | right` aligns the label inside the button
    // (default center). Useful for list/tree rows that should read left-aligned.
    if let Some(a) = style::enum_member(el, "textAlign") {
        let align = match a.as_str() {
            "left" | "start" => 1,
            "right" | "end" => 2,
            _ => 0,
        };
        button = button.text_align(align);
    }
    // Label typography: weight / fontStyle / font family.
    let bits = style::font_style_bits(el);
    if bits != 0 {
        button = button.font_style(FontStyle::from_bits(bits));
    }
    if let Some(fam) = style::font_family(el) {
        if let Some(path) = mocida::text::get_font(&fam) {
            button = button.font_family(&path)?;
        }
    }
    if let Some(sh) = style::shadow(el) {
        button = button.shadow(to_shadow(sh));
    }
    // `enabled:` accepts a literal OR an expression resolved against live state
    // (`enabled: has_cargo && source_dir != ""`) — so the button greys out until
    // the prerequisites are met. Absent → enabled.
    if eval_bool_prop(ctx, el, "enabled") == Some(false) {
        button = button.enabled(false);
    }

    // Optional `clickSound:` / `clickVolume:` — one-shot WAV on every press.
    // Cached in CLICK_SFX (thread-local) so a click that rebuilds the tree
    // does not Drop the Sound mid-play. Lazy-load on first click for MEMFS.
    let click_gain = style::f32_prop(el, "clickVolume")
        .or_else(|| style::f32_prop(el, "clickGain"))
        .unwrap_or(0.55);
    let click_path = prop_string_value(ctx, el, "clickSound")
        .or_else(|| prop_string_value(ctx, el, "sound"))
        .filter(|s| !s.is_empty());
    let click_slot: Option<Rc<RefCell<(Option<Sound>, String, f32)>>> =
        click_path.map(|path| {
            CLICK_SFX.with(|cache| {
                let mut map = cache.borrow_mut();
                if let Some(existing) = map.get(&path) {
                    let mut g = existing.borrow_mut();
                    g.2 = click_gain;
                    if let Some(s) = g.0.as_mut() {
                        s.set_gain(click_gain);
                    }
                    return existing.clone();
                }
                /* Cap process-lifetime click cache: drop entries only held by
                   the map (strong_count==1) so mid-play rebuilds stay safe. */
                const CLICK_SFX_MAX: usize = 24;
                if map.len() >= CLICK_SFX_MAX {
                    let stale: Vec<String> = map
                        .iter()
                        .filter(|(_, slot)| Rc::strong_count(slot) == 1)
                        .map(|(k, _)| k.clone())
                        .take(map.len() + 1 - CLICK_SFX_MAX)
                        .collect();
                    for k in stale {
                        map.remove(&k);
                    }
                }
                let initial = match Sound::load_wav(&path) {
                    Ok(mut s) => {
                        s.set_gain(click_gain);
                        Some(s)
                    }
                    Err(_) => None,
                };
                let slot = Rc::new(RefCell::new((initial, path.clone(), click_gain)));
                map.insert(path, slot.clone());
                slot
            })
        });
    if let Some(s) = click_slot.clone() {
        // Also pin on the current Reactive so Drop order stays predictable.
        ctx.reactive._click_slots.push(s);
    }

    // Prefer the full-block interpreter so `onClick: { if x == 1 { … } }` works
    // (flat HandlerAction parse silently drops `if` — broke VN choice buttons).
    // Fall back to flat apply; then consume call-site `pending_click` from
    // custom components (`GameBtn("OK", onClick: { … })`).
    let pending = if find_prop(el, "onClick").is_none() {
        ctx.pending_click.take()
    } else {
        None
    };
    let click_handler = handler_block_closure(ctx, el, "onClick")
        .or_else(|| handler_apply_closure(ctx, el, "onClick"))
        .or_else(|| pending.as_ref().and_then(|h| handler_block_from(ctx, h)))
        .or_else(|| pending.as_ref().and_then(|h| handler_apply_from(ctx, h)));
    if click_handler.is_some() || click_slot.is_some() {
        let mut f = click_handler;
        let snd = click_slot;
        button = button.on_click(move |_| {
            if let Some(slot) = &snd {
                let mut g = slot.borrow_mut();
                if g.0.is_none() {
                    if let Ok(mut s) = Sound::load_wav(&g.1) {
                        s.set_gain(g.2);
                        g.0 = Some(s);
                    }
                }
                if let Some(s) = g.0.as_mut() {
                    s.play();
                }
            }
            if let Some(cb) = &mut f {
                cb();
            }
        });
    }

    // Auto-size to the label (with comfortable padding) unless an explicit
    // `width:`/`height:` is given — those win so a button can be sized exactly.
    let (tw, th) = text_extent(&label, size);
    let bw = dim_prop(ctx, el, "width").unwrap_or((tw + 24.0).max(48.0));
    let bh = dim_prop(ctx, el, "height").unwrap_or_else(|| {
        let minimum = mocida::sys::UI_APPEARANCE_BUTTON_HEIGHT.0 as f32;
        if label.contains(['\n', '\r']) {
            (th + 12.0).max(minimum)
        } else {
            stack_layout::default_control_line(size, minimum)
        }
    });
    let (mut x, mut y) = place(el, layout, bw, bh);
    // `place` only honors *literal* x/y; resolve a bound/aux-var x/y (e.g. a
    // free-layout overlay positioned from signals, like the autocomplete popup)
    // via dim_prop, matching build_rectangle.
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let widget = button.into_widget_sized(bw, bh)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `TextField` / `Input` — single-line text input, full style surface. Honors
/// `value:`/`text:` (initial, resolved through the env), `placeholder:`,
/// `background`/`bg`, `textColor`/`color`, `placeholderColor`, `caretColor`,
/// `selectionColor`, `borderColor`/`borderColorFocused`/`borderWidth` (or the
/// combined border), `radius`, `padding`, `size`/`fontSize`, `weight`/
/// `fontStyle`, `font`/`fontFamily`, `password`, `maxLength`, `caretBlink`,
/// `placeholderAnimated`, `cursor`, `width`/`height`, `anchor`.
/// Use `onChange` to update a bound signal when the user edits the field.
fn build_textfield(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let initial = prop_string_value(ctx, el, "value")
        .or_else(|| prop_string_value(ctx, el, "text"))
        .unwrap_or_default();
    let size = stack_layout::authored_font_size(el)
        .unwrap_or(mocida::Theme::global().font_size_medium);
    let mut tf = TextField::new(&initial, size)?;
    if let Some(ph) = prop_string_value(ctx, el, "placeholder") {
        tf = tf.placeholder(&ph)?;
    }
    if let Some(radius) = style::f32_prop(el, "radius") {
        tf = tf.radius(radius);
    }

    // Colors: fill (background/bg), text (textColor/color), and accents.
    if let Some(bg) = style::fill_only(el) {
        tf = tf.bg_color(to_color(bg));
    }
    if let Some(c) = style::color_prop(el, "textColor").or_else(|| style::color_prop(el, "color")) {
        tf = tf.text_color(to_color(c));
    }
    if let Some(c) = style::color_prop(el, "placeholderColor") {
        tf = tf.placeholder_color(to_color(c));
    }
    if let Some(c) = style::color_prop(el, "caretColor") {
        tf = tf.caret_color(to_color(c));
    }
    if let Some(c) = style::color_prop(el, "selectionColor") {
        tf = tf.selection_color(to_color(c));
    }

    // Border: granular normal / focused / width.
    if let Some(c) = style::color_prop(el, "borderColor") {
        tf = tf.border_color(to_color(c));
    }
    if let Some(c) = style::color_prop(el, "borderColorFocused")
        .or_else(|| style::color_prop(el, "focusBorderColor"))
    {
        tf = tf.border_color_focused(to_color(c));
    }
    if let Some(bw) = style::f32_prop(el, "borderWidth") {
        tf = tf.border_width(bw);
    }

    if let Some((l, t, _r, _b)) = stack_layout::spacing(el, "padding", Some(&ctx.reactive)) {
        tf = tf.padding(l, t);
    }

    // Typography.
    let bits = style::font_style_bits(el);
    if bits != 0 {
        tf = tf.font_style(FontStyle::from_bits(bits));
    }
    if let Some(fam) = style::font_family(el) {
        if let Some(path) = mocida::text::get_font(&fam) {
            tf = tf.font_family(&path)?;
        }
    }

    // Behavior.
    if prop_bool(el, "password").unwrap_or(false) {
        tf = tf.password(true);
    }
    if let Some(ml) = style::f32_prop(el, "maxLength") {
        tf = tf.max_length(ml as i32);
    }
    if let Some(ms) =
        style::f32_prop(el, "caretBlink").or_else(|| style::f32_prop(el, "caretBlinkRate"))
    {
        tf = tf.caret_blink_rate(ms as i32);
    }
    if prop_bool(el, "placeholderAnimated").unwrap_or(false) {
        tf = tf.placeholder_animated(true);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        tf = tf.cursor(cursor_from(&c));
    }
    // `autofocus: true` — grab keyboard focus as soon as the field is built
    // (command palette, new-file inline rename, etc.).
    if prop_bool(el, "autofocus").unwrap_or(false)
        || prop_bool(el, "autoFocus").unwrap_or(false)
    {
        tf = tf.focus(true);
    }

    // Two-way binding: `onChange: { |v| name = v }` writes the field's text into
    // the bound string signal on every edit (so `${name}` elsewhere updates).
    if let Some(PropValue::Handler(h)) = find_prop(el, "onChange").map(|p| &p.value) {
        let two_way = parse_str_actions(h).into_iter().find_map(|a| match a {
            StrAction::TwoWay { name } => Some(name),
            _ => None,
        });
        if let Some(name) = two_way {
            if let Some(sig) = ctx.string_signal(&name).cloned() {
                tf = tf.on_change(move |s| {
                    // `try_borrow_mut`: a programmatic `set_text` (from the
                    // reactive-display subscription below, fired while another
                    // handler holds this signal's `borrow_mut`) re-enters here —
                    // skip then, so we don't panic with "already borrowed".
                    if let Ok(mut g) = sig.try_borrow_mut() {
                        let _ = g.set(s.to_string());
                    }
                });
            }
        }
    }

    // Enter in the field fires `onSubmit` (e.g. create the typed file) — runs
    // the same increment/assign actions a Button `onClick` would.
    if let Some(mut f) = handler_apply_closure(ctx, el, "onSubmit") {
        tf = tf.on_submit(move |_| f());
    }

    // Reactive display: when the bound `value:` string signal changes
    // EXTERNALLY (e.g. a radio sets `install_dir = default_glob`), push the new
    // value into the field. Guarded by a text compare so the field's own
    // onChange (the user typing) doesn't reset the caret. Reads via raw ptr
    // (re-entrancy-safe — the radio's `set` fires this synchronously).
    let value_name: Option<String> = find_prop(el, "value")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.string_signal(n).is_some());
    let tf_ptr = tf.as_ptr();
    if id_name(el).as_deref() == Some("palette-search") {
        PALETTE_SEARCH.with(|c| c.set(tf_ptr as usize));
    }
    if let Some(name) = &value_name {
        if let Some(sig) = ctx.reactive.strings.get(name) {
            let sptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| {
                let want = unsafe { str_from_signal(sptr) };
                let cur = unsafe {
                    let p = mocida::sys::UITextField_GetText(tf_ptr);
                    if p.is_null() {
                        String::new()
                    } else {
                        std::ffi::CStr::from_ptr(p).to_string_lossy().into_owned()
                    }
                };
                if cur != want {
                    if let Ok(c) = std::ffi::CString::new(want) {
                        unsafe { mocida::sys::UITextField_SetText(tf_ptr, c.as_ptr()) };
                    }
                }
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(240.0);
    let h = dim_prop(ctx, el, "height").unwrap_or_else(|| {
        stack_layout::default_control_line(size, mocida::sys::UI_APPEARANCE_TEXTFIELD_HEIGHT.0 as f32)
    });
    let (x, y) = place(el, layout, w, h);
    let widget = tf.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

thread_local! {
    /// Raw pointer to the most-recently-built `UITextArea`. A host that needs
    /// caret access (e.g. Mocidad's autocomplete) reads it via
    /// [`editor_textarea_ptr`]. It stays valid until the next structural rebuild
    /// replaces the widget. A successful build without a TextArea clears it.
    /// Mocidad has one TextArea, the code editor.
    static EDITOR_TA: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };

    /// Raw pointer to the most-recently-built `Rectangle` carrying `id: "game-host"`.
    /// Mocidad's Play mode reads this via [`game_host_ptr`] to inject the live
    /// `main.mui` game tree into the Game tab's canvas with `UIRectangle_AddChild`.
    /// Reset to 0 on every rebuild that does NOT build the host, so the host can
    /// tell when the canvas was recreated and re-inject.
    static GAME_HOST: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };

    /// Tools palette search `Input(id: "palette-search")`. Cleared when a rebuild
    /// does not include the palette so the host can tell the field is gone.
    static PALETTE_SEARCH: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// Most-recently-built Tools palette search field (`id: "palette-search"`).
pub fn palette_search_ptr() -> *mut mocida::sys::UITextField {
    PALETTE_SEARCH.with(|c| c.get() as *mut mocida::sys::UITextField)
}

/// The most-recently-built `UITextArea` (null until one is built). Hosts that
/// drive caret-relative UI (autocomplete popups, programmatic edits) use it with
/// the `UITextArea_GetCaretByte` / `_InsertText` / `_GetCaretScreenPos` C API.
pub fn editor_textarea_ptr() -> *mut mocida::sys::UITextArea {
    EDITOR_TA.with(|c| c.get() as *mut mocida::sys::UITextArea)
}

/// The most-recently-built `Rectangle` marked `id: "game-host"` (null until one
/// is built). Mocidad injects the running `main.mui` tree here while playing.
/// The pointer is refreshed on every build: it is set when a `game-host` rect is
/// built and cleared (0) otherwise, so a changed value means "canvas recreated".
pub fn game_host_ptr() -> *mut mocida::sys::UIRectangle {
    GAME_HOST.with(|c| c.get() as *mut mocida::sys::UIRectangle)
}

/// `TextArea` — multi-line editable input (Enter inserts a newline). Uses the
/// dedicated `UITextArea` widget (NOT a stretched `TextField`). Honors
/// `value:`/`text:`, `placeholder:`, `background`/`bg`, `textColor`/`color`,
/// `borderColor`/`borderWidth`, `radius`, `padding`, `lineSpacing`, `wrap`,
/// `size`/`fontSize`, `font`/`fontFamily`, `maxLength`, `cursor`,
/// `width`/`height`, `anchor`.
fn build_textarea(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let initial = prop_string_value(ctx, el, "value")
        .or_else(|| prop_string_value(ctx, el, "text"))
        .unwrap_or_default();
    // `size`/`fontSize` may be a literal (`size: 13`) OR a signal ident
    // (`size: editor_font`) — `dim_prop` resolves both (a signal yields its
    // current value), so the area opens at the live, seeded font size and a
    // rebuild preserves the zoom level.
    let size = dim_prop(ctx, el, "size")
        .or_else(|| dim_prop(ctx, el, "fontSize"))
        .unwrap_or(16.0);
    let mut ta = TextArea::new(&initial, size)?;
    if let Some(ph) = prop_string_value(ctx, el, "placeholder") {
        ta = ta.placeholder(&ph)?;
    }
    ta = ta.radius(style::f32_prop(el, "radius").unwrap_or(8.0));
    if let Some(bg) = style::fill_only(el) {
        ta = ta.bg_color(to_color(bg));
    }
    if let Some(c) = style::color_prop(el, "textColor").or_else(|| style::color_prop(el, "color")) {
        ta = ta.text_color(to_color(c));
    }
    // `selectionColor` (honours alpha) — a translucent highlight keeps glyphs
    // readable instead of the opaque default washing the text out.
    if let Some(c) = style::color_prop(el, "selectionColor") {
        ta = ta.selection_color(to_color(c));
    }
    // TextArea's border takes (normal, focused, width) together; synthesize from
    // whichever of borderColor/borderWidth was given.
    let border_c = style::color_prop(el, "borderColor").map(to_color);
    let border_w = style::f32_prop(el, "borderWidth");
    if border_c.is_some() || border_w.is_some() {
        let c = border_c.unwrap_or(Color::rgb(203, 213, 225));
        ta = ta.border(c, c, border_w.unwrap_or(1.0));
    }
    if let Some((l, t, _r, _b)) = stack_layout::spacing(el, "padding", Some(&ctx.reactive)) {
        ta = ta.padding(l, t);
    }
    if let Some(ls) = style::f32_prop(el, "lineSpacing") {
        ta = ta.line_spacing(ls);
    }
    // `wrap:` accepts a literal enum (`wrap: word` / `wrap: none`) OR a bound
    // STRING signal whose value is one of those keywords (`wrap: word_wrap`,
    // where the host writes "word"/"none"). For the signal case we read the
    // live value for the INITIAL mode here and subscribe below so toggling the
    // signal reflows the wrap in place (no structural rebuild → keeps focus).
    let wrap_sig: Option<String> = match find_prop(el, "wrap").map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(name) if ctx.string_signal(name).is_some() => Some(name.clone()),
            _ => None,
        },
        _ => None,
    };
    if let Some(name) = &wrap_sig {
        // Initial mode from the signal's current value.
        if let Some(sig) = ctx.string_signal(name) {
            let cur = sig.borrow().get();
            if let Some(wm) = wrap_from(&cur) {
                ta = ta.wrap_mode(wm);
            }
        }
    } else if let Some(wm) = style::enum_member(el, "wrap").and_then(|s| wrap_from(&s)) {
        ta = ta.wrap_mode(wm);
    }
    if let Some(fam) = style::font_family(el) {
        if let Some(path) = mocida::text::get_font(&fam) {
            ta = ta.font_family(&path)?;
        }
    }
    if let Some(ml) = style::f32_prop(el, "maxLength") {
        ta = ta.max_length(ml as i32);
    }
    // `lineNumbers: true` → draw the left line-number gutter (code editors).
    if prop_bool(el, "lineNumbers").unwrap_or(false) {
        ta = ta.line_numbers(true);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        ta = ta.cursor(cursor_from(&c));
    }

    // Syntax highlighting: `highlight: <lang>` (a literal or a signal, e.g. a
    // host-driven `code_lang`) installs a tokenizer for that language. mocida
    // calls it on every line-cache rebuild, so colors track edits. Empty /
    // unsupported language → plain text.
    // When the value is a bare signal ident (e.g. host-driven `code_lang`), read
    // it LIVE on every line-cache rebuild so the language never freezes to a
    // stale structural-rebuild snapshot (that was the "Rust colors sometimes
    // don't work" bug). A literal (`highlight: "rs"`) stays a constant.
    if let Some(p) = find_prop(el, "highlight") {
        if let PropValue::Expr(e) = &p.value {
            let live_sig = match &e.kind {
                ExprKind::Ident(name) => ctx.string_signal(name).cloned(),
                _ => None,
            };
            if let Some(sig) = live_sig {
                ta = ta.highlighter(move |text| {
                    let lang = sig.borrow().get();
                    if highlight::is_supported(&lang) {
                        highlight::spans(text, &lang)
                    } else {
                        Vec::new()
                    }
                });
            } else {
                let lang = render_text_expr(e, ctx);
                if highlight::is_supported(&lang) {
                    ta = ta.highlighter(move |text| highlight::spans(text, &lang));
                }
            }
        }
    }

    // `onSave: { save_n += 1 }` — fired on Ctrl+S inside the editor.
    if let Some(mut f) = handler_apply_closure(ctx, el, "onSave") {
        ta = ta.on_save(move || f());
    }

    // Two-way binding: `onChange: { |v| content = v }` writes every edit into the
    // bound string signal, so a Save button can read the edited text and the
    // editor stays in sync with `${content}` elsewhere. Mirrors `TextField`.
    if let Some(PropValue::Handler(h)) = find_prop(el, "onChange").map(|p| &p.value) {
        let two_way = parse_str_actions(h).into_iter().find_map(|a| match a {
            StrAction::TwoWay { name } => Some(name),
            _ => None,
        });
        if let Some(name) = two_way {
            if let Some(sig) = ctx.string_signal(&name).cloned() {
                ta = ta.on_change(move |s| {
                    if let Ok(mut g) = sig.try_borrow_mut() {
                        let _ = g.set(s.to_string());
                    }
                });
            }
        }
    }

    // Reactive display: when the bound `value:` signal changes EXTERNALLY (e.g.
    // the host loads a new file into `file_content`), push it into the area —
    // guarded by a text compare so the user's own typing doesn't reset it.
    let value_name: Option<String> = find_prop(el, "value")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.string_signal(n).is_some());
    let ta_ptr = ta.as_ptr();
    // Record this TextArea so the host can drive caret-relative autocomplete.
    EDITOR_TA.with(|c| c.set(ta_ptr as usize));
    if let Some(name) = &value_name {
        if let Some(sig) = ctx.reactive.strings.get(name) {
            let sptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| {
                let want = unsafe { str_from_signal(sptr) };
                let cur = unsafe {
                    let p = mocida::sys::UITextArea_GetText(ta_ptr);
                    if p.is_null() {
                        String::new()
                    } else {
                        std::ffi::CStr::from_ptr(p).to_string_lossy().into_owned()
                    }
                };
                if cur != want {
                    if let Ok(c) = std::ffi::CString::new(want) {
                        unsafe { mocida::sys::UITextArea_SetText(ta_ptr, c.as_ptr()) };
                    }
                }
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    // Reactive font size: when `size:`/`fontSize:` is bound to an int signal
    // (e.g. Mocidad's `editor_font`, bumped by Ctrl+/Ctrl- in onKeyInput),
    // resize the area's font IN PLACE via UITextArea_SetFontSize whenever it
    // changes. That invalidates the line cache (re-renders) WITHOUT a structural
    // rebuild, so the editor keeps focus/caret/scroll while zooming. Mirrors the
    // progress-bar reactive value; disjoint field access (`signals` vs `_subs`)
    // keeps the subscribe + push from conflicting.
    let size_name: Option<String> =
        ["size", "fontSize"]
            .iter()
            .find_map(|p| match find_prop(el, p).map(|pr| &pr.value) {
                Some(PropValue::Expr(e)) => {
                    names_read(e).into_iter().find(|n| ctx.signal(n).is_some())
                }
                _ => None,
            });
    if let Some(name) = &size_name {
        if let Some(sig) = ctx.reactive.signals.get(name) {
            let sig_ptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<i32>| {
                let v = unsafe { mocida::sys::UISignal_GetInt(sig_ptr) } as f32;
                if v > 0.0 {
                    unsafe { mocida::sys::UITextArea_SetFontSize(ta_ptr, v) };
                }
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    // Reactive wrap: when `wrap:` is bound to a string signal, re-apply the
    // wrap mode IN PLACE whenever it changes (e.g. a status-bar "Word Wrap"
    // toggle). UITextArea_SetWrapMode invalidates the line cache so the text
    // reflows on the next render WITHOUT a structural rebuild — the editor
    // keeps focus / caret / scroll. The host writes "word" or "none".
    if let Some(name) = &wrap_sig {
        if let Some(sig) = ctx.reactive.strings.get(name) {
            let sptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<String>| {
                let val = unsafe { str_from_signal(sptr) };
                let mode = match wrap_from(&val) {
                    Some(WrapMode::None) => 0,
                    Some(WrapMode::Word) => 1,
                    Some(WrapMode::Char) => 2,
                    Some(WrapMode::Fit) => 3,
                    Some(WrapMode::Ellipsis) => 4,
                    None => return,
                };
                unsafe {
                    mocida::sys::UITextArea_SetWrapMode(ta_ptr, mocida::sys::UIWrapMode(mode));
                };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(280.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(120.0);
    let (x, y) = place(el, layout, w, h);
    let widget = ta.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `Checkbox(value:, label:, …)` — two-state checkbox with the full C style
/// surface: `value`/`checked` (initial), box fill (`background`/`bg`/
/// `boxColor`) + check mark (`checkColor`/`color`), `borderColor`/`borderWidth`,
/// `radius`, `animMs`, `cursor`, `size`. An optional `label:` (or positional)
/// renders a styled caption beside it (`textColor`/`labelColor`, `labelSize`,
/// `weight`/`fontStyle`, `font`).
fn build_checkbox(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let on = eval_bool_prop(ctx, el, "value")
        .or_else(|| eval_bool_prop(ctx, el, "checked"))
        .unwrap_or(false);
    let mut cb = Checkbox::new(on)?;

    let box_c = style::fill_only(el).or_else(|| style::color_prop(el, "boxColor"));
    let check_c = style::color_prop(el, "checkColor").or_else(|| style::color_prop(el, "color"));
    match (box_c, check_c) {
        (Some(b), Some(c)) => cb = cb.colors(to_color(b), to_color(c)),
        (Some(b), None) => cb = cb.box_color(to_color(b)),
        (None, Some(c)) => cb = cb.check_color(to_color(c)),
        (None, None) => {}
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        cb = cb.border(
            to_color(bc),
            style::f32_prop(el, "borderWidth").unwrap_or(1.0),
        );
    } else if let Some(bw) = style::f32_prop(el, "borderWidth") {
        cb = cb.border(Color::rgb(148, 163, 184), bw);
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        cb = cb.radius(r);
    }
    if let Some(ms) = style::f32_prop(el, "animMs") {
        cb = cb.anim_ms(ms as i32);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        cb = cb.cursor(cursor_from(&c));
    }
    if let Some(mut f) = handler_apply_closure(ctx, el, "onChange")
        .or_else(|| handler_apply_closure(ctx, el, "onClick"))
    {
        cb = cb.on_change(move |_| f());
    }

    let s = style::f32_prop(el, "size").unwrap_or(24.0);
    // Reactive `value: <signal expr>` tracks the signal.
    let cptr = cb.as_ptr();
    subscribe_bool_prop(ctx, el, "value", move |b| unsafe {
        mocida::sys::UICheckbox_SetChecked(cptr, b as i32);
    });
    let control = cb.into_widget_sized(s, s)?;
    control_with_caption(ctx, el, control, s, s, 14.0, layout)
}

/// A stable, opaque group identity for a `RadioButton`. Radios that pass the
/// same `group` name share a pointer (and so are mutually exclusive in mocida);
/// radios with no `group` each get a unique one (exclusivity then comes from the
/// app's own signal, the common reactive pattern).
fn radio_group_ptr(group: Option<&str>) -> *mut std::ffi::c_void {
    thread_local! {
        static GROUPS: std::cell::RefCell<(HashMap<String, usize>, usize)> =
            std::cell::RefCell::new((HashMap::new(), 0));
    }
    GROUPS.with(|g| {
        let mut g = g.borrow_mut();
        let id = match group {
            Some(name) if !name.is_empty() => {
                let next = g.0.len() + 1;
                *g.0.entry(name.to_string()).or_insert(next)
            }
            // Anonymous groups use a high, ever-incrementing id so they never
            // collide with the named ones above.
            _ => {
                g.1 += 1;
                1_000_000 + g.1
            }
        };
        id as *mut std::ffi::c_void
    })
}

/// `RadioButton(label:, selected:, …)` — a circular radio with the full C style
/// surface: `selected`/`value`/`checked`, `group`, ring/dot colors
/// (`color`/`boxColor` + `dotColor`), `borderColor`/`borderWidth`, `dotScale`,
/// `animMs`, `cursor`, `size`, and `onClick`/`onChange` (int-signal subset). An
/// optional `label:` (or positional) renders a styled caption beside the dial.
fn build_radio(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let selected = eval_bool_prop(ctx, el, "selected")
        .or_else(|| eval_bool_prop(ctx, el, "value"))
        .or_else(|| eval_bool_prop(ctx, el, "checked"))
        .unwrap_or(false);

    let group = style::enum_member(el, "group").or_else(|| prop_string_value(ctx, el, "group"));
    let group_ptr = radio_group_ptr(group.as_deref());

    // SAFETY: the group pointer is a stable, non-null, never-dereferenced
    // identity (see radio_group_ptr).
    let mut radio = unsafe { RadioButton::new(group_ptr, selected) }?;

    // `color`/`dotColor` set the accent DOT (NOT the disc — painting the disc
    // with the accent makes every radio look filled/selected). `boxColor`/`bg`
    // sets the disc; the C default disc is white.
    let dot = style::color_prop(el, "dotColor").or_else(|| style::color_prop(el, "color"));
    let box_c = style::color_prop(el, "boxColor").or_else(|| style::fill_only(el));
    match (box_c, dot) {
        (Some(b), Some(d)) => radio = radio.colors(to_color(b), to_color(d)),
        (Some(b), None) => radio = radio.box_color(to_color(b)),
        (None, Some(d)) => radio = radio.dot_color(to_color(d)),
        (None, None) => {}
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        radio = radio.border(
            to_color(bc),
            style::f32_prop(el, "borderWidth").unwrap_or(1.0),
        );
    } else if let Some(bw) = style::f32_prop(el, "borderWidth") {
        radio = radio.border(Color::rgb(148, 163, 184), bw);
    }
    if let Some(ds) = style::f32_prop(el, "dotScale") {
        radio = radio.dot_scale(ds);
    }
    if let Some(ms) = style::f32_prop(el, "animMs") {
        radio = radio.anim_ms(ms as i32);
    }
    if let Some(cur) = style::enum_member(el, "cursor") {
        radio = radio.cursor(cursor_from(&cur));
    }
    // `enabled: false` (or an expr that resolves false, e.g. `enabled: is_admin`)
    // makes the radio non-interactive; we also dim the whole row below.
    let enabled = eval_bool_prop(ctx, el, "enabled").unwrap_or(true);
    if !enabled {
        radio = radio.enabled(false);
    }
    // onClick/onChange → recognised state mutations (e.g. `scope = "local"`).
    if let Some(mut f) = handler_apply_closure(ctx, el, "onClick")
        .or_else(|| handler_apply_closure(ctx, el, "onChange"))
    {
        radio = radio.on_change(move |_| f());
    }

    let dial = style::f32_prop(el, "size").unwrap_or(20.0);
    // Reactive `selected: scope == "x"`: re-eval + set when the signal changes,
    // so clicking one radio (which sets the signal) updates the whole group.
    let rptr = radio.as_ptr();
    subscribe_bool_prop(ctx, el, "selected", move |b| unsafe {
        mocida::sys::UIRadio_SetSelected(rptr, b as i32);
    });
    let control = radio.into_widget_sized(dial, dial)?;
    let row = control_with_caption(ctx, el, control, dial, dial, 14.0, layout)?;
    Ok(if enabled { row } else { row.opacity(0.55) })
}

/// `Switch(value:, label:, …)` — boolean toggle (pill). Full style: track
/// colors (`offColor`/`onColor`/`color` + `knobColor`), `borderColor`/
/// `borderWidth`, `animMs`, `cursor`, `width`/`height`, and an optional caption.
/// Wire `selected:` / `onChange: { |i| sel = i }` for chrome index widgets.
fn wire_index_selection(
    ctx: &Ctx,
    el: &Element,
    on_change_prop: &str,
    mut apply: impl FnMut(i32) + 'static,
) -> Box<dyn FnMut(i32)> {
    let mut user = handler_apply_closure(ctx, el, on_change_prop);
    let two_way = find_prop(el, on_change_prop)
        .and_then(|p| match &p.value {
            PropValue::Handler(h) => parse_str_actions(h)
                .into_iter()
                .find_map(|a| match a {
                    StrAction::TwoWay { name } => Some(name),
                    _ => None,
                }),
            _ => None,
        })
        .and_then(|name| ctx.signal(&name).cloned());
    let selected_name = find_prop(el, "selected")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => match &e.kind {
                ExprKind::Ident(n) => Some(n.clone()),
                _ => None,
            },
            _ => None,
        })
        .and_then(|n| ctx.signal(&n).cloned());
    Box::new(move |idx| {
        if let Some(sig) = &two_way {
            if let Ok(mut g) = sig.try_borrow_mut() {
                let _ = g.set(idx);
            }
        } else if let Some(sig) = &selected_name {
            if let Ok(mut g) = sig.try_borrow_mut() {
                let _ = g.set(idx);
            }
        }
        apply(idx);
        if let Some(f) = user.as_mut() {
            f();
        }
    })
}

fn chrome_child_title(ctx: &Ctx, child: &Element) -> String {
    child
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, child, "title"))
        .or_else(|| prop_string_value(ctx, child, "label"))
        .unwrap_or_default()
}

/// `SegmentedControl(selected:, onChange:) { Segment("A", symbol: "★") … }`
fn build_segmented(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut sc = SegmentedControl::new()?;
    let selected = dim_prop(ctx, el, "selected").unwrap_or(0.0) as i32;

    for node in &el.children {
        let Node::Element(child) = node else {
            continue;
        };
        if !matches!(child.name.as_str(), "Segment" | "SegmentItem" | "Item") {
            continue;
        }
        let title = chrome_child_title(ctx, child);
        let icon = prop_string_value(ctx, child, "icon").or_else(|| prop_string_value(ctx, child, "src"));
        let symbol = prop_string_value(ctx, child, "symbol").or_else(|| prop_string_value(ctx, child, "glyph"));
        let _ = sc.add_segment(
            &title,
            icon.as_deref(),
            symbol.as_deref(),
        )?;
    }

    if let (Some(track), Some(sel), Some(text), Some(sel_text)) = (
        style::color_prop(el, "background").or_else(|| style::color_prop(el, "trackColor")),
        style::color_prop(el, "selectedBackground").or_else(|| style::color_prop(el, "selectedColor")),
        style::color_prop(el, "textColor"),
        style::color_prop(el, "selectedTextColor"),
    ) {
        sc = sc.colors(to_color(track), to_color(sel), to_color(text), to_color(sel_text));
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        sc = sc.border(to_color(bc), style::f32_prop(el, "borderWidth").unwrap_or(1.0));
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        sc = sc.radius(r);
    }
    if let Some(ms) = style::f32_prop(el, "animMs") {
        sc = sc.anim_ms(ms as i32);
    }
    if let Some(sz) = style::f32_prop(el, "iconSize") {
        sc = sc.icon_size(sz);
    }
    if let Some(fam) = prop_string_value(ctx, el, "font")
        .or_else(|| style::font_family(el).map(|s| s.to_string()))
    {
        let path = mocida::text::get_font(&fam).unwrap_or(fam);
        sc = sc.font(&path, style::f32_prop(el, "fontSize").unwrap_or(13.0))?;
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        sc = sc.cursor(cursor_from(&c));
    }

    sc.set_selected(selected);
    let mut on_idx = wire_index_selection(ctx, el, "onChange", move |_i| {});
    sc = sc.on_change(move |i| on_idx(i));

    let sptr = sc.as_ptr();
    let selected_name = match find_prop(el, "selected").map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(n) => Some(n.clone()),
            _ => None,
        },
        _ => None,
    };
    if let Some(name) = selected_name {
        if let Some(sig) = ctx.reactive.signals.get(&name).cloned() {
            let ptr = sptr;
            if let Ok(sub) = sig.borrow_mut().subscribe(move |s: &Signal<i32>| {
                unsafe { mocida::sys::UISegmentedControl_SetSelected(ptr, s.get()) };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(ctx.avail_w.max(200.0));
    let h = dim_prop(ctx, el, "height").unwrap_or(36.0);
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    Ok(sc.into_widget_sized(w, h)?.position(x, y))
}

fn tab_choices<'a>(ctx: &Ctx, nodes: &'a [Node], out: &mut Vec<&'a Element>) {
    for node in nodes {
        match node {
            Node::Element(el) if matches!(el.name.as_str(), "TabItem" | "Tab" | "Item") => {
                out.push(el);
            }
            Node::If { cond_raw, then, els, .. } => {
                let branch = if eval_condition(ctx, cond_raw) { then } else if let Some(els) = els { els }
                    else { continue };
                tab_choices(ctx, branch, out);
            }
            _ => (),
        }
    }
}

/// `TabBar(selected:, onChange:) { TabItem("Home", symbol: "⌂") … }`
fn build_tabbar(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut tb = TabBar::new()?;
    let selected = dim_prop(ctx, el, "selected").unwrap_or(0.0) as i32;

    let mut choices = Vec::new();
    tab_choices(ctx, &el.children, &mut choices);
    for child in choices {
        let title = chrome_child_title(ctx, child);
        let icon = prop_string_value(ctx, child, "icon").or_else(|| prop_string_value(ctx, child, "src"));
        let symbol = prop_string_value(ctx, child, "symbol").or_else(|| prop_string_value(ctx, child, "glyph"));
        let _ = tb.add_item(&title, icon.as_deref(), symbol.as_deref())?;
    }

    if let (Some(bar), Some(sel), Some(unsel)) = (
        style::color_prop(el, "background").or_else(|| style::color_prop(el, "barColor")),
        style::color_prop(el, "selectedColor").or_else(|| style::color_prop(el, "selectedTint")),
        style::color_prop(el, "textColor").or_else(|| style::color_prop(el, "unselectedTint")),
    ) {
        tb = tb.colors(to_color(bar), to_color(sel), to_color(unsel));
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        tb = tb.border(to_color(bc), style::f32_prop(el, "borderWidth").unwrap_or(1.0));
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        tb = tb.radius(r);
    }
    if let Some(sz) = style::f32_prop(el, "iconSize") {
        tb = tb.icon_size(sz);
    }
    if let Some(fam) = prop_string_value(ctx, el, "font")
        .or_else(|| style::font_family(el).map(|s| s.to_string()))
    {
        let path = mocida::text::get_font(&fam).unwrap_or(fam);
        tb = tb.font(&path, style::f32_prop(el, "fontSize").unwrap_or(11.0))?;
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        tb = tb.cursor(cursor_from(&c));
    }

    tb.set_selected(selected);
    let mut on_idx = wire_index_selection(ctx, el, "onChange", move |_| {});
    tb = tb.on_change(move |i| on_idx(i));

    let sptr = tb.as_ptr();
    let selected_name = match find_prop(el, "selected").map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(n) => Some(n.clone()),
            _ => None,
        },
        _ => None,
    };
    if let Some(name) = selected_name {
        if let Some(sig) = ctx.reactive.signals.get(&name).cloned() {
            let ptr = sptr;
            if let Ok(sub) = sig.borrow_mut().subscribe(move |s: &Signal<i32>| {
                unsafe { mocida::sys::UITabBar_SetSelected(ptr, s.get()) };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(ctx.avail_w.max(280.0));
    let h = dim_prop(ctx, el, "height").unwrap_or(56.0);
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    Ok(tb.into_widget_sized(w, h)?.position(x, y))
}

/// `NavBar(brand:, logo:, menu:, selected:, onChange:, onBrandClick:, onMenuClick:) { NavItem("Film", value: "home") … }`
fn build_navbar(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut nb = NavBar::new()?;
    let brand = prop_string_value(ctx, el, "brand")
        .or_else(|| prop_string_value(ctx, el, "title"))
        .unwrap_or_else(|| "App".into());
    let logo = prop_string_value(ctx, el, "logo");
    nb = nb.brand(&brand, logo.as_deref())?;

    let mut item_values: Vec<Option<String>> = Vec::new();
    for node in &el.children {
        let Node::Element(child) = node else {
            continue;
        };
        match child.name.as_str() {
            "NavItem" | "Item" | "Link" => {
                let title = chrome_child_title(ctx, child);
                let value = prop_string_value(ctx, child, "value")
                    .or_else(|| prop_string_value(ctx, child, "page"))
                    .or_else(|| prop_string_value(ctx, child, "id"));
                item_values.push(value.clone());
                let _ = nb.add_item(&title, value.as_deref())?;
            }
            "NavBrand" => {
                let t = chrome_child_title(ctx, child);
                let l = prop_string_value(ctx, child, "logo").or_else(|| prop_string_value(ctx, child, "icon"));
                if !t.is_empty() || l.is_some() {
                    nb = nb.brand(
                        if t.is_empty() { &brand } else { &t },
                        l.as_deref().or(logo.as_deref()),
                    )?;
                }
            }
            _ => {}
        }
    }

    let selected = dim_prop(ctx, el, "selected").unwrap_or(0.0) as i32;
    let menu = eval_bool_prop(ctx, el, "menu")
        .or_else(|| eval_bool_prop(ctx, el, "menuVisible"))
        .unwrap_or(false);
    let menu_open = eval_bool_prop(ctx, el, "menuOpen").unwrap_or(false);
    nb = nb.menu_visible(menu).menu_open(menu_open);
    // Reactive menu / menuOpen (bool signals, or legacy string "0"/"1").
    {
        let ptr = nb.as_ptr();
        subscribe_bool_prop(ctx, el, "menu", move |b| unsafe {
            mocida::sys::UINavBar_SetMenuVisible(ptr, b as i32);
        });
        let ptr = nb.as_ptr();
        subscribe_bool_prop(ctx, el, "menuOpen", move |b| unsafe {
            mocida::sys::UINavBar_SetMenuOpen(ptr, b as i32);
        });
        let ptr = nb.as_ptr();
        subscribe_bool_prop(ctx, el, "menuVisible", move |b| unsafe {
            mocida::sys::UINavBar_SetMenuVisible(ptr, b as i32);
        });
    }

    if let (Some(bar), Some(title), Some(link), Some(active)) = (
        style::color_prop(el, "background"),
        style::color_prop(el, "titleColor").or_else(|| style::color_prop(el, "brandColor")),
        style::color_prop(el, "textColor").or_else(|| style::color_prop(el, "linkColor")),
        style::color_prop(el, "selectedTextColor").or_else(|| style::color_prop(el, "linkActiveColor")),
    ) {
        nb = nb.colors(to_color(bar), to_color(title), to_color(link), to_color(active));
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        nb = nb.border(to_color(bc), style::f32_prop(el, "borderWidth").unwrap_or(1.0));
    }
    if let Some(fam) = prop_string_value(ctx, el, "font")
        .or_else(|| style::font_family(el).map(|s| s.to_string()))
    {
        let path = mocida::text::get_font(&fam).unwrap_or(fam);
        nb = nb.font(
            &path,
            style::f32_prop(el, "fontSize").unwrap_or(14.0),
            style::f32_prop(el, "brandSize").unwrap_or(12.0),
        )?;
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        nb = nb.cursor(cursor_from(&c));
    }

    nb.set_selected(selected);

    let page_sig = prop_string_value(ctx, el, "page")
        .and_then(|n| ctx.string_signal(&n).cloned())
        .or_else(|| ctx.string_signal("page").cloned());
    let values = item_values;
    let mut on_idx = wire_index_selection(ctx, el, "onChange", move |i| {
        if let (Some(sig), Some(Some(v))) = (&page_sig, values.get(i as usize)) {
            if let Ok(mut g) = sig.try_borrow_mut() {
                let _ = g.set(v.clone());
            }
        }
    });
    nb = nb.on_change(move |i| on_idx(i));

    if let Some(mut f) = handler_apply_closure(ctx, el, "onBrandClick")
        .or_else(|| handler_apply_closure(ctx, el, "onLogoClick"))
    {
        nb = nb.on_brand_click(move || f());
    }
    if let Some(mut f) = handler_apply_closure(ctx, el, "onMenuClick") {
        nb = nb.on_menu_click(move || f());
    }

    let sptr = nb.as_ptr();
    let selected_name = match find_prop(el, "selected").map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(n) => Some(n.clone()),
            _ => None,
        },
        _ => None,
    };
    if let Some(name) = selected_name {
        if let Some(sig) = ctx.reactive.signals.get(&name).cloned() {
            let ptr = sptr;
            if let Ok(sub) = sig.borrow_mut().subscribe(move |s: &Signal<i32>| {
                unsafe { mocida::sys::UINavBar_SetSelected(ptr, s.get()) };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(ctx.avail_w.max(320.0));
    let h = dim_prop(ctx, el, "height").unwrap_or(56.0);
    // Honour x:/y: (and advance flow) like every other widget — without this,
    // freeLayout parents leave the bar at whatever Create defaulted to and the
    // site body paints through / under it.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    Ok(nb.into_widget_sized(w, h)?.position(x, y))
}

/// Opt-in bindings have one source of truth. Do not silently wire a read-only
/// expression, a misspelled signal or a second writer into a native callback.
fn control_binding(
    ctx: &Ctx,
    el: &Element,
    prop: &str,
) -> Result<Option<Rc<RefCell<Signal<i32>>>>> {
    if find_prop(el, prop).is_none() {
        return Ok(None);
    }
    if ["value", "checked", "onChange", "onClick"]
        .iter()
        .any(|name| find_prop(el, name).is_some())
    {
        return Err(BuildError::Unsupported(format!(
            "{}: use {prop}: alone or value: with an explicit handler",
            el.name
        )));
    }
    int_signal_prop(ctx, el, prop).map(Some).ok_or_else(|| {
        BuildError::Unsupported(format!(
            "{}.{prop} requires the name of an integer or boolean signal",
            el.name
        ))
    })
}

fn build_switch(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let binding = if el.name == "Toggle" {
        control_binding(ctx, el, "isOn")?
    } else {
        None
    };
    let on = binding
        .as_ref()
        .map(|sig| sig.borrow().get() != 0)
        .or_else(|| eval_bool_prop(ctx, el, "value"))
        .or_else(|| eval_bool_prop(ctx, el, "checked"))
        .unwrap_or(false);
    let mut sw = Switch::new(on)?;

    let off_c = style::color_prop(el, "offColor");
    let on_c = style::color_prop(el, "onColor").or_else(|| style::color_prop(el, "color"));
    let knob_c = style::color_prop(el, "knobColor");
    if let (Some(o), Some(n), Some(k)) = (off_c, on_c, knob_c) {
        sw = sw.colors(to_color(o), to_color(n), to_color(k));
    } else {
        if let Some(o) = off_c {
            sw = sw.off_color(to_color(o));
        }
        if let Some(n) = on_c {
            sw = sw.on_color(to_color(n));
        }
        if let Some(k) = knob_c {
            sw = sw.knob_color(to_color(k));
        }
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        sw = sw.border(
            to_color(bc),
            style::f32_prop(el, "borderWidth").unwrap_or(1.0),
        );
    } else if let Some(bw) = style::f32_prop(el, "borderWidth") {
        sw = sw.border(Color::rgb(148, 163, 184), bw);
    }
    if let Some(ms) = style::f32_prop(el, "animMs") {
        sw = sw.anim_ms(ms as i32);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        sw = sw.cursor(cursor_from(&c));
    }
    let switch_w = mocida::sys::UI_APPEARANCE_SWITCH_WIDTH.0 as f32;
    let switch_h = mocida::sys::UI_APPEARANCE_SWITCH_HEIGHT.0 as f32;
    let caption = (el.name == "Toggle")
        .then(|| control_caption(ctx, el))
        .flatten();
    let sptr = sw.as_ptr();
    if let Some(signal) = binding {
        // Subscribe directly, without cloning the view environment or
        // reinterpreting the expression for each tap.
        let sub = signal.borrow_mut().subscribe(move |v| unsafe {
            mocida::sys::UISwitch_SetOn(sptr, i32::from(v.get() != 0));
        })?;
        ctx.reactive._subs.push(sub);
        sw = sw.on_change(move |on| {
            set_int_if_changed(&signal, i32::from(on));
        });
    } else {
        if let Some(mut f) = handler_apply_closure(ctx, el, "onChange")
            .or_else(|| handler_apply_closure(ctx, el, "onClick"))
        {
            sw = sw.on_change(move |_| f());
        }
        // Preserve the existing one-way expression/handler semantics.
        subscribe_bool_prop(ctx, el, "value", move |b| unsafe {
            mocida::sys::UISwitch_SetOn(sptr, b as i32);
        });
    }
    let caption_size = mocida::Theme::global().font_size_medium;
    let Some(caption) = caption else {
        if el.name == "Toggle" && ctx.parent_horizontal == Some(false)
            && find_prop(el, "width").is_none()
        {
            // Keep bare vertical toggles compact in a stretch column. Apply
            // cross-axis end alignment to the actual leaf so its id and
            // input bounds stay together (no noninteractive row wrapper).
            let row_h = dim_prop(ctx, el, "height")
                .unwrap_or(mocida::sys::UI_APPEARANCE_TOGGLE_ROW_HEIGHT.0 as f32);
            let track_h = switch_h.min(row_h);
            let inset = (row_h - track_h) * 0.5;
            let (x, y) = place(el, layout, switch_w, row_h);
            let track = sw
                .into_widget_sized(switch_w, track_h)?
                .position(x, y)
                .margin(0.0, inset, 0.0, inset)
                .self_align(mocida::stack::StackAlign::End as i32 + 1);
            return Ok(finish_placed(ctx, el, track));
        }
        let w = dim_prop(ctx, el, "width").unwrap_or(switch_w);
        let h = dim_prop(ctx, el, "height").unwrap_or(switch_h);
        let control = sw.into_widget_sized(w, h)?;
        return control_with_caption(ctx, el, control, w, h, caption_size, layout);
    };

    let row_h = dim_prop(ctx, el, "height")
        .unwrap_or(mocida::sys::UI_APPEARANCE_TOGGLE_ROW_HEIGHT.0 as f32);
    let gap = mocida::sys::UI_APPEARANCE_GAP.0 as f32;
    let (label, tw) = build_caption(el, &caption, caption_size, row_h)?;
    let content = tw + gap + switch_w;
    let available = if ctx.parent_horizontal == Some(false) {
        ctx.avail_w
    } else {
        0.0
    };
    let row_w = dim_prop(ctx, el, "width").unwrap_or(content.max(available)).max(content);
    let mut row = Stack::new(StackOrientation::Horizontal)?
        .spacing(gap)
        .align(mocida::stack::StackAlign::Center)
        .justify(mocida::stack::StackJustify::SpaceBetween);
    row.add(label)?;
    row.add(sw.into_widget_sized(switch_w, switch_h.min(row_h))?)?;
    let (x, y) = place(el, layout, row_w, row_h);
    Ok(finish_placed(ctx, el, row.into_widget_sized(row_w, row_h)?.position(x, y)))
}

/// `Slider(min:, max:, value:, …)` — draggable value slider. Full style: track/
/// fill/knob colors (`trackColor`/`fillColor`+`color`/`knobColor`),
/// `trackHeight`, `knobRadius`, `cursor`, `width`/`height`.
fn build_slider(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let min = style::f32_prop(el, "min").unwrap_or(0.0);
    let max = style::f32_prop(el, "max").unwrap_or(100.0);
    // `value:` may be a literal OR a signal ident (`value: bg_blur`) — dim_prop
    // resolves both, so the knob opens at the live value and a rebuild preserves it.
    let binding = control_binding(ctx, el, "bind")?;
    let val = binding
        .as_ref()
        .map(|sig| sig.borrow().get() as f32)
        .or_else(|| dim_prop(ctx, el, "value"))
        .unwrap_or(min);
    let mut sl = Slider::new(min, max, val)?;
    if let Some(signal) = binding.clone().or_else(|| int_signal_prop(ctx, el, "value")) {
        let slider = sl.as_ptr();
        let subscription = signal.borrow_mut().subscribe(move |value| {
            unsafe { mocida::sys::UISlider_SetValue(slider, value.get() as f32) };
        });
        match subscription {
            Ok(sub) => ctx.reactive._subs.push(sub),
            Err(err) if binding.is_some() => return Err(err.into()),
            Err(_) => {} // Preserve the legacy best-effort `value:` path.
        }
    }

    // Two-way binding: `onChange: { |v| bg_blur = v }` writes the dragged value
    // into the bound signal (int preferred, else string) so the host can read it.
    if let Some(signal) = binding {
        sl = sl.on_change(move |v| {
            set_int_if_changed(&signal, v.round() as i32);
        });
    } else if let Some(PropValue::Handler(h)) = find_prop(el, "onChange").map(|p| &p.value) {
        let two_way = parse_str_actions(h).into_iter().find_map(|a| match a {
            StrAction::TwoWay { name } => Some(name),
            _ => None,
        });
        if let Some(name) = two_way {
            if let Some(sig) = ctx.signal(&name).cloned() {
                sl = sl.on_change(move |v| {
                    if let Ok(mut g) = sig.try_borrow_mut() {
                        let _ = g.set(v.round() as i32);
                    }
                });
            } else if let Some(sig) = ctx.string_signal(&name).cloned() {
                sl = sl.on_change(move |v| {
                    if let Ok(mut g) = sig.try_borrow_mut() {
                        let _ = g.set((v.round() as i32).to_string());
                    }
                });
            }
        }
    }

    let track = style::color_prop(el, "trackColor");
    let fill = style::color_prop(el, "fillColor").or_else(|| style::color_prop(el, "color"));
    let knob = style::color_prop(el, "knobColor");
    if let (Some(t), Some(f), Some(k)) = (track, fill, knob) {
        sl = sl.colors(to_color(t), to_color(f), to_color(k));
    } else {
        if let Some(t) = track {
            sl = sl.track_color(to_color(t));
        }
        if let Some(f) = fill {
            sl = sl.fill_color(to_color(f));
        }
        if let Some(k) = knob {
            sl = sl.knob_color(to_color(k));
        }
    }
    if let Some(th) = style::f32_prop(el, "trackHeight") {
        sl = sl.track_height(th);
    }
    if let Some(kr) = style::f32_prop(el, "knobRadius") {
        sl = sl.knob_radius(kr);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        sl = sl.cursor(cursor_from(&c));
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(200.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(mocida::sys::UI_APPEARANCE_SLIDER_HEIGHT.0 as f32);
    let (x, y) = place(el, layout, w, h);
    let widget = sl.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `ProgressBar(value:, …)` — progress indicator (0..1). Full style: track/fill
/// colors (`trackColor`/`fillColor`+`color`), `radius`, and `indeterminate`/
/// `animated` for the moving sweep.
fn build_progressbar(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    // `value:` may be a literal OR an int signal (`value: progress`). With a
    // `max:` (default 1) the bar fills `value / max` — so a host can drive it
    // with a 0..100 progress signal and the bar tracks it live (no rebuild).
    let max = style::f32_prop(el, "max").unwrap_or(1.0).max(0.0001);
    let value_signal: Option<String> = find_prop(el, "value")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.signal(n).is_some());
    let raw_val = match &value_signal {
        Some(n) => ctx
            .signal(n)
            .map(|s| s.borrow().get() as f32)
            .unwrap_or(0.0),
        None => style::f32_prop(el, "value").unwrap_or(0.0),
    };
    let mut pb = ProgressBar::new((raw_val / max).clamp(0.0, 1.0))?;

    let track = style::color_prop(el, "trackColor");
    let fill = style::color_prop(el, "fillColor").or_else(|| style::color_prop(el, "color"));
    if let (Some(t), Some(f)) = (track, fill) {
        pb = pb.colors(to_color(t), to_color(f));
    } else {
        if let Some(t) = track {
            pb = pb.track_color(to_color(t));
        }
        if let Some(f) = fill {
            pb = pb.fill_color(to_color(f));
        }
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        pb = pb.radius(r);
    }
    // Indeterminate sweep only when there's no driving value (a real value + a
    // sweep would fight each other).
    if value_signal.is_none()
        && (prop_bool(el, "indeterminate").unwrap_or(false)
            || prop_bool(el, "animated").unwrap_or(false))
    {
        pb = pb.indeterminate(true);
    }

    // Reactive value: update the bar's fill via raw ptr whenever the signal
    // changes (re-entrancy-safe — read the C value, set the C bar; no RefCell
    // re-borrow, mirroring build_text).
    let pb_ptr = pb.as_ptr();
    if let Some(name) = &value_signal {
        // Disjoint field access (`signals` vs `_subs`) so the subscribe + push
        // don't conflict (the `ctx.signal()` method would borrow all of reactive).
        if let Some(sig) = ctx.reactive.signals.get(name) {
            let sig_ptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<i32>| {
                let v = unsafe { mocida::sys::UISignal_GetInt(sig_ptr) } as f32;
                unsafe { mocida::sys::UIProgressBar_SetValue(pb_ptr, (v / max).clamp(0.0, 1.0)) };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or(200.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(8.0);
    let (x, y) = place(el, layout, w, h);
    let widget = pb.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `Spinner(radius:, …)` — loading spinner. Full style: `color`, `thickness`,
/// `speed` (rad/s), `radius`.
fn build_spinner(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let r = style::f32_prop(el, "radius").unwrap_or(16.0);
    let mut sp = Spinner::new(r)?;
    if let Some(c) = style::color_prop(el, "color").or_else(|| style::background(el)) {
        sp = sp.color(to_color(c));
    }
    if let Some(t) = style::f32_prop(el, "thickness") {
        sp = sp.thickness(t);
    }
    if let Some(s) = style::f32_prop(el, "speed") {
        sp = sp.speed(s);
    }
    let d = r * 2.0;
    let (x, y) = place(el, layout, d, d);
    let widget = sp.into_widget_sized(d, d)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// Map a `fillMode:` keyword to mocida's [`FillMode`] (full set).
fn fill_mode_from(name: Option<&str>) -> FillMode {
    match name {
        Some("stretch") => FillMode::Stretch,
        Some("scale") => FillMode::Scale,
        Some("tile") => FillMode::Tile,
        Some("center") => FillMode::Center,
        Some("fit") => FillMode::Fit,
        Some("fitwidth") => FillMode::FitWidth,
        Some("fitheight") => FillMode::FitHeight,
        Some("cover") => FillMode::Cover,
        _ => FillMode::None,
    }
}

/// `Icon("play.fill", size:, tint:, fallback:)` — SF Symbol **on Apple only**,
/// PNG / `mocida://` elsewhere.
///
/// - Positional / `name:` → SF name (Apple) or built-in / `fallback:` PNG map.
/// - `fallback:` / `image:` → used on non-Apple (and when name is already a path).
/// - `glyph:` + `fontFamily:` → Text glyph (all platforms; not SF Symbols).
///
/// Defaults to a square `size:` (or `width:`/`height:`), tint white.
fn build_icon(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    use mocida::Icon;

    let size = dim_prop(ctx, el, "size")
        .or_else(|| dim_prop(ctx, el, "width"))
        .or_else(|| dim_prop(ctx, el, "height"))
        .unwrap_or(18.0);
    let w = dim_prop(ctx, el, "width").unwrap_or(size);
    let h = dim_prop(ctx, el, "height").unwrap_or(size);
    let tint = style::color_prop(el, "tint")
        .or_else(|| style::color_prop(el, "color"))
        .map(to_color)
        .unwrap_or(Color::WHITE);

    if let Some(glyph) = prop_string_value(ctx, el, "glyph").filter(|s| !s.is_empty()) {
        let fam = prop_string_value(ctx, el, "fontFamily")
            .or_else(|| prop_string_value(ctx, el, "font"))
            .unwrap_or_else(|| {
                if cfg!(target_os = "macos") || cfg!(target_os = "ios") {
                    "SF Pro Text".into()
                } else {
                    "sans-serif".into()
                }
            });
        let mut text = Text::new(&glyph, size)?.color(tint);
        if let Some(path) = mocida::text::get_font(&fam) {
            text = text.font_family(&path)?;
        }
        let (mut x, mut y) = place(el, layout, w, h);
        if let Some(px) = dim_prop(ctx, el, "x") {
            x = px;
        }
        if let Some(py) = dim_prop(ctx, el, "y") {
            y = py;
        }
        return Ok(finish_placed(ctx, el, text.into_widget_sized(w, h)?.position(x, y)));
    }

    let name = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, el, "name"))
        .or_else(|| prop_string_value(ctx, el, "source"))
        .or_else(|| prop_string_value(ctx, el, "src"))
        .unwrap_or_default();
    if name.is_empty() {
        return sized_text("", 1.0, Color::rgb(0, 0, 0), layout);
    }
    let fallback = prop_string_value(ctx, el, "fallback")
        .or_else(|| prop_string_value(ctx, el, "image"))
        .filter(|s| !s.is_empty());

    let mut img = Icon::with_fallback(&name, fallback.as_deref(), tint)?;
    if prop_bool(el, "antialiasing") == Some(false) {
        img = img.antialiasing(false);
    }
    if let Some(r) = style::f32_prop(el, "radius").or_else(|| dim_prop(ctx, el, "radius")) {
        img = img.radius(r);
    }
    // Same as Stack/Rectangle: `x:`/`y:` via dim_prop so expressions work
    // (e.g. `x: Window.width - 40`), not only numeric literals from `place()`.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let widget = img.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `Image(source, fillMode:, tint:, animated:)` — image widget. The source is
/// the positional arg or `source:`/`src:` (a `mocida://` URI resolves through
/// the bundle). `fillMode` accepts the full set (none/stretch/scale/tile/
/// center/fit/fitWidth/fitHeight/cover), `tint` recolors, `animated` plays GIFs.
fn build_image(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut source = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, el, "source"))
        .or_else(|| prop_string_value(ctx, el, "src"))
        .unwrap_or_default();
    if let Some(picked) = pick_srcset(ctx, el) {
        source = picked;
    }
    let source = image_source::resolve(&source, ctx.image_root);
    let fill = fill_mode_from(style::enum_member(el, "fillMode").as_deref());
    // Default tint must be transparent — opaque white was color-modding every
    // untinted Image to white (and looked like a broken Material icon).
    let tint = style::color_prop(el, "tint")
        .map(to_color)
        .unwrap_or(Color::TRANSPARENT);
    let animated = prop_bool(el, "animated").unwrap_or(false);
    let mut img = Image::new(&source, animated, fill, tint)?;
    // `cache:` toggles the in-memory cache for http/https sources (default on).
    if prop_bool(el, "cache") == Some(false) {
        img = img.cache(false);
    }
    // `antialiasing:` — smooth (linear) scaling, default on; set false for pixel art.
    if prop_bool(el, "antialiasing") == Some(false) {
        img = img.antialiasing(false);
    }
    if let Some(r) = style::f32_prop(el, "radius").or_else(|| dim_prop(ctx, el, "radius")) {
        img = img.radius(r);
    }
    let w = dim_prop(ctx, el, "width").unwrap_or(120.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(120.0);
    // Absolute placement must honour expression/bound `x:`/`y:` (Window.width,
    // signals, …). `place()` only reads numeric literals via f32_prop — that
    // left Image/Icon stuck at the flow cursor whenever a game HUD used
    // `x: Window.width - N`, so overlays looked "bagunçados" off-center.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let widget = img.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `Video("clip.mp4", width:, height:, fillMode:, autoplay:, loop:, muted:,
/// volume:)` — a hardware-decoded video surface (mocida's `UIVideo`). The
/// positional arg (or `source:`/`src:`) is the file path / `mocida://` bundle
/// key. `autoplay: true` starts playback immediately; `loop`, `muted` and
/// `volume` (0..1) tune it; `fillMode:` matches Image (stretch/scale/tile/
/// center). Defaults to a 320x180 box.
fn build_video(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let source = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, el, "source"))
        .or_else(|| prop_string_value(ctx, el, "src"))
        .unwrap_or_default();
    let mut video = Video::load(&source)?;
    if let Some(fm) = style::enum_member(el, "fillMode") {
        video = video.fill_mode(fill_mode_from(Some(&fm)));
    }
    // `loop` is a Mikasa keyword so it never reaches us as a prop name — accept
    // `repeat:` as the keyword-safe spelling (and still honour `loop:` for the
    // rare context where it does parse).
    if prop_bool(el, "loop")
        .or_else(|| prop_bool(el, "repeat"))
        .unwrap_or(false)
    {
        video = video.loop_playback(true);
    }
    if prop_bool(el, "muted").unwrap_or(false) {
        video = video.muted(true);
    }
    if let Some(v) = style::f32_prop(el, "volume") {
        video = video.volume(v);
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        video = video.radius(r);
    }
    if prop_bool(el, "autoplay").unwrap_or(false) {
        video.play();
    }
    let w = dim_prop(ctx, el, "width").unwrap_or(320.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(180.0);
    let (x, y) = place(el, layout, w, h);
    let widget = video.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// Named unit primitives → interleaved xyz + triangle indices.
/// Orientation lives on `UIMesh3D.yaw` / `.pitch` (live-animatable), not baked
/// into vertices — so a door leaf can swing without rebuilding the mesh.
/// Load a Wavefront OBJ (positions + triangle faces only) from disk.
/// Paths are resolved from the process cwd (game project root under mikasa).
fn mesh3d_load_obj(path: &str) -> Option<(Vec<f32>, Vec<u32>, Vec<f32>)> {
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("mui-runtime: Mesh3D OBJ open failed '{path}': {e}");
            return None;
        }
    };
    mesh3d_parse_obj(&text)
}

fn mesh3d_parse_obj(text: &str) -> Option<(Vec<f32>, Vec<u32>, Vec<f32>)> {
    let mut src_pos: Vec<[f32; 3]> = Vec::new();
    let mut src_uv: Vec<[f32; 2]> = Vec::new();
    let mut positions: Vec<f32> = Vec::new();
    let mut uvs: Vec<f32> = Vec::new();
    let mut indices: Vec<u32> = Vec::new();
    for line in text.lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mut parts = line.split_whitespace();
        let Some(tag) = parts.next() else { continue };
        match tag {
            "v" => {
                let x: f32 = parts.next()?.parse().ok()?;
                let y: f32 = parts.next()?.parse().ok()?;
                let z: f32 = parts.next()?.parse().ok()?;
                src_pos.push([x, y, z]);
            }
            "vt" => {
                let u: f32 = parts.next()?.parse().ok()?;
                let v: f32 = parts.next()?.parse().ok()?;
                src_uv.push([u, v]);
            }
            "f" => {
                let mut face: Vec<(u32, u32)> = Vec::new();
                for tok in parts {
                    let mut it = tok.split('/');
                    let raw: i32 = it.next()?.parse().ok()?;
                    let uv_raw: i32 = it.next().and_then(|s| s.parse().ok()).unwrap_or(0);
                    let nverts = src_pos.len() as i32;
                    let idx = if raw < 0 { nverts + raw } else { raw - 1 };
                    if idx < 0 {
                        return None;
                    }
                    let nuv = src_uv.len() as i32;
                    let uidx = if uv_raw == 0 {
                        0
                    } else if uv_raw < 0 {
                        nuv + uv_raw
                    } else {
                        uv_raw - 1
                    };
                    face.push((idx as u32, uidx.max(0) as u32));
                }
                if face.len() < 3 {
                    continue;
                }
                // One vertex per corner so a shared position can carry its own UV.
                let mut corner: Vec<u32> = Vec::new();
                for (pi, ui) in &face {
                    let p = src_pos.get(*pi as usize)?;
                    let uv = src_uv.get(*ui as usize).copied().unwrap_or([0.0, 0.0]);
                    let n = (positions.len() / 3) as u32;
                    positions.extend_from_slice(p);
                    uvs.extend_from_slice(&uv);
                    corner.push(n);
                }
                for i in 1..corner.len() - 1 {
                    indices.extend_from_slice(&[corner[0], corner[i], corner[i + 1]]);
                }
            }
            _ => {}
        }
    }
    if positions.is_empty() || indices.is_empty() {
        return None;
    }
    if src_uv.is_empty() {
        uvs.clear();
    }
    Some((positions, indices, uvs))
}

/// Minimal GLB loader: first mesh POSITION (float3) + indices.
/// Skinned clips are ignored — Mesh3D yaw/pitch still animates the mesh.
fn mesh3d_json_u32(obj: &str, key: &str) -> Option<u32> {
    let k = format!("\"{key}\"");
    let i = obj.find(&k)?;
    let after = &obj[i + k.len()..];
    let colon = after.find(':')?;
    let rest = after[colon + 1..].trim_start();
    let end = rest.find(|c: char| !c.is_ascii_digit()).unwrap_or(rest.len());
    rest[..end].parse().ok()
}

fn mesh3d_nth_object<'a>(json: &'a str, array_key: &str, index: usize) -> Option<&'a str> {
    let key = format!("\"{array_key}\"");
    let a0 = json.find(&key)?;
    let br = json[a0..].find('[')?;
    let mut depth = 0i32;
    let mut found = 0usize;
    let mut obj_start = None;
    for (i, ch) in json[a0 + br..].char_indices() {
        let abs = a0 + br + i;
        match ch {
            '[' => depth += 1,
            ']' => {
                depth -= 1;
                if depth == 0 {
                    break;
                }
            }
            '{' => {
                if depth == 1 {
                    obj_start = Some(abs);
                }
                depth += 1;
            }
            '}' => {
                depth -= 1;
                if depth == 1 {
                    if found == index {
                        return Some(&json[obj_start?..=abs]);
                    }
                    found += 1;
                }
            }
            _ => {}
        }
    }
    None
}

fn mesh3d_load_glb(path: &str) -> Option<(Vec<f32>, Vec<u32>)> {
    let bytes = match std::fs::read(path) {
        Ok(b) => b,
        Err(e) => {
            eprintln!("mui-runtime: Mesh3D GLB open failed '{path}': {e}");
            return None;
        }
    };
    if bytes.len() < 20 || &bytes[0..4] != b"glTF" {
        return None;
    }
    let mut o = 12usize;
    let mut json: Option<&str> = None;
    let mut bin: &[u8] = &[];
    while o + 8 <= bytes.len() {
        let len = u32::from_le_bytes(bytes[o..o + 4].try_into().ok()?) as usize;
        let ty = &bytes[o + 4..o + 8];
        let start = o + 8;
        let end = start.checked_add(len)?;
        if end > bytes.len() {
            break;
        }
        if ty == b"JSON" {
            json = std::str::from_utf8(&bytes[start..end]).ok();
        } else if ty == b"BIN\0" {
            bin = &bytes[start..end];
        }
        o = end;
    }
    let json = json?;
    let read_acc = |acc_i: usize| -> Option<(usize, usize, u32)> {
        let acc = mesh3d_nth_object(json, "accessors", acc_i)?;
        let view_i = mesh3d_json_u32(acc, "bufferView")? as usize;
        let count = mesh3d_json_u32(acc, "count")? as usize;
        let comp = mesh3d_json_u32(acc, "componentType")?;
        let acc_off = mesh3d_json_u32(acc, "byteOffset").unwrap_or(0) as usize;
        let view = mesh3d_nth_object(json, "bufferViews", view_i)?;
        let view_off = mesh3d_json_u32(view, "byteOffset").unwrap_or(0) as usize;
        Some((view_off + acc_off, count, comp))
    };
    let parse_index = |after: &str| -> Option<usize> {
        let colon = after.find(':')?;
        let rest = after[colon + 1..].trim_start();
        let end = rest.find(|c: char| !c.is_ascii_digit()).unwrap_or(rest.len());
        rest[..end].parse::<usize>().ok()
    };
    let mut positions = Vec::new();
    let mut indices = Vec::new();
    let mut base = 0u32;
    let mut search = 0usize;
    while let Some(rel) = json[search..].find("\"POSITION\"") {
        let at = search + rel;
        let Some(pos_acc) = parse_index(&json[at + "\"POSITION\"".len()..]) else {
            break;
        };
        let next_pos = json[at + 10..].find("\"POSITION\"").map(|n| at + 10 + n).unwrap_or(json.len());
        let idx_acc = json[at..next_pos].find("\"indices\"").and_then(|n| {
            parse_index(&json[at + n + "\"indices\"".len()..])
        });
        search = at + 10;
        let Some((pos_off, pos_count, comp)) = read_acc(pos_acc) else {
            continue;
        };
        if comp != 5126 || pos_count == 0 {
            continue;
        }
        if pos_off.checked_add(pos_count.checked_mul(12)?)? > bin.len() {
            continue;
        }
        for i in 0..pos_count {
            let p = pos_off + i * 12;
            positions.push(f32::from_le_bytes(bin[p..p + 4].try_into().ok()?));
            // glTF Y-up. This renderer draws +Y downward, so the mesh stands up.
            positions.push(-f32::from_le_bytes(bin[p + 4..p + 8].try_into().ok()?));
            positions.push(f32::from_le_bytes(bin[p + 8..p + 12].try_into().ok()?));
        }
        if let Some(ia) = idx_acc {
            let Some((ioff, icount, icomp)) = read_acc(ia) else {
                base += pos_count as u32;
                continue;
            };
            let stride = match icomp {
                5121 => 1usize,
                5123 => 2,
                5125 => 4,
                _ => {
                    base += pos_count as u32;
                    continue;
                }
            };
            if ioff.checked_add(icount * stride)? <= bin.len() {
                for i in 0..icount {
                    let p = ioff + i * stride;
                    let local = match stride {
                        1 => bin[p] as u32,
                        2 => u16::from_le_bytes(bin[p..p + 2].try_into().ok()?) as u32,
                        _ => u32::from_le_bytes(bin[p..p + 4].try_into().ok()?),
                    };
                    indices.push(base + local);
                }
            }
        } else {
            indices.extend(base..base + pos_count as u32);
        }
        base += pos_count as u32;
    }
    if positions.is_empty() || indices.len() < 3 {
        return None;
    }
    Some((positions, indices))
}

/// Axis-aligned minimum and maximum of a GLB mesh in renderer coordinates.
pub type GlbBounds = ([f32; 3], [f32; 3]);

fn glb_bounds_cache() -> &'static Mutex<HashMap<String, (u64, std::time::SystemTime, GlbBounds)>> {
    static CACHE: OnceLock<Mutex<HashMap<String, (u64, std::time::SystemTime, GlbBounds)>>> = OnceLock::new();
    CACHE.get_or_init(|| Mutex::new(HashMap::new()))
}

/// Bounds of a GLB in renderer coordinates, for project model validation and framing.
/// The cache is invalidated when a file changes and capped to avoid retaining
/// every model previewed during a long editor session.
pub fn project_glb_bounds(path: &str) -> Option<GlbBounds> {
    if let Some(model) = glb::project_model(path) {
        return Some(model.bounds);
    }
    let resolved = mesh3d_find_file(path)?;
    if !resolved.to_ascii_lowercase().ends_with(".glb") {
        return None;
    }
    let metadata = std::fs::metadata(&resolved).ok()?;
    let modified = metadata.modified().ok()?;
    if let Ok(cache) = glb_bounds_cache().lock() {
        if let Some((len, mtime, bounds)) = cache.get(&resolved) {
            if *len == metadata.len() && *mtime == modified {
                return Some(*bounds);
            }
        }
    }
    let (positions, _) = mesh3d_load_glb(&resolved)?;
    let mut low = [f32::INFINITY; 3];
    let mut high = [f32::NEG_INFINITY; 3];
    for vertex in positions.chunks_exact(3) {
        if vertex.iter().all(|value| value.is_finite()) {
            for axis in 0..3 {
                low[axis] = low[axis].min(vertex[axis]);
                high[axis] = high[axis].max(vertex[axis]);
            }
        }
    }
    if !low[0].is_finite() {
        return None;
    }
    let bounds = (low, high);
    if let Ok(mut cache) = glb_bounds_cache().lock() {
        if cache.len() >= 32 && !cache.contains_key(&resolved) {
            cache.clear();
        }
        cache.insert(resolved, (metadata.len(), modified, bounds));
    }
    Some(bounds)
}

struct MeshGeom {
    positions: Vec<f32>,
    indices: Vec<u32>,
    uvs: Vec<f32>,
    color: Option<(u8, u8, u8)>,
}

struct GltfDoor {
    parts: HashMap<String, MeshGeom>,
    clips: HashMap<String, Vec<(f32, f32)>>,
}

fn gltf_door_cache() -> &'static Mutex<HashMap<String, GltfDoor>> {
    static CACHE: OnceLock<Mutex<HashMap<String, GltfDoor>>> = OnceLock::new();
    CACHE.get_or_init(|| Mutex::new(HashMap::new()))
}

/// Soft cap so preview sessions that open many doors don't pin every mesh forever.
const GLTF_DOOR_CACHE_MAX: usize = 8;

fn gltf_door_order() -> &'static Mutex<Vec<String>> {
    static ORDER: OnceLock<Mutex<Vec<String>>> = OnceLock::new();
    ORDER.get_or_init(|| Mutex::new(Vec::new()))
}

fn gltf_door_cache_insert(path: String, door: GltfDoor) {
    if let (Ok(mut cache), Ok(mut order)) = (gltf_door_cache().lock(), gltf_door_order().lock()) {
        if let Some(i) = order.iter().position(|k| k == &path) {
            order.remove(i);
        }
        while cache.len() >= GLTF_DOOR_CACHE_MAX && !cache.contains_key(&path) {
            if let Some(victim) = order.first().cloned() {
                order.remove(0);
                cache.remove(&victim);
            } else {
                break;
            }
        }
        order.push(path.clone());
        cache.insert(path, door);
    }
}

fn json_string_field(obj: &str, key: &str) -> Option<String> {
    let k = format!("\"{key}\"");
    let i = obj.find(&k)?;
    let after = &obj[i + k.len()..];
    let colon = after.find(':')?;
    let rest = after[colon + 1..].trim_start();
    let rest = rest.strip_prefix('"')?;
    let end = rest.find('"')?;
    Some(rest[..end].to_string())
}

fn json_f32_array(obj: &str, key: &str) -> Option<Vec<f32>> {
    let k = format!("\"{key}\"");
    let i = obj.find(&k)?;
    let after = &obj[i + k.len()..];
    let b = after.find('[')?;
    let e = after[b..].find(']')?;
    let inner = &after[b + 1..b + e];
    let nums: Vec<f32> = inner
        .split(',')
        .filter_map(|s| s.trim().parse::<f32>().ok())
        .collect();
    if nums.is_empty() {
        None
    } else {
        Some(nums)
    }
}

fn json_u32_array(obj: &str, key: &str) -> Vec<u32> {
    let k = format!("\"{key}\"");
    let Some(i) = obj.find(&k) else {
        return Vec::new();
    };
    let after = &obj[i + k.len()..];
    let Some(b) = after.find('[') else {
        return Vec::new();
    };
    let Some(e) = after[b..].find(']') else {
        return Vec::new();
    };
    after[b + 1..b + e]
        .split(',')
        .filter_map(|s| s.trim().parse::<u32>().ok())
        .collect()
}

fn glb_chunks(bytes: &[u8]) -> Option<(&str, &[u8])> {
    if bytes.len() < 20 || &bytes[0..4] != b"glTF" {
        return None;
    }
    let mut o = 12usize;
    let mut json = None;
    let mut bin: &[u8] = &[];
    while o + 8 <= bytes.len() {
        let len = u32::from_le_bytes(bytes[o..o + 4].try_into().ok()?) as usize;
        let ty = &bytes[o + 4..o + 8];
        let start = o + 8;
        let end = start.checked_add(len)?;
        if end > bytes.len() {
            break;
        }
        if ty == b"JSON" {
            json = std::str::from_utf8(&bytes[start..end]).ok();
        } else if ty == b"BIN\0" {
            bin = &bytes[start..end];
        }
        o = end;
    }
    Some((json?, bin))
}

fn read_accessor_vec3(json: &str, bin: &[u8], acc_i: usize) -> Option<Vec<[f32; 3]>> {
    let acc = mesh3d_nth_object(json, "accessors", acc_i)?;
    let view_i = mesh3d_json_u32(acc, "bufferView")? as usize;
    let count = mesh3d_json_u32(acc, "count")? as usize;
    let comp = mesh3d_json_u32(acc, "componentType")?;
    let acc_off = mesh3d_json_u32(acc, "byteOffset").unwrap_or(0) as usize;
    let normalized = acc.contains("\"normalized\":true");
    let view = mesh3d_nth_object(json, "bufferViews", view_i)?;
    let view_off = mesh3d_json_u32(view, "byteOffset").unwrap_or(0) as usize;
    let tight = if comp == 5126 { 12usize } else { 6usize };
    let stride = mesh3d_json_u32(view, "byteStride").unwrap_or(tight as u32) as usize;
    let base = view_off + acc_off;
    if count == 0 || base.checked_add(count.saturating_sub(1) * stride + tight)? > bin.len() {
        return None;
    }
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let p = base + i * stride;
        let v = if comp == 5126 {
            [
                f32::from_le_bytes(bin[p..p + 4].try_into().ok()?),
                f32::from_le_bytes(bin[p + 4..p + 8].try_into().ok()?),
                f32::from_le_bytes(bin[p + 8..p + 12].try_into().ok()?),
            ]
        } else if comp == 5122 && normalized {
            let x = i16::from_le_bytes(bin[p..p + 2].try_into().ok()?) as f32 / 32767.0;
            let y = i16::from_le_bytes(bin[p + 2..p + 4].try_into().ok()?) as f32 / 32767.0;
            let z = i16::from_le_bytes(bin[p + 4..p + 6].try_into().ok()?) as f32 / 32767.0;
            [x, y, z]
        } else {
            return None;
        };
        out.push(v);
    }
    Some(out)
}

fn read_accessor_f32s(json: &str, bin: &[u8], acc_i: usize, width: usize) -> Option<Vec<f32>> {
    let acc = mesh3d_nth_object(json, "accessors", acc_i)?;
    let view_i = mesh3d_json_u32(acc, "bufferView")? as usize;
    let count = mesh3d_json_u32(acc, "count")? as usize;
    let comp = mesh3d_json_u32(acc, "componentType")?;
    if comp != 5126 {
        return None;
    }
    let acc_off = mesh3d_json_u32(acc, "byteOffset").unwrap_or(0) as usize;
    let view = mesh3d_nth_object(json, "bufferViews", view_i)?;
    let view_off = mesh3d_json_u32(view, "byteOffset").unwrap_or(0) as usize;
    let stride = mesh3d_json_u32(view, "byteStride").unwrap_or((width * 4) as u32) as usize;
    let base = view_off + acc_off;
    let bytes = count * width * 4;
    if stride == width * 4 {
        if base.checked_add(bytes)? > bin.len() {
            return None;
        }
    } else if count > 0 && base + (count - 1) * stride + width * 4 > bin.len() {
        return None;
    }
    let mut out = Vec::with_capacity(count * width);
    for i in 0..count {
        let p = base + i * stride;
        for k in 0..width {
            let q = p + k * 4;
            out.push(f32::from_le_bytes(bin[q..q + 4].try_into().ok()?));
        }
    }
    Some(out)
}

/// Yaw in degrees for our hinge: positive swings the free edge inward
/// (the glTF clip stores the opposite sign).
fn quat_hinge_yaw(x: f32, y: f32, z: f32, w: f32) -> f32 {
    let sy = 2.0 * (w * y - z * x);
    let cy = 1.0 - 2.0 * (x * x + y * y);
    -sy.atan2(cy).to_degrees()
}

fn push_part(
    parts: &mut HashMap<String, MeshGeom>,
    key: &str,
    pos: Vec<f32>,
    uvs: Vec<f32>,
    color: (u8, u8, u8),
) {
    let n = (pos.len() / 3) as u32;
    let idx: Vec<u32> = (0..n).collect();
    if let Some(existing) = parts.get_mut(key) {
        let base = (existing.positions.len() / 3) as u32;
        existing.positions.extend(pos);
        existing.uvs.extend(uvs);
        existing.indices.extend(idx.into_iter().map(|i| i + base));
    } else {
        parts.insert(
            key.to_string(),
            MeshGeom {
                positions: pos,
                indices: idx,
                uvs,
                color: Some(color),
            },
        );
    }
}

fn load_gltf_door(path: &str) -> Option<GltfDoor> {
    if let Ok(cache) = gltf_door_cache().lock() {
        if let Some(hit) = cache.get(path) {
            return Some(GltfDoor {
                parts: hit
                    .parts
                    .iter()
                    .map(|(k, v)| {
                        (
                            k.clone(),
                            MeshGeom {
                                positions: v.positions.clone(),
                                indices: v.indices.clone(),
                                uvs: v.uvs.clone(),
                                color: v.color,
                            },
                        )
                    })
                    .collect(),
                clips: hit.clips.clone(),
            });
        }
    }
    let bytes = std::fs::read(path).ok()?;
    let (json, bin) = glb_chunks(&bytes)?;
    let mut nodes = Vec::new();
    for i in 0..64 {
        let Some(obj) = mesh3d_nth_object(json, "nodes", i) else {
            break;
        };
        let t = json_f32_array(obj, "translation").unwrap_or_else(|| vec![0.0, 0.0, 0.0]);
        let s = json_f32_array(obj, "scale").unwrap_or_else(|| vec![1.0, 1.0, 1.0]);
        nodes.push((
            json_string_field(obj, "name").unwrap_or_default(),
            mesh3d_json_u32(obj, "mesh").map(|n| n as usize),
            json_u32_array(obj, "children"),
            [t.first().copied().unwrap_or(0.0), t.get(1).copied().unwrap_or(0.0), t.get(2).copied().unwrap_or(0.0)],
            [s.first().copied().unwrap_or(1.0), s.get(1).copied().unwrap_or(1.0), s.get(2).copied().unwrap_or(1.0)],
        ));
    }
    if nodes.is_empty() {
        return None;
    }
    let mut parent = vec![None; nodes.len()];
    for (i, n) in nodes.iter().enumerate() {
        for c in &n.2 {
            if (*c as usize) < parent.len() {
                parent[*c as usize] = Some(i);
            }
        }
    }
    let mut hinge: Option<usize> = None;
    let mut clips: HashMap<String, Vec<(f32, f32)>> = HashMap::new();
    for i in 0..8 {
        let Some(anim) = mesh3d_nth_object(json, "animations", i) else {
            break;
        };
        let name = json_string_field(anim, "name").unwrap_or_else(|| format!("clip{i}"));
        let input = mesh3d_json_u32(anim, "input")? as usize;
        let output = mesh3d_json_u32(anim, "output")? as usize;
        if hinge.is_none() {
            hinge = mesh3d_json_u32(anim, "node").map(|n| n as usize);
        }
        let times = read_accessor_f32s(json, bin, input, 1)?;
        let quats = read_accessor_f32s(json, bin, output, 4)?;
        let mut keys = Vec::new();
        let n = times.len().min(quats.len() / 4);
        for k in 0..n {
            let q = &quats[k * 4..k * 4 + 4];
            keys.push((times[k], quat_hinge_yaw(q[0], q[1], q[2], q[3])));
        }
        clips.insert(name, keys);
    }
    let hinge_i = hinge.unwrap_or(usize::MAX);
    fn world(nodes: &[(String, Option<usize>, Vec<u32>, [f32; 3], [f32; 3])], parent: &[Option<usize>], i: usize) -> ([f32; 3], [f32; 3]) {
        let t = nodes[i].3;
        let s = nodes[i].4;
        if let Some(p) = parent[i] {
            let (pt, ps) = world(nodes, parent, p);
            (
                [pt[0] + ps[0] * t[0], pt[1] + ps[1] * t[1], pt[2] + ps[2] * t[2]],
                [ps[0] * s[0], ps[1] * s[1], ps[2] * s[2]],
            )
        } else {
            (t, s)
        }
    }
    let hinge_t = if hinge_i < nodes.len() {
        world(&nodes, &parent, hinge_i).0
    } else {
        [0.0, 0.0, 0.0]
    };
    let mut mats: Vec<(u8, u8, u8, String)> = Vec::new();
    for i in 0..16 {
        let Some(mat) = mesh3d_nth_object(json, "materials", i) else {
            break;
        };
        let name = json_string_field(mat, "name").unwrap_or_else(|| "part".into());
        let f = json_f32_array(mat, "baseColorFactor").unwrap_or_else(|| vec![0.55, 0.38, 0.22, 1.0]);
        let c = |i: usize| (f.get(i).copied().unwrap_or(0.5).clamp(0.0, 1.0) * 255.0) as u8;
        mats.push((c(0), c(1), c(2), name));
    }
    let mut parts: HashMap<String, MeshGeom> = HashMap::new();
    for (i, node) in nodes.iter().enumerate() {
        let Some(mesh_i) = node.1 else { continue };
        let Some(mesh) = mesh3d_nth_object(json, "meshes", mesh_i) else { continue };
        let pos_acc = {
            let tag = "\"POSITION\"";
            let Some(p) = mesh.find(tag) else { continue };
            let after = &mesh[p + tag.len()..];
            let Some(colon) = after.find(':') else { continue };
            let rest = after[colon + 1..].trim_start();
            let end = rest.find(|c: char| !c.is_ascii_digit()).unwrap_or(rest.len());
            let Ok(n) = rest[..end].parse::<usize>() else { continue };
            n
        };
        let Some(raw) = read_accessor_vec3(json, bin, pos_acc) else { continue };
        let mat_i = mesh3d_json_u32(mesh, "material").unwrap_or(0) as usize;
        let (cr, cg, cb, mat_name) = mats.get(mat_i).cloned().unwrap_or((140, 96, 56, "part".into()));
        let (wt, ws) = world(&nodes, &parent, i);
        let mut under = false;
        let mut c = Some(i);
        while let Some(k) = c {
            if k == hinge_i {
                under = true;
                break;
            }
            c = parent[k];
        }
        let mut pos = Vec::with_capacity(raw.len() * 3);
        let mut uvs = Vec::with_capacity(raw.len() * 2);
        for v in &raw {
            let wx = wt[0] + ws[0] * v[0];
            let wy = wt[1] + ws[1] * v[1];
            let wz = wt[2] + ws[2] * v[2];
            let (x, y, z) = if under {
                (wx - hinge_t[0], -(wy - hinge_t[1]), wz - hinge_t[2])
            } else {
                (wx, -wy, wz)
            };
            pos.extend_from_slice(&[x, y, z]);
            let u = ((wx + 0.72) / 1.44).clamp(0.0, 1.0);
            let vv = (1.0 - (wy / 2.45)).clamp(0.0, 1.0);
            uvs.extend_from_slice(&[u, vv]);
        }
        let group = if under { "door" } else { "frame" };
        let color = (cr, cg, cb);
        push_part(&mut parts, &format!("{group}/{mat_name}"), pos.clone(), uvs.clone(), color);
        push_part(&mut parts, group, pos, uvs, color);
    }
    if parts.is_empty() {
        return None;
    }
    eprintln!(
        "mui-runtime: door '{path}' parts {} clips {}",
        parts.len(),
        clips.len()
    );
    let stored = GltfDoor {
        parts: parts
            .iter()
            .map(|(k, v)| {
                (
                    k.clone(),
                    MeshGeom {
                        positions: v.positions.clone(),
                        indices: v.indices.clone(),
                        uvs: v.uvs.clone(),
                        color: v.color,
                    },
                )
            })
            .collect(),
        clips: clips.clone(),
    };
    gltf_door_cache_insert(path.to_string(), stored);
    Some(GltfDoor { parts, clips })
}

fn mesh3d_find_file(shape: &str) -> Option<String> {
    let s = shape.trim();
    let mut candidates = vec![s.to_string(), format!("assets/models/{s}")];
    if let Ok(cwd) = std::env::current_dir() {
        candidates.push(cwd.join(s).to_string_lossy().into_owned());
        candidates.push(cwd.join("assets/models").join(s).to_string_lossy().into_owned());
    }
    if let Ok(root) = std::env::var("MOCIDAD_PROJECT") {
        let root = std::path::PathBuf::from(root);
        candidates.push(root.join(s).to_string_lossy().into_owned());
        candidates.push(root.join("assets/models").join(s).to_string_lossy().into_owned());
    }
    candidates.into_iter().find(|p| std::path::Path::new(p).is_file())
}

fn mesh3d_clip_yaw(path: &str, clip: &str, time_ms: f32) -> Option<f32> {
    let cache = gltf_door_cache().lock().ok()?;
    let asset = cache.get(path)?;
    let keys = asset.clips.get(clip).or_else(|| asset.clips.values().next())?;
    if keys.is_empty() {
        return Some(0.0);
    }
    let t = time_ms / 1000.0;
    if t <= keys[0].0 {
        return Some(keys[0].1);
    }
    for w in keys.windows(2) {
        if t <= w[1].0 {
            let span = w[1].0 - w[0].0;
            let u = if span > 0.0001 { (t - w[0].0) / span } else { 0.0 };
            return Some(w[0].1 + (w[1].1 - w[0].1) * u);
        }
    }
    Some(keys.last().map(|k| k.1).unwrap_or(0.0))
}

fn mesh3d_resolve_geometry(shape: &str, part: Option<&str>) -> Option<MeshGeom> {
    let s = shape.trim();
    let lower = s.to_ascii_lowercase();
    if let Some(part_name) = part {
        if let Some(path) = mesh3d_find_file(s) {
            if path.to_ascii_lowercase().ends_with(".glb") {
                if let Some(asset) = load_gltf_door(&path) {
                    if let Some(geom) = asset.parts.get(part_name) {
                        return Some(MeshGeom {
                            positions: geom.positions.clone(),
                            indices: geom.indices.clone(),
                            uvs: geom.uvs.clone(),
                            color: geom.color,
                        });
                    }
                    eprintln!("mui-runtime: Mesh3D part '{part_name}' missing in '{path}'");
                }
            }
        }
    }
    let is_mesh_file = lower.ends_with(".obj")
        || lower.ends_with(".glb")
        || lower.ends_with(".gltf")
        || lower == "interior_door"
        || lower == "kenney_doorway";
    if is_mesh_file {
        let mut candidates: Vec<String> = match lower.as_str() {
            "interior_door" => vec![
                "assets/models/interior_door.obj".into(),
                "assets/models/interior_door.glb".into(),
            ],
            "kenney_doorway" => vec![
                "assets/models/kenney_doorway.obj".into(),
                "assets/models/kenney_doorway.glb".into(),
            ],
            _ => vec![s.to_string(), format!("assets/models/{s}")],
        };
        if let Ok(cwd) = std::env::current_dir() {
            for rel in [
                "assets/models/kenney_doorway.obj",
                "assets/models/interior_door.obj",
                s,
                &format!("assets/models/{s}"),
            ] {
                candidates.push(cwd.join(rel).to_string_lossy().into_owned());
            }
        }
        for path in candidates {
            let pl = path.to_ascii_lowercase();
            let loaded = if pl.ends_with(".glb") {
                mesh3d_load_glb(&path).map(|(p, i)| (p, i, Vec::new()))
            } else if pl.ends_with(".gltf") {
                None // external .gltf+bin not supported yet — use .glb or .obj
            } else {
                mesh3d_load_obj(&path)
            };
            if let Some(mesh) = loaded {
                eprintln!(
                    "mui-runtime: Mesh3D loaded '{path}' ({} floats)",
                    mesh.0.len()
                );
                return Some(MeshGeom {
                    positions: mesh.0,
                    indices: mesh.1,
                    uvs: mesh.2,
                    color: None,
                });
            }
        }
        eprintln!("mui-runtime: Mesh3D asset not found for shape '{s}'");
    }
    mesh3d_primitive(s).map(|(positions, indices)| MeshGeom {
        positions,
        indices,
        uvs: Vec::new(),
        color: None,
    })
}

fn mesh3d_primitive(shape: &str) -> Option<(Vec<f32>, Vec<u32>)> {
    let push = |out: &mut Vec<f32>, p: [f32; 3]| {
        out.extend_from_slice(&p);
    };
    match shape.to_ascii_lowercase().as_str() {
        "box" | "cube" => {
            // Unit cube centered at origin. Faces ordered for painter sort.
            let c: [[f32; 3]; 8] = [
                [-0.5, -0.5, -0.5],
                [0.5, -0.5, -0.5],
                [0.5, 0.5, -0.5],
                [-0.5, 0.5, -0.5],
                [-0.5, -0.5, 0.5],
                [0.5, -0.5, 0.5],
                [0.5, 0.5, 0.5],
                [-0.5, 0.5, 0.5],
            ];
            let mut pos = Vec::with_capacity(24);
            for p in c {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 1, 2, 0, 2, 3, // -Z
                5, 4, 7, 5, 7, 6, // +Z
                4, 0, 3, 4, 3, 7, // -X
                1, 5, 6, 1, 6, 2, // +X
                3, 2, 6, 3, 6, 7, // +Y
                4, 5, 1, 4, 1, 0, // -Y
            ];
            Some((pos, idx))
        }
        // Door leaf hinged on X=0 (left edge) — yaw swings it open.
        "door" | "door_leaf" | "doorleaf" => {
            let c: [[f32; 3]; 8] = [
                [0.0, -0.5, -0.035],
                [1.0, -0.5, -0.035],
                [1.0, 0.5, -0.035],
                [0.0, 0.5, -0.035],
                [0.0, -0.5, 0.035],
                [1.0, -0.5, 0.035],
                [1.0, 0.5, 0.035],
                [0.0, 0.5, 0.035],
            ];
            let mut pos = Vec::with_capacity(24);
            for p in c {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 1, 2, 0, 2, 3, // -Z face
                5, 4, 7, 5, 7, 6, // +Z face
                4, 0, 3, 4, 3, 7, // hinge (-X)
                1, 5, 6, 1, 6, 2, // latch (+X)
                3, 2, 6, 3, 6, 7, // top
                4, 5, 1, 4, 1, 0, // bottom
            ];
            Some((pos, idx))
        }
        "pyramid" | "cone" => {
            let tip = [0.0, 0.55, 0.0];
            let base: [[f32; 3]; 4] = [
                [-0.5, -0.45, -0.5],
                [0.5, -0.45, -0.5],
                [0.5, -0.45, 0.5],
                [-0.5, -0.45, 0.5],
            ];
            let mut pos = Vec::with_capacity(15);
            push(&mut pos, tip);
            for p in base {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 1, 2, // front
                0, 2, 3, // right
                0, 3, 4, // back
                0, 4, 1, // left
                1, 4, 3, 1, 3, 2, // base
            ];
            Some((pos, idx))
        }
        "plane" | "quad" | "ground" => {
            let c: [[f32; 3]; 4] = [
                [-0.5, 0.0, -0.5],
                [0.5, 0.0, -0.5],
                [0.5, 0.0, 0.5],
                [-0.5, 0.0, 0.5],
            ];
            let mut pos = Vec::with_capacity(12);
            for p in c {
                push(&mut pos, p);
            }
            let idx = vec![0, 1, 2, 0, 2, 3];
            Some((pos, idx))
        }
        // Dual-pyramid octahedron — reads as a solid "gem" in the painter path.
        "octahedron" | "diamond" | "gem" => {
            let verts: [[f32; 3]; 6] = [
                [0.0, 0.6, 0.0],
                [0.0, -0.6, 0.0],
                [0.55, 0.0, 0.0],
                [-0.55, 0.0, 0.0],
                [0.0, 0.0, 0.55],
                [0.0, 0.0, -0.55],
            ];
            let mut pos = Vec::with_capacity(18);
            for p in verts {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 2, 4, 0, 4, 3, 0, 3, 5, 0, 5, 2, // upper
                1, 4, 2, 1, 3, 4, 1, 5, 3, 1, 2, 5, // lower
            ];
            Some((pos, idx))
        }
        _ => None,
    }
}


/// Walk Scene3D children, expanding `if` / `for` so scene meshes can be driven
/// by list signals (e.g. `for mesh in scene3d_meshes { Mesh3D(...) }`).
#[derive(Default)]
struct EditorMeshTextures {
    embedded: HashMap<(usize, bool, u32), (Rc<[u8]>, i32)>,
    external: HashMap<String, i32>,
}

/// Resolve a user-selected project texture once per viewport, without permitting
/// absolute paths or symlinks outside the project. The native scene owns the
/// decoded pixels after AddTexture returns.
fn editor_albedo(ctx: &Ctx, child: &Element, scene: *mut mocida::sys::UIScene3D,
                 cache: &mut EditorMeshTextures) -> Option<i32> {
    let relative = prop_string_value(ctx, child, "albedo")?;
    let file = glb::project_asset(&relative)?;
    let key = file.to_string_lossy().into_owned();
    if let Some(&slot) = cache.external.get(&key) { return Some(slot); }
    let bytes = std::fs::read(file).ok()?;
    let slot = unsafe { mocida::sys::UIScene3D_AddTexture(scene, bytes.as_ptr().cast(), bytes.len(), false, -1.0) };
    if slot < 0 { return None; }
    cache.external.insert(key, slot);
    Some(slot)
}


fn mesh3d_rotate(p: [f32; 3], yaw_deg: f32, pitch_deg: f32) -> [f32; 3] {
    let yr = yaw_deg.to_radians();
    let pr = pitch_deg.to_radians();
    let (ys, yc) = (yr.sin(), yr.cos());
    let (ps, pc) = (pr.sin(), pr.cos());
    // Yaw around Y, then pitch around X.
    let x1 = p[0] * yc + p[2] * ys;
    let z1 = -p[0] * ys + p[2] * yc;
    let y2 = p[1] * pc - z1 * ps;
    let z2 = p[1] * ps + z1 * pc;
    [x1, y2, z2]
}

/// Named unit primitives → interleaved xyz + triangle indices.
fn editor_mesh3d_primitive(shape: &str, yaw: f32, pitch: f32) -> Option<(Vec<f32>, Vec<u32>)> {
    let rot = |p: [f32; 3]| mesh3d_rotate(p, yaw, pitch);
    let push = |out: &mut Vec<f32>, p: [f32; 3]| {
        let q = rot(p);
        out.extend_from_slice(&q);
    };
    match shape.to_ascii_lowercase().as_str() {
        "box" | "cube" => {
            // Unit cube centered at origin. Faces ordered for painter sort.
            let c: [[f32; 3]; 8] = [
                [-0.5, -0.5, -0.5],
                [0.5, -0.5, -0.5],
                [0.5, 0.5, -0.5],
                [-0.5, 0.5, -0.5],
                [-0.5, -0.5, 0.5],
                [0.5, -0.5, 0.5],
                [0.5, 0.5, 0.5],
                [-0.5, 0.5, 0.5],
            ];
            let mut pos = Vec::with_capacity(24);
            for p in c {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 1, 2, 0, 2, 3, // -Z
                5, 4, 7, 5, 7, 6, // +Z
                4, 0, 3, 4, 3, 7, // -X
                1, 5, 6, 1, 6, 2, // +X
                3, 2, 6, 3, 6, 7, // +Y
                4, 5, 1, 4, 1, 0, // -Y
            ];
            Some((pos, idx))
        }
        "pyramid" | "cone" => {
            let tip = [0.0, 0.55, 0.0];
            let base: [[f32; 3]; 4] = [
                [-0.5, -0.45, -0.5],
                [0.5, -0.45, -0.5],
                [0.5, -0.45, 0.5],
                [-0.5, -0.45, 0.5],
            ];
            let mut pos = Vec::with_capacity(15);
            push(&mut pos, tip);
            for p in base {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 1, 2, // front
                0, 2, 3, // right
                0, 3, 4, // back
                0, 4, 1, // left
                1, 4, 3, 1, 3, 2, // base
            ];
            Some((pos, idx))
        }
        "plane" | "quad" | "ground" => {
            let c: [[f32; 3]; 4] = [
                [-0.5, 0.0, -0.5],
                [0.5, 0.0, -0.5],
                [0.5, 0.0, 0.5],
                [-0.5, 0.0, 0.5],
            ];
            let mut pos = Vec::with_capacity(12);
            for p in c {
                push(&mut pos, p);
            }
            let idx = vec![0, 1, 2, 0, 2, 3];
            Some((pos, idx))
        }
        // Dual-pyramid octahedron — reads as a solid "gem" in the painter path.
        "octahedron" | "diamond" | "gem" => {
            let verts: [[f32; 3]; 6] = [
                [0.0, 0.6, 0.0],
                [0.0, -0.6, 0.0],
                [0.55, 0.0, 0.0],
                [-0.55, 0.0, 0.0],
                [0.0, 0.0, 0.55],
                [0.0, 0.0, -0.55],
            ];
            let mut pos = Vec::with_capacity(18);
            for p in verts {
                push(&mut pos, p);
            }
            let idx = vec![
                0, 2, 4, 0, 4, 3, 0, 3, 5, 0, 5, 2, // upper
                1, 4, 2, 1, 3, 4, 1, 5, 3, 1, 2, 5, // lower
            ];
            Some((pos, idx))
        }
        _ => None,
    }
}

fn add_editor_mesh(ctx: &mut Ctx, child: &Element, scene: &mut Scene3D,
                   mesh_textures: &mut EditorMeshTextures) -> Result<()> {
    let shape = child
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, child, "shape"))
        .or_else(|| prop_string_value(ctx, child, "primitive"))
        .or_else(|| style::enum_member(child, "shape"))
        .unwrap_or_else(|| "box".into());
    let yaw = dim_prop(ctx, child, "yaw")
        .or_else(|| dim_prop(ctx, child, "rotation"))
        .unwrap_or(35.0);
    let pitch = dim_prop(ctx, child, "pitch").unwrap_or(-22.0);
    /* Orthographic editor projects with previewYaw. Bake pitch only so orbit /
       gizmo can update yaw live without rematerializing GLB parts. */
    let orthographic = unsafe {
        mocida::sys::UIScene3D_GetMode(scene.as_ptr())
            == mocida::sys::UIGfxMode(GfxMode::Orthographic as _)
    };
    let bake_yaw = if orthographic { 0.0 } else { yaw };
    let bake_pitch = if orthographic { 0.0 } else { pitch };
    let id = prop_string_value(ctx, child, "pickId")
        .and_then(|id| std::ffi::CString::new(id).ok());
    let mut move_target = prop_bool(child, "moveTarget").unwrap_or(false);
    let x = dim_prop(ctx, child, "x").unwrap_or(0.0);
    let y = dim_prop(ctx, child, "y").unwrap_or(0.0);
    let z = dim_prop(ctx, child, "z")
        .or_else(|| dim_prop(ctx, child, "depth"))
        .unwrap_or(0.0);
    let scale = dim_prop(ctx, child, "scale").unwrap_or(48.0);
    let tint = style::color_prop(child, "color")
        .or_else(|| style::color_prop(child, "tint"))
        .map(to_color);
    let visible = prop_bool(child, "visible").unwrap_or(true);
    let raw_scene = scene.as_ptr();
    // Local helper (not a long-lived closure) so later `scene.mesh_*` calls compile.
    fn add_mesh(
        scene: &mut Scene3D,
        id: &Option<std::ffi::CString>,
        move_target: &mut bool,
        x: f32,
        y: f32,
        z: f32,
        scale: f32,
        visible: bool,
        positions: &[f32],
        indices: &[u32],
        color: Color,
    ) -> Result<usize> {
        let idx = scene.add_mesh(positions, Some(indices))?;
        if let Some(id) = id {
            unsafe { mocida::sys::UIScene3D_SetMeshPickId(scene.as_ptr(), idx as i32, id.as_ptr()) };
        }
        if *move_target {
            unsafe { mocida::sys::UIScene3D_SetTransformTarget(scene.as_ptr(), idx as i32) };
            *move_target = false;
        }
        scene.mesh_position(idx, x, y, z).mesh_scale(idx, scale);
        scene.mesh_color(idx, color);
        scene.mesh_visible(idx, visible);
        Ok(idx)
    }
    let override_texture = editor_albedo(ctx, child, raw_scene, mesh_textures);
    let model = prop_string_value(ctx, child, "model").filter(|path| !path.is_empty())
        .or_else(|| shape.to_ascii_lowercase().ends_with(".glb").then(|| shape.clone()));
    if let Some(model_path) = &model {
        if let Some(model) = glb::project_model(model_path) {
            let name = prop_string_value(ctx, child, "part").unwrap_or_default();
            let tint = tint.unwrap_or(Color::WHITE);
            // Match the editor's frame bounds for Y-down OBJ projects. Reflect
            // at upload time so the cached model can also serve Y-up views.
            let flip_y = prop_bool(child, "flipModelY").unwrap_or(false);
            let orient = |mut point: [f32; 3]| {
                if flip_y { point[1] = -point[1]; }
                mesh3d_rotate(point, bake_yaw, bake_pitch)
            };
            for part in model.parts.iter().filter(|part| part.matches(&name)) {
                let positions: Vec<_> = part.positions.iter().copied().flat_map(orient).collect();
                let mut indices = std::borrow::Cow::Borrowed(part.indices.as_slice());
                if flip_y {
                    for face in indices.to_mut().chunks_exact_mut(3) { face.swap(1, 2); }
                }
                let color = Color::rgba(
                    part.color.r * tint.r / 255, part.color.g * tint.g / 255,
                    part.color.b * tint.b / 255, part.color.a * tint.a,
                );
                let idx = add_mesh(
                    scene, &id, &mut move_target, x, y, z, scale, visible,
                    &positions, &indices, color,
                )?;
                if orthographic {
                    let mesh = unsafe { mocida::sys::UIScene3D_MeshAt(raw_scene, idx as i32) };
                    if !mesh.is_null() {
                        unsafe { (*mesh).previewYaw = yaw.to_radians() };
                    }
                }
                let normals: Option<Vec<_>> = part.normals.as_ref().map(|normals| {
                    normals.iter().copied().flat_map(orient).collect()
                });
                unsafe {
                    mocida::sys::UIScene3D_SetViewportMeshNormals(
                        raw_scene, idx as i32,
                        normals.as_ref().map_or(std::ptr::null(), |normals| normals.as_ptr()),
                        part.cull_back_faces,
                    );
                }
                if let Some(slot) = override_texture.filter(|_| !part.uv.is_empty()) {
                    unsafe { mocida::sys::UIScene3D_SetMeshTexture(raw_scene, idx as i32, slot, part.uv.as_ptr()) };
                } else if let Some(texture) = &part.texture {
                    let key = (texture.image.as_ptr() as usize, texture.force_opaque, texture.cutoff.to_bits());
                    let (_, slot) = mesh_textures.embedded.entry(key).or_insert_with(|| {
                        let slot = unsafe { mocida::sys::UIScene3D_AddTexture(
                            raw_scene, texture.image.as_ptr().cast(), texture.image.len(),
                            texture.force_opaque, texture.cutoff,
                        ) };
                        (texture.image.clone(), slot)
                    });
                    if *slot >= 0 {
                        unsafe { mocida::sys::UIScene3D_SetMeshTexture(raw_scene, idx as i32, *slot, texture.uv.as_ptr()) };
                    }
                }
                let metallic = dim_prop(ctx, child, "metallic").unwrap_or(part.metallic);
                let roughness = dim_prop(ctx, child, "roughness").unwrap_or(part.roughness);
                let casts = prop_bool(child, "castsShadow")
                    .or_else(|| prop_bool(child, "casts_shadow"))
                    .unwrap_or(true);
                scene.mesh_material(idx, metallic, roughness, casts);
                let mut add_tex = |texture: &glb::PartTexture| -> i32 {
                    let key = (texture.image.as_ptr() as usize, texture.force_opaque, texture.cutoff.to_bits());
                    let (_, slot) = mesh_textures.embedded.entry(key).or_insert_with(|| {
                        let slot = unsafe { mocida::sys::UIScene3D_AddTexture(
                            raw_scene, texture.image.as_ptr().cast(), texture.image.len(),
                            texture.force_opaque, texture.cutoff,
                        ) };
                        (texture.image.clone(), slot)
                    });
                    *slot
                };
                let mr = part.metallic_roughness.as_ref().map(|tex| add_tex(tex)).filter(|&s| s >= 0);
                let nrm = part.normal_map.as_ref().map(|tex| add_tex(tex)).filter(|&s| s >= 0);
                let ao = part.occlusion.as_ref().map(|tex| add_tex(tex)).filter(|&s| s >= 0);
                if part.texture.is_none() && (override_texture.is_none() || part.uv.is_empty()) {
                    let uv_src = part
                        .metallic_roughness
                        .as_ref()
                        .or(part.normal_map.as_ref())
                        .or(part.occlusion.as_ref());
                    if let Some(tex) = uv_src {
                        unsafe {
                            mocida::sys::UIScene3D_SetMeshTexture(
                                raw_scene,
                                idx as i32,
                                -1,
                                tex.uv.as_ptr(),
                            );
                        }
                    }
                }
                if mr.is_some() || nrm.is_some() || ao.is_some() {
                    scene.mesh_maps(idx, mr, nrm, ao);
                }
                if let Some(tangents) = &part.tangents {
                    let flat: Vec<f32> = tangents.iter().flat_map(|t| t.iter().copied()).collect();
                    if !flat.is_empty() {
                        scene.mesh_tangents(idx, &flat);
                    }
                }
            }
            return Ok(());
        }
        eprintln!("[mui] could not load viewport model {model_path}");
    }
    if let Some((mut positions, mut indices)) = editor_mesh3d_primitive(&shape, bake_yaw, bake_pitch) {
        let mut primitive_uv = Vec::new();
        if override_texture.is_some() {
            // Expand indexed corners: a cube corner has different UVs on each
            // face, so shared vertices cannot represent a proper box unwrap.
            if let Some((base, base_indices)) = editor_mesh3d_primitive(&shape, 0.0, 0.0) {
                let mut expanded = Vec::with_capacity(base_indices.len() * 3);
                for triangle in base_indices.chunks_exact(3) {
                    let point = |i: u32| [base[i as usize * 3], base[i as usize * 3 + 1], base[i as usize * 3 + 2]];
                    let [a, b, c] = [point(triangle[0]), point(triangle[1]), point(triangle[2])];
                    let u = [b[0]-a[0], b[1]-a[1], b[2]-a[2]];
                    let v = [c[0]-a[0], c[1]-a[1], c[2]-a[2]];
                    let normal = [(u[1]*v[2]-u[2]*v[1]).abs(), (u[2]*v[0]-u[0]*v[2]).abs(), (u[0]*v[1]-u[1]*v[0]).abs()];
                    for point in [a, b, c] {
                        let uv = if normal[1] >= normal[0] && normal[1] >= normal[2] { [point[0]+0.5, point[2]+0.5] }
                            else if normal[0] >= normal[2] { [point[2]+0.5, 0.5-point[1]] }
                            else { [point[0]+0.5, 0.5-point[1]] };
                        primitive_uv.extend_from_slice(&uv);
                        expanded.extend_from_slice(&mesh3d_rotate(point, bake_yaw, bake_pitch));
                    }
                }
                indices = (0..(expanded.len() / 3) as u32).collect();
                positions = expanded;
            }
        }
        let idx = add_mesh(
            scene, &id, &mut move_target, x, y, z, scale, visible,
            &positions, &indices, tint.unwrap_or(Color::rgb(220, 220, 220)),
        )?;
        if let Some(slot) = override_texture.filter(|_| !primitive_uv.is_empty()) {
            unsafe { mocida::sys::UIScene3D_SetMeshTexture(raw_scene, idx as i32, slot, primitive_uv.as_ptr()) };
        }
        if orthographic {
            let mesh = unsafe { mocida::sys::UIScene3D_MeshAt(raw_scene, idx as i32) };
            if !mesh.is_null() {
                unsafe { (*mesh).previewYaw = yaw.to_radians() };
            }
        }
    }

    Ok(())
}

fn scene3d_walk_nodes(
    world: &mut world_scene::World,
    ctx: &mut Ctx,
    nodes: &[Node],
    scene: &mut Scene3D,
    lib: &mut ShaderLibrary,
    mesh_yaw_binds: &mut Vec<(Element, usize, Option<String>, Option<String>)>,
    mesh_textures: &mut EditorMeshTextures,
) -> Result<()> {
    for node in nodes {
        match node {
            Node::Element(child) => {
                scene3d_add_element(world, ctx, child, scene, lib, mesh_yaw_binds, mesh_textures)?;
            }
            Node::If {
                cond_raw,
                then,
                els,
                ..
            } => {
                if eval_condition(ctx, cond_raw) {
                    scene3d_walk_nodes(world, ctx, then, scene, lib, mesh_yaw_binds, mesh_textures)?;
                } else if let Some(els) = els {
                    scene3d_walk_nodes(world, ctx, els, scene, lib, mesh_yaw_binds, mesh_textures)?;
                }
            }
            Node::For {
                pattern,
                iter,
                body,
                ..
            } => {
                let ExprKind::Ident(name) = &iter.kind else {
                    continue;
                };
                let items: Vec<String> = ctx
                    .list_signal(name)
                    .map(|l| l.borrow().clone())
                    .unwrap_or_default();
                if items.is_empty() {
                    continue;
                }
                let aux = [
                    format!("{pattern}_label"),
                    format!("{pattern}_kind"),
                    format!("{pattern}_depth"),
                    format!("{pattern}_icon"),
                    format!("{pattern}_data1"),
                    format!("{pattern}_data2"),
                    format!("{pattern}_data3"),
                    format!("{pattern}_data4"),
                    format!("{pattern}_data5"),
                ];
                let saved = ctx.env.vars.get(pattern).cloned();
                for item in &items {
                    bind_loop_item(ctx, pattern, &aux, item);
                    scene3d_walk_nodes(world, ctx, body, scene, lib, mesh_yaw_binds, mesh_textures)?;
                }
                match saved {
                    Some(v) => {
                        ctx.env.vars.insert(pattern.to_string(), v);
                    }
                    None => {
                        ctx.env.vars.remove(pattern);
                    }
                }
                for a in &aux {
                    ctx.env.vars.remove(a);
                }
            }
            _ => {}
        }
    }
    Ok(())
}

fn scene3d_mesh_color(ctx: &Ctx, child: &Element) -> Option<Rgba> {
    style::color_prop(child, "color")
        .or_else(|| style::color_prop(child, "tint"))
        .or_else(|| {
            find_prop(child, "color")
                .or_else(|| find_prop(child, "tint"))
                .and_then(|p| match &p.value {
                    PropValue::Expr(e) => color_from_expr(e, &ctx.env),
                    _ => None,
                })
        })
}

fn scene3d_add_element(
    world: &mut world_scene::World,
    ctx: &mut Ctx,
    child: &Element,
    scene: &mut Scene3D,
    lib: &mut ShaderLibrary,
    mesh_yaw_binds: &mut Vec<(Element, usize, Option<String>, Option<String>)>,
    mesh_textures: &mut EditorMeshTextures,
) -> Result<()> {
    if ["shadowMap", "shadowMapSize", "shadowMapBias", "shadowMapRadius", "shadowMapStrength"]
        .iter().any(|key| find_prop(child,key).is_some())
    {
        return Err(BuildError::Unsupported("directional shadow maps require the direct native Win32 D3D12 Scene3D host; SDL cannot render this declaration".into()));
    }
    match child.name.as_str() {
        "Sprite3D" | "Sprite" => {
            let source = child
                .positional
                .as_ref()
                .map(|e| render_text_expr(e, ctx))
                .filter(|s| !s.is_empty())
                .or_else(|| prop_string_value(ctx, child, "source"))
                .or_else(|| prop_string_value(ctx, child, "src"))
                .unwrap_or_default();
            if source.is_empty() {
                return Ok(());
            }
            let x = dim_prop(ctx, child, "x").unwrap_or(0.0);
            let y = dim_prop(ctx, child, "y").unwrap_or(0.0);
            let z = dim_prop(ctx, child, "z")
                .or_else(|| dim_prop(ctx, child, "depth"))
                .unwrap_or(0.0);
            let sw = dim_prop(ctx, child, "width").unwrap_or(32.0);
            let sh = dim_prop(ctx, child, "height").unwrap_or(32.0);
            let idx = scene.add_sprite(&source, x, y, z, sw, sh)?;
            let billboard = style::enum_member(child, "billboard").unwrap_or_default();
            let bm = match billboard.to_ascii_lowercase().as_str() {
                "none" => BillboardMode::None,
                "spherical" => BillboardMode::Spherical,
                _ => BillboardMode::YAxis,
            };
            scene.sprite_billboard(idx, bm);
            if prop_bool(child, "castsShadow").unwrap_or(false)
                || prop_bool(child, "casts_shadow").unwrap_or(false)
            {
                scene.sprite_casts_shadow(idx, true);
            }
        }
        "Mesh3D" | "Mesh" => {
            if unsafe { mocida::sys::UIScene3D_GetMode(scene.as_ptr()) }
                == mocida::sys::UIGfxMode(GfxMode::Orthographic as _)
            {
                return add_editor_mesh(ctx, child, scene, mesh_textures);
            }
            let shape = child
                .positional
                .as_ref()
                .map(|e| render_text_expr(e, ctx))
                .filter(|s| !s.is_empty())
                .or_else(|| prop_string_value(ctx, child, "source"))
                .or_else(|| prop_string_value(ctx, child, "src"))
                .or_else(|| prop_string_value(ctx, child, "shape"))
                .or_else(|| prop_string_value(ctx, child, "primitive"))
                .or_else(|| style::enum_member(child, "shape"))
                .unwrap_or_else(|| "box".into());
            let part = prop_string_value(ctx, child, "part")
                .or_else(|| prop_string_value(ctx, child, "node"));
            let Some(geom) = world.resolve(ctx, child, &shape, part.as_deref()) else {
                return Ok(());
            };
            let clip = prop_string_value(ctx, child, "clip")
                .or_else(|| prop_string_value(ctx, child, "anim"));
            let clip_path = if clip.is_some() {
                mesh3d_find_file(&shape).filter(|p| p.to_ascii_lowercase().ends_with(".glb"))
            } else {
                None
            };
            let idx = scene.add_mesh(&geom.positions, Some(&geom.indices))?;
            let x = dim_prop(ctx, child, "x").unwrap_or(0.0);
            let y = dim_prop(ctx, child, "y").unwrap_or(0.0);
            let z = dim_prop(ctx, child, "z")
                .or_else(|| dim_prop(ctx, child, "depth"))
                .unwrap_or(0.0);
            let scale = dim_prop(ctx, child, "scale").unwrap_or(48.0);
            let yaw = dim_prop(ctx, child, "yaw")
                .or_else(|| dim_prop(ctx, child, "rotation"))
                .unwrap_or(0.0);
            let pitch = dim_prop(ctx, child, "pitch").unwrap_or(0.0);
            scene
                .mesh_position(idx, x, y, z)
                .mesh_scale(idx, scale)
                .mesh_yaw(idx, yaw)
                .mesh_pitch(idx, pitch);
            if let Some(roll) = dim_prop(ctx, child, "roll") {
                let ptr = unsafe { mocida::sys::UIScene3D_MeshAt(scene.as_ptr(), idx as i32) };
                if let Some(mesh) = unsafe { ptr.as_mut() } {
                    mesh.roll = roll;
                }
            }
            let surface = match prop_string_value(ctx, child, "surface").as_deref() {
                Some("turf") => Some(mocida::sys::UI_MESH_SURFACE_TURF),
                Some("vehicle") => Some(mocida::sys::UI_MESH_SURFACE_VEHICLE),
                _ => None,
            };
            if let Some(surface) = surface {
                unsafe { mocida::sys::UIScene3D_SetMeshSurface(scene.as_ptr(), idx as i32, surface) };
            }
            let texture_detail = dim_prop(ctx, child, "textureDetail").unwrap_or(0.0) as i32;
            let smooth = prop_bool(child, "smoothShading").unwrap_or(false);
            if prop_bool(child, "alphaCutout") == Some(true) {
                unsafe { mocida::sys::UIScene3D_SetMeshCutout(scene.as_ptr(), idx as i32) };
            }
            if texture_detail > 0 || smooth {
                unsafe {
                    mocida::sys::UIScene3D_SetMeshDetail(scene.as_ptr(), idx as i32, texture_detail, i32::from(smooth))
                };
            }
            if geom.uvs.len() == geom.positions.len() / 3 * 2 && !geom.uvs.is_empty() {
                scene.mesh_uvs(idx, &geom.uvs);
            }
            if let Some((paths, signal)) = prop_string_value(ctx, child, "albedoChoices")
                .zip(int_signal_prop(ctx, child, "albedoIndex"))
            {
                let paths: Vec<CString> = paths.split('|').filter_map(|p| {
                    let path = p.trim();
                    (!path.is_empty()).then(|| CString::new(path).ok()).flatten()
                }).collect();
                if !paths.is_empty() {
                    let handle = scene.as_ptr();
                    let state = signal.borrow().as_ptr();
                    let update = move || unsafe {
                        let mesh = mocida::sys::UIScene3D_MeshAt(handle, idx as i32);
                        let value = mocida::sys::UISignal_GetInt(state);
                        let choice = value.clamp(0, paths.len() as i32 - 1) as usize;
                        mocida::sys::UIScene3D_MeshSetAlbedo(mesh, paths[choice].as_ptr());
                    };
                    update();
                    if let Ok(subscription) = signal.borrow_mut().subscribe(move |_| update()) {
                        ctx.reactive._subs.push(subscription);
                    };
                }
            } else if let Some(albedo) = prop_string_value(ctx, child, "albedo") {
                scene.mesh_albedo(idx, &albedo);
            } else if part.as_deref().is_some_and(|p| p.contains("wood")) {
                scene.mesh_albedo(idx, "assets/textures/door_wood.jpg");
            }
            if let Some(n) = prop_string_value(ctx, child, "normal")
                .or_else(|| prop_string_value(ctx, child, "normalMap"))
            {
                scene.mesh_normal(idx, &n);
            }
            if let Some(r) = prop_string_value(ctx, child, "roughness")
                .or_else(|| prop_string_value(ctx, child, "roughnessMap"))
            {
                scene.mesh_roughness(idx, &r);
            }
            if let Some(a) = prop_string_value(ctx, child, "ao")
                .or_else(|| prop_string_value(ctx, child, "aoMap"))
            {
                scene.mesh_ao(idx, &a);
            }
            if let Some(met) = dim_prop(ctx, child, "metallic") {
                scene.mesh_metallic(idx, met);
            }
            if let Some(c) = scene3d_mesh_color(ctx, child) {
                scene.mesh_color(idx, to_color(c));
            } else if let Some((r, g, b)) = geom.color {
                scene.mesh_color(idx, Color::rgb(r as i32, g as i32, b as i32));
            }
            if prop_bool(child, "visible").unwrap_or(true) == false {
                scene.mesh_visible(idx, false);
            }
            mesh_yaw_binds.push((child.clone(), idx, clip, clip_path));
        }
        "PointLight" | "Light" => {
            let x = dim_prop(ctx, child, "x").unwrap_or(0.0);
            let y = dim_prop(ctx, child, "y").unwrap_or(0.0);
            let z = dim_prop(ctx, child, "z").unwrap_or(0.0);
            let radius = dim_prop(ctx, child, "radius").unwrap_or(220.0);
            let intensity = dim_prop(ctx, child, "intensity").unwrap_or(1.0);
            let color = scene3d_mesh_color(ctx, child)
                .map(to_color)
                .unwrap_or(Color::WHITE);
            let index = scene.add_point_light(x, y, z, radius, intensity, color)?;
            let light = unsafe { mocida::sys::UIScene3D_LightAt(scene.as_ptr(), index as i32) };
            if let Some(light) = unsafe { light.as_mut() } {
                light.enabled = i32::from(prop_bool(child, "enabled").unwrap_or(true));
                for (property, target) in [
                    ("x", &mut light.x as *mut f32), ("y", &mut light.y),
                    ("z", &mut light.z), ("radius", &mut light.radius),
                ] {
                    if let Some(signal) = int_signal_prop(ctx, child, property) {
                        let state = signal.borrow().as_ptr();
                        let positive = property == "radius";
                        let update = move || unsafe {
                            let value = mocida::sys::UISignal_GetInt(state) as f32;
                            *target = if positive { value.max(1.0) } else { value };
                        };
                        update();
                        if let Ok(subscription) = signal.borrow_mut().subscribe(move |_| update()) {
                            ctx.reactive._subs.push(subscription);
                        };
                    }
                }
            }
            if let Some(PropValue::Expr(Expr { kind: ExprKind::Ident(name), .. })) =
                find_prop(child, "intensitySignal").map(|prop| &prop.value)
            {
                if let Some(signal) = ctx.signal(name).cloned() {
                    let handle = scene.as_ptr();
                    let light = unsafe { mocida::sys::UIScene3D_LightAt(handle, index as i32) };
                    if !light.is_null() {
                        let ptr = signal.borrow().as_ptr();
                        let update = move || unsafe {
                            (*light).intensity = mocida::sys::UISignal_GetInt(ptr).max(0) as f32 / 100.0;
                        };
                        update();
                        if let Ok(subscription) = signal.borrow_mut().subscribe(move |_| update()) {
                            ctx.reactive._subs.push(subscription);
                        };
                    }
                }
            }
        }
        "SpotLight" => {
            let x = dim_prop(ctx, child, "x").unwrap_or(0.0);
            let y = dim_prop(ctx, child, "y").unwrap_or(0.0);
            let z = dim_prop(ctx, child, "z").unwrap_or(0.0);
            let dx = dim_prop(ctx, child, "dx").unwrap_or(0.0);
            let dy = dim_prop(ctx, child, "dy").unwrap_or(-1.0);
            let dz = dim_prop(ctx, child, "dz").unwrap_or(0.0);
            let radius = dim_prop(ctx, child, "radius").unwrap_or(220.0);
            let intensity = dim_prop(ctx, child, "intensity").unwrap_or(1.0);
            let angle = dim_prop(ctx, child, "angle")
                .or_else(|| dim_prop(ctx, child, "angle_deg"))
                .unwrap_or(35.0);
            let color = scene3d_mesh_color(ctx, child)
                .map(to_color)
                .unwrap_or(Color::WHITE);
            let index = scene.add_spot_light(x, y, z, dx, dy, dz, radius, intensity, angle, color)?;
            if prop_bool(child, "castsShadow").unwrap_or(true)
                || prop_bool(child, "casts_shadow").unwrap_or(true)
            {
                scene.light_shadows(index, true);
            }
            let light = unsafe { mocida::sys::UIScene3D_LightAt(scene.as_ptr(), index as i32) };
            if let Some(light) = unsafe { light.as_mut() } {
                light.enabled = i32::from(prop_bool(child, "enabled").unwrap_or(true));
            }
        }
        "DirectionalLight" | "DirLight" => {
            let dx = dim_prop(ctx, child, "dx").unwrap_or(0.35);
            let dy = dim_prop(ctx, child, "dy").unwrap_or(-1.0);
            let dz = dim_prop(ctx, child, "dz").unwrap_or(0.25);
            let intensity = dim_prop(ctx, child, "intensity").unwrap_or(1.0);
            let color = scene3d_mesh_color(ctx, child)
                .map(to_color)
                .unwrap_or(Color::WHITE);
            let index = scene.add_directional_light(dx, dy, dz, intensity, color)?;
            if prop_bool(child, "castsShadow").unwrap_or(true)
                || prop_bool(child, "casts_shadow").unwrap_or(true)
            {
                scene.light_shadows(index, true);
            }
            let light = unsafe { mocida::sys::UIScene3D_LightAt(scene.as_ptr(), index as i32) };
            if let Some(light) = unsafe { light.as_mut() } {
                light.enabled = i32::from(prop_bool(child, "enabled").unwrap_or(true));
            }
        }
        "Collider3D" | "Collider" | "BoxCollider" => {
            let min_x = dim_prop(ctx, child, "minX")
                .or_else(|| dim_prop(ctx, child, "x"))
                .unwrap_or(0.0);
            let min_y = dim_prop(ctx, child, "minY")
                .or_else(|| dim_prop(ctx, child, "y"))
                .unwrap_or(0.0);
            let min_z = dim_prop(ctx, child, "minZ")
                .or_else(|| dim_prop(ctx, child, "z"))
                .unwrap_or(0.0);
            let max_x = dim_prop(ctx, child, "maxX")
                .or_else(|| dim_prop(ctx, child, "width").map(|w| min_x + w))
                .unwrap_or(min_x + 40.0);
            let max_y = dim_prop(ctx, child, "maxY")
                .or_else(|| dim_prop(ctx, child, "height").map(|h| min_y + h))
                .unwrap_or(min_y + 200.0);
            let max_z = dim_prop(ctx, child, "maxZ")
                .or_else(|| dim_prop(ctx, child, "depth").map(|d| min_z + d))
                .unwrap_or(min_z + 40.0);
            let _ = scene.add_collider(min_x, min_y, min_z, max_x, max_y, max_z)?;
        }
        "ShaderPass" => {
            let name = child
                .positional
                .as_ref()
                .map(|e| render_text_expr(e, ctx))
                .filter(|s| !s.is_empty())
                .or_else(|| prop_string_value(ctx, child, "name"))
                .unwrap_or_default();
            if name.is_empty() {
                return Ok(());
            }
            let vert = prop_string_value(ctx, child, "vertex")
                .or_else(|| prop_string_value(ctx, child, "vert"));
            let frag = prop_string_value(ctx, child, "fragment")
                .or_else(|| prop_string_value(ctx, child, "frag"));
            let comp = prop_string_value(ctx, child, "compute");
            let requires_compute = prop_bool(child, "requiresCompute").unwrap_or(false)
                || prop_bool(child, "requires_compute").unwrap_or(false)
                || comp.is_some();
            let requires_rt = prop_bool(child, "requiresRt").unwrap_or(false)
                || prop_bool(child, "requires_rt").unwrap_or(false);
            let _ = lib.register_pass(
                &name,
                vert.as_deref(),
                frag.as_deref(),
                comp.as_deref(),
                ShaderLang::Auto,
                requires_compute,
                requires_rt,
            );
        }
        _ => {}
    }
    Ok(())
}

/// `Scene3D` / `Scene25D` — native 2.5D scene (mocida `UIScene3D`).
///
/// Children (not regular widgets):
///   `Sprite3D(source, x:, y:, z:, width:, height:, billboard:, castsShadow:)`
///   `Mesh3D(shape: "box"|"cube"|"pyramid"|"plane"|"octahedron"|"door", x:, y:, z:, scale:, color:, yaw:, pitch:)`
///   `PointLight(x:, y:, z:, radius:, intensity:, color:)`
///   `Collider3D(minX:, minY:, minZ:, maxX:, maxY:, maxZ:)` — FPS solid AABB
///   `SpotLight(x:, y:, z:, dx:, dy:, dz:, radius:, intensity:, angle:, color:)`
///   `DirectionalLight(dx:, dy:, dz:, intensity:, color:)`
///   `ShaderPass(name, vertex:, fragment:, compute:)` — custom GPU pass
///
/// Props: `width`/`height`, `shader:` (`hd2d` / `lit_sprite` / `unlit` / custom),
/// `mode:` (`2d` / `25d` / `3d`), `background:`,
/// `fps: true` + `moveSpeed`/`mouseSens`/`eyeHeight`/`gravity`/`jumpSpeed`/`floorY`/`radius`/`nearExitZ`,
/// `fpsActive:` int signal (0 pauses), `fpsNearExit:` out signal.
/// `fpsInteraction:` receives the matching child `InteractionZone3D` value, or 0 outside all zones.
/// Attach meshes to the player using `bodyPart:` (torso, leftArm, rightArm, leftLeg,
/// rightLeg); tune with `fpsBodyEnabled`, `fpsBodyScale` and `fpsBodySwing` signals.
/// `clockPart:` attaches a mesh to `clockTime:` and `clockSubsecond:`.
/// `clockTick:` / `clockTock:` play at `clockX/Y/Z` within `clockRange`.
fn build_scene3d(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let w = dim_prop(ctx, el, "width").unwrap_or(ctx.avail_w.max(320.0));
    let h = dim_prop(ctx, el, "height").unwrap_or(ctx.avail_h.max(240.0));
    let mut scene = Scene3D::new(w, h)?;

    let mode_raw = style::enum_member(el, "mode")
        .or_else(|| prop_string_value(ctx, el, "mode"))
        .unwrap_or_default();
    let mode = match mode_raw
        .trim_matches(|c| c == '{' || c == '}')
        .to_ascii_lowercase()
        .as_str()
    {
        "2d" | "mode2d" => GfxMode::Mode2D,
        "3d" | "3daux" | "mode3daux" => GfxMode::Mode3DAux,
        "orthographic" => GfxMode::Orthographic,
        _ => GfxMode::Mode25D,
    };
    scene = scene.mode(mode);

    if let Some(bg) = style::color_prop(el, "background").or_else(|| style::color_prop(el, "color"))
    {
        scene = scene.background(to_color(bg));
    }

    let mut lib = ShaderLibrary::new(None)?;
    let mut mesh_yaw_binds: Vec<(Element, usize, Option<String>, Option<String>)> = Vec::new();
    let mut mesh_textures = EditorMeshTextures::default();
    let mut world = world_scene::World::new(ctx, el, scene.as_ptr());
    scene3d_walk_nodes(&mut world, ctx, &el.children, &mut scene, &mut lib, &mut mesh_yaw_binds, &mut mesh_textures)?;

    let shader_raw = prop_string_value(ctx, el, "shader")
        .or_else(|| style::enum_member(el, "shader").map(|s| s.to_string()))
        .or_else(|| prop_string_value(ctx, el, "useShader"))
        .unwrap_or_else(|| "hd2d".into());
    // Enum props sometimes stringify as `{hd2d}` — strip braces for the C API.
    let shader = shader_raw
        .trim()
        .trim_start_matches('{')
        .trim_end_matches('}')
        .to_string();
    scene = scene.own_shader_library(lib).use_shader(&shader)?;

    // Camera: static props + optional live signal-bound yaw/pitch/zoom (orbit drag).
    let yaw = dim_prop(ctx, el, "yaw").unwrap_or(0.0);
    let pitch = dim_prop(ctx, el, "pitch").unwrap_or(0.0);
    let zoom = dim_prop(ctx, el, "zoom").unwrap_or(1.0);
    let cam_x = dim_prop(ctx, el, "camX")
        .or_else(|| dim_prop(ctx, el, "cameraX"))
        .unwrap_or(0.0);
    let cam_y = dim_prop(ctx, el, "camY")
        .or_else(|| dim_prop(ctx, el, "cameraY"))
        .unwrap_or(0.0);
    let cam_z = dim_prop(ctx, el, "camZ")
        .or_else(|| dim_prop(ctx, el, "cameraZ"))
        .unwrap_or(0.0);
    scene.camera_look(cam_x, cam_y, cam_z, yaw, pitch, zoom);
    let scene_ptr = scene.as_ptr();
    let perspective = dim_prop(ctx, el, "perspective").unwrap_or(0.0);
    unsafe { (*mocida::sys::UIScene3D_Camera(scene_ptr)).perspective = perspective };
    if let Some(tool) = dim_prop(ctx, el, "gizmoTool") {
        unsafe { mocida::sys::UIScene3D_SetGizmoTool(scene_ptr, tool as i32) };
    }

    let want_fps = prop_bool(el, "fps").unwrap_or(false)
        || prop_bool(el, "firstPerson").unwrap_or(false)
        || prop_bool(el, "fpsController").unwrap_or(false);
    if want_fps {
        let eye = dim_prop(ctx, el, "eyeHeight").unwrap_or(200.0);
        let radius = dim_prop(ctx, el, "radius")
            .or_else(|| dim_prop(ctx, el, "colliderRadius"))
            .unwrap_or(22.0);
        let move_speed = dim_prop(ctx, el, "moveSpeed")
            .or_else(|| dim_prop(ctx, el, "walkSpeed"))
            .unwrap_or(220.0);
        let mouse_sens = dim_prop(ctx, el, "mouseSens")
            .or_else(|| dim_prop(ctx, el, "mouseSensitivity"))
            .or_else(|| dim_prop(ctx, el, "sensitivity"))
            .unwrap_or(0.12);
        let gravity = dim_prop(ctx, el, "gravity").unwrap_or(1400.0);
        let jump_speed = dim_prop(ctx, el, "jumpSpeed")
            .or_else(|| dim_prop(ctx, el, "jumpForce"))
            .unwrap_or(420.0);
        let floor_y = dim_prop(ctx, el, "floorY").unwrap_or(500.0);
        let near_exit_z = dim_prop(ctx, el, "nearExitZ").unwrap_or(-105.0);
        let spawn_x = dim_prop(ctx, el, "fpsX").unwrap_or(cam_x);
        let spawn_z = dim_prop(ctx, el, "fpsZ").unwrap_or(cam_z);
        let spawn_yaw = dim_prop(ctx, el, "fpsYaw").unwrap_or(yaw);
        let sprint_speed = dim_prop(ctx, el, "sprintSpeed").unwrap_or(360.0);
        let accel = dim_prop(ctx, el, "accel").unwrap_or(8.0);
        let decel = dim_prop(ctx, el, "decel")
            .or_else(|| dim_prop(ctx, el, "deceleration"))
            .unwrap_or(10.0);
        let air_control = dim_prop(ctx, el, "airControl").unwrap_or(0.30);
        let pitch_min = dim_prop(ctx, el, "pitchMin").unwrap_or(-89.0);
        let pitch_max = dim_prop(ctx, el, "pitchMax").unwrap_or(89.0);
        let step_interval = dim_prop(ctx, el, "stepInterval").unwrap_or(95.0);
        let sprint_fov_mul = dim_prop(ctx, el, "sprintFovMul").unwrap_or(1.05);
        let crouch_eye = dim_prop(ctx, el, "crouchEye").unwrap_or(0.0);
        /* Seed walk render hint + camera pose; simulation lives in FirstPersonController. */
        scene
            .configure_fps(
                Some(eye),
                Some(radius),
                Some(move_speed),
                Some(mouse_sens),
                Some(gravity),
                Some(jump_speed),
                Some(floor_y),
                Some(near_exit_z),
            )
            .configure_fps_advanced(
                Some(sprint_speed),
                Some(accel),
                Some(decel),
                Some(air_control),
                Some(pitch_min),
                Some(pitch_max),
                Some(step_interval),
            )
            .enable_fps(spawn_x, spawn_z, spawn_yaw);
        if let Some(pitch) = dim_prop(ctx, el, "fpsPitch") {
            let camera = unsafe { mocida::sys::UIScene3D_Camera(scene_ptr) };
            if let Some(camera) = unsafe { camera.as_mut() } {
                camera.pitch = pitch.clamp(-89.0, 89.0);
            }
        }

        let pause_sig = int_signal_prop(ctx, el, "fpsActive")
            .or_else(|| int_signal_prop(ctx, el, "exploreOn"));
        let near_exit_sig = int_signal_prop(ctx, el, "fpsNearExit")
            .or_else(|| int_signal_prop(ctx, el, "nearExit"));
        let interaction_sig = int_signal_prop(ctx, el, "fpsInteraction");
        let interaction_zones = el.children.iter().filter_map(|node| {
            let Node::Element(zone) = node else { return None; };
            if zone.name != "InteractionZone3D" {
                return None;
            }
            let value = dim_prop(ctx, zone, "value")? as i32;
            let bounds = [
                dim_prop(ctx, zone, "minX")?,
                dim_prop(ctx, zone, "maxX")?,
                dim_prop(ctx, zone, "minZ")?,
                dim_prop(ctx, zone, "maxZ")?,
            ];
            (value > 0 && bounds[0] <= bounds[1] && bounds[2] <= bounds[3])
                .then_some((value, bounds))
        }).collect();
        let out_z_sig = int_signal_prop(ctx, el, "fpsOutZ")
            .or_else(|| int_signal_prop(ctx, el, "walkZ"));
        let out_x_sig = int_signal_prop(ctx, el, "fpsOutX")
            .or_else(|| int_signal_prop(ctx, el, "walkX"));
        let step_sig = int_signal_prop(ctx, el, "fpsStep")
            .or_else(|| int_signal_prop(ctx, el, "stepPulse"));
        /* Always bind when FPS is on — engine owns the controller. */
        {
            let exit_x = dim_prop(ctx, el, "exitMinX").zip(dim_prop(ctx, el, "exitMaxX"))
                .map(|(min, max)| [min, max]);
            let carpet = dim_prop(ctx, el, "carpetMinX").zip(dim_prop(ctx, el, "carpetMaxX"))
                .zip(dim_prop(ctx, el, "carpetMinZ").zip(dim_prop(ctx, el, "carpetMaxZ")))
                .map(|((min_x, max_x), (min_z, max_z))| [min_x, max_x, min_z, max_z]);
            let carpet2 = dim_prop(ctx, el, "carpet2MinX").zip(dim_prop(ctx, el, "carpet2MaxX"))
                .zip(dim_prop(ctx, el, "carpet2MinZ").zip(dim_prop(ctx, el, "carpet2MaxZ")))
                .map(|((min_x, max_x), (min_z, max_z))| [min_x, max_x, min_z, max_z]);
            let mut carpets = Vec::new();
            if let Some(z) = carpet {
                carpets.push(z);
            }
            if let Some(z) = carpet2 {
                carpets.push(z);
            }
            let sound_volume = int_signal_prop(ctx, el, "footstepVolume");
            let defaults = FpsKeyBinds::defaults();
            let keys = FpsKeyBinds {
                forward: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindForward")
                        .or_else(|| prop_string_value(ctx, el, "bindMoveForward")),
                    &defaults.forward,
                ),
                back: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindBack")
                        .or_else(|| prop_string_value(ctx, el, "bindMoveBack")),
                    &defaults.back,
                ),
                left: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindLeft")
                        .or_else(|| prop_string_value(ctx, el, "bindMoveLeft")),
                    &defaults.left,
                ),
                right: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindRight")
                        .or_else(|| prop_string_value(ctx, el, "bindMoveRight")),
                    &defaults.right,
                ),
                sprint: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindSprint")
                        .or_else(|| prop_string_value(ctx, el, "bindSprint")),
                    &defaults.sprint,
                ),
                crouch: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindCrouch")
                        .or_else(|| prop_string_value(ctx, el, "bindCrouch")),
                    &defaults.crouch,
                ),
                jump: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindJump")
                        .or_else(|| prop_string_value(ctx, el, "bindJump")),
                    &defaults.jump,
                ),
                uncapture: parse_fps_bind_list(
                    prop_string_value(ctx, el, "fpsBindUncapture")
                        .or_else(|| prop_string_value(ctx, el, "bindUncapture"))
                        .or_else(|| prop_string_value(ctx, el, "bindPause")),
                    &defaults.uncapture,
                ),
            };
            let mut controller = first_person::FirstPersonController::new(
                first_person::FirstPersonConfig {
                    eye_height: eye,
                    radius,
                    move_speed,
                    sprint_speed,
                    mouse_sens,
                    gravity,
                    jump_speed,
                    pitch_min,
                    pitch_max,
                    floor_y,
                    house_stairs: prop_bool(el, "houseStairs").unwrap_or(false),
                    near_exit_z,
                    accel,
                    decel,
                    air_control,
                    step_interval,
                    sprint_fov_mul,
                    crouch_eye,
                },
            );
            controller.reset_motion();
            ctx.reactive.fps_binds.push(FpsBindEntry {
                scene: scene_ptr,
                controller: RefCell::new(controller),
                pause_sig,
                near_exit_sig,
                exit_x,
                exit_focus: dim_prop(ctx, el, "exitFocusX")
                    .zip(dim_prop(ctx, el, "exitFocusZ")).map(|(x, z)| [x, z]),
                interaction_sig,
                interaction_zones,
                sound_volume,
                ambience_enabled: prop_bool(el, "fpsAmbience").unwrap_or(true),
                out_z_sig,
                out_x_sig,
                step_sig,
                last_step: std::cell::Cell::new(0),
                trace_tick: std::cell::Cell::new(0),
                keys,
                carpets,
            });
            ctx.reactive.ensure_footsteps();
        }
    } else {
        subscribe_reactive_scene_camera(ctx, el, scene_ptr);
    }
    if let Some(features) = scene_features::SceneFeatures::build(ctx, el, scene_ptr, &mesh_yaw_binds) {
        features.update();
        ctx.reactive.scene_features.push(features);
    }
    world.mount(ctx);
    for (mesh_el, mesh_idx, clip, clip_path) in &mesh_yaw_binds {
        subscribe_reactive_mesh_orient(
            ctx,
            mesh_el,
            scene_ptr,
            *mesh_idx,
            clip.clone(),
            clip_path.clone(),
        );
    }

    let (x, y) = place(el, layout, w, h);
    let widget = scene.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `Canvas`/`TabBarCanvas` — a vector canvas (mocida `UICanvas`) that paints
/// browser-style curved tab silhouettes from a live string signal. It draws ONLY
/// the curved tab backgrounds + the baseline strip; the interactive icon/label/
/// close affordances are normal MUI widgets layered ON TOP (so all the proven
/// click/hover/close/scroll wiring is preserved and the canvas never handles
/// input). Each frame it re-reads the signal, so the active tab and tab count
/// update in place with no structural rebuild (no editor flicker / lost focus).
///
/// Props:
///   tabs: <strSignal>   newline-separated, one row per tab, `a`=active `i`=inactive
///   scrollX: <intSig>   horizontal scroll offset (kept in sync with the Scroll)
///   width:/height:      canvas size
///   tabWidth: 150       per-tab slot width (must match the host TAB_W)
///   tabHeight: 33       tab body height
///   overlap: 11         curve flare width at each bottom corner
///   radius: 9           top corner radius
///   leadingPad: 0       extra x offset of the first tab (e.g. a leading ▶ Game tab);
///                       the canvas also adds `overlap` so the first tab's left ear isn't
///                       clipped by the canvas edge.
///   activeColor / barColor / dividerColor: hex colors
///   inactiveColor / inactiveHoverColor: inactive tabs get a rounded body in
///                       these colors (without inactiveColor: dividers only)
fn build_canvas(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let w = dim_prop(ctx, el, "width").unwrap_or(400.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(35.0);

    let tab_w_static = style::f32_prop(el, "tabWidth").unwrap_or(150.0);
    let tab_h = style::f32_prop(el, "tabHeight").unwrap_or(33.0);
    let overlap = style::f32_prop(el, "overlap").unwrap_or(11.0);
    let radius = style::f32_prop(el, "radius").unwrap_or(9.0);
    let leading = style::f32_prop(el, "leadingPad").unwrap_or(0.0) + overlap + 4.0;

    let active_c = style::color_prop(el, "activeColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x1e, 0x1f, 0x22));
    let bar_c = style::color_prop(el, "barColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x2b, 0x2d, 0x30));
    let divider_c = style::color_prop(el, "dividerColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x3a, 0x3c, 0x41));
    let inactive_body = style::color_prop(el, "inactiveColor").map(to_color);
    let inactive_hover = style::color_prop(el, "inactiveHoverColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x3a, 0x3a, 0x3e));
    let accent_fallback = style::color_prop(el, "accentColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x35, 0x74, 0xf0));

    // Resolve the `tabs:` string signal (live source of per-tab active flags).
    let tabs_sig = find_prop(el, "tabs")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.string_signal(n).is_some())
        .and_then(|n| ctx.string_signal(&n))
        .map(|s| s.borrow().as_ptr());

    // Resolve the `scrollX:` int signal so the canvas tracks the horizontal Scroll.
    let scroll_sig = find_prop(el, "scrollX")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.signal(n).is_some())
        .and_then(|n| ctx.signal(&n))
        .map(|s| s.borrow().as_ptr());

    // Live `tabWidth:` — browser-style shrinking. Prefer an int signal (host
    // updates `tab_w` as the window / tab count changes); fall back to the
    // authored constant when the prop is a literal.
    let tab_w_sig = find_prop(el, "tabWidth")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.signal(n).is_some())
        .and_then(|n| ctx.signal(&n))
        .map(|s| s.borrow().as_ptr());

    let label_c = style::color_prop(el, "labelColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x9d, 0xa0, 0xa8));
    let label_active_c = style::color_prop(el, "labelActiveColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0xff, 0xff, 0xff));
    let close_c = style::color_prop(el, "closeColor")
        .map(to_color)
        .unwrap_or_else(|| Color::rgb(0x6f, 0x73, 0x7a));
    let font_family = prop_string_value(ctx, el, "fontFamily")
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "Helvetica Neue".to_string());
    let font_size = style::f32_prop(el, "fontSize").unwrap_or(11.5);


    // Parsed per-tab (active, dirty|pinned, chip accent) + the raw signal bytes.
    // mark field: `d` = unsaved dot, `p` = pinned (no close mark), else ×.
    let mut tabs_raw: Vec<u8> = Vec::new();
    let mut tabs: Vec<(bool, u8, Color)> = Vec::new();

    let canvas = Canvas::new(w, h)?.on_frame(move |d| {
        let cw = d.width();
        let ch = d.height();
        // Baseline = bottom of the strip: tabs stand on it (Chrome-style, with
        // the spare strip height as a gap above) and fuse into the content below.
        let base_y = ch;
        let top_y = (base_y - tab_h).max(0.0);
        let tab_w = match tab_w_sig {
            Some(p) => {
                let v = unsafe { mocida::sys::UISignal_GetInt(p) as f32 };
                if v >= 48.0 { v } else { tab_w_static }
            }
            None => tab_w_static,
        };

        // Background bar (whole strip).
        d.set_fill(bar_c);
        d.fill_rect(0.0, 0.0, cw, ch);

        // Re-parse the `tabs` rows only when the signal's text changed: compare
        // the live C string with the cached bytes (no per-frame allocation).
        let raw: &[u8] = match tabs_sig {
            Some(p) => unsafe {
                let cs = mocida::sys::UISignal_GetString(p);
                if cs.is_null() { &[] } else { std::ffi::CStr::from_ptr(cs).to_bytes() }
            },
            None => &[],
        };
        if raw != tabs_raw.as_slice() {
            tabs_raw.clear();
            tabs_raw.extend_from_slice(raw);
            tabs.clear();
            // Each row: `flag\x1Flabel\x1Fmark\x1F#rrggbb\x1Fmocida://icon`
            // (flag a|i; mark d=dirty, p=pinned/no-close, else close ×).
            if !raw.is_empty() {
                for row in raw.split(|&c| c == b'\n') {
                    let mut it = row.split(|&c| c == 0x1f);
                    let active = it.next().is_some_and(|f| f.first() == Some(&b'a'));
                    let _label = it.next();
                    let mark = it.next().and_then(|f| f.first().copied()).unwrap_or(0);
                    let chip = it
                        .next()
                        .and_then(|b| std::str::from_utf8(b).ok())
                        .and_then(parse_hex_color)
                        .map(to_color)
                        .unwrap_or(accent_fallback);
                    tabs.push((active, mark, chip));
                }
            }
        }
        let scroll_x = match scroll_sig {
            Some(p) => unsafe { mocida::sys::UISignal_GetInt(p) as f32 },
            None => 0.0,
        };
        let n = tabs.len();
        let active_idx = tabs.iter().position(|t| t.0);

        // Chrome tab silhouette: rounded top corners, straight sides, and a
        // concave quarter-circle "ear" at each bottom corner that fuses the tab
        // into the content surface below. Only the ACTIVE tab is filled; inactive
        // tabs are just their label on the bar, split by short dividers.
        const K: f32 = 0.5523; // cubic-bezier circle constant
        let tab_path = |d: &mut mocida::canvas::CanvasDraw, tab_x: f32| {
            let r = radius.min(tab_h * 0.5); // top corner radius
            let f = overlap.min(tab_h * 0.5); // ear radius
            let x0 = tab_x;
            let x1 = tab_x + tab_w;
            d.begin_path();
            d.move_to(x0 - f, base_y);
            // Left ear: quarter circle centred at (x0 - f, base_y - f).
            d.bezier_to(x0 - f + f * K, base_y, x0, base_y - f + f * K, x0, base_y - f);
            d.line_to(x0, top_y + r);
            d.bezier_to(x0, top_y + r - r * K, x0 + r - r * K, top_y, x0 + r, top_y);
            d.line_to(x1 - r, top_y);
            d.bezier_to(x1 - r + r * K, top_y, x1, top_y + r - r * K, x1, top_y + r);
            d.line_to(x1, base_y - f);
            // Right ear, mirrored.
            d.bezier_to(x1, base_y - f + f * K, x1 + f - f * K, base_y, x1 + f, base_y);
            d.close_path();
        };
        // Pass 1: inactive tabs — a soft rounded body inset from the slot, a
        // shade lighter under the pointer. Without `inactiveColor` they stay
        // bare labels split by short dividers.
        let (mx, my) = d.mouse_pos();
        let pointer_in = d.is_mouse_inside();
        let div_h = (tab_h * 0.5).round();
        for i in 0..n {
            if active_idx == Some(i) {
                continue;
            }
            let x = leading + (i as f32) * tab_w - scroll_x;
            if x + tab_w < -2.0 || x > cw + 2.0 {
                continue;
            }
            match inactive_body {
                Some(body) => {
                    let hover = pointer_in && mx >= x && mx < x + tab_w && my >= top_y;
                    let (bx, by, bw, bh, r) = (x + 3.0, top_y + 2.0, tab_w - 6.0, tab_h - 6.0, 7.0_f32);
                    d.set_fill(if hover { inactive_hover } else { body });
                    d.begin_path();
                    d.move_to(bx + r, by);
                    d.line_to(bx + bw - r, by);
                    d.bezier_to(bx + bw - r + r * K, by, bx + bw, by + r - r * K, bx + bw, by + r);
                    d.line_to(bx + bw, by + bh - r);
                    d.bezier_to(bx + bw, by + bh - r + r * K, bx + bw - r + r * K, by + bh, bx + bw - r, by + bh);
                    d.line_to(bx + r, by + bh);
                    d.bezier_to(bx + r - r * K, by + bh, bx, by + bh - r + r * K, bx, by + bh - r);
                    d.line_to(bx, by + r);
                    d.bezier_to(bx, by + r - r * K, bx + r - r * K, by, bx + r, by);
                    d.close_path();
                    d.fill();
                }
                None => {
                    if i == 0 || active_idx == Some(i - 1) {
                        continue;
                    }
                    d.set_fill(divider_c);
                    d.fill_rect(x - 0.5, top_y + (tab_h - div_h) * 0.5, 1.0, div_h);
                }
            }
        }
        // Pass 2: the active tab — the page surface itself, with a thin
        // per-type accent underline (scene gold, rust orange, …).
        if let Some(ai) = active_idx {
            let x = leading + (ai as f32) * tab_w - scroll_x;
            tab_path(d, x);
            d.set_fill(active_c);
            d.fill();
            let chip = tabs[ai].2;
            let accent_h = 2.0_f32;
            d.set_fill(chip);
            d.fill_rect(x + 10.0, base_y - accent_h, (tab_w - 20.0).max(8.0), accent_h);
        }

        // Pass 3: close mark (or the unsaved dot). Pinned workspace tabs (`p`)
        // draw nothing — Scene/Game stay fixed. Icon and filename are real
        // widgets in the hit strip.
        let close_box = 16.0_f32;
        let pad_right = 8.0_f32;
        let _ = (font_size, &font_family, label_c);
        for (i, &(_, mark, _)) in tabs.iter().enumerate() {
            let x = leading + (i as f32) * tab_w - scroll_x;
            if x + tab_w < -2.0 || x > cw + 2.0 {
                continue;
            }
            if mark == b'p' {
                continue;
            }
            let cx = x + tab_w - pad_right - close_box * 0.5;
            let cy = top_y + tab_h * 0.5;
            if mark == b'd' {
                d.set_fill(label_active_c);
                d.begin_path();
                d.arc(cx, cy, 3.5, 0.0, std::f32::consts::TAU);
                d.fill();
                continue;
            }
            // Two strokes, so it never depends on the font having a × glyph.
            let s = 3.5_f32;
            d.set_stroke(close_c);
            d.set_line_width(1.4);
            d.begin_path();
            d.move_to(cx - s, cy - s);
            d.line_to(cx + s, cy + s);
            d.stroke();
            d.begin_path();
            d.move_to(cx + s, cy - s);
            d.line_to(cx - s, cy + s);
            d.stroke();
        }
    });

    let (x, y) = place(el, layout, w, h);
    let widget = canvas.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

type Painter = Rc<RefCell<dyn FnMut(&mut mocida::canvas::CanvasDraw)>>;

thread_local! {
    static PAINTERS: RefCell<HashMap<String, Painter>> = RefCell::new(HashMap::new());
}

/// Soft cap so hosts that register many one-shot canvas ids don't pin closures forever.
const PAINTERS_MAX: usize = 32;

/// Sets what `Canvas(id: "<id>", width:, height:)` draws: `painter` runs every
/// frame with the canvas's local coordinates (0,0 = its top-left, clipped to
/// its bounds). It outlives rebuilds, so register it once; a later call
/// replaces it.
pub fn set_canvas_painter(id: &str, painter: impl FnMut(&mut mocida::canvas::CanvasDraw) + 'static) {
    let p: Painter = Rc::new(RefCell::new(painter));
    PAINTERS.with(|m| {
        let mut map = m.borrow_mut();
        if map.len() >= PAINTERS_MAX && !map.contains_key(id) {
            if let Some(victim) = map.keys().next().cloned() {
                map.remove(&victim);
            }
        }
        map.insert(id.to_string(), p);
    });
}

/// Drops one canvas painter previously registered with [`set_canvas_painter`].
pub fn remove_canvas_painter(id: &str) {
    PAINTERS.with(|m| {
        m.borrow_mut().remove(id);
    });
}

/// Drops every canvas painter. Called from [`Reactive::invalidate_preview_assets`].
pub fn clear_canvas_painters() {
    PAINTERS.with(|m| m.borrow_mut().clear());
}

/// A `Canvas` with an `id:` and no `tabs:` — painted by the host through
/// [`set_canvas_painter`].
fn build_painted_canvas(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let w = dim_prop(ctx, el, "width").unwrap_or(400.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(300.0);
    let id = id_name(el).unwrap_or_default();
    let canvas = Canvas::new(w, h)?.on_frame(move |d| {
        let painter = PAINTERS.with(|m| m.borrow().get(&id).cloned());
        if let Some(p) = painter {
            if let Ok(mut f) = p.try_borrow_mut() {
                (&mut *f)(d);
            }
        }
    });
    let (x, y) = place(el, layout, w, h);
    let widget = canvas.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `WebView("https://…", width:, height:, radius:, borderColor:, borderWidth:)`
/// — an embedded browser surface (mocida's `UIWebView`, WebView2 on Windows).
/// The positional arg (or `url:`/`src:`) is the initial URL. `radius:` rounds
/// the corners and `borderColor:`+`borderWidth:` draw a frame. Defaults to a
/// 640x400 box.
fn build_webview(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let url = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, el, "url"))
        .or_else(|| prop_string_value(ctx, el, "src"))
        .unwrap_or_default();
    let mut wv = WebView::new(if url.is_empty() { None } else { Some(&url) })?;
    if let Some(r) = style::f32_prop(el, "radius") {
        wv = wv.radius(r);
    }
    if let (Some(bc), Some(bw)) = (
        style::color_prop(el, "borderColor"),
        style::f32_prop(el, "borderWidth"),
    ) {
        wv = wv.border(to_color(bc), bw);
    }
    let w = dim_prop(ctx, el, "width").unwrap_or(640.0);
    let h = dim_prop(ctx, el, "height").unwrap_or(400.0);
    let (x, y) = place(el, layout, w, h);
    let widget = wv.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}


/// Format seconds-since-midnight as `HH:MM:SS` (wrap 24h).
fn format_hhmmss(total: i32) -> String {
    let mut s = total % (24 * 3600);
    if s < 0 {
        s += 24 * 3600;
    }
    let h = s / 3600;
    let m = (s % 3600) / 60;
    let sec = s % 60;
    format!("{h:02}:{m:02}:{sec:02}")
}

/// Write an int signal only when the value changes (avoids subscriber spam).
fn set_int_if_changed(sig: &Rc<RefCell<Signal<i32>>>, value: i32) -> bool {
    let cur = sig.borrow().get();
    if cur == value {
        return false;
    }
    let _ = sig.borrow_mut().set(value);
    true
}

/// Majora dial: midnight at top, clockwise. Sun at `seconds`; moon opposite;
/// hand tip slightly inward on the sun angle. Returns true if any signal changed.
fn apply_timer_orbit(t: &TimerEntry, now_ms: u64) -> bool {
    let Some(secs_sig) = &t.orbit_secs else {
        return false;
    };
    let mut s_i = secs_sig.borrow().get() % (24 * 3600);
    if s_i < 0 {
        s_i += 24 * 3600;
    }
    // Smooth between ticks: onTick advances clockSec by orbit_step each interval.
    let elapsed = now_ms.wrapping_sub(t.last_ms.get());
    let frac = if t.interval_ms > 0 {
        (elapsed as f32 / t.interval_ms as f32).clamp(0.0, 1.0)
    } else {
        0.0
    };
    let s = (s_i as f32 + frac * t.orbit_step).rem_euclid(86400.0);
    let size = t.orbit_size.max(32.0);
    let icon = t.orbit_icon.max(8.0);
    let ox = t.orbit_origin_x;
    let oy = t.orbit_origin_y;
    let unit = t.orbit_unit.max(1.0);
    // Dial center; icon top-left = center + offset - icon/2.
    let dial_cx = ox + size * 0.5;
    let dial_cy = oy + size * 0.5;
    // Outer track (near rim), not the hub — old formula inset by icon/2+18 parked
    // large sprites in the middle of the dial.
    let r = (size * 0.5 - 10.0).max(size * 0.40);
    let theta = (s / 86400.0) * std::f32::consts::TAU;
    let sun_xf = dial_cx + r * theta.sin() - icon * 0.5;
    let sun_yf = dial_cy - r * theta.cos() - icon * 0.5;
    let moon_xf = dial_cx + r * (theta + std::f32::consts::PI).sin() - icon * 0.5;
    let moon_yf = dial_cy - r * (theta + std::f32::consts::PI).cos() - icon * 0.5;
    let hand_r = r * 0.78;
    let hand_xf = dial_cx + hand_r * theta.sin() - icon * 0.5;
    let hand_yf = dial_cy - hand_r * theta.cos() - icon * 0.5;
    let mut changed = false;
    if let Some(sig) = &t.sun_x {
        changed |= set_int_if_changed(sig, (sun_xf * unit).round() as i32);
    }
    if let Some(sig) = &t.sun_y {
        changed |= set_int_if_changed(sig, (sun_yf * unit).round() as i32);
    }
    if let Some(sig) = &t.moon_x {
        changed |= set_int_if_changed(sig, (moon_xf * unit).round() as i32);
    }
    if let Some(sig) = &t.moon_y {
        changed |= set_int_if_changed(sig, (moon_yf * unit).round() as i32);
    }
    if let Some(sig) = &t.hand_x {
        changed |= set_int_if_changed(sig, (hand_xf * unit).round() as i32);
    }
    if let Some(sig) = &t.hand_y {
        changed |= set_int_if_changed(sig, (hand_yf * unit).round() as i32);
    }
    // Analog hands from the same seconds (use smooth `s` so motion is continuous).
    // Hour: 0.5° per game-minute (30°/h). Minute: 6° per game-minute.
    let mins_f = (s % 3600.0) / 60.0;
    let h12 = (s / 3600.0).rem_euclid(12.0);
    let hour_deg = (h12 * 30.0).rem_euclid(360.0).round() as i32;
    let min_deg = ((mins_f * 6.0).rem_euclid(360.0)).round() as i32;
    // Legacy 12-frame indices (still written if bound — prefer hourRotation).
    let hour_frame = (hour_deg / 30).rem_euclid(12);
    let min_frame = (min_deg / 30).rem_euclid(12);
    if let Some(sig) = &t.hour_hand {
        changed |= set_int_if_changed(sig, hour_frame);
    }
    if let Some(sig) = &t.min_hand {
        changed |= set_int_if_changed(sig, min_frame);
    }
    if let Some(sig) = &t.hour_rot {
        changed |= set_int_if_changed(sig, hour_deg);
    }
    if let Some(sig) = &t.min_rot {
        changed |= set_int_if_changed(sig, min_deg);
    }
    changed
}

/// Resolve `prop: signalName` to an int signal (ident only).
fn int_signal_prop(ctx: &Ctx, el: &Element, name: &str) -> Option<Rc<RefCell<Signal<i32>>>> {
    match &find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(n) => ctx.signal(n).cloned(),
            _ => None,
        },
        _ => None,
    }
}

/// Parse `HH:MM:SS` / `H:M:S` and add `step` seconds (wrap 24h).
fn advance_hhmmss(raw: &str, step: u32) -> String {
    let parts: Vec<&str> = raw.trim().split(':').collect();
    let (mut h, mut m, mut s) = (0u32, 0u32, 0u32);
    if !parts.is_empty() {
        h = parts[0].parse().unwrap_or(0);
    }
    if parts.len() >= 2 {
        m = parts[1].parse().unwrap_or(0);
    }
    if parts.len() >= 3 {
        s = parts[2].parse().unwrap_or(0);
    }
    let mut total = h as u64 * 3600 + m as u64 * 60 + s as u64 + step as u64;
    total %= 24 * 3600;
    h = (total / 3600) as u32;
    m = ((total % 3600) / 60) as u32;
    s = (total % 60) as u32;
    format!("{h:02}:{m:02}:{s:02}")
}

/// `Timer(interval:, step:, running:, clock:, onTick:, tickSound:, …)` —
/// non-visual periodic ticker. `interval` is milliseconds (default 1000).
/// `step:` game-seconds added to `clock` each fire (default 1). `clock:` names
/// a string signal in `HH:MM:SS` form. `onTick:` runs the same handler actions
/// as a Button click. `tickSound:` / `tickVolume:` replay a WAV on every fire
/// (typewriter clicks) without rebuilding the tree. Optional Majora dial:
/// `orbitSeconds:` int signal + `sunX`/`sunY`/… Host must call
/// [`Reactive::poll_timers`] (web: via `mui_host_frame_poll`).
fn build_timer(ctx: &mut Ctx, el: &Element) -> Result<()> {
    let interval = style::f32_prop(el, "interval")
        .or_else(|| dim_prop(ctx, el, "interval"))
        .unwrap_or(1000.0)
        // Allow sub-frame intervals so game clocks can tick +1 sec many times/s.
        .max(4.0) as u64;
    let step_secs = style::f32_prop(el, "step")
        .or_else(|| dim_prop(ctx, el, "step"))
        .unwrap_or(1.0)
        .max(1.0) as u32;
    let running = prop_bool(el, "running").unwrap_or(true);
    let running_sig = find_prop(el, "running").and_then(|p| match &p.value {
        PropValue::Expr(e) => match &e.kind {
            ExprKind::Ident(n) => ctx.signal(n).cloned(),
            _ => None,
        },
        _ => None,
    });
    // `clock: clockSignal` must be the signal *name* (ident), not its value.
    let clock = match &find_prop(el, "clock").map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(n) => ctx.string_signal(n).cloned(),
            ExprKind::Literal(Literal::Str(tpl)) => {
                let name = render_template_raw(tpl).replace("{}", "");
                ctx.string_signal(&name).cloned()
            }
            _ => None,
        },
        _ => None,
    };
    // Prefer full-block interpreter so `onTick: { x += 1 ; if x >= N { … } }`
    // actually runs the `if` (flat HandlerAction parse drops it).
    let on_tick = handler_block_closure(ctx, el, "onTick")
        .or_else(|| handler_apply_closure(ctx, el, "onTick"))
        .map(|f| RefCell::new(f));
    let orbit_secs = int_signal_prop(ctx, el, "orbitSeconds")
        .or_else(|| int_signal_prop(ctx, el, "orbit"));
    let orbit_size = style::f32_prop(el, "orbitSize")
        .or_else(|| dim_prop(ctx, el, "orbitSize"))
        .unwrap_or(148.0);
    let orbit_icon = style::f32_prop(el, "orbitIcon")
        .or_else(|| dim_prop(ctx, el, "orbitIcon"))
        .unwrap_or(28.0);
    let orbit_origin_x = style::f32_prop(el, "orbitX")
        .or_else(|| dim_prop(ctx, el, "orbitX"))
        .unwrap_or(0.0);
    let orbit_origin_y = style::f32_prop(el, "orbitY")
        .or_else(|| dim_prop(ctx, el, "orbitY"))
        .unwrap_or(0.0);
    // 1 = pixel signals (legacy); 10 = deci-px → MUI `x: sunX / 10` for smooth motion.
    let orbit_unit = style::f32_prop(el, "orbitUnit")
        .or_else(|| dim_prop(ctx, el, "orbitUnit"))
        .unwrap_or(1.0)
        .max(1.0);
    // Game-seconds per fire for orbit interp; default matches Majora `clockSec += 24`.
    let orbit_step = style::f32_prop(el, "orbitStep")
        .or_else(|| dim_prop(ctx, el, "orbitStep"))
        .unwrap_or(if orbit_secs.is_some() {
            24.0
        } else {
            step_secs as f32
        })
        .max(0.0);
    let sun_x = int_signal_prop(ctx, el, "sunX");
    let sun_y = int_signal_prop(ctx, el, "sunY");
    let moon_x = int_signal_prop(ctx, el, "moonX");
    let moon_y = int_signal_prop(ctx, el, "moonY");
    let hand_x = int_signal_prop(ctx, el, "handX");
    let hand_y = int_signal_prop(ctx, el, "handY");
    let hour_hand = int_signal_prop(ctx, el, "hourHand");
    let min_hand = int_signal_prop(ctx, el, "minHand");
    let hour_rot = int_signal_prop(ctx, el, "hourRotation")
        .or_else(|| int_signal_prop(ctx, el, "hourRot"));
    let min_rot = int_signal_prop(ctx, el, "minRotation")
        .or_else(|| int_signal_prop(ctx, el, "minRot"));
    let tick_sound_path = prop_string_value(ctx, el, "tickSound")
        .or_else(|| prop_string_value(ctx, el, "sound"))
        .filter(|s| !s.is_empty());
    let tock_sound_path = prop_string_value(ctx, el, "tockSound")
        .or_else(|| prop_string_value(ctx, el, "tacSound"))
        .filter(|s| !s.is_empty());
    let tick_sound_gain = style::f32_prop(el, "tickVolume")
        .or_else(|| style::f32_prop(el, "volume"))
        .unwrap_or(0.45);
    let tick_sound = tick_sound_path.as_ref().and_then(|path| {
        match Sound::load_wav(path) {
            Ok(mut s) => {
                s.set_gain(tick_sound_gain);
                Some(s)
            }
            Err(_) => {
                // Soft-fail: WAV may arrive in MEMFS later (retry on fire).
                eprintln!("[mui] Timer tickSound: could not load '{path}' (will retry)");
                None
            }
        }
    });
    let tock_sound = tock_sound_path.as_ref().and_then(|path| {
        match Sound::load_wav(path) {
            Ok(mut s) => {
                s.set_gain(tick_sound_gain);
                Some(s)
            }
            Err(_) => {
                eprintln!("[mui] Timer tockSound: could not load '{path}' (will retry)");
                None
            }
        }
    });
    let stop_when = int_signal_prop(ctx, el, "stopWhen")
        .or_else(|| int_signal_prop(ctx, el, "until"));
    let stop_at = style::f32_prop(el, "stopAt")
        .or_else(|| dim_prop(ctx, el, "stopAt"))
        .or_else(|| style::f32_prop(el, "untilAt"))
        .map(|v| v as i32)
        .unwrap_or(i32::MAX);
    // Static string of the typed text — gates tickSound on non-whitespace chars.
    let tick_text = prop_string_value(ctx, el, "tickText")
        .or_else(|| prop_string_value(ctx, el, "typeText"))
        .filter(|s| !s.is_empty());
    // `tickEvery: 60` → clock-hand tick once per game minute (needs orbitSeconds).
    let tick_every = style::f32_prop(el, "tickEvery")
        .or_else(|| dim_prop(ctx, el, "tickEvery"))
        .map(|v| v as i32)
        .unwrap_or(1)
        .max(1);
    // Real-time pendulum cadence (ms). 0 = off (use tickEvery only).
    let tick_period_ms = style::f32_prop(el, "tickPeriodMs")
        .or_else(|| dim_prop(ctx, el, "tickPeriodMs"))
        .or_else(|| style::f32_prop(el, "pendulumMs"))
        .map(|v| v.max(0.0) as u64)
        .unwrap_or(0);
    let tick_when = int_signal_prop(ctx, el, "tickWhen");
    let tick_vol = int_signal_prop(ctx, el, "tickVol");
    // hourHand/minHand alone still need orbitSeconds as the time source.
    if clock.is_none()
        && on_tick.is_none()
        && orbit_secs.is_none()
        && tick_sound.is_none()
        && tick_sound_path.is_none()
    {
        return Ok(());
    }
    let persist_key = {
        use std::collections::hash_map::DefaultHasher;
        use std::hash::{Hash, Hasher};
        let mut h = DefaultHasher::new();
        interval.hash(&mut h);
        tick_sound_path.hash(&mut h);
        stop_at.hash(&mut h);
        // Distinguish prologue vs game-clock timers that share interval.
        el.span.start.hash(&mut h);
        h.finish()
    };
    let now = unsafe { mocida::sys::SDL_GetTicks() } as u64;
    let last = TIMER_LAST_MS.with(|m| m.borrow().get(&persist_key).copied()).unwrap_or(now);
    let entry = TimerEntry {
        interval_ms: interval,
        elapsed_ms: int_signal_prop(ctx, el, "elapsedMs"),
        last_ms: Cell::new(last),
        step_secs,
        running,
        running_sig,
        on_tick,
        clock,
        orbit_secs,
        orbit_size,
        orbit_icon,
        orbit_origin_x,
        orbit_origin_y,
        orbit_unit,
        orbit_step,
        sun_x,
        sun_y,
        moon_x,
        moon_y,
        hand_x,
        hand_y,
        hour_hand,
        min_hand,
        hour_rot,
        min_rot,
        tick_sound: RefCell::new(tick_sound),
        tick_sound_path,
        tock_sound: RefCell::new(tock_sound),
        tock_sound_path,
        tick_sound_gain,
        tick_text,
        tick_every,
        tick_period_ms,
        tick_when,
        tick_vol,
        sfx_phase: Cell::new(0),
        last_sfx_ms: Cell::new(now.wrapping_sub(tick_period_ms.max(1))),
        stop_when,
        stop_at,
        persist_key,
    };
    // Seed dial positions once so the first frame isn't stuck at (0,0).
    let _ = apply_timer_orbit(&entry, now);
    ctx.reactive.timers.push(entry);
    Ok(())
}

/// `Gamepad(connected:, kind:, name:, onInput:, onConfirm:, …)` — non-visual.
/// Polls SDL pads every frame (via [`Reactive::poll_timers`]): hotplug, kind
/// (`playstation`/`xbox`/`nintendo`/`generic`), and edge-triggered virtual
/// keys. Nintendo Confirm = East (A); Xbox/PS Confirm = South (A/✕).
fn build_gamepad(ctx: &mut Ctx, el: &Element) -> Result<()> {
    let left_trigger = int_signal_prop(ctx, el, "leftTrigger");
    let active = int_signal_prop(ctx, el, "active");
    let model = str_signal_prop(ctx, el, "model");
    let connected = int_signal_prop(ctx, el, "connected");
    let kind = str_signal_prop(ctx, el, "kind");
    let name = str_signal_prop(ctx, el, "name");
    let on_input = key_handler_closure(ctx, el, "onInput").map(RefCell::new);
    let on_confirm = handler_apply_closure(ctx, el, "onConfirm").map(RefCell::new);
    let on_cancel = handler_apply_closure(ctx, el, "onCancel").map(RefCell::new);
    let on_up = handler_apply_closure(ctx, el, "onUp").map(RefCell::new);
    let on_down = handler_apply_closure(ctx, el, "onDown").map(RefCell::new);
    let on_left = handler_apply_closure(ctx, el, "onLeft").map(RefCell::new);
    let on_right = handler_apply_closure(ctx, el, "onRight").map(RefCell::new);
    let on_start = handler_apply_closure(ctx, el, "onStart").map(RefCell::new);
    if connected.is_none() && left_trigger.is_none() && active.is_none() && model.is_none()
        && kind.is_none()
        && name.is_none()
        && on_input.is_none()
        && on_confirm.is_none()
        && on_cancel.is_none()
        && on_up.is_none()
        && on_down.is_none()
        && on_left.is_none()
        && on_right.is_none()
        && on_start.is_none()
    {
        return Ok(());
    }
    // Seed from live pad so a structural rebuild doesn't re-fire Connect.
    let live = mocida::input::poll_gamepad();
    if !live {
        if let Some(sig) = &connected { let _ = sig.borrow_mut().set(0); }
        if let Some(sig) = &kind { let _ = sig.borrow_mut().set(String::new()); }
        if let Some(sig) = &name { let _ = sig.borrow_mut().set(String::new()); }
    }
    let mut prev_btns = [false; 15];
    let mut prev_dir: u8 = 0;
    if live {
        if let Some(sig) = &connected {
            let _ = sig.borrow_mut().set(1);
        }
        let k = mocida::input::pad_kind();
        let n = mocida::input::pad_name();
        if let Some(sig) = &kind {
            let _ = sig.borrow_mut().set(k);
        }
        if let Some(sig) = &name {
            let _ = sig.borrow_mut().set(n);
        }
        for i in 0..15 {
            prev_btns[i] = mocida::input::pad_button(i as i32);
        }
        const DEAD: f32 = 0.55;
        let ax = mocida::input::pad_axis(0);
        let ay = mocida::input::pad_axis(1);
        if prev_btns[mocida::input::btn::DPAD_UP as usize] || ay < -DEAD {
            prev_dir |= 1;
        }
        if prev_btns[mocida::input::btn::DPAD_DOWN as usize] || ay > DEAD {
            prev_dir |= 2;
        }
        if prev_btns[mocida::input::btn::DPAD_LEFT as usize] || ax < -DEAD {
            prev_dir |= 4;
        }
        if prev_btns[mocida::input::btn::DPAD_RIGHT as usize] || ax > DEAD {
            prev_dir |= 8;
        }
    }
    ctx.reactive.gamepads.push(RefCell::new(GamepadEntry {
        left_trigger, active, model, device: mocida::input::pad_id(),
        connected,
        kind,
        name,
        prev_btns,
        prev_dir,
        was_connected: live,
        on_input,
        on_confirm,
        on_cancel,
        on_up,
        on_down,
        on_left,
        on_right,
        on_start,
    }));
    Ok(())
}

fn str_signal_prop(ctx: &Ctx, el: &Element, name: &str) -> Option<Rc<RefCell<Signal<String>>>> {
    match &find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => match &e.kind {
            ExprKind::Ident(n) => ctx.string_signal(n).cloned(),
            ExprKind::Literal(Literal::Str(tpl)) => {
                let n = render_template_raw(tpl).replace("{}", "");
                ctx.string_signal(&n).cloned()
            }
            _ => None,
        },
        _ => None,
    }
}

/// `Audio("clip.wav", volume:, gain:, autoplay:, trigger:)` — a non-visual one-shot sound
/// (mocida's `UISound`). The positional arg (or `source:`/`src:`) is the WAV
/// path. `volume:`/`gain:` sets the gain (1.0 = original). It plays on load
/// unless `autoplay: false`. The clip is stashed in the reactive state so it
/// outlives this build and finishes playing (a dropped `Sound` stops). Returns
/// no widget — handled in `build_node`, so it never disturbs the layout.
fn build_audio(ctx: &mut Ctx, el: &Element) -> Result<()> {
    if let Some(sanity) = int_signal_prop(ctx, el, "worldSanity") {
        ctx.reactive.world_track = world_audio_bind::Track::bind(ctx, el, sanity);
        return Ok(());
    }
    let source = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .or_else(|| prop_string_value(ctx, el, "source"))
        .or_else(|| prop_string_value(ctx, el, "src"))
        .unwrap_or_default();
    if source.is_empty() {
        return Ok(());
    }
    if let Some(level) = int_signal_prop(ctx, el, "fieldLevel") {
        let voice = field_audio::Emitter::bind(ctx, el, source, level);
        ctx.reactive.field_voices.push(voice);
        return Ok(());
    }
    // Soft-fail: a missing WAV must not abort the whole view (prologue used to
    // go black / stuck when typewriter.wav failed to load).
    let mut sound = match Sound::load_wav(&source) {
        Ok(s) => s,
        Err(_) => {
            eprintln!("[mui] Audio: could not load '{source}'");
            return Ok(());
        }
    };
    if let Some(sig) = int_signal_prop(ctx, el, "volStep") {
        let steps = sig.borrow().get().clamp(0, 10);
        sound.set_gain(steps as f32 / 10.0);
    } else if let Some(g) = style::f32_prop(el, "volume").or_else(|| style::f32_prop(el, "gain")) {
        sound.set_gain(g);
    }
    if prop_bool(el, "autoplay").unwrap_or(true) {
        sound.play();
    }
    if let Some(trigger) = int_signal_prop(ctx, el, "trigger") {
        let sound = Rc::new(RefCell::new(sound));
        let volume = int_signal_prop(ctx, el, "volStep");
        let trigger_ptr = trigger.borrow().as_ptr();
        if let Ok(subscription) = trigger.borrow_mut().subscribe(move |_| {
            if unsafe { mocida::sys::UISignal_GetInt(trigger_ptr) } == 0 {
                return;
            }
            let mut sound = sound.borrow_mut();
            if let Some(volume) = &volume {
                sound.set_gain(volume.borrow().get().clamp(0, 10) as f32 / 10.0);
            }
            sound.play();
        }) {
            ctx.reactive._subs.push(subscription);
        };
    } else {
        ctx.reactive._sounds.push(sound);
    }
    Ok(())
}

/// `Dialog(cardWidth:, cardHeight:, radius:, cardColor:/background:,
/// backdropColor:, dismissOnBackdrop:, visible:) { children }` — a modal-ish
/// overlay (mocida's `UIDialog`): a translucent backdrop plus a centered card
/// holding the children. Children are positioned relative to the card's
/// top-left (use `x:`/`y:` to place them). `visible: false` builds it hidden.
fn build_dialog(ctx: &mut Ctx, el: &Element, _layout: &mut Layout) -> Result<Widget> {
    let card_w = dim_prop(ctx, el, "cardWidth")
        .or_else(|| dim_prop(ctx, el, "width"))
        .unwrap_or(360.0);
    let card_h = dim_prop(ctx, el, "cardHeight")
        .or_else(|| dim_prop(ctx, el, "height"))
        .unwrap_or(200.0);
    let mut dlg = Dialog::new(card_w, card_h)?;
    if let Some(c) = style::color_prop(el, "cardColor").or_else(|| style::background(el)) {
        dlg = dlg.card_color(to_color(c));
    }
    if let Some(c) = style::color_prop(el, "backdropColor") {
        dlg = dlg.backdrop_color(to_color(c));
    }
    if let Some(r) = style::f32_prop(el, "radius") {
        dlg = dlg.radius(r);
    }
    if prop_bool(el, "dismissOnBackdrop").unwrap_or(false) {
        dlg = dlg.dismiss_on_backdrop(true);
    }

    // Children live inside the card; position them against a fresh cursor so
    // their `x:`/`y:` are relative to the card's top-left, not the window.
    let mut card_layout = Layout::root();
    for child in &el.children {
        if let Some(w) = build_node(ctx, child, &mut card_layout)? {
            dlg.add_content(w)?;
        }
    }

    if prop_bool(el, "visible").unwrap_or(true) {
        dlg.show();
    }
    // The dialog paints its own fullscreen backdrop + centered card, so it isn't
    // placed by the layout cursor; it's returned as-is for `build_element` to
    // attach `id:` / `onKeyInput:`.
    Ok(dlg.into_widget()?)
}

/// `Popup(x:, y:, width:, height:, background:, radius:, shadow:, padding:,
/// gap:, borderColor:, borderWidth:, zIndex:, visible:) { children }` — a
/// non-modal floating card. It builds exactly like a `Rectangle` container but
/// draws above its siblings via a high `zIndex` (default 1000), so it can sit at
/// an absolute `x`/`y` as an overlay. `visible: false` is handled in
/// `build_node` (renders nothing).
fn build_popup(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let z = style::f32_prop(el, "zIndex")
        .map(|z| z as i32)
        .unwrap_or(1000);
    let widget = build_rectangle(ctx, el, layout)?;
    Ok(widget.z_index(z))
}

/// `MouseArea(onClick:, onEnter:, …) { children }` — a transparent interaction
/// surface laid over its content. The children render inside a container that
/// also defines the hit bounds; the area itself draws nothing (unless given a
/// `background`) and captures mouse events anywhere over that box. Handler
/// props: `onClick`/`onRelease`/`onMouseUp` (release), `onPress`/`onMouseDown`,
/// `onEnter`/`onHover`, `onLeave`/`onExit`, `onMove`, `onDoubleClick`, and the
/// drag trio `onDragStart`/`onDrag`/`onDragEnd` (with `draggable: true`). Also
/// `cursor:`, `enabled:`, `background:`/`radius:`/`border*`, `width`/`height`.
/// `FileDrop(prompt:, onDrop:, background:, activeBackground:, borderColor:,
/// activeBorderColor:, textColor:, fontSize:, width:, height:, x:, y:)` →
/// a `UIFileDrop` drop target. On a dropped file it writes the absolute path
/// into the `onDrop` string signal; a host watches that signal, imports the
/// file, then clears the signal (so re-dropping the same path fires again).
fn build_filedrop(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let prompt = prop_string_value(ctx, el, "prompt")
        .unwrap_or_else(|| "Drop files here".to_string());
    let mut fd = mocida::file_drop::FileDrop::new(&prompt)?;
    if let Some(fs) = style::f32_prop(el, "fontSize") {
        fd = fd.font_size(fs);
    }
    // The C FileDrop only draws its prompt when a font family is set (Text has a
    // built-in default; FileDrop doesn't). Resolve a UI font so the prompt shows.
    let fam = prop_string_value(ctx, el, "fontFamily")
        .and_then(|n| mocida::text::get_font(&n))
        .or_else(|| mocida::text::get_font("Helvetica"))
        .or_else(|| mocida::text::get_font("Arial"))
        .or_else(|| mocida::text::get_font("DejaVu Sans"));
    if let Some(path) = fam {
        fd = fd.font_family(&path)?;
    }
    let transparent = Rgba { r: 0, g: 0, b: 0, a: 0 };
    let bg = style::background(el).unwrap_or(transparent);
    let active_bg = style::color_prop(el, "activeBackground").unwrap_or(bg);
    let border = style::color_prop(el, "borderColor").unwrap_or(transparent);
    let active_border = style::color_prop(el, "activeBorderColor").unwrap_or(border);
    let text = style::color_prop(el, "textColor")
        .or_else(|| style::color_prop(el, "color"))
        .unwrap_or(Rgba { r: 0x9d, g: 0xa0, b: 0xa8, a: 0xff });
    fd = fd.colors(
        to_color(bg),
        to_color(active_bg),
        to_color(border),
        to_color(active_border),
        to_color(text),
    );
    if let Some(sig) =
        prop_string_value(ctx, el, "onDrop").and_then(|n| ctx.string_signal(&n).cloned())
    {
        fd = fd.on_drop(move |path| {
            let _ = sig.borrow_mut().set(path.to_string());
        });
    }
    let w = dim_prop(ctx, el, "width").unwrap_or(ctx.avail_w.max(100.0));
    let h = dim_prop(ctx, el, "height").unwrap_or(120.0);
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    let widget = fd.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

fn build_mouse_area(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    // freeLayout Stack (not Rectangle): Rectangle's vertical flow overwrote
    // every child's x/y each frame, so `anchor: center` on an icon inside a
    // MouseArea could never stick — Align ran, then the next sibling/frame
    // path still looked top-left when alignment was deferred. freeLayout keeps
    // authored local coords and lets Align own centered children (same
    // contract as HUD Stacks).
    let bg = to_color(style::background(el).unwrap_or(Rgba {
        r: 0,
        g: 0,
        b: 0,
        a: 0,
    }));
    let mut stack = Stack::new(StackOrientation::Vertical)?
        .free_layout(true)
        .background(bg);
    if let Some(r) = style::f32_prop(el, "radius") {
        stack = stack.radius(r);
    }
    if let (Some(bw), Some(bc)) = (
        style::f32_prop(el, "borderWidth"),
        style::color_prop(el, "borderColor"),
    ) {
        stack = stack.border(to_color(bc), bw);
    } else if let Some(bw) = style::f32_prop(el, "borderWidth") {
        stack = stack.border(Color::TRANSPARENT, bw);
    }
    if let Some((pl, pt, pr, pb)) = stack_layout::spacing(el, "padding", Some(&ctx.reactive)) {
        stack = stack.padding(pl, pt, pr, pb);
    }

    // Build children + measure (avail threaded like build_rectangle).
    ctx.declare_signals(&el.children);
    let explicit_w = dim_prop(ctx, el, "width");
    let explicit_h = dim_prop(ctx, el, "height");
    let saved_avail = (ctx.avail_w, ctx.avail_h);
    let saved_orient = ctx.parent_horizontal;
    ctx.avail_w = explicit_w.unwrap_or(ctx.avail_w).max(0.0);
    ctx.avail_h = explicit_h.unwrap_or(ctx.avail_h).max(0.0);
    ctx.parent_horizontal = None;
    let mut child_layout = Layout::root();
    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    // Scene3D children — for float orbit (sub-degree, no int-signal stepping).
    let mut orbit_scenes: Vec<*mut mocida::sys::UIScene3D> = Vec::new();
    for node in &el.children {
        let before_h = child_layout.content_height();
        if let Some(widget) = build_node(ctx, node, &mut child_layout)? {
            // An `if` / `for` group builds its own wrapper without advancing
            // this layout; count its real box so the overlay lines up.
            let (ww, wh) = unsafe {
                let p = widget.as_ptr();
                if p.is_null() {
                    (0.0, 0.0)
                } else {
                    ((*p).width.as_ref().copied().unwrap_or(0.0), (*p).height.as_ref().copied().unwrap_or(0.0))
                }
            };
            if let Node::Element(child) = node {
                if child.name == "Scene3D" || child.name == "Scene25D" {
                    let sp = unsafe { mocida::sys::UIScene3D_FromWidget(widget.as_ptr()) };
                    if !sp.is_null() {
                        orbit_scenes.push(sp);
                    }
                }
            }
            let advanced = (child_layout.content_height() - before_h).max(0.0);
            stack.add(widget)?;
            content_w = content_w.max(child_layout.content_width()).max(ww);
            content_h += if advanced > 0.0 { advanced } else { wh };
        }
    }
    ctx.avail_w = saved_avail.0;
    ctx.avail_h = saved_avail.1;
    ctx.parent_horizontal = saved_orient;

    let w = explicit_w.unwrap_or(content_w.max(1.0));
    let h = explicit_h.unwrap_or(content_h.max(1.0));

    // The interaction surface: sized to the whole box and overlaid back to the
    // top (it sits AFTER the content in the rect's vertical flow, so a negative
    // top margin of the content height returns it to the origin, covering it).
    let mut area = MouseArea::new()?;
    if !el.children.is_empty() {
        area = area.nested_first(true);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        area = area.cursor(cursor_from(&c));
    }
    if eval_bool_prop(ctx, el, "enabled") == Some(false) {
        area = area.enabled(false);
    }
    if prop_bool(el, "draggable").unwrap_or(false) {
        area = area.draggable(true);
    }
    // Float orbit: `orbit: true` (default when a Scene3D child is present) writes
    // yaw/pitch in degrees with sub-pixel deltas — buttery 360° spin, no int
    // signal rounding. `orbitSpeed:` degrees per pixel (default 0.55).
    let want_orbit = !orbit_scenes.is_empty() && prop_bool(el, "orbit").unwrap_or(true);
    let scene_pick = prop_string_value(ctx, el, "scenePickSignal")
        .and_then(|name| ctx.string_signal(&name).cloned())
        .zip(orbit_scenes.first().copied());
    let scene_move_signal = prop_string_value(ctx, el, "sceneTransformSignal")
        .and_then(|name| ctx.string_signal(&name).cloned());
    let move_captured = Rc::new(Cell::new(false));
    let drag_scene = scene_pick.as_ref().map(|(_, scene)| *scene);
    let scene_press = Rc::new(Cell::new(None::<(f32, f32)>));
    let orbit_started = Rc::new(Cell::new(false));
    let scene_zoom = int_signal_prop(ctx, el, "sceneZoomSignal");
    let zoom_unit = style::f32_prop(el, "sceneZoomUnit").unwrap_or(100.0).clamp(100.0, 1000.0);
    let scene_targets = ["sceneTargetXSignal", "sceneTargetYSignal", "sceneTargetZSignal"]
        .map(|name| str_signal_prop(ctx, el, name));
    let update_camera_target = match (orbit_scenes.first().copied(), scene_targets) {
        (Some(scene), [Some(x), Some(y), Some(z)]) => {
            let targets = [x, y, z];
            Some(move |x, y, dx, dy, zoom| {
                let mut target = [0.0; 3];
                unsafe {
                    mocida::sys::UIScene3D_CameraTargetForGesture(
                        scene, x, y, dx, dy, zoom, target.as_mut_ptr(),
                    );
                }
                for (signal, coordinate) in targets.iter().zip(target) {
                    let _ = signal.borrow_mut().set(coordinate.to_string());
                }
            })
        }
        _ => None,
    };
    if let (Some(zoom), Some(update_target)) = (scene_zoom.clone(), update_camera_target.clone()) {
        area = area.on(MouseAreaEvent::Wheel, move |ev| {
            let current = zoom.borrow().get();
            let scaled = (current as f32 * (ev.dy.clamp(-5.0, 5.0) * 0.13).exp()).round() as i32;
            let next = if ev.dy > 0.0 {
                scaled.max(current + 1)
            } else if ev.dy < 0.0 {
                scaled.min(current - 1)
            } else {
                current
            }.clamp((zoom_unit * 0.02) as i32, (zoom_unit * 32.0) as i32);
            if next != current {
                update_target(ev.x, ev.y, 0.0, 0.0, next as f32 / zoom_unit);
                let _ = zoom.borrow_mut().set(next);
            }
        });
    }
    if want_orbit {
        area = area.draggable(true);
        if find_prop(el, "cursor").is_none() {
            area = area.cursor(Cursor::Move);
        }
        let speed = style::f32_prop(el, "orbitSpeed")
            .or_else(|| style::f32_prop(el, "orbitSensitivity"))
            .unwrap_or(0.55)
            .clamp(0.05, 4.0);
        let inv_y: f32 = if prop_bool(el, "dragInvertY").unwrap_or(true) {
            -1.0
        } else {
            1.0
        };
        let scenes = orbit_scenes;
        area = area.on(MouseAreaEvent::Drag, move |ev| {
            for &sp in &scenes {
                let cam = unsafe { mocida::sys::UIScene3D_Camera(sp) };
                if cam.is_null() {
                    continue;
                }
                unsafe {
                    (*cam).yaw += ev.dx * speed;
                    (*cam).pitch += ev.dy * inv_y * speed;
                }
            }
        });
    }
    // Drag-to-resize splitter: `dragXSignal`/`dragYSignal: "name"` accumulate the
    // per-tick drag delta into an int signal, then flag the tree dirty so the host
    // rebuilds with the new size (numeric props are evaluated at build time, so a
    // rebuild is how a width/height change takes effect). `dragInvertX/Y: true`
    // flips the sign for a handle on the far edge of the resized element (e.g. a
    // panel docked on the right grows as its LEFT-edge handle moves left). The host
    // clamps the signal to a sane range.
    let drag_x_sig =
        prop_string_value(ctx, el, "dragXSignal").and_then(|n| ctx.signal(&n).cloned());
    let drag_y_sig =
        prop_string_value(ctx, el, "dragYSignal").and_then(|n| ctx.signal(&n).cloned());
    if !want_orbit && (drag_x_sig.is_some() || drag_y_sig.is_some()) {
        area = area.draggable(true);
        // A resize handle gets the matching resize cursor automatically (↔ for a
        // horizontal/width drag, ↕ for a vertical/height drag) — like a browser —
        // unless an explicit `cursor:` already set a non-default one.
        if find_prop(el, "cursor").is_some() {
            // Explicit cursor (applied above) wins, e.g. `move` for a pan surface.
        } else if drag_x_sig.is_some() {
            area = area.cursor(Cursor::EwResize);
        } else {
            area = area.cursor(Cursor::NsResize);
        }
        let inv_x: f32 = if prop_bool(el, "dragInvertX").unwrap_or(false) {
            -1.0
        } else {
            1.0
        };
        let inv_y: f32 = if prop_bool(el, "dragInvertY").unwrap_or(false) {
            -1.0
        } else {
            1.0
        };
        // Accumulate the delta into the signal each drag tick. We DON'T flag the
        // tree dirty (no rebuild): a rebuild mid-drag would recreate — and thus
        // cancel — this MouseArea. Instead, signal-bound `width`/`height` props are
        // reactive (subscribe_reactive_size), so setting the signal resizes the
        // affected widgets LIVE this frame. Smooth drag, no rebuild.
        let move_captured = move_captured.clone();
        let scene_press = scene_press.clone();
        let orbit_started = orbit_started.clone();
        area = area.on(MouseAreaEvent::Drag, move |ev| {
            let (mut dx, mut dy) = (ev.dx, ev.dy);
            if drag_scene.is_some() && ev.button != 1 {
                if ev.button == 2 || ev.button == 3 {
                    if let (Some(zoom), Some(update_target)) = (&scene_zoom, &update_camera_target) {
                        update_target(ev.x, ev.y, dx, dy, zoom.borrow().get() as f32 / zoom_unit);
                    }
                }
                return;
            }
            if move_captured.get() {
                if let Some(scene) = drag_scene {
                    unsafe { mocida::sys::UIScene3D_UpdateTransform(scene, ev.x, ev.y) };
                }
                return;
            }
            if !orbit_started.get() {
                if let Some((x, y)) = scene_press.get() {
                    (dx, dy) = (ev.x - x, ev.y - y);
                    if dx.hypot(dy) <= 4.0 {
                        return;
                    }
                    orbit_started.set(true);
                }
            }
            if let Some(s) = &drag_x_sig {
                let cur = s.borrow().get();
                let next = cur + (dx * inv_x).round() as i32;
                if next != cur {
                    let _ = s.borrow_mut().set(next);
                }
            }
            if let Some(s) = &drag_y_sig {
                let cur = s.borrow().get();
                let next = cur + (dy * inv_y).round() as i32;
                if next != cur {
                    let _ = s.borrow_mut().set(next);
                }
            }
        });
    }
    // `clickXSignal`/`clickYSignal: "name"` write the press position (absolute
    // renderer coords) into int signals — the color picker maps a click in the
    // sat/val square / hue bar to a value. Press-based (not drag) so the popup can
    // rebuild on each pick without cancelling an in-flight drag.
    let click_x_sig =
        prop_string_value(ctx, el, "clickXSignal").and_then(|n| ctx.signal(&n).cloned());
    let click_y_sig =
        prop_string_value(ctx, el, "clickYSignal").and_then(|n| ctx.signal(&n).cloned());
    // `pressedSignal: "name"` holds 1 while the button is down on this area and
    // 0 after it's released — with clickX/Y (press point) and dragX/Y (moved
    // so far) a host can run press / drag / release tools (scene gizmos). Each
    // event has one callback slot, so it shares the MouseDown handler below and
    // every MouseUp handler.
    let pressed_sig = prop_string_value(ctx, el, "pressedSignal").and_then(|n| ctx.signal(&n).cloned());
    let release = {
        let p = pressed_sig.clone();
        move || {
            if let Some(s) = &p {
                let _ = s.borrow_mut().set(0);
            }
        }
    };
    if click_x_sig.is_some() || click_y_sig.is_some() || pressed_sig.is_some() {
        let pressed = pressed_sig.clone();
        area = area.on(MouseAreaEvent::MouseDown, move |ev| {
            if let Some(s) = &pressed {
                let _ = s.borrow_mut().set(1);
            }
            if let Some(s) = &click_x_sig {
                let _ = s.borrow_mut().set(ev.x.round() as i32);
            }
            if let Some(s) = &click_y_sig {
                let _ = s.borrow_mut().set(ev.y.round() as i32);
            }
        });
    }

    // Internal drag-and-drop. `dragData: "<payload>"` marks a drag SOURCE: it
    // doesn't move itself — it drives the well-known ghost signals
    // (drag_ghost_active/label/x/y) so an always-rendered ghost widget can follow
    // the cursor, and the payload is delivered to a drop target on release.
    if let Some(payload) = prop_string_value(ctx, el, "dragData") {
        if !payload.is_empty() {
            area = area.drag_data(&payload);
            let label = prop_string_value(ctx, el, "dragLabel").unwrap_or_else(|| payload.clone());
            let active = ctx.string_signal("drag_ghost_active").cloned();
            let lbl = ctx.string_signal("drag_ghost_label").cloned();
            let gx = ctx.signal("drag_ghost_x").cloned();
            let gy = ctx.signal("drag_ghost_y").cloned();
            {
                let (active, lbl, gx, gy, label) =
                    (active.clone(), lbl.clone(), gx.clone(), gy.clone(), label);
                area = area.on(MouseAreaEvent::DragStart, move |ev| {
                    if let Some(s) = &active { let _ = s.borrow_mut().set("1".to_string()); }
                    if let Some(s) = &lbl { let _ = s.borrow_mut().set(label.clone()); }
                    if let Some(s) = &gx { let _ = s.borrow_mut().set(ev.x.round() as i32); }
                    if let Some(s) = &gy { let _ = s.borrow_mut().set(ev.y.round() as i32); }
                });
            }
            {
                let (gx, gy) = (gx.clone(), gy.clone());
                area = area.on(MouseAreaEvent::Drag, move |ev| {
                    if let Some(s) = &gx { let _ = s.borrow_mut().set(ev.x.round() as i32); }
                    if let Some(s) = &gy { let _ = s.borrow_mut().set(ev.y.round() as i32); }
                });
            }
            area = area.on(MouseAreaEvent::DragEnd, move |_| {
                if let Some(s) = &active { let _ = s.borrow_mut().set("0".to_string()); }
            });
        }
    }
    // `dropData` + `onDropSignal`: a drop TARGET. On drop it sets the named
    // string signal to "payload␁dropData" so the host can route the drop.
    if let Some(drop_id) = prop_string_value(ctx, el, "dropData") {
        if let Some(sig) =
            prop_string_value(ctx, el, "onDropSignal").and_then(|n| ctx.string_signal(&n).cloned())
        {
            area = area.drop_data(&drop_id);
            area = area.on_drop(move |payload, dropdata| {
                let _ = sig.borrow_mut().set(format!("{payload}\u{1}{dropdata}"));
            });
        }
    }

    const EVENTS: &[(&str, MouseAreaEvent)] = &[
        ("onClick", MouseAreaEvent::MouseUp),
        ("onRelease", MouseAreaEvent::MouseUp),
        ("onMouseUp", MouseAreaEvent::MouseUp),
        ("onPress", MouseAreaEvent::MouseDown),
        ("onMouseDown", MouseAreaEvent::MouseDown),
        ("onEnter", MouseAreaEvent::HoverEnter),
        ("onHover", MouseAreaEvent::HoverEnter),
        ("onMouseEnter", MouseAreaEvent::HoverEnter),
        ("onLeave", MouseAreaEvent::HoverExit),
        ("onExit", MouseAreaEvent::HoverExit),
        ("onMouseLeave", MouseAreaEvent::HoverExit),
        ("onMove", MouseAreaEvent::MouseMove),
        ("onMouseMove", MouseAreaEvent::MouseMove),
        ("onDoubleClick", MouseAreaEvent::DoubleClick),
        ("onDragStart", MouseAreaEvent::DragStart),
        ("onDrag", MouseAreaEvent::Drag),
        ("onDragEnd", MouseAreaEvent::DragEnd),
    ];
    // `onRightClick: { … }` — recognised state mutations on a RIGHT mouse-button
    // RELEASE (button == 3), so the host can pop a context menu. Using the release
    // (not the press) means the matching button-up of the very same right-click
    // can't immediately re-close a freshly opened popup via its full-window
    // dismiss layer. Optional `rightClickXSignal`/`rightClickYSignal: "name"`
    // capture the position (absolute renderer coords) into int signals so the menu
    // can be placed at the cursor. Because MouseUp is a single callback slot, the
    // left-button `onClick` and the right-button `onRightClick` are merged into
    // ONE MouseUp handler dispatched by button (registering both separately would
    // have the later one clobber the earlier).
    let rc_x_sig =
        prop_string_value(ctx, el, "rightClickXSignal").and_then(|n| ctx.signal(&n).cloned());
    let rc_y_sig =
        prop_string_value(ctx, el, "rightClickYSignal").and_then(|n| ctx.signal(&n).cloned());
    let mut rc_handler = handler_apply_closure(ctx, el, "onRightClick");
    let has_right = rc_handler.is_some() || rc_x_sig.is_some() || rc_y_sig.is_some();

    // Forward call-site onClick from custom components (GameBtn → MouseArea).
    let pending_ma = if find_prop(el, "onClick").is_none()
        && find_prop(el, "onRelease").is_none()
        && find_prop(el, "onMouseUp").is_none()
    {
        ctx.pending_click.take()
    } else {
        None
    };
    let left_click = handler_block_closure(ctx, el, "onClick")
        .or_else(|| handler_apply_closure(ctx, el, "onClick"))
        .or_else(|| handler_block_closure(ctx, el, "onRelease"))
        .or_else(|| handler_apply_closure(ctx, el, "onRelease"))
        .or_else(|| handler_block_closure(ctx, el, "onMouseUp"))
        .or_else(|| handler_apply_closure(ctx, el, "onMouseUp"))
        .or_else(|| pending_ma.as_ref().and_then(|h| handler_block_from(ctx, h)))
        .or_else(|| pending_ma.as_ref().and_then(|h| handler_apply_from(ctx, h)));

    let mut up_taken = false;
    for (prop, ev) in EVENTS {
        // MouseUp is handled below (merged with pending / right-click).
        if *ev == MouseAreaEvent::MouseUp {
            continue;
        }
        if let Some(mut f) = handler_block_closure(ctx, el, prop)
            .or_else(|| handler_apply_closure(ctx, el, prop))
        {
            area = area.on(*ev, move |_| f());
        }
    }

    if has_right {
        let mut up = left_click;
        let release = release.clone();
        up_taken = true;
        area = area.on(MouseAreaEvent::MouseUp, move |ev| {
            release();
            if ev.button == 3 {
                if let Some(s) = &rc_x_sig {
                    let _ = s.borrow_mut().set(ev.x.round() as i32);
                }
                if let Some(s) = &rc_y_sig {
                    let _ = s.borrow_mut().set(ev.y.round() as i32);
                }
                if let Some(f) = &mut rc_handler {
                    f();
                }
            } else if let Some(f) = &mut up {
                f();
            }
        });
    } else if let Some(mut f) = left_click {
        let release = release.clone();
        up_taken = true;
        area = area.on(MouseAreaEvent::MouseUp, move |_| {
            release();
            f();
        });
    }
    if pressed_sig.is_some() && !up_taken {
        let release = release.clone();
        area = area.on(MouseAreaEvent::MouseUp, move |_| release());
    }
    if let Some((picked, scene)) = scene_pick {
        let press_at = scene_press.clone();
        let orbit = orbit_started.clone();
        let capture = move_captured.clone();
        let can_move = scene_move_signal.is_some();
        area = area.on(MouseAreaEvent::MouseDown, move |ev| {
            press_at.set((ev.button == 1).then_some((ev.x, ev.y)));
            orbit.set(false);
            if ev.button == 1 && can_move {
                capture.set(unsafe { mocida::sys::UIScene3D_BeginTransform(scene, ev.x, ev.y) });
            }
        });
        area = area.on(MouseAreaEvent::MouseUp, move |ev| {
            let pressed_at = scene_press.take();
            if move_captured.replace(false) {
                let mut delta = [0.0f32; 3];
                let mut tool = 0;
                let id = unsafe { mocida::sys::UIScene3D_EndTransform(scene, &mut tool, delta.as_mut_ptr()) };
                if let Some(moved) = &scene_move_signal {
                    if !id.is_null() && delta.iter().any(|component| component.abs() > 0.001) {
                        let key = unsafe { std::ffi::CStr::from_ptr(id) }.to_string_lossy();
                        let [dx, dy, dz] = delta;
                        let _ = moved.borrow_mut().set(format!("{tool},{dx},{dy},{dz}\n{key}"));
                    }
                }
                return;
            }
            let Some((x, y)) = pressed_at else { return };
            if ev.button != 1 || orbit_started.get() || (ev.x - x).hypot(ev.y - y) > 4.0 {
                return;
            }
            let id = unsafe { mocida::sys::UIScene3D_PickMesh(scene, ev.x, ev.y) };
            if !id.is_null() {
                let key = unsafe { std::ffi::CStr::from_ptr(id) }.to_string_lossy();
                let _ = picked.borrow_mut().set(key.into_owned());
            }
        });
    }
    // A drag released outside the area may not deliver MouseUp here; its
    // DragEnd does (unless the slot belongs to drag-and-drop).
    if pressed_sig.is_some() && prop_string_value(ctx, el, "dragData").is_none() && find_prop(el, "onDragEnd").is_none() {
        area = area.on(MouseAreaEvent::DragEnd, move |_| release());
    }
    // `hoverBackground:` — recolor the visible card on hover. The freeLayout
    // Stack is the card; flip its fill via UIStack_SetBackground.
    if let Some(hover_bg) = style::color_prop(el, "hoverBackground") {
        let stack_ptr = stack.as_ptr();
        let normal = bg;
        let hover = to_color(hover_bg);
        let p_enter = stack_ptr as usize;
        let p_exit = stack_ptr as usize;
        area = area.on(MouseAreaEvent::HoverEnter, move |_| unsafe {
            mocida::sys::UIStack_SetBackground(p_enter as *mut _, hover.into_raw());
        });
        area = area.on(MouseAreaEvent::HoverExit, move |_| unsafe {
            mocida::sys::UIStack_SetBackground(p_exit as *mut _, normal.into_raw());
        });
    }

    // Hit surface at local (0,0) covering the whole card (freeLayout — no
    // negative-margin pullback). Above content so drag/orbit wins over Scene3D
    // and Scroll content-pan arbitration.
    let area_widget = area
        .into_widget_sized(w, h)?
        .position(0.0, 0.0)
        .z_index(50);
    stack.add(area_widget)?;

    // Absolute placement: honour `x:`/`y:` (resolved via dim_prop so they can be
    // bound vars/signals — e.g. a color-swatch overlay item positioned from a
    // for-loop aux var), mirroring build_rectangle. Without this a MouseArea only
    // flow-positions, so an absolutely-placed clickable box piled at the origin.
    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    Ok(finish_placed(ctx, el, stack.into_widget_sized(w, h)?.position(x, y)))
}

/// SwiftUI-style gesture surface.
///
/// ```text
/// GestureArea(onTap:, onLongPress:, onSwipe:, onDragChanged:, …) { children }
/// TapGesture(onTap:) { … }
/// LongPressGesture(onLongPress:, longPressMs: 500) { … }
/// DragGesture(onDragChanged:, onDragEnded:) { … }
/// SwipeGesture(onSwipe:) { … }   // direction: 1 left, 2 right, 3 up, 4 down
/// ```
fn build_gesture_area(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut rect = Rectangle::new()?.color(to_color(style::background(el).unwrap_or(Rgba {
        r: 0,
        g: 0,
        b: 0,
        a: 0,
    })));
    if let Some(r) = style::f32_prop(el, "radius") {
        rect = rect.radius(r);
    }
    if let Some(bw) = style::f32_prop(el, "borderWidth") {
        rect = rect.border_width(bw);
    }
    if let Some(bc) = style::color_prop(el, "borderColor") {
        rect = rect.border_color(to_color(bc));
    }

    ctx.declare_signals(&el.children);
    let explicit_w = dim_prop(ctx, el, "width");
    let explicit_h = dim_prop(ctx, el, "height");
    let saved_avail = (ctx.avail_w, ctx.avail_h);
    let saved_orient = ctx.parent_horizontal;
    ctx.avail_w = explicit_w.unwrap_or(ctx.avail_w).max(0.0);
    ctx.avail_h = explicit_h.unwrap_or(ctx.avail_h).max(0.0);
    ctx.parent_horizontal = None;
    let mut child_layout = Layout::root();
    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    for node in &el.children {
        let before_h = child_layout.content_height();
        if let Some(widget) = build_node(ctx, node, &mut child_layout)? {
            let (ww, wh) = unsafe {
                let p = widget.as_ptr();
                if p.is_null() {
                    (0.0, 0.0)
                } else {
                    (
                        (*p).width.as_ref().copied().unwrap_or(0.0),
                        (*p).height.as_ref().copied().unwrap_or(0.0),
                    )
                }
            };
            let advanced = (child_layout.content_height() - before_h).max(0.0);
            rect.add_child(widget);
            content_w = content_w.max(child_layout.content_width()).max(ww);
            content_h += if advanced > 0.0 { advanced } else { wh };
        }
    }
    ctx.avail_w = saved_avail.0;
    ctx.avail_h = saved_avail.1;
    ctx.parent_horizontal = saved_orient;

    let w = explicit_w.unwrap_or(content_w.max(1.0));
    let h = explicit_h.unwrap_or(content_h.max(1.0));

    let mut area = GestureArea::new()?;
    if !el.children.is_empty() {
        area = area.nested_first(true);
    }
    if let Some(c) = style::enum_member(el, "cursor") {
        area = area.cursor(cursor_from(&c));
    }
    if eval_bool_prop(ctx, el, "enabled") == Some(false) {
        area = area.enabled(false);
    }
    if let Some(b) = eval_bool_prop(ctx, el, "exclusive") {
        area = area.exclusive(b);
    }
    if let Some(ms) = style::f32_prop(el, "longPressMs").or_else(|| style::f32_prop(el, "minimumDuration"))
    {
        area = area.long_press_ms(ms as i32);
    }
    if let Some(px) = style::f32_prop(el, "dragMinDistance").or_else(|| style::f32_prop(el, "minimumDistance"))
    {
        area = area.drag_min_distance(px);
    }
    if let Some(px) = style::f32_prop(el, "tapMaxDistance") {
        area = area.tap_max_distance(px);
    }
    if let Some(px) = style::f32_prop(el, "swipeMinDistance") {
        area = area.swipe_min_distance(px);
    }
    if let Some(v) = style::f32_prop(el, "swipeMinVelocity") {
        area = area.swipe_min_velocity(v);
    }

    // Location / direction signals for SpatialTap / Swipe / Drag hosts.
    let tap_x = prop_string_value(ctx, el, "tapXSignal").and_then(|n| ctx.signal(&n).cloned());
    let tap_y = prop_string_value(ctx, el, "tapYSignal").and_then(|n| ctx.signal(&n).cloned());
    let swipe_dir = prop_string_value(ctx, el, "swipeDirSignal")
        .or_else(|| prop_string_value(ctx, el, "directionSignal"))
        .and_then(|n| ctx.signal(&n).cloned());
    let drag_x = prop_string_value(ctx, el, "dragXSignal").and_then(|n| ctx.signal(&n).cloned());
    let drag_y = prop_string_value(ctx, el, "dragYSignal").and_then(|n| ctx.signal(&n).cloned());

    // One C callback slot per kind — merge signal writes + user handlers.
    let tap_user = handler_apply_closure(ctx, el, "onTap")
        .or_else(|| handler_apply_closure(ctx, el, "onClick"));
    if tap_x.is_some() || tap_y.is_some() || tap_user.is_some() {
        let (tx, ty) = (tap_x, tap_y);
        let mut user = tap_user;
        area = area.on(GestureKind::Tap, move |ev| {
            if let Some(s) = &tx {
                let _ = s.borrow_mut().set(ev.x.round() as i32);
            }
            if let Some(s) = &ty {
                let _ = s.borrow_mut().set(ev.y.round() as i32);
            }
            if let Some(f) = user.as_mut() {
                f();
            }
        });
    }

    let swipe_user = handler_apply_closure(ctx, el, "onSwipe");
    if swipe_dir.is_some() || swipe_user.is_some() {
        let sig = swipe_dir;
        let mut user = swipe_user;
        let mut on_idx = wire_index_selection(ctx, el, "onSwipe", move |_| {});
        area = area.on(GestureKind::Swipe, move |ev| {
            let dir = ev.direction as i32;
            if let Some(s) = &sig {
                let _ = s.borrow_mut().set(dir);
            }
            on_idx(dir);
            if let Some(f) = user.as_mut() {
                f();
            }
        });
    }

    let drag_user = handler_apply_closure(ctx, el, "onDragChanged")
        .or_else(|| handler_apply_closure(ctx, el, "onDrag"));
    if drag_x.is_some() || drag_y.is_some() || drag_user.is_some() {
        let (dx, dy) = (drag_x, drag_y);
        let mut user = drag_user;
        area = area.on(GestureKind::DragChanged, move |ev| {
            if let Some(s) = &dx {
                let _ = s.borrow_mut().set(ev.translation_x.round() as i32);
            }
            if let Some(s) = &dy {
                let _ = s.borrow_mut().set(ev.translation_y.round() as i32);
            }
            if let Some(f) = user.as_mut() {
                f();
            }
        });
    }

    const EVENTS: &[(&str, GestureKind)] = &[
        ("onDoubleTap", GestureKind::DoubleTap),
        ("onDoubleClick", GestureKind::DoubleTap),
        ("onLongPress", GestureKind::LongPress),
        ("onLongPressProgress", GestureKind::LongPressProgress),
        ("onDragStart", GestureKind::DragStart),
        ("onDragEnded", GestureKind::DragEnded),
        ("onDragEnd", GestureKind::DragEnded),
        ("onEnter", GestureKind::HoverEnter),
        ("onHover", GestureKind::HoverEnter),
        ("onLeave", GestureKind::HoverExit),
        ("onExit", GestureKind::HoverExit),
    ];
    for (prop, kind) in EVENTS {
        if let Some(mut f) = handler_apply_closure(ctx, el, prop) {
            area = area.on(*kind, move |_| f());
        }
    }

    // Overlay above content (Scene3D etc.) so drag/orbit hit-tests win over the
    // visual child and over Scroll content-pan arbitration.
    let area_widget = area
        .into_widget_sized(w, h)?
        .margin(0.0, -content_h, 0.0, 0.0)
        .z_index(50);
    rect.add_child(area_widget);

    let (mut x, mut y) = place(el, layout, w, h);
    if let Some(px) = dim_prop(ctx, el, "x") {
        x = px;
    }
    if let Some(py) = dim_prop(ctx, el, "y") {
        y = py;
    }
    Ok(finish_placed(ctx, el, rect.into_widget_sized(w, h)?.position(x, y)))
}

/// `Grid(columns:, gap:) { children }` — fixed-column grid container.
fn build_grid(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let (columns, fr_weights) = grid_columns_of(ctx, el);
    let gap = style::f32_prop(el, "gap").unwrap_or(8.0);
    let mut grid = Grid::new(columns)?.gap(gap, gap);
    if !fr_weights.is_empty() {
        grid = grid.column_weights(&fr_weights);
    }
    let cell_h = style::f32_prop(el, "cellHeight").unwrap_or(60.0);
    if cell_h > 0.0 {
        grid = grid.cell_size(0.0, cell_h);
    }
    ctx.declare_signals(&el.children);

    let mut child_layout = Layout::root();
    let mut content_h: f32 = 0.0;
    let mut content_w: f32 = 0.0;
    for node in &el.children {
        let before = child_layout.content_height();
        if let Some(widget) = build_node(ctx, node, &mut child_layout)? {
            grid.add(widget)?;
            content_h += (child_layout.content_height() - before).max(0.0);
            content_w = content_w.max(child_layout.content_width());
        }
    }
    // A grid arranges into `columns`; reserve roughly content_h / columns rows.
    let w = dim_prop(ctx, el, "width")
        .unwrap_or((content_w * columns as f32 + gap * (columns as f32)).max(200.0));
    let rows = ((el.children.len() as i32 + columns - 1) / columns).max(1);
    let h = dim_prop(ctx, el, "height")
        .unwrap_or((cell_h * rows as f32 + gap * (rows as f32 - 1.0)).max(cell_h));
    let (x, y) = place(el, layout, w, h);
    let widget = grid.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

fn pick_srcset(_ctx: &Ctx, el: &Element) -> Option<String> {
    let raw = prop_string_value(_ctx, el, "srcset")?;
    let dpr = unsafe { mocida::sys::UIApp_GetPixelDensityG() }.max(1.0);
    let mut best: Option<(f32, String)> = None;
    for part in raw.split(',') {
        let tokens: Vec<&str> = part.split_whitespace().collect();
        if tokens.is_empty() {
            continue;
        }
        let url = tokens[0].to_string();
        let mut density = 1.0f32;
        if tokens.len() > 1 {
            let d = tokens[1];
            if let Some(x) = d.strip_suffix('x') {
                density = x.parse().unwrap_or(1.0);
            }
        }
        if let Some((bd, _)) = &best {
            if density <= dpr && density >= *bd {
                best = Some((density, url));
            }
        } else if density <= dpr {
            best = Some((density, url));
        }
    }
    best.map(|(_, u)| u)
}

fn grid_columns_of(ctx: &Ctx, el: &Element) -> (i32, Vec<f32>) {
    if let Some(s) = prop_string_value(ctx, el, "columns") {
        let parts: Vec<&str> = s.split_whitespace().collect();
        let mut frs = Vec::new();
        for p in &parts {
            if let Some(n) = p.strip_suffix("fr") {
                if let Ok(v) = n.trim().parse::<f32>() {
                    frs.push(v.max(0.01));
                }
            } else if let Ok(n) = p.parse::<i32>() {
                return (n.max(1), Vec::new());
            }
        }
        if !frs.is_empty() {
            return (frs.len() as i32, frs);
        }
    }
    let columns = style::f32_prop(el, "columns")
        .map(|c| c as i32)
        .unwrap_or(2)
        .max(1);
    (columns, Vec::new())
}

/// `Scroll(direction:) { children }` — scrolling viewport. Children fill an
/// inner vertical stack that becomes the content. `direction`
/// (vertical|horizontal|both) picks the axes; `gap`, `wheelSpeed`, `dragScroll`,
/// `width`/`height` tune it.
fn build_scroll(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let mut scroll = Scroll::new()?;
    let (v, h) = match style::enum_member(el, "direction").as_deref() {
        Some("horizontal") => (false, true),
        Some("both") => (true, true),
        _ => (true, false),
    };
    scroll = scroll.axes(v, h);
    if let Some(ws) = style::f32_prop(el, "wheelSpeed") {
        scroll = scroll.wheel_speed(ws);
    }
    // Web: drag-to-pan ON and scrollbar OFF by default (finger scroll, no chrome).
    // Opt back in with `scrollbar: true` / `dragScroll: false` in the .mui.
    if prop_bool(el, "dragScroll").unwrap_or(true) {
        scroll = scroll.drag_scroll(true);
    }
    match prop_bool(el, "scrollbar") {
        Some(false) => scroll = scroll.scrollbar(false),
        Some(true) => {}
        None if cfg!(target_arch = "wasm32") => scroll = scroll.scrollbar(false),
        None => {}
    }
    let bar_thumb = style::color_prop(el, "scrollbarColor");
    let bar_track = style::color_prop(el, "scrollbarTrackColor");
    let bar_width = style::f32_prop(el, "scrollbarWidth");
    if bar_thumb.is_some() || bar_track.is_some() || bar_width.is_some() {
        let thumb = bar_thumb
            .map(to_color)
            .unwrap_or_else(|| Color::rgba(150, 155, 168, 0.55));
        let track = bar_track
            .map(to_color)
            .unwrap_or_else(|| Color::rgba(255, 255, 255, 0.04));
        scroll = scroll.scrollbar_style(thumb, track, bar_width.unwrap_or(8.0));
    }

    // `scrollX:` / `scrollY:` may bind int signals — the host drives the scroll
    // offset (e.g. tab strip reveal, or pinning a log view to the bottom).
    // Whenever the signal changes we push it onto the live UIScroll (no rebuild,
    // re-entrancy safe: read the C int, set the C scroll; mirrors build_progressbar).
    let scrollx_signal: Option<String> = find_prop(el, "scrollX")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.signal(n).is_some());
    let scrolly_signal: Option<String> = find_prop(el, "scrollY")
        .and_then(|p| match &p.value {
            PropValue::Expr(e) => Some(names_read(e)),
            _ => None,
        })
        .unwrap_or_default()
        .into_iter()
        .find(|n| ctx.signal(n).is_some());

    let gap = style::f32_prop(el, "gap").unwrap_or(8.0);
    let mut inner = Stack::new(StackOrientation::Vertical)?.spacing(gap);
    ctx.declare_signals(&el.children);
    // Seed the available box with the Scroll viewport so nested
    // `align: center` / `width: Window.width - N` columns resolve against the
    // live view — not an unbounded root layout (which left-pinned mobile pages).
    let view_w = dim_prop(ctx, el, "width").unwrap_or(ctx.avail_w.max(120.0));
    let view_h = dim_prop(ctx, el, "height").unwrap_or(ctx.avail_h.max(200.0));
    let saved_avail = (ctx.avail_w, ctx.avail_h);
    ctx.avail_w = view_w;
    ctx.avail_h = view_h;
    let mut child_layout = Layout::root();
    let mut content_w: f32 = 0.0;
    let mut content_h: f32 = 0.0;
    let mut count: usize = 0;
    for node in &el.children {
        let before = child_layout.content_height();
        if let Some(widget) = build_node(ctx, node, &mut child_layout)? {
            inner.add(widget)?;
            content_w = content_w.max(child_layout.content_width());
            content_h += (child_layout.content_height() - before).max(0.0);
            count += 1;
        }
    }
    ctx.avail_w = saved_avail.0;
    ctx.avail_h = saved_avail.1;
    let gaps = gap * (count.saturating_sub(1) as f32);
    let iw = content_w.max(1.0);
    let ih = (content_h + gaps).max(1.0);
    scroll = scroll.content(inner.into_widget_sized(iw, ih)?);

    // Host-driven scroll offset: subscribe the bound signal to UIScroll_SetScroll.
    // We ALSO apply the signal's current value at build time so a structural
    // rebuild (the tab `for` re-runs whenever open_tabs changes) restores the
    // scroll position — otherwise the fresh Scroll starts at 0 and the signal,
    // already holding the target value, never fires its subscriber again.
    //
    // When `scrollY:` is bound (e.g. installer log pinned to the bottom), prefer
    // the signal over the previous-tree offset so auto-scroll wins after rebuilds.
    let scroll_ptr = scroll.as_ptr();
    let key = format!("{:?}", el.span);
    let sig_x = scrollx_signal
        .as_ref()
        .and_then(|n| ctx.reactive.signals.get(n))
        .map(|s| s.borrow().get() as f32);
    let sig_y = scrolly_signal
        .as_ref()
        .and_then(|n| ctx.reactive.signals.get(n))
        .map(|s| s.borrow().get() as f32);
    if let Some((ox, oy)) = previous_scroll_offset(&key) {
        let ox = sig_x.unwrap_or(ox);
        let oy = sig_y.unwrap_or(oy);
        if ox != 0.0 || oy != 0.0 {
            unsafe { mocida::sys::UIScroll_SetScroll(scroll_ptr, ox, oy) };
        }
    } else if sig_x.unwrap_or(0.0) != 0.0 || sig_y.unwrap_or(0.0) != 0.0 {
        unsafe {
            mocida::sys::UIScroll_SetScroll(
                scroll_ptr,
                sig_x.unwrap_or(0.0),
                sig_y.unwrap_or(0.0),
            )
        };
    }
    SCROLLS_BUILT.with(|v| v.borrow_mut().push((key, scroll_ptr as usize)));
    if let Some(name) = &scrollx_signal {
        if let Some(sig) = ctx.reactive.signals.get(name) {
            let sig_ptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<i32>| {
                let v = unsafe { mocida::sys::UISignal_GetInt(sig_ptr) } as f32;
                let oy = unsafe { (*scroll_ptr).scrollY };
                unsafe { mocida::sys::UIScroll_SetScroll(scroll_ptr, v, oy) };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }
    if let Some(name) = &scrolly_signal {
        if let Some(sig) = ctx.reactive.signals.get(name) {
            let sig_ptr = sig.borrow().as_ptr();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_: &Signal<i32>| {
                let v = unsafe { mocida::sys::UISignal_GetInt(sig_ptr) } as f32;
                let ox = unsafe { (*scroll_ptr).scrollX };
                unsafe { mocida::sys::UIScroll_SetScroll(scroll_ptr, ox, v) };
            }) {
                ctx.reactive._subs.push(sub);
            }
        }
    }

    let w = dim_prop(ctx, el, "width").unwrap_or_else(|| iw.max(120.0));
    let h = dim_prop(ctx, el, "height").unwrap_or(200.0);
    let (x, y) = place(el, layout, w, h);
    let widget = scroll.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `ListView(itemHeight:) { children }` — vertical scrolling list; each child is
/// a row of `itemHeight` px.
fn build_listview(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let item_h = style::f32_prop(el, "itemHeight").unwrap_or(40.0);
    let mut lv = ListView::new(item_h)?;
    ctx.declare_signals(&el.children);
    let mut child_layout = Layout::root();
    let mut content_w: f32 = 0.0;
    let mut count: usize = 0;
    for node in &el.children {
        if let Some(widget) = build_node(ctx, node, &mut child_layout)? {
            lv.add(widget)?;
            content_w = content_w.max(child_layout.content_width());
            count += 1;
        }
    }
    let w = dim_prop(ctx, el, "width").unwrap_or_else(|| content_w.max(200.0));
    let h =
        dim_prop(ctx, el, "height").unwrap_or_else(|| (item_h * count as f32).clamp(item_h, 360.0));
    let (x, y) = place(el, layout, w, h);
    let widget = lv.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// `GridView(columns:, cellWidth:, cellHeight:) { children }` — scrolling grid
/// of fixed cells.
fn build_gridview(ctx: &mut Ctx, el: &Element, layout: &mut Layout) -> Result<Widget> {
    let columns = style::f32_prop(el, "columns")
        .map(|c| c as i32)
        .unwrap_or(2)
        .max(1);
    let cell_w = style::f32_prop(el, "cellWidth")
        .or_else(|| style::f32_prop(el, "cellSize"))
        .unwrap_or(120.0);
    let cell_h = style::f32_prop(el, "cellHeight")
        .or_else(|| style::f32_prop(el, "cellSize"))
        .unwrap_or(120.0);
    let mut gv = GridView::new(columns, cell_w, cell_h)?;
    ctx.declare_signals(&el.children);
    let mut child_layout = Layout::root();
    let mut count: i32 = 0;
    for node in &el.children {
        if let Some(widget) = build_node(ctx, node, &mut child_layout)? {
            gv.add(widget)?;
            count += 1;
        }
    }
    let rows = ((count + columns - 1) / columns).max(1);
    let gap = 8.0;
    let w = dim_prop(ctx, el, "width")
        .unwrap_or_else(|| (cell_w * columns as f32 + gap * columns as f32).max(1.0));
    let h = dim_prop(ctx, el, "height").unwrap_or_else(|| {
        (cell_h * rows as f32 + gap * rows as f32)
            .min(420.0)
            .max(cell_h)
    });
    let (x, y) = place(el, layout, w, h);
    let widget = gv.into_widget_sized(w, h)?.position(x, y);
    Ok(finish_placed(ctx, el, widget))
}

/// Convert a parsed [`Rgba`] to a mocida [`Color`] (alpha 0–1).
fn to_color(c: Rgba) -> Color {
    Color::rgba(c.r as i32, c.g as i32, c.b as i32, c.alpha_f32())
}

/// Decode a `__mui_color_RRGGBBAA` placeholder ident (the form a `#rrggbb`
/// literal takes inside a nested expression, e.g. an `if` branch) into [`Rgba`].
fn decode_color_ident(name: &str) -> Option<Rgba> {
    let hex = name.strip_prefix("__mui_color_")?;
    if hex.len() != 8 {
        return None;
    }
    let byte = |i: usize| u8::from_str_radix(&hex[i..i + 2], 16).ok();
    Some(Rgba {
        r: byte(0)?,
        g: byte(2)?,
        b: byte(4)?,
        a: byte(6)?,
    })
}

/// Parse a `#rrggbb` / `#rrggbbaa` string into [`Rgba`]. Lets a bound variable
/// (e.g. a per-row `cell_color = "#4c8ed8"`) drive a `background:`.
fn parse_hex_color(s: &str) -> Option<Rgba> {
    let h = s.strip_prefix('#')?;
    let byte = |i: usize| u8::from_str_radix(h.get(i..i + 2)?, 16).ok();
    match h.len() {
        6 => Some(Rgba {
            r: byte(0)?,
            g: byte(2)?,
            b: byte(4)?,
            a: 255,
        }),
        8 => Some(Rgba {
            r: byte(0)?,
            g: byte(2)?,
            b: byte(4)?,
            a: byte(6)?,
        }),
        _ => None,
    }
}

/// Resolve an expression to a color: a color-literal ident, a bound variable
/// holding a `#rrggbb` string, or a conditional (`if cond { #a } else { #b }` /
/// `cond ? #a : #b`) evaluated against `env`.
fn color_from_expr(e: &Expr, env: &Env) -> Option<Rgba> {
    match &e.kind {
        ExprKind::Ident(n) => {
            decode_color_ident(n).or_else(|| env.vars.get(n).and_then(|s| parse_hex_color(s)))
        }
        ExprKind::If { cond, then, els } => {
            if eval_bool_expr_env(cond, env).unwrap_or(false) {
                color_from_expr(then, env)
            } else {
                els.as_ref().and_then(|e| color_from_expr(e, env))
            }
        }
        ExprKind::Ternary { cond, then, els } => {
            if eval_bool_expr_env(cond, env).unwrap_or(false) {
                color_from_expr(then, env)
            } else {
                color_from_expr(els, env)
            }
        }
        ExprKind::Block(b) => b.tail.as_ref().and_then(|t| color_from_expr(t, env)),
        _ => None,
    }
}

/// Context-aware color prop: a literal color (`style::color_prop`) OR a
/// conditional color expression resolved against the live env. Use this where a
/// color may be `if`/ternary (e.g. a status pill's `color:`).
fn color_eval(ctx: &Ctx, el: &Element, name: &str) -> Option<Rgba> {
    if let Some(c) = style::color_prop(el, name) {
        return Some(c);
    }
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => color_from_expr(e, &ctx.expression_env(e)),
        _ => None,
    }
}

/// Map an `anchor:` keyword's edges onto a widget via mocida's parent
/// alignment. Only applies when at least one axis is set. A missing axis pins
/// to the start edge (top / left) — never Center — so a half-parsed
/// `anchor: top` (horizontal unspecified) doesn't shove HUD chrome to mid-screen.
fn apply_anchor(widget: Widget, a: Anchor) -> Widget {
    if !a.is_set() {
        return widget;
    }
    // Explicit Center arms (not `_`) so `anchor: center` maps 1:1 to
    // UI_ALIGN_*_CENTER — the anchor point is the widget's own center.
    let v = match a.vertical {
        Some(VAnchor::Top) => VerticalAlign::Top,
        Some(VAnchor::Bottom) => VerticalAlign::Bottom,
        Some(VAnchor::Center) => VerticalAlign::Center,
        // Single-axis `left`/`right`: keep the widget at the top, not vertically centered.
        None => VerticalAlign::Top,
    };
    let h = match a.horizontal {
        Some(HAnchor::Left) => HorizontalAlign::Left,
        Some(HAnchor::Right) => HorizontalAlign::Right,
        Some(HAnchor::Center) => HorizontalAlign::Center,
        // Single-axis `top`/`bottom`: keep the widget on the left, not horizontally centered.
        None => HorizontalAlign::Left,
    };
    widget.align_to_parent(v, h);
    widget
}

/// Apply the element's `margin:` / `marginTop:`… onto the widget, then
/// `anchor:`. Anchored HUD chrome should use this instead of raw `x:`/`y:`
/// — margins inset from the anchored edge and stay consistent across
/// window sizes / safe areas. `x:`/`y:` remain for dynamic freeLayout
/// (orbit, drag ghosts); prefer anchors for corners and docks.
fn finish_placed(ctx: &Ctx, el: &Element, widget: Widget) -> Widget {
    if !el.props.iter().any(|p| p.name.starts_with("margin")) {
        return apply_anchor(widget, style::anchor(el));
    }
    let (mut ml, mut mt, mut mr, mut mb) =
        stack_layout::spacing(el, "margin", Some(&ctx.reactive))
            .unwrap_or((0.0, 0.0, 0.0, 0.0));
    // dim_prop resolves `Window.width * …` expressions the static box
    // spacing path can miss.
    if let Some(v) = dim_prop(ctx, el, "marginLeft") {
        ml = v;
    }
    if let Some(v) = dim_prop(ctx, el, "marginTop") {
        mt = v;
    }
    if let Some(v) = dim_prop(ctx, el, "marginRight") {
        mr = v;
    }
    if let Some(v) = dim_prop(ctx, el, "marginBottom") {
        mb = v;
    }
    let widget = if ml != 0.0 || mt != 0.0 || mr != 0.0 || mb != 0.0 {
        widget.margin(ml, mt, mr, mb)
    } else {
        widget
    };
    apply_anchor(widget, style::anchor(el))
}

/// Map a `cursor:` enum member to mocida's [`Cursor`].
fn cursor_from(name: &str) -> Cursor {
    // Case-insensitive: `enum_member` normalises `cursor: ewResize` to lowercase.
    match name.to_ascii_lowercase().as_str() {
        "pointer" | "hand" => Cursor::Pointer,
        "text" => Cursor::Text,
        "ewresize" | "colresize" | "ew-resize" | "horizontalresize" => Cursor::EwResize,
        "nsresize" | "rowresize" | "ns-resize" | "verticalresize" => Cursor::NsResize,
        "move" | "grab" => Cursor::Move,
        "crosshair" => Cursor::Crosshair,
        _ => Cursor::Default,
    }
}

/// Apply shared typography props (`weight`/`fontStyle`/bold/italic/underline/
/// strikethrough and `font`/`fontFamily`) to a [`Text`]. Used by `Text` and by
/// the captions of labeled controls so every label honors the same font knobs.
fn apply_text_font(mut text: Text, el: &Element) -> Result<Text> {
    let bits = style::font_style_bits(el);
    if bits != 0 {
        text = text.font_style(FontStyle::from_bits(bits));
    }
    if let Some(fam) = style::font_family(el) {
        if let Some(path) = mocida::text::get_font(&fam) {
            text = text.font_family(&path)?;
        }
    }
    if let Some(ls) = style::f32_prop(el, "letterSpacing") {
        text = text.letter_spacing(ls);
    }
    if let Some(lh) = style::f32_prop(el, "lineHeight") {
        text = text.line_height(lh);
    }
    Ok(text)
}

/// The caption color for a labeled control: `textColor`, then `labelColor`.
/// Deliberately NOT `color` — on most controls `color` is the accent (the
/// radio ring, the slider fill…), not the label.
fn label_color(el: &Element) -> Option<Rgba> {
    style::color_prop(el, "textColor").or_else(|| style::color_prop(el, "labelColor"))
}

/// Build a styled caption [`Text`] (color + size + font) for a control's label,
/// sized to `box_h` and **vertically centered** so the text lines up with the
/// control's center (the control and caption share the row height). Returns the
/// widget and its measured width.
fn build_caption(
    el: &Element,
    label: &str,
    default_size: f32,
    box_h: f32,
) -> Result<(Widget, f32)> {
    let size = style::f32_prop(el, "labelSize")
        .or_else(|| style::f32_prop(el, "size"))
        .unwrap_or(default_size);
    let mut text = Text::new(label, size)?.v_align(TextVAlign::Center);
    if let Some(c) = label_color(el) {
        text = text.color(to_color(c));
    }
    text = apply_text_font(text, el)?;
    let tw = text_width(el, label, size);
    Ok((text.into_widget_sized(tw, box_h)?, tw))
}

fn control_caption(ctx: &Ctx, el: &Element) -> Option<String> {
    prop_string_value(ctx, el, "label")
        .or_else(|| el.positional.as_ref().map(|e| render_text_expr(e, ctx)))
        .filter(|s| !s.is_empty())
}

/// Lay a control widget out with an optional caption to its right (the common
/// checkbox/radio/switch pattern). The label comes from `label:` or the
/// positional arg; with none, the control is returned alone. `cw`/`ch` are the
/// control's size, used to measure the row.
fn control_with_caption(
    ctx: &Ctx,
    el: &Element,
    control: Widget,
    cw: f32,
    ch: f32,
    default_label_size: f32,
    layout: &mut Layout,
) -> Result<Widget> {
    let Some(label) = control_caption(ctx, el) else {
        let (x, y) = place(el, layout, cw, ch);
        return Ok(finish_placed(ctx, el, control.position(x, y)));
    };
    // Caption shares the control's height + is vertically centered, so the text
    // lines up with the control's center rather than sitting at the top.
    let (caption, tw) = build_caption(el, &label, default_label_size, ch)?;
    let mut row = Stack::new(StackOrientation::Horizontal)?.spacing(8.0);
    row.add(control)?;
    row.add(caption)?;
    let w = cw + 8.0 + tw;
    let h = ch;
    let (x, y) = place(el, layout, w, h);
    Ok(finish_placed(
        ctx,
        el,
        row.into_widget_sized(w, h)?.position(x, y),
    ))
}

/// `align:`/`hAlign:` → horizontal text alignment.
fn text_h_align(name: &str) -> Option<TextHAlign> {
    match name {
        "left" | "start" => Some(TextHAlign::Left),
        "center" | "middle" => Some(TextHAlign::Center),
        "right" | "end" => Some(TextHAlign::Right),
        _ => None,
    }
}

/// `vAlign:` → vertical text alignment.
fn text_v_align(name: &str) -> Option<TextVAlign> {
    match name {
        "top" => Some(TextVAlign::Top),
        "center" | "middle" => Some(TextVAlign::Center),
        "bottom" => Some(TextVAlign::Bottom),
        _ => None,
    }
}

/// `wrap:` → wrap strategy.
fn wrap_from(name: &str) -> Option<WrapMode> {
    match name {
        "none" | "false" => Some(WrapMode::None),
        "word" | "true" => Some(WrapMode::Word),
        "char" | "character" => Some(WrapMode::Char),
        "fit" | "shrink" => Some(WrapMode::Fit),
        "ellipsis" | "truncate" => Some(WrapMode::Ellipsis),
        _ => None,
    }
}

/// Render an unmapped leaf element as a dim `[Name]` label.
fn build_placeholder(
    ctx: &mut Ctx,
    name: &str,
    el: &Element,
    layout: &mut Layout,
) -> Result<Widget> {
    let inner = el
        .positional
        .as_ref()
        .map(|e| render_text_expr(e, ctx))
        .filter(|s| !s.is_empty())
        .map(|s| format!("{name}: {s}"))
        .unwrap_or_else(|| format!("[{name}]"));
    sized_text(&inner, 14.0, Color::rgb(148, 163, 184), layout)
}

/// Create a `Text` widget with an explicit size and advance the cursor.
fn sized_text(label: &str, size: f32, color: Color, layout: &mut Layout) -> Result<Widget> {
    let (w, h) = text_extent(label, size);
    let text = Text::new(label, size)?.color(color);
    let (x, y) = layout.next_sized(w, h);
    Ok(text.into_widget_sized(w, h)?.position(x, y))
}

/// Natural single-line width of a `Text` / caption: the real glyph run in the
/// element's font and weight, so centered text lines up exactly. Falls back
/// to the [`text_extent`] estimate when the font can't be measured.
fn text_width(el: &Element, label: &str, size: f32) -> f32 {
    if label.is_empty() {
        return text_extent(label, size).0;
    }
    let family = style::font_family(el).and_then(|f| mocida::text::get_font(&f));
    let bits = style::font_style_bits(el);
    mocida::text::measure(label, size, family.as_deref(), FontStyle::from_bits(bits))
        .map(|(w, _)| (w + 1.0).ceil())
        .unwrap_or_else(|| text_extent(label, size).0)
}

/// Layout-time wrap line count matching mocida's word/char wrap, so a `Text`
/// with `wrap:` + `width:` reserves enough vertical space for every visual
/// line (not just explicit `\n`). Under-counting here is what lets one Text
/// paint into the next.
fn estimate_wrapped_lines(
    el: &Element,
    label: &str,
    size: f32,
    max_w: f32,
    letter_sp: f32,
    char_wrap: bool,
) -> f32 {
    let max_w = max_w.max(1.0);
    let space_w = text_width(el, " ", size) + letter_sp;
    let mut total = 0.0_f32;
    // `lines()` drops a trailing empty line; keep blank explicit lines as 1.
    let paragraphs: Vec<&str> = if label.is_empty() {
        vec![""]
    } else {
        label.split('\n').collect()
    };
    for para in paragraphs {
        if para.is_empty() {
            total += 1.0;
            continue;
        }
        if char_wrap || !para.chars().any(|c| c.is_whitespace()) {
            let nw = text_width(el, para, size)
                + letter_sp * para.chars().count().saturating_sub(1) as f32;
            total += (nw / max_w).ceil().max(1.0);
            continue;
        }
        let mut lines = 1.0_f32;
        let mut x = 0.0_f32;
        for word in para.split_whitespace() {
            let ww = text_width(el, word, size)
                + letter_sp * word.chars().count().saturating_sub(1) as f32;
            if ww > max_w {
                // Oversized token: finish current line, then char-wrap the word.
                if x > 0.0 {
                    lines += 1.0;
                    x = 0.0;
                }
                let pieces = (ww / max_w).ceil().max(1.0);
                lines += pieces - 1.0;
                x = ww - (pieces - 1.0) * max_w;
                continue;
            }
            if x <= 0.0 {
                x = ww;
            } else if x + space_w + ww <= max_w {
                x += space_w + ww;
            } else {
                lines += 1.0;
                x = ww;
            }
        }
        total += lines.max(1.0);
    }
    total.max(1.0)
}

/// Rough text bounds in logical px (mocida re-measures the real glyph run).
/// Approximate the natural pixel size of a single-line text block.
///
/// This is the layout-time estimate used by `Text`/`Button` to size the
/// widget before the C side has actually rasterized the glyphs. Both
/// dimensions need a generous upward bias over the `size` because the
/// real rasterized surface from `TTF_RenderText_Blended` includes
/// `ascent + descent` (the font's full metrics box), not just the
/// glyph ink height — and mocida's `RenderWidget_Text` adds a 3-px
/// transparent border on every side (TEXT_TEX_PAD) so scaled blits don't
/// shave the AA edges. Underestimating either is what makes the
/// glyphs poke out the top of their widget box (the blit draws at
/// `el->y` and any height short-fall becomes a top/bottom overflow).
///
/// The `* 1.5` covers the ascent+descent gap that varies per font
/// family (Helvetica/Inter/Noto are typically 1.4–1.5x; some CJK
/// families push 1.6+). The `+ 10` covers the 6 px of
/// 2 * TEXT_TEX_PAD plus a small safety margin for the few
/// fonts whose top-of-ascent sits a pixel or two above the
/// `TTF_FontHeight` box. `Button` / `TextField` labels pass the
/// same `size`, so they pick up the fix for free.
fn text_extent(label: &str, size: f32) -> (f32, f32) {
    let glyphs = label.chars().count().max(1) as f32;
    let w = (glyphs * size * 0.6).ceil().max(size);
    // 1.35× matches SDL_ttf's actual line metrics (ascent+descent) for common
    // fonts (SF Pro on macOS, Segoe UI on Windows). The old formula added +10
    // which grossly over-estimated single-line heights and broke align:center
    // vertical centering in parent containers.
    let h = (size * 1.35).ceil();
    (w, h)
}

// ---------------------------------------------------------------------------
// Handler actions
// ---------------------------------------------------------------------------

/// A string-signal mutation parsed from a handler body — the forms the
/// installer uses: `name = "literal"`, `name = otherSignal` (copy), and the
/// two-way `|v| name = v` (set `name` to the input's new text).
#[derive(Clone)]
enum StrAction {
    SetLit { name: String, value: String },
    SetFrom { name: String, from: String },
    TwoWay { name: String },
}

/// Index of a top-level *assignment* `=` (not `==`/`!=`/`<=`/`>=`/`+=`/`-=`).
fn find_assign_eq(s: &str) -> Option<usize> {
    let b = s.as_bytes();
    for i in 0..b.len() {
        if b[i] != b'=' {
            continue;
        }
        let prev = if i > 0 { b[i - 1] } else { 0 };
        let next = if i + 1 < b.len() { b[i + 1] } else { 0 };
        if next != b'=' && !matches!(prev, b'=' | b'!' | b'<' | b'>' | b'+' | b'-' | b'*' | b'/') {
            return Some(i);
        }
    }
    None
}

fn is_simple_ident(s: &str) -> bool {
    !s.is_empty()
        && s.chars().all(|c| c.is_alphanumeric() || c == '_')
        && !s.chars().next().unwrap().is_ascii_digit()
}

/// Parse a handler body into the string mutations it performs (one per `;`/line
/// statement). Recognises the literal / copy / two-way forms above.
fn parse_str_actions(handler: &Handler) -> Vec<StrAction> {
    let mut out = Vec::new();
    for stmt in handler.raw.split([';', '\n']) {
        let s = stmt.trim();
        if s.is_empty() {
            continue;
        }
        let Some(eq) = find_assign_eq(s) else {
            continue;
        };
        let name = s[..eq].trim().to_string();
        let rhs = s[eq + 1..].trim();
        if !is_simple_ident(&name) {
            continue;
        }
        if rhs.len() >= 2 && rhs.starts_with('"') && rhs.ends_with('"') {
            out.push(StrAction::SetLit {
                name,
                value: rhs[1..rhs.len() - 1].to_string(),
            });
        } else if is_simple_ident(rhs) {
            if handler.params.iter().any(|p| p == rhs) {
                out.push(StrAction::TwoWay { name });
            } else {
                out.push(StrAction::SetFrom {
                    name,
                    from: rhs.to_string(),
                });
            }
        }
    }
    out
}

/// Build a closure applying a handler's recognised state mutations: the int
/// action (`x += 1`) AND string sets (`x = "lit"`, `x = otherSignal`). The
/// two-way form is skipped here (it needs the input's value — see
/// `build_textfield`). Returns `None` when nothing is wired.
fn handler_apply_closure(ctx: &Ctx, el: &Element, prop: &str) -> Option<Box<dyn FnMut()>> {
    let handler = match &find_prop(el, prop)?.value {
        PropValue::Handler(h) => h,
        _ => return None,
    };
    handler_apply_from(ctx, handler)
}

/// Timer/`onTick` body with full `if` / `+=` / signal-to-signal assign support.
/// The simple [`handler_apply_from`] path only understands flat `HandlerAction`s
/// and silently drops `if doorFrame >= 12 { … }` — which froze the RE door
/// cutscene after frame 0 advanced forever with no commit.
fn handler_block_closure(ctx: &Ctx, el: &Element, prop: &str) -> Option<Box<dyn FnMut()>> {
    let handler = match &find_prop(el, prop)?.value {
        PropValue::Handler(h) => h,
        _ => return None,
    };
    handler_block_from(ctx, handler)
}

// Keep parsed handlers alive only while at least one tree uses them. The
// next tree binds fresh signals even when the block itself is reused.
fn parsed_handler(source: &str) -> Rc<mikasa_syntax::expr::Block> {
    thread_local! {
        static BLOCKS: RefCell<HashMap<String, std::rc::Weak<mikasa_syntax::expr::Block>>> =
            RefCell::new(HashMap::new());
    }
    BLOCKS.with(|blocks| {
        if let Some(block) = blocks.borrow().get(source).and_then(std::rc::Weak::upgrade) {
            return block;
        }
        let block = Rc::new(mikasa_syntax::expr::parse_stmts(source).0);
        let mut entries = blocks.borrow_mut();
        if entries.len() >= 2048 {
            entries.retain(|_, value| value.strong_count() != 0);
        }
        if entries.len() < 2048 {
            entries.insert(source.to_owned(), Rc::downgrade(&block));
        }
        block
    })
}

/// Full-block `if` / `+=` interpreter from an already-resolved [`Handler`]
/// (call-site `onClick` forwarded onto `GameBtn` → inner `Button`).
fn handler_block_from(ctx: &Ctx, handler: &Handler) -> Option<Box<dyn FnMut()>> {
    let block = parsed_handler(&handler.raw);
    if block.stmts.is_empty() && block.tail.is_none() {
        return None;
    }
    let bindings = ctx.handler_bindings();
    let locals = (*ctx.env.vars).clone();
    Some(Box::new(move || {
        let kc = KeyEvalCtx {
            param: "_",
            key: "",
            mods: 0,
            ints: &bindings.ints,
            strs: &bindings.strings,
            locals: &locals,
        };
        run_key_block(&block, &kc);
    }))
}

/// Same as [`handler_apply_closure`], but from an already-resolved [`Handler`]
/// (used when forwarding a component call-site `onClick:` onto an inner Button).
fn handler_apply_from(ctx: &Ctx, handler: &Handler) -> Option<Box<dyn FnMut()>> {
    let int_sets: Vec<(HandlerAction, Rc<RefCell<Signal<i32>>>)> = handler
        .actions()
        .into_iter()
        .filter(|a| {
            matches!(
                a,
                HandlerAction::AddAssign { .. }
                    | HandlerAction::AddAssignFrom { .. }
                    | HandlerAction::SetInt { .. }
            )
        })
        .filter_map(|a| ctx.signal(a.name()).cloned().map(|s| (a, s)))
        .collect();
    // Live deltas for `clockSec += timeMult` (no Timer rebuild on speed change).
    let int_from: Vec<(String, bool, Rc<RefCell<Signal<i32>>>, Rc<RefCell<Signal<i32>>>)> = handler
        .actions()
        .into_iter()
        .filter_map(|a| match a {
            HandlerAction::AddAssignFrom { name, from, neg } => {
                let dst = ctx.signal(&name).cloned()?;
                let src = ctx.signal(&from).cloned()?;
                Some((name, neg, dst, src))
            }
            _ => None,
        })
        .collect();
    type StrSet = (
        StrAction,
        Rc<RefCell<Signal<String>>>,
        Option<Rc<RefCell<Signal<String>>>>,
    );
    let mut str_sets: Vec<StrSet> = Vec::new();
    for a in parse_str_actions(handler) {
        match &a {
            StrAction::SetLit { name, .. } => {
                if let Some(t) = ctx.string_signal(name).cloned() {
                    str_sets.push((a, t, None));
                }
            }
            StrAction::SetFrom { name, from } => {
                if let Some(t) = ctx.string_signal(name).cloned() {
                    if let Some(src) = ctx.string_signal(from).cloned() {
                        str_sets.push((a, t, Some(src)));
                    } else if let Some(v) = ctx.env.get(from) {
                        // `from` isn't a signal but resolves in the env (e.g. a
                        // `for` loop variable, `source_dir = suggestion`) — bake
                        // its current value in as a literal set.
                        str_sets.push((
                            StrAction::SetLit {
                                name: name.clone(),
                                value: v.to_string(),
                            },
                            t,
                            None,
                        ));
                    }
                }
            }
            StrAction::TwoWay { .. } => {}
        }
    }
    // `App.setTitle(…)` / `App.minimize()` / `Screen.alwaysOnTop = …` etc. (a
    // global side effect, not a signal set). The handler `raw` is the tokenizer
    // round-trip, which inserts spaces around punctuation ("App . minimize ( )"),
    // so we match on whitespace-stripped text — otherwise `contains("App.")`
    // never fires for a re-serialized handler.
    let raw_nospace: String = handler.raw.chars().filter(|c| !c.is_whitespace()).collect();
    let screen_raw = if raw_nospace.contains("App.")
        || raw_nospace.contains("Window.")
        || raw_nospace.contains("Screen.")
    {
        Some(handler.raw.clone())
    } else {
        None
    };
    if int_sets.is_empty() && int_from.is_empty() && str_sets.is_empty() && screen_raw.is_none()
    {
        return None;
    }
    let trace_raw = trace_handlers_on().then(|| format!("onClick: {}", handler.raw));
    Some(Box::new(move || {
        if let Some(t) = &trace_raw {
            eprintln!("[mui] handler {t}");
        }
        if let Some(raw) = &screen_raw {
            apply_screen_actions(raw);
        }
        // String sets first: a counter bump in the same handler (`kind = t ;
        // n += 1`) must see the values it acts on when the host reacts to it.
        for (a, target, src) in &str_sets {
            match a {
                StrAction::SetLit { value, .. } => {
                    let _ = target.borrow_mut().set(value.clone());
                }
                StrAction::SetFrom { .. } => {
                    if let Some(s) = src {
                        let v = s.borrow().get();
                        let _ = target.borrow_mut().set(v);
                    }
                }
                StrAction::TwoWay { .. } => {}
            }
        }
        for (a, sig) in &int_sets {
            // Skip AddAssignFrom — handled below with a live source read.
            if matches!(a, HandlerAction::AddAssignFrom { .. }) {
                continue;
            }
            let next = {
                let cur = sig.borrow().get();
                a.apply(cur)
            };
            let _ = sig.borrow_mut().set(next);
        }
        for (_name, neg, dst, src) in &int_from {
            let delta = src.borrow().get();
            let cur = dst.borrow().get();
            let next = if *neg { cur - delta } else { cur + delta };
            let _ = dst.borrow_mut().set(next);
        }
    }))
}

// ===========================================================================
// onKeyInput — a tiny interpreter for `{ |event| if event.key == "A" { ... } }`
// ===========================================================================

/// Shared state the key-handler interpreter reads each press: the bound param
/// name, the pressed key, and the live signals it may mutate.
struct KeyEvalCtx<'a> {
    param: &'a str,
    key: &'a str,
    mods: i32, // SDL keymod bitmask for this press (`event.ctrl`/`.shift`/`.alt`)
    ints: &'a HashMap<String, Rc<RefCell<Signal<i32>>>>,
    strs: &'a HashMap<String, Rc<RefCell<Signal<String>>>>,
    locals: &'a HashMap<String, String>,
}

/// Build a per-key-press handler from `onKeyInput: { |event| ... }`. The body is
/// interpreted on each key down with the param (e.g. `event`) and `event.key`
/// bound to the pressed key name, so `if event.key == "A" { count += 1 }` works.
/// Applies signal mutations (`= += -= *= /=`, `++`/`--`) inside matching
/// branches; anything it doesn't recognise is ignored.
fn key_handler_closure(ctx: &Ctx, el: &Element, prop: &str) -> Option<Box<dyn FnMut(&str, i32)>> {
    let handler = match &find_prop(el, prop)?.value {
        PropValue::Handler(h) => h,
        _ => return None,
    };
    let param = handler
        .params
        .first()
        .cloned()
        .unwrap_or_else(|| "key".to_string());
    // The MUI handler capture keeps the `|event|` parameter list in `raw`.
    // Re-parsing that makes the first statement a closure, which this
    // interpreter does not run — so the first `if` of every key handler
    // (Escape opening settings) never executed.
    let body = strip_handler_params(&handler.raw);
    let block = parsed_handler(body);
    let bindings = ctx.handler_bindings();
    let locals = (*ctx.env.vars).clone();
    Some(Box::new(move |key: &str, mods: i32| {
        let kc = KeyEvalCtx {
            param: &param,
            key,
            mods,
            ints: &bindings.ints,
            strs: &bindings.strings,
            locals: &locals,
        };
        // Run the WHOLE handler — stmts *and* the tail. A trailing
        // `println!(event.key)` (or any last expression with no `;`) lands in
        // `block.tail`, so iterating only `stmts` silently dropped it.
        run_key_block(&block, &kc);
    }))
}

/// Run a block: each statement, then its tail expression (a block's last
/// expression with no trailing `;` lands in `tail`, not `stmts` — that's where
/// `if k == "A" { count += 1 }`'s `count += 1` lives).
/// Drop a leading `|param|` from a MUI handler body. The capture keeps the
/// parameter tokens in the raw text, and the statement parser would otherwise
/// treat `|event| if ...` as a closure expression and skip it.
fn strip_handler_params(raw: &str) -> &str {
    let t = raw.trim_start();
    if let Some(rest) = t.strip_prefix('|') {
        if let Some(end) = rest.find('|') {
            return rest[end + 1..].trim_start();
        }
    }
    t
}

fn run_key_block(b: &mikasa_syntax::expr::Block, kc: &KeyEvalCtx) {
    for st in &b.stmts {
        run_key_stmt(st, kc);
    }
    if let Some(tail) = &b.tail {
        run_key_expr(tail, kc);
    }
}

fn run_key_stmt(s: &mikasa_syntax::expr::Stmt, kc: &KeyEvalCtx) {
    use mikasa_syntax::expr::Stmt;
    match s {
        Stmt::If {
            cond,
            let_pattern: None,
            then,
            els,
            ..
        } => {
            if key_eval_cond(cond, kc) {
                run_key_block(then, kc);
            } else if let Some(e) = els {
                run_key_stmt(e, kc);
            }
        }
        Stmt::BlockStmt(b) => run_key_block(b, kc),
        // `score = 0` — Mikasa has no `let`, so a bare `name = expr` parses as a
        // binding (`Stmt::Let`), NOT an assignment. In a key handler there are no
        // locals to bind, so treat it as a plain reassignment of the existing
        // signal (this is why `=` did nothing while `+=`/`-=` — which parse as
        // `Assign` exprs — worked).
        Stmt::Let {
            name,
            value: Some(v),
            ..
        } => key_set_signal(name, v, kc),
        Stmt::IncDec { target, inc, .. } => {
            if let ExprKind::Ident(name) = &target.kind {
                if let Some(sig) = kc.ints.get(name) {
                    let cur = sig.borrow().get();
                    let _ = sig.borrow_mut().set(if *inc { cur + 1 } else { cur - 1 });
                }
            }
        }
        Stmt::Expr(e) => run_key_expr(e, kc),
        _ => {}
    }
}

/// Run an expression in statement position — the mutation kinds a key handler
/// supports: assignment, an `if`-as-value (its branches are block-exprs), or a
/// bare block.
fn run_key_expr(e: &Expr, kc: &KeyEvalCtx) {
    match &e.kind {
        ExprKind::Assign { target, op, value } => run_key_assign(target, *op, value, kc),
        ExprKind::If { cond, then, els } => {
            if key_eval_cond(cond, kc) {
                run_key_expr(then, kc);
            } else if let Some(e) = els {
                run_key_expr(e, kc);
            }
        }
        ExprKind::Block(b) => run_key_block(b, kc),
        // `println!("got {}", event.key)` etc. — a macro call parses as a plain
        // Call (the `!` is consumed), so we dispatch on the callee name. Lets a
        // handler print for debugging instead of being a silent no-op.
        ExprKind::Call { callee, args, .. } => run_key_call(callee, args, kc),
        _ => {}
    }
}

/// The handful of calls a key handler can usefully make: the print macros, so
/// `println!("key = {}", event.key)` actually reaches the terminal (the prime
/// way to debug which key name a press produces). Everything else is a no-op —
/// the interpreter is mutation-only.
fn run_key_call(callee: &Expr, args: &[Expr], kc: &KeyEvalCtx) {
    use std::io::Write;
    let name = match &callee.kind {
        ExprKind::Member { base, field, .. }
            if matches!(&base.kind, ExprKind::Ident(name) if name == "Window" || name == "Screen" || name == "App") =>
        {
            dispatch_host_call(field, args);
            return;
        }
        ExprKind::Ident(n) => n.as_str(),
        ExprKind::Path { segments } => segments.last().map(String::as_str).unwrap_or(""),
        _ => return,
    };
    match name {
        "println" | "print" | "eprintln" | "eprint" => {
            let text = key_format_args(args, kc);
            let newline = name.ends_with("ln");
            if name.starts_with('e') {
                let mut e = std::io::stderr();
                let _ = if newline {
                    writeln!(e, "{text}")
                } else {
                    write!(e, "{text}")
                };
                let _ = e.flush();
            } else {
                let mut o = std::io::stdout();
                let _ = if newline {
                    writeln!(o, "{text}")
                } else {
                    write!(o, "{text}")
                };
                let _ = o.flush();
            }
        }
        "dbg" => {
            let joined = args
                .iter()
                .map(|a| key_eval_str(a, kc))
                .collect::<Vec<_>>()
                .join(", ");
            eprintln!("[dbg] {joined}");
        }
        _ => {}
    }
}

/// Render a print-macro's arguments Rust-style: `args[0]` is the format string
/// (its literal text plus any Mikasa `${expr}` parts), and `{}` / `{:?}`
/// placeholders are filled left-to-right from the remaining args. `{{`/`}}`
/// escape to a literal brace; `{name}` resolves a named signal/param.
fn key_format_args(args: &[Expr], kc: &KeyEvalCtx) -> String {
    let Some((fmt_expr, rest)) = args.split_first() else {
        return String::new();
    };
    let fmt = match &fmt_expr.kind {
        ExprKind::Literal(Literal::Str(t)) => render_str_template(t, kc),
        _ => key_eval_str(fmt_expr, kc),
    };
    let chars: Vec<char> = fmt.chars().collect();
    let mut out = String::with_capacity(fmt.len());
    let mut vals = rest.iter();
    let mut i = 0;
    while i < chars.len() {
        match chars[i] {
            '{' if i + 1 < chars.len() && chars[i + 1] == '{' => {
                out.push('{');
                i += 2;
            }
            '}' if i + 1 < chars.len() && chars[i + 1] == '}' => {
                out.push('}');
                i += 2;
            }
            '{' => {
                // Absolute index of the closing brace (find yields the matched
                // value, i.e. the index itself — not a 0-based rank).
                if let Some(close) = (i + 1..chars.len()).find(|&j| chars[j] == '}') {
                    let spec: String = chars[i + 1..close].iter().collect();
                    let name = spec.split(':').next().unwrap_or("");
                    if name.is_empty() {
                        if let Some(v) = vals.next() {
                            out.push_str(&key_eval_str(v, kc));
                        }
                    } else {
                        out.push_str(&key_lookup_ident(name, kc));
                    }
                    i = close + 1;
                } else {
                    out.push('{');
                    i += 1;
                }
            }
            c => {
                out.push(c);
                i += 1;
            }
        }
    }
    out
}

/// Concatenate a string template, rendering `${expr}` parts (unlike
/// `str_template_lit`, which drops them).
fn render_str_template(t: &StrTemplate, kc: &KeyEvalCtx) -> String {
    let mut s = String::new();
    for p in &t.parts {
        match p {
            StrPart::Lit(l) => s.push_str(l),
            StrPart::Expr(e) => s.push_str(&key_eval_str(e, kc)),
        }
    }
    s
}

/// Resolve the handler parameter, a live signal, or a captured view binding.
fn key_lookup_ident(name: &str, kc: &KeyEvalCtx) -> String {
    if name == kc.param {
        kc.key.to_string()
    } else if let Some(s) = kc.ints.get(name) {
        s.borrow().get().to_string()
    } else if let Some(s) = kc.strs.get(name) {
        s.borrow().get()
    } else {
        kc.locals.get(name).cloned().unwrap_or_default()
    }
}

fn key_eval_int(value: &Expr, kc: &KeyEvalCtx) -> i32 {
    key_eval_str(value, kc)
        .parse::<f64>()
        .ok()
        .filter(|value| value.is_finite())
        .unwrap_or_default() as i32
}

fn run_key_assign(target: &Expr, op: mikasa_syntax::expr::AssignOp, value: &Expr, kc: &KeyEvalCtx) {
    use mikasa_syntax::expr::AssignOp;
    let ExprKind::Ident(name) = &target.kind else {
        return;
    };
    if matches!(op, AssignOp::Plain) {
        key_set_signal(name, value, kc);
        return;
    }
    if let Some(sig) = kc.ints.get(name) {
        let rhs = key_eval_int(value, kc);
        let cur = sig.borrow().get();
        let next = match op {
            AssignOp::Add => cur + rhs,
            AssignOp::Sub => cur - rhs,
            AssignOp::Mul => cur * rhs,
            AssignOp::Div if rhs != 0 => cur / rhs,
            AssignOp::Rem if rhs != 0 => cur % rhs,
            _ => return,
        };
        let _ = sig.borrow_mut().set(next);
    }
}

/// Plain `name = value`: overwrite the signal of that name (int or string).
/// Shared by the `Assign{Plain}` expr path and the bare-`name = expr` binding
/// path (which Mikasa parses as a `Stmt::Let` since it has no `let` keyword).
fn key_set_signal(name: &str, value: &Expr, kc: &KeyEvalCtx) {
    if let Some(sig) = kc.ints.get(name) {
        let rhs = key_eval_int(value, kc);
        let _ = sig.borrow_mut().set(rhs);
    } else if let Some(sig) = kc.strs.get(name) {
        let _ = sig.borrow_mut().set(key_eval_str(value, kc));
    }
}

fn key_eval_cond(e: &Expr, kc: &KeyEvalCtx) -> bool {
    use mikasa_syntax::expr::UnOp;
    match &e.kind {
        ExprKind::Binary { op, lhs, rhs } => match op {
            BinOp::And => key_eval_cond(lhs, kc) && key_eval_cond(rhs, kc),
            BinOp::Or => key_eval_cond(lhs, kc) || key_eval_cond(rhs, kc),
            BinOp::Eq => key_eval_str(lhs, kc) == key_eval_str(rhs, kc),
            BinOp::Ne => key_eval_str(lhs, kc) != key_eval_str(rhs, kc),
            BinOp::Gt | BinOp::Lt | BinOp::Ge | BinOp::Le => {
                match (
                    key_eval_str(lhs, kc).parse::<f64>(),
                    key_eval_str(rhs, kc).parse::<f64>(),
                ) {
                    (Ok(a), Ok(b)) => match op {
                        BinOp::Gt => a > b,
                        BinOp::Lt => a < b,
                        BinOp::Ge => a >= b,
                        _ => a <= b,
                    },
                    _ => false,
                }
            }
            _ => false,
        },
        ExprKind::Unary {
            op: UnOp::Not,
            expr,
        } => !key_eval_cond(expr, kc),
        ExprKind::Literal(Literal::Bool(b)) => *b,
        _ => {
            let v = key_eval_str(e, kc);
            !(v.is_empty() || v == "false" || v == "0")
        }
    }
}

/// Resolve an expression to a string for comparison/assignment. `event` (the
/// param) and `event.key` both resolve to the pressed key; idents resolve to
/// a current signal value or a captured view binding.
fn key_eval_str(e: &Expr, kc: &KeyEvalCtx) -> String {
    match &e.kind {
        ExprKind::Literal(Literal::Int(i)) => i.to_string(),
        ExprKind::Literal(Literal::Float(f)) => f.to_string(),
        ExprKind::Literal(Literal::Bool(b)) => if *b { "1" } else { "0" }.to_string(),
        ExprKind::Literal(Literal::Str(t)) => str_template_lit(t),
        ExprKind::Ident(name) => key_lookup_ident(name, kc),
        ExprKind::Member { base, field, .. } => {
            if let ExprKind::Ident(b) = &base.kind {
                if b == kc.param || field == "key" {
                    // `event.key` + the modifier flags (`event.ctrl`/`.shift`/
                    // `.alt`/`.cmd`) as "1"/"0" so a handler can gate on them.
                    // `.key` is accepted on any base: the MUI capture sometimes
                    // leaves `|event|` in the raw and the param list empty, so
                    // the bound name is the default `key` while the body says
                    // `event.key`.
                    match field.as_str() {
                        "key" => return kc.key.to_string(),
                        "ctrl" => return if kc.mods & 0x00C0 != 0 { "1" } else { "0" }.into(),
                        "shift" => return if kc.mods & 0x0003 != 0 { "1" } else { "0" }.into(),
                        "alt" => return if kc.mods & 0x0300 != 0 { "1" } else { "0" }.into(),
                        "cmd" => return if kc.mods & 0x0C00 != 0 { "1" } else { "0" }.into(),
                        _ => {}
                    }
                }
            }
            String::new()
        }
        ExprKind::Binary { op, lhs, rhs } => {
            match (
                key_eval_str(lhs, kc).parse::<f64>(),
                key_eval_str(rhs, kc).parse::<f64>(),
            ) {
                (Ok(a), Ok(b)) => {
                    let r = match op {
                        BinOp::Add => a + b,
                        BinOp::Sub => a - b,
                        BinOp::Mul => a * b,
                        BinOp::Div if b != 0.0 => a / b,
                        BinOp::Rem if b != 0.0 => a % b,
                        _ => return String::new(),
                    };
                    if r.fract() == 0.0 {
                        (r as i64).to_string()
                    } else {
                        r.to_string()
                    }
                }
                _ => String::new(),
            }
        }
        _ => String::new(),
    }
}

/// Concatenate a string template's literal parts (interpolated `${}` parts are
/// dropped — key handlers compare against plain literals like `"A"`).
fn str_template_lit(t: &StrTemplate) -> String {
    let mut s = String::new();
    for p in &t.parts {
        if let StrPart::Lit(l) = p {
            s.push_str(l);
        }
    }
    s
}

/// Subscribe a control's boolean prop (`selected`/`value`/`checked`) to the
/// signals it reads, re-evaluating on change and calling `set(new)` through the
/// widget's raw ptr — so `selected: scope == "x"` tracks the signal. The raw-ptr
/// reads keep it re-entrancy-safe (the write fires this synchronously).
fn subscribe_bool_prop<F>(ctx: &mut Ctx, el: &Element, prop: &str, set: F)
where
    F: FnMut(bool) + 'static,
{
    let Some(PropValue::Expr(e)) = find_prop(el, prop).map(|p| &p.value) else {
        return;
    };
    let e = e.clone();
    let names = names_read(&e);
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = names
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = names
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    if int_ptrs.is_empty() && str_ptrs.is_empty() {
        return;
    }
    let base = ctx.env.clone();
    let set = Rc::new(RefCell::new(set));
    let updater = move || {
        let mut live = base.clone();
        for (n, p) in &int_ptrs {
            live.vars.insert(
                n.clone(),
                unsafe { mocida::sys::UISignal_GetInt(*p) }.to_string(),
            );
        }
        for (n, p) in &str_ptrs {
            live.vars.insert(n.clone(), unsafe { str_from_signal(*p) });
        }
        if let Some(b) = eval_bool_expr_env(&e, &live) {
            (set.borrow_mut())(b);
        }
    };
    let mut new_subs = Vec::new();
    for n in &names {
        let updater = updater.clone();
        if let Some(sig) = ctx.signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                new_subs.push(sub);
            }
        } else if let Some(sig) = ctx.string_signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                new_subs.push(sub);
            }
        }
    }
    ctx.reactive._subs.extend(new_subs);
}

/// Run an `effect { ... }` body: apply each interpretable statement to its
/// signal, once, at mount. Statements the int-signal interpreter doesn't
/// understand (conditionals, string assignments, cross-signal expressions) are
/// skipped — those await the fuller evaluator. Effects don't re-run yet: the
/// recognised actions are self-referential (`x = x + 1`), so subscribing them to
/// their own signal would loop; reactive re-run lands with the real evaluator.
fn run_effect(ctx: &mut Ctx, raw: &str) {
    for action in mui_syntax::ast::parse_actions(raw) {
        if let Some(sig) = ctx.signal(action.name()).cloned() {
            let next = {
                let cur = sig.borrow().get();
                action.apply(cur)
            };
            let _ = sig.borrow_mut().set(next);
        }
    }
    // `Screen.alwaysOnTop = true` etc. in an effect (runs once on mount).
    apply_screen_actions(raw);
}

trait ActionExt {
    fn name(&self) -> &str;
    fn apply(&self, current: i32) -> i32;
}

impl ActionExt for HandlerAction {
    fn name(&self) -> &str {
        match self {
            HandlerAction::AddAssign { name, .. }
            | HandlerAction::AddAssignFrom { name, .. }
            | HandlerAction::SetInt { name, .. } => name,
            _ => unreachable!("ActionExt::name is only valid for integer actions"),
        }
    }
    fn apply(&self, current: i32) -> i32 {
        match self {
            HandlerAction::AddAssign { delta, .. } => current + (*delta as i32),
            HandlerAction::SetInt { value, .. } => *value as i32,
            // Live source applied in handler_apply_from — identity here.
            HandlerAction::AddAssignFrom { .. } => current,
            _ => unreachable!("ActionExt::apply is only valid for integer actions"),
        }
    }
}

// ---------------------------------------------------------------------------
// Static name environment (param defaults + signal initial values, for the
// initial render and for names that aren't live signals)
// ---------------------------------------------------------------------------

#[derive(Default, Clone)]
struct Env {
    vars: Vars,
}

/// Named values with a stamp that changes whenever they may have been written, so readers
/// can tell an untouched set from one they must compare.
#[derive(Default, Clone)]
struct Vars {
    map: HashMap<String, String>,
    stamp: u64,
}

impl Vars {
    /// Equal stamps mean equal values.
    #[allow(dead_code)]
    fn stamp(&self) -> u64 {
        self.stamp
    }
    #[allow(dead_code)]
    fn into_map(self) -> HashMap<String, String> {
        self.map
    }
}

impl std::ops::Deref for Vars {
    type Target = HashMap<String, String>;
    fn deref(&self) -> &Self::Target {
        &self.map
    }
}

impl std::ops::DerefMut for Vars {
    fn deref_mut(&mut self) -> &mut Self::Target {
        static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
        self.stamp = NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        &mut self.map
    }
}

impl<'a> IntoIterator for &'a Vars {
    type Item = (&'a String, &'a String);
    type IntoIter = std::collections::hash_map::Iter<'a, String, String>;
    fn into_iter(self) -> Self::IntoIter {
        self.map.iter()
    }
}

impl Env {
    fn from_view(view: &View) -> Self {
        let mut env = Env::default();
        for p in &view.params {
            if let Some(text) = p.default.as_ref().and_then(literal_display) {
                env.vars.insert(p.name.clone(), text);
            }
        }
        env
    }
    fn get(&self, name: &str) -> Option<&str> {
        self.vars.get(name).map(String::as_str)
    }
}

// ---------------------------------------------------------------------------
// Prop extraction helpers
// ---------------------------------------------------------------------------

/// Find a prop by name. (Typed extraction lives in `mui_syntax::style`; this
/// is only for props the runtime inspects structurally, like `onClick`.)
fn find_prop<'a>(el: &'a Element, name: &str) -> Option<&'a Prop> {
    el.props.iter().find(|p| p.name == name)
}

/// `colors: [#a, #b, …]` for multi-stop widget fill gradients.
fn gradient_colors_array(ctx: &Ctx, el: &Element) -> Option<Vec<Color>> {
    let PropValue::Expr(e) = &find_prop(el, "colors")?.value else {
        return None;
    };
    let ExprKind::Array(items) = &e.kind else {
        return None;
    };
    let mut out = Vec::with_capacity(items.len());
    for item in items {
        let c = color_from_expr(item, &ctx.expression_env(item))?;
        out.push(to_color(c));
    }
    if out.len() >= 2 {
        Some(out)
    } else {
        None
    }
}

/// A string prop (`value: "hi"`, `placeholder: "..."`), resolved through the
/// context so `value: name` picks up a param/signal value.
fn prop_string_value(ctx: &Ctx, el: &Element, name: &str) -> Option<String> {
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => Some(render_text_expr(e, ctx)),
        _ => None,
    }
}

/// A boolean prop (`value: true` / `checked: false`).
fn prop_bool(el: &Element, name: &str) -> Option<bool> {
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => match &e.kind {
            ExprKind::Literal(Literal::Bool(b)) => Some(*b),
            // Mikasa often parses bare `true`/`false` as idents, not bool
            // literals — without this, `freeLayout: true` silently no-op'd
            // and Stack kept flowing children to (0,0).
            ExprKind::Ident(n) if n.eq_ignore_ascii_case("true") => Some(true),
            ExprKind::Ident(n) if n.eq_ignore_ascii_case("false") => Some(false),
            _ => None,
        },
        _ => None,
    }
}

/// A boolean prop that may be a literal (`true`) OR an expression resolved
/// against the current state: `scope == "local"`, `a && b`, `a || b`, `!x`, or a
/// bare truthy name. This is what lets `selected: scope == "local"` pick the
/// right radio on the initial render. Returns `None` if absent / not boolean.
fn eval_bool_prop(ctx: &Ctx, el: &Element, name: &str) -> Option<bool> {
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => eval_bool_expr_env(e, &ctx.expression_env(e)),
        _ => None,
    }
}

/// Evaluate a boolean expression against a resolved string env (the `if`-cond
/// subset): `&&`/`||`, `==`/`!=`, a bool literal, or a bare name's truthiness.
/// Pure — used for the initial render (env = live snapshot) AND reactive re-eval
/// (env = fresh raw-ptr reads), so a radio's `selected:` tracks its signal.
fn eval_bool_expr_env(e: &Expr, env: &Env) -> Option<bool> {
    match &e.kind {
        ExprKind::Literal(Literal::Bool(b)) => Some(*b),
        // Bare names AND members (`Platform.isMobile`, `Window.width` via
        // comparisons below). Without Member here, `menu: Platform.isMobile`
        // silently became false and the NavBar never showed a hamburger.
        ExprKind::Ident(_) | ExprKind::Member { .. } => {
            let v = operand_value_env(e, env);
            Some(!(v.is_empty() || v == "false" || v == "0"))
        }
        ExprKind::Unary {
            op: UnOp::Not,
            expr,
        } => Some(!eval_bool_expr_env(expr, env)?),
        ExprKind::Binary { op, lhs, rhs } => match op {
            BinOp::And => Some(eval_bool_expr_env(lhs, env)? && eval_bool_expr_env(rhs, env)?),
            BinOp::Or => Some(eval_bool_expr_env(lhs, env)? || eval_bool_expr_env(rhs, env)?),
            // Normalize true/false ↔ 1/0 so `nav_open == true` matches a bool
            // signal (int channel) the same way string `if` conditions already do.
            BinOp::Eq => Some(boolish_norm(&operand_value_env(lhs, env))
                == boolish_norm(&operand_value_env(rhs, env))),
            BinOp::Ne => Some(boolish_norm(&operand_value_env(lhs, env))
                != boolish_norm(&operand_value_env(rhs, env))),
            BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
                let a = operand_value_env(lhs, env).parse::<f64>().ok()?;
                let b = operand_value_env(rhs, env).parse::<f64>().ok()?;
                Some(match op {
                    BinOp::Lt => a < b,
                    BinOp::Le => a <= b,
                    BinOp::Gt => a > b,
                    _ => a >= b,
                })
            }
            _ => None,
        },
        ExprKind::Block(b) => b.tail.as_ref().and_then(|t| eval_bool_expr_env(t, env)),
        _ => None,
    }
}

/// Map bool-ish display forms onto one another so `true`/`1` and `false`/`0`
/// compare equal (bool signals live as int 0/1 in the env).
fn boolish_norm(s: &str) -> String {
    match s {
        "true" | "1" => "1".to_string(),
        "false" | "0" => "0".to_string(),
        _ => s.to_string(),
    }
}

/// Resolve an expression to its value string against `env` (for `==`/`!=` and
/// truthiness): a literal renders itself; an identifier resolves through env.
fn operand_value_env(e: &Expr, env: &Env) -> String {
    if let Some(s) = literal_display(e) {
        return s;
    }
    match &e.kind {
        ExprKind::Ident(n) => env.get(n).map(str::to_string).unwrap_or_default(),
        // `level(line)` / `msg(line)` so `if level(line) == "ok"` works.
        ExprKind::Call { callee, args, .. } if helper_call_name(callee).is_some() => {
            eval_helper_call(helper_call_name(callee).unwrap(), args, env)
        }
        // `Screen.width` / `Screen.height` in a condition.
        ExprKind::Member { base, field, .. } => screen_member(base, field).unwrap_or_default(),
        ExprKind::Block(b) => b
            .tail
            .as_ref()
            .map(|t| operand_value_env(t, env))
            .unwrap_or_default(),
        _ => String::new(),
    }
}

// ---------------------------------------------------------------------------
// Text rendering (`${...}` interpolation)
// ---------------------------------------------------------------------------

/// Render a text expression for the initial draw, resolving names through the
/// context: a live signal → its current value, else the static env, else a
/// `{name}` placeholder.
fn render_text_expr(e: &Expr, ctx: &Ctx) -> String {
    render_text_expr_env(e, &ctx.expression_env(e))
}

/// Older Mikasa parsers emit bare interpolation arguments. Newer parsers
/// wrap each in a display intrinsic. Both rendering and dependency tracking
/// must see the argument, not an unbound function or a second signal.
fn text_value(expr: &Expr) -> &Expr {
    if let ExprKind::Call { callee, args, .. } = &expr.kind {
        if let (ExprKind::Ident(name), [value]) = (&callee.kind, args.as_slice()) {
            if matches!(name.as_str(), "__mika_show!" | "__mika_show") {
                return value;
            }
        }
    }
    expr
}

/// Keep literal/variable/format rendering independent of window metrics.
/// The native-only host uses this same formatter without linking Screen.*.
fn render_display_expr(e: &Expr, env: &Env, dynamic: fn(&Expr, &Env) -> String) -> String {
    match &text_value(e).kind {
        ExprKind::Literal(Literal::Str(t)) => render_template(t, env),
        ExprKind::Literal(Literal::Int(i)) => i.to_string(),
        ExprKind::Literal(Literal::Float(f)) => f.to_string(),
        ExprKind::Literal(Literal::Bool(b)) => b.to_string(),
        ExprKind::Ident(n) => resolve_name(n, env),
        // Mikasa lowers interpolated values to __mika_show(value).
        ExprKind::Call { callee, args, .. } if is_show_call(callee) && args.len() == 1 => {
            render_text_expr_env(&args[0], env)
        }
        ExprKind::Call { callee, args, .. } if is_format_call(callee) => {
            render_format_call(args, env, dynamic)
        }
        _ => dynamic(e, env),
    }
}

fn render_text_expr_env(e: &Expr, env: &Env) -> String {
    render_display_expr(e, env, render_dynamic_expr)
}

fn render_dynamic_expr(e: &Expr, env: &Env) -> String {
    match &text_value(e).kind {
        // Log helpers `level(line)` / `msg(line)`: split a "level: text" entry so
        // a `for line in log_lines` body can show `msg(line)` colored by
        // `level(line)`. Recognised in text, conditions, and colors.
        ExprKind::Call { callee, args, .. } if helper_call_name(callee).is_some() => {
            eval_helper_call(helper_call_name(callee).unwrap(), args, env)
        }
        // Conditional text: `if cond { a } else { b }` / `cond ? a : b`. Evaluate
        // the condition against the env and render the chosen branch (so the
        // installer's status pills, `if ok { "[ok]" } else { "[x]" }`, render).
        ExprKind::If { cond, then, els } => {
            if eval_bool_expr_env(cond, env).unwrap_or(false) {
                render_text_expr_env(then, env)
            } else if let Some(e) = els {
                render_text_expr_env(e, env)
            } else {
                String::new()
            }
        }
        ExprKind::Ternary { cond, then, els } => {
            if eval_bool_expr_env(cond, env).unwrap_or(false) {
                render_text_expr_env(then, env)
            } else {
                render_text_expr_env(els, env)
            }
        }
        // A braced branch (`{ "[ok]" }`) is a block — render its tail value.
        ExprKind::Block(b) => b
            .tail
            .as_ref()
            .map(|t| render_text_expr_env(t, env))
            .unwrap_or_default(),
        // `Screen.width` / `Screen.height` — live screen metrics.
        ExprKind::Member { base, field, .. } => screen_member(base, field).unwrap_or_default(),
        _ => String::new(),
    }
}

/// A numeric `Screen.*` / `Window.*` metric (display vs this window). `None` for
/// non-numeric / unknown members.
fn screen_metric(ns: &str, field: &str) -> Option<i32> {
    Some(match (ns, field) {
        ("Screen", "width") => unsafe { mocida::sys::UIScreen_GetWidth() },
        ("Screen", "height") => unsafe { mocida::sys::UIScreen_GetHeight() },
        // Bare `height: Screen.safeTop` parses as Enum, not Expr — must resolve here
        // or the prop is dropped and layout collapses (text through the navbar).
        ("Screen", "safeTop") => unsafe { mocida::sys::UIScreen_GetSafeArea().top as i32 },
        ("Screen", "safeBottom") => unsafe { mocida::sys::UIScreen_GetSafeArea().bottom as i32 },
        ("Screen", "safeLeft") => unsafe { mocida::sys::UIScreen_GetSafeArea().left as i32 },
        ("Screen", "safeRight") => unsafe { mocida::sys::UIScreen_GetSafeArea().right as i32 },
        ("Window", "width") => unsafe { mocida::sys::UIApp_GetWidthG() },
        ("Window", "height") => unsafe { mocida::sys::UIApp_GetHeightG() },
        _ => return None,
    })
}

/// A `Screen.*` / `Window.*` member read → its live value as a string (from an
/// `Expr::Member`). `None` for anything else.
fn screen_member(base: &Expr, field: &str) -> Option<String> {
    let ExprKind::Ident(ns) = &base.kind else {
        return None;
    };
    if let Some(n) = screen_metric(ns, field) {
        return Some(n.to_string());
    }
    match (ns.as_str(), field) {
        ("Screen", "safeTop") => {
            Some(unsafe { mocida::sys::UIScreen_GetSafeArea().top }.to_string())
        }
        ("Screen", "safeBottom") => {
            Some(unsafe { mocida::sys::UIScreen_GetSafeArea().bottom }.to_string())
        }
        ("Screen", "safeLeft") => {
            Some(unsafe { mocida::sys::UIScreen_GetSafeArea().left }.to_string())
        }
        ("Screen", "safeRight") => {
            Some(unsafe { mocida::sys::UIScreen_GetSafeArea().right }.to_string())
        }
        ("Platform", f) => crate::platform::member(f),
        ("Window", "title") | ("App", "title") => Some(unsafe {
            let p = mocida::sys::UIApp_GetTitleG();
            if p.is_null() {
                String::new()
            } else {
                std::ffi::CStr::from_ptr(p).to_string_lossy().into_owned()
            }
        }),
        _ => None,
    }
}

/// Numeric expr against a string [`Env`] (component args, no `Ctx`): literals,
/// `Window.*` / `Screen.*` / `Platform.*`, arithmetic, and env idents.
fn eval_f32_env(e: &Expr, env: &Env) -> Option<f32> {
    match &e.kind {
        ExprKind::Literal(Literal::Int(i)) => Some(*i as f32),
        ExprKind::Literal(Literal::Float(f)) => Some(*f as f32),
        ExprKind::Member { base, field, .. } => {
            screen_member(base, field).and_then(|s| s.parse::<f32>().ok())
        }
        ExprKind::Binary { op, lhs, rhs } => {
            let a = eval_f32_env(lhs, env)?;
            let b = eval_f32_env(rhs, env)?;
            match op {
                BinOp::Add => Some(a + b),
                BinOp::Sub => Some(a - b),
                BinOp::Mul => Some(a * b),
                BinOp::Div if b != 0.0 => Some(a / b),
                _ => None,
            }
        }
        ExprKind::Ident(n) => env.get(n).and_then(|v| v.parse::<f32>().ok()),
        _ => None,
    }
}

/// Evaluate a numeric expression at build time: literals, `Screen.width/height`,
/// `+ - * /` arithmetic (so `Screen.width - 80` works), and int-signal / env
/// idents. `None` if it isn't numeric.
fn eval_f32(e: &Expr, ctx: &Ctx) -> Option<f32> {
    match &e.kind {
        ExprKind::Literal(Literal::Int(i)) => Some(*i as f32),
        ExprKind::Literal(Literal::Float(f)) => Some(*f as f32),
        ExprKind::Unary { op: mikasa_syntax::expr::UnOp::Neg, expr } => Some(-eval_f32(expr, ctx)?),
        ExprKind::Member { base, field, .. } => screen_member(base, field)
            .and_then(|s| s.parse::<f32>().ok())
            .or_else(|| id_member_dim(base, field, ctx)),
        ExprKind::Binary { op, lhs, rhs } => {
            let a = eval_f32(lhs, ctx)?;
            let b = eval_f32(rhs, ctx)?;
            match op {
                BinOp::Add => Some(a + b),
                BinOp::Sub => Some(a - b),
                BinOp::Mul => Some(a * b),
                BinOp::Div if b != 0.0 => Some(a / b),
                _ => None,
            }
        }
        ExprKind::Ident(n) => ctx
            .signal(n)
            .map(|s| s.borrow().get() as f32)
            // String signals (e.g. a host-set `ac_x` = "60") parse to a number,
            // so they can drive `x:`/`y:`/`width:` like int signals or aux vars.
            .or_else(|| ctx.string_signal(n).and_then(|s| s.borrow().get().parse::<f32>().ok()))
            .or_else(|| ctx.env.get(n).and_then(|v| v.parse::<f32>().ok())),
        _ => None,
    }
}

/// Numeric expr eval against a flat `name → f32` map of live values (signal
/// values + baked env vars). Mirrors [`eval_f32`] but resolves idents from the
/// map, so it can run inside a signal subscription with no `Ctx` borrow.
fn eval_f32_live(e: &Expr, vals: &HashMap<String, f32>) -> Option<f32> {
    match &e.kind {
        ExprKind::Literal(Literal::Int(i)) => Some(*i as f32),
        ExprKind::Literal(Literal::Float(f)) => Some(*f as f32),
        ExprKind::Unary { op: mikasa_syntax::expr::UnOp::Neg, expr } => Some(-eval_f32_live(expr, vals)?),
        ExprKind::Member { base, field, .. } => {
            screen_member(base, field).and_then(|s| s.parse::<f32>().ok())
        }
        ExprKind::Binary { op, lhs, rhs } => {
            let a = eval_f32_live(lhs, vals)?;
            let b = eval_f32_live(rhs, vals)?;
            match op {
                BinOp::Add => Some(a + b),
                BinOp::Sub => Some(a - b),
                BinOp::Mul => Some(a * b),
                BinOp::Div if b != 0.0 => Some(a / b),
                _ => None,
            }
        }
        ExprKind::Ident(n) => vals.get(n).copied(),
        _ => None,
    }
}

/// Make a widget's `width`/`height` REACTIVE: if either is an expression that
/// references a live signal (e.g. `width: files_w`, `height: Window.height - 114
/// - scene_h`), subscribe to those signals and, on change, re-evaluate the
/// dimension and write it straight into the widget's `*mut f32` size pointer.
/// mocida re-lays-out from child sizes every render frame, so the change applies
/// Live Mesh3D yaw/pitch: signal-bound props write into `UIMesh3D` without a
/// rebuild — used for animated doors (`Mesh3D(shape: "door", yaw: doorYaw)`).
fn subscribe_reactive_mesh_orient(
    ctx: &mut Ctx,
    el: &Element,
    scene: *mut mocida::sys::UIScene3D,
    mesh_idx: usize,
    clip: Option<String>,
    clip_path: Option<String>,
) {
    if scene.is_null() {
        return;
    }
    let expr_of = |name: &str| match find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => Some(e.clone()),
        _ => None,
    };
    let yaw_expr = expr_of("yaw").or_else(|| expr_of("rotation"));
    let pitch_expr = expr_of("pitch");
    let time_expr = expr_of("time").or_else(|| expr_of("animTime"));
    let x_expr = expr_of("x");
    let y_expr = expr_of("y");
    let z_expr = expr_of("z");
    if yaw_expr.is_none()
        && pitch_expr.is_none()
        && time_expr.is_none()
        && x_expr.is_none()
        && y_expr.is_none()
        && z_expr.is_none()
    {
        return;
    }
    let mut reads: Vec<String> = Vec::new();
    for e in [&yaw_expr, &pitch_expr, &time_expr, &x_expr, &y_expr, &z_expr] {
        if let Some(e) = e {
            reads.extend(names_read(e));
        }
    }
    reads.retain(|n| ctx.signal(n).is_some() || ctx.string_signal(n).is_some());
    reads.sort();
    reads.dedup();
    if reads.is_empty() {
        return;
    }
    let baked: HashMap<String, f32> = ctx
        .env
        .vars
        .iter()
        .filter_map(|(k, v)| v.parse::<f32>().ok().map(|f| (k.clone(), f)))
        .collect();
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    let updater = move || {
        let mut vals = baked.clone();
        for (n, p) in &int_ptrs {
            vals.insert(n.clone(), unsafe { mocida::sys::UISignal_GetInt(*p) } as f32);
        }
        for (n, p) in &str_ptrs {
            if let Ok(f) = unsafe { str_from_signal(*p) }.parse::<f32>() {
                vals.insert(n.clone(), f);
            }
        }
        let m = unsafe { mocida::sys::UIScene3D_MeshAt(scene, mesh_idx as i32) };
        if m.is_null() {
            return;
        }
        unsafe {
            let mut yaw = 0.0f32;
            let mut have_yaw = false;
            if let (Some(path), Some(name), Some(e)) = (&clip_path, &clip, &time_expr) {
                if let Some(ms) = eval_f32_live(e, &vals) {
                    if let Some(sample) = mesh3d_clip_yaw(path, name, ms) {
                        yaw += sample;
                        have_yaw = true;
                    }
                }
            }
            if let Some(e) = &yaw_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    yaw += v;
                    have_yaw = true;
                }
            }
            if have_yaw {
                (*m).yaw = yaw;
            }
            if let Some(e) = &pitch_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    (*m).pitch = v;
                }
            }
            if let Some(e) = &x_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    (*m).x = v;
                }
            }
            if let Some(e) = &y_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    (*m).y = v;
                }
            }
            if let Some(e) = &z_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    (*m).z = v;
                }
            }
        }
    };
    updater();
    let mut subs = Vec::new();
    for n in &reads {
        let u = updater.clone();
        if let Some(sig) = ctx.signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        } else if let Some(sig) = ctx.string_signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        }
    }
    ctx.reactive._subs.extend(subs);
}

/// LIVE — no tree rebuild (which is what makes drag-resize smooth, and avoids
/// cancelling an in-flight MouseArea drag). Called once per element at build.
/// Live Scene3D camera: signal-bound `yaw`/`pitch`/`zoom` write into `UICamera3D`
/// without a rebuild — MouseArea `dragXSignal`/`dragYSignal` drive orbit.
fn subscribe_reactive_scene_camera(
    ctx: &mut Ctx,
    el: &Element,
    scene: *mut mocida::sys::UIScene3D,
) {
    if scene.is_null() {
        return;
    }
    let expr_of = |name: &str| match find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => Some(e.clone()),
        _ => None,
    };
    let expressions = [
        expr_of("camX").or_else(|| expr_of("cameraX")),
        expr_of("camY").or_else(|| expr_of("cameraY")),
        expr_of("camZ").or_else(|| expr_of("cameraZ")),
        expr_of("yaw"), expr_of("pitch"), expr_of("zoom"), expr_of("perspective"),
    ];
    let gizmo_expr = expr_of("gizmoTool");
    let mut reads: Vec<String> = expressions.iter().flatten().flat_map(names_read).collect();
    if let Some(e) = &gizmo_expr {
        reads.extend(names_read(e));
    }
    reads.retain(|n| ctx.signal(n).is_some() || ctx.string_signal(n).is_some());
    reads.sort();
    reads.dedup();
    if reads.is_empty() {
        return;
    }
    let baked: HashMap<String, f32> = ctx
        .env
        .vars
        .iter()
        .filter_map(|(k, v)| v.parse::<f32>().ok().map(|f| (k.clone(), f)))
        .collect();
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    let editor_camera = find_prop(el, "gizmoTool").is_some();
    let updater = move || {
        let mut vals = baked.clone();
        for (n, p) in &int_ptrs {
            vals.insert(n.clone(), unsafe { mocida::sys::UISignal_GetInt(*p) } as f32);
        }
        for (n, p) in &str_ptrs {
            if let Ok(f) = unsafe { str_from_signal(*p) }.parse::<f32>() {
                vals.insert(n.clone(), f);
            }
        }
        let cam = unsafe { mocida::sys::UIScene3D_Camera(scene) };
        if cam.is_null() {
            return;
        }
        unsafe {
            let fields = [&mut (*cam).x, &mut (*cam).y, &mut (*cam).z,
                          &mut (*cam).yaw, &mut (*cam).pitch, &mut (*cam).zoom,
                          &mut (*cam).perspective];
            for (index, (field, expr)) in fields.into_iter().zip(&expressions).enumerate() {
                if let Some(v) = expr.as_ref().and_then(|e| eval_f32_live(e, &vals)) {
                    *field = match index {
                        4 if editor_camera => v.clamp(-90.0, 90.0),
                        5 if editor_camera => v.max(0.02),
                        5 => v.max(0.05),
                        _ => v,
                    };
                }
            }
            if let Some(tool) = gizmo_expr.as_ref().and_then(|e| eval_f32_live(e, &vals)) {
                mocida::sys::UIScene3D_SetGizmoTool(scene, tool as i32);
            }
        }
    };
    // Apply once now so the first frame matches the signal (not only on drag).
    updater();
    let mut subs = Vec::new();
    for n in &reads {
        let u = updater.clone();
        if let Some(sig) = ctx.signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        } else if let Some(sig) = ctx.string_signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        }
    }
    ctx.reactive._subs.extend(subs);
}

/// Live `rotation:` (degrees) from an int signal / expression — updates
/// `UIWidget.rotation` in place so clock hands turn without rebuilding Images.
fn subscribe_reactive_rotation(ctx: &mut Ctx, el: &Element, ptr: *mut mocida::sys::UIWidget) {
    if ptr.is_null() {
        return;
    }
    let expr = match find_prop(el, "rotation").map(|p| &p.value) {
        Some(PropValue::Expr(e)) => e.clone(),
        _ => return,
    };
    let mut reads: Vec<String> = names_read(&expr);
    reads.retain(|n| ctx.signal(n).is_some() || ctx.string_signal(n).is_some());
    reads.sort();
    reads.dedup();
    if reads.is_empty() {
        // Literal rotation already applied at build; nothing live.
        if let Some(v) = eval_f32_live(&expr, &HashMap::new()) {
            unsafe {
                (*ptr).rotation = v;
            }
        }
        return;
    }
    let baked: HashMap<String, f32> = ctx
        .env
        .vars
        .iter()
        .filter_map(|(k, v)| v.parse::<f32>().ok().map(|f| (k.clone(), f)))
        .collect();
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    let apply = move || {
        let mut vals = baked.clone();
        for (n, p) in &int_ptrs {
            vals.insert(n.clone(), unsafe { mocida::sys::UISignal_GetInt(*p) } as f32);
        }
        for (n, p) in &str_ptrs {
            if let Ok(f) = unsafe { str_from_signal(*p) }.parse::<f32>() {
                vals.insert(n.clone(), f);
            }
        }
        if let Some(v) = eval_f32_live(&expr, &vals) {
            unsafe {
                (*ptr).rotation = v;
            }
        }
    };
    apply();
    let mut subs = Vec::new();
    for n in &reads {
        let u = apply.clone();
        if let Some(sig) = ctx.signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        } else if let Some(sig) = ctx.string_signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        }
    }
    ctx.reactive._subs.extend(subs);
}

/// Live position: mirrors [`subscribe_reactive_size`] but writes the widget's
/// `x`/`y` (plain f32 fields, not pointers) when a signal-bound `x:`/`y:` changes,
/// so the widget moves WITHOUT a structural rebuild. The swatch overlay binds its
/// `y:` to `editorTop - scrollY` and updates that one signal each frame.
fn subscribe_reactive_position(ctx: &mut Ctx, el: &Element, ptr: *mut mocida::sys::UIWidget) {
    if ptr.is_null() {
        return;
    }
    let expr_of = |name: &str| match find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => Some(e.clone()),
        _ => None,
    };
    let x_expr = expr_of("x");
    let y_expr = expr_of("y");
    if x_expr.is_none() && y_expr.is_none() {
        return;
    }
    let mut reads: Vec<String> = Vec::new();
    if let Some(e) = &x_expr {
        reads.extend(names_read(e));
    }
    if let Some(e) = &y_expr {
        reads.extend(names_read(e));
    }
    reads.retain(|n| ctx.signal(n).is_some() || ctx.string_signal(n).is_some());
    reads.sort();
    reads.dedup();
    if reads.is_empty() {
        return;
    }
    let baked: HashMap<String, f32> = ctx
        .env
        .vars
        .iter()
        .filter_map(|(k, v)| v.parse::<f32>().ok().map(|f| (k.clone(), f)))
        .collect();
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    let updater = move || {
        let mut vals = baked.clone();
        for (n, p) in &int_ptrs {
            vals.insert(n.clone(), unsafe { mocida::sys::UISignal_GetInt(*p) }
                as f32);
        }
        for (n, p) in &str_ptrs {
            if let Ok(f) = unsafe { str_from_signal(*p) }.parse::<f32>() {
                vals.insert(n.clone(), f);
            }
        }
        // SAFETY: `ptr` is a live UIWidget owned by the tree; x/y are plain cells.
        unsafe {
            if let Some(e) = &x_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    (*ptr).x = v;
                }
            }
            if let Some(e) = &y_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    (*ptr).y = v;
                }
            }
        }
    };
    let mut subs = Vec::new();
    for n in &reads {
        let u = updater.clone();
        if let Some(sig) = ctx.signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        } else if let Some(sig) = ctx.string_signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        }
    }
    ctx.reactive._subs.extend(subs);
}

/// Make a widget's visibility REACTIVE without a structural rebuild:
/// `visible: mapOpen`, `visible: !mapOpen`, or a bool expr like
/// `visible: screen == "city" && room == "house"`.
///
/// Overlays/menus MUST use this instead of `if signal` so the rest of the tree
/// (backgrounds, HUD images) is not torn down and reloaded.
///
/// A string signal is truthy unless "", "0" or "false"; an int signal is truthy
/// when non-zero. Called once per element at build.
fn subscribe_reactive_visible(ctx: &mut Ctx, el: &Element, ptr: *mut mocida::sys::UIWidget) {
    if ptr.is_null() {
        return;
    }
    let Some(PropValue::Expr(expr)) = find_prop(el, "visible").map(|p| &p.value) else {
        return;
    };

    // Fast path: bare ident / !ident.
    let simple = match &expr.kind {
        ExprKind::Ident(n) => Some((n.clone(), false)),
        ExprKind::Unary {
            op: UnOp::Not,
            expr,
        } => match &expr.kind {
            ExprKind::Ident(n) => Some((n.clone(), true)),
            _ => None,
        },
        _ => None,
    };
    if let Some((name, invert)) = simple {
        let truthy = |s: &str| !(s.is_empty() || s == "0" || s == "false");
        let to_vis = move |on: bool| -> i32 {
            if invert {
                if on {
                    0
                } else {
                    1
                }
            } else if on {
                1
            } else {
                0
            }
        };
        if let Some(sig) = ctx.string_signal(&name).cloned() {
            let p = sig.borrow().as_ptr();
            unsafe {
                (*ptr).visible = to_vis(truthy(&str_from_signal(p)));
            }
            let updater = move || unsafe {
                (*ptr).visible = to_vis(truthy(&str_from_signal(p)));
            };
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                ctx.reactive._subs.push(sub);
            }
        } else if let Some(sig) = ctx.signal(&name).cloned() {
            let p = sig.borrow().as_ptr();
            unsafe {
                (*ptr).visible = to_vis(mocida::sys::UISignal_GetInt(p) != 0);
            }
            let updater = move || unsafe {
                (*ptr).visible = to_vis(mocida::sys::UISignal_GetInt(p) != 0);
            };
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| updater()) {
                ctx.reactive._subs.push(sub);
            }
        }
        return;
    }

    // General bool expression: `screen == "city"`, `boot >= 4`, `a && b`, …
    let reads = names_read(expr);
    if let Some(v) = eval_bool_expr_env(expr, &ctx.expression_env(expr)) {
        unsafe {
            (*ptr).visible = if v { 1 } else { 0 };
        }
    }
    if reads.is_empty() {
        return;
    }
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    if int_ptrs.is_empty() && str_ptrs.is_empty() {
        return;
    }
    let expr = expr.clone();
    let env0 = ctx.env.clone();
    let apply = Rc::new(move || {
        let mut live = env0.clone();
        for (name, p) in &int_ptrs {
            let val = unsafe { mocida::sys::UISignal_GetInt(*p) };
            live.vars.insert(name.clone(), val.to_string());
        }
        for (name, p) in &str_ptrs {
            live.vars.insert(name.clone(), unsafe { str_from_signal(*p) });
        }
        if let Some(v) = eval_bool_expr_env(&expr, &live) {
            unsafe {
                (*ptr).visible = if v { 1 } else { 0 };
            }
        }
    });
    for n in &reads {
        if let Some(sig) = ctx.string_signal(n).cloned() {
            let u = apply.clone();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                ctx.reactive._subs.push(sub);
            }
        } else if let Some(sig) = ctx.signal(n).cloned() {
            let u = apply.clone();
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                ctx.reactive._subs.push(sub);
            }
        }
    }
}

fn subscribe_reactive_size(ctx: &mut Ctx, el: &Element, ptr: *mut mocida::sys::UIWidget) {
    if ptr.is_null() {
        return;
    }
    let expr_of = |name: &str| match find_prop(el, name).map(|p| &p.value) {
        Some(PropValue::Expr(e)) => Some(e.clone()),
        _ => None,
    };
    let w_expr = expr_of("width");
    let h_expr = expr_of("height");
    if w_expr.is_none() && h_expr.is_none() {
        return;
    }
    let mut reads: Vec<String> = Vec::new();
    if let Some(e) = &w_expr {
        reads.extend(names_read(e));
    }
    if let Some(e) = &h_expr {
        reads.extend(names_read(e));
    }
    reads.retain(|n| ctx.signal(n).is_some() || ctx.string_signal(n).is_some());
    reads.sort();
    reads.dedup();
    if reads.is_empty() {
        return; // a constant expr (e.g. `Window.height - 40`) needs no subscription
    }
    // Baked env numerics (non-signal idents like a `for`-loop's `row_depth`).
    let baked: HashMap<String, f32> = ctx
        .env
        .vars
        .iter()
        .filter_map(|(k, v)| v.parse::<f32>().ok().map(|f| (k.clone(), f)))
        .collect();
    let int_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| ctx.signal(n).map(|s| (n.clone(), s.borrow().as_ptr())))
        .collect();
    let str_ptrs: Vec<(String, *mut mocida::sys::UISignal)> = reads
        .iter()
        .filter_map(|n| {
            ctx.string_signal(n)
                .map(|s| (n.clone(), s.borrow().as_ptr()))
        })
        .collect();
    let updater = move || {
        let mut vals = baked.clone();
        for (n, p) in &int_ptrs {
            vals.insert(n.clone(), unsafe { mocida::sys::UISignal_GetInt(*p) }
                as f32);
        }
        for (n, p) in &str_ptrs {
            if let Ok(f) = unsafe { str_from_signal(*p) }.parse::<f32>() {
                vals.insert(n.clone(), f);
            }
        }
        // SAFETY: `ptr` is a live UIWidget owned by the tree (outlives these subs);
        // `*width`/`*height` are its f32 size cells. UI loop is single-threaded.
        unsafe {
            if let Some(e) = &w_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    let wp = (*ptr).width;
                    if !wp.is_null() {
                        *wp = v;
                    }
                }
            }
            if let Some(e) = &h_expr {
                if let Some(v) = eval_f32_live(e, &vals) {
                    let hp = (*ptr).height;
                    if !hp.is_null() {
                        *hp = v;
                    }
                }
            }
        }
    };
    let mut subs = Vec::new();
    for n in &reads {
        let u = updater.clone();
        if let Some(sig) = ctx.signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        } else if let Some(sig) = ctx.string_signal(n) {
            if let Ok(sub) = sig.borrow_mut().subscribe(move |_| u()) {
                subs.push(sub);
            }
        }
    }
    ctx.reactive._subs.extend(subs);
}

#[derive(Copy, Clone)]
enum DimAxis {
    Width,
    Height,
}

fn dim_axis_for_prop(name: &str) -> DimAxis {
    match name {
        "height" | "y" | "marginTop" | "marginBottom" | "minHeight" | "maxHeight" | "top"
        | "bottom" => DimAxis::Height,
        _ => DimAxis::Width,
    }
}

fn parse_css_dim(s: &str, ctx: &Ctx, axis: DimAxis) -> Option<f32> {
    let t = s.trim();
    if t.is_empty() {
        return None;
    }
    if let Some(n) = t.strip_suffix('%') {
        let pct: f32 = n.trim().parse().ok()?;
        let base = match axis {
            DimAxis::Width => ctx.avail_w,
            DimAxis::Height => ctx.avail_h,
        };
        return Some(base * pct / 100.0);
    }
    if let Some(n) = t.strip_suffix("vw") {
        let v: f32 = n.trim().parse().ok()?;
        let w = screen_metric("Window", "width").unwrap_or(0) as f32;
        return Some(w * v / 100.0);
    }
    if let Some(n) = t.strip_suffix("vh") {
        let v: f32 = n.trim().parse().ok()?;
        let h = screen_metric("Window", "height").unwrap_or(0) as f32;
        return Some(h * v / 100.0);
    }
    if let Some(n) = t.strip_suffix("rem") {
        let v: f32 = n.trim().parse().ok()?;
        return Some(v * 16.0);
    }
    t.parse().ok()
}

fn dim_prop_css(ctx: &Ctx, el: &Element, name: &str) -> Option<f32> {
    let axis = dim_axis_for_prop(name);
    let p = find_prop(el, name)?;
    match &p.value {
        PropValue::Expr(e) => match &e.kind {
            ExprKind::Literal(Literal::Str(s)) => parse_css_dim(&render_template_raw(s), ctx, axis),
            ExprKind::Literal(Literal::Int(i)) => Some(*i as f32),
            ExprKind::Literal(Literal::Float(f)) => Some(*f as f32),
            _ => None,
        },
        _ => None,
    }
}

/// A numeric prop (width/height/size/…) that may be a literal OR a runtime
/// expression (`Screen.width - 80`). Tries the static literal first, then the
/// runtime evaluator.
fn dim_prop(ctx: &Ctx, el: &Element, name: &str) -> Option<f32> {
    if let Some(v) = dim_prop_css(ctx, el, name) {
        return Some(v);
    }
    if let Some(v) = style::f32_prop(el, name) {
        return Some(v);
    }
    match &find_prop(el, name)?.value {
        PropValue::Expr(e) => eval_f32(e, ctx),
        // `width: Window.width` (no arithmetic) parses as a `Type.Member` enum,
        // not an expression — resolve it as a screen/window metric, or another
        // widget's size (`width: left_panel.width`).
        PropValue::Mui(MuiValue::Enum {
            ty: Some(ty),
            member,
        }) => screen_metric(ty, member)
            .map(|n| n as f32)
            .or_else(|| id_dim(ctx, ty, member)),
        _ => None,
    }
}

/// Resolve `<id>.width` / `<id>.height` to the literal size of the `id:`-tagged
/// widget, from the map collected before the build.
fn id_dim(ctx: &Ctx, id: &str, field: &str) -> Option<f32> {
    let (w, h) = ctx.id_dims.get(id)?;
    match field {
        "width" => *w,
        "height" => *h,
        _ => None,
    }
}

/// Like [`id_dim`] but takes the member's base expression (must be a bare ident).
fn id_member_dim(base: &Expr, field: &str, ctx: &Ctx) -> Option<f32> {
    match &base.kind {
        ExprKind::Ident(id) => id_dim(ctx, id, field),
        _ => None,
    }
}

/// Run the `App.*` / `Window.*` / `Screen.*` side effects in a handler/effect
/// body (`App.setTitle("x")`, `App.setMaxFps(60)`, `App.alwaysOnTop = true`,
/// `App.setSize(w, h)`, …). Parsed with the real Mikasa statement parser so
/// string args survive intact. Callable from anywhere a body runs.
fn apply_screen_actions(raw: &str) {
    let (block, _) = mikasa_syntax::expr::parse_stmts(raw);
    apply_host_block(&block);
}

fn apply_host_block(b: &mikasa_syntax::expr::Block) {
    for s in &b.stmts {
        match s {
            mikasa_syntax::expr::Stmt::Expr(e) => apply_host_expr(e),
            mikasa_syntax::expr::Stmt::BlockStmt(inner) => apply_host_block(inner),
            _ => {}
        }
    }
    if let Some(t) = &b.tail {
        apply_host_expr(t);
    }
}

fn apply_host_expr(e: &Expr) {
    match &e.kind {
        // `App.method(args)` / `Window.method(args)`
        ExprKind::Call { callee, args, .. } => {
            if let ExprKind::Member { base, field, .. } = &callee.kind {
                if matches!(&base.kind, ExprKind::Ident(n) if n == "App" || n == "Window") {
                    dispatch_host_call(field, args);
                }
            }
        }
        // `App.alwaysOnTop = true` / `Window.title = "x"` / `Screen.alwaysOnTop = …`
        ExprKind::Assign { target, value, .. } => {
            if let ExprKind::Member { base, field, .. } = &target.kind {
                if matches!(&base.kind, ExprKind::Ident(n) if n == "App" || n == "Window" || n == "Screen")
                {
                    dispatch_host_assign(field, value);
                }
            }
        }
        ExprKind::Block(b) => apply_host_block(b),
        _ => {}
    }
}

fn lit_i32(e: &Expr) -> Option<i32> {
    match &e.kind {
        ExprKind::Literal(Literal::Int(i)) => Some(*i as i32),
        ExprKind::Literal(Literal::Float(f)) => Some(*f as i32),
        _ => None,
    }
}
fn lit_bool(e: &Expr) -> Option<bool> {
    match &e.kind {
        ExprKind::Literal(Literal::Bool(b)) => Some(*b),
        _ => None,
    }
}
fn set_window_title(e: &Expr) {
    let t = render_text_expr_env(e, &Env::default());
    if let Ok(c) = std::ffi::CString::new(t) {
        unsafe { mocida::sys::UIApp_SetTitleG(c.as_ptr()) };
    }
}

fn dispatch_host_call(field: &str, args: &[Expr]) {
    match field {
        "setTitle" => {
            if let Some(a) = args.first() {
                set_window_title(a);
            }
        }
        "setMaxFps" | "setTargetFps" => {
            if let Some(n) = args.first().and_then(lit_i32) {
                unsafe { mocida::sys::UIApp_SetMaxFpsG(n) };
            }
        }
        "setResizePolicy" => {
            if let Some(policy) = args.first().and_then(lit_i32) {
                let lock = args.get(1).and_then(lit_bool).unwrap_or(false);
                unsafe { mocida::sys::UIApp_SetResizePolicyG(policy, lock as i32) };
            }
        }
        "setSceneRayTracing" => {
            if let Some(enabled) = args.first().and_then(lit_bool) {
                unsafe { mocida::sys::UIGpuMesh_SetRayTracing(i32::from(enabled)) };
            }
        }
        "setSceneFsr" => {
            if let Some(mode) = args.first().and_then(lit_i32) {
                unsafe { mocida::sys::UIGpuMesh_SetFsrMode(mode) };
            }
        }
        "setSize" => {
            if let (Some(w), Some(h)) = (
                args.first().and_then(lit_i32),
                args.get(1).and_then(lit_i32),
            ) {
                unsafe { mocida::sys::UIApp_SetSizeG(w, h) };
            }
        }
        "setAlwaysOnTop" => {
            if let Some(b) = args.first().and_then(lit_bool) {
                unsafe { mocida::sys::UIApp_SetAlwaysOnTop(b as i32) };
            }
        }
        // Custom title-bar window controls (no args). `App.minimize()`,
        // `App.maximize()` (toggle maximize/restore), `App.close()`/`quit()`.
        "minimize" => unsafe { mocida::sys::UIApp_MinimizeG() },
        "maximize" | "toggleMaximize" | "restore" => unsafe {
            mocida::sys::UIApp_ToggleMaximizeG()
        },
        "close" | "quit" => unsafe { mocida::sys::UIApp_CloseG() },
        "openUrl" | "openURL" | "open" => {
            if let Some(a) = args.first() {
                let url = literal_display(a).unwrap_or_else(|| render_text_expr_env(a, &Env::default()));
                if !url.is_empty() {
                    mocida::app::open_url(&url);
                }
            }
        }
        _ => {}
    }
}

fn dispatch_host_assign(field: &str, value: &Expr) {
    match field {
        "alwaysOnTop" => unsafe {
            mocida::sys::UIApp_SetAlwaysOnTop(lit_bool(value).unwrap_or(false) as i32)
        },
        "title" => set_window_title(value),
        "maxFps" => {
            if let Some(n) = lit_i32(value) {
                unsafe { mocida::sys::UIApp_SetMaxFpsG(n) };
            }
        }
        _ => {}
    }
}

/// If `callee` is one of the built-in log helpers (`level`/`msg`), its name.
fn helper_call_name(callee: &Expr) -> Option<&str> {
    if let ExprKind::Ident(n) = &callee.kind {
        if n == "level" || n == "msg" {
            return Some(n);
        }
    }
    None
}

/// Evaluate `level(line)` / `msg(line)` — split the (resolved) argument on its
/// first `:`. `level` → the part before (trimmed), `msg` → the part after
/// (trimmed); with no `:`, `level` is empty and `msg` is the whole string.
fn eval_helper_call(name: &str, args: &[Expr], env: &Env) -> String {
    let arg = args
        .first()
        .map(|a| render_text_expr_env(a, env))
        .unwrap_or_default();
    match name {
        "level" => arg
            .split_once(':')
            .map(|(l, _)| l.trim().to_string())
            .unwrap_or_default(),
        "msg" => arg
            .split_once(':')
            .map(|(_, r)| r.trim().to_string())
            .unwrap_or(arg),
        _ => String::new(),
    }
}

/// Names an expression reads (idents), so the runtime knows which signals a
/// text/label depends on. Walks the `format(tmpl, args...)` shape Mikasa lowers
/// interpolation to, plus bare idents.
fn names_read(e: &Expr) -> Vec<String> {
    let mut out = Vec::new();
    collect_idents(e, &mut out);
    out
}

fn collect_idents(e: &Expr, out: &mut Vec<String>) {
    match &text_value(e).kind {
        ExprKind::Unary { expr, .. } => collect_idents(expr, out),
        ExprKind::Ident(n) => {
            if !out.contains(n) {
                out.push(n.clone());
            }
        }
        ExprKind::Literal(Literal::Str(t)) => {
            for p in &t.parts {
                if let StrPart::Expr(ex) = p {
                    collect_idents(ex, out);
                }
            }
        }
        ExprKind::Call { callee, args, .. } => {
            // Skip the `format` callee itself; collect from args.
            if !is_format_call(callee) && !is_show_call(callee) {
                collect_idents(callee, out);
            }
            for a in args {
                collect_idents(a, out);
            }
        }
        ExprKind::Binary { lhs, rhs, .. } => {
            collect_idents(lhs, out);
            collect_idents(rhs, out);
        }
        ExprKind::If { cond, then, els } => {
            collect_idents(cond, out);
            collect_idents(then, out);
            if let Some(e) = els {
                collect_idents(e, out);
            }
        }
        ExprKind::Ternary { cond, then, els } => {
            collect_idents(cond, out);
            collect_idents(then, out);
            collect_idents(els, out);
        }
        ExprKind::Block(b) => {
            if let Some(t) = &b.tail {
                collect_idents(t, out);
            }
        }
        _ => {}
    }
}

fn resolve_name(name: &str, env: &Env) -> String {
    env.get(name)
        .map(str::to_string)
        .unwrap_or_else(|| format!("{{{name}}}"))
}

fn is_show_call(callee: &Expr) -> bool {
    matches!(&callee.kind, ExprKind::Ident(n) if n == "__mika_show")
}

fn is_format_call(callee: &Expr) -> bool {
    matches!(&callee.kind, ExprKind::Ident(n) if n == "format" || n == "format!")
}

fn render_format_call(args: &[Expr], env: &Env, dynamic: fn(&Expr, &Env) -> String) -> String {
    let Some((template, rest)) = args.split_first() else {
        return String::new();
    };
    let tmpl = match &template.kind {
        ExprKind::Literal(Literal::Str(t)) => render_template_raw(t),
        _ => return String::new(),
    };
    let mut fills = rest.iter().map(|a| render_display_expr(a, env, dynamic));
    let mut out = String::with_capacity(tmpl.len());
    let mut chars = tmpl.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '{' && chars.peek() == Some(&'}') {
            chars.next();
            out.push_str(&fills.next().unwrap_or_else(|| "{...}".to_string()));
        } else {
            out.push(c);
        }
    }
    out
}

fn render_template_raw(t: &StrTemplate) -> String {
    t.parts
        .iter()
        .map(|p| match p {
            StrPart::Lit(s) => s.clone(),
            StrPart::Expr(_) => "{}".to_string(),
        })
        .collect()
}

fn render_template(t: &StrTemplate, env: &Env) -> String {
    let mut out = String::new();
    for part in &t.parts {
        match part {
            StrPart::Lit(s) => out.push_str(s),
            StrPart::Expr(e) => match &e.kind {
                ExprKind::Ident(n) => out.push_str(&resolve_name(n, env)),
                _ => out.push_str("{...}"),
            },
        }
    }
    out
}

fn literal_display(e: &Expr) -> Option<String> {
    match &e.kind {
        ExprKind::Literal(Literal::Str(t)) => Some(render_template_raw(t).replace("{}", "")),
        ExprKind::Literal(Literal::Int(i)) => Some(i.to_string()),
        ExprKind::Literal(Literal::Float(f)) => Some(f.to_string()),
        ExprKind::Literal(Literal::Bool(b)) => Some(b.to_string()),
        _ => None,
    }
}

/// The display value of a binding initializer — the literal, or the value inside
/// `signal(...)` — so `mut phase = signal("config")` records `phase = "config"`.
fn binding_display(e: &Expr, env: &Env) -> Option<String> {
    if let ExprKind::Call { callee, args, .. } = &e.kind {
        if matches!(&callee.kind, ExprKind::Ident(n) if n == "signal") {
            let arg = args.first()?;
            return literal_display(arg).or_else(|| match &arg.kind {
                ExprKind::Ident(n) => env.get(n).map(str::to_string),
                _ => None,
            });
        }
    }
    literal_display(e)
}

/// Evaluate an `if` condition against current binding/signal values. Handles
/// `&&` / `||`, `==` / `!=`, `!atom`, `true`/`false`, and a bare name (truthy
/// when its value isn't empty / `false` / `0`). Unparseable conditions default
/// to `true` so content isn't hidden. This is the build-time subset; full
/// reactive re-evaluation awaits the evaluator.
fn eval_condition(ctx: &Ctx, raw: &str) -> bool {
    eval_condition_env(raw, &ctx.condition_env(raw))
}

/// Pure condition evaluator against a resolved string env (signal values folded
/// in). Used both for the build-time render (env = live snapshot) and for the
/// structural-change subscriptions, which re-eval against fresh raw-ptr reads to
/// decide whether a branch actually flipped.
fn eval_condition_env(raw: &str, env: &Env) -> bool {
    eval_condition_with(raw, env, &host_operand)
}

// Standalone hosts supply their own window metrics. Keeping platform lookups
// outside this evaluator lets SDL-free binaries link the shared grammar.
fn eval_condition_with(raw: &str, env: &Env, host: &impl Fn(&str) -> Option<String>) -> bool {
    let s = strip_parens(raw.trim());
    if s.is_empty() {
        return true;
    }
    if let Some(parts) = split_top(s, "||") {
        return parts.iter().any(|p| eval_condition_with(p, env, host));
    }
    if let Some(parts) = split_top(s, "&&") {
        return parts.iter().all(|p| eval_condition_with(p, env, host));
    }
    for (op, want_eq) in [("==", true), ("!=", false)] {
        if let Some(i) = find_top(s, op) {
            let l = resolve_operand_with(s[..i].trim(), env, host);
            let r = resolve_operand_with(s[i + op.len()..].trim(), env, host);
            return if want_eq { l == r } else { l != r };
        }
    }
    // Numeric comparisons (`count > 10`, `n <= max`). `>=`/`<=` are checked
    // before `>`/`<` so the two-char ops aren't split mid-operator. Non-numeric
    // operands fall through (treated as not-matching).
    for op in [">=", "<=", ">", "<"] {
        if let Some(i) = find_top(s, op) {
            let l = resolve_operand_with(s[..i].trim(), env, host);
            let r = resolve_operand_with(s[i + op.len()..].trim(), env, host);
            if let (Ok(a), Ok(b)) = (l.parse::<f64>(), r.parse::<f64>()) {
                return match op {
                    ">=" => a >= b,
                    "<=" => a <= b,
                    ">" => a > b,
                    _ => a < b,
                };
            }
        }
    }
    if let Some(rest) = s.strip_prefix('!') {
        return !eval_condition_with(rest.trim(), env, host);
    }
    match s {
        "true" => true,
        "false" => false,
        _ => {
            let v = resolve_operand_with(s, env, host);
            !(v.is_empty() || v == "false" || v == "0")
        }
    }
}

/// Resolve one operand to its current value string against `env`: a quoted
/// string → its contents; a number/bool literal → itself; an identifier → its
/// env value (the live snapshot already folds in signal values).
fn resolve_operand_with(s: &str, env: &Env, host: &impl Fn(&str) -> Option<String>) -> String {
    let s = s.trim();
    if s.len() >= 2 && s.starts_with('"') && s.ends_with('"') {
        return s[1..s.len() - 1].to_string();
    }
    // The parser space-joins condition tokens: `Window . width`, `1 . 5`, `- 1`.
    let joined;
    let s = if s.contains(" . ") || s.starts_with("- ") {
        joined = s.replace(" . ", ".").replacen("- ", "-", usize::from(s.starts_with("- ")));
        joined.as_str()
    } else {
        s
    };
    // Bool literals normalize to 0/1 so `is_admin == false` matches a bool
    // signal — which rides an INT signal (false=0, true=1), and so resolves to
    // "0"/"1", not "false"/"true". Without this, "0" == "false" is never true.
    if s == "false" {
        return "0".to_string();
    }
    if s == "true" {
        return "1".to_string();
    }
    if s.parse::<f64>().is_ok() {
        return s.to_string();
    }
    host(s).or_else(|| env.get(s).map(str::to_string)).unwrap_or_default()
}

fn host_operand(s: &str) -> Option<String> {
    // `Platform.isMobile`, `Platform.os` (the system, or the one simulated).
    if let Some(field) = s.strip_prefix("Platform.") {
        if let Some(v) = crate::platform::member(field) {
            return Some(v);
        }
    }
    // `Window.width` / `Window.height` / `Screen.*` in raw `if` conditions
    // (`if Window.height > Window.width`) — same live metrics as numeric props.
    if let Some((ns, field)) = s.split_once('.') {
        if matches!(ns, "Window" | "Screen") {
            if let Some(n) = screen_metric(ns, field) {
                return Some(n.to_string());
            }
        }
    }
    None
}

/// Resolve one operand to its current value string: a quoted string → its
/// contents; a number/bool literal → itself; an identifier → its live int-signal
/// value, else its recorded binding value.
#[allow(dead_code)]
fn resolve_operand(ctx: &Ctx, s: &str) -> String {
    let s = s.trim();
    if s.len() >= 2 && s.starts_with('"') && s.ends_with('"') {
        return s[1..s.len() - 1].to_string();
    }
    if s == "true" || s == "false" || s.parse::<f64>().is_ok() {
        return s.to_string();
    }
    if let Some(sig) = ctx.signal(s) {
        return sig.borrow().get().to_string();
    }
    // A live STRING signal (e.g. `phase == "config"`) — read its current value,
    // not the stale binding default recorded in `env`.
    if let Some(sig) = ctx.string_signal(s) {
        return sig.borrow().get();
    }
    ctx.env.get(s).map(str::to_string).unwrap_or_default()
}

/// Strip one layer of wrapping `( ... )` if it spans the whole string.
fn strip_parens(s: &str) -> &str {
    let s = s.trim();
    if s.starts_with('(') && s.ends_with(')') && find_top(&s[1..s.len() - 1], ")").is_none() {
        return s[1..s.len() - 1].trim();
    }
    s
}

/// Index of `op` at the top level (outside quotes/parens), or `None`.
fn find_top(s: &str, op: &str) -> Option<usize> {
    let bytes = s.as_bytes();
    let mut depth = 0i32;
    let mut in_str = false;
    let mut i = 0;
    while i < bytes.len() {
        let c = bytes[i] as char;
        if in_str {
            if c == '"' {
                in_str = false;
            }
        } else if c == '"' {
            in_str = true;
        } else if c == '(' || c == '[' {
            depth += 1;
        } else if c == ')' || c == ']' {
            depth -= 1;
        } else if depth == 0 && s[i..].starts_with(op) {
            return Some(i);
        }
        i += 1;
    }
    None
}

/// Split `s` on every top-level occurrence of `op`; `None` if `op` is absent.
fn split_top<'a>(s: &'a str, op: &str) -> Option<Vec<&'a str>> {
    if find_top(s, op).is_none() {
        return None;
    }
    let mut parts = Vec::new();
    let mut rest = s;
    while let Some(i) = find_top(rest, op) {
        parts.push(rest[..i].trim());
        rest = &rest[i + op.len()..];
    }
    parts.push(rest.trim());
    Some(parts)
}

/// Initial integer value of a `signal(...)` binding, resolving a param-ident
/// initializer through the env (`signal(start)` where `start = 0`).
fn signal_init_int(e: &Expr, env: &Env) -> Option<i32> {
    let ExprKind::Call { callee, args, .. } = &e.kind else {
        return None;
    };
    if !matches!(&callee.kind, ExprKind::Ident(n) if n == "signal") {
        return None;
    }
    match &args.first()?.kind {
        ExprKind::Literal(Literal::Int(i)) => Some(*i as i32),
        // Bool signals (`signal(false)`) ride on the int channel as 0/1, so
        // `enabled: has_cargo` and `ok: is_admin` work and a host can seed them.
        ExprKind::Literal(Literal::Bool(b)) => Some(*b as i32),
        ExprKind::Ident(n) => env.get(n).and_then(|v| match v {
            "true" => Some(1),
            "false" => Some(0),
            _ => v.parse::<i32>().ok(),
        }),
        _ => None,
    }
}

/// True when the binding is a list signal: `signal([])` (an array initializer).
fn signal_init_is_list(e: &Expr) -> bool {
    if let ExprKind::Call { callee, args, .. } = &e.kind {
        if matches!(&callee.kind, ExprKind::Ident(n) if n == "signal") {
            return matches!(args.first().map(|a| &a.kind), Some(ExprKind::Array(_)));
        }
    }
    false
}

/// Initial string value of a `signal("...")` binding (or `signal(param)` whose
/// param resolves to a string). `None` when it isn't a string signal.
fn signal_init_str(e: &Expr, env: &Env) -> Option<String> {
    let ExprKind::Call { callee, args, .. } = &e.kind else {
        return None;
    };
    if !matches!(&callee.kind, ExprKind::Ident(n) if n == "signal") {
        return None;
    }
    match &args.first()?.kind {
        ExprKind::Literal(Literal::Str(t)) => Some(render_template_raw(t).replace("{}", "")),
        ExprKind::Ident(n) => env.get(n).map(str::to_string),
        _ => None,
    }
}

/// Read a string signal's current value through its raw `*mut UISignal` — the
/// re-entrancy-safe path used inside subscriptions (see `build_text`), mirroring
/// the `UISignal_GetInt` int path.
unsafe fn str_from_signal(ptr: *mut mocida::sys::UISignal) -> String {
    let p = unsafe { mocida::sys::UISignal_GetString(ptr) };
    if p.is_null() {
        String::new()
    } else {
        unsafe { std::ffi::CStr::from_ptr(p) }
            .to_string_lossy()
            .into_owned()
    }
}

// These tests instantiate legacy SDL widgets, absent from the standalone archive.
#[cfg(all(test, not(feature = "standalone-tests")))]
mod tests {
    use super::*;

    #[test]
    fn handler_cache_shares_code_only_while_live() {
        let block = parsed_handler("count += 1");
        let weak = Rc::downgrade(&block);
        assert!(Rc::ptr_eq(&block, &parsed_handler("count += 1")));
        assert!(!Rc::ptr_eq(&block, &parsed_handler("count += 2")));
        drop(block);
        assert!(weak.upgrade().is_none());
    }

    #[test]
    fn sparse_snapshot_sees_unary_operands_and_skips_unrelated_state() {
        let registry = Registry::new();
        let mut ctx = Ctx::new(&registry);
        ctx.env.vars.insert("count".into(), "7".into());
        ctx.env.vars.insert("unrelated".into(), "large".into());
        let v = view0("view V() { Text(-count) }");
        let Node::Element(text) = &v.body[0] else {
            panic!("Text")
        };
        let env = ctx.expression_env(text.positional.as_ref().unwrap());
        assert_eq!(env.get("count"), Some("7"));
        assert!(env.get("unrelated").is_none());
    }

    #[test]
    fn if_condition_evaluation() {
        let reg = Registry::new();
        let mut ctx = Ctx::new(&reg);
        ctx.env.vars.insert("phase".into(), "config".into());
        ctx.env.vars.insert("source_dir".into(), "".into());
        assert!(eval_condition(&ctx, "phase == \"config\""));
        assert!(!eval_condition(&ctx, "phase == \"prereqs\""));
        assert!(eval_condition(&ctx, "phase != \"prereqs\""));
        assert!(!eval_condition(&ctx, "source_dir != \"\""));
        assert!(eval_condition(
            &ctx,
            "phase == \"config\" && source_dir == \"\""
        ));
        assert!(eval_condition(
            &ctx,
            "phase == \"x\" || phase == \"config\""
        ));
        assert!(eval_condition(&ctx, "true"));
        assert!(!eval_condition(&ctx, "false"));
    }

    #[test]
    fn string_binding_recorded_for_conditions() {
        // `mut phase = signal("config")` must make `phase` readable as "config".
        let v = view0("view M() { mut phase = signal(\"config\")\n Text(\"x\") }");
        let reg = Registry::new();
        let mut ctx = Ctx::new(&reg);
        ctx.env = Env::from_view(&v);
        ctx.declare_signals(&v.body);
        assert_eq!(ctx.env.get("phase"), Some("config"));
        assert!(eval_condition(&ctx, "phase == \"config\""));
    }

    fn view0(src: &str) -> View {
        let doc = mui_syntax::parse(src);
        assert!(doc.errors.is_empty(), "parse errors: {:?}", doc.errors);
        doc.views.into_iter().next().expect("a view")
    }

    #[test]
    fn handler_action_increments_signal() {
        // The reactive core: a `+`/`-` handler maps to an int update.
        use mui_syntax::ast::HandlerAction;
        let inc = HandlerAction::AddAssign {
            name: "count".into(),
            delta: 1,
        };
        assert_eq!(inc.apply(0), 1);
        let dec = HandlerAction::AddAssign {
            name: "count".into(),
            delta: -1,
        };
        assert_eq!(dec.apply(5), 4);
        let set = HandlerAction::SetInt {
            name: "count".into(),
            value: 42,
        };
        assert_eq!(set.apply(7), 42);
    }

    #[test]
    fn names_read_finds_signal_in_interpolation() {
        let v = view0("view V() { Text(\"Count: ${count}\") }");
        let Node::Element(text) = &v.body[0] else {
            panic!("Text");
        };
        let reads = names_read(text.positional.as_ref().unwrap());
        assert!(reads.contains(&"count".to_string()), "reads: {reads:?}");
        // `format` itself is not a read.
        assert!(!reads.contains(&"format".to_string()));
    }

    #[test]
    fn formatted_and_interpolated_controls_track_just_their_value() {
        for source in [
            r#"view V() { Text(format("Light: {}%", light)) }"#,
            r#"view V() { Text("Light: ${light}%") }"#,
        ] {
            let view = view0(source);
            let Node::Element(label) = &view.body[0] else {
                panic!("Text");
            };
            let expr = label.positional.as_ref().unwrap();
            let mut env = Env::from_view(&view);
            env.vars.insert("light".into(), "24".into());
            assert_eq!(render_text_expr_env(expr, &env), "Light: 24%");
            assert_eq!(names_read(expr), ["light"]);
        }
    }

    #[test]
    fn signal_init_resolves_param_default() {
        let v = view0("view C(start: int = 7) {\n  mut count = signal(start)\n}");
        let env = Env::from_view(&v);
        let Node::Let { value: Some(e), .. } = &v.body[0] else {
            panic!("Let");
        };
        assert_eq!(signal_init_int(e, &env), Some(7));
    }

    #[test]
    fn unbound_interpolation_shows_placeholder() {
        let v = view0("view V() { Text(\"Hi, ${name}!\") }");
        let registry = Registry::new();
        let ctx = Ctx::new(&registry);
        let Node::Element(text) = &v.body[0] else {
            panic!("Text");
        };
        let label = render_text_expr(text.positional.as_ref().unwrap(), &ctx);
        assert_eq!(label, "Hi, {name}!");
    }

    /// The full click → recompute pipeline, in pure logic (no live mocida
    /// `Signal`, which needs an initialized App + window — exercised by the
    /// `mui-dev` run, not unit tests). This drives the exact code the runtime
    /// uses: parse the Button's `onClick` action, apply it to a value, then
    /// re-render the Text's `${count}` label against the new value.
    #[test]
    fn click_action_recomputes_label() {
        let v = view0(
            "view C(start: int = 0) {\n  mut count = signal(start)\n  Stack {\n    Text(\"Count: ${count}\")\n    Button(\"+\", onClick: { count = count + 1 })\n  }\n}",
        );
        let env = Env::from_view(&v);

        let Some(Node::Element(stack)) = v.body.iter().find(|n| matches!(n, Node::Element(_)))
        else {
            panic!("Stack");
        };
        let text = stack
            .children
            .iter()
            .find_map(|n| match n {
                Node::Element(e) if e.name == "Text" => Some(e),
                _ => None,
            })
            .expect("Text");
        let button = stack
            .children
            .iter()
            .find_map(|n| match n {
                Node::Element(e) if e.name == "Button" => Some(e),
                _ => None,
            })
            .expect("Button");
        let tmpl = text.positional.as_ref().expect("positional");

        assert_eq!(names_read(tmpl), ["count"]);

        // Helper: render the label for a given count value.
        let render_at = |count: i32| {
            let mut live = env.clone();
            live.vars.insert("count".into(), count.to_string());
            render_text_expr_env(tmpl, &live)
        };

        // The `+` button's action, applied like clicks (pure i32 logic).
        let PropValue::Handler(h) = &button
            .props
            .iter()
            .find(|p| p.name == "onClick")
            .unwrap()
            .value
        else {
            panic!("onClick handler");
        };
        let action = h.action().expect("onClick action");
        assert_eq!(action.name(), "count");
        let mut count = 0; // signal(start), start default 0
        assert_eq!(render_at(count), "Count: 0");
        count = action.apply(count);
        count = action.apply(count);
        assert_eq!(count, 2, "two +1 clicks → 2");
        assert_eq!(render_at(count), "Count: 2", "label tracks the value");
    }

    #[test]
    fn conditional_text_renders_chosen_branch() {
        let v = view0("view V() { Text(if true { \"YES\" } else { \"no\" }) }");
        let Node::Element(t) = &v.body[0] else {
            panic!("Text element");
        };
        let pos = t.positional.as_ref().expect("positional");
        let s = render_text_expr_env(pos, &Env::default());
        assert_eq!(
            s, "YES",
            "conditional text; positional kind = {:?}",
            pos.kind
        );
    }

    #[test]
    fn str_actions_parse_set_copy_and_twoway() {
        // `onClick: { scope = "local"; install_dir = default_loc }`
        let v = view0(
            "view V() { Button(\"x\", onClick: { scope = \"local\"; install_dir = default_loc }) }",
        );
        let Node::Element(b) = &v.body[0] else {
            panic!("Button");
        };
        let PropValue::Handler(h) = &b.props.iter().find(|p| p.name == "onClick").unwrap().value
        else {
            panic!("handler");
        };
        let acts = parse_str_actions(h);
        assert!(
            matches!(acts.first(), Some(StrAction::SetLit { name, value }) if name == "scope" && value == "local")
        );
        assert!(
            matches!(acts.get(1), Some(StrAction::SetFrom { name, from }) if name == "install_dir" && from == "default_loc")
        );

        // `onChange: { |v| source_dir = v }` — the two-way form.
        let v2 = view0("view V() { Input(onChange: { |v| source_dir = v }) }");
        let Node::Element(inp) = &v2.body[0] else {
            panic!("Input");
        };
        let PropValue::Handler(h2) = &inp
            .props
            .iter()
            .find(|p| p.name == "onChange")
            .unwrap()
            .value
        else {
            panic!("handler");
        };
        assert!(
            matches!(parse_str_actions(h2).as_slice(), [StrAction::TwoWay { name }] if name == "source_dir")
        );
    }

    #[test]
    fn bool_expr_eq_resolves_against_env() {
        let mut env = Env::default();
        env.vars.insert("scope".into(), "local".into());
        let cond = |src: &str| {
            let v = view0(&format!("view V() {{ RadioButton(selected: {src}) }}"));
            let Node::Element(r) = &v.body[0] else {
                panic!()
            };
            let PropValue::Expr(e) = &r.props.iter().find(|p| p.name == "selected").unwrap().value
            else {
                panic!()
            };
            eval_bool_expr_env(e, &env)
        };
        assert_eq!(cond("scope == \"local\""), Some(true));
        assert_eq!(cond("scope == \"global\""), Some(false));
    }

    #[test]
    fn component_call_binds_args_to_params() {
        // `Card(title: "Revenue", subtitle: "$12k")` — the call's args bind to
        // the component's params; positional binds to the first param.
        let v = view0("view D() { Card(title: \"Revenue\", subtitle: \"$12k\") }");
        let Node::Element(card) = &v.body[0] else {
            panic!("Card element");
        };
        let outer = Env::default();
        // Named props resolve by name.
        assert_eq!(
            call_arg_string(card, "title", 0, &outer).as_deref(),
            Some("Revenue")
        );
        assert_eq!(
            call_arg_string(card, "subtitle", 1, &outer).as_deref(),
            Some("$12k")
        );

        // Positional binds to the first param when no named prop matches.
        let v2 = view0("view D() { Card(\"Inline\") }");
        let Node::Element(card2) = &v2.body[0] else {
            panic!("Card element");
        };
        assert_eq!(
            call_arg_string(card2, "label", 0, &outer).as_deref(),
            Some("Inline")
        );
        // A param with no matching arg → None (caller falls back to default).
        assert_eq!(call_arg_string(card2, "other", 1, &outer), None);
    }

    /// The `onKeyInput` handler from keyboard.mui: an if/else-if chain followed
    /// by a trailing `println!(…)`. Regression guard for two bugs:
    ///   1. The trailing print (last expr, no `;`) lands in `block.tail`, which
    ///      the old closure dropped (it iterated only `block.stmts`).
    ///   2. `println!` was an unhandled call → silent no-op; now it formats.
    #[test]
    fn key_handler_tail_println_formats() {
        let raw = "if event.key == \"Up\" { score += 1 } \
                   else if event.key == \"R\" { score = 0 }\n\
                   println!(\"Key pressed: {}\", event.key)";
        let (block, _) = mikasa_syntax::expr::parse_stmts(raw);

        // The if-chain is a statement; the println is the (dropped-by-old-code)
        // tail.
        assert!(!block.stmts.is_empty(), "if-chain should be a stmt");
        let tail = block.tail.as_ref().expect("println should be the tail");

        // It parses as a plain Call to `println` (the `!` is consumed).
        let ExprKind::Call { callee, args, .. } = &tail.kind else {
            panic!("tail should be a Call, got {:?}", tail.kind);
        };
        assert!(matches!(&callee.kind, ExprKind::Ident(n) if n == "println"));

        // `{}` is filled from `event.key`, which resolves to the pressed key.
        let ints = HashMap::new();
        let strs = HashMap::new();
        let locals = HashMap::new();
        let kc = KeyEvalCtx {
            param: "event",
            key: "R",
            mods: 0,
            ints: &ints,
            strs: &strs,
            locals: &locals,
        };
        assert_eq!(key_format_args(args, &kc), "Key pressed: R");

        // Named + escaped placeholders, plus a different key.
        let kc2 = KeyEvalCtx { key: "Space", ..kc };
        let raw2 = "println!(\"a {{}} {} b\", event.key)";
        let (b2, _) = mikasa_syntax::expr::parse_stmts(raw2);
        let ExprKind::Call { args: a2, .. } = &b2.tail.as_ref().unwrap().kind else {
            panic!("call");
        };
        assert_eq!(key_format_args(a2, &kc2), "a {} Space b");
    }

    #[test]
    fn block_handler_reads_captured_row_value() {
        let selected = Rc::new(RefCell::new(Signal::new(String::new()).unwrap()));
        let ints = HashMap::new();
        let strs = HashMap::from([("selected_file".to_owned(), selected.clone())]);
        let locals = HashMap::from([("row".to_owned(), "scripts/main.mika".to_owned())]);
        let kc = KeyEvalCtx {
            param: "_",
            key: "",
            mods: 0,
            ints: &ints,
            strs: &strs,
            locals: &locals,
        };
        let (block, _) = mikasa_syntax::expr::parse_stmts("selected_file = row");
        run_key_block(&block, &kc);
        assert_eq!(selected.borrow().get(), "scripts/main.mika");
    }

    /// `score = 0` in a handler parses as a `Stmt::Let` (Mikasa has no `let`
    /// keyword, so a bare `name = expr` is a binding), while `score += 1` parses
    /// as an `Assign` expression. run_key_stmt now handles BOTH — this guards the
    /// parse shapes the fix relies on (the `=`-does-nothing regression).
    #[test]
    fn plain_assign_parses_as_let_compound_as_assign() {
        use mikasa_syntax::expr::{AssignOp, Stmt};

        // `score = 0`: a bare binding (Stmt::Let), kept in `stmts`.
        let (set, _) = mikasa_syntax::expr::parse_stmts("score = 0");
        match set.stmts.first() {
            Some(Stmt::Let { name, value, .. }) => {
                assert_eq!(name, "score");
                assert!(value.is_some(), "the `= 0` value must be captured");
            }
            other => panic!("`score = 0` should be Stmt::Let, got {other:?}"),
        }

        // `score += 1`: an Assign(Add) expression (a trailing value → tail).
        let (add, _) = mikasa_syntax::expr::parse_stmts("score += 1");
        let e = add
            .tail
            .as_deref()
            .or_else(|| match add.stmts.first() {
                Some(Stmt::Expr(e)) => Some(e),
                _ => None,
            })
            .expect("an expression");
        assert!(
            matches!(
                &e.kind,
                ExprKind::Assign {
                    op: AssignOp::Add,
                    ..
                }
            ),
            "`score += 1` should be Assign(Add), got {:?}",
            e.kind
        );
    }
}
