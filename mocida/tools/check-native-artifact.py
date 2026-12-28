#!/usr/bin/env python3
"""Smoke-test the shipped standalone MUI executable, not only its C ABI."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
FORBIDDEN = re.compile(
    r"\b(?:lib)?SDL(?:[0-9][a-z0-9_-]*|_[a-z0-9_-]+)?[.-]"
    r"|\b(?:lib)?mocida\.(?:dll|dylib|so)(?:\b|\.)",
    re.IGNORECASE,
)


def run(argv, expected_code=0, env=None):
    result = subprocess.run(
        argv, text=True, encoding="utf-8", errors="replace",
        capture_output=True, timeout=45, env=env, cwd=ROOT,
    )
    output = result.stdout + result.stderr
    print(output, end="" if output.endswith("\n") else "\n")
    if result.returncode != expected_code:
        raise RuntimeError(f"{argv[0]} returned {result.returncode}, expected {expected_code}")
    return output


def check(executable, backend, pe_inspector):
    if backend == "win32":
        imports = run([pe_inspector, "--coff-imports", str(executable)])
        if not re.search(r"Name:\s*USER32\.dll\b", imports, re.IGNORECASE):
            raise RuntimeError("Windows import table is missing USER32.dll")
    elif backend == "appkit":
        imports = run(["otool", "-L", str(executable)])
        if "AppKit.framework" not in imports:
            raise RuntimeError("Missing AppKit linkage")
    else:
        imports = run(["ldd", str(executable)])
        if "libgtk-3.so" not in imports or "not found" in imports:
            raise RuntimeError("Missing or unresolved GTK linkage")
    if match := FORBIDDEN.search(imports):
        raise RuntimeError(f"Standalone MUI links a forbidden library: {match[0]}")

    env = os.environ.copy()
    for name in (
        "MOCIDA_SCRIPT", "MOCIDA_CONTROL", "MOCIDA_WINDOW_DISPLAY",
        "MOCIDA_WINDOW_MINIMIZED", "MOCIDAD_BENCH_SCREEN",
    ):
        env.pop(name, None)
    # C host activation gives a real button event. This deliberately doesn't
    # claim keyboard, pointer, pixel, GPU or actual game-service coverage.
    for name in (
        "native_controls", "native_scroll_tabs", "native_nested_scroll",
        "native_studio", "native_textarea", "native_field_settings",
        "native_dynamic_tabs", "native_grids_and_lists", "native_dialog",
        "native_layers", "native_tab_canvas", "native_material_regions",
        "native_gestures", "native_mouse_events", "native_material_backdrop",
        "native_file_drop", "native_aliases", "native_moving_glass",
        "native_radio_choices", "native_navigation_actions",
        "native_switch", "native_webgpu", "native_artwork", "native_links", "native_popup",
    ):
        output = run([str(executable), "--native-probe", f"mui/examples/{name}.mui"], env=env)
        if f"mui-native: ui-backend={backend}\n" not in output:
            raise RuntimeError(f"{name}: expected {backend} backend")
        if name == "native_material_regions":
            # Animated swatches live on a canvas with no stock button. Also run
            # the platform region version to exercise its native button callback.
            if "mui-native: native-probe ok events=0\n" not in output:
                raise RuntimeError(f"{name}: composed canvas did not render")
            fixture = ROOT / f"mui/examples/{name}.mui"
            regions = fixture.read_text(encoding="utf8").replace('effect: "liquid-metal"', 'method: "liquid-metal"')
            with tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "regions.mui"
                path.write_text(regions, encoding="utf8")
                output = run([str(executable), "--native-probe", str(path)], env=env)
        if "mui-native: native-probe ok events=1\n" not in output:
            raise RuntimeError(f"{name}: expected one successful button event")
    # Unknown layouts also fail in the future, even when all current SDL names
    # have a native route. Avoid using a feature from the parity roadmap here.
    output = run([
        str(executable), "--native-probe", "mocida/tests/fixtures/strict_unsupported.mui",
    ], expected_code=1, env=env)
    if (
        "native UI unavailable: unsupported native component: UnknownNativeParityWidget"
        not in output or "ui-backend=" in output
    ):
        raise RuntimeError("Unsupported form did not fail before opening a native window")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--backend", required=True, choices=("win32", "appkit", "gtk3"))
    parser.add_argument("--pe-inspector", default="llvm-readobj")
    args = parser.parse_args()
    try:
        executable = args.executable.resolve(strict=True)
        # Do not allow DLLs/SOs in the hybrid build directory to satisfy this
        # smoke test. Ship only the artifact (and rely on OS dependencies).
        with tempfile.TemporaryDirectory(prefix="mocida-native-artifact-") as directory:
            isolated = Path(directory) / executable.name
            shutil.copy2(executable, isolated)
            check(isolated, args.backend, args.pe_inspector)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
        sys.exit(f"check-native-artifact: {exc}")


if __name__ == "__main__":
    main()
