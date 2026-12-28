//! Strict native preview with state-preserving reload.
use mui_runtime::native::{self, Options, Outcome};
use std::{fs, path::Path, time::SystemTime};

fn modified(path: &Path) -> Option<SystemTime> {
    fs::metadata(path).and_then(|m| m.modified()).ok()
}

pub fn preview(file: &Path, probe: bool) -> Result<(), String> {
    let mut source = fs::read_to_string(file).map_err(|e| format!("{}: {e}", file.display()))?;
    let mut seed = None;
    loop {
        mui_runtime::validate_source(&source)?;
        let doc = mui_syntax::parse(&source);
        let entry = mui_runtime::entry_view(&doc).ok_or("missing entry view")?;
        let cfg = mui_runtime::window_config(&doc, &entry.name);
        let path = file;
        let mut pending = None;
        let mut stamp = modified(path);
        let mut poll = || {
            let Some(now) = modified(path) else {
                return false;
            };
            if stamp == Some(now) {
                return false;
            }
            let Ok(next) = fs::read_to_string(path) else {
                return false;
            };
            stamp = Some(now);
            if next == source {
                return false;
            }
            if let Err(message) = mui_runtime::validate_source(&next) {
                eprintln!("mui-dev: {message}; keeping the last good native form");
                return false;
            }
            let updated = mui_syntax::parse(&next);
            if !updated.errors.is_empty() || mui_runtime::entry_view(&updated).is_none() {
                eprintln!("mui-dev: invalid source; keeping the last good native form");
                return false;
            }
            let view = mui_runtime::entry_view(&updated).expect("checked entry");
            let cfg = mui_runtime::window_config(&updated, &view.name);
            // SAFETY: native hosts call this poll closure on their UI thread.
            if let Err(reason) =
                unsafe { native::check_reload(&updated, &cfg, path.parent(), false) }
            {
                eprintln!("mui-dev: keeping the last good native form: {reason}");
                return false;
            }
            pending = Some(next);
            true
        };
        let mut ready = |name: &str| eprintln!("mui-dev: ui-backend={name}");
        let options = Options {
            base_dir: file.parent(),
            seed: seed.as_ref(),
            hidden: std::env::var("MOCIDA_WINDOW_HIDDEN").as_deref() == Ok("1"),
            probe,
            on_ready: Some(&mut ready),
            on_poll: if probe { None } else { Some(&mut poll) },
            on_tick: None,
        };
        // SAFETY: one native session at a time on the main thread.
        match unsafe { native::try_run(&doc, &cfg, options) }? {
            Outcome::Closed { events, .. } => {
                if probe {
                    eprintln!("mui-dev: native-probe ok events={events}");
                }
                return Ok(());
            }
            Outcome::Unsupported(reason) => return Err(format!("native UI unavailable: {reason}")),
            Outcome::Reload(state) => {
                source = pending.ok_or("missing reload source")?;
                seed = Some(state);
            }
        }
    }
}
