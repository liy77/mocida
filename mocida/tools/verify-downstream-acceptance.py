#!/usr/bin/env python3
"""Drive a fictional settings/preview workflow through genuine SDL and strict Win32 hosts."""
import argparse
import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess as SP
import tempfile

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parents[1]
FIXTURE = ROOT / "mui/examples/native_downstream_acceptance.mui"
TITLE = "Mocida - Range Lab acceptance"
PROFILE = "Árvore 7"
ASSETS = (
    "assets/native-studio/orbit.png",
    "assets/native-studio/Orbitron-Medium.ttf",
    "assets/native_scene3d_probe.obj",
)

# Reuse the known PID-scoped Win32 guard and message timeout. We don't use
# desktop-wide input, clipboard, foreground activation, or user windows.
existing = runpy.run_path(str(TOOLS / "verify-ui-layout.py"))
Win32, require, environment = (existing[key] for key in ("Win32", "require", "environment"))


def state(profile="Field", page=0, yaw=0, calibrated=0, applied=0):
    return (f"STATE: {profile} | tab {page} | yaw {yaw} | "
            f"calibrated {calibrated} | applied {applied}")


def run_sdl(exe, temp, capture):
    program = [
        "wait 350",
        f'waitfor "{state()}" 5000',
        'expect img:~"orbit.png"',
        'expect-not "Calibrate input"',
        'find type:scene3d',
        'find type:image',
        *(['shot before.png'] if capture else []),
        'click "Look right"',
        f'waitfor "{state(yaw=12)}"',
        *(['shot after.png'] if capture else []),
        'click type:tabbar',
        f'waitfor "{state(page=1, yaw=12)}"',
        'scroll type:scroll -10',
        'waitfor "Calibrate input"',
        'click "Calibrate input"',
        f'waitfor "{state(page=1, yaw=12, calibrated=1)}"',
        'click type:textfield',
        'key ctrl+a',
        f'text {PROFILE}',
        f'waitfor "{state(PROFILE, 1, 12, 1)}"',
        'click "Apply profile"',
        f'waitfor "{state(PROFILE, 1, 12, 1, 1)}"',
        'quit',
    ]
    # The harness runs against a temporary copy and never writes into repo
    # fixtures, real games, or user's default capture folder.
    script = temp / "workflow.smoke"
    script.write_text("\n".join(program) + "\n", encoding="utf-8")
    env = environment()
    env["MOCIDA_SCRIPT"] = str(script)
    run = SP.run([str(exe), "--ui-backend", "sdl", FIXTURE.name], cwd=temp, env=env,
                 capture_output=True, encoding="utf-8", errors="replace",
                 timeout=50, creationflags=SP.CREATE_NO_WINDOW)
    log = run.stderr + run.stdout
    require(run.returncode == 0 and "ui-backend=sdl" in log and "[mocida.script] bye" in log, log)
    require(not re.search(r"\[mocida.script\] (?:FAIL|\d+ failure)", log), log)
    require("Mesh3D loaded 'assets/native_scene3d_probe.obj'" in log and
            re.search(r"Scene3D .*meshes=2", log),
            "SDL did not load and render the authored OBJ plus primitive:\n" + log)
    final = state(PROFILE, 1, 12, 1, 1)
    require(f'ok "{final}" shown' in log, "SDL final UI state was not asserted:\n" + log)
    renderer = re.search(r"SDL renderer:\s*(\w+)", log)
    return final, renderer.group(1) if renderer else None, log


class Native(Win32):
    def __init__(self, proc):
        super().__init__(proc)
        self.parent = C.windll.user32.GetParent
        self.parent.restype = W.HWND
        self.parent.argtypes = [W.HWND]

    def walk(self, window):
        require(self.owns(window), "unknown fixture window")
        result = []

        @self.visit
        def visit(child, _):
            if self.owns(child):
                kind = C.create_unicode_buffer(128)
                self.GetClassNameW(child, kind, len(kind))
                result.append((child, kind.value.lower()))
            return True

        self.EnumChildWindows(window, visit, 0)
        return result

    def text(self, hwnd):
        text = C.create_unicode_buffer(2048)
        self.send(hwnd, 0x000D, len(text), C.addressof(text))  # WM_GETTEXT
        return text.value

    def window_rect(self, hwnd):
        return self.rect(self.GetWindowRect, hwnd)

    def one(self, children, cls, label=None):
        matches = [hwnd for hwnd, kind in children if kind == cls
                   and (label is None or self.text(hwnd) == label)]
        require(len(matches) == 1, f"expected one {cls} {label or ''}, got {len(matches)}")
        return matches[0]


def run_native(exe, temp):
    args = [str(exe), FIXTURE.name]
    with SP.Popen(args, env=environment(), cwd=temp, stdout=SP.PIPE, stderr=SP.STDOUT,
                  encoding="utf-8", errors="replace", creationflags=SP.CREATE_NO_WINDOW) as proc:
        try:
            host = Native(proc)
            window = host.wait(TITLE)
            children = host.walk(window)
            summary = host.one(children, "static", state())

            def expect(profile="Field", page=0, yaw=0, calibrated=0, applied=0):
                wanted = state(profile, page, yaw, calibrated, applied)
                require(host.text(summary) == wanted, f"Win32: wanted {wanted!r}, got {host.text(summary)!r}")

            look = host.one(children, "button", "Look right")
            tab = host.one(children, "systabcontrol32")
            calibration = host.one(children, "button", "Calibrate input")
            clip = host.parent(calibration)
            require(host.owns(clip) and clip != window, "calibration isn't a child of the scroll viewport")
            button = host.one(children, "button", "Apply profile")
            edit = host.one(children, "edit")

            # Actual HWND event handlers; no signal/model writes or SendInput.
            expect()
            clip_before = host.window_rect(clip)
            off = host.window_rect(calibration)
            require(off.top >= clip_before.bottom, "Win32 calibration starts outside scroll clip")
            host.send(look, 0x00F5)  # BM_CLICK
            expect(yaw=12)
            host.send(tab, 0x0100, 0x27)  # WM_KEYDOWN VK_RIGHT, handled by native tab
            expect(page=1, yaw=12)
            host.send(clip, 0x0115, 7)  # WM_VSCROLL SB_BOTTOM
            clip_after = host.window_rect(clip)
            on = host.window_rect(calibration)
            require(clip_after.top <= on.top < on.bottom <= clip_after.bottom,
                    "Win32 scroll didn't bring the entire calibration button into view")
            host.send(calibration, 0x00F5)
            expect(page=1, yaw=12, calibrated=1)
            host.send(edit, 0x00B1, 0, -1)  # EM_SETSEL all
            replacement = C.create_unicode_buffer(PROFILE)
            host.send(edit, 0x00C2, 1, C.addressof(replacement))  # EM_REPLACESEL + EN_CHANGE
            require(host.text(edit) == PROFILE, "native Unicode edit failed")
            expect(PROFILE, 1, 12, 1)
            host.send(button, 0x00F5)
            expect(PROFILE, 1, 12, 1, 1)

            final = host.text(summary)
            require(host.owns(window) and host.PostMessageW(window, 0x0010, 0, 0),
                    "could not close fixture process")  # WM_CLOSE
            log = proc.communicate(timeout=8)[0]
            require(proc.returncode == 0 and "mui-native: ui-backend=win32" in log and "ui-backend=sdl" not in log,
                    log)
            return final, log
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)


def probe_scene(exe, temp):
    run = SP.run([str(exe), "--native-probe", FIXTURE.name], cwd=temp, env=environment(),
                 capture_output=True, encoding="utf-8", errors="replace",
                 timeout=30, creationflags=SP.CREATE_NO_WINDOW)
    log = run.stderr + run.stdout
    count = re.search(r"native Scene3D: submitted=(\d+)\b", log)
    require(run.returncode == 0 and "mui-native: native-probe ok events=1" in log and
            "mui-native: ui-backend=win32" in log and count and int(count.group(1)) >= 2,
            "Win32 did not submit both the initial frame and a new camera frame:\n" + log)
    return int(count.group(1)), log


def verify_missing_assets(exe, temp):
    logs = {}
    for missing in ASSETS:
        # Separate test-only copy; do not remove or edit any real project asset.
        with tempfile.TemporaryDirectory(dir=temp, prefix="missing-asset-") as candidate:
            test = Path(candidate)
            shutil.copy2(temp / FIXTURE.name, test / FIXTURE.name)
            for name in ASSETS:
                if name != missing:
                    (test / name).parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(temp / name, test / name)
            run = SP.run([str(exe), "--native-probe", FIXTURE.name], cwd=test, env=environment(),
                         capture_output=True, encoding="utf-8", errors="replace",
                         timeout=20, creationflags=SP.CREATE_NO_WINDOW)
            log = run.stderr + run.stdout
            require(run.returncode == 1 and "native UI unavailable" in log and
                    "ui-backend=" not in log and Path(missing).name in log,
                    f"missing {missing} didn't fail closed before mount:\n{log}")
            logs[missing] = log
    return logs


def snapshot_stats(temp, sdl_log):
    from PIL import Image, ImageChops  # optional diagnostic, not required for semantic checks
    coords = re.search(r"\[mocida.script\] \d+ scene3d @ (\d+),(\d+) (\d+)x(\d+)", sdl_log)
    photo = re.search(r"\[mocida.script\] \d+ image .* @ (\d+),(\d+) (\d+)x(\d+)", sdl_log)
    require(coords and photo, "SDL scene/image rectangles not observed")

    with Image.open(temp / "before.png") as first, Image.open(temp / "after.png") as last:
        require(first.size == last.size, f"unexpected SDL bounds: {first.size}, {last.size}")
        sx, sy = first.width / 640, first.height / 784
        require(.75 <= sx <= 4 and .75 <= sy <= 4, f"unexpected SDL scale: {sx}, {sy}")

        def rect(match):
            x, y, w, h = map(int, match.groups())
            bounds = (round(x * sx), round(y * sy), round((x + w) * sx), round((y + h) * sy))
            require(0 <= bounds[0] < bounds[2] <= first.width and
                    0 <= bounds[1] < bounds[3] <= first.height, f"invalid cropped bounds: {bounds}")
            return bounds

        def rgb_bytes(image):
            image = image.convert("RGB").tobytes()
            return zip(image[::3], image[1::3], image[2::3])

        roi = rect(coords)
        diff = ImageChops.difference(first.convert("RGB").crop(roi), last.convert("RGB").crop(roi))
        changed = sum(pixel != (0, 0, 0) for pixel in rgb_bytes(diff))
        image_count = len(set(rgb_bytes(first.crop(rect(photo)))))
        require(changed > 100 and image_count > 64,
                f"SDL image or camera changes weren't rendered ({changed} vs {image_count})")
        return {"scene_pixels_changed": changed, "image_roi_distinct_colors": image_count,
                "resolution": list(first.size), "scene_roi": list(roi)}


def bytes_hash(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_pe(exe, inspector):
    result = SP.run([inspector, "--coff-imports", str(exe)], check=True,
                    capture_output=True, text=True, timeout=20, creationflags=SP.CREATE_NO_WINDOW)
    imports = [name.lower() for name in re.findall(r"^  Name:\s*([^\s]+)", result.stdout, re.M)]
    require("user32.dll" in imports and "d3d12.dll" in imports, "strict executable lacks Win32 or D3D12 imports")
    require(not any(name.startswith("sdl") or name == "mocida.dll" for name in imports),
            f"strict executable isn't SDL-free: {imports}")
    return sorted(imports)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sdl", type=Path, required=True, help="Hybrid mui-dev.exe for the SDL route")
    ap.add_argument("--native", type=Path, required=True, help="SDL-free mui-native.exe with native-scene3d")
    ap.add_argument("--artifacts", type=Path, help="New or empty report folder; SDL readbacks need Pillow")
    ap.add_argument("--pe-inspector", default=shutil.which("llvm-readobj"),
                    help="Optional LLVM llvm-readobj executable for a standalone direct-import check")
    args = ap.parse_args()
    require(os.name == "nt", "Windows is required for the current PID-scoped native driver")
    sdl, native = args.sdl.resolve(strict=True), args.native.resolve(strict=True)
    require(sdl.name.lower() == "mui-dev.exe" and native.name.lower() == "mui-native.exe",
            "pass the actual hybrid and standalone launchers")
    assets = {name: FIXTURE.parent / name for name in ASSETS}
    dlls = {name: sdl.with_name(name) for name in ("mocida.dll", "SDL3.dll", "SDL3_ttf.dll", "SDL3_image.dll")}
    inputs = [FIXTURE, sdl, native, *assets.values(), *(p for p in dlls.values() if p.exists())]
    hashes = {p: bytes_hash(p) for p in inputs}
    imports = check_pe(native, args.pe_inspector) if args.pe_inspector else None
    with tempfile.TemporaryDirectory(prefix="mocida-native-acceptance-") as directory:
        temp = Path(directory)
        shutil.copy2(FIXTURE, temp / FIXTURE.name)
        for name in ASSETS:
            (temp / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(FIXTURE.parent / name, temp / name)
        for original in (FIXTURE, *assets.values()):
            require(hashes[original] == bytes_hash(temp / original.relative_to(FIXTURE.parent)),
                    f"fixture copy mismatch: {original.name}")
        sdl_state, renderer, sdl_log = run_sdl(sdl, temp, bool(args.artifacts))
        native_state, native_log = run_native(native, temp)
        submissions, probe_log = probe_scene(native, temp)
        missing = verify_missing_assets(native, temp)
        require(sdl_state == native_state, f"state mismatch: SDL={sdl_state}; Win32={native_state}")
        require(all(before == bytes_hash(path) for path, before in hashes.items()),
                "input files changed during the run; repeat with stable binaries and fixture")
        report = {
            "verified_state": native_state,
            "sdl_renderer": renderer,
            "native_scene_probe_submissions": submissions,
            "native_missing_assets_rejected": list(missing),
            "fixture_sha256": hashes[FIXTURE],
            "asset_sha256": {name: hashes[path] for name, path in assets.items()},
            "executable_sha256": {"sdl": hashes[sdl], "native": hashes[native]},
            "sdl_dll_sha256": {name: hashes[path] for name, path in dlls.items() if path in hashes},
            "native_direct_imports": imports,
        }
        if args.artifacts:
            folder = args.artifacts.resolve()
            require(not folder.exists() or (folder.is_dir() and not any(folder.iterdir())),
                    "artifact folder must be new or empty")
            report["sdl_capture"] = snapshot_stats(temp, sdl_log)
            folder.mkdir(parents=True, exist_ok=True)
            for name in ("before.png", "after.png"):
                shutil.copy2(temp / name, folder / name)
            for name, contents in (("sdl.log", sdl_log), ("native.log", native_log), ("probe.log", probe_log)):
                (folder / name).write_text(contents, encoding="utf-8")
            (folder / "missing-assets.log").write_text(
                "\n".join(f"{name}\n{output}" for name, output in missing.items()), encoding="utf-8")
            (folder / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n",
                                                 encoding="utf-8")
        print(json.dumps(report, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
