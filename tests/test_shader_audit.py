"""Offline audit of the pinned English Painkiller shader pack."""
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_shaders import PAK, SDK, build_tool, bytecode_size, parse_effect, read_pak


@dataclass
class Program:
    code: bytes
    uses: list[str]

    @property
    def pixel(self):
        return self.code[2] == 255

    @property
    def version(self):
        return f"{'ps' if self.pixel else 'vs'}_{self.code[1]}_{self.code[0]}"


def programs():
    assets = read_pak(PAK)
    by_bytecode = {}

    def add(blob, use):
        size = bytecode_size(blob)
        assert size, use
        code = blob[:size]
        by_bytecode.setdefault(code, Program(code, [])).uses.append(use)

    for path, blob in sorted(assets.items()):
        if path.lower().endswith((".pso", ".vso")):
            add(blob, path)
    for path, blob in sorted(assets.items()):
        if not path.lower().endswith(".fxo"):
            continue
        fx = parse_effect(blob)
        for technique in fx["techniques"]:
            for p in technique["passes"]:
                for kind, value in p["states"]:
                    if kind in (146, 147):
                        offset, size = fx["objects"][value["objects"][0]]
                        add(blob[offset:offset + size], f"{path}:{technique['name']}/{p['name']}@{offset:#x}")
    return list(by_bytecode.values())


# SM1 has no encoded instruction length. Counts here cover the shipped opcodes.
# SM2/3 use the encoded length, including extra tokens for relative addressing.
SM1 = {
    0: 0, 1: 2, 2: 3, 3: 3, 4: 4, 5: 3, 6: 2, 7: 2, 8: 3, 9: 3,
    10: 3, 11: 3, 12: 3, 13: 3, 14: 2, 15: 2, 16: 2, 17: 3, 18: 4,
    19: 2, 20: 3, 21: 3, 22: 3, 23: 3, 24: 3, 31: 2, 64: 1, 65: 1,
    66: 1, 67: 2, 68: 2, 69: 2, 70: 2, 71: 2, 72: 2, 73: 2, 74: 2,
    76: 3, 77: 2, 78: 2, 79: 2, 80: 4, 81: 5, 86: 2, 88: 4,
}


def instructions(program):
    code = program.code
    words = struct.unpack(f"<{len(code) // 4}I", code)
    major = code[1]
    i = 1
    while words[i] != 0xFFFF:
        token = words[i]
        opcode = token & 0xFFFF
        if opcode == 0xFFFE:
            i += 1 + (token >> 16 & 0x7FFF)
            continue
        if opcode == 0xFFFD:
            n = 0
        elif major >= 2:
            n = token >> 24 & 15
        elif program.version == "ps_1_4" and opcode in (64, 66):
            n = 2
        else:
            n = SM1[opcode]
        yield opcode, token, words[i + 1:i + 1 + n]
        i += n + 1
    assert i == len(words) - 1


def register(token):
    return (token >> 28 & 7) | (token >> 8 & 24), token & 0x7FF


def ref_samplers(program):
    # For SM1 legacy reads, dimensions come from the stock material's map[n].
    stock_cubes = {
        "proj.pso": {2}, "ps_atten_dst2.pso": {2}, "skin_PixelSpecTable.pso": {2, 3},
        "water_embm_14.pso": {2}, "teleport_embm_14.pso": {2},
        "water_embm.pso": {3}, "teleport_embm.pso": {3},
    }
    result = {}
    for op, _, args in instructions(program):
        if op == 31 and register(args[1])[0] == 10:
            result[register(args[1])[1]] = {2: 0, 3: 1, 4: 2}[args[0] >> 27 & 15]
        if program.pixel and program.code[1] == 1 and op in (66, 67, 68, 69, 70, 72, 74, 76, 77):
            stage = register(args[0])[1]
            result[stage] = int(stage in stock_cubes.get(program.uses[0], set()))
    return result


def translate_batch(work, batch):
    listing = []
    for i, program in enumerate(batch):
        path = work / f"{i:03}.{'pso' if program.pixel else 'vso'}"
        path.write_bytes(program.code)
        listing.append(f"{'ps' if program.pixel else 'vs'} {path}\n")
    path = work / "inputs.txt"
    path.write_text("".join(listing), encoding="utf-8")
    output = work / "translated.json"
    subprocess.run([build_tool(), path, output], check=True)
    return json.loads(output.read_text(encoding="utf-8"))


@pytest.fixture(scope="module")
def stock(tmp_path_factory):
    batch = programs()
    return list(zip(batch, translate_batch(tmp_path_factory.mktemp("pkr-audit"), batch), strict=True))


def test_stock_interfaces_and_instruction_families(stock):
    assert len(stock) == 142
    assert sum(len(p.uses) for p, _ in stock) == 156
    for p, t in stock:
        body = t["glsl"]
        assert t["pixel"] == p.pixel and (t["major"], t["minor"]) == (p.code[1], p.code[0]), p.uses
        assert dict(t["samplers"]) == ref_samplers(p), p.uses
        for stage, kind in t["samplers"]:
            binding = (4 if p.pixel else 20) + stage
            sampler = ("sampler2D", "samplerCube", "sampler3D")[kind]
            assert f"layout(binding = {binding}) uniform highp {sampler}" in body, p.uses
        ops = list(instructions(p))
        stage = "ps" if p.pixel else "vs"
        for op, tok, args in ops:
            if op == 66 and p.code[1] >= 2:
                s = register(args[2])[1]
                suffix = ("2D", "Cube", "3D")[ref_samplers(p)[s]]
                project = "Proj" if tok >> 16 & 0xFF == 1 else ""
                assert f"texture{suffix}{project}({stage}_s{s}," in body, p.uses
            if op == 81:
                assert f"const vec4 {stage}_c{register(args[0])[1]} " in body, p.uses
            marker = {
                6: "1.0 /", 7: "inversesqrt(abs(", 8: "dot(", 9: "dot(",
                18: "mix(", 19: "fract(", 20: "dot(", 21: "dot(", 22: "dot(",
                23: "dot(", 24: "dot(", 32: "pow(", 36: "pkr_nrm(",
                37: "sin(" if op == 37 and args[0] >> 16 & 3 == 2 else "cos(", 78: "pkr_expp(" if p.code[1] == 1 else "exp2(",
                79: "pkr_log(", 80: "> 0.5", 88: ">= 0.0",
            }.get(op)
            if marker:
                assert marker in body, (p.uses, op, marker)
        if not p.pixel:
            assert re.search(r"^#define vs_o\w+ gl_Position$", body, re.M), p.uses
            assert "gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;" in body
            for color in ("oD0", "oD1"):
                if f"#define vs_{color} " in body:
                    assert f"vs_{color} = clamp(vs_{color}, 0.0, 1.0);" in body, p.uses
            if t["writes_fog"]:
                assert "io_11_0" in body and "io_11_1" not in body, p.uses
            if p.version == "vs_1_1" and "vs_a0" in body:
                # PKR_RENDERFIX1: float rounding is precise before integer conversion.
                assert "pkr_address = floor(" in body and "int(pkr_address)" in body, p.uses
            if p.version == "vs_1_1" and t["synthetic_ctab"]:
                assert t["fmap"] == [[0, 0, 256]] and t["f_total"] == 256, p.uses
        else:
            assert "#define ps_oC0 " in body, p.uses
            if p.code[1] == 1:
                assert "ps_oC0 = ps_r0;" in body, p.uses
            else:
                assert any(args and register(args[0]) == (8, 0) for _, _, args in ops), p.uses
            if p.code[1] == 1:
                assert all("clamp(" in line for line in body.splitlines()
                           if re.match(r"(#define|const vec4) ps_c\d+ ", line)), p.uses
        for key, total in (("fmap", "f_total"), ("imap", "i_total"), ("bmap", "b_total")):
            occupied = [i for dst, _, count in t[key] for i in range(dst, dst + count)]
            assert len(occupied) == len(set(occupied)) and all(i < t[total] for i in occupied), (p.uses, key)
        for sampler, dst in t["texbem"]:
            assert f"#define ps_s{sampler}_texbem ps_uniforms_vec4[{dst}]" in body
            assert f"#define ps_s{sampler}_texbeml ps_uniforms_vec4[{dst + 1}]" in body


def glslang():
    executable = shutil.which("glslangValidator")
    if executable:
        return Path(executable)
    emulator = SDK / "emulator/lib64/vulkan/glslangValidator.exe"
    return emulator if emulator.is_file() else None


def compile_glsl(programs, tmp_path, validator):

    def compile_one(item):
        i, (p, t) = item
        stage = "frag" if p.pixel else "vert"
        es = tmp_path / f"{i}.es.{stage}"
        vk = tmp_path / f"{i}.vk.{stage}"
        defs = ("#define PKR_ALPHA_FUNC 5\n#define PKR_FOG 1\n" if p.pixel else
                "".join(f"#define PKR_IN_{j} 0\n" for j in range(16)))
        es.write_text("#version 310 es\n" + defs + t["glsl"], encoding="utf-8")
        vk.write_text("#version 450\n" + t["glsl"], encoding="utf-8")
        for extra, path in (([], es), (["-V", "--target-env", "vulkan1.0", "-o", str(vk.with_suffix(".spv"))], vk)):
            result = subprocess.run([validator, *extra, path], capture_output=True, text=True)
            assert result.returncode == 0, (p.uses, path.name, result.stdout + result.stderr)

    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(compile_one, enumerate(programs)))


def test_stock_glsl_compiles(stock, tmp_path):
    validator = glslang()
    if not validator:
        pytest.skip("glslangValidator unavailable")
    compile_glsl(stock, tmp_path, validator)
class Vec(tuple):
    def __new__(cls, values):
        return super().__new__(cls, values)

    def __getattr__(self, mask):
        if not mask or any(c not in "xyzw" for c in mask):
            raise AttributeError(mask)
        return Vec(self["xyzw".index(c)] for c in mask)

    def op(self, other, operation):
        other = other if isinstance(other, Vec) else Vec([other])
        n = max(len(self), len(other))
        assert len(self) in (1, n) and len(other) in (1, n)
        return Vec(operation(self[i % len(self)], other[i % len(other)]) for i in range(n))

    def __add__(self, other):
        return self.op(other, lambda a, b: a + b)

    __radd__ = __add__

    def __mul__(self, other):
        return self.op(other, lambda a, b: a * b)

    __rmul__ = __mul__

    def __sub__(self, other):
        return self.op(other, lambda a, b: a - b)

    def __rsub__(self, other):
        return self.op(other, lambda a, b: b - a)

    def __truediv__(self, other):
        return self.op(other, lambda a, b: a / b)

    def __rtruediv__(self, other):
        return self.op(other, lambda a, b: b / a)

    def __neg__(self):
        return self * -1


def vec(size, *args):
    flat = Vec(x for a in args for x in (a if isinstance(a, Vec) else (a,)))
    assert len(flat) in (1, size)
    return flat if len(flat) == size else Vec([flat[0]] * size)


def clamp(v, a, b):
    return (v if isinstance(v, Vec) else Vec([v])).op(a, max).op(b, min)


def dot(a, b):
    return sum(x * y for x, y in zip(a, b, strict=True))


def sample(s, coord):
    # An analytic texture distinguishes stages, channels and every coordinate.
    d = sum((j + 1) * x for j, x in enumerate(coord))
    return Vec(0.5 + 0.42 * math.sin(d + 0.73 * k + 0.51 * s) for k in range(4))


def projected(uv, count):
    return Vec(v / uv[count - 1] if count and i < 3 else v for i, v in enumerate(uv))


def vertex_io(i, seed):
    return Vec(0.16 + 0.73 * ((i * 13 + j * 11 + seed * 17) % 37) / 37 for j in range(4))


def constant(i, seed):
    return vertex_io(i, seed) * 3.7 - 1.7


def mask_write(old, new, channels):
    out = list(old)
    for i, component in enumerate(channels):
        out[component] = new[i % len(new)]
    return Vec(out)


def interpret_d3d_sm1(program, projection, seed):
    initial = {i: vertex_io(i, seed) for i in range(8)}
    regs = {(3, i): projected(v, projection.get(i, 0)) for i, v in initial.items()}
    regs.update({(1, i): vertex_io(i + 8, seed) for i in range(2)})
    regs.update({(2, i): clamp(constant(i, seed), -1, 1) for i in range(8)})
    targets = ref_samplers(program)
    zero = Vec([0] * 4)
    matrix = []
    previous = regs.copy()

    def fetch(state, arg):
        value = state.get(register(arg), zero)
        swizzle = arg >> 16 & 255
        return Vec(value[swizzle >> (i * 2) & 3] for i in range(4))

    def read_src(state, arg):
        value = fetch(state, arg)
        modifier = arg >> 24 & 15
        return {
            0: lambda: value, 1: lambda: -value, 2: lambda: value - 0.5,
            3: lambda: 0.5 - value, 4: lambda: value * 2 - 1, 5: lambda: 1 - value * 2,
            6: lambda: 1 - value, 7: lambda: value * 2, 8: lambda: value * -2,
        }[modifier]()

    sm14 = program.code[0] == 4
    for op, token, args in instructions(program):
        if op == 0xFFFD:
            continue
        dst = register(args[0])
        stage = dst[1]
        if op == 81:
            regs[dst] = clamp(Vec(struct.unpack("<4f", struct.pack("<4I", *args[1:]))), -1, 1)
            continue
        if not token & 0x40000000:
            previous = regs.copy()
        if op in (64, 66):
            if sm14:
                coord = fetch(previous, args[1])
                mod = (args[1] >> 24) & 15
                if mod in (9, 10):
                    raw = previous[register(args[1])]
                    coord = coord / raw[2 if mod == 9 else 3]
            else:
                coord = previous[dst]
            if op == 66:
                value = sample(stage, coord[:2 + (targets[stage] != 0)])
            else:
                value = Vec((*coord[:3], 0)) if sm14 else Vec((*clamp(coord.xyz, 0, 1), 1))
        elif op in (67, 68):
            dv = fetch(previous, args[1])
            bump = vertex_io(stage + 3, seed)
            uv = previous[dst]
            value = sample(stage, (uv[0] + bump[0] * dv[0] + bump[2] * dv[1],
                                   uv[1] + bump[1] * dv[0] + bump[3] * dv[1]))
            if op == 68:
                value *= dv[2] * 0.4 + 0.3
        elif op in (73, 77):
            normal = read_src(previous, args[1])
            coord = previous[dst]
            matrix.append((dot(coord.xyz, normal.xyz), coord[3]))
            if op == 73:
                continue
            n, e = map(Vec, zip(*matrix, strict=True))
            value = sample(stage, n * (2 * dot(n, e) / dot(n, n)) - e)
            matrix.clear()
        else:
            src = [read_src(previous, a) for a in args[1:]]
            value = {
                1: lambda: src[0], 2: lambda: src[0] + src[1],
                3: lambda: src[0] - src[1], 4: lambda: src[0] * src[1] + src[2],
                5: lambda: src[0] * src[1], 8: lambda: Vec([dot(src[0].xyz, src[1].xyz)]),
                9: lambda: Vec([dot(src[0], src[1])]),
                18: lambda: src[0] * src[1] + (1 - src[0]) * src[2],
            }[op]()
        shift = (args[0] >> 24) & 15
        if shift:
            value *= 2 ** (shift if shift < 8 else shift - 16)
        if args[0] & (1 << 20):
            value = clamp(value, 0, 1)
        channels = [i for i in range(4) if args[0] >> (16 + i) & 1]
        regs[dst] = mask_write(regs.get(dst, zero), value if len(value) == 1 else Vec(value[i] for i in channels), channels)
    return regs[0, 0]


def execute_ps1_glsl(program, text, projection, seed):
    # Interpret the straight-line GLSL emitted for the shipped PS1 programs.
    # Fog/alpha epilogue is separate from the D3D arithmetic result.
    env = {
        "dot": dot, "clamp": clamp,
        "mix": lambda a, b, f: (1 - f) * a + f * b,
        "texture2D": sample, "textureCube": sample, "texture3D": sample,
        "texture2DProj": lambda s, a: sample(s, (a[0] / a[-1], a[1] / a[-1])),
        "pkr_project_coord": lambda a, i: projected(a, projection.get(int(i), 0)),
        "vec2": lambda *a: vec(2, *a), "vec3": lambda *a: vec(3, *a),
        "vec4": lambda *a: vec(4, *a),
    }
    env.update({f"io_5_{i}": vertex_io(i, seed) for i in range(8)})
    env.update({f"io_10_{i}": vertex_io(i + 8, seed) for i in range(2)})
    env.update({f"ps_s{i}": i for i in range(8)})
    env.update({f"ps_s{i}_texbem": vertex_io(i + 3, seed) for i in range(8)})
    env.update({f"ps_s{i}_texbeml": Vec([0.4, 0.3, 0, 0]) for i in range(8)})
    env.update({f"ps_c{i}": clamp(constant(i, seed), -1, 1) for i in range(8)})

    def evaluate(expr, extra=None):
        return eval(expr, {"__builtins__": {}}, env | (extra or {}))

    reflect = re.search(r"TEXM3X3SPEC_reflection[^\n]*\n\{\s*return (.*);", text)
    if reflect:
        env["TEXM3X3SPEC_reflection"] = lambda n, e: evaluate(reflect[1], {"normal": n, "eyeray": e})
    for register_name, expr in re.findall(r"^const vec4 (ps_c\d+) = (.*);", text, re.M):
        env[register_name] = evaluate(expr)
    for alias, varying in re.findall(r"^#define (ps_[vt]\d+) (io_\d+_\d+)$", text, re.M):
        env[alias] = env[varying]
    main = text.split("void main()", 1)[1]
    for name, mask, expr in re.findall(r"^\s*(ps_\w+)(?:\.([xyzw]+))? = (.*);$", main, re.M):
        v = evaluate(expr)
        if not isinstance(v, Vec):
            v = Vec([v])
        assert len(v) == (len(mask) if mask else 4), (program.uses, name, expr)
        old = env.get(name, Vec([0] * 4))
        env[name] = mask_write(old, v, ["xyzw".index(c) for c in mask or "xyzw"])
    return env["ps_oC0"]


def test_ps1_programs_against_d3d_reference(stock):
    for p, t in stock:
        if not p.pixel or p.code[1] != 1:
            continue
        for seed in range(3):
            projection = {0: 4} if p.uses[0] == "proj.pso" else {}
            if seed and p.version == "ps_1_1" and p.uses[0] in ("fog.pso", "compose2.pso"):
                projection = {0: seed + 2, 1: 4}
            expected = interpret_d3d_sm1(p, projection, seed)
            actual = execute_ps1_glsl(p, t["glsl"], projection, seed)
            assert actual == pytest.approx(tuple(expected), abs=1e-7), (p.uses, seed, projection)
def dst(kind, index, mask=15):
    return 0x80000000 | ((kind & 7) << 28) | ((kind & 24) << 8) | (mask << 16) | index


def src(kind, index, swizzle=0xE4):
    return dst(kind, index, 0) | (swizzle << 16)


def synthetic(version, *words):
    return Program(struct.pack(f"<{len(words) + 2}I", version, *words, 0xFFFF), [f"fixture {version:#x}"])


def test_shader_instruction_edges(tmp_path):
    vs1 = synthetic(
        0xFFFE0101,
        81, dst(2, 4), 0x3F800000, 0x40000000, 0x40400000, 0x40800000,  # def c4, 1, 2, 3, 4
        31, 0x80000000, dst(1, 0),  # dcl_position v0
        1, dst(4, 0), src(1, 0),  # mov oPos, v0
        1, dst(3, 0, 1), src(1, 0, 0),  # mov a0.x, v0.x
        1, dst(6, 0), src(2, 4) | 0x2000,  # mov oT0, c[a0.x + 4]
        78, dst(0, 0), src(1, 0, 0),  # expp r0, v0.x
        1, dst(5, 0), src(0, 0),  # mov oD0, r0
        6, dst(0, 1, 1), src(1, 0, 0),  # rcp r1.x, v0.x
        7, dst(0, 1, 2), src(1, 0, 0),  # rsq r1.y, v0.x
        79, dst(0, 1, 4), src(1, 0, 0),  # logp r1.z, v0.x
        1, dst(6, 1), src(0, 1),
        1, dst(4, 1, 1), src(1, 0, 0),  # mov oFog, v0.x
        1, dst(4, 2, 1), src(1, 0, 0),  # mov oPts, v0.x
    )
    ps2 = synthetic(
        0xFFFF0200,
        0x0200001F, 0x80000000, dst(3, 0),  # dcl t0
        0x0200001F, 0xA0000000, dst(10, 0),  # dcl_volume s0
        0x03010042, dst(0, 0), src(3, 0), src(10, 0),  # texldp r0, t0, s0
        0x02000001, dst(8, 0), src(0, 0),  # mov oC0, r0
    )
    ps1 = synthetic(0xFFFF0101, 66, dst(3, 0), 68, dst(3, 1), src(3, 0),
                    1, dst(0, 0), src(3, 1))
    cnd = synthetic(0xFFFF0101, 66, dst(3, 0), 1, dst(0, 0), src(3, 0),
                    80, dst(0, 0), src(0, 0, 0xFF), src(3, 0), src(1, 0))
    ps2_mask = synthetic(
        0xFFFF0200, 0x0200001F, 0x80000000, dst(3, 0),
        0x02000024, dst(0, 0, 8), src(3, 0),  # nrm r0.w, t0
        0x02000001, dst(8, 0), src(0, 0, 0xFF),
    )
    cmp_alias = synthetic(
        0xFFFF0200, 0x0200001F, 0x80000000, dst(3, 0),
        0x02000001, dst(0, 0), src(3, 0),
        0x04000058, dst(0, 0), src(0, 0, 0xE1), src(2, 0), src(2, 1),  # cmp r0, r0.yxzw, c0, c1
        0x02000001, dst(8, 0), src(0, 0),
    )
    batch = [vs1, ps2, ps1, cnd, ps2_mask, cmp_alias]
    translations = translate_batch(tmp_path, batch)
    vs_text, volume, bump, conditional, normalization, compare = translations
    body = vs_text["glsl"]
    # PKR_RENDERFIX1: retain VS1 floor rounding through the precise float temporary.
    assert "PKR_PRECISE float pkr_address = floor(vs_v0.x); vs_a0.x = int(pkr_address);" in body
    assert "if (index == 4) return vs_c4;" in body
    assert "index >= 0 && index < 256 ? vs_uniforms_vec4[index] : vec4(0.0)" in body
    assert "vs_oT0 = pkr_vs_constant(" in body
    assert "vec4(exp2(floor(x)), fract(x), exp2(x), 1.0)" in body
    assert "vs_r0 = pkr_expp(" in body
    assert "(vs_v0.x == 0.0) ? FLT_MAX : 1.0 / vs_v0.x" in body
    assert "(vs_v0.x == 0.0) ? FLT_MAX : inversesqrt(abs(vs_v0.x))" in body
    assert "x == 0.0 ? -3.402823466e+38 : log2(abs(x))" in body
    assert "gl_PointSize" in body and vs_text["writes_fog"]
    assert dict(volume["samplers"]) == {0: 2}
    assert "texture3DProj(ps_s0," in volume["glsl"]
    assert execute_ps1_glsl(ps1, bump["glsl"], {}, 1) == pytest.approx(tuple(interpret_d3d_sm1(ps1, {}, 1)))
    assert "((ps_r0.w > 0.5) ?" in conditional["glsl"]
    assert "ps_r0.w = (pkr_nrm(ps_t0)).w;" in normalization["glsl"]
    assert "pkr_before_compare.y >= 0.0" in compare["glsl"]
    assert "pkr_before_compare.x >= 0.0" in compare["glsl"]
    if validator := glslang():
        compile_glsl(zip(batch, translations, strict=True), tmp_path, validator)
def test_ps1_draw_sampler_variants(tmp_path):
    from build_shaders import CLANG_CL, host_environment

    host = build_tool().parent
    env, linker = host_environment()
    source = tmp_path / "variants.c"
    source.write_text(r"""
#include "pkr_translate.h"
#include <stdio.h>
#include <string.h>
int main(void)
{
    static const uint32_t ps[] = {
        0xffff0101, 0x00000042, 0xb00f0000, /* tex t0 */
        0x00000001, 0x800f0000, 0xb0e40000, /* mov r0, t0 */
        0xffff
    };
    static const char *names[] = {"sampler2D", "samplerCube", "sampler3D"};
    for (uint32_t target = 1; target <= 3; ++target) {
        pkr_translation t;
        char error[256];
        if (!pkr_translate_sampler_variant((const uint8_t *)ps, sizeof ps, target,
                                           &t, error, sizeof error)) {
            fprintf(stderr, "%s\n", error);
            return 1;
        }
        int ok = t.sampler_count == 1 && t.samplers[0][0] == 0 &&
                 t.samplers[0][1] == target - 1 &&
                 strstr(t.glsl, names[target - 1]) != NULL &&
                 strstr(t.glsl, "ps_t0 = pkr_project_coord(io_5_0, 0);") != NULL;
        pkr_translation_free(&t);
        if (!ok) return 2;
    }
    return 0;
}
""", encoding="utf-8")
    obj = tmp_path / "variants.obj"
    tool = tmp_path / "variants.exe"
    subprocess.run([CLANG_CL, "/nologo", "/c", "/I" + str(ROOT / "android/render"),
                    str(source), "/Fo" + str(obj)], env=env, check=True)
    objects = [p for p in sorted(host.glob("*.obj")) if p.name != "pk_shaderc.obj"]
    subprocess.run([linker, "/nologo", str(obj), *objects, "/OUT:" + str(tool)], env=env, check=True)
    subprocess.run([tool], check=True)
def vs_input(index, seed):
    return vertex_io(index, seed) * 0.8


def vertex_inputs(program, seed):
    values = {i: vs_input(i, seed) for i in range(16)}
    if program.code[1] >= 2:
        for op, _, args in instructions(program):
            if op == 31 and args[0] & 31 == 2 and register(args[1])[0] == 1:
                # Effects multiply packed normalized palette indices by 3*255.
                i = register(args[1])[1]
                values[i] = Vec([values[i][0], 1 / 255, (2 + seed) / 255, 0])
    return values


def vs_constant(index, seed):
    return vertex_io(index, seed) * 0.2


def lit(v):
    return Vec((1.0, max(v[0], 0.0), max(v[1], 0.0) ** min(max(v[3], -127.9961), 127.9961)
                if v[0] > 0 and v[1] > 0 else 0.0, 1.0))


VERTEX_OUTPUT = {(4, 0): "vs_oPos", (4, 1): "vs_oFog", (4, 2): "vs_oPts"} | {
    (kind, i): f"vs_o{prefix}{i}" for kind, prefix, count in ((5, "D", 2), (6, "T", 8))
    for i in range(count)
}
FLOAT_MAX = struct.unpack("<f", bytes.fromhex("ffff7f7f"))[0]


def vertex_outputs(program):
    if program.code[1] < 3:
        return VERTEX_OUTPUT
    return {(6, register(args[1])[1]): f"vs_o{register(args[1])[1]}"
            for op, _, args in instructions(program) if op == 31 and register(args[1])[0] == 6}


def vertex_instructions(program):
    ops = list(instructions(program))
    counts = {register(args[0]): args[1] for op, _, args in ops if op == 48}
    i = 0
    while i < len(ops):
        op, _, args = ops[i]
        if op == 38:
            end = next(j for j in range(i + 1, len(ops)) if ops[j][0] == 39)
            yield from ops[i + 1:end] * counts[register(args[0])]
            i = end + 1
        else:
            yield ops[i]
            i += 1


def interpret_d3d_vertex(program, seed):
    zeros = Vec([0.0] * 4)
    state = {(1, i): v for i, v in vertex_inputs(program, seed).items()}
    state.update({(2, i): vs_constant(i, seed) for i in range(256)})
    writes = defaultdict(set)

    def fetch(arg, address, offset=0):
        kind, index = register(arg)
        if arg & 0x2000:
            index += int(state[3, 0][address])
        raw = state.get((kind, index + offset), zeros)
        v = Vec(raw[arg >> (16 + component * 2) & 3] for component in range(4))
        return -v if arg >> 24 & 15 == 1 else v

    outputs = vertex_outputs(program)
    for op, _, args in vertex_instructions(program):
        if op in (31, 48):
            continue
        target = register(args[0])
        if op == 81:
            state[target] = Vec(struct.unpack("<4f", struct.pack("<4I", *args[1:])))
            continue
        j = 1
        sources = []
        while j < len(args):
            arg = args[j]
            j += 1
            address = 0
            if program.code[1] >= 2 and arg & 0x2000:
                address = (args[j] >> 16) & 3
                j += 1
            sources.append((arg, address))
        src = [fetch(*source) for source in sources]
        x = src[0][0]
        if op in (20, 21, 22, 23, 24):
            width = 4 if op == 20 or op == 21 else 3
            height = {20: 4, 21: 3, 22: 4, 23: 3, 24: 2}[op]
            value = Vec(dot(src[0][:width], fetch(*sources[1], row)[:width]) for row in range(height))
        else:
            value = {
                1: lambda: src[0], 2: lambda: src[0] + src[1],
                4: lambda: src[0] * src[1] + src[2], 5: lambda: src[0] * src[1],
                6: lambda: Vec([1 / x if x != 0 else FLOAT_MAX]),
                7: lambda: Vec([1 / math.sqrt(abs(x)) if x != 0 else FLOAT_MAX]),
                8: lambda: Vec([dot(src[0].xyz, src[1].xyz)]),
                9: lambda: Vec([dot(src[0], src[1])]),
                10: lambda: src[0].op(src[1], min), 11: lambda: src[0].op(src[1], max),
                13: lambda: src[0].op(src[1], lambda a, b: float(a >= b)),
                16: lambda: lit(src[0]),
                18: lambda: src[0] * src[1] + (1 - src[0]) * src[2],
                19: lambda: src[0].op(0, lambda a, _: a - math.floor(a)),
                37: lambda: Vec([math.cos(x), math.sin(x)]),
                46: lambda: Vec(math.copysign(math.floor(abs(a) + 0.5), a) for a in src[0]),
                78: lambda: Vec([2.0 ** math.floor(x), x - math.floor(x), 2.0 ** x, 1.0]),
                79: lambda: Vec([math.log2(abs(x)) if x else -FLOAT_MAX]),
            }[op]()
        if target == (3, 0) and op == 1:
            value = Vec([math.floor(value[0])])
        channels = [i for i in range(4) if args[0] >> (16 + i) & 1]
        if target in outputs:
            writes[target].update(channels)
        # Some VS1 instructions, including FRC and EXPP, define selected lanes.
        state[target] = mask_write(state.get(target, zeros),
                                   value if len(value) == 1 else Vec(value[i] for i in channels), channels)
    return {
        outputs[target]: {i: (min(1, max(0, state[target][i])) if target[0] == 5 else state[target][i])
                                for i in channels}
        for target, channels in writes.items()
    }


def execute_vertex_glsl(program, text, meta, seed):
    def componentwise(f):
        return lambda v: Vec(f(x) for x in v)

    zeros = Vec([0.0] * 4)
    scratch = [zeros] * meta["f_total"]
    for dst, reg, count in meta["fmap"]:
        scratch[dst:dst + count] = [vs_constant(reg + i, seed) for i in range(count)]
    env = {
        # PKR_RENDERFIX1: execute the ordered helpers with the same D3D reference semantics.
        "dot": dot, "pkr_dot": dot, "clamp": clamp, "LIT": lit, "FLT_MAX": FLOAT_MAX,
        "vec2": lambda *a: vec(2, *a), "vec3": lambda *a: vec(3, *a),
        "vec4": lambda *a: vec(4, *a), "int": lambda x: int(x[0]),
        "ivec2": lambda *a: vec(2, *a).op(0, lambda a, _: int(a)),
        "ivec3": lambda *a: vec(3, *a).op(0, lambda a, _: int(a)),
        "ivec4": lambda *a: vec(4, *a).op(0, lambda a, _: int(a)),
        "cos": componentwise(math.cos), "sin": componentwise(math.sin),
        "floor": componentwise(math.floor), "sign": componentwise(lambda x: (x > 0) - (x < 0)),
        "mix": lambda a, b, x: a + (b - a) * x,
        "pkr_mix": lambda a, b, x: a * (1 - x) + b * x,
        "float": lambda x: float(x),
        "fract": componentwise(lambda x: x - math.floor(x)), "abs": componentwise(abs),
        "inversesqrt": componentwise(lambda x: 1.0 / math.sqrt(x)),
        "min": lambda a, b: a.op(b, min), "max": lambda a, b: a.op(b, max),
        "greaterThanEqual": lambda a, b: a.op(b, lambda x, y: float(x >= y)),
        "pkr_expp": lambda a: Vec((math.exp2(math.floor(a[0])), a[0] % 1.0, math.exp2(a[0]), 1.0)),
        "vs_uniforms_vec4": scratch,
    }
    env.update({f"vs_v{i}": v for i, v in vertex_inputs(program, seed).items()})

    def evaluate(expr):
        expr = re.sub(r"\(\((.*?) == 0\.0\) \? FLT_MAX : (.*)\)$", r"(FLT_MAX if (\1)[0] == 0 else \2)", expr)
        expr = re.sub(r"float\(([^()]+) (>=|<) ([^()]+)\)", r"float((\1)[0] \2 (\3)[0])", expr)
        expr = re.sub(r"(vs_a0\.[xyzw])", r"(\1)[0]", expr)
        return eval(expr, {"__builtins__": {}}, env)

    for name, expr in re.findall(r"^const (?:vec4|ivec4) (vs_[ci]\d+) = (.*);", text, re.M):
        env[name] = evaluate(expr)
    for name, elements in re.findall(r"^const vec4 (vs_const_array_\w+)\[\d+\] = vec4\[\d+\]\((.*)\);", text, re.M):
        env[name] = [evaluate(e) for e in re.findall(r"vec4\([^)]*\)", elements)]

    def guarded(index):
        return env.get(f"vs_c{index}", scratch[index] if 0 <= index < 256 else zeros)
    env["pkr_vs_constant"] = guarded
    for alias, expr in re.findall(r"^#define ((?:vs_c|ARRAYBASE_)\d+) (.*)$", text, re.M):
        env[alias] = evaluate(expr)

    main = text.split("void main()", 1)[1]
    # PKR_RENDERFIX1: inline only the scoped MOVA temporary for this interpreter.
    main = re.sub(r"\{ PKR_PRECISE (?:float|vec[234]) pkr_address = (.*?); (vs_a0\.[xyzw]+) = (int|ivec[234])\(pkr_address\); \}",
                  r"\2 = \3(\1);", main)
    main = re.sub(r"for \(int rep\d+ = 0; rep\d+ < (vs_i\d+\.x); rep\d+\+\+\) \{(.*?)^\s*\}",
                  lambda m: m[2] * evaluate(m[1])[0], main, flags=re.M | re.S)
    scalars = {"vs_oFog", "vs_oPts"} | set(re.findall(r"^#define (vs_o\d+) io_11_0\.x$", text, re.M))
    for name, mask, expr in re.findall(r"^\s*(vs_\w+)(?:\.([xyzw]+))? = (.*);$", main, re.M):
        if expr.startswith("pkr_decode("):
            continue
        v = evaluate(expr)
        if not isinstance(v, Vec):
            v = Vec([v])
        assert len(v) == (len(mask) if mask else 1 if name in scalars else 4), (name, expr)
        env[name] = mask_write(env.get(name, zeros), v, ["xyzw".index(c) for c in mask or "xyzw"])
    return env


def test_vertex_programs_against_d3d_reference(stock):
    for p, translated in stock:
        if p.pixel:
            continue
        for seed in range(2):
            wanted = interpret_d3d_vertex(p, seed)
            actual = execute_vertex_glsl(p, translated["glsl"], translated, seed)
            for name, lanes in wanted.items():
                for component, value in lanes.items():
                    assert actual[name][component] == pytest.approx(value, abs=1e-6), (p.uses, name, component, seed)
def ps_constant(index, seed):
    return vertex_io(index, seed) * 0.8


def ps_boolean(index, seed):
    return bool(seed >> (index % 4) & 1)


def interpret_d3d_ps23(program, seed):
    regs = {(2, i): ps_constant(i, seed) for i in range(224)}
    regs.update({(3, i): vertex_io(i, seed) for i in range(8)})
    regs.update({(1, i): vertex_io(i + 8, seed) for i in range(2)})
    sampler_types = ref_samplers(program)
    zeros = Vec([0.0] * 4)
    active = [True]

    def fetch(arg):
        raw = regs.get(register(arg), zeros)
        value = Vec(raw[(arg >> (16 + lane * 2)) & 3] for lane in range(4))
        return -value if (arg >> 24) & 15 == 1 else value

    for op, token, args in instructions(program):
        if op == 40:
            active.append(active[-1] and ps_boolean(register(args[0])[1], seed))
            continue
        if op == 42:
            active[-1] = active[-2] and not active[-1]
            continue
        if op == 43:
            active.pop()
            continue
        if not active[-1]:
            continue
        if op == 31:
            kind, idx = register(args[1])
            if kind == 1 and program.code[1] == 3:
                usage, index = args[0] & 31, args[0] >> 16 & 15
                assert usage in (5, 10, 11), program.uses
                regs[kind, idx] = Vec([0.37, 1.0, 1.0, 1.0]) if usage == 11 else vertex_io(index + (8 if usage == 10 else 0), seed)
            continue
        target = register(args[0])
        if op == 81:
            regs[target] = Vec(struct.unpack("<4f", struct.pack("<4I", *args[1:])))
            continue
        s = [fetch(a) for a in args[1:]]
        x = s[0][0]
        if op == 66:
            stage = register(args[2])[1]
            uv = s[0]
            controls = (token >> 16) & 255
            assert controls in (0, 1)
            if controls == 1:
                uv = uv / uv[3]
            colors = sample(stage, uv[:2 + (sampler_types[stage] != 0)])
            value = Vec(colors[args[2] >> (16 + lane * 2) & 3] for lane in range(4))
        else:
            value = {
                1: lambda: s[0], 2: lambda: s[0] + s[1], 4: lambda: s[0] * s[1] + s[2],
                5: lambda: s[0] * s[1], 6: lambda: Vec([1.0 / x if x else FLOAT_MAX]),
                7: lambda: Vec([1.0 / math.sqrt(abs(x)) if x else FLOAT_MAX]),
                8: lambda: Vec([dot(s[0].xyz, s[1].xyz)]),
                11: lambda: s[0].op(s[1], max), 18: lambda: s[0] * s[1] + (1 - s[0]) * s[2],
                32: lambda: Vec([abs(x) ** s[1][0]]),
                36: lambda: s[0] * (1.0 / math.sqrt(dot(s[0].xyz, s[0].xyz)) if any(s[0].xyz) else FLOAT_MAX),
                88: lambda: Vec(b if a >= 0 else c for a, b, c in zip(*s, strict=True)),
            }[op]()
        if args[0] & (1 << 20):
            value = clamp(value, 0, 1)
        channels = [i for i in range(4) if args[0] >> (16 + i) & 1]
        regs[target] = mask_write(regs.get(target, zeros),
                                  value if len(value) == 1 else Vec(value[i] for i in channels), channels)
    return regs[8, 0]


def execute_ps23_glsl(body, meta, seed):
    uniforms = [None] * meta["f_total"]
    for dst, index, count in meta["fmap"]:
        uniforms[dst:dst + count] = [ps_constant(index + i, seed) for i in range(count)]
    bools = [None] * meta["b_total"]
    for dst, index, count in meta["bmap"]:
        bools[dst:dst + count] = [ps_boolean(index + i, seed) for i in range(count)]
    env = {
        "ps_uniforms_vec4": uniforms, "ps_uniforms_bool": bools,
        "dot": dot, "clamp": clamp, "FLT_MAX": FLOAT_MAX,
        "vec2": lambda *a: vec(2, *a), "vec3": lambda *a: vec(3, *a), "vec4": lambda *a: vec(4, *a),
        "abs": lambda a: Vec(abs(x) for x in a), "max": lambda a, b: a.op(b, max),
        "mix": lambda a, b, x: a + (b - a) * x,
        "pow": lambda a, b: a.op(b, math.pow),
        "inversesqrt": lambda a: Vec(1.0 / math.sqrt(x) for x in a),
        "pkr_nrm": lambda a: a * (1.0 / math.sqrt(dot(a.xyz, a.xyz)) if any(a.xyz) else FLOAT_MAX),
        "texture2D": sample, "textureCube": sample, "texture3D": sample,
        "texture2DProj": lambda s, a: sample(s, (a[0] / a[3], a[1] / a[3])),
        "texture3DProj": lambda s, a: sample(s, tuple(v / a[3] for v in a[:3])),
    }
    env.update({f"io_5_{i}": vertex_io(i, seed) for i in range(8)})
    env.update({f"io_10_{i}": vertex_io(i + 8, seed) for i in range(2)})
    env.update({f"ps_s{i}": i for i in range(16)})
    env["io_11_0"] = Vec([0.37, 1.0, 1.0, 1.0])

    def evaluate(expr):
        expr = re.sub(r"\(\((.*?) (==|>=) 0\.0\) \? (.*?) : (.*)\)$", r"(\3 if (\1)[0] \2 0 else \4)", expr)
        return eval(expr, {"__builtins__": {}}, env)

    for name, expr in re.findall(r"^#define (ps_[cvbt]\d+) (.*)$", body, re.M):
        env[name] = evaluate(expr)
    for name, expr in re.findall(r"^const vec4 (ps_c\d+) = (.*);", body, re.M):
        env[name] = evaluate(expr)
    active = [True]
    for line in body.split("void main()", 1)[1].splitlines():
        line = line.strip()
        if match := re.fullmatch(r"if \((ps_b\d+)\) \{", line):
            active.append(active[-1] and env[match[1]])
        elif line == "} else {":
            active[-1] = active[-2] and not active[-1]
        elif line == "}" and len(active) > 1:
            active.pop()
        elif active[-1] and (match := re.fullmatch(r"(ps_\w+)(?:\.([xyzw]+))? = (.*);", line)):
            name, mask, expr = match.groups()
            value = evaluate(expr)
            if not isinstance(value, Vec):
                value = Vec([value])
            channels = ["xyzw".index(c) for c in mask or "xyzw"]
            assert len(channels) == len(value), (line, value)
            env[name] = mask_write(env.get(name, Vec([0.0] * 4)), value, channels)
    return env["ps_oC0"]


def test_ps23_programs_against_d3d_reference(stock):
    for p, translated in stock:
        if not p.pixel or p.code[1] == 1:
            continue
        for seed in (0, 5, 15):
            expected = interpret_d3d_ps23(p, seed)
            actual = execute_ps23_glsl(translated["glsl"], translated, seed)
            assert actual == pytest.approx(tuple(expected), abs=1e-7), (p.uses, seed)
