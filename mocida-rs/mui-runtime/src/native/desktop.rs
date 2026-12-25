//! Window, cursor and monitor control for the native view running on this
//! thread (`uikit/native.h` `UINative_Window*`). Call from `on_tick` or
//! `on_ready`. Coordinates are desktop space with the origin at the top-left
//! of the primary monitor: physical pixels on Win32, logical points on AppKit
//! and GTK. Calls report `false`/`None` when no view runs or the platform
//! refuses, e.g. Wayland never lets a client place its own window.

use mocida::sys as ffi;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rect {
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
}

impl Rect {
    pub fn contains(&self, x: i32, y: i32) -> bool {
        x >= self.x && y >= self.y && x < self.x + self.width && y < self.y + self.height
    }

    fn raw(self) -> ffi::UINativeRect {
        ffi::UINativeRect { x: self.x, y: self.y, width: self.width, height: self.height }
    }

    fn from_raw(r: ffi::UINativeRect) -> Self {
        Self { x: r.x, y: r.y, width: r.width, height: r.height }
    }
}

/// Stays above normal windows.
pub const TOPMOST: u32 = 1;
/// No title bar or frame.
pub const UNDECORATED: u32 = 2;
/// Left out of the taskbar, dock and window switcher.
pub const NO_TASKBAR: u32 = 4;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Monitor {
    /// Usable area, without taskbar, dock or panels.
    pub work: Rect,
    pub bounds: Rect,
    pub primary: bool,
}

/// Outer frame of the window, title bar included.
pub fn window_frame() -> Option<Rect> {
    let mut r = ffi::UINativeRect { x: 0, y: 0, width: 0, height: 0 };
    (unsafe { ffi::UINative_WindowFrame(&mut r) } != 0).then(|| Rect::from_raw(r))
}

pub fn set_window_frame(frame: Rect) -> bool {
    let raw = frame.raw();
    unsafe { ffi::UINative_WindowSetFrame(&raw) != 0 }
}

/// `flags` combines [`TOPMOST`], [`UNDECORATED`] and [`NO_TASKBAR`].
pub fn set_window_style(flags: u32) -> bool {
    unsafe { ffi::UINative_WindowSetStyle(flags) != 0 }
}

pub fn show_window(visible: bool, activate: bool) -> bool {
    unsafe { ffi::UINative_WindowShow(visible as i32, activate as i32) != 0 }
}

pub fn window_visible() -> bool {
    unsafe { ffi::UINative_WindowVisible() != 0 }
}

/// Whether the window has keyboard focus.
pub fn window_active() -> bool {
    unsafe { ffi::UINative_WindowActive() != 0 }
}

pub fn cursor_position() -> Option<(i32, i32)> {
    let (mut x, mut y) = (0, 0);
    (unsafe { ffi::UINative_CursorPosition(&mut x, &mut y) } != 0).then_some((x, y))
}

/// Monitors in platform order; the first is not necessarily the primary.
pub fn monitors() -> Vec<Monitor> {
    let count = unsafe { ffi::UINative_MonitorCount() }.max(0);
    (0..count)
        .filter_map(|i| {
            let mut work = ffi::UINativeRect { x: 0, y: 0, width: 0, height: 0 };
            let mut bounds = work;
            let mut primary = 0;
            (unsafe { ffi::UINative_Monitor(i, &mut work, &mut bounds, &mut primary) } != 0).then(|| Monitor {
                work: Rect::from_raw(work),
                bounds: Rect::from_raw(bounds),
                primary: primary != 0,
            })
        })
        .collect()
}

/// Index into [`monitors`] of the monitor containing the point, or the nearest.
pub fn monitor_at(x: i32, y: i32) -> Option<usize> {
    usize::try_from(unsafe { ffi::UINative_MonitorAt(x, y) }).ok()
}
