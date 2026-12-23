#!/usr/bin/env python3
"""
Mocida monorepo build orchestrator (Turbo-style task runner).

One command to build the whole monorepo. Models the two packages as a small
task graph with an explicit dependency edge, like a decent JS monorepo runner
(turbo / nx):

        setup ---.
                 v
                 c  -->  rust        (rust links the C lib, so c runs first)

Tasks:
  setup   Bootstrap deps into mocida/ (tools, vcpkg+curl, SDL*, mimalloc).
          Delegates to mocida/setup.py (cross-platform).
  c       Build the C toolkit (mocida/) via build.bat (Windows) or build.sh.
  rust    Build the Rust workspace (mocida-rs/) via cargo, wiring the
          MOCIDA_* FFI env vars to the C build outputs.
  all     c -> rust   (default)
  clean   Wipe the C build dir for this config + cargo clean.
  env     Publish MOCIDA_INCLUDE_DIR / MOCIDA_LIB_DIR to the PERSISTENT
          system environment, cross-platform (Win registry / ~/.mocida.env).

Incremental caching is delegated to the real engines (Ninja for C, cargo for
Rust) - same model Turbo uses: the orchestrator owns the graph, the tools own
the per-file cache. A C task whose lib timestamp did not move is CACHED.

Usage:
  python build.py                       # debug build of everything
  python build.py all --config release  # optimised build of C + Rust
  python build.py c --force             # clean rebuild of just the C lib
  python build.py rust                  # rebuild Rust against the current C lib
  python build.py setup                 # first-time machine bootstrap (Windows)
  python build.py env                   # persist MOCIDA_* to the system env
  python build.py clean
"""

import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import time
from pathlib import Path

# --- locations ----------------------------------------------------------
ROOT = Path(__file__).resolve().parent
CDIR = ROOT / "mocida"        # C toolkit package
RSDIR = ROOT / "mocida-rs"    # Rust workspace package

# --- platform detection -------------------------------------------------
_SYS = platform.system()
if _SYS == "Windows":
    PLATFORM = "win32"
elif _SYS == "Darwin":
    PLATFORM = "darwin"
else:
    PLATFORM = "linux"

# --- task-graph dependency edges (who must run before whom) -------------
DEPENDS = {
    "mui-web": [],
    "setup": [],
    "c": [],
    "rust": ["c"],
    "clean": [],
    "env": [],
    "all": ["c", "rust"],
}

# --- colored output -----------------------------------------------------
def _supports_color():
    if os.environ.get("NO_COLOR"):
        return False
    if not sys.stdout.isatty():
        return False
    if _SYS == "Windows":
        os.system("")  # enable ANSI VT processing on Windows 10+ consoles
    return True

_COLOR = _supports_color()


def _c(text, code):
    return f"\033[{code}m{text}\033[0m" if _COLOR else text


# Verbosity: by default the orchestrator only shows phase headers, the C
# progress bar, errors and the summary. --verbose adds command echoes, the
# FFI wiring notes, full compiler warnings and cargo's per-crate log.
VERBOSE = False


def head(msg):
    print(_c(f"\n| {msg}", "36"))            # cyan


def run_line(msg):
    if VERBOSE:
        print(_c(f"  > {msg}", "37"))        # white


def note(msg):
    if VERBOSE:
        print(_c(f"    {msg}", "90"))        # bright black


# --- results bookkeeping ------------------------------------------------
RESULTS = []  # list of dicts: task, status, ms, detail


def add_result(task, status, ms, detail=""):
    RESULTS.append({"task": task, "status": status, "ms": int(ms), "detail": detail})


class TaskError(Exception):
    pass


# --- helpers ------------------------------------------------------------
def c_build_dir(cfg, shared=False, web=False):
    suffix = "-shared" if shared else ""
    if web:
        return CDIR / "build" / "wasm" / cfg
    return CDIR / "build" / PLATFORM / (cfg + suffix)


def libfile(shared):
    """Name of the artefact the consumer links against.

    On Windows a DLL build still emits an import lib named `mocida.lib`,
    so the filename is identical to the static archive — only the build
    dir differs. On Unix the shared build produces a `.dylib` / `.so`
    while the static build produces `libmocida.a`."""
    if PLATFORM == "win32":
        return "mocida.lib"
    if shared:
        return "libmocida.dylib" if PLATFORM == "darwin" else "libmocida.so"
    return "libmocida.a"


def cflag(cfg):
    return {"debug": "--debug",
            "release": "--release",
            "relwithdebinfo": "--relwithdebinfo"}[cfg]


def run_c_script(script_args):
    """Run mocida/build.py (the C package build) from inside mocida/.
    It creates build/<platform>/<config> relative to its own CWD, so the
    cwd MUST be mocida/."""
    cmd = [sys.executable, "build.py"] + script_args
    return subprocess.run(cmd, cwd=str(CDIR)).returncode


def mtime(path):
    return path.stat().st_mtime if path.exists() else None


# ========================================================================
#  TASK: setup
# ========================================================================
def task_setup(opts):
    head("setup - bootstrap dependencies into mocida/")
    t0 = time.perf_counter()
    script = CDIR / "setup.py"
    if not script.exists():
        raise TaskError(f"setup.py not found at {script}")
    run_line("python mocida/setup.py")
    code = subprocess.run([sys.executable, "setup.py"], cwd=str(CDIR)).returncode
    ms = (time.perf_counter() - t0) * 1000
    if code != 0:
        add_result("setup", "FAIL", ms, f"exit {code}")
        raise TaskError(f"setup failed (exit {code})")
    add_result("setup", "OK", ms)


# ========================================================================
#  TASK: c  (build the C toolkit via build.bat / build.sh)
# ========================================================================
def _run_c_pass(opts, shared):
    """Build the C toolkit once in one mode (static or shared).

    Returns the path to the produced link artefact. Raises TaskError on
    failure or if the expected artefact is missing."""
    mode = "shared" if shared else "static"
    lf = "libmocida.a" if opts.web else libfile(shared)
    lib = c_build_dir(opts.config, shared, web=opts.web) / lf
    prev = mtime(lib)

    flags = [cflag(opts.config), "--shared" if shared else "--static"]
    if opts.force:
        flags.append("--force")
    if opts.tests:
        flags.append("--tests")
    if opts.no_demo:
        flags.append("--no-demo")
    if opts.verbose:
        flags.append("--verbose")
    if opts.web:
        flags.append("--web")

    t0 = time.perf_counter()
    run_line(f"python mocida/build.py {' '.join(flags)}")
    code = run_c_script(flags)
    ms = (time.perf_counter() - t0) * 1000

    if code != 0:
        add_result(f"c:{mode}", "FAIL", ms, f"exit {code}")
        raise TaskError(f"C {mode} build failed (exit {code})")
    if not lib.exists():
        add_result(f"c:{mode}", "FAIL", ms, f"{lf} missing")
        raise TaskError(f"C {mode} build produced no {lf} at {lib}")

    cached = prev is not None and not opts.force and mtime(lib) == prev
    add_result(f"c:{mode}", "CACHED" if cached else "OK", ms, str(lib))
    return lib


def task_c(opts):
    head(f"c - build C toolkit (mocida/) [{PLATFORM}/{opts.config}]")
    script = CDIR / "build.py"
    if not script.exists():
        raise TaskError(f"build.py not found at {script}")

    # Build BOTH flavours: the shared DLL (what the Rust workspace links)
    # and the static archive (for C consumers / single-binary
    # distribution). They live in separate build dirs so neither
    # clobbers the other.
    _run_c_pass(opts, shared=False)
    if not opts.web:
        _run_c_pass(opts, shared=True)


# ========================================================================
#  TASK: rust  (cargo build, wired to the C outputs via MOCIDA_* env vars)
# ========================================================================
def task_rust(opts):
    head(f"rust - build Rust workspace (mocida-rs/) [{PLATFORM}/{opts.config}]")
    t0 = time.perf_counter()

    # The Rust workspace links the SHARED mocida on desktop: the DLL
    # self-contains SDL/ttf/image/mimalloc and exposes only mocida's C API
    # via the import lib, so there's no transitive-static-lib juggling and no
    # debug-CRT (/MDd vs Rust's /MD) conflict. The DLLs are staged next to the
    # built .exe by mocida-sys/build.rs.
    # FFI wiring consumed by mocida-rs/mocida-sys/build.rs. MOCIDA_LIB_NAME
    # stays the base name 'mocida' on every platform - build.rs adds the
    # lib prefix / .lib|.a suffix per linker convention.
    env = os.environ.copy()

    # For wasm32-unknown-emscripten we link the static archive produced by the
    # web C build; SDL and the Emscripten sysroot are linked through the target.
    if opts.web:
        libdir = CDIR / "build" / "wasm" / opts.config
        lib = libdir / "libmocida.a"
        env["MOCIDA_STATIC"] = "1"
    else:
        libdir = c_build_dir(opts.config, shared=True)
        lib = libdir / libfile(shared=True)
        env["MOCIDA_STATIC"] = "0"
    incdir = CDIR / "src" / "headers"
    sdlinc = CDIR / "SDL" / "include"

    if not lib.exists():
        raise TaskError(f"C lib not found at {lib} - run "
                        f"'python build.py c --config {opts.config}' first.")
    if not incdir.exists():
        raise TaskError(f"C headers not found at {incdir}")

    env["MOCIDA_INCLUDE_DIR"] = str(incdir.resolve())
    env["MOCIDA_LIB_DIR"] = str(libdir.resolve())
    env["MOCIDA_LIB_NAME"] = "mocida"
    if opts.web and PLATFORM == "darwin":
        # bindgen runs on the host and needs the host sysroot/target to find
        # system headers (e.g. <stdio.h>) when cargo targets wasm.
        try:
            sdk = subprocess.run(
                ["xcrun", "--show-sdk-path"],
                capture_output=True, text=True, check=True,
            ).stdout.strip()
            env["BINDGEN_EXTRA_CLANG_ARGS"] = (
                f"-isysroot {sdk} -target aarch64-apple-darwin"
            )
        except (subprocess.CalledProcessError, FileNotFoundError):
            pass
    if sdlinc.exists():
        env["SDL3_INCLUDE_DIR"] = str(sdlinc.resolve())

    note(f"MOCIDA_INCLUDE_DIR = {env['MOCIDA_INCLUDE_DIR']}")
    note(f"MOCIDA_LIB_DIR     = {env['MOCIDA_LIB_DIR']}")
    note(f"MOCIDA_STATIC      = {env['MOCIDA_STATIC']}")

    if opts.force:
        run_line("cargo clean")
        subprocess.run(["cargo", "clean"], cwd=str(RSDIR), env=env)

    if opts.web:
        # Emscripten link flags and SDL satellite libs that match the C web
        # build (consumed by emcc when cargo links the final wasm artefact).
        # libmocida.a itself is emitted by mocida-sys/build.rs; these are the
        # SDL/SDL_image/SDL_ttf static archives the C web build links.
        wasm_lib = CDIR / "build" / "wasm" / opts.config
        em_link_args = [
            "-fwasm-exceptions",
            "-sFETCH=1",
            "-sEXPORTED_RUNTIME_METHODS=['ccall','cwrap']",
            "-sALLOW_MEMORY_GROWTH=1",
            "-sINITIAL_MEMORY=128MB",
            "-sMAXIMUM_MEMORY=512MB",
            "-sSUPPORT_LONGJMP=wasm",
            str(wasm_lib / "SDL" / "libSDL3.a"),
            str(wasm_lib / "SDL_image" / "libSDL3_image.a"),
            str(wasm_lib / "SDL_image" / "external" / "libtiff" / "libtiff" / "libtiff.a"),
            str(wasm_lib / "SDL_image" / "external" / "libwebp" / "libwebpdemux.a"),
            str(wasm_lib / "SDL_image" / "external" / "libwebp" / "libwebp.a"),
            str(wasm_lib / "SDL_image" / "external" / "libwebp" / "libsharpyuv.a"),
            str(wasm_lib / "SDL_ttf" / "libSDL3_ttf.a"),
        ]
        rustflags = env.get("RUSTFLAGS", "")
        env["RUSTFLAGS"] = f"{rustflags} {' '.join(f'-C link-arg={a}' for a in em_link_args)}"

    cargo = ["cargo", "build"]
    if opts.web:
        cargo.extend(["--target", "wasm32-unknown-emscripten"])
    if opts.config != "debug":
        cargo.append("--release")
    if not opts.verbose:
        cargo.append("--quiet")   # only show errors; --verbose restores the log
    run_line(" ".join(cargo))
    code = subprocess.run(cargo, cwd=str(RSDIR), env=env).returncode
    ms = (time.perf_counter() - t0) * 1000

    if code != 0:
        add_result("rust", "FAIL", ms, f"exit {code}")
        raise TaskError(f"Rust build failed (exit {code})")
    add_result("rust", "OK", ms)


# ========================================================================
#  TASK: clean
# ========================================================================
def task_clean(opts):
    head(f"clean - wipe C build [{PLATFORM}/{opts.config}] + cargo clean")
    t0 = time.perf_counter()
    dirs_to_clean = []
    if opts.web:
        dirs_to_clean.append(c_build_dir(opts.config, web=True))
    else:
        dirs_to_clean.append(c_build_dir(opts.config))
        dirs_to_clean.append(c_build_dir(opts.config, shared=True))
    for cbuild in dirs_to_clean:
        if cbuild.exists():
            run_line(f"rm -rf {cbuild}")
            shutil.rmtree(cbuild, ignore_errors=True)
    if (RSDIR / "Cargo.toml").exists():
        run_line("cargo clean")
        subprocess.run(["cargo", "clean"], cwd=str(RSDIR))
    add_result("clean", "OK", (time.perf_counter() - t0) * 1000)


# ========================================================================
#  TASK: env  (publish MOCIDA_* to the PERSISTENT system environment)
# ========================================================================
# build.py's `rust` task only sets MOCIDA_INCLUDE_DIR / MOCIDA_LIB_DIR in the
# cargo subprocess env - those die with the process. The `env` task persists
# them cross-platform so any later shell / IDE / consumer build can find the
# SDK, mirroring what installer/installer.c does at install time:
#   Windows     - HKCU\Environment (per-user), broadcast WM_SETTINGCHANGE so
#                 new shells pick it up without a logout.
#   macOS/Linux - exports upserted into ~/.mocida.env, sourced from
#                 ~/.zshrc / ~/.bashrc / ~/.profile via an idempotent marker.
def _persist_env_windows(pairs):
    import winreg
    import ctypes
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, "Environment", 0,
                        winreg.KEY_SET_VALUE) as key:
        for name, value in pairs.items():
            winreg.SetValueEx(key, name, 0, winreg.REG_SZ, value)
    # Tell running processes the environment changed (no logout needed).
    HWND_BROADCAST, WM_SETTINGCHANGE, SMTO_ABORTIFHUNG = 0xFFFF, 0x001A, 0x0002
    ctypes.windll.user32.SendMessageTimeoutW(
        HWND_BROADCAST, WM_SETTINGCHANGE, 0, "Environment",
        SMTO_ABORTIFHUNG, 5000, ctypes.byref(ctypes.c_ulong()))


def _persist_env_posix(pairs):
    home = Path(os.path.expanduser("~"))
    envfile = home / ".mocida.env"
    lines = envfile.read_text().splitlines() if envfile.exists() else []
    for name, value in pairs.items():
        prefix = f"export {name}="
        newline = f'export {name}="{value}"'
        for i, ln in enumerate(lines):
            if ln.startswith(prefix):       # upsert: replace prior value
                lines[i] = newline
                break
        else:
            lines.append(newline)
    envfile.write_text("\n".join(lines) + "\n")
    # Source ~/.mocida.env from the login shells (idempotent via a marker).
    marker = '[ -f "$HOME/.mocida.env" ] && . "$HOME/.mocida.env"  # mocida sdk env'
    for rc in (".zshrc", ".bashrc", ".profile"):
        rcpath = home / rc
        if rc != ".profile" and not rcpath.exists():
            continue                        # don't create shells the user lacks
        existing = rcpath.read_text() if rcpath.exists() else ""
        if "# mocida sdk env" in existing:
            continue
        sep = "" if (not existing or existing.endswith("\n")) else "\n"
        with rcpath.open("a") as f:
            f.write(sep + marker + "\n")


def persist_env(pairs):
    if PLATFORM == "win32":
        _persist_env_windows(pairs)
    else:
        _persist_env_posix(pairs)


def task_env(opts):
    if opts.web:
        raise TaskError("env task is not supported with --web (no desktop shared library artefact is produced)")
    head(f"env - publish MOCIDA_* to persistent system env [{PLATFORM}]")
    t0 = time.perf_counter()
    # Persist the SHARED build dir: that's what the Rust workspace (and
    # any other DLL consumer) links against, matching task_rust.
    libdir = c_build_dir(opts.config, shared=True, web=opts.web)
    incdir = CDIR / "src" / "headers"
    if not incdir.exists():
        raise TaskError(f"C headers not found at {incdir}")
    pairs = {
        "MOCIDA_INCLUDE_DIR": str(incdir.resolve()),
        "MOCIDA_LIB_DIR": str(libdir.resolve()),
    }
    persist_env(pairs)
    for k, v in pairs.items():
        note(f"{k} = {v}")
    if PLATFORM == "win32":
        note("written to HKCU\\Environment (open a new shell to pick it up)")
    else:
        note("written to ~/.mocida.env (sourced from ~/.zshrc / .bashrc / .profile)")
    add_result("env", "OK", (time.perf_counter() - t0) * 1000)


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
    """Build the SDL-free, single-document MUI browser module and its shell."""
    start = time.perf_counter()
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
             "-sEXPORTED_FUNCTIONS=_main,_mui_mount,_mui_event,_mui_resize,_mui_resources,_mui_material",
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
        shutil.copy2(artifacts / "mui-web.js", out)
        # Emscripten uses rustc's crate identifier for the companion file.
        shutil.copy2(artifacts / "mui_web.wasm", out)
        shutil.copy2(ROOT / "LICENSE.md", out)
        shutil.copy2(CDIR / "licenses" / "Rune-MIT.txt", out)
        for file in (RSDIR / "mui-dev" / "web").glob("*"):
            if file.is_file():
                shutil.copy2(file, out)
        package_mui_examples(ROOT / "mui" / "examples", out)
    except (OSError, subprocess.CalledProcessError) as error:
        raise TaskError(str(error)) from error
    print(f"Serve with python -m http.server 8765 --directory {out}")
    add_result("mui-web", "OK", (time.perf_counter() - start) * 1000, str(out))


RUNNERS = {
    "mui-web": task_mui_web,
    "setup": task_setup,
    "c": task_c,
    "rust": task_rust,
    "clean": task_clean,
    "env": task_env,
}


# --- dependency-graph resolution (topological order) --------------------
def resolve_plan(task):
    plan = []

    def add(name):
        for dep in DEPENDS[name]:
            add(dep)
        if name != "all" and name not in plan:
            plan.append(name)

    add(task)
    return plan


# --- summary ------------------------------------------------------------
def print_summary(total_ms):
    print(_c("\n-- Summary --------------", "36"))
    color_for = {"OK": "32", "CACHED": "90", "SKIP": "33", "FAIL": "31"}
    for r in RESULTS:
        line = f"  {r['task']:<6} {r['status']:<7} {r['ms']:>7} ms"
        if r["detail"]:
            line += f"   {r['detail']}"
        print(_c(line, color_for.get(r["status"], "37")))
    print(f"  {'TOTAL':<6} {'':<7} {int(total_ms):>7} ms")


def main():
    ap = argparse.ArgumentParser(
        prog="build.py",
        description="Mocida monorepo build orchestrator (Turbo-style).")
    ap.add_argument("task", nargs="?", default="all",
                    choices=["all", "mui-web", "c", "rust", "setup", "clean", "env"],
                    help="task to run (default: all)")
    ap.add_argument("--config", default="debug",
                    choices=["debug", "release", "relwithdebinfo"],
                    help="build configuration (default: debug)")
    ap.add_argument("--force", action="store_true",
                    help="force a full rebuild (C: --force; Rust: cargo clean)")
    ap.add_argument("--tests", action="store_true",
                    help="C build also compiles tests/test_*.c")
    ap.add_argument("--no-demo", dest="no_demo", action="store_true",
                    help="C build skips the demo executable")
    ap.add_argument("--verbose", "-v", action="store_true",
                    help="show full build output (compiler warnings, cargo log, "
                         "command echoes); default shows only progress + errors")
    ap.add_argument("--web", action="store_true",
                    help="build for the web (Emscripten/WebAssembly); "
                         "disables desktop-only deps like mimalloc/curl")
    opts = ap.parse_args()

    global VERBOSE
    VERBOSE = opts.verbose

    plan = resolve_plan(opts.task)
    if opts.web and opts.task == "all":
        plan = ["mui-web", "c", "rust"]
    print(_c(f"Mocida monorepo  *  task={opts.task}  config={opts.config}  "
             f"platform={PLATFORM}  plan=[{' -> '.join(plan)}]", "35"))

    total0 = time.perf_counter()
    failed = False
    try:
        for step in plan:
            RUNNERS[step](opts)
    except TaskError as e:
        print(_c(f"\nX {e}", "31"))
        failed = True
    total_ms = (time.perf_counter() - total0) * 1000

    print_summary(total_ms)
    sys.exit(1 if (failed or any(r["status"] == "FAIL" for r in RESULTS)) else 0)


if __name__ == "__main__":
    main()
