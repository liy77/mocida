//! Native live preview. Packaged apps and sidecars use mui-native.
mod ui_backend;
use std::{path::PathBuf, process::ExitCode};

const USAGE: &str = "mui-dev [--native-probe] [--ui-backend native|auto] FILE.mui";

fn run() -> Result<(), String> {
    let mut args = std::env::args_os().skip(1);
    let mut file = None;
    let mut probe = false;
    let mut backend = std::env::var_os("MOCIDA_UI_BACKEND");
    while let Some(arg) = args.next() {
        match arg.to_str() {
            Some("-h" | "--help") => {
                println!("{USAGE}");
                return Ok(());
            }
            Some("--native-probe") => probe = true,
            Some("--ui-backend") => backend = Some(args.next().ok_or(USAGE)?),
            Some(arg) if arg.starts_with('-') => {
                return Err(format!("unsupported option {arg}. {USAGE}"))
            }
            _ if file.is_none() => file = Some(PathBuf::from(arg)),
            _ => return Err(USAGE.into()),
        }
    }
    if let Some(name) = backend {
        if name != "native" && name != "auto" {
            return Err(format!("unsupported UI backend {:?}. Use native", name));
        }
    }
    ui_backend::preview(&file.ok_or(USAGE)?, probe)
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("mui-dev: {error}");
            ExitCode::FAILURE
        }
    }
}
