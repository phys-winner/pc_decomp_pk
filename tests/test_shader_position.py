"""PKR_RENDERFIX1: verify the packed library, including skinning/loop/address code.

Checking ALL vertex arithmetic is deliberately stronger than a backwards slice
from position: it also covers shared globals, helper returns and palette indices.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import struct
import subprocess
import sys
import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_shaders import GLSLC, SHADER_RECORD, BUILTIN_RECORD, FORMAT


def library_modules():
    data = (ROOT / "build/shaders/pkr_shaderlib.bin").read_bytes()
    assert data[:8] == b"PKSHLIB\0" and struct.unpack_from("<I", data, 8)[0] == FORMAT
    sections = [struct.unpack_from("<III", data, 48 + 12 * i) for i in range(12)]
    words = sections[3][0]
    first, count, _ = sections[0]
    for i in range(count):
        rec = struct.unpack_from(SHADER_RECORD, data, first + i * struct.calcsize(SHADER_RECORD))
        yield f"{i:03d}.glsl.spv", data[words + 4 * rec[7]:words + 4 * (rec[7] + rec[8])]
    first, count, _ = sections[4]
    for i in range(count):
        _, _, at, n = struct.unpack_from(BUILTIN_RECORD, data, first + i * struct.calcsize(BUILTIN_RECORD))
        # Match by embedded bytes rather than by a second, brittle builtin name table.
        blob = data[words + 4 * at:words + 4 * (at + n)]
        matches = [p for p in (ROOT / "build/shaders/spv").glob("*.spv") if p.read_bytes() == blob]
        assert len(matches) == 1
        yield matches[0].name, blob


def inspect_module(item):
    name, blob = item
    path = ROOT / "build/shaders/spv" / name
    assert path.read_bytes() == blob, f"{name}: stale packed shader"
    subprocess.run([str(GLSLC.with_name("spirv-val.exe")), "--target-env", "vulkan1.0", str(path)],
                   check=True, capture_output=True)
    asm = subprocess.check_output([str(GLSLC.with_name("spirv-dis.exe")), str(path)], text=True)
    return check_vertex_assembly(name, asm)


def check_vertex_assembly(name, asm):
    if "OpEntryPoint Vertex" not in asm:
        return None
    # Position is member 0 of gl_PerVertex in glslang's Vulkan output.
    match = re.search(r"OpMemberDecorate (%\S+) (\d+) BuiltIn Position", asm)
    assert match, name
    assert f"OpMemberDecorate {match[1]} {match[2]} Invariant" in asm, name
    no_contract = set(re.findall(r"OpDecorate (%\S+) NoContraction", asm))
    ops = re.findall(r"(%\S+) = (OpFAdd|OpFMul|OpFSub|OpFDiv|OpVectorTimesScalar|OpMatrixTimesScalar|"
                     r"OpMatrixTimesVector|OpVectorTimesMatrix|OpMatrixTimesMatrix|OpOuterProduct) ", asm)
    missing = [(ident, op) for ident, op in ops if ident not in no_contract]
    assert not missing, (name, missing)
    assert " OpDot " not in asm, name
    assert not re.search(r"OpExtInst .* (?:Fma|FMix) ", asm), name
    # All game transforms use the same scalar dot instruction order, independent
    # of whether the result goes to oPos, a shared temporary, or fog first.
    dot = re.search(r'OpName (%\S+) "pkr_dot\(vf4;vf4;"', asm)
    if dot:
        fn = re.search(rf"{re.escape(dot[1])} = OpFunction .*?OpFunctionEnd", asm, re.S)[0]
        arithmetic = re.findall(r"= (OpFMul|OpFAdd) ", fn)
        assert arithmetic == ["OpFMul"] * 4 + ["OpFAdd"] * 3, (name, arithmetic)
    return name, len(ops), len(no_contract)


def test_whole_library_position_contract():
    with ThreadPoolExecutor(max_workers=3) as pool:
        results = list(pool.map(inspect_module, library_modules()))
    vertices = [r for r in results if r]
    assert len(results) == 153 and len(vertices) == 88
    print(f"validated {len(results)} modules; {len(vertices)} invariant vertices; "
          f"{sum(r[1] for r in vertices)} precise float operations")


def test_position_audit_rejects_missing_decorations():
    path = ROOT / "build/shaders/spv/073.glsl.spv"
    asm = subprocess.check_output([str(GLSLC.with_name("spirv-dis.exe")), str(path)], text=True)
    # The pre-fix library had neither decoration. Check both rejection paths,
    # independently, so accidentally dropping either check breaks this test.
    with pytest.raises(AssertionError):
        check_vertex_assembly(path.name, re.sub(r"^.* Invariant\n", "", asm, flags=re.M))
    with pytest.raises(AssertionError):
        check_vertex_assembly(path.name, re.sub(r"^.* NoContraction\n", "", asm, flags=re.M))

