//! Mikasa managed AOT compiler and runtime with MocidaUI linked in. Programs built by it
//! use `@uikit`'s `UiHost` and `HostGlass` without a separate renderer library.
//!
//! The renderer runs on its own thread. Inside each tick it hands its signal bridge to the
//! caller and waits until the caller asks for the next tick, so only one side touches the
//! signals at a time.

#[cfg(windows)]
mod host {
    use mikasa_managed::rt::{ui_glass, UiHostTable};
    use mui_runtime::native::{self, desktop_glass, Options, Outcome, SignalBridge};
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicIsize, AtomicU32, Ordering::SeqCst};
    use std::sync::{Condvar, Mutex};

    enum Phase {
        Idle,
        Running,
        Tick(usize),
        Closed,
    }

    struct Shared {
        phase: Phase,
        error: String,
        job: Option<(usize, i64)>,
        done: Option<i64>,
    }

    static SHARED: Mutex<Shared> = Mutex::new(Shared {
        phase: Phase::Idle,
        error: String::new(),
        job: None,
        done: None,
    });
    static CHANGED: Condvar = Condvar::new();

    fn shared() -> std::sync::MutexGuard<'static, Shared> {
        SHARED.lock().unwrap_or_else(|e| e.into_inner())
    }

    unsafe fn text<'a>(ptr: *const u8, len: usize) -> &'a str {
        if len == 0 || ptr.is_null() {
            return "";
        }
        std::str::from_utf8(std::slice::from_raw_parts(ptr, len)).unwrap_or("")
    }

    fn render(path: PathBuf, hidden: bool) -> Result<(), String> {
        let source = std::fs::read_to_string(&path).map_err(|e| e.to_string())?;
        mui_runtime::validate_source(&source)?;
        let doc = mui_syntax::parse(&source);
        let entry = mui_runtime::entry_view(&doc).ok_or("missing entry view")?;
        let cfg = mui_runtime::window_config(&doc, &entry.name);
        let mut tick = |bridge: &mut SignalBridge<'_>| {
            let mut s = shared();
            s.phase = Phase::Tick(bridge as *mut SignalBridge<'_> as usize);
            CHANGED.notify_all();
            while matches!(s.phase, Phase::Tick(_)) {
                if let Some((at, value)) = s.job.take() {
                    drop(s);
                    let call: extern "system" fn(i64) -> i64 = unsafe { std::mem::transmute(at) };
                    let out = call(value);
                    s = shared();
                    s.done = Some(out);
                    CHANGED.notify_all();
                    continue;
                }
                s = CHANGED.wait(s).unwrap_or_else(|e| e.into_inner());
            }
        };
        let mut poll = || false;
        let options = Options {
            base_dir: path.parent(),
            seed: None,
            hidden,
            probe: false,
            on_ready: None,
            on_poll: Some(&mut poll),
            on_tick: Some(&mut tick),
        };
        match unsafe { native::try_run_layered(&doc, &cfg, options) }? {
            Outcome::Closed { .. } => Ok(()),
            Outcome::Unsupported(reason) => Err(reason),
            Outcome::Reload(_) => Err("unexpected reload".into()),
        }
    }

    /// Starts the renderer. 0 on success.
    unsafe extern "C" fn start(path: *const u8, len: usize, hidden: i32) -> i32 {
        let path = PathBuf::from(text(path, len));
        {
            let mut s = shared();
            if !matches!(s.phase, Phase::Idle) {
                return -1;
            }
            s.phase = Phase::Running;
        }
        let spawned = std::thread::Builder::new()
            .name("mui-host".into())
            .stack_size(16 << 20)
            .spawn(move || {
                let result = std::panic::catch_unwind(|| render(path, hidden != 0))
                    .unwrap_or_else(|_| Err("the renderer stopped unexpectedly".into()));
                let mut s = shared();
                if let Err(e) = result {
                    s.error = e;
                }
                s.phase = Phase::Closed;
                CHANGED.notify_all();
            });
        if spawned.is_err() {
            shared().phase = Phase::Closed;
            return -1;
        }
        0
    }

    /// Ends the current tick and waits for the next one. 1 while open, 0 once closed.
    extern "C" fn next() -> i32 {
        let mut s = shared();
        if matches!(s.phase, Phase::Tick(_)) {
            s.phase = Phase::Running;
            CHANGED.notify_all();
        }
        loop {
            match s.phase {
                Phase::Tick(_) => return 1,
                Phase::Running => s = CHANGED.wait(s).unwrap_or_else(|e| e.into_inner()),
                Phase::Idle | Phase::Closed => return 0,
            }
        }
    }

    fn with_bridge<T>(fallback: T, f: impl FnOnce(&mut SignalBridge<'_>) -> T) -> T {
        let s = shared();
        match s.phase {
            // The renderer thread is parked until `next`, which only the caller invokes.
            Phase::Tick(ptr) => f(unsafe { &mut *(ptr as *mut SignalBridge<'_>) }),
            _ => fallback,
        }
    }
    unsafe extern "C" fn get_i32(name: *const u8, len: usize) -> i32 {
        let name = text(name, len);
        with_bridge(0, |b| b.get_i32(name))
    }
    unsafe extern "C" fn set_i32(name: *const u8, len: usize, value: i32) {
        let name = text(name, len);
        with_bridge((), |b| b.set_i32(name, value));
    }

    /// The value stays valid until the next change or tick.
    unsafe extern "C" fn get(name: *const u8, len: usize, out_len: *mut usize) -> *const u8 {
        let name = text(name, len);
        let (ptr, size) = with_bridge((std::ptr::null(), 0), |b| match b.get(name) {
            Some(v) => (v.as_ptr(), v.len()),
            None => (std::ptr::null(), 0),
        });
        *out_len = size;
        ptr
    }
    unsafe extern "C" fn set(name: *const u8, len: usize, value: *const u8, value_len: usize) {
        let name = text(name, len);
        let value = text(value, value_len);
        with_bridge((), |b| b.set(name, value));
    }
    extern "C" fn animate() {
        with_bridge((), |b| b.keep_animating());
    }
    unsafe extern "C" fn error(out_len: *mut usize) -> *const u8 {
        let s = shared();
        *out_len = s.error.len();
        s.error.as_ptr()
    }

    /// Runs `at(value)` on the renderer thread during a tick and returns its result.
    extern "C" fn call(at: usize, value: i64) -> i64 {
        let mut s = shared();
        if at == 0 || !matches!(s.phase, Phase::Tick(_)) {
            return -1;
        }
        s.done = None;
        s.job = Some((at, value));
        CHANGED.notify_all();
        loop {
            if let Some(out) = s.done.take() {
                return out;
            }
            s = CHANGED.wait(s).unwrap_or_else(|e| e.into_inner());
        }
    }

    static FOLLOWED: AtomicIsize = AtomicIsize::new(0);
    static MESSAGE: AtomicU32 = AtomicU32::new(0);

    #[link(name = "user32")]
    extern "system" {
        fn PostMessageW(window: isize, message: u32, w: usize, l: isize) -> i32;
    }

    fn changed() {
        let (window, message) = (FOLLOWED.load(SeqCst), MESSAGE.load(SeqCst));
        if window != 0 && message != 0 {
            unsafe { PostMessageW(window, message, 1, 0) };
        }
    }

    fn halves(v: i64) -> (i32, i32) {
        (v as i32, (v >> 32) as i32)
    }

    unsafe fn layer<'a>(at: i64, w: i32, h: i32) -> Option<&'a mut [u32]> {
        (at != 0 && w > 0 && h > 0)
            .then(|| std::slice::from_raw_parts_mut(at as *mut u32, (w * h) as usize))
    }

    unsafe extern "C" fn glass(op: i32, a: i64, b: i64, c: i64, d: i64) -> i64 {
        match op {
            ui_glass::FOLLOW => {
                FOLLOWED.store(a as isize, SeqCst);
                MESSAGE.store(b as u32, SeqCst);
                desktop_glass::follow(a as isize, changed);
                1
            }
            ui_glass::STOP => {
                desktop_glass::stop();
                1
            }
            ui_glass::BEHIND => desktop_glass::behind_is_light().map_or(-1, i64::from),
            ui_glass::AUTO_INK => {
                native::set_auto_ink((a >= 0).then_some(a != 0));
                1
            }
            ui_glass::COMPOSE => {
                let (w, h) = halves(b);
                let (Some(px), Some(mut back)) = (layer(a, w, h), desktop_glass::backdrop()) else {
                    return 0;
                };
                desktop_glass::make_legible(&mut back.pixels, d != 0);
                desktop_glass::paint_composed(
                    px,
                    &back,
                    &desktop_glass::regions(),
                    c as f32 / 1000.0,
                );
                1
            }
            ui_glass::CAPTURE => {
                let ((x, y), (w, h)) = (halves(b), halves(c));
                let (Some(px), Some(back)) =
                    (layer(a, w, h), desktop_glass::capture_rect(x, y, w, h))
                else {
                    return 0;
                };
                if back.pixels.len() != px.len() {
                    return 0;
                }
                px.copy_from_slice(&back.pixels);
                1
            }
            ui_glass::SHAPE => {
                let part = |i: u32| ((d >> (16 * i)) & 0xFFFF) as i32;
                let (w, h) = (part(0), part(1));
                let (Some(px), Some(back)) = (layer(a, w, h), layer(c, w, h)) else {
                    return 0;
                };
                if b == 0 {
                    return 0;
                }
                let field = std::slice::from_raw_parts(b as *const f32, px.len());
                let back = desktop_glass::Backdrop {
                    pixels: back.to_vec(),
                    width: w,
                    height: h,
                    generation: 0,
                };
                // Distances are sampled at pixel centres; neighbours give the slope.
                let sdf = |x: f32, y: f32| {
                    let (fx, fy) = (
                        (x - 0.5).clamp(0.0, (w - 1) as f32),
                        (y - 0.5).clamp(0.0, (h - 1) as f32),
                    );
                    let (x0, y0) = (fx as i32, fy as i32);
                    let (x1, y1) = ((x0 + 1).min(w - 1), (y0 + 1).min(h - 1));
                    let (tx, ty) = (fx - x0 as f32, fy - y0 as f32);
                    let at = |i: i32, j: i32| field[(j * w + i) as usize];
                    let top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
                    let bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
                    top + (bottom - top) * ty
                };
                desktop_glass::paint_shape(
                    px,
                    &back,
                    part(2) as f32 / 100.0,
                    part(3) as f32 / 100.0,
                    sdf,
                );
                1
            }
            _ => -1,
        }
    }

    pub fn main() {
        mikasa_managed::rt::register_ui_host(UiHostTable {
            start,
            next,
            get_i32,
            set_i32,
            get,
            set,
            animate,
            error,
            call,
            glass,
        });
        match mikasa_managed::cli() {
            Ok(status) => std::process::exit(status),
            Err(e) => {
                eprintln!("{e}");
                std::process::exit(1);
            }
        }
    }
}

#[cfg(windows)]
fn main() {
    host::main();
}

#[cfg(not(windows))]
fn main() {
    eprintln!("mui-managed requires Windows x64");
    std::process::exit(1);
}
