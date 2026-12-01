"""Compile and run the convex-hull index-cache helpers.

The harness includes android/host/pk_hull_cache.h via tests/test_pk_hull_cache.c.
It does not cook a qhull and it does not build the game. On Windows the host
compiler is zig cc; CC overrides it.
"""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def compiler():
    cc = os.environ.get("CC")
    if cc:
        return [cc]
    zig = shutil.which("zig")
    if not zig:
        raise SystemExit("no CC and zig is not on PATH")
    return [zig, "cc", "-target", "x86_64-windows-gnu"]


def main():
    work = Path(tempfile.mkdtemp(prefix="pk-hull-cache-"))
    exe = work / "test_pk_hull_cache.exe"
    src = ROOT / "tests" / "test_pk_hull_cache.c"
    cmd = compiler() + [
        "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
        "-I", str(ROOT / "android" / "host"),
        str(src), "-o", str(exe),
    ]
    subprocess.run(cmd, cwd=ROOT, check=True)
    subprocess.run([str(exe)], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
