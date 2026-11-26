"""Build the launcher's on-device texture converter, libpktex.so (android/texconv), and its
adb-shell test front end pktexconv.

The Arm ASTC Encoder (reference/astcenc, Apache-2.0) and etcpak (reference/etcpak, BSD-3-Clause)
are compiled in; objects are cached by source hash and flags.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_android import CLANG  # noqa: E402
from dependencies import prepare_all

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/android/texconv"
LIBRARY = OUT / "libpktex.so"
CLI = OUT / "pktexconv"
CXX = CLANG.with_name("clang++.exe")
TARGET = "aarch64-linux-android26"
ASTC = ["-DASTCENC_NEON=1", "-DASTCENC_SVE=0", "-DASTCENC_SSE=0", "-DASTCENC_AVX=0", "-DASTCENC_POPCNT=0", "-DASTCENC_F16C=0"]
COMMON = ["--target=" + TARGET, "-O2", "-fPIC", "-fvisibility=hidden", "-ffunction-sections", "-fdata-sections", "-std=c++17",
          "-ffile-prefix-map=" + str(ROOT) + "=."]
HEADERS = [ROOT / "android/texconv/pktc.h", ROOT / "android/texconv/pktexconv.h", ROOT / "android/launcher/native/zipmount.h"]


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def units():
    out = [(p, ASTC + ["-w"]) for p in sorted((ROOT / "build/dependencies/astcenc").glob("*.cpp"))]
    out += [(ROOT / "build/dependencies/etcpak" / n, ["-DBCDEC_STATIC", "-DBCDEC_IMPLEMENTATION", "-w"])
            for n in ("ProcessRGB.cpp", "Tables.cpp", "Dither.cpp", "Decode.cpp")]
    out += [(ROOT / "android/texconv/pktexconv.cpp", ASTC + ["-Wall", "-Wextra", "-Werror"]),
            (ROOT / "android/texconv/pktexconv_jni.cpp", ["-Wall", "-Wextra", "-Werror"]),
            (ROOT / "android/texconv/pktexconv_cli.cpp", ["-Wall", "-Wextra", "-Werror"]),
            (ROOT / "android/launcher/native/zipmount.c", ["-std=gnu11", "-Wall", "-Wextra", "-Werror"])]
    return out


def compile_unit(unit):
    source, flags = unit
    obj = OUT / "obj" / (source.parent.name + "_" + source.stem + ".o")
    obj.parent.mkdir(parents=True, exist_ok=True)
    stamp = obj.with_suffix(".stamp")
    digest = hashlib.sha256(source.read_bytes() + b"".join(h.read_bytes() for h in HEADERS)
                            + json.dumps(COMMON + flags).encode()).hexdigest()
    if obj.is_file() and stamp.is_file() and stamp.read_text() == digest:
        return obj
    compiler = CLANG if source.suffix == ".c" else CXX
    result = subprocess.run([str(compiler), *COMMON, *flags, "-c", str(source), "-o", str(obj)], capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"{source.name}: {result.stdout}{result.stderr}")
    stamp.write_text(digest)
    return obj


def link(objects, output, shared):
    command = [str(CXX), "--target=" + TARGET, "-fuse-ld=lld", "-static-libstdc++", "-Wl,--gc-sections",
               "-Wl,--no-undefined", "-Wl,-z,max-page-size=16384", "-Wl,--build-id=sha1", *map(str, objects),
               "-llog", "-lz", "-o", str(output)]
    command[2:2] = ["-shared"] if shared else ["-pie"]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"link: {result.stdout}{result.stderr}")


def main():
    prepare_all()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jobs", type=int, default=3)
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        objects = list(pool.map(compile_unit, units()))
    link([o for o in objects if not o.name.endswith("pktexconv_cli.o")], LIBRARY, True)
    link([o for o in objects if not o.name.endswith("pktexconv_jni.o")], CLI, False)
    receipt = {"output": LIBRARY.relative_to(ROOT).as_posix(), "sha256": sha(LIBRARY), "target": TARGET,
               "sources": len(objects), "cli_sha256": sha(CLI)}
    LIBRARY.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
