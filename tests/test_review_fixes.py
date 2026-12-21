"""Host regressions for the confirmed review findings; acceptance suites stay unchanged."""
from pathlib import Path
import importlib.util
import os
import shutil
import struct
import subprocess
import sys
import tempfile

import pytest
from test_upgrade_migration import toolchain

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "android/app/src/org/painkiller/port"


def test_review_java_probes():
    with tempfile.TemporaryDirectory(prefix="pk-review-java-") as temp:
        out = Path(temp)
        dependencies = []
        for name in ("Zip", "Failure", "Deflate64"):
            target = out / (name + ".java")
            target.write_text((ROOT / f"android/launcher/android/src/port/launcher/{name}.java").read_text(encoding="utf-8")
                              .replace("package port.launcher;", "package org.painkiller.port.launcher;"), encoding="utf-8")
            dependencies.append(target)
        sources = [APP / "GameScripts.java", APP / "ModConfig.java", APP / "ExecutableCheck.java", APP / "launcher/ModImport.java",
                   APP / "launcher/ModProfiles.java", ROOT / "tests/GameScriptsTest.java",
                   ROOT / "tests/ModImportTest.java", ROOT / "tests/ReviewFixesTest.java",
                   ROOT / "tests/ReviewImportTest.java", *dependencies]
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        *map(str, sources)], check=True)
        for name in ("org.painkiller.port.ReviewFixesTest", "org.painkiller.port.launcher.ReviewImportTest"):
            subprocess.run([toolchain("java"), "-cp", temp, name], check=True)


@pytest.mark.parametrize("launcher_root", [ROOT / "android/launcher", ROOT.parent / "launcher"], ids=["vendored", "sibling"])
def test_full_launcher_compilation(launcher_root):
    if not launcher_root.is_dir():
        pytest.skip("sibling launcher is not installed")
    spec = importlib.util.spec_from_file_location("review_launcher", launcher_root / "tools/launcher.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    sdk = Path(os.environ.get("ANDROID_HOME", Path.home() / "AppData/Local/Android/Sdk"))
    jars = list((sdk / "platforms").glob("android-*/android.jar"))
    assert jars, "Android SDK required for full launcher compilation"
    jar = max(jars, key=lambda p: float(p.parent.name.split("-")[1]))
    with tempfile.TemporaryDirectory(prefix="pk-review-compile-") as temp:
        out = Path(temp)
        prepared = module.prepare(ROOT / "android/port.json", ROOT / "android/app/AndroidManifest.xml", out / "launcher")
        sources = sorted((ROOT / "android/app/src").rglob("*.java")) + [Path(p) for p in prepared["sources"]]
        arguments = out / "sources.args"
        arguments.write_text("\n".join('"' + p.as_posix() + '"' for p in sources), encoding="utf-8")
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-cp", str(jar),
                        "-d", str(out / "classes"), "@" + str(arguments)], check=True)
        print("PASS full port compilation:", launcher_root.name, launcher_root.parent.name)


def compile_c(source, name):
    with tempfile.TemporaryDirectory(prefix="pk-review-native-") as temp:
        out = Path(temp)
        unit = out / (name + ".c")
        unit.write_text(source, encoding="utf-8")
        zig = shutil.which("zig")
        compiler = [zig, "cc"] if zig else [shutil.which("cc") or "cc"]
        if zig and os.name == "nt":
            compiler += ["-target", "x86_64-windows-gnu"]
        exe = out / (name + (".exe" if os.name == "nt" else ""))
        subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Werror", "-Wno-unused-function",
                        str(unit), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


def test_renderer_reservations():
    gles = (ROOT / "android/render/pkr_gles.c").read_text(encoding="utf-8")
    ring = gles[gles.index("static int ring_next_chunk("):gles.index("/* QA (debug.pk.glexp bit 8)")]
    upload = gles[gles.index("static int upload_block("):gles.index("/* ------------------------------------------------------------- vertex input */")]
    template = (ROOT / "tests/ReviewGlesRing.c").read_text(encoding="utf-8")
    compile_c(template.replace("__RING__", ring).replace("__UPLOAD__", upload), "gles-ring")
    vk = (ROOT / "android/render/pkr_vulkan.c").read_text(encoding="utf-8")
    allocate = vk[vk.index("static VkDescriptorSet descriptor_alloc("):vk.index("/* Uniform data lands")]
    template = (ROOT / "tests/ReviewVkDescriptors.c").read_text(encoding="utf-8")
    compile_c(template.replace("__ALLOCATE__", allocate), "vk-descriptors")


def test_native_write_dispositions_and_temp():
    source = (ROOT / "android/host/files.c").read_text(encoding="utf-8")
    create = source[source.index("static uint32_t create_file("):source.index("    /* A listed directory answers", source.index("static uint32_t create_file("))]
    create += "    probe_plain_read=plain_read; probe_flags=oflags; probe_leaf=leaf; probe_existed=lower_existed; free(host); return 0; }\n"
    temp = source[source.index("static uint32_t temp_file_name("):source.index("WINAPI_EXPORT(K32, GetTempFileNameA")]
    template = (ROOT / "tests/ReviewNativeWrites.c").read_text(encoding="utf-8")
    compile_c(template.replace("__CREATE__", create).replace("__TEMP__", temp), "native-writes")


def test_scene_fallback_recreates_storage():
    source = (ROOT / "android/render/pkr_gles.c").read_text(encoding="utf-8")
    mode = source[source.index("static int gl_set_mode("):source.index("/* ------------------------------------------------------------- programs */")]
    template = (ROOT / "tests/ReviewGlesFallback.c").read_text(encoding="utf-8")
    compile_c(template.replace("__MODE__", mode), "gles-fallback")


def test_packed_hit_vertex_es_order():
    data = (ROOT / "build/shaders/pkr_shaderlib.bin").read_bytes()
    sections = [struct.unpack_from("<III", data, 48 + 12 * i) for i in range(12)]
    text_start = sections[2][0]
    def string(offset):
        start = text_start + offset
        return data[start:data.index(b"\0", start)].decode("utf-8")
    first, count, _ = sections[4]
    hit_sources = {}
    for i in range(count):
        name, gles, _, _ = struct.unpack_from("<IIII", data, first + i * 16)
        if string(name) in ("hit_vert", "hit_reduce", "hit_blend"):
            hit_sources[string(name)] = string(gles)
    assert len(hit_sources) == 3
    shader = hit_sources["hit_vert"]
    assert shader.startswith("#version 310 es\n")
    assert all(value.startswith("#version 310 es\n") for value in hit_sources.values())
    assert shader.rindex("#extension") < shader.index("precision highp float;")
    # Compile the packed ES source, with the compiler's advertised shader5 extensions.
    sys.path.insert(0, str(ROOT / "tools"))
    from build_shaders import GLSLC
    with tempfile.TemporaryDirectory(prefix="pk-review-es-") as temp:
        for name, shader in hit_sources.items():
            unit = Path(temp) / (name + (".vert" if name == "hit_vert" else ".frag"))
            unit.write_text(shader, encoding="utf-8")
            subprocess.run([str(GLSLC), "--target-env=opengl", "-fauto-map-locations", "-fauto-bind-uniforms",
                            str(unit), "-o", str(Path(temp) / (name + ".spv"))], check=True)


def test_mod_ui_background_and_removal_contract():
    source = (APP / "launcher/Mods.java").read_text(encoding="utf-8")
    page = source[source.index("private static void page("):source.index("private static void showPage(")]
    assert page.index("new Thread(") < page.index("home(a).listFiles()") < page.index("metadata(f)") < page.index("a.runOnUiThread(")
    title = source[source.index("private static String title("):source.index("private static boolean warning(")]
    assert "metadata(" not in title
    monitor = source[source.index("private static void monitor("):source.index("private static void remove(")]
    assert "if (cancellable) dialog.setButton(" in monitor
    erase = source[source.index("private static void erase("):source.index("public static String[] startOffer(")]
    assert "},false);" in erase
    assert erase.index("ModProfiles.keep(") < erase.index("ModImport.retire(folder(a,id))") < erase.index("ModImport.delete(retired)")
    assert erase.index('State.put(a,State.CHOICES,KEY,"")') < erase.index("ModImport.delete(retired)")
    activity = (APP / "GameActivity.java").read_text(encoding="utf-8")
    start = activity[activity.index("private void startGame()") :]
    assert start.index("new Thread(") < start.index("ModConfig.prepare(") < start.index("runOnUiThread(")
