//! Dedicated native desktop child for Mikasa's versioned signal IPC.
//! No SDL fallback, no user-specific host modules, no arbitrary commands.
use mui_runtime::native::{self, Options, Outcome};
use std::{path::PathBuf, process::ExitCode};

fn run() -> Result<(), String> {
    let mut args = std::env::args_os().skip(1);
    if args.next().as_deref() != Some(std::ffi::OsStr::new("--signal-bridge-v1")) {
        return Err("usage: mui-signal-host --signal-bridge-v1 <document>".into());
    }
    let path = PathBuf::from(args.next().ok_or("missing document")?);
    if args.next().is_some() {
        return Err("extra arguments".into());
    }
    if path.with_file_name("app.bundle").is_file() {
        return Err("app.bundle requires another host".into());
    }
    let source = std::fs::read_to_string(&path).map_err(|e| e.to_string())?;
    mui_runtime::validate_source(&source)?;
    let doc = mui_syntax::parse(&source);
    let entry = mui_runtime::entry_view(&doc).ok_or("missing entry view")?;
    let cfg = mui_runtime::window_config(&doc, &entry.name);
    let options = Options {
        base_dir: path.parent(),
        ..Options::default()
    };
    // Only the main OS UI thread runs callbacks. IPC is checked data, not code.
    match unsafe { native::try_run_signal_bridge(&doc, &cfg, options) }? {
        Outcome::Closed { .. } => Ok(()),
        Outcome::Unsupported(reason) => Err(format!("native UI unsupported: {reason}")),
        Outcome::Reload(_) => Err("unexpected reload".into()),
    }
}
fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("mui-signal-host: {e}");
            ExitCode::FAILURE
        }
    }
}
