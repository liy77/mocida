"""Compatibility entry for the repository's native build."""
import subprocess
import sys
from pathlib import Path

if __name__ == "__main__":
    script = Path(__file__).resolve().parents[1] / "build.py"
    raise SystemExit(subprocess.call([sys.executable, str(script), "setup", *sys.argv[1:]]))
