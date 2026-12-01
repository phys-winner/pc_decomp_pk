"""Host regression for the occlusion-query reset span in pkr_vulkan.c.

Compiles the real query_pool_arm / query_slot_reset helpers with Vulkan call
stubs. A new or replaced pool resets each slot's full slice once; later frames
reset only the indices that slot began. queryCount 0 is never submitted.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "android/render/pkr_vulkan.c"

HARNESS = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PKR_QUERY_SLICE 1024
enum { FRAMES = 2 };

__QUERY_SPAN__

static int reset_calls;
static uint32_t last_first, last_count;

static void vkCmdResetQueryPool(uint32_t first, uint32_t count)
{
    assert(count > 0 && count <= (uint32_t)PKR_QUERY_SLICE);
    assert(first + count <= (uint32_t)PKR_QUERY_SLICE * FRAMES);
    ++reset_calls;
    last_first = first;
    last_count = count;
}

/* Same guard as slot_begin: no command when the count is 0 or the pool is absent. */
static void slot_reset(uint32_t *used, int slot, int have_pool)
{
    uint32_t first = 99;
    uint32_t count = query_slot_reset(used, slot, &first);
    if (count && have_pool) vkCmdResetQueryPool(first, count);
}

static int begin_query(uint32_t *used, int slot, uint32_t *index)
{
    if (used[slot] >= (uint32_t)PKR_QUERY_SLICE) return 0;
    *index = (uint32_t)slot * (uint32_t)PKR_QUERY_SLICE + used[slot]++;
    return 1;
}

int main(void)
{
    uint32_t used[FRAMES];
    uint32_t index = 0;
    int before;

    /* Initial creation: every slot's first begin resets the whole slice. */
    memset(used, 0x5a, sizeof used);
    query_pool_arm(used, FRAMES, 1);
    assert(used[0] == PKR_QUERY_SLICE && used[1] == PKR_QUERY_SLICE);
    slot_reset(used, 0, 1);
    assert(reset_calls == 1 && last_first == 0 && last_count == PKR_QUERY_SLICE && used[0] == 0);
    assert(used[1] == PKR_QUERY_SLICE);
    slot_reset(used, 1, 1);
    assert(reset_calls == 2 && last_first == PKR_QUERY_SLICE && last_count == PKR_QUERY_SLICE && used[1] == 0);

    /* Recycled slot that began nothing: queryCount 0 is not submitted. */
    before = reset_calls;
    slot_reset(used, 0, 1);
    slot_reset(used, 1, 1);
    assert(reset_calls == before && used[0] == 0 && used[1] == 0);

    /* Recycled after a short run: only those indices, and they are sequential. */
    assert(begin_query(used, 0, &index) && index == 0);
    assert(begin_query(used, 0, &index) && index == 1);
    assert(begin_query(used, 0, &index) && index == 2);
    slot_reset(used, 0, 1);
    assert(last_count == 3 && last_first == 0 && used[0] == 0);
    assert(begin_query(used, 1, &index) && index == PKR_QUERY_SLICE);
    slot_reset(used, 1, 1);
    assert(last_count == 1 && last_first == PKR_QUERY_SLICE);

    /* Full slice, then one more begin is refused. The next reset is the whole slice. */
    for (uint32_t i = 0; i < PKR_QUERY_SLICE; ++i) {
        assert(begin_query(used, 0, &index));
        assert(index == i);
    }
    assert(!begin_query(used, 0, &index));
    assert(used[0] == PKR_QUERY_SLICE);
    slot_reset(used, 0, 1);
    assert(last_count == PKR_QUERY_SLICE && last_first == 0 && used[0] == 0);

    /* Replacing the pool must not keep a stale partial count. */
    used[0] = 7;
    used[1] = 1;
    query_pool_arm(used, FRAMES, 1);
    assert(used[0] == PKR_QUERY_SLICE && used[1] == PKR_QUERY_SLICE);
    slot_reset(used, 0, 1);
    assert(last_count == PKR_QUERY_SLICE && last_first == 0);

    /* No pool: counts go to zero and no reset command is recorded. */
    used[0] = 9;
    used[1] = PKR_QUERY_SLICE;
    query_pool_arm(used, FRAMES, 0);
    assert(used[0] == 0 && used[1] == 0);
    before = reset_calls;
    slot_reset(used, 0, 0);
    slot_reset(used, 1, 0);
    assert(reset_calls == before);

    /* Failed pool: begin is refused and does not consume an index.
       A stale serial/active pair is reported visible and then cleared. */
    {
        uint32_t serial = 40;
        int active = 1;
        int visible = 0;
        uint32_t stuck = 3;
        assert(!query_begin_ok(0, stuck));
        assert(stuck == 3);
        assert(query_begin_ok(1, 0));
        assert(!query_begin_ok(1, (uint32_t)PKR_QUERY_SLICE));
        assert(!query_begin_ok(0, 0));
        query_clear_stale(&serial, &active);
        assert(serial == 0 && active == 0);
        serial = 40;
        active = 1;
        visible = 0;
        assert(query_result_no_pool(&serial, &active, &visible) == 1);
        assert(visible == 1 && serial == 0 && active == 0);
    }

    puts("PASS: occlusion query reset span");
    return 0;
}
"""


def source_text():
    return SOURCE.read_text(encoding="utf-8")


def test_query_reset_span():
    text = source_text()
    start = text.index("/* PKR_QUERY_SPAN_BEGIN */")
    end = text.index("/* PKR_QUERY_SPAN_END */")
    span = text[start:end]
    assert "query_pool_arm" in span and "query_slot_reset" in span
    assert "vkCmdResetQueryPool(s->pre, V.qpool, (uint32_t)V.cur * 1024u, 1024u)" not in text
    assert "if (qcount && V.qpool) vkCmdResetQueryPool" in text
    assert "query_pool_arm(V.qnext, FRAMES, V.qpool != VK_NULL_HANDLE)" in text
    begin = text[text.index("static void vk_query_begin"):text.index("static void vk_query_end")]
    assert "PKR_QUERY_SLICE" in begin and "V.qnext[V.cur]++" in begin
    assert "query_begin_ok" in begin and "query_clear_stale" in begin
    assert begin.index("query_begin_ok") < begin.index("vkCmdBeginQuery")
    assert begin.index("query_clear_stale") < begin.index("vkCmdBeginQuery")
    end = text[text.index("static void vk_query_end"):text.index("static int vk_query_result")]
    assert end.index("!V.qpool") < end.index("vkCmdEndQuery")
    result = text[text.index("static int vk_query_result"):text.index("static void vk_query_destroy")]
    assert "query_result_no_pool" in result and "vq->split = 0" in result
    assert result.index("query_result_no_pool") < result.index("vkGetQueryPoolResults")
    pend = text[text.index("static void pass_end"):text.index("static void pass_begin")]
    assert pend.index("if (V.qpool)") < pend.index("vkCmdEndQuery")
    pool = text.index("if (vkCreateQueryPool(V.dev, &qpi, NULL, &V.qpool)")
    arm = text.index("query_pool_arm(V.qnext, FRAMES, V.qpool != VK_NULL_HANDLE)")
    assert "open_query = NULL" in text[pool - 120:arm]
    nxt = text[text.index("static void slot_next"):text.index("static void vk_ui_promote")]
    assert nxt.index("slot_wait") < nxt.index("slot_begin")
    flush = text[text.index("static void flush_wait"):text.index("static int vk_gamma_prepare")]
    assert flush.index("slot_wait") < flush.index("slot_begin")

    harness = HARNESS.replace("__QUERY_SPAN__", span)
    with tempfile.TemporaryDirectory(prefix="pk-vk-queries-") as temporary:
        work = Path(temporary)
        unit = work / "test_vk_queries.c"
        unit.write_text(harness, encoding="utf-8")
        if os.name == "nt":
            sys.path.insert(0, str(ROOT / "tools"))
            from build_shaders import CLANG_CL, host_environment

            env, linker = host_environment()
            obj = work / "test_vk_queries.obj"
            exe = work / "test_vk_queries.exe"
            subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W4", "/WX",
                            "/c", str(unit), "/Fo" + str(obj)], cwd=work, env=env, check=True)
            subprocess.run([str(linker), "/nologo", str(obj), "/OUT:" + str(exe)], cwd=work, env=env, check=True)
        else:
            exe = work / "test_vk_queries"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            str(unit), "-o", str(exe)], cwd=work, check=True)
        subprocess.run([str(exe)], cwd=work, check=True)


def test_vk_swapchain():
    unit = ROOT / "tests/test_vk_swapchain.c"
    with tempfile.TemporaryDirectory(prefix="pk-vk-swapchain-") as temporary:
        work = Path(temporary)
        if os.name == "nt":
            sys.path.insert(0, str(ROOT / "tools"))
            from build_shaders import CLANG_CL, host_environment

            env, linker = host_environment()
            obj = work / "test_vk_swapchain.obj"
            exe = work / "test_vk_swapchain.exe"
            subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W4", "/WX",
                            "/I" + str(ROOT / "android/render"),
                            "/c", str(unit), "/Fo" + str(obj)], cwd=work, env=env, check=True)
            subprocess.run([str(linker), "/nologo", str(obj), "/OUT:" + str(exe)], cwd=work, env=env, check=True)
        else:
            exe = work / "test_vk_swapchain"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "android/render"), str(unit), "-o", str(exe)],
                           cwd=work, check=True)
        subprocess.run([str(exe)], cwd=work, check=True)


if __name__ == "__main__":
    test_query_reset_span()
    test_vk_swapchain()
