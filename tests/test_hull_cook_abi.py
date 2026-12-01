"""Exercise the real hull_cook callback against the guest's clobbered argument slot."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def extract_function(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    at = opening + 1
    while depth:
        if source[at] == "{":
            depth += 1
        elif source[at] == "}":
            depth -= 1
        at += 1
    return source[start:at]


PREFIX = r"""
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>

static uint8_t guest[4096];
static uint32_t g_esp, g_eax;
static int fail_cook;
#define MEM32(address) (*(uint32_t *)(guest + (address)))
#define GPTR(address) ((void *)(guest + (address)))

static int void_vm_readable(uint32_t address, uint32_t size)
{
    return address >= 64 && !(address & 3u) && (uint64_t)address + size <= sizeof guest;
}

/* sub_1023FD80 saves the output pointers in registers, then at 0x1023FDF7
 * overwrites its fourth argument slot with qhull's status before returning. */
static void sub_1023FD80_lifted(void)
{
    uint32_t count_ptr = MEM32(g_esp + 12);
    uint32_t buf_ptr = MEM32(g_esp + 16);
    if (!fail_cook) {
        MEM32(count_ptr) = 2;
        MEM32(buf_ptr) = 512;
        for (unsigned i = 0; i < 24; ++i) guest[512 + i] = (uint8_t)(i + 1);
    }
    MEM32(g_esp + 16) = fail_cook ? 1u : 0u;
    g_eax = fail_cook ? 0u : 1u;
    g_esp += 4;
}
"""

SUFFIX = r"""
int main(void)
{
    int32_t count = -1;
    void *indices = NULL;
    uint32_t bytes = 0, id = 0;
    g_esp = 64;
    MEM32(64 + 12) = 200;
    MEM32(64 + 16) = 204;
    if (!hull_cook(NULL, 4, guest + 700, 48, &count, &indices, &bytes, &id)) return 1;
    if (count != 2 || bytes != 24 || id != 512 || indices != guest + 512) return 2;
    if (((uint8_t *)indices)[0] != 1 || ((uint8_t *)indices)[23] != 24) return 3;
    if (MEM32(64 + 16) != 0 || g_esp != 68 || g_eax != 1) return 4;

    fail_cook = 1;
    g_esp = 64;
    MEM32(64 + 12) = 200;
    MEM32(64 + 16) = 204;
    if (hull_cook(NULL, 4, guest + 700, 48, &count, &indices, &bytes, &id)) return 5;
    if (g_esp != 68 || g_eax != 0) return 6;
    puts("PASS hull callback retains output pointers when guest overwrites its argument slot");
    return 0;
}
"""


def main():
    source = (ROOT / "android/host/pk_native.c").read_text(encoding="utf-8")
    callback = extract_function(source, "static int hull_cook(")
    zig = shutil.which("zig")
    compiler = [zig, "cc"] if zig else [shutil.which("cc") or "cc"]
    if zig and os.name == "nt":
        compiler += ["-target", "x86_64-windows-gnu"]
    with tempfile.TemporaryDirectory(prefix="pk-hull-abi-") as temporary:
        directory = Path(temporary)
        driver = directory / "hull_abi.c"
        executable = directory / ("hull_abi.exe" if os.name == "nt" else "hull_abi")
        driver.write_text(PREFIX + "\n" + callback + "\n" + SUFFIX, encoding="utf-8")
        subprocess.run(compiler + ["-std=c11", "-Wall", "-Wextra", "-Werror", str(driver), "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
