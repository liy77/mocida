//! Check live preview failure handling through the real .mui file watcher.
//! Runs in an isolated folder. The hidden child is always reaped.
#![cfg(any(target_os = "windows", target_os = "linux", target_os = "macos"))]

use std::fs;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant, SystemTime};

struct Preview {
    dir: PathBuf,
    child: Option<Child>,
}

impl Drop for Preview {
    fn drop(&mut self) {
        if let Some(child) = &mut self.child {
            let _ = child.kill();
            let _ = child.wait();
        }
        for name in ["studio.mui", "good.png", "bad.png", "good.ttf", "bad.ttf"] {
            let _ = fs::remove_file(self.dir.join(name));
        }
        let _ = fs::remove_dir(&self.dir);
    }
}

fn expect_next(rx: &mpsc::Receiver<String>, expected: &str) {
    let until = Instant::now() + Duration::from_secs(15);
    let mut lines = Vec::new();
    while let Ok(line) = rx.recv_timeout(until.saturating_duration_since(Instant::now())) {
        if line.contains(expected) {
            return;
        }
        let remounted =
            line.contains("ui-backend=") || line.contains("keeping the last good native form");
        lines.push(line);
        if remounted {
            break;
        }
    }
    panic!("expected {expected}, got {lines:?}");
}

#[test]
#[ignore = "requires a native desktop host"]
fn corrupt_resources_do_not_discard_a_native_window() {
    for mode in ["native", "auto"] {
        check_reload(mode);
    }
}

fn check_reload(mode: &str) {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mui/examples");
    let stamp = SystemTime::now()
        .duration_since(SystemTime::UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    let dir = std::env::temp_dir().join(format!("mui-live-{}-{stamp}", std::process::id()));
    fs::create_dir(&dir).unwrap();
    let mut preview = Preview { dir, child: None };
    let dir = &preview.dir;
    let path = dir.join("studio.mui");
    let png = fs::read(root.join("assets/native-studio/orbit.png")).unwrap();
    fs::write(dir.join("good.png"), &png).unwrap();
    fs::write(dir.join("bad.png"), &png[..png.len() / 2]).unwrap();
    fs::copy(
        root.join("assets/native-studio/Orbitron-Medium.ttf"),
        dir.join("good.ttf"),
    )
    .unwrap();
    fs::write(dir.join("bad.ttf"), b"truncated font").unwrap();
    let source = fs::read_to_string(root.join("native_studio.mui"))
        .unwrap()
        .replace("assets/native-studio/orbit.png", "good.png")
        .replace("assets/native-studio/Orbitron-Medium.ttf", "good.ttf");
    fs::write(&path, &source).unwrap();
    let child = Command::new(env!("CARGO_BIN_EXE_mui-dev"))
        .args(["--ui-backend", mode])
        .arg(&path)
        .env("MOCIDA_WINDOW_HIDDEN", "1")
        .env("MOCIDA_NO_CONSOLE", "1")
        .env_remove("MOCIDA_SCRIPT")
        .env_remove("MOCIDA_CONTROL")
        .env_remove("MOCIDA_WINDOW_DISPLAY")
        .env_remove("MOCIDA_WINDOW_MINIMIZED")
        .env_remove("MOCIDAD_BENCH_SCREEN")
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    let pipe = preview.child.insert(child).stderr.take().unwrap();
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        for line in BufReader::new(pipe).lines().map_while(Result::ok) {
            if tx.send(line).is_err() {
                break;
            }
        }
    });
    expect_next(&rx, "ui-backend=");
    for (before, after) in [
        ("good.ttf", "bad.ttf"),
        ("good.png", "bad.png"),
        ("good.png", "missing.png"),
    ] {
        fs::write(&path, source.replace(before, after)).unwrap();
        expect_next(&rx, "keeping the last good native form");
    }
    fs::write(&path, source.replace("Orbit Studio", "Orbit Reloaded")).unwrap();
    expect_next(&rx, "ui-backend=");
}
