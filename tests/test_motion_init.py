"""Fresh Havok motions must have finite integration velocities before a TOI back-step."""

import ast
import math
from pathlib import Path
import re
import struct

import pytest


ROOT = Path(__file__).resolve().parents[1]


@pytest.mark.parametrize(
    "function, address, first, last",
    [
        ("sub_101FBE40", 0x101FBE8C, 0xE0, 0xFC),
        ("sub_102071A0", 0x10207210, 0xC0, 0xDC),
    ],
)
def test_motion_init(function, address, first, last):
    source = ast.parse((ROOT / "tools/lift_painkiller.py").read_text(encoding="utf-8"))
    guards = next(
        ast.literal_eval(node.value)
        for node in source.body
        if isinstance(node, ast.Assign)
        and any(isinstance(target, ast.Name) and target.id == "NAN_GUARDS" for target in node.targets)
    )
    statement = (
        f"{{ for (uint32_t _o = 0x{first:X}; _o < 0x{last + 4:X}; _o += 4) "
        "MEM32(esi + _o) = 0; }"
    )
    assert [entry for entry in guards if entry[1] == address] == [(function, address, statement)]

    signature = f"\nvoid {function}(void) {{\n"
    for path in sorted((ROOT / "generated/engine").glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        if signature in text:
            body = text.split(signature, 1)[1].split("\n}", 1)[0]
            break
    else:
        pytest.fail(f"Generated constructor {function} is missing")
    guard = f"    {statement} /* pk-guard 0x{address:08X} */"
    assert body.count(statement) == 1
    assert re.search(rf"^{re.escape(guard)}\n[^\n]+/\* 0x{address:08X}: ", body, re.M)

    offsets = range(first, last + 1, 4)
    assert len(offsets) == 8
    motion = bytearray(last + 4)
    for offset in offsets:
        struct.pack_into("<I", motion, offset, 0xFFFFFFFF)

    pos, t, t2 = 3.5, 0.0, 0.25
    for offset in offsets:
        (velocity,) = struct.unpack_from("<f", motion, offset)
        assert math.isnan(pos - t * velocity + t2 * velocity)

    for offset in offsets:
        struct.pack_into("<I", motion, offset, 0)
    for offset in offsets:
        (velocity,) = struct.unpack_from("<f", motion, offset)
        restored = pos - t * velocity + t2 * velocity
        assert math.isfinite(restored)
        assert restored == pos
