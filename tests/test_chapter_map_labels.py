"""Check fresh/legacy lift upgrades and run the emitted map glyph scaling."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import lift_painkiller as lift


def test_map_labels():
    with tempfile.TemporaryDirectory(prefix="pk-map-labels-") as temp:
        folder = Path(temp)
        captured = []
        apply = lift.apply_engine_patches
        try:
            lift.apply_engine_patches = lambda directory, patches, description: captured.extend(patches)
            lift.wrap_engine_chapter_map_labels(folder)
        finally:
            lift.apply_engine_patches = apply

        path = folder / "functions_0000.c"
        path.write_text("\n".join(old for old, new in captured), encoding="utf-8")
        lift.wrap_engine_chapter_map_labels(folder)
        corrected = path.read_text(encoding="utf-8")
        lift.wrap_engine_chapter_map_labels(folder)
        assert path.read_text(encoding="utf-8") == corrected

        legacy = corrected.replace(
            "MEMF(esp + 0x34) *= MEMF(0x103E9DEC) / 768.0f;",
            "MEMF(esp + 0x34) *= MEMF(0x103E9DE8) / 1024.0f;",
        )
        assert legacy != corrected
        path.write_text(legacy, encoding="utf-8")
        lift.wrap_engine_chapter_map_labels(folder)
        assert path.read_text(encoding="utf-8") == corrected

        glyphs = re.search(r"L_1008D9F9:\n(.*?)    _flag_a", corrected, re.S)[1]
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
static float sw, sh, gx, gy;
static float *cell(uint32_t address) {
    if (address == 0x103E9DE8) return &sw;
    if (address == 0x103E9DEC) return &sh;
    if (address == 0x34) return &gx;
    assert(address == 0x2C);
    return &gy;
}
#define MEMF(address) (*cell(address))
static void draw(int pk_chapter_map_labels) {
    uint32_t esp = 0;
EMITTED_GLYPHS
}
int main(void) {
    const float screens[][2] = {{1024,768},{1920,1080},{2424,1080},{768,1024}};
    for (unsigned i = 0; i < sizeof screens / sizeof screens[0]; ++i) {
        sw = screens[i][0]; sh = screens[i][1];
        gx = 12; gy = 20;
        draw(1);
        assert(fabsf(gx / gy - 12.0f / 20.0f) < 0.0001f);
        assert(fabsf(gy - 20 * sh / 768) < 0.001f);
        gx = 12; gy = 20;
        draw(0);
        assert(gx == 12 && gy == 20);
    }
}
'''.replace("EMITTED_GLYPHS", glyphs)
        source = folder / "glyphs.c"
        source.write_text(harness, encoding="utf-8")
        zig = shutil.which("zig")
        assert zig, "zig is required"
        exe = folder / "glyphs.exe"
        subprocess.run([zig, "cc", "-std=c11", str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS proportional map labels, unchanged other text, fresh/legacy/idempotent hooks")


if __name__ == "__main__":
    test_map_labels()
