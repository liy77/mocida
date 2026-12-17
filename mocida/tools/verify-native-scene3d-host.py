#!/usr/bin/env python3
"""Exercise the real SDL-free launcher with a Scene3D and native button."""
import argparse
import os
import pathlib
import re
import subprocess
import tempfile


ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "mui" / "examples" / "native_scene3d.mui"


def run(runner, path):
    env = {key: value for key, value in os.environ.items() if key not in (
        "MOCIDA_SCRIPT", "MOCIDA_CONTROL", "MOCIDA_WINDOW_DISPLAY",
        "MOCIDA_WINDOW_MINIMIZED", "MOCIDAD_BENCH_SCREEN",
    )}
    return subprocess.run(
        (str(runner), "--native-probe", str(path)), cwd=ROOT, env=env,
        capture_output=True, encoding="utf-8", errors="replace", timeout=30,
    )


def verify():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=pathlib.Path, help="feature-enabled mui-native executable")
    parser.add_argument('--host', choices=('win32', 'appkit', 'gtk3'), default='win32')
    parser.add_argument('--camera', action='store_true', help='require signal-driven camera redraw')
    parser.add_argument('--model', action='store_true', help='require a local OBJ in the native form')
    parser.add_argument('--surface', choices=('xlib', 'wayland'), help='require a specific Vulkan WSI')
    args = parser.parse_args()
    runner = args.launcher.resolve(strict=True)
    result = run(runner, SOURCE)
    out = result.stdout + result.stderr
    print(out, end="")
    api = {"win32": "d3d12", "appkit": "metal", "gtk3": "vulkan"}[args.host]
    required = [
        rf"ui-backend={args.host}", rf"api={api} samples=[124] ",
        r"submitted=[1-9][0-9]*", r"native-probe ok events=1",
    ]
    if args.surface:
        required.append(rf"surface={args.surface} ")
    if result.returncode or not all(re.search(pattern, out) for pattern in required):
        raise SystemExit("native form did not submit a GPU frame and activate its real button")
    if args.camera and "surface=wayland " in out:
        parser.error("--camera requires a mapped Wayland surface; use the visible camera example")
    if args.camera:
        scene = SOURCE.with_name("native_scene3d_camera.mui")
        interactive = run(runner, scene)
        out = interactive.stdout + interactive.stderr
        print(out, end="")
        frames = re.search(r"submitted=(\d+)", out)
        if (interactive.returncode or not frames or int(frames[1]) < 2
                or "native-probe ok events=1" not in out):
            raise SystemExit("native camera signal did not redraw after the button event")
    if args.model:
        scene = SOURCE.with_name("native_scene3d_model.mui")
        imported = run(runner, scene)
        out = imported.stdout + imported.stderr
        print(out, end="")
        if imported.returncode or not all(re.search(pattern, out) for pattern in required):
            raise SystemExit("the native host did not render the imported OBJ")
        with tempfile.TemporaryDirectory(prefix="mocida-native-model-") as tmp:
            file = pathlib.Path(tmp) / "reject.mui"
            source = scene.read_text(encoding="utf-8")
            file.write_text(source.replace("assets/native_scene3d_probe.obj", "../escaped.obj"), encoding="utf-8")
            rejected = run(runner, file)
            out = rejected.stdout + rejected.stderr
            if rejected.returncode != 1 or "document-relative obj" not in out or "ui-backend=" in out:
                raise SystemExit(f"expected an out-of-project mesh path to fail preflight: {out}")
    # Unsupported effects must reject the whole scene before the host starts.
    source = SOURCE.read_text(encoding="utf-8")
    cases = (
        ('shader: "unlit"', 'shader: "hd2d"', "needs mode"),
        ('z: -250', 'z: -250, albedo: "albedo.png"', "unsupported or duplicate property albedo"),
        ('#3062f4', '#3062f47f', "must be an opaque hex color"),
    )
    with tempfile.TemporaryDirectory(prefix="mocida-native-scene-") as tmp:
        for i, (before, after, diagnostic) in enumerate(cases):
            assert before in source, before
            file = pathlib.Path(tmp) / f"unsupported-{i}.mui"
            file.write_text(source.replace(before, after, 1), encoding="utf-8")
            rejected = run(runner, file)
            out = rejected.stdout + rejected.stderr
            if rejected.returncode != 1 or diagnostic not in out or "ui-backend=" in out:
                raise SystemExit(f"expected strict preflight for {file.name}: {out}")
    print("passed: composed Scene3D, native button, three rejected scene features")


if __name__ == "__main__":
    verify()
