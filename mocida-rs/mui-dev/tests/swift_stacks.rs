//! End-to-end smoke for the SDL renderer (requires a graphics device).
mod common;
use std::path::Path;
use std::process::Command;

#[test]
#[ignore = "runs the SDL MUI host; requires a graphics device"]
fn scene_inspector_preserves_control_state_on_rebuild_and_resize() {
    run_scene("swift_stacks");
}

#[test]
#[ignore = "runs the SDL MUI host; requires a graphics device"]
fn material_studio_updates_the_lens_and_alloy_after_resize() {
    run_scene("materials");
}

fn run_scene(name: &str) {
    let workspace = Path::new(env!("CARGO_MANIFEST_DIR")).parent().unwrap();
    let script = workspace.join(format!("mui-runtime/tests/{name}.smoke"));
    let output = common::run(
        Command::new(env!("CARGO_BIN_EXE_mui-dev"))
            .current_dir(workspace)
            .arg(format!("../mui/examples/{name}.mui"))
            .env("MOCIDA_UI_BACKEND", "sdl")
            .env("MOCIDA_WINDOW_HIDDEN", "1")
            .env("MOCIDA_SCRIPT", script)
            .env_remove("MOCIDA_CONTROL"),
    );
    let status = output.status;
    let log = String::from_utf8_lossy(&output.stderr);
    // Script assertion failures do not necessarily change the host exit code.
    assert!(status.success(), "mui-dev exited {status}:\n{log}");
    assert!(
        log.contains("[mocida.script] bye"),
        "script did not finish:\n{log}"
    );
    for line in log
        .lines()
        .filter_map(|s| s.strip_prefix("[mocida.script] "))
    {
        assert!(
            !line.starts_with("FAIL") && !line.starts_with("error:"),
            "{log}"
        );
    }
}
