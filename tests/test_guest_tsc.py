"""RDTSC must count from the game's start, not from the phone's boot (crash at Engine.dll 0x10001493).

Runs the shipped void_tsc_scale (recomp_types.h), base expression (kernel32.c) and lift32_divide
(instruction_math.h) on the host. The rest of both headers needs the ARM64 guest state.
"""
import re
import subprocess
from pathlib import Path

from test_menu_click import ROOT, compiler


def extract():
    types = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf-8")
    kernel = (ROOT / "android/host/kernel32.c").read_text(encoding="utf-8")
    math = (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8")
    divide = re.search(r"static inline void lift32_divide\(.*?\n\}\n", math, re.S)
    scale = re.search(r"static inline uint64_t void_tsc_scale\(.*?\n\}\n", types, re.S)
    base = re.search(r"\bg_tsc_base = ([^;]+);", kernel)
    assert scale and base and divide
    rdtsc = re.search(r"static inline uint64_t __rdtsc\(void\) \{.*?\n\}\n", types, re.S)
    assert "return void_tsc_scale(ticks, g_tsc_base, freq);" in rdtsc.group(0)
    init = re.search(r"__attribute__\(\(constructor\)\) static void guest_tsc_init\(void\)\s*\{.*?\n\}", kernel, re.S)
    assert init and base.group(0) in init.group(0), "the base must be set before any guest thread runs"
    return (divide.group(0) + scale.group(0) + "static inline uint64_t tsc_base(uint64_t ticks, uint64_t freq) { return "
            + base.group(1) + "; }\n")


def test_guest_tsc(tmp_path):
    (tmp_path / "tsc_extract.h").write_text(extract(), encoding="utf-8")
    exe = tmp_path / "test_guest_tsc.exe"
    subprocess.run(compiler() + ["-std=gnu11", "-O1", "-Wall", "-Wno-unused-function",
                                 "-I", str(tmp_path),
                                 str(ROOT / "tests/test_guest_tsc.c"), "-lm", "-o", str(exe)],
                   cwd=ROOT, check=True)
    result = subprocess.run([str(exe)], capture_output=True, text=True)
    assert result.returncode == 0, result.stdout
