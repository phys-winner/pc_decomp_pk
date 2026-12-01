"""Exercise the ring lift patch twice and compile its real geometry helper."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location("lift_painkiller", ROOT / "tools/lift_painkiller.py")
lift = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lift)

with tempfile.TemporaryDirectory(prefix="pk-boss-ring-") as temp:
    folder = Path(temp)
    path = folder / "functions_0000.c"
    push = "    PUSH32(esp, eax); /* 0x1008EBDC: push eax */"
    path.write_text("void boss(void) {\n" + push + "\n}\n", encoding="utf-8")
    lift.wrap_engine_boss_ring(folder)
    first = path.read_text(encoding="utf-8")
    assert first.count("pk_hud_fit_boss_quad(&boss_x") == 1
    assert first.count(push) == 1 and "MEMF(esp + 8) = boss_w" in first
    lift.wrap_engine_boss_ring(folder)
    assert path.read_text(encoding="utf-8") == first
    zig = shutil.which("zig")
    if not zig:
        raise SystemExit("zig is required")
    exe = folder / "test.exe"
    subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-std=c11",
                    str(ROOT / "tests/test_boss_ring.c"), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("PASS real boss-ring lift hook is applied once")
