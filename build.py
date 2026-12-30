#!/usr/bin/env python3
"""Build the platform C SDK, the native MocidaUI hosts or the browser playground."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
CDIR = ROOT / "mocida"
RSDIR = ROOT / "mocida-rs"
HOSTS = ("mui-dev", "mui-native", "mui-signal-host")


class TaskError(Exception):
    pass


def run(*args, **kwargs):
    print("+", *args, flush=True)
    subprocess.run(args, cwd=ROOT, check=True, **kwargs)


def desktop(args):
    cfg = args.config.capitalize()
    scene = not args.ui_only
    webview = os.environ.get("MOCIDA_NATIVE_WEBVIEW") == "1"
    variant = cfg + ("-3d" if scene else "") + ("-webview" if webview else "")
    build = ROOT / "build" / "desktop" / variant
    target = Path(os.environ.get("CARGO_TARGET_DIR", RSDIR / "target")).resolve()
    testing = args.task == "test"
    run("cmake", "-S", CDIR, "-B", build, f"-DCMAKE_BUILD_TYPE={cfg}",
        "-DMOCIDA_SCENE3D=" + ("ON" if scene else "OFF"),
        "-DMOCIDA_NATIVE_WEBVIEW=" + ("ON" if webview else "OFF"),
        "-DMOCIDA_WEBVIEW2_NUGET_DIR=" + os.environ.get("MOCIDA_WEBVIEW2_NUGET_DIR", ""),
        "-DMOCIDA_NATIVE_UI=ON", "-DMOCIDA_BUILD_TESTS=" + ("ON" if testing else "OFF"))
    if args.task == "setup":
        return
    run("cmake", "--build", build, "--config", cfg, "--parallel", str(args.jobs))
    if testing:
        run("ctest", "--test-dir", build, "-C", cfg, "--output-on-failure", "--no-tests=error")
    # Use the installed layout on single- and multi-configuration generators.
    sdk = build / "sdk"
    run("cmake", "--install", build, "--prefix", sdk, "--config", cfg)
    if args.task == "c":
        print(f"Native C SDK: {sdk}")
        return
    env = dict(os.environ, MOCIDA_INCLUDE_DIR=str(CDIR / "src" / "headers"),
               MOCIDA_LIB_NAME="mocida_native", MOCIDA_LIB_DIR=str(sdk / "lib"),
               CARGO_TARGET_DIR=str(target))
    if sys.platform == "win32":
        env.setdefault("LIBCLANG_PATH", str(Path(env.get("ProgramFiles", "C:/Program Files")) / "LLVM/bin"))
    features = []
    if scene:
        env["MOCIDA_NATIVE_SCENE3D_LIB_DIR"] = str(sdk / "lib")
        if sys.platform == "linux":
            env["MOCIDA_NATIVE_SCENE3D_WAYLAND"] = "1"
        features.extend(["--features", "native-scene3d"])
    bins = [arg for name in HOSTS for arg in ("--bin", name)]
    run("cargo", "build", "--locked", "--manifest-path", RSDIR / "Cargo.toml",
        "-p", "mui-dev", "--profile", "native", "-j", str(args.jobs), *features, *bins, env=env)
    dest = sdk / "bin"
    dest.mkdir(exist_ok=True)
    for name in HOSTS:
        binary = name + (".exe" if sys.platform == "win32" else "")
        shutil.copy2(target / "native" / binary, dest)
    if args.task in ("test", "package"):
        backend = {"win32": "win32", "darwin": "appkit", "linux": "gtk3"}[sys.platform]
        runner = dest / ("mui-native.exe" if sys.platform == "win32" else "mui-native")
        tool = ["--pe-inspector", str(Path(env["LIBCLANG_PATH"]) / "llvm-readobj.exe")] if sys.platform == "win32" else []
        run(sys.executable, CDIR / "tools/check-native-artifact.py", runner, "--backend", backend, *tool)
        # Exercise the installed SDK, including the exact preview binary that ships.
        test = build / ("preview-tests.exe" if sys.platform == "win32" else "preview-tests")
        env["CARGO_MANIFEST_DIR"] = str(RSDIR / "mui-dev")
        env["CARGO_BIN_EXE_mui-dev"] = str(dest / ("mui-dev.exe" if sys.platform == "win32" else "mui-dev"))
        run("rustc", "--test", "--edition", "2021", RSDIR / "mui-dev/tests/native_controls.rs",
            "-o", test, env=env)
        run(test, "--include-ignored")
    if args.task == "package":
        import platform
        shutil.copy2(ROOT / "LICENSE.md", sdk)
        shutil.copytree(CDIR / "licenses", sdk / "licenses", dirs_exist_ok=True)
        archive = ROOT / "build" / f"mocida-{sys.platform}-{platform.machine().lower()}"
        print(shutil.make_archive(str(archive), "zip", sdk))
    print(f"Native SDK: {sdk}")


def package_mui_examples(examples: Path, out: Path):
    """Ship the same fixtures exercised by check-mui-web."""
    names = sorted(p.stem for p in examples.glob("*.mui"))
    for name in names:
        shutil.copy2(examples / f"{name}.mui", out)
    shutil.copy2(examples / "native_webgpu.mui", out / "app.mui")
    shutil.copy2(examples / "native_gpu_studio.mui", out / "studio.mui")
    shutil.copytree(examples / "assets", out / "assets", dirs_exist_ok=True)
    (out / "examples.json").write_text(json.dumps(names, indent=2) + "\n", encoding="utf-8", newline="\n")


def task_mui_web(opts):
    """Build the single-document MUI browser module and its shell."""
    if not shutil.which("emcmake") or not shutil.which("emcc"):
        raise TaskError("Activate emsdk before building mui-web.")
    if not shutil.which("ninja"):
        raise TaskError("mui-web requires Ninja.")
    build = ROOT / "build" / "mui-web"
    lib = build / "native"
    out = build / "dist"
    out.mkdir(parents=True, exist_ok=True)
    target = "wasm32-unknown-emscripten"
    env = os.environ.copy()
    env.update(MOCIDA_INCLUDE_DIR=str(CDIR / "src" / "headers"),
               MOCIDA_LIB_DIR=str(lib), MOCIDA_LIB_NAME="mocida_native",
               MOCIDA_STATIC="1", CARGO_TARGET_DIR=str(build / "cargo"))
    flags = ["-sALLOW_MEMORY_GROWTH=1", "-sMODULARIZE=1", "-sEXPORT_ES6=1",
             "-sENVIRONMENT=web", "-sEXPORTED_RUNTIME_METHODS=cwrap,FS,HEAPU8", "-sFORCE_FILESYSTEM=1",
             "-sEXPORTED_FUNCTIONS=_main,_mui_mount,_mui_event,_mui_resize,_mui_density,_mui_resources,_mui_material,_mui_bridge_take,_mui_bridge_reply",
             "-sEXIT_RUNTIME=0", "-sSTACK_SIZE=2097152"]
    # The browser artifact is public. Avoid embedding the builder's home
    # directory in Rust panic messages when packaging the Pages runtime.
    rustflags = ["-Clink-arg=" + flag for flag in flags]
    home = str(Path.home())
    if not any(c.isspace() for c in home):
        rustflags.append(f"--remap-path-prefix={home}=/home/build")
    env["CARGO_TARGET_WASM32_UNKNOWN_EMSCRIPTEN_RUSTFLAGS"] = " ".join(rustflags)
    try:
        subprocess.run(["emcmake", "cmake", "-G", "Ninja", "-S", str(CDIR / "src" / "native"),
                        "-B", str(lib), "-DMOCIDA_NATIVE_UI=OFF", "-DCMAKE_BUILD_TYPE=Release"],
                       check=True, env=env)
        subprocess.run(["cmake", "--build", str(lib)], check=True, env=env)
        subprocess.run(["cargo", "build", "-p", "mui-dev", "--bin", "mui-web",
                        "--features", "webgpu", "--target", target, "--profile", "native"],
                       cwd=RSDIR, check=True, env=env)
        artifacts = build / "cargo" / target / "native"
        # Emscripten emits CRLF on Windows. Keep the checked-in runtime portable.
        js = (artifacts / "mui-web.js").read_bytes().replace(b"\r\n", b"\n")
        (out / "mui-web.js").write_bytes(js)
        # Emscripten uses rustc's crate identifier for the companion file.
        shutil.copy2(artifacts / "mui_web.wasm", out)
        if opts.update_site:
            for name in ("mui-web.js", "mui_web.wasm"):
                shutil.copy2(out / name, ROOT / "site/runtime" / name)
        shutil.copy2(ROOT / "LICENSE.md", out)
        shutil.copy2(CDIR / "licenses" / "Rune-MIT.txt", out)
        for file in (RSDIR / "mui-dev" / "web").glob("*"):
            if file.is_file():
                shutil.copy2(file, out)
        package_mui_examples(ROOT / "mui" / "examples", out)
    except (OSError, subprocess.CalledProcessError) as error:
        raise TaskError(str(error)) from error
    print("Serve with python build.py serve (add --allow lan or --tunnel to share)")


def task_serve(argv):
    """Serve the browser build; mui-serve owns the access and tunnel options."""
    node = shutil.which("node")
    if not node:
        sys.exit("build: serve requires Node.js 18 or later")
    try:
        sys.exit(subprocess.run([node, CDIR / "tools" / "mui-serve.mjs", *argv]).returncode)
    except KeyboardInterrupt:
        sys.exit(130)


def main():
    if sys.argv[1:2] == ["serve"]:
        task_serve(sys.argv[2:])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("task", nargs="?", default="all",
                        choices=["all", "c", "rust", "setup", "test", "package", "mui-web", "serve"])
    parser.add_argument("--update-site", action="store_true", help="publish the built browser runtime to site/runtime")
    parser.add_argument("--ui-only", action="store_true", help="omit the platform 3D library")
    parser.add_argument("--config", choices=["release", "debug"], default="release")
    parser.add_argument("-j", "--jobs", type=int, default=min(os.cpu_count() or 2, 6))
    args = parser.parse_args()
    if args.update_site and args.task != "mui-web":
        parser.error("--update-site requires mui-web")
    if args.jobs < 1:
        parser.error("jobs must be positive")
    try:
        if args.task == "mui-web":
            task_mui_web(args)
        else:
            desktop(args)
    except (OSError, TaskError, subprocess.CalledProcessError) as exc:
        sys.exit(f"build: {exc}")


if __name__ == "__main__":
    main()
