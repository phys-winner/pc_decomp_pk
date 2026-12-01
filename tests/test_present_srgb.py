"""sRGB present gamma against a CPU reference of the display-referred ramp.

The Vulkan backbuffer is R8G8B8A8_UNORM. An sRGB swapchain encodes on store, so
the shader must look up the original encoded sample and decode only that result.
The old path encoded before the lookup; dark and mid codes then miss the ramp.
"""
import math
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRAG = ROOT / "android/render/shaders/present.frag"
VULKAN = ROOT / "android/render/pkr_vulkan.c"
BUILD = ROOT / "tools/build_shaders.py"


def encode_srgb(value):
    if value <= 0.0031308:
        return 12.92 * value
    return 1.055 * math.pow(value, 1.0 / 2.4) - 0.055


def decode_srgb(value):
    if value <= 0.04045:
        return value / 12.92
    return math.pow((value + 0.055) / 1.055, 2.4)


def quantize(value):
    return int(min(255, max(0, math.floor(value * 255.0 + 0.5))))


def gamma_lookup(value, ramp):
    code = int(min(1.0, max(0.0, value)) * 255.0 + 0.5)
    word = ramp[code]
    high = (word >> 8) & 255
    low = word & 255
    return (high * 256 + low) / 65535.0


def identity_ramp():
    return [257 * i for i in range(256)]


def near_identity_ramp():
    """One display step above identity at a dark code and a mid code."""
    ramp = identity_ramp()
    for code in (8, 40, 128):
        ramp[code] = min(65535, ramp[code] + 257)
    return ramp


def preprocess(source, defines):
    """Keep the lines a variant actually compiles. Mirrors the shader ifdefs."""
    out = []
    stack = []
    active = True
    for line in source.splitlines():
        stripped = line.strip()
        if stripped.startswith("#ifdef ") or stripped.startswith("#ifndef ") or stripped.startswith("#if "):
            if stripped.startswith("#ifdef "):
                cond = stripped.split(None, 1)[1].strip() in defines
            elif stripped.startswith("#ifndef "):
                cond = stripped.split(None, 1)[1].strip() not in defines
            else:
                expr = stripped[4:].strip()
                if not (expr.startswith("defined(") and expr.endswith(")")):
                    raise AssertionError(stripped)
                cond = expr[len("defined("):-1].strip() in defines
            stack.append((active, cond))
            active = active and cond
            continue
        if stripped.startswith("#else"):
            parent, cond = stack[-1]
            active = parent and not cond
            continue
        if stripped.startswith("#endif"):
            parent, _cond = stack.pop()
            active = parent
            continue
        if active:
            out.append(line)
    if stack:
        raise AssertionError("unclosed ifdef")
    return "\n".join(out)


def vulkan_source(body, gamma):
    defines = {"PKR_VULKAN"}
    if gamma:
        defines.add("PKR_GAMMA")
    return preprocess(body, defines)


def shader_order(source):
    main = source.split("void main()", 1)[1]
    lookup = main.find("gammaLookup(")
    decode = main.find("decodeSrgb(")
    encode = main.find("encodeSrgb(")
    if lookup < 0 or decode < 0 or encode >= 0 or not lookup < decode:
        return "old"
    return "lookup_then_decode"


def stored_byte(sample, ramp, srgb, order, use_lut=True):
    """Byte stored in the swapchain after the driver's sRGB encode, if any."""
    if order == "old" and srgb and use_lut:
        sample = encode_srgb(sample)
    written = gamma_lookup(sample, ramp) if use_lut else sample
    if srgb and order == "lookup_then_decode":
        written = decode_srgb(written)
    elif order == "old" and srgb and use_lut:
        written = decode_srgb(written)
    if srgb:
        return quantize(encode_srgb(written))
    return quantize(written)


def reference_byte(sample, ramp, srgb):
    """Lookup of the original encoded sample. sRGB store must come back to it."""
    return quantize(gamma_lookup(sample, ramp))


def test_present_srgb_matches_display_ramp():
    frag = FRAG.read_text(encoding="utf-8")
    vulkan = VULKAN.read_text(encoding="utf-8")
    build = BUILD.read_text(encoding="utf-8")
    assert "VK_FORMAT_R8G8B8A8_UNORM" in vulkan
    assert "tex_init(&V.bb, PKR_TEX_2D, VK_FORMAT_R8G8B8A8_UNORM" in vulkan
    # build_shaders.py compiles both Vulkan variants and only the gamma GLES one.
    assert '("present_frag", ""), ("present_gamma", "#define PKR_GAMMA 1\\n")' in build
    assert "#version 450\\n#define PKR_VULKAN 1\\n" in build
    assert "present_body if defines else None" in build

    plain = vulkan_source(frag, False)
    gamma = vulkan_source(frag, True)
    gles = preprocess(frag, {"PKR_GAMMA"})
    assert "layout(constant_id = 0) const bool srgbTarget" in plain
    assert "layout(constant_id = 0) const bool srgbTarget" in gamma
    assert "gammaRamp" not in plain and "gammaLookup" not in plain
    assert shader_order(gamma) == "lookup_then_decode"
    plain_main = plain.split("void main()", 1)[1]
    assert "decodeSrgb(" in plain_main and "gammaLookup(" not in plain_main
    assert "srgbTarget" not in gles and "decodeSrgb" not in gles
    assert "sampleColor.a" in gles and "gammaLookup(" in gles
    order = "lookup_then_decode"

    present = vulkan.split("static int present_init", 1)[1].split("static VkPipeline fullscreen_pipeline", 1)[0]
    spec_at = present.index("st[1].pSpecializationInfo = &spec")
    plain_pipe = present.index("&V.present_pipe)")
    gamma_pipe = present.index("&V.gamma_pipe)")
    assert spec_at < plain_pipe < gamma_pipe
    assert "pSpecializationInfo = NULL" not in present[spec_at:gamma_pipe]
    assert "VkSpecializationMapEntry entry = { 0, 0, sizeof srgb }" in present
    assert present.index("st[1].module = fs") < spec_at
    assert spec_at < present.index("st[1].module = gamma_fs") < gamma_pipe

    samples = [i / 255.0 for i in (0, 1, 8, 16, 40, 64, 128, 200, 254, 255)]
    identity = identity_ramp()
    for sample in samples:
        for srgb in (False, True):
            off = stored_byte(sample, identity, srgb, order, use_lut=False)
            lut = stored_byte(sample, identity, srgb, order, use_lut=True)
            assert off == lut, (sample, srgb, off, lut)
            assert off == reference_byte(sample, identity, srgb) or srgb
            if srgb:
                assert abs(off - reference_byte(sample, identity, srgb)) <= 1
            else:
                assert off == quantize(sample)
        # Writing the encoded sample straight into an sRGB target encodes twice.
        # Only the endpoints survive that. 254 is already one code off.
        if sample not in (0.0, 1.0):
            doubled = quantize(encode_srgb(sample))
            fixed = stored_byte(sample, identity, True, order, False)
            assert doubled != fixed, (sample, doubled, fixed)

    for ramp in (identity, near_identity_ramp()):
        for sample in samples:
            got = stored_byte(sample, ramp, False, order)
            assert got == reference_byte(sample, ramp, False)
            got_srgb = stored_byte(sample, ramp, True, order)
            assert abs(got_srgb - reference_byte(sample, ramp, True)) <= 1

    near = near_identity_ramp()
    for code in (8, 40, 128):
        sample = code / 255.0
        assert stored_byte(sample, near, False, order) != stored_byte(sample, identity, False, order, False)
        assert abs(stored_byte(sample, near, True, order) - reference_byte(sample, near, True)) <= 1
    for code in (0, 255):
        sample = code / 255.0
        assert stored_byte(sample, near, False, order) == stored_byte(sample, identity, False, order, False)
        assert stored_byte(sample, near, True, order) == stored_byte(sample, identity, True, order, False)

    dark = 8 / 255.0
    mid = 40 / 255.0
    # The previous encode-before-lookup path is not within one code of the ramp.
    for sample in (dark, mid):
        old = stored_byte(sample, identity, True, "old")
        ref = reference_byte(sample, identity, True)
        assert abs(old - ref) > 1, (old, ref)
        assert abs(stored_byte(sample, identity, True, order) - ref) <= 1


if __name__ == "__main__":
    test_present_srgb_matches_display_ramp()
    print("PASS: sRGB gamma lookup matches the display ramp")
