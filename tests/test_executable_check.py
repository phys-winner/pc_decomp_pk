"""Compile the production executable identity decision and check the recompiler input table."""
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import os
import shutil
import pytest

from pe_layout_reference import reference_specs, java_source, c_source

from test_upgrade_migration import toolchain

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "android/app/src/org/painkiller/port/ExecutableCheck.java"


@pytest.mark.parametrize("scenario", ["stale-to-reference", "stale-to-variant", "cleanup-reference", "mod-unreadable"])
def test_fresh_preparation_decisions(scenario):
    with tempfile.TemporaryDirectory(prefix="pk-executable-recheck-java-") as temp:
        sources = [SOURCE, SOURCE.parent / "ExecutableLayout.java", SOURCE.parent / "ExecutableImages.java",
                   ROOT / "tests/ExecutableRecheckTest.java"]
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        *map(str, sources)], check=True, cwd=ROOT)
        subprocess.run([toolchain("java"), "-cp", temp, "org.painkiller.port.ExecutableRecheckTest", scenario], check=True, cwd=ROOT)


@pytest.mark.parametrize("scenario", ["config", "layout", "prepare"])
def test_refusal_retries_full_preparation(scenario):
    activity = (SOURCE.parent / "GameActivity.java").read_text(encoding="utf-8")
    start = activity.index("        if (!fixesChecked) {", activity.index("private void startGame()"))
    end = activity.index('\n        try {\n            android.system.Os.setenv("PK_MODS"', start)
    def method(signature):
        begin = activity.index(signature)
        return activity[begin:activity.index("\n    }", begin) + 6]
    template = (ROOT / "tests/ExecutableRetryTest.java").read_text(encoding="utf-8")
    template = template.replace("__PREPARATION__", activity[start:end])
    template = template.replace("__REFUSE__", method("private void refuse("))
    template = template.replace("__LOADER__", method("private void writeLanguageLoader("))
    template = template.replace("__RESET__", method("private void resetPreparation(") if "private void resetPreparation(" in activity else "")
    with tempfile.TemporaryDirectory(prefix="pk-executable-retry-java-") as temp:
        harness = Path(temp) / "ExecutableRetryTest.java"
        harness.write_text(template, encoding="utf-8")
        sources = [SOURCE, SOURCE.parent / "ExecutableLayout.java", SOURCE.parent / "ExecutableImages.java", harness]
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        *map(str, sources)], check=True, cwd=ROOT)
        subprocess.run([toolchain("java"), "-cp", temp, "org.painkiller.port.ExecutableRetryTest", scenario], check=True, cwd=ROOT)


def test_executable_decisions():
    with tempfile.TemporaryDirectory(prefix="pk-executable-java-") as temp:
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        str(SOURCE), str(ROOT / "tests/ExecutableCheckTest.java")], check=True, cwd=ROOT)
        subprocess.run([toolchain("java"), "-cp", temp, "org.painkiller.port.ExecutableCheckTest"], check=True, cwd=ROOT)


def test_partial_prepared_images_and_layout_gate():
    with tempfile.TemporaryDirectory(prefix="pk-executable-images-java-") as temp:
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        str(SOURCE), str(SOURCE.parent / "ExecutableLayout.java"), str(SOURCE.parent / "ExecutableImages.java"),
                        str(ROOT / "tests/ExecutableImagesTest.java")], check=True, cwd=ROOT)
        subprocess.run([toolchain("java"), "-cp", temp, "org.painkiller.port.ExecutableImagesTest"], check=True, cwd=ROOT)


def test_reference_table_matches_recompiler_inputs():
    modules = json.loads((ROOT / "config/modules.json").read_text(encoding="utf-8"))["modules"]
    source = SOURCE.read_text(encoding="utf-8")
    selected = [m for m in modules if m["file"] in ("Engine.dll", "Painkiller.exe")]
    assert len(selected) == 2
    for module in selected:
        assert hashlib.sha256((ROOT / module["path"]).read_bytes()).hexdigest() == module["sha256"]
        assert module["sha256"] in source


def test_layout_constants_match_reference_binaries():
    specs = reference_specs()
    assert (SOURCE.parent / "ExecutableLayout.java").read_text(encoding="utf-8") == java_source(specs)
    assert (ROOT / "android/host/pk_exe_layout.h").read_text(encoding="utf-8") == c_source(specs)


def test_start_gate_precedes_native_engine():
    activity = (SOURCE.parent / "GameActivity.java").read_text(encoding="utf-8")
    start = activity[activity.index("private void startGame()") : activity.index("/** Only stock loaders")]
    assert start.index("new Thread(") < start.index("ExecutableWarning.inspect(") < start.index("runOnUiThread(")
    assert start.index("ExecutableWarning.show(") < start.index("nativeStart(")
    assert "executableDialog != null" in start
    assert start.index("if (imagesProblem != null)") < start.index("ExecutableWarning.show(")
    failure = start[start.index("if (imagesProblem != null)"):start.index("modLoader = checked")]
    assert "ExecutableWarning.refusal(" in failure and "return;" in failure
    destroy = activity[activity.index("@Override protected void onDestroy()"):activity.index("private void updateGyro()")]
    assert "executableDialog.dismiss()" in destroy


def test_fix_compilation_has_no_bin_modules():
    config = json.loads((ROOT / "config/fix-compilation.json").read_text(encoding="utf-8"))
    def paths(value):
        if isinstance(value, dict):
            for k, v in value.items():
                yield str(k)
                yield from paths(v)
        elif isinstance(value, list):
            for v in value:
                yield from paths(v)
        elif isinstance(value, str):
            yield value
    assert not any(p.lower().replace("\\", "/").startswith("bin/") for p in paths(config))
    native = (ROOT / "android/host/pe_images.c").read_text(encoding="utf-8")
    assert "void_path_to_base_host(windows)" in native
    files = (ROOT / "android/host/files.c").read_text(encoding="utf-8")
    base = files[files.index("char *void_path_to_base_host("):].split("\n", 1)[0]
    assert "RESOLVE_BASE" in base
    activity = (SOURCE.parent / "GameActivity.java").read_text(encoding="utf-8")
    image_dir = activity[activity.index("private String imagesDir()"):activity.index("/** Default stays userdata.")]
    assert 'new File(extra)' not in image_dir and 'return folder.getAbsolutePath()' not in image_dir
    assert 'return preparedExecutableImages == null ? "" : preparedExecutableImages.getAbsolutePath()' in image_dir
    assert "PORT_TEXTURE_EXE" not in (ROOT / "android/host/pe.c").read_text(encoding="utf-8")


def test_native_identity_and_layout_gate(tmp_path):
    pe = (ROOT / "android/host/pe.c").read_text(encoding="utf-8")
    (tmp_path / "pe_sha.inc").write_text(pe[pe.index("static uint32_t sha_rotr("):pe.index("static void sha256_selftest(")], encoding="utf-8")
    (tmp_path / "pe_override.inc").write_text(pe[pe.index("static int prepared_image_path("):pe.index("/* Partial overrides:")], encoding="utf-8")
    assert "overridden=prepared_image_path(image_dir" in pe
    assert "if (!overridden)" in pe and "pk_exe_layout_ok(m->name,file,file_size)" in pe
    (tmp_path / "zlib.h").write_text("typedef unsigned int uInt;\nunsigned long crc32(unsigned long,const unsigned char*,unsigned int);\n", encoding="utf-8")
    base = tmp_path / "game"
    folder = tmp_path / "prepared"
    (base / "Bin/Miles").mkdir(parents=True)
    folder.mkdir()
    names = ("mss32.dll", "mssmp3.asi", "msssoft.m3d", "binkw32.dll", "Engine.dll", "D3Dev.dll", "Painkiller.exe")
    for name in names:
        target = base / ("Bin/Miles" if name in ("mssmp3.asi", "msssoft.m3d") else "Bin") / name
        shutil.copyfile(ROOT / "original/bin" / name, target)
        if name != "Painkiller.exe":
            raw = bytearray((ROOT / "original/bin" / name).read_bytes())
            raw[0x3E8FFF if name == "Engine.dll" else -1] ^= 1
            (folder / name).write_bytes(raw)
    zig = shutil.which("zig")
    compiler = [zig, "cc"] if zig else [shutil.which("cc") or "cc"]
    if zig and os.name == "nt":
        compiler += ["-target", "x86_64-windows-gnu"]
    exe = tmp_path / ("pe-check.exe" if os.name == "nt" else "pe-check")
    subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Werror", "-I" + str(tmp_path),
                    "-I" + str(ROOT / "android/host"), str(ROOT / "tests/ExecutableNativeTest.c"), "-o", str(exe)], check=True)
    subprocess.run([str(exe), str(base), str(folder)], check=True)
