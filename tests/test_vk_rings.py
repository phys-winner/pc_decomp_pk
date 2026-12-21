"""Compile the real Vulkan ring helpers against a deterministic fence model."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "android/render/pkr_vulkan.c"
HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOGVK(...) ((void)0)
typedef struct vk_ring {
    uint32_t size, chunk, chunks, used, cur;
    uint32_t chunk_serial[64];
} vk_ring;
static struct { uint32_t serial, completed; } V;
static int flushes;
static void wait_serial(uint32_t serial)
{
    if (serial <= V.completed) return;
    if (serial >= V.serial) { V.completed = V.serial++; ++flushes; }
    else V.completed = serial;
}
__RING_SPAN__
static uint8_t bytes[16u << 20];
int main(void)
{
    vk_ring ring = {0};
    ring.size = sizeof bytes; ring.chunk = 1u << 20; ring.chunks = 16;
    ring.cur = 15; ring.used = ring.size - 256;
    V.serial = 1; V.completed = 0;
    for (int i = 0; i < 16; ++i) ring.chunk_serial[i] = 1;
    /* Real fog constants at the last alignment unit: the old separate VS/PS/
       port allocations straddle a flush, leaving VS in chunk 15 stamped 1. */
    uint32_t sizes[4] = {80, 0, 0, 64}, offsets[4];
    ring_alloc_blocks(&ring, sizes, 4, 256, offsets);
    assert(flushes == 1 && V.serial == 2 && V.completed == 1);
    assert(offsets[0] == 0 && offsets[3] == 256);
    memset(bytes + offsets[0], 0x5a, sizes[0]);
    memset(bytes + offsets[3], 0x6b, sizes[3]);
    for (int i = 0; i < 4; ++i) ring_reference(&ring, offsets[i], sizes[i]);
    assert(ring.chunk_serial[offsets[0] / ring.chunk] == 2);
    for (int i = 0; i < 15; ++i) {
        uint32_t at = ring_alloc(&ring, ring.chunk, 256);
        memset(bytes + at, 0xcc, ring.chunk);
        for (int j = 0; j < 80; ++j) assert(bytes[offsets[0] + j] == 0x5a);
        for (int j = 0; j < 64; ++j) assert(bytes[offsets[3] + j] == 0x6b);
        assert(V.completed == 1);
    }
    assert(ring_alloc(&ring, ring.chunk, 256) == 0);
    assert(flushes == 2 && V.completed == 2);
    /* Four populated blocks, including the fixed-function block. */
    uint32_t full[4] = {5120, 5120, 4096, 64};
    ring_alloc_blocks(&ring, full, 4, 256, offsets);
    for (int i = 0; i < 4; ++i) {
        assert(offsets[i] % 256 == 0);
        assert(offsets[i] / ring.chunk == offsets[0] / ring.chunk);
        if (i) assert(offsets[i] >= offsets[i - 1] + full[i - 1]);
    }
    /* Explicit reference stamping follows the actual command serial. */
    ++V.serial;
    for (int i = 0; i < 4; ++i) ring_reference(&ring, offsets[i], full[i]);
    assert(ring.chunk_serial[offsets[0] / ring.chunk] == V.serial);
    puts("PASS: atomic draw reservation, fog wrap, four blocks, submission serial");
    return 0;
}
'''


def test_vk_atomic_draw_reservation():
    text = SOURCE.read_text(encoding="utf-8")
    span = text.split("/* PKR_RING_SPAN_BEGIN */", 1)[1].split("/* PKR_RING_SPAN_END */", 1)[0]
    draw = text.split("static void vk_draw(", 1)[1].split("/* ============================================================== copies */", 1)[0]
    reserve = draw.index("ring_alloc_blocks(")
    assert reserve < draw.index("memcpy(V.uniforms.mem.map") < draw.index("vb->v[vb->cur].used = V.serial")
    assert reserve < draw.index("b->v[b->cur].used = V.serial")
    assert "ubo_put(" not in text
    assert "ring_reference(&V.uniforms, offs[b], sizes[b])" in draw
    assert "ring_reference(&V.staging, src_off, total)" in text
    with tempfile.TemporaryDirectory(prefix="pk-vk-rings-") as temporary:
        work = Path(temporary)
        unit = work / "rings.c"
        unit.write_text(HARNESS.replace("__RING_SPAN__", span), encoding="utf-8")
        if os.name == "nt":
            sys.path.insert(0, str(ROOT / "tools"))
            from build_shaders import CLANG_CL, host_environment
            env, linker = host_environment()
            obj, exe = work / "rings.obj", work / "rings.exe"
            subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W4", "/WX", "/c", str(unit), "/Fo" + str(obj)],
                           env=env, check=True, capture_output=True)
            subprocess.run([str(linker), "/nologo", str(obj), "/OUT:" + str(exe)], env=env, check=True, capture_output=True)
        else:
            exe = work / "rings"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", str(unit), "-o", str(exe)],
                           check=True, capture_output=True)
        subprocess.run([str(exe)], check=True)
