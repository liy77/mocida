//! Exercise the native SDK launcher with a desktop display.
#![cfg(any(target_os = "windows", target_os = "macos", target_os = "linux"))]

mod common;

use std::path::Path;
use std::process::Command;

const FORM: &str = "mui/examples/native_controls.mui";
const ROWS: &str = "mui/examples/native_rows.mui";
const STUDIO: &str = "mui/examples/native_studio.mui";
const PROGRESS: &str = "mui/examples/native_progress.mui";
const SCROLL_TABS: &str = "mui/examples/native_scroll_tabs.mui";
const SEGMENTED: &str = "mui/examples/native_segmented.mui";

fn launch(args: &[&str], backend: &str, success: bool) -> String {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let mut command = Command::new(env!("CARGO_BIN_EXE_mui-dev"));
    command
        .current_dir(&root)
        .args(args)
        .env("MOCIDA_UI_BACKEND", backend)
        .env("MOCIDA_WINDOW_HIDDEN", "1")
        .env("MOCIDA_NO_CONSOLE", "1")
        .env_remove("MOCIDA_SCRIPT")
        .env_remove("MOCIDA_CONTROL")
        .env_remove("MOCIDA_WINDOW_DISPLAY")
        .env_remove("MOCIDA_WINDOW_MINIMIZED")
        .env_remove("MOCIDAD_BENCH_SCREEN");
    let out = common::run(&mut command);
    let log = format!(
        "{}\n{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    assert_eq!(
        out.status.success(),
        success,
        "{args:?} with backend={backend}: {}\n{log}",
        out.status
    );
    log
}

#[test]
#[ignore = "requires a desktop display"]
fn native_controls_and_explicit_backend_selection() {
    let backend = match std::env::consts::OS {
        "windows" => "win32",
        "macos" => "appkit",
        "linux" => "gtk3",
        _ => unreachable!(),
    };
    for file in [FORM, ROWS, STUDIO, PROGRESS, SCROLL_TABS, SEGMENTED] {
        let log = launch(
            &["--ui-backend", "native", "--native-probe", file],
            "sdl",
            true,
        );
        assert!(log.contains(&format!("ui-backend={backend}")), "{log}");
        assert!(
            log.lines()
                .any(|line| line.ends_with("native-probe ok events=1")),
            "{log}"
        );
        assert!(!log.contains("SDL renderer:"), "{log}");
    }

    let log = launch(&["--native-probe", FORM], "auto", true);
    assert!(log.contains(&format!("ui-backend={backend}")), "{log}");
}

#[test]
fn rejects_removed_backend_and_unknown_components() {
    let log = launch(
        &["--ui-backend", "sdl", "--native-probe", FORM],
        "auto",
        false,
    );
    assert!(log.contains("unsupported UI backend"), "{log}");
    let log = launch(
        &[
            "--native-probe",
            "mocida/tests/fixtures/strict_unsupported.mui",
        ],
        "auto",
        false,
    );
    assert!(log.contains("UnknownNativeParityWidget"), "{log}");
    assert!(!log.contains("ui-backend="), "{log}");
}

#[test]
fn rejects_nul_before_parsing_or_starting_a_host() {
    // The upstream lexer can stall on an embedded zero. Keep the subprocess
    // deadline and remove only the file that this test created, even on panic.
    use std::io::Write;
    struct Temp(std::path::PathBuf);
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = std::fs::remove_file(&self.0);
        }
    }
    let stamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    let path = std::env::temp_dir().join(format!("mui-nul-{}-{stamp}.mui", std::process::id()));
    let mut file = std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&path)
        .unwrap();
    let temp = Temp(path);
    file.write_all(b"view Probe() { Text(\"bad\0label\") }")
        .unwrap();
    drop(file);
    let out = common::run(
        Command::new(env!("CARGO_BIN_EXE_mui-dev"))
            .arg("--native-probe")
            .arg(&temp.0)
            .env("MOCIDA_UI_BACKEND", "native")
            .env("MOCIDA_WINDOW_HIDDEN", "1"),
    );
    let errors = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{errors}");
    assert!(errors.contains("NUL"), "{errors}");
    assert!(!errors.contains("ui-backend="), "{errors}");
}
