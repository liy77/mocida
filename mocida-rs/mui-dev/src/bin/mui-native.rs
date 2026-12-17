//! Hidden probe or production launch with no SDL fallback and no file poller.
//! Build against the standalone mocida_native archive; see NATIVE_UI.md.
use mui_runtime::native::{self, Options, Outcome};
use std::path::PathBuf;
use std::process::ExitCode;

const USAGE: &str = "usage: mui-native [--native-probe] <file.mui>";

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("mui-native: {message}");
            ExitCode::FAILURE
        }
    }
}

fn run() -> Result<(), String> {
    let mut path = None;
    let mut probe = false;
    for arg in std::env::args_os().skip(1) {
        if arg == "--native-probe" {
            probe = true;
        } else if arg == "--help" || arg == "-h" {
            println!("{USAGE}\nExperimental desktop host, no SDL fallback.");
            return Ok(());
        } else if path.is_some() || arg.to_string_lossy().starts_with('-') {
            return Err(USAGE.into());
        } else {
            path = Some(PathBuf::from(arg));
        }
    }
    let path = path.ok_or(USAGE)?;
    if path.with_file_name("app.bundle").is_file() {
        return Err("app.bundle requires the full host".into());
    }
    for key in [
        "MOCIDA_SCRIPT",
        "MOCIDA_CONTROL",
        "MOCIDA_WINDOW_DISPLAY",
        "MOCIDA_WINDOW_MINIMIZED",
        "MOCIDAD_BENCH_SCREEN",
    ] {
        if std::env::var_os(key).is_some() {
            return Err(format!("{key} requires the full host"));
        }
    }
    let source = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    mui_runtime::validate_source(&source)?;
    let doc = mui_syntax::parse(&source);
    let entry = mui_runtime::entry_view(&doc).ok_or("missing entry view")?;
    let cfg = mui_runtime::window_config(&doc, &entry.name);
    let route = path
        .file_name()
        .ok_or("missing source filename")?
        .to_string_lossy();
    let mut ready = |name: &str| {
        eprintln!(
            "mui-native: ui-backend={name}\nmui-native: route={route:?} entry={:?} host=standalone-native fallback=disabled",
            entry.name
        );
    };
    let options = Options {
        base_dir: path.parent(),
        seed: None,
        hidden: std::env::var("MOCIDA_WINDOW_HIDDEN").as_deref() == Ok("1"),
        probe,
        on_ready: Some(&mut ready),
        on_poll: None,
    };
    // SAFETY: run() is invoked once, synchronously, from main().
    match unsafe { native::try_run(&doc, &cfg, options) }? {
        Outcome::Closed { events, .. } => {
            if probe {
                eprintln!("mui-native: native-probe ok events={events}");
            }
            Ok(())
        }
        Outcome::Unsupported(reason) => Err(format!("native UI unavailable: {reason}")),
        Outcome::Reload(_) => Err("unexpected reload request".into()),
    }
}
