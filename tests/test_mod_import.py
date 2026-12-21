"""Additional importer and effective-layer checks; leaves the acceptance suites unchanged."""
from pathlib import Path
import subprocess
import tempfile
import os
import shutil

from test_upgrade_migration import toolchain

ROOT = Path(__file__).resolve().parents[1]


def test_import_and_effective_layers():
    with tempfile.TemporaryDirectory(prefix="pk-mod-java-") as temp:
        out = Path(temp)
        sources = []
        for name in ("Zip", "Failure", "Deflate64"):
            target = out / (name + ".java")
            target.write_text((ROOT / f"android/launcher/android/src/port/launcher/{name}.java")
                              .read_text(encoding="utf-8").replace("package port.launcher;", "package org.painkiller.port.launcher;"), encoding="utf-8")
            sources.append(target)
        sources += [ROOT / "android/app/src/org/painkiller/port/launcher/ModImport.java",
                    ROOT / "android/app/src/org/painkiller/port/ExecutableCheck.java",
                    ROOT / "android/app/src/org/painkiller/port/GameScripts.java",
                    ROOT / "tests/ModImportTest.java", ROOT / "tests/ModLayersTest.java",
                    ROOT / "tests/GameScriptsTest.java"]
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        *map(str, sources)], check=True)
        for name in ("org.painkiller.port.launcher.ModImportTest", "org.painkiller.port.ModLayersTest"):
            subprocess.run([toolchain("java"), "-cp", temp, name], check=True)


def test_native_layers_and_copy_up():
    source = (ROOT / "android/host/files.c").read_text(encoding="utf-8")
    resolver = source[source.index("static char *to_host_ex("):source.index("\nstatic char *to_host(")]
    with tempfile.TemporaryDirectory(prefix="pk-mod-native-") as temp:
        out = Path(temp)
        (out / "mod_resolve.inc").write_text(resolver, encoding="utf-8")
        zig = shutil.which("zig")
        compiler = [zig, "cc"] if zig else [shutil.which("cc") or "cc"]
        if zig and os.name == "nt":
            compiler += ["-target", "x86_64-windows-gnu"]
        exe = out / ("mod-native.exe" if os.name == "nt" else "mod-native")
        subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Werror", "-I" + temp,
                        "-I" + str(ROOT / "android/host"), str(ROOT / "tests/ModNativeTest.c"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    create = source[source.index("static uint32_t create_file("):source.index("static uint32_t create_file_guest(")]
    assert "write_overlay ? RESOLVE_WRITE : RESOLVE_OVERLAY" in create
    assert "copy_up(lower, host)" in create
    copy = source[source.index("static int copy_up("):source.index("static uint32_t create_file(")]
    assert copy.index("pk_copy_up_bytes(") < copy.index("rename(temporary, destination)")
    assert "listing_forget_parent(destination, 0)" in copy
