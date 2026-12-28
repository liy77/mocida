"""Build a native SDK and optionally attach it to an existing release."""
import argparse
from pathlib import Path
import platform
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--upload", action="store_true")
parser.add_argument("tag", nargs="?")
args = parser.parse_args()
if args.upload and not args.tag:
    parser.error("--upload needs an existing release tag")
subprocess.run([sys.executable, str(root / "build.py"), "package"], cwd=root, check=True)
archive = root / "build" / f"mocida-{sys.platform}-{platform.machine().lower()}.zip"
if args.upload:
    subprocess.run(["gh", "release", "upload", args.tag, str(archive), "--clobber"], cwd=root, check=True)
