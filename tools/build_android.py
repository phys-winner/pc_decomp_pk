"""Compile the Painkiller host and lifted modules to libpainkiller.so."""
import argparse
import hashlib
import json
import os
import re
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
import subprocess

sys.path.insert(0, str(Path(__file__).resolve().parent))
import x87_precision
import x87_scalar
import nan_trace
import script_recovery
import engine_files
import engine_menu
from dependencies import prepare_all

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
# r16's clang does not ship the aarch64 sysroot this target needs.
PINNED_NDK = SDK / "ndk/27.2.12479018"
NDK = PINNED_NDK if PINNED_NDK.is_dir() else Path(os.environ.get("ANDROID_NDK_HOME", PINNED_NDK))
CLANG = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
CLANGXX = CLANG.with_name("clang++.exe")

# Pin the audited selection as well as each source. Updating it requires a new
# profile/address audit; the build needs no proprietary profile at build time.
SIZE_OPT_SELECTION_SHA256 = "fb194f72b5b69d074488a543c565e861e52f1974c7a930f6b2904cf43bf57cf6"
SIZE_OPT_COMPILE_FLAGS = ["-ffunction-sections", "-fdata-sections"]
SIZE_OPT_LINK_FLAGS = ["-Wl,--gc-sections", "-Wl,-z,nostart-stop-gc"]
# NDK r27 -Oz outlines indirect calls from the menu caller-PC classifier.
# Apply this invariant in both modes; it is inert at the default -O2.
CALL_SITE_NO_OUTLINE = {"generated/painkiller/functions_0008.c"}

HOST_SOURCES = [
    "main.c", "core.c", "memory.c", "guest_mem.c", "threads.c", "pe.c", "pe_resources.c",
    "files.c", "strings.c", "kernel32.c", "system.c", "system_parameters.c", "user32.c",
    "input.c", "dinput8.c", "com.c", "eh.c", "dsound.c", "waveout.c", "android_audio.c", "network.c", "imm32.c",
    "setupapi.c", "argv.c", "compat.c", "crt_compat.c", "pk_zlib.c", "pk_solver.c", "pk_probe.c", "pk_native.c", "pk_mp3.c", "pk_stdio.c", "rpc.c", "bstr.c", "perf.c", "unsupported.c",
    "steam.c", "steam_interfaces.c", "misc.c",
    "pk_fov.c",
    "rawinput.c", "xinput.c", "display.c", "winstrings.c", "gdi.c", "hooks.c", "android_main.c", "android_assets.c",
    "measure.c", "port_policy.c", "msvc_setjmp_selftest.c", "pe_images.c", "port_launcher.c", "pk_port.c", "pk_menu.c",
    "pk_zip.c", "../launcher/native/zipmount.c",
]
# The renderer of the port: the engine's RenderDevice over OpenGL ES 3 and
# Vulkan 1.1 (research/native-renderer.md). The game's shaders are not in the
# library: tools/build_apk.py packs the build-time shader library file
# (tools/build_shaders.py) into the APK's assets, and the renderer loads it.
# A shader or effect the library lacks (a mod) is translated on the device by
# the same translator (pkr_translate.c over MojoShader), and Vulkan compiles
# its GLSL with glslang (pkr_glslang.cpp): a fallback, never the game's path.
RENDER_SOURCES = [
    "pkr_device.c", "pkr_gamma.c", "pkr_core.c", "pkr_buffer.c", "pkr_texture.c", "pkr_shader.c", "pkr_shaderlib.c", "pkr_ff.c",
    "pkr_effect.c", "pkr_present.c", "pkr_gles.c", "pkr_vulkan.c", "pkr_watchdog.c", "pkr_fsr.c", "pkr_translate.c",
    "pkr_texcache.c", "pkr_vkdriver.c", "pkr_bench.c",
]
MOJO_SOURCES = [
    "mojoshader.c", "mojoshader_common.c", "mojoshader_assembler.c", "mojoshader_preprocessor.c",
    "mojoshader_lexer.c", "profiles/mojoshader_profile_common.c", "profiles/mojoshader_profile_glsl.c",
    "profiles/mojoshader_profile_d3d.c", "profiles/mojoshader_profile_bytecode.c", "mojoshader_effects.c",
]
# glslang 11.11 from the pinned NDK's shaderc sources (its Android.mk lists), without HLSL and the C interface.
RENDER_CXX_SOURCES = ["pkr_glslang.cpp"]
GLSLANG = NDK / "sources/third_party/shaderc/third_party/glslang"
GLSLANG_SOURCES = [
    "glslang/GenericCodeGen/CodeGen.cpp", "glslang/GenericCodeGen/Link.cpp",
    "glslang/MachineIndependent/attribute.cpp", "glslang/MachineIndependent/Constant.cpp",
    "glslang/MachineIndependent/glslang_tab.cpp", "glslang/MachineIndependent/InfoSink.cpp",
    "glslang/MachineIndependent/Initialize.cpp", "glslang/MachineIndependent/Intermediate.cpp",
    "glslang/MachineIndependent/intermOut.cpp", "glslang/MachineIndependent/IntermTraverse.cpp",
    "glslang/MachineIndependent/iomapper.cpp", "glslang/MachineIndependent/limits.cpp",
    "glslang/MachineIndependent/linkValidate.cpp", "glslang/MachineIndependent/parseConst.cpp",
    "glslang/MachineIndependent/ParseContextBase.cpp", "glslang/MachineIndependent/ParseHelper.cpp",
    "glslang/MachineIndependent/PoolAlloc.cpp", "glslang/MachineIndependent/propagateNoContraction.cpp",
    "glslang/MachineIndependent/reflection.cpp", "glslang/MachineIndependent/RemoveTree.cpp",
    "glslang/MachineIndependent/Scan.cpp", "glslang/MachineIndependent/ShaderLang.cpp",
    "glslang/MachineIndependent/SpirvIntrinsics.cpp", "glslang/MachineIndependent/SymbolTable.cpp",
    "glslang/MachineIndependent/Versions.cpp", "glslang/MachineIndependent/preprocessor/PpAtom.cpp",
    "glslang/MachineIndependent/preprocessor/PpContext.cpp", "glslang/MachineIndependent/preprocessor/Pp.cpp",
    "glslang/MachineIndependent/preprocessor/PpScanner.cpp", "glslang/MachineIndependent/preprocessor/PpTokens.cpp",
    "glslang/OSDependent/Unix/ossource.cpp", "OGLCompilersDLL/InitializeDll.cpp",
    "SPIRV/GlslangToSpv.cpp", "SPIRV/InReadableOrder.cpp", "SPIRV/Logger.cpp", "SPIRV/SpvBuilder.cpp",
    "SPIRV/SpvPostProcess.cpp", "SPIRV/SpvTools.cpp", "SPIRV/disassemble.cpp", "SPIRV/doc.cpp",
]


def glslang_build_info(out_dir):
    """glslang/build_info.h from the template, as glslang's build_info.py writes it."""
    template = (GLSLANG / "build_info.h.tmpl").read_text(encoding="utf-8")
    header = out_dir / "glslang/build_info.h"
    text = (template.replace("@major@", "11").replace("@minor@", "11").replace("@patch@", "0")
            .replace("@flavor@", ""))
    header.parent.mkdir(parents=True, exist_ok=True)
    if not header.is_file() or header.read_text(encoding="utf-8") != text:
        header.write_text(text, encoding="utf-8")
    return out_dir


def sha(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def load_size_opt_cold():
    """Fail closed on missing/stale selection or generated input, before compiling."""
    path = ROOT / "config/size-opt-cold.json"
    try:
        manifest = json.loads(path.read_text(encoding="utf-8"))
        selection = {key: manifest[key] for key in ("profile_sha256", "files")}
        digest = hashlib.sha256(json.dumps(selection, sort_keys=True,
                                          separators=(",", ":")).encode()).hexdigest()
        if digest != SIZE_OPT_SELECTION_SHA256:
            raise ValueError("selection differs from the pinned profile/source audit")
        files = manifest["files"]
        if (len(files) != 99 or sum(entry["functions"] for entry in files) != 9710 or
                manifest["files_count"] != 99 or manifest["functions"] != 9710):
            raise ValueError("expected 99 cold translation units and 9,710 functions")
        for entry in files:
            source = ROOT / entry["path"]
            if sha(source) != entry["sha256"]:
                raise ValueError("stale selected source: " + entry["path"])
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise RuntimeError(f"PORT_SIZE_OPT=1 requires the pinned cold manifest {path}: {error}") from error
    return manifest


_dep_hashes = {}


def dep_sha(path):
    """Content hash of a dependency, computed once per build; "" once it is gone."""
    key = str(path)
    if key not in _dep_hashes:
        try:
            _dep_hashes[key] = sha(path)
        except OSError:
            _dep_hashes[key] = ""
    return _dep_hashes[key]


def project_deps(depfile):
    """Files under ROOT named by a clang -MD file, with their hashes. The NDK's
    headers are left out: they change only with the pinned NDK."""
    text = depfile.read_text(encoding="utf-8", errors="replace")
    text = text.replace("\\\r\n", " ").replace("\\\n", " ")
    _, _, rest = text.partition(":")
    deps = {}
    for token in re.findall(r"(?:\\ |\S)+", rest):
        path = (ROOT / token.replace("\\ ", " ")).resolve()
        try:
            relative = path.relative_to(ROOT)
        except ValueError:
            continue
        if path.is_file():
            deps[relative.as_posix()] = dep_sha(path)
    return deps


def rewrite_hit_blur(payload):
    """At View::Render's hit branch, render the normal world before applying the native effect."""
    label = b"L_100B6C75:"
    end = b"L_100B6C8C:"
    start_at = payload.index(label) + len(label)
    end_at = payload.index(end, start_at)
    original = payload[start_at:end_at]
    if (b"RECOMP_CALL(sub_100B5C80); /* 0x100B6C7E:" not in original or
            b"RECOMP_CALL(sub_100B1DA0); /* 0x100B6C85:" not in original):
        raise RuntimeError("View::Render's hit blur branch does not match the pinned Engine.dll")
    # These are the same thiscall arguments as the normal world render at 0x100B6C97.
    # The branch keeps other uses of WORLD.SetRenderTarget on the original code path.
    hook = b"""
    {
        extern float pkr_hit_blur_strength(uint32_t view);
        extern void pkr_hit_blur_view(uint32_t view, float strength);
        float strength = pkr_hit_blur_strength(ebp);
        if (strength >= 0.0f) {
            PUSH32(esp, 0);
            esi = ebp + 0x360;
            PUSH32(esp, esi);
            ecx = ebp;
            RECOMP_CALL(sub_100B3320);
            RECOMP_FLAGS_IN();
            pkr_hit_blur_view(ebp, strength);
            goto L_100B6CD6;
        }
    }"""
    return payload[:start_at] + hook + payload[start_at:]


def main():
    prepare_all()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 8) - 2))
    parser.add_argument("--lto", action="store_true")
    # Profile-guided optimization (development): --pgo-gen builds an instrumented
    # library in build/android-pgogen/ (it writes a .profraw at the end of every
    # QA bench window, render/pkr_bench.c); --pgo-use builds the optimized one in
    # build/android-pgo/ from the merged .profdata. Neither touches build/android/.
    parser.add_argument("--pgo-gen", action="store_true")
    parser.add_argument("--pgo-use", type=Path)
    # Line tables (development): the same code with -gline-tables-only instead of -g0, in
    # <out dir>-lines/. Debug info does not change the code, so a profile of the shipped
    # library symbolizes against this twin with inlined frames (llvm-symbolizer --inlines).
    parser.add_argument("--line-tables", action="store_true")
    # NaN trace (development, tools/nan_trace.py): every lifted x87 float store checks for NaN and
    # logs its guest VA once ([nan] lines), in <out dir>-nantrace/.
    parser.add_argument("--nan-trace", action="store_true")
    # Solver-step probes (development, android/host/pk_probe.c) and entry tracing, in <out dir>-probe/.
    # Add PK_PROBE call sites in tools/lift_painkiller.py before wrapping the engine.
    parser.add_argument("--probe", action="store_true")
    # Stack poison (development, android/runtime/recomp_types.h PK_STACK_POISON): each lifted
    # function fills the 1 KiB below its entry esp with a NaN naming it, in <out dir>-poison/.
    parser.add_argument("--poison", action="store_true")
    args = parser.parse_args()
    if args.pgo_gen and args.pgo_use:
        parser.error("--pgo-gen and --pgo-use exclude each other")
    mode = os.environ.get("PORT_SIZE_OPT", "0")
    if mode not in ("0", "1"):
        parser.error("PORT_SIZE_OPT must be 0 or 1 (or unset)")
    size_opt = mode == "1"
    cold_manifest = load_size_opt_cold() if size_opt else None
    cold_sources = {ROOT / entry["path"] for entry in cold_manifest["files"]} if size_opt else set()
    generated = ROOT / "generated"
    out_dir = "build/android-pgogen" if args.pgo_gen else "build/android-pgo" if args.pgo_use else "build/android"
    if args.line_tables:
        out_dir += "-lines"
    if args.nan_trace:
        out_dir += "-nantrace"
    if args.probe:
        out_dir += "-probe"
    if args.poison:
        out_dir += "-poison"
    out = ROOT / out_dir / "libpainkiller.so"
    out.parent.mkdir(parents=True, exist_ok=True)
    common = [
        "--target=aarch64-linux-android26", "-O2", "-fno-strict-aliasing", "-fwrapv",
        "-fvisibility=hidden", "-fPIC", "-ffp-contract=off", "-fno-math-errno",
        "-gline-tables-only" if args.line_tables else "-g0",
        "-DRECOMP_X87_WINDOW", "-Iandroid/runtime", "-Iandroid/host", "-I" + str(generated),
    ]
    if size_opt:
        common += SIZE_OPT_COMPILE_FLAGS
    if args.nan_trace:
        common.append("-DPK_NAN_TRACE")
    if args.probe:
        common += ["-DPK_SOLVER_PROBE", "-DRECOMP_TRACE"]
    if args.poison:
        common.append("-DPK_STACK_POISON")
    pgo_link = []
    if args.pgo_gen:
        common += ["-fprofile-generate", "-DPK_PGO_GEN"]
        pgo_link = ["-fprofile-generate"]
    elif args.pgo_use:
        profile = args.pgo_use.resolve()
        # The profile's hash is part of the flags, so a new profile recompiles every object.
        common += ["-fprofile-use=" + str(profile), "-Wno-profile-instr-out-of-date",
                   "-Wno-profile-instr-unprofiled", "-Wno-backend-plugin",
                   "-DPK_PGO_PROFILE=" + sha(profile)[:16]]
    tasks = []
    for source in sorted(generated.rglob("*.c")):
        if source.name.endswith(".tmp"):
            continue
        # Guest pointers are one object (g_guest_mem), so a guest store no longer
        # reloads the x87 window and the GPR file. Locals keep the eight GPRs.
        # Plain accesses let a lifted loop reuse a value; RECOMP_BACKEDGE's yield
        # call still clobbers guest memory every 4096 iterations, so a spin on
        # another thread's flag cannot be hoisted out of the loop. Do not LTO
        # this together with a yield hook the compiler can see through.
        flags = common + ["-std=gnu11", "-Wno-unused-function", "-Wno-unused-variable", "-w",
                          "-DRECOMP_GUEST_PROVENANCE", "-DRECOMP_LOCAL_REGS", "-DRECOMP_PLAIN_MEMORY",
                          "-DRECOMP_X87_SCALAR"]
        if source.relative_to(ROOT).as_posix() in CALL_SITE_NO_OUTLINE:
            flags.append("-mno-outline")
        if source in cold_sources:
            flags = ["-Oz" if flag == "-O2" else flag for flag in flags]
        tasks.append((source, flags))
    for name in HOST_SOURCES:
        source = ROOT / "android/host" / name
        flags = common + ["-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                          "-DCRASHDAY_ANDROID_APP"]
        tasks.append((source, flags))
    for name in RENDER_SOURCES:
        source = ROOT / "android/render" / name
        flags = common + ["-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                          "-DCRASHDAY_ANDROID_APP", "-Ibuild/dependencies/mojoshader"]
        tasks.append((source, flags))
    mojo_flags = common + [
        "-w", "-DMOJOSHADER_EFFECT_SUPPORT", "-DMOJOSHADER_FLIP_RENDERTARGET", "-DMOJOSHADER_DEPTH_CLIPPING",
        "-DSUPPORT_PROFILE_HLSL=0", "-DSUPPORT_PROFILE_ARB1=0", "-DSUPPORT_PROFILE_ARB1_NV=0",
        "-DSUPPORT_PROFILE_METAL=0", "-DSUPPORT_PROFILE_SPIRV=0", "-DSUPPORT_PROFILE_GLSPIRV=0",
        "-DSUPPORT_PROFILE_GLSL120=0", "-Ibuild/dependencies/mojoshader",
    ]
    for name in MOJO_SOURCES:
        tasks.append((ROOT / "build/dependencies/mojoshader" / name, mojo_flags))
    glslang_gen = glslang_build_info(out.parent / "glslang_gen")
    cxx_flags = common + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-DGLSLANG_OSINCLUDE_UNIX",
                          "-I" + str(GLSLANG), "-I" + str(glslang_gen)]
    for name in RENDER_CXX_SOURCES:
        tasks.append((ROOT / "android/render" / name, cxx_flags + ["-Wall"]))
    for name in GLSLANG_SOURCES:
        # Objects of sources outside the tree go under obj/ndk-glslang/.
        tasks.append((GLSLANG / name, cxx_flags + ["-w"], Path("ndk-glslang") / name))

    def compile_one(task):
        source, flags = task[0], task[1]
        relative = task[2] if len(task) > 2 else source.relative_to(ROOT)
        obj = out.parent / "obj" / relative.with_suffix(".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        stamp = obj.with_suffix(".json")
        payload = source.read_bytes()
        cmd = [str(CLANGXX if source.suffix == ".cpp" else CLANG), *flags]
        generated = ROOT / "generated"
        if generated in source.parents:
            payload = engine_menu.rewrite(payload)
            payload = x87_scalar.rewrite(x87_precision.rewrite(payload))
            payload = script_recovery.rewrite(payload)
            payload = engine_files.rewrite(payload)
            if source.parent.name == "engine" and b"void sub_100B6720(void) {" in payload:
                payload = rewrite_hit_blur(payload)
            if args.nan_trace:
                payload = nan_trace.rewrite(payload)
            cmd = [str(CLANG), "-I", str(source.parent), *flags, "-x", "c"]
        if generated in source.parents:
            # Retain exactly the transformed bytes supplied to clang for the carry audit.
            compile_input = out.parent / 'compile-inputs' / source.relative_to(generated)
            compile_input.parent.mkdir(parents=True, exist_ok=True)
            if not compile_input.is_file() or compile_input.read_bytes() != payload:
                compile_input.write_bytes(payload)
        digest = hashlib.sha256(payload + b"\0x87-scalar-3\0" + json.dumps(flags).encode()).hexdigest()
        # A stamp holds the hashes of the project headers the object was built
        # with (from clang -MD), so a changed header recompiles its includers.
        if stamp.is_file() and obj.is_file():
            cached = json.loads(stamp.read_text(encoding="utf-8"))
            deps = cached.get("deps")
            if cached.get("input") == digest and deps is not None and all(
                    dep_sha(ROOT / name) == value for name, value in deps.items()):
                return obj, True
        depfile = obj.with_suffix(".d")
        dep_args = ["-MD", "-MF", str(depfile), "-MT", "x"]
        if generated in source.parents:
            result = subprocess.run(cmd + dep_args + ["-c", "-", "-o", str(obj)],
                                    cwd=ROOT, input=payload, capture_output=True)
        else:
            result = subprocess.run(cmd + dep_args + ["-c", str(source), "-o", str(obj)],
                                    cwd=ROOT, capture_output=True)
        if result.returncode:
            out_text = result.stdout.decode("utf-8", "replace")
            err_text = result.stderr.decode("utf-8", "replace")
            raise RuntimeError(f"compile failed: {relative}\n{out_text}{err_text}")
        stamp.write_text(json.dumps({"input": digest, "deps": project_deps(depfile)}), encoding="utf-8")
        return obj, False

    objects, cached = [], 0
    workers = max(1, args.jobs)
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futures = [pool.submit(compile_one, task) for task in tasks]
        for index, future in enumerate(as_completed(futures), 1):
            try:
                obj, reused = future.result()
            except BaseException:
                for pending in futures:
                    pending.cancel()
                raise
            objects.append(obj)
            cached += reused
            if index % 50 == 0 or index == len(tasks):
                print(f"compiled {index}/{len(tasks)} ({cached} cached)", flush=True)
    response = out.parent / "link.rsp"
    response.write_text("\n".join('"' + path.as_posix() + '"' for path in sorted(objects)), encoding="utf-8")
    # clang++ links glslang's C++ runtime statically (libc++ is not a system library).
    link = [str(CLANGXX), "--target=aarch64-linux-android26", "-fPIC", "-shared", "-static-libstdc++",
            "-Wl,-z,max-page-size=16384", "-Wl,-z,defs", "-Wl,--build-id=sha1",
            "@" + str(response), "-o", str(out), *pgo_link,
            "-lm", "-ldl", "-llog", "-landroid", "-lEGL", "-lGLESv3", "-laaudio", "-lz"]
    if size_opt:
        link += SIZE_OPT_LINK_FLAGS
    if args.lto:
        link[3:3] = ["-flto=thin", "-Wl,--lto-O2", "-Wl,--thinlto-jobs=" + str(workers)]
    subprocess.run(link, cwd=ROOT, check=True)
    receipt = {"output": out.name, "sha256": sha(out), "sources": len(tasks), "cached": cached, "lto": args.lto,
               "pgo": "gen" if args.pgo_gen else (sha(args.pgo_use.resolve()) if args.pgo_use else None),
               "size_opt": size_opt}
    if size_opt:
        receipt["size_opt_details"] = {
            "compile_flags": SIZE_OPT_COMPILE_FLAGS, "link_flags": SIZE_OPT_LINK_FLAGS,
            "cold_optimization": "-Oz",
            "no_outline_sources": sorted(CALL_SITE_NO_OUTLINE), "no_outline_flags": ["-mno-outline"],
            "other_optimization": "-O2",
            "profile_sha256": cold_manifest["profile_sha256"],
            "selection_sha256": SIZE_OPT_SELECTION_SHA256,
            "manifest_sha256": sha(ROOT / "config/size-opt-cold.json"),
            "cold_units": len(cold_sources), "cold_functions": cold_manifest["functions"],
        }
    out.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt))


if __name__ == "__main__":
    main()
