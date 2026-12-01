"""Compile the real input queue and run a scripted tick/present schedule.

The harness includes android/host/input.c, pk_port.c and port_policy.c. It is
not a copy of the gate. On Windows the host compiler is zig cc (pthread); the
gamma-ramp test uses clang-cl, which has no pthread. CC overrides the compiler.
No packages are installed.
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


def compile_and_run(units, includes, exe_name, prefix=None):
    work = Path(tempfile.mkdtemp(prefix="pk-menu-click-"))
    exe = work / exe_name
    objects = []
    base = compiler() + ["-std=c11", "-Wall", "-Wno-unused-function", "-pthread",
                         "-ffunction-sections", "-fdata-sections"]
    for inc in includes:
        base += ["-I", inc]
    if prefix:
        base += ["-include", prefix]
    for unit in units:
        obj = work / (Path(unit).stem + ".o")
        subprocess.run(base + ["-c", unit, "-o", str(obj)], cwd=ROOT, check=True)
        objects.append(str(obj))
    subprocess.run(compiler() + objects + ["-pthread", "-Wl,--gc-sections", "-lm", "-o", str(exe)],
                   cwd=ROOT, check=True)
    subprocess.run([str(exe)], cwd=ROOT, check=True)


def test_port_policy():
    compile_and_run(
        [str(ROOT / "tests/test_port_policy.c"), str(ROOT / "android/host/port_policy.c")],
        [str(ROOT / "android/host")],
        "test_port_policy.exe")


def test_menu_click():
    compile_and_run(
        [str(ROOT / "tests/test_menu_click.c"),
         str(ROOT / "android/host/input.c"),
         str(ROOT / "android/host/pk_port.c"),
         str(ROOT / "android/host/port_policy.c")],
        [str(ROOT / "tests/host_stubs"), str(ROOT / "android/host"), str(ROOT / "android/runtime")],
        "test_menu_click.exe",
        prefix=str(ROOT / "tests/host_stubs/menu_click_prefix.h"))


if __name__ == "__main__":
    test_port_policy()
    test_menu_click()
