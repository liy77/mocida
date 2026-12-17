#!/usr/bin/env python3
"""Exercise the real SDL-free launcher with a Scene3D and native button."""
import argparse
import os
import pathlib
import re
import shutil
import struct
import subprocess
import tempfile
import zlib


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


def rgba_png(w, h, alpha):
    """Fixture writer; only native launcher decoding is under test."""
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data)))
    row = b"\x00" + bytes((25, 175, 225, alpha)) * w
    header = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(row * h)) + chunk(b"IEND", b""))


def verify_texture(runner, required):
    scene = SOURCE.with_name("native_scene3d_albedo.mui")
    result = run(runner, scene)
    out = result.stdout + result.stderr
    print(out, end="")
    if result.returncode or not all(re.search(pattern, out) for pattern in required):
        raise SystemExit("the native launcher did not submit the textured scene")

    with tempfile.TemporaryDirectory(prefix="mocida-native-albedo-") as tmp:
        root = pathlib.Path(tmp)
        (root / "assets").mkdir()
        model = root / "assets" / "native_scene3d_uv.obj"
        image = root / "assets" / "native_scene3d_tiles.png"
        probe = root / scene.name
        shutil.copyfile(scene, probe)
        shutil.copyfile(scene.parent / "assets" / model.name, model)
        model_text = model.read_text(encoding="utf-8")

        def reject(reason):
            result = run(runner, probe)
            out = result.stdout + result.stderr
            if result.returncode != 1 or reason not in out or "ui-backend=" in out:
                raise SystemExit(f"expected {reason}: {out}")

        image.write_bytes(rgba_png(2, 2, 96))
        reject("cannot contain animation or transparency")
        image.write_bytes(rgba_png(513, 1, 255))
        reject("within 1..=512 pixels")
        image.write_bytes(rgba_png(2, 2, 255))
        model.write_text(model_text.replace("1/1 ", "1/19 ", 1), encoding="utf-8")
        reject("valid OBJ UV index")
        model.write_text(model_text, encoding="utf-8")
        probe.write_text(scene.read_text(encoding="utf-8").replace(
            "assets/native_scene3d_tiles.png", "../outside.png"), encoding="utf-8")
        reject("document-relative png")


def verify():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=pathlib.Path, help="feature-enabled mui-native executable")
    parser.add_argument('--host', choices=('win32', 'appkit', 'gtk3'), default='win32')
    parser.add_argument('--camera', action='store_true', help='require signal-driven camera redraw')
    parser.add_argument('--model', action='store_true', help='require a local OBJ in the native form')
    parser.add_argument('--surface', choices=('xlib', 'wayland'), help='require a specific Vulkan WSI')
    parser.add_argument('--texture', action='store_true', help='verify opaque OBJ albedo and bounds')
    parser.add_argument('--lighting', action='store_true', help='verify static directional light and shadow form')
    parser.add_argument('--lit-texture', action='store_true', help='verify lit OBJ normals and albedo in the same scene')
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
    # Both declarative names share one dispatcher; verify the legacy spelling
    # without claiming support for all authored 2.5D scene modes.
    with tempfile.TemporaryDirectory(prefix="mocida-native-scene-alias-") as tmp:
        alias = pathlib.Path(tmp) / "alias.mui"
        source = SOURCE.read_text(encoding="utf-8")
        if source.count("Scene3D(") != 1:
            raise SystemExit("expected exactly one Scene3D node in the alias fixture")
        alias.write_text(source.replace("Scene3D(", "Scene25D(", 1), encoding="utf-8")
        alternate = run(runner, alias)
        output = alternate.stdout + alternate.stderr
        if alternate.returncode or not all(re.search(pattern, output) for pattern in required):
            raise SystemExit(f"the Scene25D alias did not submit a native frame: {output}")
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
    if args.texture:
        verify_texture(runner, required)
    if args.lighting:
        scene = SOURCE.with_name("native_scene3d_lighting.mui")
        lit = run(runner, scene)
        out = lit.stdout + lit.stderr
        print(out, end="")
        if lit.returncode or not all(re.search(pattern, out) for pattern in required):
            raise SystemExit("the native launcher did not submit the lit scene")
        with tempfile.TemporaryDirectory(prefix="mocida-native-lighting-") as tmp:
            source = scene.read_text(encoding="utf-8")
            cases = (
                ('shape: "plane"', 'shape: "plane", roll: 5', "unrotated horizontal plane"),
                ("DirectionalLight(", "PointLight(", "does not implement PointLight"),
                ("#f15e45", "#f15e4580", "must be an opaque hex color"),
            )
            for i, (before, after, diagnostic) in enumerate(cases):
                assert before in source, before
                path = pathlib.Path(tmp) / f"lighting-unsupported-{i}.mui"
                path.write_text(source.replace(before, after, 1), encoding="utf-8")
                result = run(runner, path)
                out = result.stdout + result.stderr
                if result.returncode != 1 or diagnostic not in out or "ui-backend=" in out:
                    raise SystemExit(f"expected lighting strict preflight: {out}")
    if args.lit_texture:
        scene = SOURCE.with_name("native_scene3d_lit_albedo.mui")
        lit = run(runner, scene)
        out = lit.stdout + lit.stderr
        print(out, end="")
        if lit.returncode or not all(re.search(pattern, out) for pattern in required):
            raise SystemExit("the native launcher did not submit the lit textured OBJ")
        with tempfile.TemporaryDirectory(prefix="mocida-native-lit-texture-") as tmp:
            root = pathlib.Path(tmp)
            assets = root / "assets"
            assets.mkdir()
            probe = root / scene.name
            shutil.copyfile(scene, probe)
            shutil.copyfile(scene.parent / "assets" / "native_scene3d_tiles.png",
                            assets / "native_scene3d_tiles.png")
            model = assets / "native_scene3d_lit_uv.obj"
            shutil.copyfile(scene, probe)
            source = (scene.parent / "assets" / model.name).read_text(encoding="utf-8")
            for before, after, diagnostic in (
                ("1/1/1", "1/1/20", "valid normal index"),
                ("vn -0.40", "vn nan", "finite nonzero normals"),
            ):
                assert before in source, before
                model.write_text(source.replace(before, after, 1), encoding="utf-8")
                result = run(runner, probe)
                out = result.stdout + result.stderr
                if result.returncode != 1 or diagnostic not in out or "ui-backend=" in out:
                    raise SystemExit(f"expected lit texture strict preflight: {out}")
    # Unsupported effects must reject the whole scene before the host starts.
    source = SOURCE.read_text(encoding="utf-8")
    cases = (
        ('shader: "unlit"', 'shader: "custom-sepia"', "needs mode"),
        ('z: -250', 'z: -250, normal: "normal.png"', "unsupported or duplicate property normal"),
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
