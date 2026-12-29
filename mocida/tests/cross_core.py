"""Cross-compile the portable native SDK without a desktop SDK."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / "src"
SOURCES = ("native/native", "native/material_region", "native/app", "native/screen", "uikit/theme")
TARGETS = ("x86", "x86_64", "aarch64", "arm", "riscv64", "powerpc64le", "s390x")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        for arch in TARGETS:
            target = arch + "-linux-musl" + ("eabihf" if arch == "arm" else "")
            for name in SOURCES:
                obj = Path(tmp) / (arch + "-" + Path(name).name + ".o")
                subprocess.run([os.getenv("ZIG", "zig"), "cc", "-target", target,
                                "-std=c11", "-I", ROOT / "headers", "-c",
                                ROOT / (name + ".c"), "-o", obj], check=True)
                if obj.read_bytes()[:4] != b"\x7fELF":
                    raise ValueError(obj)
            print(target, "OK")


if __name__ == "__main__":
    main()
