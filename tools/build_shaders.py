"""Native shader library of the Painkiller renderer (build/shaders/pkr_shaderlib.bin).

The game ships Direct3D 9 bytecode (Data/Shaders.pak: .vso/.pso files and the
shaders inside the .fxo effects). This build step translates every blob once,
on the PC: tools/shaderlib/pk_shaderc.c (MojoShader) writes GLSL, glslc of the
pinned NDK compiles the Vulkan variant to SPIR-V, and the result goes into the
library file: GLSL ES text for OpenGL ES, SPIR-V words for Vulkan, the
facts the renderer needs per shader (inputs, samplers, constant packing), the
effects' parameters, techniques and passes for the native effect runtime
(pkr_effect.c), the fixed-function shaders (android/render/shaders/ff.*) and
the present, FSR1 and hit blur shaders. tools/build_apk.py packs the file into the APK
(assets/shaders/pkr_shaderlib.bin) and the renderer loads it from there; the
game never translates a shader at run time.

Inputs: original/data/Shaders.pak (copy it from a game folder with
--import GAME_DIR), pinned by SHA-256 in config/inputs.json; the port's
shader sources; android/render/pkr_spec.h (variant constants).
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from dependencies import prepare_all

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
NDK = SDK / "ndk/27.2.12479018"
GLSLC = NDK / "shader-tools/windows-x86_64/glslc.exe"
CLANG_CL = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang-cl.exe"
PAK = ROOT / "original/data/Shaders.pak"
WORK = ROOT / "build/shaders"
SHADERS = ROOT / "android/render/shaders"
SPEC_H = ROOT / "android/render/pkr_spec.h"
FSR_INC = ROOT / "android/host/fsr1_programs.inc"
MOJO = ROOT / "build/dependencies/mojoshader"
MOJO_SOURCES = [
    "mojoshader.c", "mojoshader_common.c", "mojoshader_assembler.c", "mojoshader_preprocessor.c",
    "mojoshader_lexer.c", "profiles/mojoshader_profile_common.c", "profiles/mojoshader_profile_glsl.c",
    "profiles/mojoshader_profile_d3d.c", "profiles/mojoshader_profile_bytecode.c", "mojoshader_effects.c",
]
MOJO_DEFINES = [
    "MOJOSHADER_EFFECT_SUPPORT", "MOJOSHADER_FLIP_RENDERTARGET", "MOJOSHADER_DEPTH_CLIPPING",
    "SUPPORT_PROFILE_HLSL=0", "SUPPORT_PROFILE_ARB1=0", "SUPPORT_PROFILE_ARB1_NV=0", "SUPPORT_PROFILE_METAL=0",
    "SUPPORT_PROFILE_SPIRV=0", "SUPPORT_PROFILE_GLSPIRV=0", "SUPPORT_PROFILE_GLSL120=0", "_CRT_SECURE_NO_WARNINGS",
]
FORMAT = 5   # bump when the layout of the library file changes (pkr_shaderlib.c checks it)
MAGIC = b"PKSHLIB\0"
# Records of the library file, little-endian and packed; pkr_shaderlib.c reads the same fields.
SHADER_RECORD = "<QIBBBBIIIB16s16sHHIBBBHHHHHHHB8s8HI"
BUILTIN_RECORD = "<IIII"
ANNO_RECORD = "<II"
PARAM_RECORD = "<IBBBBHIIHH"
CONST_RECORD = "<HBBHH"
PASS_RECORD = "<IhhIIHHHHHH"
TECH_RECORD = "<IHHHH"
EFFECT_RECORD = "<QIIHHHH"


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def fnv64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


# ------------------------------------------------------------------ inputs
def pinned_pak_sha():
    inputs = json.loads((ROOT / "config/inputs.json").read_text(encoding="utf-8"))
    for entry in inputs.get("data", []):
        if entry["file"] == "Data/Shaders.pak":
            return entry["sha256"]
    raise SystemExit("config/inputs.json pins no Data/Shaders.pak")


def import_pak(game_dir):
    source = Path(game_dir) / "Data/Shaders.pak"
    data = source.read_bytes()
    if sha256(data) != pinned_pak_sha():
        raise SystemExit(f"{source}: SHA-256 {sha256(data)} is not the pinned Shaders.pak")
    PAK.parent.mkdir(parents=True, exist_ok=True)
    PAK.write_bytes(data)
    print(f"imported Shaders.pak ({len(data)} bytes)")


def read_pak(path):
    """GPack::OpenPack: flag, directory offset; names XOR-ed; zlib entries."""
    data = path.read_bytes()
    compressed = data[0] != 0
    (diroff,) = struct.unpack_from("<I", data, 1)
    (count,) = struct.unpack_from("<I", data, diroff)
    pos = diroff + 4
    files = {}
    for i in range(count):
        (n,) = struct.unpack_from("<I", data, pos)
        pos += 4
        name = bytearray(data[pos:pos + n])
        pos += n
        for j in range(n):
            name[j] ^= (i + (n % 5) + 2 * (j + n)) & 0xFF
        off, usize, csize = struct.unpack_from("<III", data, pos)
        pos += 12
        name = name.decode("latin-1").replace("\\", "/")
        if name.endswith("/") or usize == 0:
            continue
        blob = data[off:off + (csize if compressed else usize)]
        if compressed:
            blob = zlib.decompressobj().decompress(blob)
        files[name] = blob
    return files


# ------------------------------------------------------- bytecode walker
# Operand counts from MojoShader's instruction table (SM1 has no length field);
# the same walker as pkr_bytecode_size, so build and run time hash the same bytes.
SM1_OPERANDS = [
    0, 2, 3, 3, 4, 3, 2, 2, 3, 3, 3, 3, 3, 3, 2, 2,
    2, 3, 4, 2, 3, 3, 3, 3, 3, 1, 2, 2, 0, 0, 1, 2,
    3, 3, 4, 2, 2, 4, 1, 0, 1, 2, 0, 0, 0, 2, 2, 2,
    5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, -1, 3, 2, 2, 2,
    4, 5, 2, 2, 2, 2, 2, 1, 4, 3, 4, 2, 2, 5, 3, 3,
    1,
]


def bytecode_size(data, start=0):
    if len(data) < start + 8:
        return 0
    (version,) = struct.unpack_from("<I", data, start)
    kind, major, minor = version >> 16, (version >> 8) & 255, version & 255
    if kind not in (0xFFFF, 0xFFFE) or not 1 <= major <= 3 or (major == 1 and minor > 4):
        return 0
    words = (len(data) - start) // 4
    offset = 1
    while offset < words:
        (token,) = struct.unpack_from("<I", data, start + 4 * offset)
        if token == 0x0000FFFF:
            return 4 * (offset + 1)
        if token & 0x80000000:
            return 0
        opcode = token & 0xFFFF
        if opcode == 0xFFFE:
            operands = (token >> 16) & 0x7FFF
        elif token == 0x0000FFFD:
            if kind != 0xFFFF or major != 1 or minor != 4:
                return 0
            operands = 0
        else:
            if opcode >= len(SM1_OPERANDS) or SM1_OPERANDS[opcode] < 0:
                return 0
            minimum = SM1_OPERANDS[opcode]
            if major == 1:
                if token & 0x1F000000:
                    return 0
                operands = 2 if (opcode in (64, 66) and kind == 0xFFFF and minor == 4) else minimum
            else:
                if opcode == 64:
                    minimum = 2
                if opcode == 66:
                    minimum = 3
                if opcode == 37 and major >= 3:
                    minimum = 2
                if token & 0x10000000:
                    if major < 3:
                        return 0
                    minimum += 1
                operands = (token >> 24) & 15
                if operands < minimum:
                    return 0
        offset += 1 + operands
    return 0


# ---------------------------------------------------------------- fx_2_0
def parse_effect(data):
    """Parameters, techniques, passes and shader objects of an fx_2_0 effect
    (the layout MojoShader's mojoshader_effects.c reads)."""
    u32 = lambda off: struct.unpack_from("<I", data, off)[0]
    if u32(0) != 0xFEFF0901:
        raise ValueError("not an fx_2_0 effect")
    base = 8
    ptr = base + u32(4)

    def take():
        nonlocal ptr
        value = u32(ptr)
        ptr += 4
        return value

    def string(offset):
        n = u32(base + offset)
        return data[base + offset + 4:base + offset + 4 + n].split(b"\0")[0].decode("latin-1") if n else None

    def value(typeoffset, valoffset):
        t = base + typeoffset
        ptype, pclass, name, semantic, elements = struct.unpack_from("<5I", data, t)
        v = {"type": ptype, "class": pclass, "name": string(name), "semantic": string(semantic),
             "elements": elements, "rows": 0, "columns": 0}
        if pclass <= 3:                      # scalar, vector, matrix rows/columns
            columns, rows = struct.unpack_from("<2I", data, t + 20)
            v["columns"], v["rows"] = columns, rows
            count = rows * columns * max(1, elements)
            v["values"] = list(struct.unpack_from(f"<{count}I", data, base + valoffset))
        elif pclass == 4:                    # object: strings, textures, samplers, shaders
            if 10 <= ptype <= 14:            # samplers carry states
                v["objects"] = []
            else:
                v["objects"] = list(struct.unpack_from(f"<{max(1, elements)}I", data, base + valoffset))
        else:
            raise ValueError("struct parameters are not used by Painkiller's effects")
        return v

    def annotations(count):
        return [value(take(), take()) for _ in range(count)]

    numparams, numtechniques, _, numobjects = take(), take(), take(), take()
    params = []
    for _ in range(numparams):
        typeoffset, valoffset, _flags, numannos = take(), take(), take(), take()
        annos = annotations(numannos)
        p = value(typeoffset, valoffset)
        p["annotations"] = annos
        params.append(p)
    techniques = []
    for _ in range(numtechniques):
        nameoffset, numannos, numpasses = take(), take(), take()
        tech = {"name": string(nameoffset), "annotations": annotations(numannos), "passes": []}
        for _ in range(numpasses):
            passname, pannos, numstates = take(), take(), take()
            p = {"name": string(passname), "annotations": annotations(pannos), "states": []}
            for _ in range(numstates):
                stype, _, typeoffset, valoffset = take(), take(), take(), take()
                p["states"].append((stype, value(typeoffset, valoffset)))
            tech["passes"].append(p)
        techniques.append(tech)
    objects = [None] * numobjects            # index -> (offset, length)
    numsmall, numlarge = take(), take()
    for _ in range(numsmall):
        index, length = take(), take()
        objects[index] = (ptr, length)
        ptr += (length + 3) & ~3
    for _ in range(numlarge):
        technique, index, _, state, otype, length = take(), take(), take(), take(), take(), take()
        if otype == 2:
            raise ValueError("standalone preshaders are not used by Painkiller's effects")
        if technique == 0xFFFFFFFF:
            raise ValueError("sampler-state objects are not used by Painkiller's effects")
        obj = techniques[technique]["passes"][index]["states"][state][1]["objects"][0]
        objects[obj] = (ptr, length)
        ptr += (length + 3) & ~3
    return {"params": params, "techniques": techniques, "objects": objects}


def object_string(effect, data, index):
    offset, length = effect["objects"][index]
    return data[offset:offset + length].split(b"\0")[0].decode("latin-1")


# ------------------------------------------------------------ host tool
def host_environment():
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio/Installer/vswhere.exe"
    installation = Path(subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"], text=True).strip())
    msvc = sorted((installation / "VC/Tools/MSVC").iterdir())[-1]
    sdk = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits/10"
    version = sorted((sdk / "Lib").iterdir())[-1].name
    env = os.environ.copy()
    env["PATH"] = str(msvc / "bin/Hostx64/x64") + os.pathsep + env["PATH"]
    env["INCLUDE"] = ";".join(map(str, [msvc / "include", sdk / f"Include/{version}/ucrt",
                                        sdk / f"Include/{version}/shared", sdk / f"Include/{version}/um"]))
    env["LIB"] = ";".join(map(str, [msvc / "lib/x64", sdk / f"Lib/{version}/ucrt/x64", sdk / f"Lib/{version}/um/x64"]))
    return env, msvc / "bin/Hostx64/x64/link.exe"


def build_tool():
    sources = [ROOT / "tools/shaderlib/pk_shaderc.c", ROOT / "android/render/pkr_translate.c"] + [MOJO / name for name in MOJO_SOURCES]
    digest = hashlib.sha256()
    for path in sources + sorted(MOJO.glob("*.h")) + sorted((MOJO / "profiles").glob("*.h")) + [ROOT / "android/runtime/mojoshader_version.h"]:
        digest.update(path.name.encode() + b"\0" + path.read_bytes())
    digest.update(json.dumps(MOJO_DEFINES).encode())
    out = WORK / "host"
    exe = out / "pk_shaderc.exe"
    stamp = out / "pk_shaderc.sha256"
    if exe.is_file() and stamp.is_file() and stamp.read_text() == digest.hexdigest():
        return exe
    out.mkdir(parents=True, exist_ok=True)
    env, linker = host_environment()
    objects = []
    for source in sources:
        obj = out / (source.stem + ".obj")
        cmd = [str(CLANG_CL), "/nologo", "/O2", "/std:c11", "/clang:--target=x86_64-pc-windows-msvc", "/clang:-Wno-int-conversion", "/W0",
               "/I" + str(MOJO), "/I" + str(ROOT / "android/runtime"), "/I" + str(ROOT / "android/render")] + ["/D" + d for d in MOJO_DEFINES] + ["/c", str(source), "/Fo" + str(obj)]
        result = subprocess.run(cmd, env=env, capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"host compile failed: {source.name}\n{result.stdout}{result.stderr}")
        objects.append(str(obj))
    result = subprocess.run([str(linker), "/nologo", *objects, "/OUT:" + str(exe)], env=env, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"host link failed\n{result.stdout}{result.stderr}")
    stamp.write_text(digest.hexdigest())
    return exe


# ------------------------------------------------------------ constants
def spec_lists():
    """X(id, NAME) entries of pkr_spec.h, by list (in, ps, ff_vs, ff_ps)."""
    text = SPEC_H.read_text(encoding="utf-8").replace("\\\n", " ")
    stage = re.search(r"#define PKR_FF_STAGE_SPEC\(X, s, b\)(.*)", text).group(1)
    lists = {}
    for key, macro in (("in", "PKR_SPEC_IN"), ("ps", "PKR_SPEC_PS"), ("ff_vs", "PKR_SPEC_FF_VS"), ("ff_ps", "PKR_SPEC_FF_PS")):
        body = re.search(rf"#define {macro}\(X\)(.*)", text).group(1)
        entries = [(int(n), name) for n, name in re.findall(r"X\((\d+), (\w+)\)", body)]
        for s, b in re.findall(r"PKR_FF_STAGE_SPEC\(X, (\d+), (\d+)\)", body):
            for k, name in re.findall(r"X\(b \+ (\d+), (\w+)##s\)", stage):
                entries.append((int(b) + int(k), name + s))
        lists[key] = entries
    return lists


def vulkan_source(body, lists):
    def declare(match):
        return "".join(f"layout(constant_id = {n}) const int {name} = 0;\n" for n, name in lists[match.group(1)])
    # glslang defines VULKAN (100) when it targets Vulkan.
    return "#version 450\n" + re.sub(r"#pragma pkr_spec (\w+)\n", declare, body)


def gles_source(body):
    return re.sub(r"#pragma pkr_spec \w+\n", "", body)


def fsr_sources():
    """The FSR1 EASU/RCAS shaders as pkr_fsr_source() composed them for Vulkan."""
    text = FSR_INC.read_text(encoding="utf-8")

    def literal(name):
        body = re.search(rf"static const char {name}\[\] =(.*?);\n", text, re.S).group(1)
        parts = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
        return "".join(parts).encode("latin-1").decode("unicode_escape")

    types, filters = literal("fsr1_types_source"), literal("fsr1_filter_source")
    prefix = ("#version 450\n#define A_GPU 1\n#define A_GLSL 1\n"
              "layout(binding = 0) uniform sampler2D image;\n"
              "layout(push_constant) uniform FSR { uvec4 con0; uvec4 con1; uvec4 con2; uvec4 con3; };\n"
              "layout(location = 0) out vec4 color;\n")
    easu = ("AF4 FsrEasuRF(AF2 p){return textureGather(image,p,0);}\n"
            "AF4 FsrEasuGF(AF2 p){return textureGather(image,p,1);}\n"
            "AF4 FsrEasuBF(AF2 p){return textureGather(image,p,2);}\n"
            "void main(){vec3 c;FsrEasuF(c,uvec2(gl_FragCoord.xy),con0,con1,con2,con3);color=vec4(c,1.);}\n")
    rcas = ("AF4 FsrRcasLoadF(ASU2 p){return texelFetch(image,clamp(p,ivec2(0),textureSize(image,0)-1),0);}\n"
            "void FsrRcasInputF(inout AF1 r,inout AF1 g,inout AF1 b){}\n"
            "void main(){vec3 c;FsrRcasF(c.r,c.g,c.b,uvec2(gl_FragCoord.xy),con0);color=vec4(c,1.);}\n")
    # PKR_RENDERFIX1: fullscreen vertices participate in the library contract.
    vertex = ("#version 450\ninvariant gl_Position;\nprecise gl_Position;\n"
              "void main(){vec2 p=vec2(float(gl_VertexIndex&1),float(gl_VertexIndex>>1));gl_Position=vec4(p*2.-1.,0.,1.);}\n")
    return {
        "fsr_vs": ("vert", vertex),
        "fsr_easu": ("frag", prefix + "#define FSR_EASU_F 1\n" + types + filters + easu),
        "fsr_rcas": ("frag", prefix + "#define FSR_RCAS_F 1\n" + types + filters + rcas),
    }


def glslc(stage, source, path):
    path.write_text(source, encoding="utf-8", newline="\n")
    spv = path.with_suffix(path.suffix + ".spv")
    result = subprocess.run([str(GLSLC), f"-fshader-stage={stage}", "--target-env=vulkan1.0", "-o", str(spv), str(path)],
                            capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"glslc failed for {path.name}:\n{result.stdout}{result.stderr}")
    data = spv.read_bytes()
    # PKR_RENDERFIX1: reject an invalid module before packing it into APK assets.
    validation = subprocess.run([str(GLSLC.with_name("spirv-val.exe")), "--target-env", "vulkan1.0", str(spv)],
                                capture_output=True, text=True)
    if validation.returncode:
        raise RuntimeError(f"spirv-val failed for {path.name}:\n{validation.stdout}{validation.stderr}")
    return list(struct.unpack(f"<{len(data) // 4}I", data))


# ---------------------------------------------------------------- build
# ---- Shadows.fxo receivers (WorldMesh::RenderShadows): a cheaper body, the same result.
# fx_shadow_passN adds, for each of N shadow-casting models, falloff(t.z) * map(t.xy) * t.w over the
# whole world mesh, so every pixel of the screen fetched 2N texels (N up to 7, four such passes with
# 24 casters: about 60 ms of the Mali-G76 MC4 per frame on Oriental Castle at the max preset). A
# caster's map covers a small part of the screen. Outside its square the result is known without a
# fetch: the map is a single-level render target cleared to 0xFF000000 and drawn with the viewport
# inset by a texel (AnimatedMeshMatPal::RenderShadowmap), sampled with D3DTADDRESS_CLAMP, so every
# tap there reads its black border (0,0,0,1); the falloff (Special/shadowfalloff.tga, RGB) has alpha 1.
# The term is (0,0,0,t.w) there, as the original computes it (the alpha matters: the pass alpha-tests).
# The square is widened by the footprint of the filter (stage 1 inherits anisotropic filtering), and
# the fetches inside take the derivatives computed outside the branch (textureGrad). The square's margin
# is |d/dx| + |d/dy| of the coordinates per axis (the whole footprint) plus 1/32 (two texels of a
# 64-texel map; the maps are 128): 0.5 + that around the centre.
# Checked on the device 2026-11-25: blend ZERO/INVSRCCOLOR, RGB writes, CLAMP on stages 0-7.
SHADOW_NAME = re.compile(r"Shadows\.fxo:fx_shadow_pass(\d)$")


def shadow_receiver_body(glsl, n):
    at = glsl.find("void main()")
    if at < 0:
        return None
    body = glsl[at:]
    if body.count("texture2D(ps_s0, ") != n or "const vec4 ps_c0 = vec4(0.5, 0.0, 0.0, 0.0);" not in glsl:
        return None
    for k in range(n):
        if f"texture2D(ps_s{k + 1}, ps_t{k}.xy)" not in body:
            return None
    order = []
    for m in re.finditer(r"ps_t(\d)\.wwww", body):
        if int(m.group(1)) not in order:
            order.append(int(m.group(1)))
    if sorted(order) != list(range(n)) or "ps_oC0 = ps_r0;" not in body:
        return None
    lines = ["void main()", "{", "\t// tools/build_shaders.py (shadow receivers): the map's square only, see SHADOW_NAME"]
    for i in order:
        lines += [
            f"\tvec4 pkr_c{i};",
            "\t{",
            f"\t\tvec2 uv = ps_t{i}.xy, fz = vec2(ps_t{i}.z, ps_c0.x);",
            "\t\tvec2 udx = dFdx(uv), udy = dFdy(uv), fdx = dFdx(fz), fdy = dFdy(fz);",
            "\t\tvec2 m = abs(udx) + abs(udy) + 0.53125;",
            f"\t\tpkr_c{i} = vec4(0.0, 0.0, 0.0, 1.0) * ps_t{i}.w;",
            f"\t\tif (ps_t{i}.w == 0.0) pkr_c{i} = vec4(0.0);",
            "\t\telse if (all(lessThanEqual(abs(uv - 0.5), m)))",
            f"\t\t\tpkr_c{i} = (textureGrad(ps_s0, fz, fdx, fdy) * textureGrad(ps_s{i + 1}, uv, udx, udy)) * ps_t{i}.w;",
            "\t}",
        ]
    total = f"pkr_c{order[0]}"
    for i in order[1:]:
        total = f"pkr_c{i} + ({total})"
    lines += [f"\tps_oC0 = {total};", "\tpkr_epilogue();", "}", ""]
    return glsl[:at] + "\n".join(lines)


def optimize_shadow_receivers(shaders):
    done = 0
    for s in shaders:
        m = SHADOW_NAME.search(s.get("name", ""))
        if not (s["pixel"] and m):
            continue
        rewritten = shadow_receiver_body(s["glsl"], int(m.group(1)))
        if rewritten is None:
            print(f"warning: {s['name']}: not the expected shadow receiver, kept as translated", flush=True)
            continue
        s["glsl"] = rewritten
        done += 1
    print(f"shadow receivers rewritten: {done}", flush=True)


def main():
    prepare_all()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--import", dest="game_dir", help="copy Data/Shaders.pak from this game folder first")
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args()
    if args.game_dir:
        import_pak(args.game_dir)
    if not PAK.is_file():
        raise SystemExit(f"{PAK.relative_to(ROOT)} is missing: run tools/build_shaders.py --import <game folder>")
    pak_bytes = PAK.read_bytes()
    pak_sha = sha256(pak_bytes)
    if pak_sha != pinned_pak_sha():
        raise SystemExit(f"{PAK.relative_to(ROOT)}: SHA-256 {pak_sha} is not the pinned one")

    port_sources = sorted(SHADERS.glob("*.vert")) + sorted(SHADERS.glob("*.frag"))
    digest = hashlib.sha256(f"format {FORMAT}\0{pak_sha}\0".encode())
    for path in port_sources + [SPEC_H, FSR_INC, Path(__file__), ROOT / "tools/shaderlib/pk_shaderc.c",
                                 ROOT / "android/render/pkr_translate.c", ROOT / "android/render/pkr_translate.h"]:
        digest.update(path.name.encode() + b"\0" + path.read_bytes())
    out = WORK / "pkr_shaderlib.bin"
    stamp = WORK / "pkr_shaderlib.sha256"
    if not args.force and out.is_file() and stamp.is_file() and stamp.read_text() == digest.hexdigest():
        print("shader library is up to date")
        return
    tool = build_tool()
    lists = spec_lists()
    files = read_pak(PAK)
    blobs = WORK / "blobs"
    if blobs.is_dir():
        shutil.rmtree(blobs)
    blobs.mkdir(parents=True)

    # ---- every bytecode blob, deduplicated by stage and hash
    shaders = []                     # dicts: pixel, data, name
    index_of = {}

    def add_shader(pixel, data, name):
        size = bytecode_size(data)
        if not size:
            raise SystemExit(f"{name}: not Direct3D 9 bytecode")
        code = data[:size]
        key = (pixel, fnv64(code))
        if key not in index_of:
            index_of[key] = len(shaders)
            shaders.append({"pixel": pixel, "code": code, "hash": key[1], "name": name})
        return index_of[key]

    for name in sorted(files):
        lower = name.lower()
        if lower.endswith(".vso") or lower.endswith(".pso"):
            add_shader(lower.endswith(".pso"), files[name], name.split("/")[-1])
    effects = []
    for name in sorted(files):
        if not name.lower().endswith(".fxo"):
            continue
        data = files[name]
        fx = parse_effect(data)
        passes = []
        for t, tech in enumerate(fx["techniques"]):
            for p, ps in enumerate(tech["passes"]):
                entry = {"vs": -1, "ps": -1, "vs_off": 0, "ps_off": 0}
                for stype, v in ps["states"]:
                    if stype not in (146, 147):
                        raise SystemExit(f"{name}: pass {tech['name']}/{ps['name']} sets state {stype}")
                    offset, length = fx["objects"][v["objects"][0]]
                    pixel = stype == 147
                    entry["ps" if pixel else "vs"] = add_shader(pixel, data[offset:offset + length],
                                                                f"{name.split('/')[-1]}:{tech['name']}")
                    entry["ps_off" if pixel else "vs_off"] = offset
                ps["native"] = entry
        effects.append({"name": name.split("/")[-1], "data": data, "fx": fx})

    listing = WORK / "shaders.txt"
    lines = []
    for i, s in enumerate(shaders):
        path = blobs / f"{i:03d}.{'pso' if s['pixel'] else 'vso'}"
        path.write_bytes(s["code"])
        lines.append(f"{'ps' if s['pixel'] else 'vs'} {path}")
    listing.write_text("\n".join(lines) + "\n", encoding="utf-8")
    translated = WORK / "shaders.json"
    result = subprocess.run([str(tool), str(listing), str(translated)], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"pk_shaderc failed:\n{result.stdout}{result.stderr}")
    meta = json.loads(translated.read_text(encoding="utf-8"))
    for s, m in zip(shaders, meta, strict=True):
        s.update(m)
    optimize_shadow_receivers(shaders)

    # ---- SPIR-V for every game shader, the fixed-function and the builtin shaders
    spv_dir = WORK / "spv"
    if spv_dir.is_dir():
        shutil.rmtree(spv_dir)
    spv_dir.mkdir(parents=True)
    jobs = []
    for i, s in enumerate(shaders):
        jobs.append(("frag" if s["pixel"] else "vert", vulkan_source(s["glsl"], lists), spv_dir / f"{i:03d}.glsl", s, "spv"))
    builtins = {}
    for name in ("ff.vert", "ff.frag"):
        body = (SHADERS / name).read_text(encoding="utf-8")
        entry = {"name": name, "gles": gles_source(body)}
        builtins[name.replace(".", "_")] = entry
        jobs.append((name.split(".")[1], vulkan_source(body, lists), spv_dir / name, entry, "spv"))
    present_vert = {"name": "present.vert", "gles": None}
    builtins["present_vert"] = present_vert
    jobs.append(("vert", (SHADERS / "present.vert").read_text(encoding="utf-8"), spv_dir / "present.vert", present_vert, "spv"))
    present_body = (SHADERS / "present.frag").read_text(encoding="utf-8")
    for key, defines in (("present_frag", ""), ("present_gamma", "#define PKR_GAMMA 1\n")):
        entry = {"name": key, "gles": "#version 300 es\nprecision highp float;\n" + defines + present_body if defines else None}
        builtins[key] = entry
        jobs.append(("frag", "#version 450\n#define PKR_VULKAN 1\n" + defines + present_body,
                     spv_dir / f"{key}.frag", entry, "spv"))
    for key, (stage, text) in fsr_sources().items():
        entry = {"name": key, "gles": None}
        builtins[key] = entry
        jobs.append((stage, text, spv_dir / f"{key}.{stage}", entry, "spv"))
    for key, stage, defines in (("hit_vert", "vert", ""),
                                ("hit_reduce", "frag", "#define PKR_HIT_REDUCE 1\n"),
                                ("hit_blend", "frag", "")):
        body = defines + (SHADERS / f"hit.{stage}").read_text(encoding="utf-8")
        entry = {"name": key, "gles": "#version 310 es\n" + ("precision highp float;\n" if stage == "frag" else "") + body}
        builtins[key] = entry
        jobs.append((stage, "#version 450\n#define PKR_VULKAN 1\n" + body, spv_dir / f"{key}.{stage}", entry, "spv"))
    with ThreadPoolExecutor(max_workers=int(os.environ.get("PK_JOBS", "3"))) as pool:
        futures = [(job, pool.submit(glslc, job[0], job[1], job[2])) for job in jobs]
        for job, future in futures:
            job[3][job[4]] = future.result()

    # ---- the library file: sections of packed little-endian records (pkr_shaderlib.c reads them)
    text = bytearray()
    text_at = {}
    words = []

    def add_text(value):
        if value is None:
            return 0xFFFFFFFF
        if value not in text_at:
            text_at[value] = len(text)
            text.extend(value.encode("utf-8") + b"\0")
        return text_at[value]

    def add_words(value):
        at = len(words)
        words.extend(value)
        return at, len(value)

    maps, shader_recs = [], []
    for s in shaders:
        glsl_at = add_text(s["glsl"])
        spv_at, spv_n = add_words(s["spv"])
        map_first = len(maps)
        for key in ("fmap", "imap", "bmap"):
            maps.extend(s[key])
        samplers = types = 0
        for reg, kind in s["samplers"]:
            if 0 <= reg < 16:
                samplers |= 1 << reg
                types |= kind << (2 * reg)
        attrs = s["attributes"][:16]
        texbem = s["texbem"][:8]
        shader_recs.append(struct.pack(
            SHADER_RECORD, s["hash"], len(s["code"]), s["pixel"], s["major"], s["minor"], int(s["writes_fog"]),
            glsl_at, spv_at, spv_n, len(attrs), bytes(a[0] for a in attrs).ljust(16, b"\0"),
            bytes(a[1] for a in attrs).ljust(16, b"\0"), s["input_mask"], samplers, types,
            s["ps_colors"], s["ps_tex"], s["ps_fog"], s["f_total"], s["i_total"], s["b_total"],
            map_first, len(s["fmap"]), len(s["imap"]), len(s["bmap"]), len(texbem),
            bytes(t[0] for t in texbem).ljust(8, b"\0"), *([t[1] for t in texbem] + [0] * (8 - len(texbem))),
            add_text(s["name"])))
    # effects
    values, param_recs, anno_recs, tech_recs, pass_recs, const_recs, effect_recs = [], [], [], [], [], [], []

    def annos_of(fx, data, annos):
        first = len(anno_recs)
        for a in annos:
            string = object_string(fx, data, a["objects"][0]) if a["class"] == 4 and a["type"] == 4 else None
            anno_recs.append(struct.pack(ANNO_RECORD, add_text(a["name"]), add_text(string)))
        return first, len(annos)

    for e in effects:
        fx, data = e["fx"], e["data"]
        param_first = len(param_recs)
        for p in fx["params"]:
            a_first, a_count = annos_of(fx, data, p["annotations"])
            value_at = len(values)
            vals = p.get("values", [])
            values.extend(vals)
            nbytes = 4 * len(vals) if p["class"] <= 3 else 4 * max(1, p["elements"])
            param_recs.append(struct.pack(PARAM_RECORD, add_text(p["name"]), p["class"], p["type"], p["rows"], p["columns"],
                                          p["elements"], nbytes, value_at, a_first, a_count))
        tech_first = len(tech_recs)
        for tech in fx["techniques"]:
            a_first, a_count = annos_of(fx, data, tech["annotations"])
            pass_first = len(pass_recs)
            for ps in tech["passes"]:
                n = ps["native"]
                pa_first, pa_count = annos_of(fx, data, ps["annotations"])
                const_ranges = []
                for stage in ("vs", "ps"):
                    first = len(const_recs)
                    if n[stage] >= 0:
                        names = {p["name"]: i for i, p in enumerate(fx["params"])}
                        for sym in shaders[n[stage]]["symbols"]:
                            if sym["set"] == 3:            # samplers: textures come from the engine's stages
                                continue
                            if sym["name"] not in names:
                                raise SystemExit(f"{e['name']}: constant {sym['name']} has no parameter")
                            const_recs.append(struct.pack(CONST_RECORD, names[sym["name"]], sym["set"], sym["class"],
                                                          sym["index"], sym["count"]))
                    const_ranges.append((first, len(const_recs) - first))
                pass_recs.append(struct.pack(PASS_RECORD, add_text(ps["name"]), n["vs"], n["ps"], n["vs_off"], n["ps_off"],
                                             const_ranges[0][0], const_ranges[0][1], const_ranges[1][0], const_ranges[1][1],
                                             pa_first, pa_count))
            tech_recs.append(struct.pack(TECH_RECORD, add_text(tech["name"]), pass_first, len(tech["passes"]), a_first, a_count))
        effect_recs.append(struct.pack(EFFECT_RECORD, fnv64(data), len(data), add_text(e["name"]), param_first,
                                       len(fx["params"]), tech_first, len(fx["techniques"])))

    # The builtins' SPIR-V follows the game shaders' words; their GLSL ES joins the text.
    builtin_recs = []
    for key in ("ff_vert", "ff_frag", "present_vert", "present_frag", "fsr_vs", "fsr_easu", "fsr_rcas",
                "hit_vert", "hit_reduce", "hit_blend", "present_gamma"):
        b = builtins[key]
        at, n = add_words(b["spv"])
        builtin_recs.append(struct.pack(BUILTIN_RECORD, add_text(b["name"]), add_text(b["gles"]), at, n))

    sections = [  # (records, record size) in the order of pkr_shaderlib.c
        (shader_recs, struct.calcsize(SHADER_RECORD)),
        ([struct.pack("<HHH", *m) for m in maps], 6),
        ([bytes(text)], 1),
        ([struct.pack(f"<{len(words)}I", *words)], 4),
        (builtin_recs, struct.calcsize(BUILTIN_RECORD)),
        ([struct.pack(f"<{len(values)}I", *values)], 4),
        (anno_recs, struct.calcsize(ANNO_RECORD)),
        (param_recs, struct.calcsize(PARAM_RECORD)),
        (const_recs, struct.calcsize(CONST_RECORD)),
        (pass_recs, struct.calcsize(PASS_RECORD)),
        (tech_recs, struct.calcsize(TECH_RECORD)),
        (effect_recs, struct.calcsize(EFFECT_RECORD)),
    ]
    header_size = 8 + 4 + 4 + 32 + 12 * len(sections)
    body, table = bytearray(), []
    for records, size in sections:
        while (header_size + len(body)) % 8:
            body.append(0)
        blob = b"".join(records)
        table.append((header_size + len(body), len(blob) // size, len(blob)))
        body.extend(blob)
    header = MAGIC + struct.pack("<II", FORMAT, len(sections)) + bytes.fromhex(pak_sha)
    header += b"".join(struct.pack("<III", *entry) for entry in table)
    assert len(header) == header_size
    tmp = out.with_suffix(".tmp")
    tmp.write_bytes(header + bytes(body))
    tmp.replace(out)
    stamp.write_text(digest.hexdigest())
    print(json.dumps({"library": out.relative_to(ROOT).as_posix(), "bytes": out.stat().st_size, "shaders": len(shaders),
                      "effects": len(effects), "techniques": len(tech_recs), "glsl_bytes": len(text),
                      "spirv_bytes": 4 * len(words)}))

if __name__ == "__main__":
    main()
