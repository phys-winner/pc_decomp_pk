"""x87 precision control for chosen lifted bodies (the build applies it before x87_scalar).

The original D3Dev.dll creates its Direct3D 9 device without D3DCREATE_FPU_PRESERVE
(behaviour flags 0x40, 0x50 or 0x80 at 0x10006C02), so on the PC the game's main thread
computes every x87 result rounded to 24 bits of mantissa after device creation. The port
computes doubles. Havok's qhull (built with REALfloat: float coordinates) relies on its
intermediates being as rounded as the floats it stores: with double intermediates the
"outside" and "coplanar" decisions of one point disagree between computations, and the
facet merging of some level meshes never ends (C4L2_Babel and C6L4_City hung at load,
2026-11-25).

For the bodies in RANGES each x87 arithmetic statement rounds its destination slot to 24 bits
afterwards, as the x87 does under single precision with rounding to nearest (Direct3D's
setting): (double)(float)x, two conversions, the same result for every value a float holds
(qhull's coordinates and distances; the x87's wider exponent only differs beyond FLT_MAX and
below FLT_MIN). android/host/pk_native.c (pk_hull_build) also sets the control word's
precision field to 24 bits around qh_new_qhull, as Direct3D left it. Loads (fld, fild), sign changes and compares are
exact on the x87 as well and stay as they are; float stores already round to nearest.
The same rewrite as the Heroes V port's (homm5/tools/build_android.py, round_x87_precision).
"""
import re

# qhull inside Havok (Engine.dll): the functions from qh_new_qhull's callers to the last
# function referencing a qhull message (IDA, 2026-11-25), a contiguous library. That last one,
# sub_102616A0, ends at 0x102618C3; from 0x102618D0 on are Havok's vector and transform helpers
# (PhysicsObject::SetOrientation, the convex agents, sub_10261EA0 transform inverse * b), which
# compute doubles like the rest of the port and the native pk_hk_mul_inverse.
RANGES = ((0x1023FEB0, 0x102618D0),)

_FN = re.compile(rb"(?m)^void sub_([0-9A-Fa-f]{8})\(void\) \{")
_ROUNDED = re.compile(rb"^(?P<code>[^\r\n]*?)(?P<comment>/\* 0x[0-9A-F]{8}: "
                      rb"f(?:i?(?:add|sub|subr|mul|div|divr)p?|sqrt)\b[^\r\n]*?\*/)", re.M)
_DESTINATION = re.compile(rb"(_st\[\d\])\s*[-+*/]?=(?!=)")


def _in_ranges(va):
    return any(lo <= va < hi for lo, hi in RANGES)


def _round_body(body):
    def rounded(match):
        code = match["code"]
        target = _DESTINATION.search(code)
        if not target:
            raise ValueError("x87 arithmetic without a destination slot: " + match[0].decode(errors="replace"))
        slot = target[1]
        return code.rstrip() + b" %s = (double)(float)%s; " % (slot, slot) + match["comment"]
    return _ROUNDED.sub(rounded, body)


def rewrite(data):
    matches = list(_FN.finditer(data))
    if not matches or not any(_in_ranges(int(m.group(1), 16)) for m in matches):
        return data
    out = [data[:matches[0].start()]]
    for index, match in enumerate(matches):
        end = matches[index + 1].start() if index + 1 < len(matches) else len(data)
        chunk = data[match.start():end]
        out.append(_round_body(chunk) if _in_ranges(int(match.group(1), 16)) else chunk)
    return b"".join(out)
