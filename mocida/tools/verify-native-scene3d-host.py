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


def rgba_png(w, h, alpha, rgb=(25, 175, 225)):
    """Fixture writer; only native launcher decoding is under test."""
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data)))
    row = b"\x00" + bytes((*rgb, alpha)) * w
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

        source = scene.read_text(encoding="utf-8")
        mesh_line = next(line for line in source.splitlines() if "albedo:" in line)
        second = mesh_line.replace(image.name, "second.png").replace(
            "z: -180", "x: 75, z: -195").replace("scale: 100", "scale: 48")
        image.write_bytes(rgba_png(3, 2, 255))
        (image.parent / "second.png").write_bytes(rgba_png(1, 5, 255, (220, 45, 32)))
        probe.write_text(source.replace(mesh_line, f"{mesh_line}\n{second}").replace(
            'shader: "unlit"', 'shader: "unlit", msaa: 1, nearZ: 40, farZ: 1000'),
            encoding="utf-8")
        result = run(runner, probe)
        out = result.stdout + result.stderr
        print(out, end="")
        if (result.returncode or "samples=1 " not in out
                or not all(re.search(pattern, out) for pattern in required)):
            raise SystemExit("the native launcher did not submit the multi-albedo scene at 1x MSAA")

        jpeg = image.with_name("high-resolution.jpg")
        jpeg_fixture = (ROOT / "mocida-rs" / "mui-runtime" / "src" / "native"
                        / "fixtures" / "native_jpeg_large.jpg")
        shutil.copyfile(jpeg_fixture, jpeg)
        jpeg_mesh = mesh_line.replace(image.name, jpeg.name).replace(
            "z: -180", "z: -180, textureDetail: 256")
        probe.write_text(source.replace(mesh_line, jpeg_mesh), encoding="utf-8")
        result = run(runner, probe)
        out = result.stdout + result.stderr
        if result.returncode or not all(re.search(pattern, out) for pattern in required):
            raise SystemExit(f"native JPEG texture did not render: {out}")
        probe.write_text(source, encoding="utf-8")

        # A larger viewport atlas no longer fails after eight textures.
        extra_meshes = []
        for i in range(11):
            name = f"extra-{i}.png"
            (image.parent / name).write_bytes(rgba_png(1, 1, 255))
            extra_meshes.append(mesh_line.replace(image.name, name))
        probe.write_text(source.replace(mesh_line, "\n".join([mesh_line, *extra_meshes])),
                         encoding="utf-8")
        result = run(runner, probe)
        out = result.stdout + result.stderr
        if result.returncode or not all(re.search(pattern, out) for pattern in required):
            raise SystemExit(f"native launcher did not submit the 12-texture scene: {out}")
        probe.write_text(source, encoding="utf-8")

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
    parser.add_argument('--materials', action='store_true', help='verify native glTF, GLB, sprites and alpha batches')
    parser.add_argument('--advanced', action='store_true', help='verify skeletal posing, reactive shadows and PBR')
    args = parser.parse_args()
    runner = args.launcher.resolve(strict=True)
    result = run(runner, SOURCE)
    out = result.stdout + result.stderr
    print(out, end="")
    api = {"win32": "d3d12", "appkit": "metal", "gtk3": "vulkan"}[args.host]
    required = [
        rf"(?m)^mui-native: ui-backend={args.host}$", rf"api={api} samples=[124] ",
        r"submitted=[1-9][0-9]*", r"native-probe ok events=1",
    ]
    if 'mui-native: route="native_scene3d.mui" entry="Demo" host=standalone-native fallback=disabled' not in out.splitlines():
        raise SystemExit("native launcher did not identify its route or strict fallback policy")
    if args.surface:
        required.append(rf"surface={args.surface} ")
    if result.returncode or not all(re.search(pattern, out) for pattern in required):
        raise SystemExit("native form did not submit a GPU frame and activate its real button")
    flat = run(runner, SOURCE.with_name("native_scene25d.mui"))
    flat_out = flat.stdout + flat.stderr
    print(flat_out, end="")
    if flat.returncode or not all(re.search(pattern, flat_out) for pattern in required):
        raise SystemExit("the native launcher did not submit the 2.5D projection")
    if args.camera and "surface=wayland " in out:
        parser.error("--camera requires a mapped Wayland surface; use the visible camera example")
    if args.camera:
        submitted = re.search(r"submitted=(\d+)", flat_out)
        if not submitted or int(submitted[1]) < 2:
            raise SystemExit("2.5D camera action did not redraw the viewport")
        scene = SOURCE.with_name("native_scene3d_camera.mui")
        interactive = run(runner, scene)
        out = interactive.stdout + interactive.stderr
        print(out, end="")
        frames = re.search(r"submitted=(\d+)", out)
        if (interactive.returncode or not frames or int(frames[1]) < 2
                or "native-probe ok events=1" not in out):
            raise SystemExit("native camera signal did not redraw after the button event")
        # Translation is a separate path from orientation. Keep exactly one
        # bound camera field to prove a change in position submits a frame.
        with tempfile.TemporaryDirectory(prefix="mocida-native-camera-") as tmp:
            translated = pathlib.Path(tmp) / scene.name
            translated.write_text(scene.read_text(encoding="utf-8").replace(
                "yaw: heading", "camX: heading"), encoding="utf-8")
            moved = run(runner, translated)
            out = moved.stdout + moved.stderr
            print(out, end="")
            frames = re.search(r"submitted=(\d+)", out)
            if (moved.returncode or not frames or int(frames[1]) < 2
                    or not all(re.search(pattern, out) for pattern in required)):
                raise SystemExit("native camera translation did not redraw after the button event")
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
    if args.materials:
        for name in ("native_scene3d_gltf.mui", "native_sprite3d.mui", "native_scene3d_materials.mui"):
            fixture = SOURCE.with_name(name)
            result = run(runner, fixture)
            out = result.stdout + result.stderr
            print(out, end="")
            if result.returncode or not all(re.search(pattern, out) for pattern in required):
                raise SystemExit(f"native material scene did not submit a GPU frame: {name}")
        repeat = SOURCE.with_name("native_scene3d_obj_repeat.mui")
        result = run(runner, repeat)
        out = result.stdout + result.stderr
        print(out, end="")
        if result.returncode or not all(re.search(pattern, out) for pattern in required):
            raise SystemExit("concave OBJ, explicit MTL override and repeating atlas did not render")
        shader = SOURCE.with_name("native_scene3d_pixel.mui")
        result = run(runner, shader)
        out = result.stdout + result.stderr
        print(out, end="")
        if args.host == "win32":
            if result.returncode or not all(re.search(pattern, out) for pattern in required):
                raise SystemExit("native Direct3D 12 pixel expression did not render")
        elif result.returncode != 1 or "pixelShader requires Direct3D 12" not in out or "ui-backend=" in out:
            raise SystemExit("unsupported native custom shader did not fail before mount")
    if args.advanced:
        scenes = ["native_scene3d_skinned.mui", "native_scene3d_dynamic_shadows.mui", "native_scene3d_skinned_play.mui"]
        if args.host != "appkit":
            scenes.extend(["native_scene3d_pbr.mui", "native_scene3d_pbr_maps.mui",
                           "native_scene3d_obj_roughness.mui"])
        if args.host == "win32":
            scenes.append("native_scene3d_programs.mui")
        for name in scenes:
            result = run(runner, SOURCE.with_name(name))
            out = result.stdout + result.stderr
            print(out, end="")
            frames = re.search(r"submitted=(\d+)", out)
            if result.returncode or not frames or not all(re.search(pattern, out) for pattern in required):
                raise SystemExit(f"native advanced scene did not submit a frame: {name}")
            if (args.surface != "wayland"
                    and (name in scenes[:2] or name == "native_scene3d_obj_roughness.mui")
                    and int(frames[1]) < 2):
                raise SystemExit(f"native advanced scene did not update after the control event: {name}")
    # Unsupported effects must reject the whole scene before the host starts.
    source = SOURCE.read_text(encoding="utf-8")
    cases = (
        ('mode: "3d"', 'mode: "unknown"', "needs mode"),
        ('shader: "unlit"', 'shader: "custom-sepia"', "needs mode"),
        ('shader: "unlit"', 'shader: "unlit", msaa: 3', "msaa needs a literal 1, 2 or 4"),
        ('shader: "unlit"', 'shader: "unlit", nearZ: 500, farZ: 50', "nearZ and farZ must satisfy"),
        ('z: -250', 'z: -250, normal: "normal.png"', "native OBJ normal maps require shader: pbr"),
        ('#101828', '#1018287f', "must be an opaque hex color"),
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
    print("passed: composed Scene3D, native button, 2.5D viewport and strict scene rejection")


if __name__ == "__main__":
    verify()
