"""Lift pinned Painkiller Black PE32 images to C. Original files stay read-only."""
import hashlib
import json
import re
from pathlib import Path
import struct
import sys

import pefile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from lift_game import (BoundedDisassembler, collect_functions, emit_dispatch, emit_functions, analyze_pe,  # noqa: E402
                       complete_eh_owner, function_dispatch_targets)
from bisect import bisect_left  # noqa: E402
from pe_rebase import rebase_image  # noqa: E402


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def code_address(pe, address):
    section = pe.get_section_by_rva(address - pe.OPTIONAL_HEADER.ImageBase)
    return section is not None and bool(section.Characteristics & 0x20000000)


def module_jump_tables(spec):
    tables = {}
    for row in spec.get("jump_tables", []):
        address = int(row["address"], 0)
        if address in tables:
            raise ValueError(f"Duplicate declared jump table {address:#x}")
        tables[address] = (row["first_index"], row["count"])
    return tables


def metadata_roots(pe):
    """Proven entries (SafeSEH, TLS) plus relocated and exported code pointers."""
    base = pe.OPTIONAL_HEADER.ImageBase
    roots = set()
    candidates = {base + e.address for e in getattr(
        getattr(pe, "DIRECTORY_ENTRY_EXPORT", None), "symbols", [])
        if not e.forwarder and code_address(pe, base + e.address)}
    entry = base + pe.OPTIONAL_HEADER.AddressOfEntryPoint
    if code_address(pe, entry):
        roots.add(entry)
    for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for relocation in block.entries:
            if relocation.type != 3:
                continue
            section = pe.get_section_by_rva(relocation.rva)
            if section is None:
                continue
            raw = pe.get_data(relocation.rva, 4)
            if len(raw) != 4:
                raise ValueError("Truncated relocation pointer")
            pointer = struct.unpack("<I", raw)[0]
            # Mixer callbacks live in the executable MSSMIXER section.
            if code_address(pe, pointer):
                candidates.add(pointer)
    load_config = getattr(pe, "DIRECTORY_ENTRY_LOAD_CONFIG", None)
    if load_config:
        table = getattr(load_config.struct, "SEHandlerTable", 0)
        count = getattr(load_config.struct, "SEHandlerCount", 0)
        if count > 1000000:
            raise ValueError("Unreasonable SafeSEH table length")
        if count:
            raw = pe.get_data(table - base, count * 4)
            if len(raw) != count * 4:
                raise ValueError("Truncated SafeSEH table")
            for (rva,) in struct.iter_unpack("<I", raw):
                if not code_address(pe, base + rva):
                    raise ValueError(f"SafeSEH handler is not executable: {base + rva:#x}")
                roots.add(base + rva)
    tls = getattr(pe, "DIRECTORY_ENTRY_TLS", None)
    if tls and tls.struct.AddressOfCallBacks:
        table = tls.struct.AddressOfCallBacks - base
        for index in range(1024):
            raw = pe.get_data(table + index * 4, 4)
            if len(raw) != 4:
                raise ValueError("Truncated TLS callback table")
            address = struct.unpack("<I", raw)[0]
            if not address:
                break
            if not code_address(pe, address):
                raise ValueError("TLS callback outside code")
            roots.add(address)
        else:
            raise ValueError("Unterminated TLS callback table")
    return roots, candidates


def prepare(spec):
    source = ROOT / spec["path"]
    raw = source.read_bytes()
    if digest(raw) != spec["sha256"]:
        raise ValueError(f"Original SHA-256 mismatch: {source}")
    pe = pefile.PE(data=raw, fast_load=True)
    if pe.FILE_HEADER.Machine != 0x14C or pe.OPTIONAL_HEADER.Magic != 0x10B:
        raise ValueError(f"Expected PE32 i386: {source}")
    base = int(spec["base"], 0)
    old_base = pe.OPTIONAL_HEADER.ImageBase
    pe.close()
    if old_base != base:
        raw, _relocation = rebase_image(raw, base)
        if rebase_image(raw, old_base)[0] != source.read_bytes():
            raise ValueError(f"Reverse relocation failed: {source}")
    target = ROOT / "generated/input" / spec["file"]
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(raw)
    return target, digest(raw)


def write_json(path, payload):
    path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def merge_dispatch(specs):
    entries, headers, module_lines = [], [], []
    for spec in specs:
        directory = ROOT / "generated" / spec["name"]
        report_path = directory / "report.json"
        if not report_path.exists():
            continue
        report = json.loads(report_path.read_text(encoding="utf-8"))
        if report.get("status") != "GENERATED":
            continue
        if digest((ROOT / "generated/input" / spec["file"]).read_bytes()) != report["image_sha256"]:
            raise ValueError(f"Stale generated image: {spec['file']}")
        entries.extend(int(a, 0) for a in report["dispatch_entries"])
        headers.append(f'{spec["name"]}/functions.h')
        module_lines.append('{"%s", "%s", %su, %d, %d},' % (
            spec["file"], spec["file"], spec["base"], int(spec.get("exe", False)),
            int(spec.get("optional", False))))
    if not entries:
        raise ValueError("No generated modules")
    emit_dispatch(ROOT / "generated/dispatch.c", entries, headers)
    (ROOT / "generated/modules.inc").write_text("\n".join(module_lines) + "\n", encoding="utf-8")


def wrap_engine_zlib(directory):
    """Keep Engine.dll inflateInit2_/inflate/inflateEnd on the native session.

    A relift rewrites the bodies. The wrapper stays the symbol callers and the
    dispatch table use; the lifted body remains the fallback.
    """
    wraps = (
        ("sub_10272220", "pk_inflate_init2_fast"),
        ("sub_10272430", "pk_inflate_fast"),
        ("sub_10273890", "pk_inflate_end_fast"),
    )
    found = {name: 0 for name, _hook in wraps}
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        updated = text
        for func, hook in wraps:
            defs = updated.count(f"void {func}_lifted(void) {{")
            if defs:
                found[func] += defs
                continue
            signature = f"void {func}(void) {{"
            count = updated.count(signature)
            if count == 0:
                continue
            if count != 1:
                raise SystemExit(f"{path.name}: {signature} occurs {count} times")
            replacement = (
                f"void {func}_lifted(void);\n"
                f"void {func}(void) {{\n"
                f"    extern int {hook}(void);\n"
                f"    extern uint64_t pk_zlib_now(void);\n"
                f"    extern void pk_zlib_lifted_done(uint64_t ns);\n"
                f"    uint64_t _z0;\n"
                f"    if ({hook}()) return;\n"
                f"    _z0 = pk_zlib_now();\n"
                f"    {func}_lifted();\n"
                f"    pk_zlib_lifted_done(pk_zlib_now() - _z0);\n"
                f"}}\n\n"
                f"void {func}_lifted(void) {{"
            )
            updated = updated.replace(signature, replacement, 1)
            found[func] += 1
        if updated != text:
            path.write_text(updated, encoding="utf-8")
            print(f"wrapped zlib entries in {path.name}", flush=True)
    missing = [name for name, n in found.items() if n != 1]
    if missing:
        raise SystemExit(f"engine zlib wrap missing or duplicated: {missing} {found}")
    # sub_10271E20 is uncompress. The public symbol lives in pk_zlib.c.
    # Rename only, or a relift defines it twice.
    uncompress = "sub_10271E20"
    seen = 0
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        lifted = f"void {uncompress}_lifted(void) {{"
        if lifted in text:
            seen += text.count(lifted)
            continue
        signature = f"void {uncompress}(void) {{"
        count = text.count(signature)
        if count == 0:
            continue
        if count != 1:
            raise SystemExit(f"{path.name}: {signature} occurs {count} times")
        path.write_text(text.replace(signature, lifted, 1), encoding="utf-8")
        seen += 1
        print(f"renamed uncompress body in {path.name}", flush=True)
    if seen != 1:
        raise SystemExit(f"engine uncompress rename missing or duplicated: {seen}")


def wrap_engine_stdio(directory):
    """The guest fopen/fread path is native in android/host/pk_stdio.c.

    A relift rewrites the body under the original symbol. Rename that body
    to _lifted so the native symbol stays the one callers and dispatch use.
    Text modes and foreign FILE* objects call the lifted body.
    """
    names = (
        "sub_1028859B", "sub_102885F1", "sub_102886DA", "sub_10288768",
        "sub_102888EB", "sub_10288DA6", "sub_10289135", "sub_10289749",
        "sub_1028B628",
    )
    found = {name: 0 for name in names}
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        updated = text
        for name in names:
            lifted = f"void {name}_lifted(void) {{"
            if lifted in updated:
                found[name] += updated.count(lifted)
                continue
            signature = f"void {name}(void) {{"
            count = updated.count(signature)
            if count == 0:
                continue
            if count != 1:
                raise SystemExit(f"{path.name}: {signature} occurs {count} times")
            updated = updated.replace(signature, lifted, 1)
            found[name] += 1
        if updated != text:
            path.write_text(updated, encoding="utf-8")
            print(f"renamed stdio bodies in {path.name}", flush=True)
    missing = [name for name, n in found.items() if n != 1]
    if missing:
        raise SystemExit(f"engine stdio rename missing or duplicated: {missing} {found}")


def wrap_engine_solver(directory):
    """Keep Engine.dll sub_1022E1F0 on the native NEON schema solver.

    A relift rewrites the body. The wrapper stays the symbol callers and the
    dispatch table use; the lifted body remains the fallback.
    """
    func = "sub_1022E1F0"
    hook = "pk_solver_fast"
    found = 0
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        lifted = f"void {func}_lifted(void) {{"
        if lifted in text:
            found += text.count(lifted)
            continue
        signature = f"void {func}(void) {{"
        count = text.count(signature)
        if count == 0:
            continue
        if count != 1:
            raise SystemExit(f"{path.name}: {signature} occurs {count} times")
        replacement = (
            f"void {func}_lifted(void);\n"
            f"void {func}(void) {{\n"
            f"    extern int {hook}(void);\n"
            f"    if ({hook}()) return;\n"
            f"    {func}_lifted();\n"
            f"}}\n\n"
            f"void {func}_lifted(void) {{"
        )
        text = text.replace(signature, replacement, 1)
        path.write_text(text, encoding="utf-8")
        found += 1
        print(f"wrapped solver entry in {path.name}", flush=True)
    if found != 1:
        raise SystemExit(f"engine solver wrap missing or duplicated: {found}")


# Native bodies of hot library code in Engine.dll (android/host/pk_native.c):
# the MSVC runtime's x87 math helpers, the Lua 5.0.2 table lookups and Havok's
# broadphase ray query.
NATIVE_WRAPS = (
    ("sub_10286884", "pk_ftol2"),        # __ftol2
    ("sub_10286760", "pk_floor"),        # floor
    ("sub_10287620", "pk_ceil"),         # ceil
    ("sub_102872BA", "pk_cifmod"),       # _CIfmod
    ("sub_10287F70", "pk_cipow"),        # _CIpow
    ("sub_102873C0", "pk_cisqrt"),       # _CIsqrt
    ("sub_10287550", "pk_ciacos"),       # _CIacos
    ("sub_1028ADA0", "pk_ciasin"),       # _CIasin
    ("sub_1015A150", "pk_luaH_get"),     # luaH_get
    ("sub_1015A110", "pk_luaH_getstr"),  # luaH_getstr
    ("sub_1015A080", "pk_luaH_getnum"),  # luaH_getnum
    ("sub_1015A030", "pk_luaH_getany"),  # luaH_getany (key in EDI)
    ("sub_1015A1D0", "pk_luaH_set"),     # luaH_set (existing keys)
    ("sub_10157D90", "pk_luaS_newlstr"), # luaS_newlstr (interned strings)
    ("sub_10149E90", "pk_luaL_checknumber"),  # luaL_checknumber (numbers)
    ("sub_1021DBB0", "pk_hk_ray"),       # Havok 3-axis sweep-and-prune ray query
    ("sub_10261EA0", "pk_hk_mul_inverse"),    # Havok transform: inverse(a) * b
    ("sub_1020FD90", "pk_hk_ray_triangle"),   # Havok ray against a triangle
    ("sub_10210A10", "pk_hk_mesh_triangle"),  # Havok mesh: triangle shape of a key
    ("sub_1020F2E0", "pk_hk_triangle_closest"),  # Havok: point of a triangle closest to a point
    ("sub_102182F0", "pk_hk_list_process"),   # Havok list agent: children's processCollision
    ("sub_101501B0", "pk_lua_sweeplist"),     # Lua GC sweeplist (frees through the lifted freeobj)
    ("sub_101501F0", "pk_lua_sweepstrings"),  # Lua GC sweepstrings (the string table's buckets)
    ("sub_1014FF50", "pk_lua_propagatemarks"),  # Lua GC propagatemarks (tables, closures, prototypes)
    ("sub_100AF200", "pk_cull_box_volume"),   # box against a ConvexVolume (portal walk, culling)
    ("sub_100549A0", "pk_cull_box_planes"),   # box against a list of planes
    ("sub_1000B400", "pk_mat4_mul"),          # 4x4 matrix product dst = this * m
    ("sub_100476F0", "pk_quat_mul"),          # quaternion product dst = this * q
    ("sub_1000BB90", "pk_quat_matrix"),       # quaternion -> row-major 4x4
    ("sub_10047780", "pk_quat_slerp"),        # slerp of two quaternions (__CIacos)
    ("sub_10047FF0", "pk_bone_eval"),         # skeletal bone evaluator, pre-order over the children
    ("sub_1000B1D0", "pk_box_grow"),          # box {min, max} grown by a point
    ("sub_1019BB70", "pk_phys_tick"),         # PhysicsWorld::Tick: timed (physics scope)
    ("sub_101FF370", "pk_phys_step"),         # one physics step (hkWorld simulate), timed
)


# Software prefetch at the heads of loops that walk objects scattered in guest memory
# (development, round 4). An object is touched first at the loop head, and the pointer
# to the next one is read only at the end of a long body (a list's next field) or is
# an element of a pointer array whose objects are cold, so every object is a cache miss
# the core waits for (tools/pk_inline_profile.py: a lone hot PC after the load). At the
# head the next object's lines are prefetched; PRFM never faults, so a stale or garbage
# pointer costs bandwidth only. Each register is a valid pointer at its head on every
# path (checked in IDA: the list head is tested before the loop, the back edge is a jnz
# on the next pointer), so the next pointer can be read without a guard; a guard would
# add a branch and change the function's IR PGO hash, which drops its profile.
# (function, loop-head VA, C expression of the next object's guest address, byte
# offsets to prefetch from it)
PARTICLE_LINES = (0, 64, 128, 147)       # Particle: 148 bytes, pool of 40960, next at +0x88
ENTITY_LINES = (0, 64, 128, 0xC4, 0x11B, 0x7E4)  # World entity list (World +0x57C), next at +0xC4;
                                                 # WorldMesh::Tick reads +0x7E4
WORLDMESH_LINES = (0, 0x6C, 0xB0, 0xDC, 0x6C4, 0x734, 0x744, 0x7F4,  # fields WorldMesh::Draw reads,
                   0x528, 0x608)  # + Entity light block read by Entity::ComputeVSLights (r4q)
# Entity fields of View::RenderWorld's light-collection loop (0x100B3440: flags +0x18..+0x34, bbox
# +0x3C..+0x53 for Light::Intersect; ResetLights/AddLight: lights +0x528, intensities +0x538..+0x547,
# count +0x608), r4q
SCENE_LIGHT_LINES = (0x18, 0x53, 0x528, 0x547, 0x608)
HK_AGENT_LINES = (0, 0x3F)                       # Havok collision agent: vtable and first fields (r4t)
PREFETCH_HEADS = (
    ("sub_100A1FC0", 0x100A22B3, "MEM32(edi + 0x88u)", PARTICLE_LINES),   # ParticleEmitter::Tick
    ("sub_101E6040", 0x101E6140, "MEM32(esi + 0x88u)", PARTICLE_LINES),   # particle draw helper
    ("sub_101E6B20", 0x101E6BE0, "MEM32(edi + 0x88u)", PARTICLE_LINES),   # particle draw helper
    ("sub_1005D160", 0x1005D1F0, "MEM32(esi + 0xC4u)", ENTITY_LINES),     # World::Tick, tick pass
    ("sub_1005D160", 0x1005D3F0, "MEM32(esi + 0xC4u)", ENTITY_LINES),     # World::Tick, second pass
    ("sub_100AC2B0", 0x100AC814, "MEM32(esi + 0xC4u)", ENTITY_LINES),     # SceneRender::Occlude
    # MaterialSystem::Tick: 8 stages of 0xB0 bytes per material (esi), sub_1009E5A0 tests +0xA8;
    # two stages ahead. Removed in r4p after Shadowland showed no change (0.43 -> 0.44 %), but in
    # Enclave the sub_1009E5A0 stall is 0.10 % with it (r4o) and 0.35 % without (inl-r4p-C1L5_Enclave),
    # r4p Enclave combat +3 % per draw: back since gen 9 (r4g).
    ("sub_100983F0", 0x10098460, "esi + 0x160u", (0xA8,)),
    # View::RenderWorld: the two draw passes over the visible-mesh array at esp+0x43AC
    # (count edi, index ebp; one element past the count is still the frame's stack)
    # View::RenderWorld light collection over SceneRender's {?, Entity*} array at +0x1C (element
    # pointer p at esp+0x1C, entity [p-4], next entity [p+4]; one past the count is still the object)
    ("sub_100B3320", 0x100B3440, "MEM32(MEM32(esp + 0x1Cu) + 4u)", SCENE_LIGHT_LINES),
    ("sub_100B3320", 0x100B3B00, "MEM32(esp + ebp * 4 + 0x43B0u)", WORLDMESH_LINES),
    ("sub_100B3320", 0x100B3B50, "MEM32(esp + ebp * 4 + 0x43B0u)", WORLDMESH_LINES),
    # r4s: two more draw passes of View::RenderWorld whose first touch of the object stalls
    # (inl-r4o: 0x100B3BD4 0.17 %, 0x100B3DB2 0.28 %): the bucket walk at 0x100B3BC5 (element
    # pointer ebp, next [ebp+4], one past the count is still the stack array) and the backward
    # walk at 0x100B3DA0 (index edi down to 0; at edi = 0 the slot below is the bucket count,
    # a small integer, prefetched harmlessly)
    ("sub_100B3320", 0x100B3BC5, "MEM32(ebp + 4u)", WORLDMESH_LINES),
    ("sub_100B3320", 0x100B3DA0, "MEM32(esp + edi * 4 + 0x103B4u)", WORLDMESH_LINES),
    # r4t, Havok. A next element that may not exist is clamped to the current one without a
    # branch or select (__builtin_elementwise_min = llvm.umin keeps the PGO hash), so nothing is
    # read past the array. hkBvTreeAgent::process (inl-r4o: 0x102193F1 vtable load of the child
    # agent, Ruins 1.07 %, Enclave 0.38 %): 12-byte {key, ?, agent} entries from ebx to the end
    # pointer at esp+0xC; next agent [ebx+0x14], clamped to the last agent slot end-4.
    ("sub_10219380", 0x102193D6, "MEM32(__builtin_elementwise_min(ebx + 0x14u, MEM32(esp + 0xCu) - 4u))",
     HK_AGENT_LINES),
    # Narrowphase (sub_10209CC0, inl-r4o Enclave 0x10209E0B 0.44 %, 0x10209D77 0.21 %): 20-byte
    # {collA, collB, agent1, agent2, n} entries at esi, iterations left (current included) at
    # esp+0x14; the next entry's agents, clamped to the current entry on the last iteration.
    ("sub_10209CC0", 0x10209D30,
     ("MEM32(__builtin_elementwise_min(esi + 0x14u, esi + 0x14u * (MEM32(esp + 0x14u) - 1u)) + 0x8u)",
      "MEM32(__builtin_elementwise_min(esi + 0x14u, esi + 0x14u * (MEM32(esp + 0x14u) - 1u)) + 0xCu)"),
     HK_AGENT_LINES),
)


def prefetch_statement(va, next_expr, offsets):
    if isinstance(next_expr, tuple):     # several objects of the next element, the same offsets each
        loads = " ".join(f"uint32_t _pf{i} = {e};" for i, e in enumerate(next_expr))
        fetches = " ".join(f"__builtin_prefetch((const void *)ADDR(_pf{i} + 0x{o:X}u));"
                           for i in range(len(next_expr)) for o in offsets)
        return f"    {{ {loads} {fetches} }} /* pk-prefetch 0x{va:08X} */\n"
    fetches = " ".join(f"__builtin_prefetch((const void *)ADDR(_pf + 0x{o:X}u));" for o in offsets)
    return f"    {{ uint32_t _pf = {next_expr}; {fetches} }} /* pk-prefetch 0x{va:08X} */\n"


# NaN guards (round 4, gen 9): port fixes for original-game NaN seeds that freeze the game.
# Two contact agents normalize the separation d of an overlapping pair: normal = d * -1/sqrt(|d|^2).
# Their overlap test (`r * r > |d|^2`) passes an exactly coincident pair, |d|^2 == 0, so the normal
# is 0 * inf = NaN. That NaN contact normal reaches the contact-constraint setup sub_10233D40, whose
# friction-tangent loop 0x10234642..0x1023475B (cross(n, axis) until |c|^2 > 0.001) never ends for
# a NaN or zero normal: the game thread hangs inside a physics step (Shadowland combat, watchdog
# build/bench/r4/hang-w.log; seed of hang-nt.log #42 0x101A9E30). Each guard runs just before the
# overlap test and subtracts 0.0f / s from a value the test reads, s = |d|^2 or the |component|
# sum: for s > 0 that subtracts exactly +0 (the value, and the sign of a zero, stay); for s == 0
# it is 0/0 = NaN, and the test already sends an unordered value to its no-contact path (the pair
# gets a contact again once it separates). No branch or select, so the functions keep their PGO
# profiles (a goto guard broke both hashes; sub_101A98A0 is hot). (function, VA of the guest
# instruction the guard goes before, C statement)
NAN_GUARDS = (
    # sub_101AA0B0 (vtable 0x102C8BEC): |d|^2 at esp+0x1C, test at 0x101AA361..0x101AA372 (fcomp of
    # r*r with it; unordered -> jnz 0x101AA4CD)
    ("sub_101AA0B0", 0x101AA361,
     "{ float *_d2 = (float *)&MEM32(esp + 0x1C); *_d2 = *_d2 - 0.0f / *_d2; }"),
    # sub_101A98A0 (hkTriVerts closestPoints): d = closest point on the triangle - centre at
    # esp+0x40/0x44/0x48, |d|^2 summed from them at 0x101A9DD2.., test 0x101A9DF8 (unordered -> jp
    # 0x101A9EEB); float squares cannot underflow in double or x87, so |d|^2 == 0 iff d == 0
    ("sub_101A98A0", 0x101A9DD2,
     "{ float *_d = (float *)&MEM32(esp + 0x40); float _s = __builtin_fabsf(_d[0]) + __builtin_fabsf(_d[1])"
     " + __builtin_fabsf(_d[2]); _d[0] = _d[0] - 0.0f / _s; }"),
    # sub_1021DBB0 (3-axis sweep ray cast, vtable 0x102CBC64): len = |to - from| at esp+0x7C
    # (fsqrt 0x1021DF82), inv = 1/len, direction = d * inv. A zero-length ray (rocket blasts)
    # gives inv = inf and direction 0 * inf = NaN (stores 0x1021DFA0/AC/B8, nan-nt1 #36..#38); with a
    # NaN direction no step test is ordered, so the walk visits the whole z endpoint list and calls
    # the collector for unrelated objects. Adding 2^-126 is an exact no-op for len >= 2^-101 (half an
    # ulp is larger) and makes len == 0 a finite 2^-126: inv = 2^126 fits a float, the direction is
    # 0, the per-axis steps are 32768 * distance, and the walk ends at the first boundary.
    ("sub_1021DBB0", 0x1021DF88,
     "{ float *_l = (float *)&MEM32(esp + 0x7C); *_l = *_l + 0x1p-126f; }"),
    # SceneRender (portal walk) keeps a binary heap of (mesh, distance) nodes at +0x1C, count +0x18,
    # room for 4096 nodes up to +0x801C, and a list of flag-1 meshes at +0x801C, count +0x841C, room
    # for 256. RecursiveWalkPortals and Occlude push into both without a bound check; with a NaN camera
    # the portal walk never culls, the heap runs past +0x801C into the View's reflective-mesh list
    # (+0xA804) and View::Render faults on the overwritten entry (guest VA 0x523). A full heap or list
    # skips the push: the targets are the instructions after each push (ecx = 1 as on both push paths
    # in RecursiveWalkPortals). Below the bounds nothing changes.
    ("sub_100AB5D0", 0x100ABC85,
     "if (MEM32(ebp + 0x841C) >= 256u) { ecx = 1; goto L_100ABD17; }"),
    ("sub_100AB5D0", 0x100ABC9F,
     "if (MEM32(ebp + 0x18) >= 4096u) { ecx = 1; goto L_100ABD17; }"),
    ("sub_100AC2B0", 0x100AC9F6,
     "if (MEM32(edi + 0x841C) >= 256u) goto L_100ACA83;"),
    ("sub_100AC2B0", 0x100ACA0F,
     "if (MEM32(edi + 0x18) >= 4096u) goto L_100ACA83;"),
    # Havok motion constructors leave the integration velocity uninitialised: sub_101FBE40 (motion
    # types 0/1, vtables 0x102CAD20/0x102CAD98, 256 bytes from sub_101FBB30) does not set +0xE0..+0xFC,
    # sub_102071A0 (types 2/3, vtables 0x102CB240/0x102CB1C8, 272 bytes) does not set +0xC0..+0xDC.
    # The builders and updaters (vt+0x08/+0x0C/+0x10) copy the velocities there before the first
    # step, but the time-of-impact bisection sub_10208C00 calls vt+0x74 (sub_102060D0 /
    # sub_10207EA0: step back by time * v, forward by t * v) on motions that were never integrated
    # (time +0x7C = 0). With recycled heap words such as FFFFFFFF there, NaN * 0 makes the
    # quaternion, +0x6C, rotation and position NaN (rocket gibs, probe9). Zero is the velocity of a
    # motion that has not moved; it turns those calls into the intended no-op for a fresh motion.
    ("sub_101FBE40", 0x101FBE8C,
     "{ for (uint32_t _o = 0xE0; _o < 0x100; _o += 4) MEM32(esi + _o) = 0; }"),
    ("sub_102071A0", 0x10207210,
     "{ for (uint32_t _o = 0xC0; _o < 0xE0; _o += 4) MEM32(esi + _o) = 0; }"),
    # For a development probe, add a tuple with a PK_PROBE(...); statement.
    # Run --wrap-engine, then build with tools/build_android.py --probe.
)


def wrap_engine_guards(directory, guards=NAN_GUARDS):
    """Replace all generated guard lines with the current guards before their guest instructions."""
    found = {va: 0 for _func, va, _stmt in guards}
    signature = re.compile(r"^void (\w+)\(void\) \{", re.M)
    stale = re.compile(r"^    [^\n]*/\* pk-guard 0x([0-9A-F]{8}) \*/\n", re.M)
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        updated = stale.sub("", text)
        for func, va, stmt in guards:
            key = f"/* 0x{va:08X}: "
            if key not in updated:
                continue
            if updated.count(key) != 1:
                raise SystemExit(f"{path.name}: 0x{va:08X} occurs {updated.count(key)} times")
            at = updated.rfind("\n", 0, updated.find(key)) + 1
            owner = [m.group(1) for m in signature.finditer(updated, 0, at)]
            if not owner or owner[-1] not in (func, func + "_lifted"):
                raise SystemExit(f"{path.name}: 0x{va:08X} is in {owner[-1] if owner else None}, not {func}")
            updated = updated[:at] + f"    {stmt} /* pk-guard 0x{va:08X} */\n" + updated[at:]
            found[va] += 1
        if updated != text:
            path.write_text(updated, encoding="utf-8")
            print(f"updated guards in {path.name}", flush=True)
    missing = [hex(va) for va, n in found.items() if n != 1]
    if missing:
        raise SystemExit(f"engine NaN guard missing or duplicated: {missing}")


def wrap_engine_prefetch(directory, heads=PREFETCH_HEADS):
    """Insert (or refresh) the PREFETCH_HEADS statements after their loop-head labels."""
    found = {va: 0 for _func, va, *_ in heads}
    signature = re.compile(r"^void (\w+)\(void\) \{", re.M)
    # A head removed from PREFETCH_HEADS loses its statement as well.
    stale = re.compile(r"^    \{ uint32_t _pf\d* = [^\n]*/\* pk-prefetch 0x([0-9A-F]{8}) \*/\n", re.M)
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        updated = stale.sub(lambda m: m.group(0) if int(m.group(1), 16) in found else "", text)
        for func, va, next_expr, offsets in heads:
            label = f"\nL_{va:08X}:\n"
            if label not in updated:
                continue
            if updated.count(label) != 1:
                raise SystemExit(f"{path.name}: label L_{va:08X} occurs {updated.count(label)} times")
            at = updated.find(label) + len(label)
            owner = [m.group(1) for m in signature.finditer(updated, 0, at)]
            if not owner or owner[-1] not in (func, func + "_lifted"):
                raise SystemExit(f"{path.name}: L_{va:08X} is in {owner[-1] if owner else None}, not {func}")
            statement = prefetch_statement(va, next_expr, offsets)
            marker = f"/* pk-prefetch 0x{va:08X} */"
            end = updated.find("\n", at) + 1
            if marker in updated[at:end]:
                updated = updated[:at] + statement + updated[end:]
            else:
                updated = updated[:at] + statement + updated[at:]
            found[va] += 1
        if updated != text:
            path.write_text(updated, encoding="utf-8")
            print(f"updated prefetches in {path.name}", flush=True)
    missing = [hex(va) for va, n in found.items() if n != 1]
    if missing:
        raise SystemExit(f"engine prefetch head missing or duplicated: {missing}")


# The "ASI stream" entries of mssmp3.asi (Miles' MP3 decoder), answered by
# minimp3 in android/host/pk_mp3.c. mss32 calls them through the pointers
# mssmp3's RIB_Main registers.
MSSMP3_WRAPS = (
    ("sub_26F07A90", "pk_asi_open"),
    ("sub_26F07C00", "pk_asi_process"),
    ("sub_26F07D50", "pk_asi_attribute"),
    ("sub_26F07FD0", "pk_asi_set_preference"),
    ("sub_26F07CF0", "pk_asi_seek"),
    ("sub_26F07BD0", "pk_asi_close"),
)


# The touch layer's semantic input (android/host/pk_port.c): the readers of the input
# system's action masks see the touch bits for the duration of the read only, and the
# input tick retires one-tick commands. Pre/post hooks around the lifted body.
INPUT_READERS = (
    "sub_1011C910",   # INP.Action        (+0x3454)
    "sub_1011CB70",   # INP.GetActionStatus
    "sub_1011C9B0",   # INP.UIAction      (+0x3458)
    "sub_1011CA50",   # INP.RemoveAction
    "sub_1011CAE0",   # INP.RemoveUIAction
)
INPUT_TICK = (("sub_10035220", "pk_inp_tick"),)   # DIInputSystem::Tick
ENGINE_SCOPES = {
    "sub_1006FE00": "pk_menu_hit",          # MenuItem::CheckIfUnderMouse
    "sub_10066310": "pk_menu_crystal_render",  # Map image button render
    "sub_1013D220": "pk_weapon_pose",       # ENTITY.SetPosAndRotRelativeToCamera
    "sub_101D1A70": "pk_weapon_transform",  # Entity::SetObjectTransform
    "sub_10002BB0": "pk_weapon_draw",       # AnimatedMesh::Render
    "sub_10150550": "pk_lua_gc",            # luaC_collectgarbage (Lua 5.0.2's full mark and sweep)
    "sub_10150480": "pk_lua_gc_mark",       # mark (lgc.c): roots, propagation, weak tables, finalizers
    "sub_10150230": "pk_lua_gc_checksizes", # checkSizes (lgc.c): string table and buffer shrink
    "sub_10150300": "pk_lua_gc_gctm",       # luaC_callGCTM (lgc.c): __gc of the collected userdata
    "sub_1023FD80": "pk_convex_cook",       # qhull Qt index buffer; misses still call pk_hull_build
    "sub_1024B8C0": "pk_hull_build",        # qh_new_qhull (Havok's qhull: convex hulls of physics meshes at load)
}


def wrap_engine_input(directory):
    """Idempotent, like the other wrappers; a relift rewrites the bodies and this runs again."""
    found = {func: 0 for func in INPUT_READERS}
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        updated = text
        for func in INPUT_READERS:
            lifted = f"void {func}_lifted(void) {{"
            if lifted in updated:
                found[func] += updated.count(lifted)
                continue
            signature = f"void {func}(void) {{"
            count = updated.count(signature)
            if count == 0:
                continue
            if count != 1:
                raise SystemExit(f"{path.name}: {signature} occurs {count} times")
            updated = updated.replace(signature, (
                f"void {func}_lifted(void);\n"
                f"void {func}(void) {{\n"
                f"    extern void pk_inp_before(void), pk_inp_after(void);\n"
                f"    pk_inp_before();\n"
                f"    {func}_lifted();\n"
                f"    pk_inp_after();\n"
                f"}}\n\n"
                f"void {func}_lifted(void) {{"), 1)
            found[func] += 1
        if updated != text:
            path.write_text(updated, encoding="utf-8")
            print(f"wrapped input readers in {path.name}", flush=True)
    missing = [name for name, n in found.items() if n != 1]
    if missing:
        raise SystemExit(f"engine input wrap missing or duplicated: {missing} {found}")
    wrap_engine_native(directory, INPUT_TICK)
    wrap_engine_menu(directory)
    wrap_engine_scopes(directory)
    wrap_engine_hud_rotation(directory)
    wrap_engine_boss_ring(directory)
    wrap_engine_hud_fit(directory)
    wrap_engine_color_cells(directory)
    wrap_engine_chapter_map_labels(directory)


def wrap_engine_color_cells(directory):
    """Square ColorPicker cells on screens wider than 4:3.

    Render 0x100659A0, CalcSize 0x10065AD0, click 0x10065D20.
    4:3 and taller keep the original sx multiplies and the magic index.
    """
    include = "void sub_100659A0(void) {"
    highlight = (
        "    PUSH32(esp, 0); /* 0x10065A4C: push 0 */\n"
        "    RECOMP_CALL(sub_1008B830); /* 0x10065A4E: call 0x1008b830 */"
    )
    swatch = (
        "    PUSH32(esp, 0); /* 0x10065AB8: push 0 */\n"
        "    RECOMP_CALL(sub_1008B830); /* 0x10065ABA: call 0x1008b830 */"
    )
    width_store = (
        "    { uint64_t _q = lift32_fist_status(_st[0], g_st_i64[0], 32, _fpu_cw, 0);"
        " lift32_write(ADDR(esi + 0xD8), _q, 4); (void)fp_pop(); }"
        " /* 0x10065B21: fistp dword ptr [esi + 0xd8] */"
    )
    mouse_load = (
        "    fp_push((double)(int32_t)MEM32(esp + 0x4));"
        " /* 0x10065D61: fild dword ptr [esp + 4] */"
    )
    index_store = (
        "    MEM32(esi + 0x134) = ecx;"
        " /* 0x10065DA6: mov dword ptr [esi + 0x134], ecx */"
    )
    click_open = "void sub_10065D20(void) {\n    uint32_t _cf = 0;"

    def fit_before(call, virtual_w):
        return (
            "    {\n"
            "        float pk_x = MEMF(esp + 4), pk_w = MEMF(esp + 12);\n"
            "        pk_color_fit_quad(&pk_x, &pk_w, (int32_t)MEM32(esi + 0x74),\n"
            "            MEMF(esi + 0xE0), MEMF(esi + 0xE4), " + virtual_w + ");\n"
            "        MEMF(esp + 4) = pk_x;\n"
            "        MEMF(esp + 12) = pk_w;\n"
            "    }\n"
            "    " + call
        )

    patches = (
        (include, '#include "pk_color_cells.h"\n\n' + include),
        (highlight, "    PUSH32(esp, 0); /* 0x10065A4C: push 0 */\n" +
            fit_before("RECOMP_CALL(sub_1008B830); /* 0x10065A4E: call 0x1008b830 */",
                       "38.0f")),
        (swatch, "    PUSH32(esp, 0); /* 0x10065AB8: push 0 */\n" +
            fit_before("RECOMP_CALL(sub_1008B830); /* 0x10065ABA: call 0x1008b830 */",
                       "32.0f")),
        (width_store, width_store + "\n"
            "    if (pk_color_cells_square(MEMF(esi + 0xE0), MEMF(esi + 0xE4)))\n"
            "        MEM32(esi + 0xD8) = (uint32_t)pk_color_row_width("
            "MEMF(esi + 0xE0), MEMF(esi + 0xE4));"),
        (click_open, "void sub_10065D20(void) {\n"
            "    int32_t pk_color_mouse_x = 0;\n"
            "    uint32_t _cf = 0;"),
        (mouse_load, mouse_load + "\n"
            "    pk_color_mouse_x = (int32_t)MEM32(esp + 0x4);"),
        (index_store,
            "    if (pk_color_cells_square(MEMF(esi + 0xE0), MEMF(esi + 0xE4)))\n"
            "        ecx = (uint32_t)pk_color_cell_index(pk_color_mouse_x,\n"
            "            (int32_t)MEM32(esi + 0x74), MEMF(esi + 0xE4));\n"
            "    ecx = (uint32_t)pk_color_clamp_index((int32_t)ecx);\n"
            "    " + index_store.strip()),
    )
    apply_engine_patches(directory, patches, "color picker cells")

def wrap_engine_boss_ring(directory):
    """Keep the native boss ring proportional to the fitted portrait."""
    push = "    PUSH32(esp, eax); /* 0x1008EBDC: push eax */"
    replacement = (
        "    {\n"
        "        extern void pk_hud_fit_boss_quad(float *, float *, float, float);\n"
        "        float boss_x = MEMF(esp), boss_w = MEMF(esp + 8);\n"
        "        pk_hud_fit_boss_quad(&boss_x, &boss_w, MEMF(0x103E9DE8), MEMF(0x103E9DEC));\n"
        "        MEMF(esp) = boss_x;\n"
        "        MEMF(esp + 8) = boss_w;\n"
        "    }\n" + push
    )
    apply_engine_patches(directory, ((push, replacement),), "boss health ring")


def _hud_fit_quad(call_line, helper):
    """Adjust x and width already pushed for HUD::DrawQuad(Texture*, x, y, w, h, ...)."""
    return (
        "    {\n"
        "        float fit_x = MEMF(esp + 4), fit_w = MEMF(esp + 12);\n"
        f"        {helper}(&fit_x, &fit_w, MEMF(0x103E9DE8), MEMF(0x103E9DEC));\n"
        "        MEMF(esp + 4) = fit_x;\n"
        "        MEMF(esp + 12) = fit_w;\n"
        "    }\n"
        f"    {call_line}"
    )


def restore_engine_loading_sketch(directory):
    """Loading renders synchronously, before the published screen state updates."""
    line = "RECOMP_CALL(sub_1008B830); /* 0x1006A347: call 0x1008b830 */"
    fitted = _hud_fit_quad(line, "pk_hud_fit_slot")
    original = _hud_fit_anchor(line)
    found = 0
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        restored = text.replace(fitted, original)
        found += restored.count(original)
        if restored != text:
            path.write_text(restored, encoding="utf-8")
    if found != 1:
        raise SystemExit(f"loading sketch call missing or duplicated: {found}")


def wrap_engine_hud_fit(directory):
    """Fit native counter digits, map sketches and image-button art by screen.

    The boss ring has its own hook. Full-bleed plates are not patched: the slot
    helper ignores a virtual width of 900 or more, and the plate calls that
    follow the sketches are different addresses. 0x10040300 multiplies the same
    370.0 constant as the sketch and is left alone.

    MenuItemSlider::Render draws the lever (HUD/border/dzwigienka_duza, 45x59)
    at 0x10086140 with texW*sx by texH*sy. The opaque pixels sit on the texture
    center, and that center is the stretched rectangle's center, so the slot
    helper keeps the lever on the track. The end arrows and the tiled track are
    different calls and are left alone. HUDConfig CrossImage is MenuItemTypes
    .SliderImage (type 8, vtable 0x102B3890). Its render draws the slider, then
    the selected image at 0x10087137. The x formula cancels texW, so the
    stretched center is the intended center. ImageButtonEx (type 25, unused by
    the scripts) draws the same square art at 0x10087A71 centered on the item
    point. Neither hit test reads the fitted width.
    """
    restore_engine_loading_sketch(directory)
    right_calls = (
        "RECOMP_CALL(sub_1008B830); /* 0x1003F200: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1003F266: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1003F2CD: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1003F334: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1003F39A: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1003F401: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008C5F0); /* 0x1003F46E: call 0x1008c5f0 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1003F4DA: call 0x1008b830 */",
    )
    slot_calls = (
        "RECOMP_CALL(sub_1008B830); /* 0x10044A50: call 0x1008b830 */",
        # Slider lever. Both the plain and tinted branches join at this call.
        "RECOMP_CALL(sub_1008B830); /* 0x10086140: call 0x1008b830 */",
        # SliderImage preview (HUDConfig CrossImage). Center already cancels texW.
        "RECOMP_CALL(sub_1008B830); /* 0x10087137: call 0x1008b830 */",
        # ImageButtonEx preview, already centered on the item point.
        "RECOMP_CALL(sub_1008B830); /* 0x10087A71: call 0x1008b830 */",
    )
    # Image-button draws chop to the same ints the hit test stores.
    image_calls = (
        "RECOMP_CALL(sub_1008B830); /* 0x10066446: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x100664FD: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x1006660E: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x100666B3: call 0x1008b830 */",
        "RECOMP_CALL(sub_1008B830); /* 0x100667FA: call 0x1008b830 */",
    )
    checkbox = (
        (
            "_st[0] *= (double)*(float*)ADDR(esi + 0xE0); /* 0x10065177: fmul dword ptr [esi + 0xe0] */",
            "_st[0] *= (double)*(float*)ADDR(esi + 0xE4); /* 0x10065177: fmul dword ptr [esi + 0xe0] */",
        ),
        (
            "_st[0] *= (double)*(float*)ADDR(esi + 0xE0); /* 0x10065391: fmul dword ptr [esi + 0xe0] */",
            "_st[0] *= (double)*(float*)ADDR(esi + 0xE4); /* 0x10065391: fmul dword ptr [esi + 0xe0] */",
        ),
    )
    patches = [(_hud_fit_anchor(line), _hud_fit_quad(line, "pk_hud_fit_right")) for line in right_calls]
    patches += [(_hud_fit_anchor(line), _hud_fit_quad(line, "pk_hud_fit_slot")) for line in slot_calls]
    patches += [(_hud_fit_anchor(line), _hud_fit_quad(line, "pk_hud_fit_slot_px")) for line in image_calls]
    patches += list(checkbox)
    patches += [
        ("void sub_1003F010(void) {", '#include "hud_fit.h"\n\nvoid sub_1003F010(void) {'),
        ("void sub_10044860(void) {", '#include "hud_fit.h"\n\nvoid sub_10044860(void) {'),
        ("void sub_1006A250(void) {", '#include "hud_fit.h"\n\nvoid sub_1006A250(void) {'),
        ("void sub_10085E90(void) {", '#include "hud_fit.h"\n\nvoid sub_10085E90(void) {'),
    ]
    apply_engine_patches(directory, patches, "HUD quad fit")
    _wrap_image_button_hit(directory)


# C99 has no implicit declaration. The prototype has to be in the wrapper.
_IMAGE_HIT_RAW = "void sub_100662F0(void) {"
_IMAGE_HIT_WRAP = (
    '#include "hud_fit.h"\n\n'
    "void sub_100662F0_lifted(void);\n\n"
    "void sub_100662F0(void) {\n"
    "    uint32_t pk_item = g_ecx;\n"
    "    int32_t pk_saved_x = 0, pk_saved_w = 0;\n"
    "    int pk_fitted = 0;\n"
    "    if (pk_item && MEM32(pk_item) == 0x102B1FE0u) {\n"
    "        float pk_fit_x = (float)(int32_t)MEM32(pk_item + 0x74);\n"
    "        float pk_fit_w = (float)(int32_t)MEM32(pk_item + 0xD8);\n"
    "        pk_saved_x = (int32_t)pk_fit_x;\n"
    "        pk_saved_w = (int32_t)pk_fit_w;\n"
    "        pk_hud_fit_slot_px(&pk_fit_x, &pk_fit_w, MEMF(0x103E9DE8), MEMF(0x103E9DEC));\n"
    "        MEM32(pk_item + 0x74) = (uint32_t)(int32_t)pk_fit_x;\n"
    "        MEM32(pk_item + 0xD8) = (uint32_t)(int32_t)pk_fit_w;\n"
    "        pk_fitted = 1;\n"
    "    }\n"
    "    sub_100662F0_lifted();\n"
    "    if (pk_fitted) {\n"
    "        MEM32(pk_item + 0x74) = (uint32_t)pk_saved_x;\n"
    "        MEM32(pk_item + 0xD8) = (uint32_t)pk_saved_w;\n"
    "    }\n"
    "}\n\n"
    "void sub_100662F0_lifted(void) {"
)
# First wrap omitted the prototype. Replace that exact block if it is still present.
_IMAGE_HIT_WRAP_IMPLICIT = _IMAGE_HIT_WRAP.replace(
    "void sub_100662F0_lifted(void);\n\n", "", 1
)
_IMAGE_HIT_WRAP_LOCAL_ECX = _IMAGE_HIT_WRAP.replace(
    "uint32_t pk_item = g_ecx;", "uint32_t pk_item = ecx;", 1
)


def _wrap_image_button_hit(directory):
    found = 0
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        if _IMAGE_HIT_WRAP in text:
            found += 1
            continue
        if _IMAGE_HIT_WRAP_LOCAL_ECX in text:
            path.write_text(text.replace(_IMAGE_HIT_WRAP_LOCAL_ECX, _IMAGE_HIT_WRAP, 1), encoding="utf-8")
            print(f"corrected image-button hit register in {path.name}", flush=True)
            found += 1
            continue
        if _IMAGE_HIT_WRAP_IMPLICIT in text:
            path.write_text(text.replace(_IMAGE_HIT_WRAP_IMPLICIT, _IMAGE_HIT_WRAP, 1), encoding="utf-8")
            print(f"wrapped image-button hit in {path.name}", flush=True)
            found += 1
            continue
        if text.count(_IMAGE_HIT_RAW) == 1:
            path.write_text(text.replace(_IMAGE_HIT_RAW, _IMAGE_HIT_WRAP, 1), encoding="utf-8")
            print(f"wrapped image-button hit in {path.name}", flush=True)
            found += 1
    if found != 1:
        raise SystemExit(f"image-button hit wrap missing or duplicated: {found}")


def _hud_fit_anchor(call_line):
    return "    " + call_line


def wrap_engine_hud_rotation(directory):
    """Route HUD.DrawQuadRotated through a pixel-space version of the shared quad draw."""
    signature = "void sub_1008F3C0(void) {"
    aspect_store = (
        "    { float _v = (float)fp_pop(); *(float*)ADDR(esp + 0x34) = _v; }"
        " /* 0x1008F41C: fstp dword ptr [esp + 0x34] */"
    )
    rotation = (
        "    RECOMP_CALL(sub_10001D80); /* 0x1008FC2E: call 0x10001d80 */\n"
        "    RECOMP_FLAGS_IN();"
    )
    lua_call = "    RECOMP_CALL(sub_1008F3C0); /* 0x10127319: call 0x1008f3c0 */"
    patches = (
        (signature, (
            "static void draw_rotated_quad(int hud_pixel_space);\n\n"
            "void sub_1008F3C0(void) { draw_rotated_quad(0); }\n"
            "void pk_hud_draw_rotated_quad(void) { draw_rotated_quad(1); }\n\n"
            "static void draw_rotated_quad(int hud_pixel_space) {"
        )),
        # Reuse the engine's 0.75 * viewport width / height before ESP moves.
        (aspect_store, aspect_store + "\n    const float hud_aspect = MEMF(esp + 0x34);"),
        (rotation, rotation + (
            "\n    if (hud_pixel_space && hud_aspect > 0.0f) {\n"
            "        /* Compensate for the X scale around the row-vector rotation. */\n"
            "        MEMF(eax + 4) *= hud_aspect;\n"
            "        MEMF(eax + 16) /= hud_aspect;\n"
            "    }"
        )),
        (lua_call, (
            "    extern void pk_hud_draw_rotated_quad(void);\n"
            "    RECOMP_CALL(pk_hud_draw_rotated_quad); /* 0x10127319: call 0x1008f3c0 */"
        )),
    )
    apply_engine_patches(directory, patches, "HUD rotation")


def wrap_engine_chapter_map_labels(directory):
    """Keep map labels proportional, positioned in the artwork's 1024x768 grid."""
    map_labels = "void sub_100438D0(void) {"
    font_draw = "void sub_1008D5C0(void) {"
    font_size = "    { g_st_i64[0] = 0; /* invalidate FILD shadow */ _st[0] *= _st[1]; /* 0x10090D03: fmul st(1) */ }"
    line_height = "    RECOMP_FLAGS_IN();\n    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);\n    ebx = 0; /* 0x100439D8: xor ebx, ebx */"
    glyph_scales = "L_1008D9F9:\n    _flag_a = (uint32_t)(0); _flag_b = (uint32_t)(0);"
    newline_advance = "    eax = MEM32(eax); /* 0x1008DA33: mov eax, dword ptr [eax] */"
    patches = (
        (map_labels, (
            "void sub_100438D0_lifted(void);\n"
            "void sub_100438D0(void) {\n"
            "    extern _Thread_local int pk_chapter_map_labels;\n"
            "    ++pk_chapter_map_labels;\n"
            "    sub_100438D0_lifted();\n"
            "    --pk_chapter_map_labels;\n"
            "}\n\n"
            "void sub_100438D0_lifted(void) {"
        )),
        (font_draw, "_Thread_local int pk_chapter_map_labels;\n\n" + font_draw),
        # The font selector normally scales the requested size by the mean of W/1024
        # and H/768. Keep the reference font so its metrics are only scaled once.
        (font_size, "    if (!pk_chapter_map_labels) {\n" + font_size + "\n    }"),
        (line_height, line_height.replace(
            "    _flag_a", "    eax = (uint32_t)(int32_t)((int32_t)eax * (MEMF(0x103E9DEC) / 768.0f));\n    _flag_a", 1
        )),
        (glyph_scales, glyph_scales.replace(
            "    _flag_a",
            "    if (pk_chapter_map_labels) {\n"
            "        MEMF(esp + 0x34) *= MEMF(0x103E9DEC) / 768.0f;\n"
            "        MEMF(esp + 0x2C) *= MEMF(0x103E9DEC) / 768.0f;\n"
            "    }\n"
            "    _flag_a", 1
        )),
        (newline_advance, newline_advance + (
            "\n    if (pk_chapter_map_labels)\n"
            "        eax = (uint32_t)(int32_t)((int32_t)eax * (MEMF(0x103E9DEC) / 768.0f));"
        )),
    )
    # Upgrade existing generated code as well as a fresh lift.
    glyph_patch = patches[4][1]
    legacy = glyph_patch.replace(
        "MEMF(esp + 0x34) *= MEMF(0x103E9DEC) / 768.0f;",
        "MEMF(esp + 0x34) *= MEMF(0x103E9DE8) / 1024.0f;",
    )
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        if legacy in text:
            path.write_text(text.replace(legacy, glyph_patch), encoding="utf-8")
    apply_engine_patches(directory, patches, "chapter map labels")


def apply_engine_patches(directory, patches, description):
    found = dict.fromkeys((old for old, _ in patches), 0)
    for path in sorted(directory.glob("functions_*.c")):
        original = path.read_text(encoding="utf-8")
        text = original
        for old, new in patches:
            count = text.count(new)
            if not count:
                count = text.count(old)
                if count == 1:
                    text = text.replace(old, new, 1)
            found[old] += count
        if text != original:
            path.write_text(text, encoding="utf-8")
            print(f"wrapped {description} in {path.name}", flush=True)
    invalid = [old for old, n in found.items() if n != 1]
    if invalid:
        raise SystemExit(f"{description} patch sites missing or duplicated: {invalid}")


def wrap_engine_scopes(directory):
    """Let the host scope unchanged lifted bodies to their guest arguments."""
    remaining = dict(ENGINE_SCOPES)
    for path in sorted(directory.glob("functions_*.c")):
        original = path.read_text(encoding="utf-8")
        text = original
        for func, hook in tuple(remaining.items()):
            lifted = f"void {func}_lifted(void) {{"
            if lifted in text:
                del remaining[func]
                continue
            signature = f"void {func}(void) {{"
            if signature not in text:
                continue
            text = text.replace(signature, (
                f"void {func}(void) {{\n"
                f"    extern void {hook}(void);\n"
                f"    {hook}();\n"
                f"}}\n\n{lifted}"), 1)
            del remaining[func]
        if text != original:
            path.write_text(text, encoding="utf-8")
            print(f"wrapped scoped engine entries in {path.name}", flush=True)
    if remaining:
        raise SystemExit(f"engine scopes missing: {', '.join(remaining)}")


def wrap_engine_menu(directory):
    """Run the small Android cursor adjustment around PainMenu::Render."""
    func = "sub_1004F880"
    found = 0
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        lifted = f"void {func}_lifted(void) {{"
        if lifted in text:
            found += text.count(lifted)
            continue
        signature = f"void {func}(void) {{"
        count = text.count(signature)
        if not count:
            continue
        if count != 1:
            raise SystemExit(f"{path.name}: {signature} occurs {count} times")
        updated = text.replace(signature, (
            f"void {func}_lifted(void);\n"
            f"void {func}(void) {{\n"
            "    extern void pk_menu_render_before(void), pk_menu_render_after(void);\n"
            "    pk_menu_render_before();\n"
            f"    {func}_lifted();\n"
            "    pk_menu_render_after();\n"
            "}\n\n"
            f"void {func}_lifted(void) {{"), 1)
        path.write_text(updated, encoding="utf-8")
        print(f"wrapped menu render in {path.name}", flush=True)
        found += 1
    if found != 1:
        raise SystemExit(f"engine menu render wrap missing or duplicated: {func} {found}")


def wrap_engine_native(directory, wraps=NATIVE_WRAPS):
    """Each wrapper tries its native body first; the lifted body is the fallback.

    A relift rewrites the bodies; this runs again after it (idempotent).
    """
    found = {func: 0 for func, _hook in wraps}
    for path in sorted(directory.glob("functions_*.c")):
        text = path.read_text(encoding="utf-8")
        updated = text
        for func, hook in wraps:
            lifted = f"void {func}_lifted(void) {{"
            if lifted in updated:
                found[func] += updated.count(lifted)
                continue
            signature = f"void {func}(void) {{"
            count = updated.count(signature)
            if count == 0:
                continue
            if count != 1:
                raise SystemExit(f"{path.name}: {signature} occurs {count} times")
            updated = updated.replace(signature, (
                f"void {func}_lifted(void);\n"
                f"void {func}(void) {{\n"
                f"    extern int {hook}(void);\n"
                f"    if ({hook}()) return;\n"
                f"    {func}_lifted();\n"
                f"}}\n\n"
                f"void {func}_lifted(void) {{"), 1)
            found[func] += 1
        if updated != text:
            path.write_text(updated, encoding="utf-8")
            print(f"wrapped native entries in {path.name}", flush=True)
    missing = [name for name, n in found.items() if n != 1]
    if missing:
        raise SystemExit(f"engine native wrap missing or duplicated: {missing} {found}")


def switch_data(pe, info, raw, jump_tables):
    """Relocated code pointers that are switch data, not entries.

    MSVC keeps jump tables and their byte index tables in .text. Their relocated addresses
    and arms look like code pointers, but a table decodes to garbage that runs into the next
    function, and the arms are already blocks of the function that owns the switch. Arms of a
    table the decoder does not resolve stay candidates: they are reached through dispatch.
    """
    base = pe.OPTIONAL_HEADER.ImageBase
    decoder = BoundedDisassembler(raw, info.image_base, info.sections, jump_tables=jump_tables)
    drop = set()
    for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for relocation in block.entries:
            if relocation.type != 3 or not code_address(pe, base + relocation.rva):
                continue
            head = pe.get_data(relocation.rva - 3, 7)
            if len(head) != 7:
                continue
            table = struct.unpack_from("<I", head, 3)[0]
            if not code_address(pe, table):
                continue
            if head[:2] == b"\xff\x24" and head[2] & 0xC7 == 0x85:  # jmp [index*4 + table]
                decoder._windows, decoder._start = 0, base + relocation.rva - 3
                jump = next(iter(decoder.disassemble_at(decoder._start, max_bytes=7)), None)
                arms = decoder.jump_table_targets(jump) if jump is not None and jump.is_jump else []
                if arms:
                    drop.add(table)
                    drop.update(arms)
            elif head[:2] == b"\x0f\xb6" and head[2] & 0xC0 == 0x80 or (
                    head[1] == 0x8A and head[2] & 0xC0 == 0x80):  # movzx r32 / mov r8, [index + table]
                drop.add(table)
    return drop


def prune_unreachable(spec, pe, decoder, imports, functions, roots):
    """Keep the functions the port can reach (spec "prune"); the rest is not emitted.

    D3Dev.dll is the original Direct3D 9 renderer: its device class, the hardware-class
    compatibility levels down to Direct3D 7/8-class cards, and a statically linked D3DX
    (HLSL compiler, effects, texture loaders). The native renderer replaces CreateDevice and
    both device vtables right after the original constructor, so most of the image never runs.
    Reachability follows direct calls and jumps, every relocated pointer inside a kept body,
    and pointers in a window of data behind each referenced data address (vtables, EH tables,
    CRT initializer arrays), never into the tables "dead" names. A pruned address that is
    reached anyway stops the game with void_lift_trap and that address.
    """
    prune = spec.get("prune")
    if not prune:
        return functions
    base = pe.OPTIONAL_HEADER.ImageBase
    relocs = sorted(base + entry.rva for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", [])
                    for entry in block.entries if entry.type == 3)
    dead = sorted(int(a, 0) for a in prune.get("dead", []))
    window = int(prune.get("window", "0x200"), 0)

    def dword(address):
        raw = decoder.read_bytes(address, 4)
        return struct.unpack("<I", raw)[0] if raw is not None and len(raw) == 4 else None

    owner, refs = {}, {}
    for address in sorted(functions):
        function = decoder.disassemble_function(address, imports)
        complete_eh_owner(decoder, function, imports)
        instructions = {i.address: i for b in function.blocks.values() for i in b.instructions}
        out = set(function_dispatch_targets(function))
        for instruction in instructions.values():
            owner.setdefault(instruction.address, address)
            index = bisect_left(relocs, instruction.address)
            while index < len(relocs) and relocs[index] < instruction.end_address:
                value = dword(relocs[index])
                if value is not None:
                    out.add(value)
                index += 1
        refs[address] = out

    def data_pointers(address, depth, seen):
        if (address, depth) in seen or address in dead:
            return
        seen.add((address, depth))
        stop = address + window
        following = bisect_left(dead, address + 1)
        if following < len(dead):
            stop = min(stop, dead[following])
        index = bisect_left(relocs, address)
        while index < len(relocs) and relocs[index] < stop:
            value = dword(relocs[index])
            index += 1
            if value is None:
                continue
            if decoder.is_code_address(value):
                yield value
            elif depth > 0:
                yield from data_pointers(value, depth - 1, seen)

    keep, pending, seen = set(), [], set()

    def reach(value):
        target = value if value in functions else owner.get(value)
        if target is not None and target not in keep:
            keep.add(target)
            pending.append(target)
        elif target is None and value is not None and not decoder.is_code_address(value):
            for pointer in data_pointers(value, 3, seen):
                reach(pointer)

    for root in sorted(roots):
        reach(root)
    for root in prune.get("roots", []):
        reach(int(root, 0))
    for table in prune.get("tables", []):
        for pointer in data_pointers(int(table, 0), 0, seen):
            reach(pointer)
    while pending:
        for value in sorted(refs[pending.pop()]):
            reach(value)
    print(f'{spec["name"]}: keeping {len(keep)} of {len(functions)} functions (prune)', flush=True)
    return {address: functions[address] for address in sorted(keep)}


def lift_spec(spec):
    directory = ROOT / "generated" / spec["name"]
    directory.mkdir(parents=True, exist_ok=True)
    write_json(directory / "report.json", {"status": "GENERATING"})
    binary, image_hash = prepare(spec)
    pe = pefile.PE(str(binary))
    roots, candidates = metadata_roots(pe)
    data = switch_data(pe, analyze_pe(str(binary)), binary.read_bytes(), module_jump_tables(spec)) - roots
    print(f'{spec["name"]}: {len(roots)} metadata roots, {len(candidates)} candidates, '
          f'{len(candidates & data)} of them switch data', flush=True)
    candidates -= data
    info, imports, decoder, functions, rejected = collect_functions(
        binary, [], roots, label=spec["file"], compact=True, pointer_entries=(),
        jump_tables=module_jump_tables(spec), optional_entries=candidates)
    for module in getattr(pe, "DIRECTORY_ENTRY_DELAY_IMPORT", []):
        for symbol in module.imports:
            imports[symbol.address] = (module.dll.decode(),
                symbol.name.decode() if symbol.name else f"#{symbol.ordinal}")
    exports = {pe.OPTIONAL_HEADER.ImageBase + e.address for e in getattr(
        getattr(pe, "DIRECTORY_ENTRY_EXPORT", None), "symbols", []) if not e.forwarder}
    whole = len(functions)
    functions = prune_unreachable(spec, pe, decoder, imports, functions, roots | exports)
    if len(functions) != whole:
        # Stale chunks of an earlier, unpruned lift must not stay in the build.
        for stale in directory.glob("functions_*.c"):
            stale.unlink()
    report = emit_functions(directory, imports, decoder, functions,
                            label=spec["file"], header_name="functions.h", chunk_prefix="functions")
    report.update(status="GENERATED", module=spec["file"],
                  original_sha256=spec["sha256"], image_sha256=image_hash,
                  image_base=hex(info.image_base), entry_rva=hex(info.entry_point_rva),
                  metadata_roots=len(roots), rejected_entries=rejected,
                  dispatch_entries=[hex(a) for a in sorted(functions)])
    write_json(directory / "report.json", report)
    pe.close()
    print(f'{spec["name"]}: {report["functions"]} functions, traps {len(report["functions_containing_traps"])}',
          flush=True)
    if spec["name"] == "engine":
        wrap_engine_zlib(directory)
        wrap_engine_solver(directory)
        wrap_engine_stdio(directory)
        wrap_engine_native(directory)
        wrap_engine_input(directory)
        wrap_engine_prefetch(directory)
        wrap_engine_guards(directory)
    if spec["name"] == "mssmp3":
        wrap_engine_native(directory, MSSMP3_WRAPS)


def main():
    specs = json.loads((ROOT / "config/modules.json").read_text(encoding="utf-8"))["modules"]
    if sys.argv[1:] == ["--wrap-engine"]:
        # Apply the native wrappers to the generated Engine.dll code without a relift.
        directory = ROOT / "generated" / "engine"
        wrap_engine_zlib(directory)
        wrap_engine_solver(directory)
        wrap_engine_stdio(directory)
        wrap_engine_native(directory)
        wrap_engine_input(directory)
        wrap_engine_prefetch(directory)
        wrap_engine_guards(directory)
        wrap_engine_native(ROOT / "generated" / "mssmp3", MSSMP3_WRAPS)
        return
    only = set(sys.argv[1:])
    for spec in specs:
        if only and spec["name"] not in only:
            continue
        lift_spec(spec)
    merge_dispatch(specs)


if __name__ == "__main__":
    main()
