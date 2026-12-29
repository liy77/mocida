#!/usr/bin/env python3
"""
Mocida - full project bootstrap (cross-platform port of setup.ps1/.bat).

Steps:
  1. Ensure required tools exist (git, cmake, clang, ninja, make). On
     Windows, missing tools are installed via winget; on Linux/macOS they
     must be installed by the user's package manager (we only verify).
  2. Use system libcurl on Linux; bootstrap vcpkg for Windows/macOS.
  3. Verify vendored SDL source tree is present.
  4. Clone SDL_image / SDL_ttf at the pinned commits.
  5. Init the nested submodules of SDL_image / SDL_ttf.
  6. Clone Microsoft mimalloc (allocator).
  7. Run the first build (build.py) unless --no-build.

Usage:
  python setup.py                 full bootstrap + first build
  python setup.py --no-build      configure deps, skip the build
  python setup.py --force         re-checkout the pinned SDL commits
  python setup.py --skip-install  do not call winget; only verify tools
"""

import argparse
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent  # mocida/
_SYS = platform.system()

# --- pretty -------------------------------------------------------------
_COLOR = (not os.environ.get("NO_COLOR")) and sys.stdout.isatty()
if _COLOR and _SYS == "Windows":
    os.system("")


def _c(t, code):
    return f"\033[{code}m{t}\033[0m" if _COLOR else t


def step(m): print(_c(f"\n== {m} ==", "36;1"))
def ok(m):   print(_c(f"  + {m}", "32"))
def info(m): print(_c(f"  . {m}", "90"))
def warn(m): print(_c(f"  ! {m}", "33"))
def fail(m): print(_c(f"  x {m}", "31"))


class SetupError(Exception):
    pass


# --- pinned SDL_image / SDL_ttf commits ----------------------------------
# SDL itself is vendored in-tree (see mocida/SDL/CMakeLists.txt) since
# commit 0b75fa6 ("Vendor SDL: convert from submodule to in-tree source").
# It is not cloned by setup.py — only SDL_image and SDL_ttf need cloning.
SDL_PINS = [
    ("SDL_image", "https://github.com/libsdl-org/SDL_image.git", "11154afb7855293159588b245b446a4ef09e574f"),
    ("SDL_ttf",   "https://github.com/libsdl-org/SDL_ttf.git",   "a1ce3670aec736ecbf0936c43f2f0cc53aa61e5b"),
]

# tool -> winget id (Windows only)
WINGET_IDS = {
    "git": "Git.Git",
    "cmake": "Kitware.CMake",
    "clang": "LLVM.LLVM",
    "ninja": "Ninja-build.Ninja",
    "make": "GnuWin32.Make",
}


def have(cmd):
    return shutil.which(cmd) is not None


def run(cmd, cwd=None, check=True):
    r = subprocess.run(cmd, cwd=str(cwd) if cwd else None)
    if check and r.returncode != 0:
        raise SetupError(f"command failed ({r.returncode}): {' '.join(map(str, cmd))}")
    return r.returncode


def vcpkg_triplet():
    arm64 = platform.machine().lower() in ("arm64", "aarch64")
    if _SYS == "Windows":
        return "x64-windows"
    if _SYS == "Darwin":
        return "arm64-osx" if arm64 else "x64-osx"
    return "arm64-linux" if arm64 else "x64-linux"


# --- clone helper -------------------------------------------------------
# Entries we consider "not real content" when deciding whether a leftover
# directory is just an empty placeholder we can safely remove.
_INSIGNIFICANT = {".git", ".DS_Store", "Thumbs.db"}


def _source_marker(target):
    return target / ("scripts/buildsystems/vcpkg.cmake" if target.name == "vcpkg" else "CMakeLists.txt")


def _is_empty_placeholder(target):
    """True if `target` is a directory with no real git checkout and no real
    content — i.e. a stale placeholder we can delete and re-clone.

    Cloning the mocida repo leaves SDL / SDL_image / SDL_ttf / mimalloc as
    EMPTY directories: the parent repo records them as gitlinks (no
    .gitmodules), so a plain `git clone` creates the directory but never
    checks anything out. A real clone, by contrast, has a `.git` directory.
    A bare gitlink file (`.git` is a *file*, not a dir) with nothing else is
    also just a placeholder.
    """
    if (target / ".git").exists() and _source_marker(target).is_file():
        return False  # a real checkout — never touch it
    try:
        entries = list(target.iterdir())
    except OSError:
        return False
    return all(p.name in _INSIGNIFICANT for p in entries)


def clone(dirname, url, sha, force):
    target = ROOT / dirname
    pinned = bool(sha)
    # Git submodules use a .git *file* pointing into the parent repository;
    # standalone clones use a .git directory. Both are valid checkouts.
    if (target / ".git").exists() and _source_marker(target).is_file():
        if pinned and force:
            info(f"{dirname}: --force, re-checking out {sha}")
            run(["git", "fetch", "--quiet", "origin"], cwd=target)
            run(["git", "checkout", "--quiet", sha], cwd=target)
        else:
            ok(f"{dirname} already cloned" + (" (use --force to re-checkout)" if pinned else ""))
        return
    if target.exists():
        # Auto-heal the fresh-clone case: an empty / stale placeholder dir
        # (gitlink with nothing checked out) is removed so the clone below
        # can recreate it, instead of erroring out.
        if _is_empty_placeholder(target):
            if target.resolve().parent != ROOT.resolve() or target.name != dirname:
                raise SetupError(f"refusing to remove unexpected placeholder: {target}")
            warn(f"{dirname} present but empty (stale clone placeholder) — removing")
            shutil.rmtree(target, ignore_errors=True)
        elif pinned and _source_marker(target).is_file():
            # Some source archives contain SDL_image / SDL_ttf but omit their
            # .git metadata and nested dependency checkouts. Attach the pinned
            # commit without replacing any files in the working tree; the
            # submodule step below can then fetch missing external libraries.
            warn(f"{dirname}: restoring Git metadata for existing source tree")
            run(["git", "init", str(target)])
            has_origin = subprocess.run(["git", "remote", "get-url", "origin"],
                                        cwd=target, capture_output=True).returncode == 0
            run(["git", "remote", "set-url" if has_origin else "add", "origin", url], cwd=target)
            run(["git", "fetch", "origin", sha], cwd=target)
            run(["git", "reset", "--mixed", sha], cwd=target)
            ok(f"{dirname} source tree attached to {sha}")
            return
        else:
            raise SetupError(f"{dirname} exists with content but is not a git "
                             f"checkout. Remove it and retry.")
    if pinned:
        info(f"{dirname}: cloning {url}")
        run(["git", "clone", "--quiet", url, str(target)])
        run(["git", "checkout", "--quiet", sha], cwd=target)
        ok(f"{dirname} @ {sha}")
    else:
        info(f"{dirname}: shallow clone {url}")
        run(["git", "clone", "--depth", "1", "--quiet", url, str(target)])
        ok(f"{dirname} ready")


# =======================================================================
def _augment_windows_path():
    # winget can install tools without updating the environment inherited by
    # this installer process. Add standard locations before checking again.
    for directory in (Path(r"C:\Program Files\LLVM\bin"),
                      Path(r"C:\Program Files (x86)\GnuWin32\bin"),
                      Path(r"C:\Program Files\Git\cmd"),
                      Path(r"C:\Program Files\CMake\bin"),
                      Path(os.environ.get("LOCALAPPDATA", "")) / "Microsoft" / "WinGet" / "Links"):
        if directory.is_dir() and str(directory).lower() not in os.environ.get("PATH", "").lower():
            os.environ["PATH"] = str(directory) + os.pathsep + os.environ.get("PATH", "")


def cmd_tools(skip_install):
    step("1/5  Checking / installing tools")
    if _SYS == "Windows":
        _augment_windows_path()
    missing = [c for c in ("git", "cmake", "clang") if not have(c)]
    if not have("ninja") and not have("make"):
        missing.append("ninja")
    if not missing:
        ok("all tools present (git, cmake, clang, ninja or make)")
        return
    if _SYS != "Windows":
        fail(f"missing tools: {', '.join(missing)}")
        info("Install them via your package manager, e.g.:")
        info("  Debian/Ubuntu: sudo apt install git cmake clang ninja-build make")
        info("  macOS (brew):  brew install git cmake llvm ninja make")
        raise SetupError("required tools missing")
    if skip_install:
        fail(f"missing tools: {', '.join(missing)} (re-run without --skip-install)")
        raise SetupError("required tools missing")
    winget = shutil.which("winget")
    if not winget:
        raise SetupError("winget not found. Install 'App Installer' from the Microsoft Store.")
    for c in missing:
        info(f"installing {WINGET_IDS[c]} ...")
        code = subprocess.run([winget, "install", "--id", WINGET_IDS[c], "--silent",
                               "--accept-package-agreements", "--accept-source-agreements",
                               "--scope", "user"]).returncode
        if code not in (0, -1978335189, -1978335207):  # 0 / NoUpgrade / no-applicable
            subprocess.run([winget, "install", "--id", WINGET_IDS[c], "--silent",
                            "--accept-package-agreements", "--accept-source-agreements"])
        _augment_windows_path()
        if have(c):
            ok(f"{c} available")
        else:
            warn(f"{c} installed but not on PATH yet - open a new terminal and re-run.")


def cmd_vcpkg():
    if _SYS == "Linux":
        if not have("pkg-config"):
            raise SetupError("pkg-config is required (Ubuntu: sudo apt install pkg-config)")
        result = subprocess.run(["pkg-config", "--exists", "libcurl"])
        if result.returncode != 0:
            raise SetupError("libcurl development files are required (Ubuntu: sudo apt install libcurl4-openssl-dev)")
        step("2/5  System libcurl")
        ok("libcurl development files available")
        return
    step("2/5  Bootstrap vcpkg + libcurl")
    clone("vcpkg", "https://github.com/microsoft/vcpkg.git", "", force=False)
    vcpkg_dir = ROOT / "vcpkg"
    exe = vcpkg_dir / ("vcpkg.exe" if _SYS == "Windows" else "vcpkg")
    if not exe.exists():
        info("bootstrapping vcpkg ...")
        if _SYS == "Windows":
            run([str(vcpkg_dir / "bootstrap-vcpkg.bat"), "-disableMetrics"])
        else:
            run(["bash", str(vcpkg_dir / "bootstrap-vcpkg.sh"), "-disableMetrics"])
    if not exe.exists():
        raise SetupError("vcpkg bootstrap did not produce the vcpkg executable")
    ok("vcpkg ready")
    triplet = vcpkg_triplet()
    packages = [f"curl:{triplet}"]
    if _SYS == "Windows":
        packages.append(f"webview2-sdk:{triplet}")

    info(f"vcpkg install {', '.join(packages)}  (first time can take a few minutes)")
    run([str(exe), "install", *packages])
    ok(f"native packages installed ({triplet})")
    os.environ["CMAKE_TOOLCHAIN_FILE"] = str(
        vcpkg_dir / "scripts" / "buildsystems" / "vcpkg.cmake")


def cmd_sdl_vendored():
    step("3/5  Verifying vendored SDL source tree")
    sdl_root = ROOT / "SDL"
    marker = sdl_root / "CMakeLists.txt"
    if marker.exists():
        ok(f"SDL vendored in-tree at {sdl_root.relative_to(ROOT.parent)}")
        return
    # Missing — the mocida repo normally carries SDL in-tree. Two possible
    # causes: (a) shallow clone without SDL tree, or (b) SDL was reverted to
    # a submodule. Print a clear hint and let the caller decide.
    fail("SDL source tree is missing.")
    info("Expected: mocida/SDL/CMakeLists.txt to exist in the working tree.")
    info("If you cloned with --depth=1, fetch full history or run:")
    info("  git submodule update --init --recursive   # if SDL is a submodule")
    info("  git pull --unshallow                      # otherwise")
    raise SetupError("vendored SDL source not found")


def cmd_sdl(force):
    step("4/5  Cloning SDL_image / SDL_ttf + mimalloc")
    for name, url, sha in SDL_PINS:
        clone(name, url, sha, force)
    clone("mimalloc", "https://github.com/microsoft/mimalloc.git", "", force=False)


def cmd_submodules():
    step("5/5  Nested submodules in SDL_image / SDL_ttf")
    # Mocida disables AVIF and SDL_image defaults JXL off. Fetching every
    # recursive submodule also downloads JXL test data and unused codecs.
    required = {
        "SDL_image": ("external/jpeg", "external/libpng", "external/libwebp",
                      "external/libtiff", "external/zlib"),
        "SDL_ttf": ("external/freetype", "external/harfbuzz",
                    "external/plutosvg", "external/plutovg"),
    }
    for d, paths in required.items():
        target = ROOT / d
        if (target / ".gitmodules").exists():
            info(f"{d}: initializing required codec and font dependencies")
            run(["git", "submodule", "update", "--init", *paths], cwd=target)
            ok(f"{d} submodules ready")
        else:
            info(f"{d}: no .gitmodules, skipping")


def cmd_build(no_build):
    step("6/5  Initial build (Debug)")
    if no_build:
        info("--no-build specified, skipping.")
        return
    code = subprocess.run([sys.executable, "build.py", "--clean"], cwd=str(ROOT)).returncode
    if code != 0:
        raise SetupError(f"build.py returned {code}")


def main():
    ap = argparse.ArgumentParser(prog="setup.py", description="Mocida bootstrap.")
    ap.add_argument("--no-build", "--skip-build", dest="no_build",
                    action="store_true",
                    help="configure deps but skip the initial build")
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--skip-install", action="store_true")
    args = ap.parse_args()
    os.chdir(ROOT)

    try:
        cmd_tools(args.skip_install)
        cmd_vcpkg()
        cmd_sdl_vendored()
        cmd_sdl(args.force)
        cmd_submodules()
        cmd_build(args.no_build)
    except SetupError as e:
        fail(str(e))
        return 1

    print(_c("\n== Setup completed ==", "32;1"))
    print("  python build.py            -> Debug rebuild")
    print("  python release.py          -> Release + distribution artefacts")
    return 0


if __name__ == "__main__":
    sys.exit(main())
