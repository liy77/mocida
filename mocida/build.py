#!/usr/bin/env python3
"""
Mocida C toolkit build - cross-platform port of build.bat / build.sh.

Build dirs:  build/<platform>/<config>
  build/win32/debug   build/linux/release   build/darwin/relwithdebinfo  ...

Per-config isolation: switching Debug <-> Release does NOT trigger a full
SDL / SDL_image / SDL_ttf rebuild - each config keeps its own dependency
tree and Ninja's incremental engine handles the rest.

Usage:
  python build.py                      static lib + demo, Debug (default)
  python build.py --release            optimised build
  python build.py --relwithdebinfo     optimised + debug symbols
  python build.py --shared             build mocida as a shared lib
  python build.py --tests              also compile tests/test_*.c
  python build.py --no-demo            skip the demo exe
  python build.py --asan               instrument with ASan + LSan + UBSan
  python build.py --force / --clean    wipe build/<plat>/<config> first
  python build.py --reconfigure        wipe only CMakeCache.txt
  python build.py --verbose            stream raw compiler output
"""

import argparse
import os
import platform
import re
import shutil
import subprocess
import sys
import threading
import time
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent  # mocida/

_SYS = platform.system()
if _SYS == "Windows":
    PLATFORM = "win32"
elif _SYS == "Darwin":
    PLATFORM = "darwin"
else:
    PLATFORM = "linux"

WV2_VERSION = "1.0.2792.45"

# Vendored deps pulled in via add_subdirectory() in CMakeLists.txt. A fresh
# clone of the mocida repo leaves these as EMPTY placeholder directories
# (recorded as gitlinks in the parent repo, never checked out), which makes
# CMake's add_subdirectory fail with a cryptic error. We detect + clean
# those here and point the user at setup.py.
_DEP_DIRS = ["SDL", "SDL_image", "SDL_ttf", "mimalloc"]
_INSIGNIFICANT = {".git", ".DS_Store", "Thumbs.db"}

# =======================================================================
#  Pretty terminal output: colors, spinner, progress bar
# =======================================================================
def _supports_color():
    if os.environ.get("NO_COLOR"):
        return False
    if not sys.stdout.isatty():
        return False
    if _SYS == "Windows":
        os.system("")  # enable ANSI VT processing on Win10+
    return True


_COLOR = _supports_color()


def _c(text, code):
    return f"\033[{code}m{text}\033[0m" if _COLOR else text


# Quiet by default: only warnings, errors, phase headers, the progress bar
# and the completion line are shown. --verbose adds the config block, info
# lines and the full compiler output.
_VERBOSE = False


def info(msg):
    if _VERBOSE:
        print(_c(f"  {msg}", "37"))
def good(msg):  print(_c(f"  + {msg}", "32"))
def warn(msg):  print(_c(f"  ! {msg}", "33"))
def err(msg):   print(_c(f"  x {msg}", "31"))
def step(msg):  print(_c(f"\n== {msg} ==", "36;1"))


class Spinner:
    """Lightweight spinner for indeterminate phases (e.g. CMake configure)."""
    FRAMES = "|/-\\"

    def __init__(self, label):
        self.label = label
        self._stop = threading.Event()
        self._t = None

    def __enter__(self):
        if _COLOR:
            self._t = threading.Thread(target=self._spin, daemon=True)
            self._t.start()
        else:
            print(f"  {self.label} ...")
        return self

    def _spin(self):
        i = 0
        while not self._stop.is_set():
            frame = self.FRAMES[i % len(self.FRAMES)]
            sys.stdout.write(_c(f"\r  {frame} {self.label} ...", "36"))
            sys.stdout.flush()
            i += 1
            time.sleep(0.1)

    def __exit__(self, *exc):
        self._stop.set()
        if self._t:
            self._t.join()
            sys.stdout.write("\r" + " " * (len(self.label) + 12) + "\r")
            sys.stdout.flush()


def _bar(frac, width=28):
    filled = int(round(frac * width))
    return "#" * filled + "-" * (width - filled)


# Ninja:  "[12/345] Building ..."     Make: "[ 42%] Building ..."
_NINJA_RE = re.compile(r"^\[(\d+)/(\d+)\]\s*(.*)")
_MAKE_RE = re.compile(r"^\[\s*(\d+)%\]\s*(.*)")


def run_build_with_progress(cmd, cwd, verbose=False):
    """Run `cmake --build ...`. In verbose mode the raw output is streamed.
    Otherwise only a live progress bar (parsed from the generator's output)
    is shown and the full log is buffered, then dumped *only if the build
    fails* - so a normal build stays quiet. Returns the process exit code."""
    proc = subprocess.Popen(
        cmd, cwd=str(cwd),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, bufsize=1, encoding="utf-8", errors="replace",
    )
    last_len = 0
    drew_bar = False
    buffered = []
    try:
        for line in proc.stdout:
            line = line.rstrip("\n")
            if verbose:
                print(line)
                continue

            buffered.append(line)  # kept hidden unless the build fails

            frac = None
            tail = ""
            m = _NINJA_RE.match(line)
            if m:
                cur, tot = int(m.group(1)), int(m.group(2))
                frac = cur / tot if tot else 0.0
                tail = f"({cur}/{tot}) {m.group(3)}"
            else:
                m = _MAKE_RE.match(line)
                if m:
                    frac = int(m.group(1)) / 100.0
                    tail = f"({m.group(1)}%) {m.group(2)}"

            if frac is not None and _COLOR:
                pct = int(frac * 100)
                tail = tail[:60]
                txt = f"\r  [{_bar(frac)}] {pct:3d}%  {tail}"
                pad = max(0, last_len - len(txt))
                sys.stdout.write(_c(txt, "36") + " " * pad)
                sys.stdout.flush()
                last_len = len(txt)
                drew_bar = True
    finally:
        proc.wait()
    if drew_bar:
        sys.stdout.write("\r" + " " * last_len + "\r")
        sys.stdout.flush()
    # On failure, surface the captured log so the error is actually visible.
    if not verbose and proc.returncode != 0 and buffered:
        err("build output:")
        print("\n".join(buffered))
    return proc.returncode


# =======================================================================
#  Environment helpers
# =======================================================================
def augment_path_windows():
    extra = [
        os.path.expandvars(r"%LocalAppData%\Microsoft\WinGet\Links"),
        r"C:\Program Files\LLVM\bin",
        os.path.expandvars(r"%LocalAppData%\Programs\LLVM\bin"),
        r"C:\Program Files\CMake\bin",
        r"C:\Program Files (x86)\GnuWin32\bin",
        os.path.expandvars(r"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"),
    ]
    cur = os.environ.get("PATH", "")
    parts = cur.split(os.pathsep)
    for d in extra:
        if d and d not in parts and os.path.isdir(d):
            cur = d + os.pathsep + cur
    os.environ["PATH"] = cur


def ensure_msvc_env():
    """On Windows, import the MSVC environment (INCLUDE/LIB/PATH) that clang
    needs to find the Windows SDK + CRT. No-op if already initialised."""
    if _SYS != "Windows" or os.environ.get("VCINSTALLDIR"):
        return
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "")) \
        / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.exists():
        return
    try:
        vspath = subprocess.run(
            [str(vswhere), "-latest", "-prerelease", "-property", "installationPath"],
            capture_output=True, text=True).stdout.strip()
    except Exception:
        return
    if not vspath:
        return
    vcvars = Path(vspath) / "VC" / "Auxiliary" / "Build" / "vcvarsall.bat"
    if not vcvars.exists():
        return
    info(f"Initialising MSVC environment from {vspath} ...")
    out = subprocess.run(
        ["cmd", "/c", f'call "{vcvars}" x64 >nul && set'],
        capture_output=True, text=True).stdout
    for line in out.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            os.environ[k] = v


def fetch_webview2(mocida_root):
    """Windows-only: download the WebView2 NuGet (static loader) once.
    Returns the NuGet dir if the static lib is present, else None."""
    if _SYS != "Windows":
        return None
    wv2_dir = mocida_root / ".webview2"
    static_lib = wv2_dir / "build" / "native" / "x64" / "WebView2LoaderStatic.lib"
    if static_lib.exists():
        return wv2_dir
    info(f"Fetching Microsoft.Web.WebView2 v{WV2_VERSION} (one-time) ...")
    url = f"https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/{WV2_VERSION}"
    wv2_dir.mkdir(parents=True, exist_ok=True)
    zip_path = wv2_dir / "_webview2.zip"
    try:
        with Spinner("downloading WebView2"):
            urllib.request.urlretrieve(url, zip_path)
        with zipfile.ZipFile(zip_path) as z:
            z.extractall(wv2_dir)
    except Exception as e:
        warn(f"WebView2 fetch failed ({e}) - static builds will ship WebView2Loader.dll.")
        return None
    finally:
        if zip_path.exists():
            zip_path.unlink()
    return wv2_dir if static_lib.exists() else None


# =======================================================================
#  Dependency pre-flight
# =======================================================================
def _is_empty_placeholder(target):
    """True if `target` is a vendored-dep dir with no real git checkout and
    no real content — a stale placeholder left by `git clone` of the parent
    repo (gitlink, never checked out). A real clone has a `.git` directory."""
    if (target / ".git").is_dir():
        return False
    try:
        entries = list(target.iterdir())
    except OSError:
        return False
    return all(p.name in _INSIGNIFICANT for p in entries)


def check_dependencies():
    """Verify the vendored deps are actually checked out. Empty placeholder
    dirs (the fresh-clone case) are removed automatically so a subsequent
    `python setup.py` re-clones cleanly, instead of CMake failing on an
    empty add_subdirectory. Returns True when all deps are present."""
    missing = []
    for name in _DEP_DIRS:
        p = ROOT / name
        if not p.exists():
            missing.append(name)
        elif _is_empty_placeholder(p):
            warn(f"{name}/ is empty (stale clone placeholder) — removing")
            shutil.rmtree(p, ignore_errors=True)
            missing.append(name)
    if missing:
        err(f"vendored dependencies missing / empty: {', '.join(missing)}")
        err("These are not checked out yet. Run:  python setup.py")
        return False
    return True


# =======================================================================
#  Build
# =======================================================================
def parse_args(argv):
    p = argparse.ArgumentParser(prog="build.py", add_help=True,
                                description="Mocida C toolkit build.")
    cfg = p.add_mutually_exclusive_group()
    cfg.add_argument("--debug", action="store_const", dest="config", const="Debug")
    cfg.add_argument("--release", action="store_const", dest="config", const="Release")
    cfg.add_argument("--relwithdebinfo", action="store_const", dest="config", const="RelWithDebInfo")
    p.set_defaults(config="Debug")
    p.add_argument("--shared", dest="shared", action="store_true")
    p.add_argument("--static", dest="shared", action="store_false")
    p.set_defaults(shared=False)
    p.add_argument("--tests", action="store_true")
    p.add_argument("--no-tests", dest="tests", action="store_false")
    p.add_argument("--no-demo", dest="demo", action="store_false")
    p.set_defaults(demo=True)
    p.add_argument("--asan", action="store_true")
    p.add_argument("--installer", action="store_true",
                   help="build the static GUI installer (mocida_installer) "
                        "instead of lib+demo (Windows only)")
    p.add_argument("--force", "--clean", dest="force", action="store_true")
    p.add_argument("--reconfigure", action="store_true")
    p.add_argument("--verbose", action="store_true")
    p.add_argument("--ios", action="store_true",
                   help="cross-build an UNSIGNED iOS .app + .ipa (device arm64) "
                        "via the Xcode generator; re-sign it yourself afterwards")
    p.add_argument("--bundle-id", default="net.liy77.mocida",
                   help="iOS bundle identifier (default net.liy77.mocida)")
    p.add_argument("--simulator", action="store_true",
                   help="with --ios: build for the iOS Simulator (no signing) "
                        "and install + launch on a booted simulator")
    p.add_argument("--example", metavar="NAME",
                   help="build a standalone app from examples/<NAME>/ (its own "
                        "CMakeLists + app.bundle) instead of the demo/library")
    p.add_argument("--web", action="store_true",
                   help="build for WebAssembly via Emscripten")
    return p.parse_args(argv)


def package_ipa(app_dir, ipa_path):
    """Wrap a built .app into an unsigned .ipa (a zip with the app under
    Payload/). Returns True on success."""
    import zipfile as _zip
    payload_root = app_dir.parent / "_ipa_payload"
    shutil.rmtree(payload_root, ignore_errors=True)
    (payload_root / "Payload").mkdir(parents=True)
    shutil.copytree(app_dir, payload_root / "Payload" / app_dir.name, symlinks=True)
    if ipa_path.exists():
        ipa_path.unlink()
    with _zip.ZipFile(ipa_path, "w", _zip.ZIP_DEFLATED) as zf:
        for path in sorted((payload_root).rglob("*")):
            zf.write(path, path.relative_to(payload_root))
    shutil.rmtree(payload_root, ignore_errors=True)
    return ipa_path.exists()


def build_ios(args):
    """Cross-build an UNSIGNED iOS app bundle + .ipa for a physical device
    (arm64) using the Xcode generator. Signing is disabled — the produced
    .ipa must be re-signed with your own certificate / provisioning profile
    before it will install on a device."""
    if _SYS != "Darwin":
        err("--ios requires macOS (Xcode toolchain).")
        return 1
    if not shutil.which("xcodebuild"):
        err("xcodebuild not found. Install Xcode + command-line tools.")
        return 1

    config = args.config
    sim = args.simulator
    sysroot = "iphonesimulator" if sim else "iphoneos"

    # Standalone example or the library demo.
    proj_dir = (ROOT / "examples" / args.example) if args.example else ROOT
    target   = args.example or "demo"
    if args.example and not (proj_dir / "CMakeLists.txt").exists():
        err(f"no example '{args.example}' under examples/")
        return 1

    # app.bundle manifest (next to the project) drives bundle id / display
    # name / bundled assets on iOS (mirrors what UIApp_Create reads).
    manifest = {}
    manifest_path = proj_dir / "app.bundle"
    if manifest_path.exists():
        try:
            import json as _json
            manifest = _json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception as e:
            warn(f"app.bundle parse failed ({e}); ignoring it")
    bundle_id = manifest.get("id") or args.bundle_id
    app_name  = manifest.get("name") or ""
    sdk_suffix = "iphonesimulator" if sim else "iphoneos"
    sub = ("sim-" if sim else "") + (f"{args.example}-" if args.example else "") + config.lower()
    build_dir = ROOT / "build" / "ios" / sub

    print(_c("Mocida Build (iOS, unsigned)", "35;1"))
    target_desc = "arm64 simulator" if sim else "arm64 device"
    print(_c(f"  ios/{sub}  (Xcode, {target_desc})  bundle={bundle_id}", "90"))

    if not check_dependencies():
        return 1

    if args.force and build_dir.exists():
        warn(f"Force-rebuild: wiping {build_dir.relative_to(ROOT)} ...")
        shutil.rmtree(build_dir, ignore_errors=True)
    build_dir.mkdir(parents=True, exist_ok=True)

    # A failed configure leaves CMakeCache.txt behind without a usable build
    # graph. Retry configuration on the next installer run in that case.
    needs_configure = not (build_dir / "CMakeCache.txt").exists() or not any(
        (build_dir / name).exists() for name in ("build.ninja", "Makefile")
    )
    if needs_configure:
        cfg = [
            "cmake", "-G", "Xcode", "-S", str(proj_dir), "-B", str(build_dir),
            "-DCMAKE_SYSTEM_NAME=iOS",
            "-DCMAKE_OSX_ARCHITECTURES=arm64",
            "-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0",
            f"-DCMAKE_OSX_SYSROOT={sysroot}",
            f"-DCMAKE_BUILD_TYPE={config}",
            "-DMOCIDA_BUILD_SHARED=OFF",
            "-DMOCIDA_BUILD_DEMO=ON",
            "-DMOCIDA_BUILD_TESTS=OFF",
            "-DMOCIDA_USE_PCH=OFF",     # PCH + multi-config Xcode is fragile
            f"-DMOCIDA_BUNDLE_ID={bundle_id}",
            f"-DMOCIDA_APP_NAME={app_name}",
            "-Wno-dev", "--log-level=NOTICE",
        ]
        step(f"Configuring CMake (iOS {sysroot})")
        with Spinner("running CMake configure"):
            r = subprocess.run(cfg, cwd=str(ROOT),
                               capture_output=not args.verbose, text=True)
        if r.returncode != 0:
            if not args.verbose and r.stdout: print(r.stdout)
            if not args.verbose and r.stderr: print(r.stderr)
            err("CMake configuration failed!")
            return r.returncode
        good("Configured.")

    step(f"Building: {target}.app  (xcodebuild, code signing OFF)")
    build_cmd = [
        "cmake", "--build", str(build_dir), "--config", config,
        "--target", target, "--",
        "-sdk", sysroot,
        "CODE_SIGNING_ALLOWED=NO", "CODE_SIGNING_REQUIRED=NO",
    ]
    t0 = time.perf_counter()
    code = run_build_with_progress(build_cmd, ROOT, verbose=args.verbose)
    if code != 0:
        err("iOS build failed!")
        return code
    good(f"Built in {time.perf_counter() - t0:.1f}s.")

    app_dir = build_dir / f"{config}-{sdk_suffix}" / f"{target}.app"
    if not app_dir.exists():
        found = list(build_dir.rglob(f"{target}.app"))
        app_dir = found[0] if found else app_dir
    if not app_dir.exists():
        err(f"could not locate {target}.app under {build_dir.relative_to(ROOT)}")
        return 1

    # Bundle app.bundle + its assets into the .app, so the runtime finds the
    # manifest at <bundle>/app.bundle and mocida:// assets at <bundle>/assets.
    if manifest_path.exists():
        shutil.copy2(manifest_path, app_dir / "app.bundle")
        assets = manifest.get("assets", {})
        if assets:
            adir = app_dir / "assets"
            adir.mkdir(exist_ok=True)
            for key, src in assets.items():
                sp = Path(src) if os.path.isabs(src) else (proj_dir / src)
                if sp.exists():
                    shutil.copy2(sp, adir / key)
                else:
                    warn(f"app.bundle asset not found, skipped: {src}")
            good(f"Bundled {len(assets)} asset(s) into the app.")

    if sim:
        return run_ios_simulator(app_dir, bundle_id, build_dir)

    ipa_path = build_dir / f"mocida-{target}.ipa"
    step("Packaging unsigned .ipa")
    if not package_ipa(app_dir, ipa_path):
        err("failed to package .ipa")
        return 1
    good(f"Unsigned IPA: {ipa_path.relative_to(ROOT)}")
    print("  This .ipa is UNSIGNED — re-sign before installing, e.g.:")
    print("    codesign -f -s \"Apple Development: you\" --entitlements ent.plist \\")
    print(f"      {app_dir.relative_to(ROOT)}   # then re-zip Payload/ into an .ipa")
    print("  or drag the .app into Xcode's Devices window / use an IPA re-sign tool.")
    return 0


def run_ios_simulator(app_dir, bundle_id, build_dir):
    """Boot a simulator (if needed), install + launch the app, screenshot."""
    import json as _json
    def simctl(*a, capture=True):
        return subprocess.run(["xcrun", "simctl", *a],
                              capture_output=capture, text=True)

    # Find a booted device, else boot the first available iPhone.
    devs = _json.loads(simctl("list", "devices", "available", "-j").stdout)
    booted = None
    first_iphone = None
    for runtime, lst in devs.get("devices", {}).items():
        for d in lst:
            if d.get("state") == "Booted":
                booted = d["udid"]
            if first_iphone is None and "iPhone" in d.get("name", ""):
                first_iphone = d["udid"]
    udid = booted or first_iphone
    if not udid:
        err("no available iOS Simulator device found (open Xcode > Settings > "
            "Platforms to install a runtime).")
        return 1
    if not booted:
        step(f"Booting simulator {udid}")
        simctl("boot", udid)
        subprocess.run(["open", "-a", "Simulator"])
    target = "booted" if booted else udid

    step("Installing on simulator")
    r = simctl("install", target, str(app_dir))
    if r.returncode != 0:
        err(f"simctl install failed: {r.stderr.strip()}")
        return 1

    step("Launching")
    r = simctl("launch", target, bundle_id)
    if r.returncode != 0:
        err(f"simctl launch failed: {r.stderr.strip()}")
        return 1
    good(f"Launched {bundle_id} on simulator {udid}.")
    shot = build_dir / "sim-screenshot.png"
    subprocess.run(["xcrun", "simctl", "io", target, "screenshot", str(shot)])
    if shot.exists():
        print(f"  Screenshot: {shot.relative_to(ROOT)}")
    return 0


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    global _VERBOSE
    _VERBOSE = args.verbose
    os.chdir(ROOT)

    if args.web and args.ios:
        err("--web and --ios are mutually exclusive")
        return 1
    if args.web and args.installer:
        err("--installer is not supported with --web")
        return 1
    if args.web and args.example:
        err("--example is not supported with --web")
        return 1
    if args.web and args.asan:
        err("--asan is not supported with --web")
        return 1

    if args.web:
        if not shutil.which("emcmake") or not shutil.which("emmake"):
            err("Emscripten not found. Install/activate emsdk and ensure "
                "emcmake + emmake are on PATH.")
            return 1
        if _SYS == "Windows":
            # Emscripten uses its own clang; MSVC env is irrelevant and can
            # confuse the configure step.
            for k in ["INCLUDE", "LIB", "LIBPATH"]:
                os.environ.pop(k, None)
        if args.shared:
            warn("--shared is ignored in web mode; building static library")
        if not args.demo:
            warn("--no-demo is ignored in web mode; demo is enabled")
        if args.tests:
            warn("--tests is ignored in web mode; tests are disabled")
        args.shared = False
        args.demo = True
        args.tests = False

    if args.ios:
        return build_ios(args)

    if _SYS == "Windows":
        augment_path_windows()

    # The installer is a static single-exe target; it implies static + no demo.
    if args.installer:
        if _SYS != "Windows":
            err("--installer is Windows-only (WebView2 static loader + MSVC).")
            return 1
        args.shared = False
        args.demo = False

    config = args.config
    config_lc = config.lower()
    sanitize = "address,undefined" if args.asan else ""

    # Standalone example: configure from examples/<name>/ (its own project +
    # app.bundle), into its own build dir, building just that example target.
    if args.web:
        build_dir = ROOT / "build" / "wasm" / config_lc
        src_dir = ROOT
    else:
        if args.example:
            src_dir = ROOT / "examples" / args.example
            if not (src_dir / "CMakeLists.txt").exists():
                err(f"no example '{args.example}' under examples/ "
                    f"(missing {src_dir.relative_to(ROOT)}/CMakeLists.txt)")
                return 1
            build_dir = ROOT / "build" / PLATFORM / f"example-{args.example}-{config_lc}"
        else:
            src_dir = ROOT
            # Shared and static builds land in separate dirs so they can
            # coexist (the Rust workspace links the shared DLL, while C
            # consumers / distribution may want the static archive). The
            # `-shared` suffix keeps `MOCIDA_BUILD_SHARED=ON` artefacts
            # (mocida.dll + import lib + dep DLLs) from clobbering the
            # static `mocida.lib` in the plain config dir.
            suffix = "-shared" if args.shared else ""
            build_dir = ROOT / "build" / PLATFORM / (config_lc + suffix)

    label = f"example {args.example}" if args.example else "Build"
    print(_c(f"Mocida {label}" + (" (installer)" if args.installer else ""), "35;1"))

    # --- dependency pre-flight -----------------------------------------
    # Catch the fresh-clone case (empty SDL / SDL_image / SDL_ttf / mimalloc)
    # before CMake configure hits a cryptic add_subdirectory error.
    if not check_dependencies():
        return 1

    # --- force / reconfigure -------------------------------------------
    if args.force and build_dir.exists():
        warn(f"Force-rebuild: wiping {build_dir.relative_to(ROOT)} ...")
        shutil.rmtree(build_dir, ignore_errors=True)
    if args.reconfigure:
        cache = build_dir / "CMakeCache.txt"
        if cache.exists():
            warn("Reconfigure: removing CMakeCache.txt + CMakeFiles/ ...")
            cache.unlink()
            shutil.rmtree(build_dir / "CMakeFiles", ignore_errors=True)
    build_dir.mkdir(parents=True, exist_ok=True)

    needs_configure = not (build_dir / "CMakeCache.txt").exists()

    # --- generator ------------------------------------------------------
    if shutil.which("ninja"):
        generator = "Ninja"
    elif shutil.which("make"):
        generator = "Unix Makefiles"
    else:
        err("neither 'ninja' nor 'make' found in PATH. Run setup.py.")
        return 1
    # A configure that failed leaves CMakeCache.txt but no build files.
    build_file = "build.ninja" if generator == "Ninja" else "Makefile"
    if not (build_dir / build_file).exists():
        needs_configure = True

    configure_cmd = ["emcmake", "cmake"] if args.web else ["cmake"]
    configure_args = []
    if needs_configure:
        if args.web:
            pass  # Emscripten supplies its own toolchain; skip clang/vcpkg/WebView2
        else:
            if _SYS == "Windows":
                ensure_msvc_env()

            # compiler: prefer clang to match across platforms
            cc = shutil.which("clang") or shutil.which("cc")
            cxx = shutil.which("clang++") or shutil.which("c++")
            if not cc or not cxx:
                err("clang (or cc/c++) not found. Install LLVM or run setup.py.")
                return 1
            os.environ["CC"] = cc
            os.environ["CXX"] = cxx

            # Linux uses the system libcurl supplied by its package manager.
            # Keep vcpkg for Windows (also WebView2) and macOS.
            vcpkg_tc = ROOT / "vcpkg" / "scripts" / "buildsystems" / "vcpkg.cmake"
            if _SYS == "Linux":
                pass
            elif vcpkg_tc.exists():
                configure_args.append(f"-DCMAKE_TOOLCHAIN_FILE={vcpkg_tc}")
            else:
                warn(f"vcpkg toolchain not found at {vcpkg_tc} - find_package(CURL) may fail.")

            # WebView2 static loader (Windows)
            wv2_dir = fetch_webview2(ROOT)
            if wv2_dir:
                configure_args.append(f"-DMOCIDA_WEBVIEW2_NUGET_DIR={wv2_dir}")

        # optional compiler cache (skip for Emscripten; emcmake may not play well with it)
        if not args.web:
            launcher = shutil.which("sccache") or shutil.which("ccache")
            if launcher:
                configure_args += [f"-DCMAKE_C_COMPILER_LAUNCHER={Path(launcher).stem}",
                                   f"-DCMAKE_CXX_COMPILER_LAUNCHER={Path(launcher).stem}"]

    if args.verbose:
        if args.web:
            print(f"Platform           : wasm (Emscripten)")
        else:
            print(f"Platform           : {PLATFORM}")
        print(f"Build dir          : {build_dir.relative_to(ROOT)}")
        print(f"Generator          : {generator}")
        print(f"CMAKE_BUILD_TYPE   : {config}")
        print(f"MOCIDA_BUILD_SHARED: {'ON' if args.shared else 'OFF'}")
        print(f"MOCIDA_BUILD_TESTS : {'ON' if args.tests else 'OFF'}")
        print(f"MOCIDA_BUILD_DEMO  : {'ON' if args.demo else 'OFF'}")
        print(f"MOCIDA_SANITIZE    : {sanitize or '(off)'}")
        print(f"Configure          : {'YES (first build for this config)' if needs_configure else 'SKIPPED (cache exists)'}")
    else:
        if args.web:
            print(_c(f"  wasm/{config_lc}  (Emscripten)", "90"))
        else:
            print(_c(f"  {PLATFORM}/{config_lc}  ({generator})", "90"))

    # --- configure ------------------------------------------------------
    if needs_configure:
        cmake_cfg = [
            *configure_cmd, "-G", generator,
            "-S", str(src_dir), "-B", str(build_dir),
            *configure_args,
            f"-DCMAKE_BUILD_TYPE={config}",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DMOCIDA_BUILD_SHARED={'ON' if args.shared else 'OFF'}",
            f"-DMOCIDA_BUILD_TESTS={'ON' if args.tests else 'OFF'}",
            f"-DMOCIDA_BUILD_DEMO={'ON' if args.demo else 'OFF'}",
            f"-DMOCIDA_SANITIZE={sanitize}",
        ]
        if not args.web:
            cmake_cfg.extend([
                f"-DCMAKE_C_COMPILER={os.environ['CC']}",
                f"-DCMAKE_CXX_COMPILER={os.environ['CXX']}",
            ])
        if args.web:
            cmake_cfg.extend([
                "-DMOCIDA_WEB=ON",
                "-DMOCIDA_BUILD_SHARED=OFF",
                "-DMOCIDA_BUILD_DEMO=ON",
                "-DMOCIDA_BUILD_TESTS=OFF",
            ])
        if args.installer:
            cmake_cfg.insert(-2, "-DMOCIDA_BUILD_INSTALLER=ON")
        cmake_cfg.extend(["-Wno-dev", "--log-level=NOTICE"])
        step("Configuring CMake")
        with Spinner("running CMake configure"):
            r = subprocess.run(cmake_cfg, cwd=str(ROOT),
                               capture_output=not args.verbose, text=True)
        if r.returncode != 0:
            if not args.verbose and r.stdout:
                print(r.stdout)
            if not args.verbose and r.stderr:
                print(r.stderr)
            err("CMake configuration failed!")
            return r.returncode
        good("Configured.")

    # --- targets --------------------------------------------------------
    if args.example:
        targets = [args.example]
    elif args.installer:
        targets = ["mocida_installer"]
    else:
        targets = ["mocida"]
        if args.demo:
            targets.append("demo")
        if args.tests:
            for t in sorted((ROOT / "tests").glob("test_*.c")):
                targets.append(t.stem)

    jobs = os.environ.get("MOCIDA_BUILD_JOBS")
    if not jobs:
        jobs = max(2, (os.cpu_count() or 4) - 4)

    step(f"Building: {', '.join(targets)}  (jobs: {jobs})")
    build_prefix = ["emmake"] if args.web else []
    build_cmd = build_prefix + ["cmake", "--build", str(build_dir),
                                "--parallel", str(jobs), "--config", config,
                                "--target", *targets]
    t0 = time.perf_counter()
    code = run_build_with_progress(build_cmd, ROOT, verbose=args.verbose)
    dt = time.perf_counter() - t0
    if code != 0:
        err("Build failed!")
        return code

    good(f"Build completed in {dt:.1f}s.")
    print(f"  Artefacts: {build_dir.relative_to(ROOT)}/")
    if args.web:
        html = build_dir / "demo.html"
        print(f"  HTML: {html.relative_to(ROOT)}")
        print(f"  Serve: python -m http.server 8000 --directory {build_dir.relative_to(ROOT)}")
    if args.installer:
        print(f"  Installer: {(build_dir / 'mocida_installer.exe').relative_to(ROOT)}")
        print("  Static single-exe; downloads the SDK zip from the GitHub "
              "'latest' release at install time (build one via release.py).")
    if args.asan:
        print("\n  ASan/LSan/UBSan on. Run a binary directly to see the leak report:")
        print(f"      {build_dir.relative_to(ROOT)}/demo")
    return 0


if __name__ == "__main__":
    sys.exit(main())
