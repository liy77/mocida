//! Exercise the installed host boundary, not just parsing. Requires a desktop
//! with native controls and an SDL renderer. From mocida-rs:
//! cargo test --release -p mui-dev --test native_controls -- --ignored --nocapture

#![cfg(any(target_os = "windows", target_os = "macos", target_os = "linux"))]

mod common;

use std::path::Path;
use std::process::Command;

const FORM: &str = "mui/examples/native_controls.mui";
const ROWS: &str = "mui/examples/native_rows.mui";
const STUDIO: &str = "mui/examples/native_studio.mui";
const PROGRESS: &str = "mui/examples/native_progress.mui";
const PROGRESS_SCRIPT: &str = "mocida-rs/mui-runtime/tests/native_progress.smoke";
const SCROLL_TABS: &str = "mui/examples/native_scroll_tabs.mui";
const SCROLL_TABS_SCRIPT: &str = "mocida-rs/mui-runtime/tests/native_scroll_tabs.smoke";
const SEGMENTED: &str = "mui/examples/native_segmented.mui";
const SEGMENTED_SCRIPT: &str = "mocida-rs/mui-runtime/tests/native_segmented.smoke";
const MATERIALS: &str = "mui/examples/materials.mui";
const STACKS: &str = "mui/examples/swift_stacks.mui";
const SCRIPT: &str = "mocida-rs/mui-runtime/tests/swift_stacks.smoke";
const STUDIO_SCRIPT: &str = "mocida-rs/mui-runtime/tests/native_studio.smoke";

fn launch(args: &[&str], backend: &str, script: Option<&str>, success: bool) -> String {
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
    if let Some(path) = script {
        command.env("MOCIDA_SCRIPT", root.join(path));
    }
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
#[ignore = "requires native desktop controls and an SDL renderer"]
fn native_probe_strict_failures_and_sdl_automation() {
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
            None,
            true,
        );
        let expected = format!("mui-dev: ui-backend={backend}");
        assert!(log.lines().any(|line| line == expected), "{log}");
        assert!(
            log.lines()
                .any(|line| line.ends_with("native-probe ok events=1")),
            "{log}"
        );
        assert!(!log.contains("SDL renderer:"), "{log}");
        let route = Path::new(file).file_name().unwrap().to_string_lossy();
        assert!(log.contains(&format!("route={route:?} entry=")), "{log}");
        assert!(log.contains("host=full fallback=disabled"), "{log}");
    }

    // Never silently drop a material or route an explicit native request to SDL.
    for (file, script) in [(MATERIALS, None), (STACKS, Some(SCRIPT))] {
        let log = launch(&[file], "native", script, false);
        assert!(log.contains("native UI unavailable"), "{log}");
        assert!(!log.contains("ui-backend=sdl"), "{log}");
        assert!(!log.contains("SDL renderer:"), "{log}");
    }

    // Both flags must beat the strict environment setting. Auto recognizes an
    // SDL automation script; the explicit SDL request bypasses native entirely.
    for (selection, file, script) in [
        ("auto", STACKS, SCRIPT),
        ("sdl", STUDIO, STUDIO_SCRIPT),
        ("sdl", PROGRESS, PROGRESS_SCRIPT),
        ("sdl", SCROLL_TABS, SCROLL_TABS_SCRIPT),
        ("sdl", SEGMENTED, SEGMENTED_SCRIPT),
    ] {
        let log = launch(
            &["--ui-backend", selection, file],
            "native",
            Some(script),
            true,
        );
        assert!(
            log.lines().any(|line| line == "mui-dev: ui-backend=sdl"),
            "{log}"
        );
        let route = Path::new(file).file_name().unwrap().to_string_lossy();
        assert!(log.contains(&format!("route={route:?} entry=")), "{log}");
        assert!(log.contains("[mocida.script] bye"), "{log}");
        assert!(!log.contains("[mocida.script] FAIL"), "{log}");
        assert!(!log.contains("[mocida.script] error:"), "{log}");
    }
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
