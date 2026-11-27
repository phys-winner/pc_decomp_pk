"""Check stock spotlight translation using the current host translator."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_shaders import PAK, build_tool, bytecode_size, read_pak


def test_spotlight_shader():
    stock = read_pak(PAK)["proj.pso"]
    stock = stock[:bytecode_size(stock)]
    near_match = bytearray(stock)
    # Clear the x2 shift on the first MUL's destination without changing the texture reads.
    (destination,) = struct.unpack_from("<I", near_match, 40)
    assert destination == 0x81070000
    struct.pack_into("<I", near_match, 40, destination & ~0x01000000)

    with tempfile.TemporaryDirectory(prefix="pk-spotlight-") as temporary:
        work = Path(temporary)
        projector = work / "proj.pso"
        variant = work / "variant.pso"
        projector.write_bytes(stock)
        variant.write_bytes(near_match)
        listing = work / "shaders.txt"
        listing.write_text(f"ps {projector}\nps {variant}\n", encoding="utf-8")
        output = work / "shaders.json"
        subprocess.run([build_tool(), listing, output], check=True)
        translated, unpatched = json.loads(output.read_text(encoding="utf-8"))

    assert translated["samplers"] == [[0, 0], [1, 0], [2, 1], [3, 0]]
    assert "texture2DProj(ps_s0, ps_t0)" in translated["glsl"]
    assert "samplerCube ps_s2;" in translated["glsl"]
    assert "textureCube(ps_s2, ps_t2.xyz)" in translated["glsl"]
    assert unpatched["samplers"] == [[0, 0], [1, 0], [2, 0], [3, 0]]
    assert "texture2D(ps_s0, ps_t0.xy)" in unpatched["glsl"]
    assert "texture2D(ps_s2, ps_t2.xy)" in unpatched["glsl"]


if __name__ == "__main__":
    test_spotlight_shader()
    print("PASS: stock spotlight projects stage 0 and samples a cube at stage 2")
