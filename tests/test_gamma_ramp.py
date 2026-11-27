"""Compare the native gamma ramp against the G0 Unicorn reference."""
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "android/render"

HARNESS = r"""
#include "pkr_gamma.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void check_gles_display(const uint16_t ramp[PKR_GAMMA_ENTRIES])
{
    uint8_t codes[PKR_GAMMA_ENTRIES];
    pkr_gamma_pack_display(ramp, codes);
    for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i) {
        const float sample = (float)i / 255.0f;
        const int index = (int)(fminf(fmaxf(sample, 0.0f), 1.0f) * 255.0f + 0.5f);
        assert(index == i);

        /* Emulate mediump's binary16 round trip from R8 UNORM to the 8-bit framebuffer. */
        int exponent;
        const float fraction = frexpf((float)codes[index] / 255.0f, &exponent);
        const float fetched = ldexpf(nearbyintf(ldexpf(fraction, 11)), exponent - 11);
        const int output = (int)nearbyintf(fetched * 255.0f);
        assert(output == codes[index]);
        assert(abs(output - (int)nearbyint((double)ramp[i] / 257.0)) <= 1);
    }
}

int main(void)
{
    static const struct {
        float contrast, gamma, brightness;
        uint16_t expected[5];
    } cases[] = {
        { .5f, 1.0f, .5f, { 0, 16448, 32896, 49344, 65535 } },
        { .2f, 1.0f, .8f, { 19661, 31174, 42688, 54202, 65535 } },
        { .8f, 1.0f, .2f, { 0, 1722, 23104, 44486, 65535 } },
        { .5f, 2.0f, .5f, { 0, 32832, 46431, 56866, 65535 } },
        { .5f, 0.0f, .5f, { 0, 0, 0, 0, 0 } },
    };
    static const int indices[] = { 0, 64, 128, 192, 255 };
    uint16_t ramp[PKR_GAMMA_ENTRIES];
    uint8_t bytes[2 * PKR_GAMMA_ENTRIES];
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
        int identity = pkr_gamma_build(cases[k].contrast, cases[k].gamma, cases[k].brightness, ramp);
        assert(identity == (k == 0));
        for (size_t i = 0; i < sizeof indices / sizeof indices[0]; ++i) {
            int actual = ramp[indices[i]];
            int expected = cases[k].expected[i];
            if (actual != expected) fprintf(stderr, "case %zu index %d: got %d, expected %d\n",
                                           k, indices[i], actual, expected);
            assert(actual == expected);
        }
        pkr_gamma_pack(ramp, bytes);
        check_gles_display(ramp);
        for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i) {
            if (k == 0) assert(ramp[i] == 257 * i);
            if (cases[k].gamma == 0.0f) assert(ramp[i] == 0);
            assert((bytes[2 * i] << 8 | bytes[2 * i + 1]) == ramp[i]);
        }
    }
    assert(!pkr_gamma_build(.5f, NAN, .5f, ramp));
    for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i) assert(ramp[i] == 0);
    check_gles_display(ramp);
    assert(!pkr_gamma_build(.2f, -1.0f, .8f, ramp));
    for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i) assert(ramp[i] == 0);
    check_gles_display(ramp);
    static const float ends[] = { 0.0f, 0.5f, 1.0f };
    static const float gammas[] = { 0.0f, 0.01f, 1.0f, 1.5f, 2.0f, 5.0f };
    for (size_t c = 0; c < sizeof ends / sizeof ends[0]; ++c) {
        for (size_t g = 0; g < sizeof gammas / sizeof gammas[0]; ++g) {
            for (size_t b = 0; b < sizeof ends / sizeof ends[0]; ++b) {
                pkr_gamma_build(ends[c], gammas[g], ends[b], ramp);
                check_gles_display(ramp);
            }
        }
    }
    pkr_gamma_build(.3f, 1.5f, .7f, ramp);
    check_gles_display(ramp);
    puts("PASS: G0 gamma ramp reference, identity, invalid gamma and packed LUT");
    return 0;
}
"""


def test_engine_gamma_argument_order():
    engine = ROOT / "generated/engine"
    apply = (engine / "functions_0043.c").read_text(encoding="utf-8")
    preview = (engine / "functions_0038.c").read_text(encoding="utf-8")

    def stack_at_call(source, first, call, memory, **registers):
        # Execute the straight-line lifted argument setup. The call macro
        # pushes its return word after this, so the slot sees these words at ESP+4.
        first_line = next(line for line in source.splitlines() if f"/* {first}:" in line)
        block = source[source.index(first_line):source.index(f"/* {call}:")]
        registers["esp"] = 0x100

        def value(expr):
            if expr.startswith("MEM32("):
                return memory[value(expr[6:-1])]
            if " + " in expr:
                base, offset = expr.split(" + ")
                return value(base) + int(offset, 0)
            return registers[expr]

        for line in block.splitlines():
            statement = line.split("/*", 1)[0].strip().rstrip(";")
            if statement.startswith("RECOMP_ICALL("):
                break
            push = re.fullmatch(r"PUSH32\(esp, (.+)\)", statement)
            if push:
                word = value(push[1])
                registers["esp"] -= 4
                memory[registers["esp"]] = word
            else:
                dest, src = statement.split(" = ")
                registers[dest] = value(src)
        return tuple(memory[registers["esp"] + i] for i in (0, 4, 8))

    # ApplyVideoSettings stores Brightness at +0x10, Contrast at +0x14,
    # and Gamma at +0x18. The +0x1C load comes after two pushes.
    assert stack_at_call(apply, "0x1013F94C", "0x1013F961",
                         {0x110: 70, 0x114: 30, 0x118: 150, 0x40: 0x20},
                         ebp=0x40, edi=0) == (30, 150, 70)
    # The live binding stores Lua args 1, 2, 3 at +8, +4 and +0.
    assert stack_at_call(preview, "0x101236FB", "0x1012370B",
                         {0x100: 70, 0x104: 150, 0x108: 30, 0x40: 0x20},
                         ecx=0x40) == (30, 150, 70)


def test_gamma_ramp():
    with tempfile.TemporaryDirectory(prefix="pk-gamma-") as temporary:
        work = Path(temporary)
        harness = work / "test_gamma.c"
        harness.write_text(HARNESS, encoding="utf-8")
        source = RENDER / "pkr_gamma.c"
        if os.name == "nt":
            sys.path.insert(0, str(ROOT / "tools"))
            from build_shaders import CLANG_CL, host_environment

            env, linker = host_environment()
            objects = []
            for unit in (harness, source):
                obj = work / (unit.stem + ".obj")
                subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W4", "/WX", "/I" + str(RENDER),
                                "/c", str(unit), "/Fo" + str(obj)], cwd=work, env=env, check=True)
                objects.append(str(obj))
            exe = work / "test_gamma.exe"
            subprocess.run([str(linker), "/nologo", *objects, "/OUT:" + str(exe)], cwd=work, env=env, check=True)
        else:
            exe = work / "test_gamma"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(RENDER), str(harness), str(source), "-lm", "-o", str(exe)],
                           cwd=work, check=True)
        subprocess.run([str(exe)], cwd=work, check=True)


if __name__ == "__main__":
    test_gamma_ramp()
    test_engine_gamma_argument_order()
