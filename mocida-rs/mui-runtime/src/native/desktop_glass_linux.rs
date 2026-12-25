//! Linux desktop glass. X11 reads the windows under the see-through window.
//! Wayland asks the compositor, through xdg-desktop-portal and PipeWire, for the
//! monitor, and keeps the picture that was behind the glass window.
use super::{Backdrop, GENERATION};
use mocida::sys as ffi;
use std::sync::atomic::{AtomicBool, Ordering};

#[path = "desktop_glass_x11.rs"]
mod x11;

static WAYLAND: AtomicBool = AtomicBool::new(false);
static RUNNING: AtomicBool = AtomicBool::new(false);

fn wayland_session() -> bool {
    let wayland = std::env::var_os("WAYLAND_DISPLAY").is_some_and(|v| !v.is_empty());
    let x11 = std::env::var("GDK_BACKEND").is_ok_and(|v| v == "x11");
    wayland && !x11
}

fn notify_slot() -> &'static std::sync::Mutex<Option<fn()>> {
    static NOTIFY: std::sync::Mutex<Option<fn()>> = std::sync::Mutex::new(None);
    &NOTIFY
}

extern "C" fn wayland_changed() {
    if let Some(f) = notify_slot().lock().ok().and_then(|n| *n) {
        f();
    }
}

fn publish_window() {
    let mut frame = ffi::UINativeRect { x: 0, y: 0, width: 0, height: 0 };
    if unsafe { ffi::UINative_WindowFrame(&mut frame) } == 0 {
        return;
    }
    let scale = unsafe { ffi::UINative_ContentScalePercent() }.max(100) as i32 / 100;
    unsafe {
        ffi::UINative_DesktopSetWindow(frame.x * scale, frame.y * scale, frame.width * scale, frame.height * scale);
    }
}

/// Starts following the desktop behind the window. On Wayland the X11 id is 0,
/// and the capture still runs.
pub fn follow(window: isize, on_change: fn()) {
    if let Ok(mut slot) = notify_slot().lock() {
        *slot = Some(on_change);
    }
    if wayland_session() {
        WAYLAND.store(true, Ordering::SeqCst);
        RUNNING.store(true, Ordering::SeqCst);
        publish_window();
        unsafe {
            ffi::UINative_DesktopNotify(Some(wayland_changed));
            ffi::UINative_DesktopFollow();
            ffi::UINative_DesktopPump();
        }
        return;
    }
    WAYLAND.store(false, Ordering::SeqCst);
    x11::follow(window, on_change);
}

pub fn set_area(area: Option<(i32, i32, i32, i32)>) {
    if WAYLAND.load(Ordering::SeqCst) || wayland_session() {
        publish_window();
        return;
    }
    x11::set_area(area);
}

pub fn stop() {
    RUNNING.store(false, Ordering::SeqCst);
    if WAYLAND.swap(false, Ordering::SeqCst) {
        unsafe { ffi::UINative_DesktopStop() };
        return;
    }
    x11::stop();
}

fn crop(pixels: &[u32], sw: i32, sh: i32, ox: i32, oy: i32, x: i32, y: i32, w: i32, h: i32) -> Option<Vec<u32>> {
    if w <= 0 || h <= 0 || sw <= 0 || sh <= 0 || pixels.len() != (sw * sh) as usize {
        return None;
    }
    let mut out = vec![0x0010_1216; (w * h) as usize];
    for row in 0..h {
        let sy = y + row - oy;
        if sy < 0 || sy >= sh {
            continue;
        }
        for col in 0..w {
            let sx = x + col - ox;
            if sx < 0 || sx >= sw {
                continue;
            }
            out[(row * w + col) as usize] = pixels[(sy * sw + sx) as usize] & 0x00ff_ffff;
        }
    }
    Some(out)
}

fn wayland_picture() -> Option<(Vec<u32>, i32, i32, i32, i32, u64)> {
    let (mut x, mut y, mut w, mut h) = (0, 0, 0, 0);
    let mut generation = 0u64;
    if unsafe { ffi::UINative_DesktopCopy(&mut x, &mut y, &mut w, &mut h, &mut generation, std::ptr::null_mut(), 0) } == 0
        || w <= 0
        || h <= 0
    {
        return None;
    }
    let mut pixels = vec![0u32; (w * h) as usize];
    if unsafe { ffi::UINative_DesktopCopy(&mut x, &mut y, &mut w, &mut h, &mut generation, pixels.as_mut_ptr(), w * h) } == 0 {
        return None;
    }
    Some((pixels, x, y, w, h, generation))
}

/// The picture behind the window, in the window's device pixels.
pub fn backdrop() -> Option<Backdrop> {
    if WAYLAND.load(Ordering::SeqCst) {
        if !RUNNING.load(Ordering::SeqCst) {
            return None;
        }
        unsafe { ffi::UINative_DesktopPump() };
        publish_window();
        let (pixels, ox, oy, sw, sh, generation) = wayland_picture()?;
        let mut frame = ffi::UINativeRect { x: 0, y: 0, width: 0, height: 0 };
        if unsafe { ffi::UINative_WindowFrame(&mut frame) } == 0 || frame.width <= 0 || frame.height <= 0 {
            return None;
        }
        let scale = unsafe { ffi::UINative_ContentScalePercent() }.max(100) as i32 / 100;
        let (x, y, w, h) = (frame.x * scale, frame.y * scale, frame.width * scale, frame.height * scale);
        let cropped = crop(&pixels, sw, sh, ox, oy, x, y, w, h)?;
        let _ = &GENERATION;
        return Some(Backdrop { pixels: cropped, width: w, height: h, generation });
    }
    x11::backdrop()
}

pub fn capture_rect(x: i32, y: i32, w: i32, h: i32) -> Option<Backdrop> {
    if wayland_session() {
        unsafe { ffi::UINative_DesktopFollow() };
        let (pixels, ox, oy, sw, sh, generation) = wayland_picture()?;
        let cropped = crop(&pixels, sw, sh, ox, oy, x, y, w, h)?;
        return Some(Backdrop { pixels: cropped, width: w, height: h, generation });
    }
    x11::capture_rect(x, y, w, h)
}
