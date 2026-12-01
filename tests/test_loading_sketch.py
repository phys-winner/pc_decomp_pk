"""The synchronous loading draw must retain its original stretched rectangle."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import lift_painkiller as lift


def test_loading_sketch():
    line = "RECOMP_CALL(sub_1008B830); /* 0x1006A347: call 0x1008b830 */"
    original = lift._hud_fit_anchor(line)
    fitted = lift._hud_fit_quad(line, "pk_hud_fit_slot")
    with tempfile.TemporaryDirectory(prefix="pk-loading-sketch-") as temp:
        folder = Path(temp)
        path = folder / "functions_0000.c"
        for before in (original, fitted):
            path.write_text(before, encoding="utf-8")
            lift.restore_engine_loading_sketch(folder)
            assert path.read_text(encoding="utf-8") == original
            lift.restore_engine_loading_sketch(folder)
            assert path.read_text(encoding="utf-8") == original
        path.write_text(original + "\n" + original, encoding="utf-8")
        try:
            lift.restore_engine_loading_sketch(folder)
        except SystemExit:
            pass
        else:
            raise AssertionError("duplicate loading draw must be rejected")
    print("PASS original loading rectangle, old hook removal and repeated generation")


if __name__ == "__main__":
    test_loading_sketch()
