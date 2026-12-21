"""Exercise the whole-image attachment contract with six faces and four mips."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "android/render/pkr_vulkan.c"


def compile_and_run(harness):
    with tempfile.TemporaryDirectory(prefix="pk-vk-layouts-") as temporary:
        work = Path(temporary)
        unit = work / "layouts.c"
        unit.write_text(harness, encoding="utf-8")
        if os.name == "nt":
            sys.path.insert(0, str(ROOT / "tools"))
            from build_shaders import CLANG_CL, host_environment
            env, linker = host_environment()
            obj, exe = work / "layouts.obj", work / "layouts.exe"
            subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W4", "/WX", "/c", str(unit), "/Fo" + str(obj)],
                           env=env, check=True, capture_output=True)
            subprocess.run([str(linker), "/nologo", str(obj), "/OUT:" + str(exe)], env=env, check=True, capture_output=True)
        else:
            exe = work / "layouts"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", str(unit), "-o", str(exe)],
                           check=True, capture_output=True)
        subprocess.run([str(exe)], check=True)

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int VkImageLayout;
enum { VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
typedef struct { uint32_t aspectMask, baseMipLevel, levelCount, baseArrayLayer, layerCount; } VkImageSubresourceRange;
typedef struct { float depth; uint32_t stencil; } VkClearDepthStencilValue;
typedef union { float float32[4]; } VkClearColorValue;
typedef struct vk_tex {
    int image, depth;
    uint32_t levels, layers;
    VkImageLayout layout;
    VkImageLayout actual[6][4];
} vk_tex;
static vk_tex *current;
static int clears;
static int main_cb(void) { return 1; }
static uint32_t aspect_of(const vk_tex *t) { return t->depth ? 6u : 1u; }
static void transition(int cb, vk_tex *t, VkImageLayout to)
{
    assert(cb == 1);
    for (uint32_t face = 0; face < t->layers; ++face)
        for (uint32_t mip = 0; mip < t->levels; ++mip) {
            assert(t->actual[face][mip] == t->layout);
            t->actual[face][mip] = to;
        }
    t->layout = to;
}
static void verify_clear(int cb, int image, VkImageLayout layout, uint32_t n, const VkImageSubresourceRange *r)
{
    assert(cb == 1 && image == current->image);
    assert(layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && n == 1);
    assert(r->baseMipLevel == 0 && r->levelCount == current->levels);
    assert(r->baseArrayLayer == 0 && r->layerCount == current->layers);
    ++clears;
}
static void vkCmdClearColorImage(int cb, int image, VkImageLayout layout, const VkClearColorValue *value,
                                uint32_t n, const VkImageSubresourceRange *r)
{
    assert(!current->depth && value->float32[0] == 0 && value->float32[3] == 0);
    verify_clear(cb, image, layout, n, r);
}
static void vkCmdClearDepthStencilImage(int cb, int image, VkImageLayout layout, const VkClearDepthStencilValue *value,
                                       uint32_t n, const VkImageSubresourceRange *r)
{
    assert(current->depth && value->depth == 1 && value->stencil == 0);
    verify_clear(cb, image, layout, n, r);
}
__ATTACHMENT_SPAN__
int main(void)
{
    vk_tex cube = {0};
    cube.image = 7; cube.layers = 6; cube.levels = 4;
    current = &cube;
    for (uint32_t face = 0; face < 6; ++face) {
        attachment_prepare(&cube, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        /* An implicit pass transition touches just face/mip 0, and returns it
           to its initial/final layout. Other faces and mips stay unchanged. */
        cube.actual[face][0] = 99;
        cube.actual[face][0] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        assert(clears == 1);
    }
    transition(1, &cube, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    attachment_prepare(&cube, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    assert(clears == 1);
    vk_tex depth = {0};
    depth.image = 8; depth.depth = 1; depth.layers = 6; depth.levels = 4;
    current = &depth;
    attachment_prepare(&depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    assert(clears == 2);
    transition(1, &depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    puts("PASS: six faces, four mips, whole-image initial/final layout and initialization");
    return 0;
}
'''


def test_vk_layered_attachment_layouts():
    text = SOURCE.read_text(encoding="utf-8")
    span = text.split("/* PKR_ATTACHMENT_SPAN_BEGIN */", 1)[1].split("/* PKR_ATTACHMENT_SPAN_END */", 1)[0]
    begin = text.split("static void pass_begin(", 1)[1].split("static void target_select(", 1)[0]
    assert "attachment_prepare(t->color, k.cfinal)" in begin and "k.cinit = k.cfinal" in begin
    assert "attachment_prepare(t->depth, k.dfinal)" in begin and "k.dinit = k.dfinal" in begin
    compile_and_run(HARNESS.replace("__ATTACHMENT_SPAN__", span))
