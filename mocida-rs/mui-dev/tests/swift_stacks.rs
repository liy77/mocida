//! End-to-end smoke for the native renderer (requires a graphics device).
use std::io::Read;
use std::path::Path;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

#[test]
#[ignore = "runs the native MUI host; requires a graphics device"]
fn scene_inspector_preserves_control_state_on_rebuild_and_resize() {
    let workspace = Path::new(env!("CARGO_MANIFEST_DIR")).parent().unwrap();
    let script = workspace.join("mui-runtime/tests/swift_stacks.smoke");
    let mut child = Command::new(env!("CARGO_BIN_EXE_mui-dev"))
        .current_dir(workspace)
        .arg("../mui/examples/swift_stacks.mui")
        .env("MOCIDA_WINDOW_HIDDEN", "1")
        .env("MOCIDA_SCRIPT", script)
        .env_remove("MOCIDA_CONTROL")
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .expect("start mui-dev");

    // Drain the native log while polling: a full pipe must not stall the host.
    let mut stderr = child.stderr.take().unwrap();
    let reader = std::thread::spawn(move || {
        let mut bytes = Vec::new();
        stderr.read_to_end(&mut bytes).unwrap();
        String::from_utf8_lossy(&bytes).into_owned()
    });
    let deadline = Instant::now() + Duration::from_secs(30);
    while child.try_wait().unwrap().is_none() {
        if Instant::now() >= deadline {
            let _ = child.kill();
            let _ = child.wait();
            panic!("mui-dev timed out:\n{}", reader.join().unwrap());
        }
        std::thread::sleep(Duration::from_millis(50));
    }
    let status = child.wait().unwrap();
    let log = reader.join().unwrap();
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
