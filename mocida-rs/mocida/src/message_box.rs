//! Native system message boxes (`UIMessageBox_*`).
//!
//! On Windows these are real OS dialogs (via SDL → MessageBox / Task Dialog).
//! Prefer them over in-app [`crate::dialog::Dialog`] when the OS should own
//! the chrome — installers, permission prompts, hard errors.

use std::ffi::CString;
use std::ptr;

use mocida_sys as sys;

use crate::error::Result;

/// Icon / severity of the box.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Level {
    /// Informational (ℹ️).
    Info,
    /// Warning (⚠️).
    Warning,
    /// Error (⛔).
    Error,
}

/// Button set shown on the box.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Buttons {
    /// Single OK.
    Ok,
    /// OK + Cancel.
    OkCancel,
    /// Yes + No.
    YesNo,
    /// Retry + Cancel (installers / updaters).
    RetryCancel,
}

/// Which button the user pressed.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ResultButton {
    /// Dialog failed to open.
    Error,
    /// Cancel / No / Escape.
    Cancel,
    /// OK / Yes / Retry / Return.
    Ok,
}

fn level_raw(value: Level) -> sys::UIMessageBoxLevel {
    sys::UIMessageBoxLevel(match value {
        Level::Info => 0,
        Level::Warning => 1,
        Level::Error => 2,
    })
}

fn buttons_raw(value: Buttons) -> sys::UIMessageBoxButtons {
    sys::UIMessageBoxButtons(match value {
        Buttons::Ok => 0,
        Buttons::OkCancel => 1,
        Buttons::YesNo => 2,
        Buttons::RetryCancel => 3,
    })
}

fn result_from_raw(value: sys::UIMessageBoxResult) -> ResultButton {
    match value.0 {
        1 => ResultButton::Ok,
        0 => ResultButton::Cancel,
        _ => ResultButton::Error,
    }
}

/// Shows a native message box and blocks until the user dismisses it.
///
/// `window` is an optional parent `SDL_Window*` (may be null). Pass the app's
/// SDL window when you have one so the box stays modal to the process.
pub fn show(
    level: Level,
    title: &str,
    message: &str,
    buttons: Buttons,
    window: *mut std::ffi::c_void,
) -> Result<ResultButton> {
    let title_c = CString::new(title)?;
    let message_c = CString::new(message)?;
    let result = unsafe {
        sys::UIMessageBox_Show(
            level_raw(level),
            title_c.as_ptr(),
            message_c.as_ptr(),
            buttons_raw(buttons),
            if window.is_null() {
                ptr::null_mut()
            } else {
                window as *mut _
            },
        )
    };
    Ok(result_from_raw(result))
}

/// Convenience: warning with Retry / Cancel. Returns `true` if Retry.
pub fn retry_or_cancel(title: &str, message: &str) -> bool {
    matches!(
        show(
            Level::Warning,
            title,
            message,
            Buttons::RetryCancel,
            ptr::null_mut(),
        ),
        Ok(ResultButton::Ok)
    )
}
