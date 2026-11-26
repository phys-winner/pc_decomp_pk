"""Instrument guest memory destinations and floating loads in the Android trace build."""
import re

_INSN = re.compile(rb"/\* (0x[0-9A-Fa-f]{8}): ([^\n]*?) \*/")
_CALL = re.compile(rb"\bRECOMP_(?:I?CALL(?:_P|_INT)?|SETJMP_CALL|MSVC_SETJMP)\([^\n]*?\);")
_COMMENT = re.compile(rb"/\*[^\n]*?\*/")
# Balanced address expressions, including the signed bit indices in BTS.
_EXPR = rb"[^()\r\n]*"
for _ in range(5):
    _EXPR = rb"(?:[^()\r\n]|\(" + _EXPR + rb"\))*"
_MEM = rb"(?:MEM(?P<bits>8|16|32|64)\(|\*\((?P<fp>float|double)\*\)ADDR\()"
_ASSIGN = re.compile(_MEM + rb"(?P<addr>" + _EXPR
                     + rb")\) (?P<op>[-+*/&|^]?=) (?P<rhs>[^;\r\n]+);")
_POP = re.compile(rb"POP(16|32)\(esp, (MEM(?:16|32)\((" + _EXPR + rb")\))\);")
_PUSH = re.compile(rb"PUSH(16|32)\(esp, ([^;\n]+)\);")
_FILL = re.compile(rb"(memset|MEMSET16|MEMSET32)\(\(void\*\)ADDR\((" + _EXPR + rb")\), ([^;\n]+), _n\);")
_COPY = re.compile(rb"(memcpy|memmove|MEMCPY)\(\(void\*\)ADDR\((" + _EXPR +
                   rb")\), \((?:const )?void\*\)ADDR\((" + _EXPR + rb")\), ([^;\n]+)\);")
_XMM = re.compile(rb"xmm_st\((" + _EXPR + rb"), ([^;\n]+)\);")
_FP80 = re.compile(rb"fp_st80\(\(uint8_t\*\)ADDR\((" + _EXPR + rb")\), ([^;\n]+)\);")
_FPENV = re.compile(rb"(void_fpu_(save|stenv)32)\(\(uint32_t\)\((" + _EXPR + rb")\)\)")
_PUSHAD = re.compile(rb"PUSHAD\(\);")
_STORE = re.compile(rb"(\{ (?:float|double) _v = [^\n]*?= _v;)( \} /\* (0x[0-9A-Fa-f]+): fstp? (?:dword|qword) ptr)")
_OPERAND = re.compile(rb"(?:\*\((?P<fp>float|double)\*\)(?:&MEM(?:32|64)|ADDR)|"
                      rb"(?P<int>MEM(?:32|64))|(?P<xmm>xmm_ld)|"
                      rb"(?P<ext>fp_ld80)\(\(const uint8_t\*\)ADDR)"
                      rb"\((?P<addr>" + _EXPR + rb")\)(?(ext)\))")
_COMPARE = re.compile(rb"\b(FPU_CMP|SSE_COMI)\(([^,\r\n]+), ([^;\r\n]+?)\)(?=\s*;)")

_PRELUDE = b"""#include "pk_wtrace.h"
extern void pk_nan_report(unsigned va, double v, int size);
extern void pk_nan_probe(unsigned va, unsigned body, unsigned ret, unsigned argp);
extern void pk_nan_probe2(unsigned va, unsigned body, unsigned p1, unsigned p2);
extern void pk_nan_vprobe(unsigned va, unsigned body, unsigned vp, unsigned esp, unsigned esi,
                         unsigned edi, unsigned ebp);
#define PK_NANCHK(v, va) do { if (__builtin_expect((v) != (v), 0)) \
    pk_nan_report((va), (double)(v), (int)sizeof(v)); } while (0)
"""

# Start watching before initialization. The deleting destructor can return a
# body to the Havok pool without a Win32 HeapFree.
_BODY_ENTRY = {b"0x101FBE40": b"ecx", b"0x102071A0": b"ecx"}
_BODY_VTABLE = {b"0x101FBE56", b"0x101FBEB4", b"0x10206B04", b"0x102071B4"}
_BODY_FREE = {
    b"0x101F9E10": b"MEM32(esp + 4u)",  # Havok's pool/free vtable slot
    b"0x101FBEE0": b"esi",              # deleting destructor, alternate allocators
    b"0x10204A86": b"esi",
}
_HEAP_PUSH = {b"0x100ABC9F": b"ebp", b"0x100ACA0F": b"edi"}

# Independent x86 destination census. Memory operands of cmp, fld, bt, etc.
# are reads. Pushes and call return slots have an implicit memory destination.
_MEM_DST = set(b"""adc add and bts btr btc cmpxchg dec fist fistp fisttp fnsave
    fnstcw fnstenv fnstsw fsave fst fstcw fstenv fstp fstsw inc mov movnti
    neg not or pop rcl rcr rol ror sar sbb shl shld shr shrd sub xadd xor""".split())
_STRING_DST = set(b"movsb movsw stosb stosd stosw".split())
_STACK_DST = set(b"call enter push pushad pushal pushfd".split())
_COPY_STRING = {b"movsb", b"movsw", b"movsd", b"rep movsb", b"rep movsw", b"rep movsd"}
_X87_SRC = set(b"fld fadd fsub fsubr fmul fdiv fdivr fcom fcomp fucom fucomp".split())
_SSE_SRC = re.compile(
    rb"(?:mov[auhl]p[sd]|movs[sd]|"
    rb"(?:add|sub|mul|div|min|max|sqrt|rsqrt|rcp|andn?|or|xor|shuf|unpck[hl]|"
    rb"cmp[a-z]*|u?comi)[ps][sd]|cvt(?:ss|sd)(?:2ss|2sd|2si)|cvtt?s[sd]2si)$"
)
_SSE_STORE = set(b"movapd movaps movd movdqa movdqu movhpd movhps movlpd movlps movntdq "
                 b"movntpd movntps movq movsd movss movupd movups stmxcsr".split())


def reader(asm):
    mnemonic, _, operands = asm.partition(b" ")
    if b"[" not in operands:
        return None
    if mnemonic in _X87_SRC:
        width = {b"dword": 4, b"qword": 8, b"xword": 10, b"tbyte": 10}.get(operands.split()[0])
        if width:
            return mnemonic, width
    if b"xmm" in operands and b"[" in operands.partition(b",")[2] and _SSE_SRC.fullmatch(mnemonic):
        single = b"dword ptr" in operands or mnemonic.endswith(b"ps")
        return mnemonic, 4 if single else 8
    return None


def writer(asm):
    mnemonic, _, operands = asm.partition(b" ")
    prefix = b""
    if mnemonic in (b"lock", b"rep", b"repe", b"repne"):
        prefix = mnemonic + b" "
        mnemonic, _, operands = operands.partition(b" ")
    dst = operands.split(b",", 1)[0]
    if (mnemonic in _STACK_DST or mnemonic in _STRING_DST
            or mnemonic == b"xchg" and b"[" in operands
            or (mnemonic in _MEM_DST or mnemonic in _SSE_STORE or mnemonic.startswith(b"set")) and b"[" in dst):
        return prefix + mnemonic
    return None


def wrap(addr, size, va, kind, action):
    return b"PK_WTRACE_WRITE(%s, %s, %su, %s, %s);" % (addr, size, va, kind, action)


def instrument_load(chunk, va, op, width):
    code = _COMMENT.sub(lambda m: b" " * len(m[0]), chunk)
    edits = []
    for m in _OPERAND.finditer(code):
        addr = m["addr"]
        if m["xmm"]:
            value = b"PK_WNAN_LOAD_XMM(%s, %su, %d)" % (addr, va, 16 // width)
        elif m["ext"] and width == 10:
            value = b"PK_WNAN_LOAD80(%s, %su)" % (addr, va)
        elif m["fp"] or m["int"]:
            if (m["fp"] == b"float" or m["int"] == b"MEM32") and width == 4:
                macro = b"PK_WNAN_CONTROL32" if va == b"0x10206111" else b"PK_WNAN_LOAD32"
                value = b"%s(%s, %su)" % (macro, addr, va)
            elif (m["fp"] == b"double" or m["int"] == b"MEM64") and (width == 8 or op in (b"movlps", b"movhps")):
                value = b"PK_WNAN_LOAD64(%s, %su, %d)" % (addr, va, 8 // width)
            else:
                continue
            if m["fp"]:
                value = (b"sse_f32" if width == 4 else b"sse_f64") + b"(" + value + b")"
        else:
            continue
        edits.append((m.start(), m.end(), value))
    for start, end, value in reversed(edits):
        chunk = chunk[:start] + value + chunk[end:]
    if edits and op in (b"fcom", b"fcomp", b"fucom", b"fucomp", b"comiss", b"comisd", b"ucomiss", b"ucomisd"):
        # The comparison macros evaluate their operand up to three times.
        chunk = _COMPARE.sub(
            lambda m: b"({ __auto_type _wn_rhs = %s; %s(%s, _wn_rhs); })" % (m[3], m[1], m[2]),
            chunk,
        )
    return chunk, bool(edits)


def instrument(chunk, va, op, continuation):
    # Hide comments without moving offsets. BTS comments contain C syntax,
    # and string instructions can put their VA in the middle of the code.
    code = _COMMENT.sub(lambda m: b" " * len(m[0]), chunk)
    edits = []

    def replace(pattern, make):
        for match in pattern.finditer(code):
            edits.append((match.start(), match.end(), make(match)))

    def assignment(m):
        size = str(int(m["bits"]) // 8).encode() if m["bits"] else (b"4" if m["fp"] == b"float" else b"8")
        lhs = b"MEM" + m["bits"] + b"(_wt_addr)" if m["bits"] else b"*(" + m["fp"] + b"*)ADDR(_wt_addr)"
        action = lhs + b" " + m["op"] + b" " + m["rhs"]
        if op == b"lock dec":
            action = (b"uint32_t _wt_old = MEM32(_wt_addr); MEM32(_wt_addr) = _wt_old - 1u; "
                      b"PK_WTRACE_REF(" + va + b"u, NULL, _wt_addr, _wt_old, _wt_old - 1u)")
        elif op == b"lock xadd":
            action += b"; PK_WTRACE_REF(" + va + b"u, NULL, _wt_addr, _old, _sum)"
        string_copy = op in _COPY_STRING and m["rhs"].startswith(b"MEM")
        kind = b"WNAN_X87" if op.startswith(b"f") else b"WNAN_SSE" if op in _SSE_STORE else b"WNAN_INT"
        if string_copy:
            kind = b"WNAN_COPY"
        if m["bits"] == b"32" and m["op"] == b"=" and op not in (b"lock xadd", b"lock dec"):
            return b"PK_WTRACE_WRITE32(%s, %su, %s, %s, %s);" % (
                m["addr"], va, kind, b"esi" if string_copy else b"WNAN_NO_SOURCE", m["rhs"])
        if m["fp"] == b"float" and m["op"] == b"=":
            return b"PK_WTRACE_WRITE32(%s, %su, %s, WNAN_NO_SOURCE, sse_u32(%s));" % (
                m["addr"], va, kind, m["rhs"])
        if string_copy:
            return b"PK_WTRACE_COPY(%s, %s, %su, esi, %s);" % (m["addr"], size, va, action)
        return wrap(m["addr"], size, va, kind, action)

    replace(_ASSIGN, assignment)
    replace(_PUSH, lambda m: b"PK_WTRACE_PUSH(" + m[1] + b", " + va + b"u, " + m[2] + b");")
    replace(_POP, lambda m: b"{ uint32_t _wt_pop = POP" + m[1] + b"_VAL(esp); " +
            wrap(m[3], str(int(m[1]) // 8).encode(), va, b"WNAN_INT",
                 m[2].replace(b"(" + m[3] + b")", b"(_wt_addr)", 1) + b" = _wt_pop") + b" }")
    replace(_FILL, lambda m: b"PK_WTRACE_FILL(%s, %s, _n, %su, %s, %s((void*)ADDR(_wt_addr), _wt_fill, _n));" %
            (m[2], {b"memset": b"1", b"MEMSET16": b"2", b"MEMSET32": b"4"}[m[1]], va, m[3], m[1]))
    replace(_COPY, lambda m: b"PK_WTRACE_COPY(%s, %s, %su, %s, %s((void*)ADDR(_wt_addr), "
            b"(const void*)ADDR(_wt_src), _wt_span));" % (m[2], m[4], va, m[3], m[1]))
    replace(_XMM, lambda m: wrap(m[1], b"16", va, b"WNAN_SSE", b"xmm_st(_wt_addr, " + m[2] + b")"))
    replace(_FP80, lambda m: wrap(m[1], b"10", va, b"WNAN_X87", b"fp_st80((uint8_t*)ADDR(_wt_addr), " + m[2] + b")"))
    replace(_FPENV, lambda m: b"({ int _wt_ok; " +
            wrap(m[3], b"108" if m[2] == b"save" else b"28", va, b"WNAN_X87",
                 b"if (!(_wt_ok = " + m[1] + b"(_wt_addr))) _wt_span = 0") +
            b" _wt_ok; })")
    replace(_PUSHAD, lambda m: wrap(b"esp - 32u", b"32", va, b"WNAN_INT", m[0][:-1]))
    if op == b"call":
        replace(_CALL, lambda m: b"PK_WTRACE_CALL(" + va + b"u, " + continuation + b"u, " + m[0][:-1] + b");")

    if not edits:
        return chunk, False
    for start, end, value in sorted(edits, reverse=True):
        chunk = chunk[:start] + value + chunk[end:]
    return chunk, True


# Probes (round 4, gen 10): host calls inserted before a guest instruction of the trace build
# only. sub_102060D0 (rigid-body integrator; 0x1020610C is the first NaN store into a body under
# rocket fire): log, once per body, which of its inputs is NaN (pk_nan_probe, pk_native.c).
PROBES = (
    (0x102060E0, b"pk_nan_probe(0x102060D0u, esi, MEM32(ebp + 4u), ebp + 0xCu);"),
    # Velocity updaters of the same body class (vtables 0x102CAD28/0x102CADA0): v = (v + dt * invMass
    # * force + dt * impulse) * damping, copied to +0xE0..+0xFC. At entry: ecx = body, [esp+4] = a2
    # (float *dt), [esp+8] = a3 (sub_10205460/102055E0: float *impulse; the others: a float).
    (0x10205460, b"pk_nan_probe2(0x10205460u, ecx, MEM32(esp + 4u), MEM32(esp + 8u));"),
    (0x102055E0, b"pk_nan_probe2(0x102055E0u, ecx, MEM32(esp + 4u), MEM32(esp + 8u));"),
    (0x10205CE0, b"pk_nan_probe2(0x10205CE0u, ecx, MEM32(esp + 4u), 0u);"),
    (0x10206720, b"pk_nan_probe2(0x10206720u, ecx, MEM32(esp + 4u), MEM32(esp + 0xCu));"),
    # velocity setters vt[18]/vt[19]: at entry
    # ecx = body, [esp+4] = float *v. pk_nan_vprobe logs a NaN v with the host return chain.
    (0x10205080, b"pk_nan_vprobe(0x10205080u, ecx, MEM32(esp + 4u), esp, esi, edi, ebp);"),
    (0x102050A0, b"pk_nan_vprobe(0x102050A0u, ecx, MEM32(esp + 4u), esp, esi, edi, ebp);"),
)



def rewrite(data: bytes, coverage=None, gaps=None, loads=None) -> bytes:
    data = _STORE.sub(lambda m: m[1] + b" PK_NANCHK(_v, " + m[3] + b");" + m[2], data)
    matches = []
    for match in _INSN.finditer(data):
        # Some RMW instructions print their assembly on multiple C lines.
        if not matches or match[1] != matches[-1][1]:
            matches.append(match)
    if not matches:
        return data

    start = data.rfind(b"\n", 0, matches[0].start()) + 1
    out = [data[:start]]
    probes = {b"0x%08X" % va: stmt for va, stmt in PROBES}
    for i, match in enumerate(matches):
        nxt = matches[i + 1] if i + 1 < len(matches) else None
        end = data.rfind(b"\n", 0, nxt.start()) + 1 if nxt else len(data)
        va, asm = match.groups()
        chunk = data[start:end]
        read = reader(asm)
        if read:
            chunk, hooked = instrument_load(chunk, va, *read)
            if loads is not None:
                loads[read[0]][0] += 1
                loads[read[0]][1] += hooked
            if not hooked:
                if gaps is None:
                    raise ValueError(f"unhandled floating operand {va!r} {asm!r}")
                gaps.append((va, asm, chunk[:250]))
        op = writer(asm)
        if op:
            continuation = b"0"
            if op == b"call":
                diff = int(nxt[1], 16) - int(va, 16) if nxt else 0
                if asm.startswith(b"call 0x"):
                    diff = 5
                elif asm[5:] in (b"eax", b"ebx", b"ecx", b"edx", b"esi", b"edi", b"ebp", b"esp"):
                    diff = 2
                if 2 <= diff <= 15:
                    continuation = b"0x%08X" % (int(va, 16) + diff)
            chunk, hooked = instrument(chunk, va, op, continuation)
            if coverage is not None:
                coverage[op][0] += 1
                coverage[op][1] += hooked
            if not hooked:
                if gaps is None:
                    raise ValueError(f"unhandled guest destination {va!r} {asm!r}")
                gaps.append((va, asm, chunk[:250]))
        if va in probes:
            if va == b"0x102060E0":
                out.append(b"    PK_WTRACE_TEST(esi);\n")
            out.append(b"    " + probes[va] + b" /* pk-probe */\n")
        if va in _BODY_ENTRY:
            out.append(b"    pk_wtrace_body(" + _BODY_ENTRY[va] + b");\n")
        if va in _BODY_FREE:
            out.append(b"    pk_wtrace_pool_free(" + _BODY_FREE[va] + b");\n")
        if va in _HEAP_PUSH:
            out.append(b"    PK_WTRACE_HEAP(" + va + b"u, " + _HEAP_PUSH[va] + b");\n")
        if va in _BODY_VTABLE:
            newline = chunk.index(b"\n") + 1
            chunk = chunk[:newline] + b"    pk_wtrace_body(esi);\n" + chunk[newline:]
        out.append(chunk)
        start = end
    return _PRELUDE + b"".join(out)


if __name__ == "__main__":
    from collections import defaultdict
    from pathlib import Path

    import x87_precision
    import x87_scalar

    stores = defaultdict(lambda: [0, 0])
    loads = defaultdict(lambda: [0, 0])
    gaps = []
    for path in sorted(Path("generated").rglob("*.c")):
        rewrite(x87_scalar.rewrite(x87_precision.rewrite(path.read_bytes())), stores, gaps, loads)
    for name, counts in (("store", stores), ("load", loads)):
        print(f"{name} mnemonic            sites instrumented")
        for op, (sites, hooked) in sorted(counts.items()):
            print(f"{op.decode():20s} {sites:9d} {hooked:12d}")
        print(f"{'total':20s} {sum(x[0] for x in counts.values()):9d} {sum(x[1] for x in counts.values()):12d}")
    for gap in gaps:
        print(*gap)
    raise SystemExit(bool(gaps))
