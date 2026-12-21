"""Rewrite generated bodies for -DRECOMP_X87_SCALAR.

Constant slots _st[0] and g_st_i64[0] become the locals l_st0 and l_si0.
A function that never touches the x87 file, and whose EH/setjmp macros do not
reload it, drops the 16-slot copy: its prologue, calls, indirect calls and
yields use the INT variants. An x87 caller still publishes the scalars before
the call, so the globals stay the architectural state while the integer frame
runs.
"""
import re
import sys
from pathlib import Path

_ST = re.compile(br"(?<![A-Za-z0-9_])_st\[([0-7])\]")
_SI = re.compile(br"(?<![A-Za-z0-9_])g_st_i64\[([0-7])\]")
_STATUS = re.compile(br"\b(g_fpu_sw|void_fpu_cmp|_fpu_cmp)\b")
_UNSEQUENCED_POP = re.compile(
    br"(?:_st\[[0-7]\]|g_st_i64\[[0-7]\])\s*(?:\+=|-=|\*=|/=|=)[^;]*\bfp_pop\s*\("
)
_FN = re.compile(br"(?m)^void (sub_[0-9A-Fa-f]+)\(void\) \{")
_KEEP = re.compile(
    br"fp_push|fp_pop|fp_xch|fp_push_i64|_st\[|g_st_i64\[|void_fpu_|_fpu_cmp|FPU_"
    br"|lift32_(?!(?:divide|imul|signed|read|write|mmx_pmaxsw)\b)|fp_occupy"
    br"|RECOMP_EH_ENTER|RECOMP_MSVC_SETJMP|RECOMP_SETJMP|CPUID\(|RECOMP_RET_JUMP\("
)
_EMPTY_ENTRY = {b"sub_101D6530"}


def _scalar_body(body: bytes) -> bytes:
    if _UNSEQUENCED_POP.search(body):
        raise ValueError("x87 payload assignment containing fp_pop requires a sequenced lowering")
    body = _SI.sub(br"RECOMP_SI(\1)", _ST.sub(br"RECOMP_ST(\1)", body))
    return _STATUS.sub(lambda m: b"l_sw" if m[1] == b"g_fpu_sw" else b"l_fcmp", body)


def _integer_body(body: bytes) -> bytes:
    body = body.replace(b"RECOMP_REGS_LOCALS", b"RECOMP_REGS_LOCALS_INT")
    body = body.replace(b"RECOMP_REGS_OUT()", b"RECOMP_REGS_OUT_INT()")
    body = body.replace(b"RECOMP_REGS_IN()", b"RECOMP_REGS_IN_INT()")
    body = body.replace(b"RECOMP_ITAIL(", b"RECOMP_ITAIL_INT(")
    body = body.replace(b"RECOMP_ICALL(", b"RECOMP_ICALL_INT(")
    body = body.replace(b"RECOMP_CALL(", b"RECOMP_CALL_INT(")
    body = body.replace(b"RECOMP_BACKEDGE()", b"RECOMP_BACKEDGE_INT()")
    return body


def _empty_entry_versions(name: bytes, body: bytes) -> bytes:
    # This hot leaf normally enters with an empty file at physical TOP zero.
    # Keep the complete general body for every other architectural state.
    end = body.find(b"\n}")
    if end < 0:
        raise ValueError("missing function end for empty-entry specialization")
    code, tail = body[:end+2], body[end+2:]
    if code.count(b"RECOMP_REGS_LOCALS") != 1:
        raise ValueError("unexpected prologue for empty-entry specialization")
    fast = code.replace(b"RECOMP_REGS_LOCALS", b"RECOMP_REGS_LOCALS\n    l_tw = 0xffff; l_top = 0; l_ptop = 0;", 1)
    return (b"static void " + name + b"_empty(void) {" + fast + b"\n" +
            b"static void " + name + b"_general(void) {" + code + b"\n" +
            b"void " + name + b"(void) {\n" +
            b"    if (g_fpu_tw == 0xffff && g_fp_top == 0 && g_fpu_top_bias == 0)\n" +
            b"        " + name + b"_empty();\n    else " + name + b"_general();\n}\n" + tail)


def rewrite(data: bytes) -> bytes:
    matches = list(_FN.finditer(data))
    if not matches:
        if b"RECOMP_REGS_LOCALS" in data:
            return _scalar_body(data)
        return _SI.sub(br"l_si\1", _ST.sub(br"l_st\1", data))
    out = []
    out.append(_SI.sub(br"l_si\1", _ST.sub(br"l_st\1", data[:matches[0].start()])))
    for index, match in enumerate(matches):
        start = match.start()
        end = matches[index + 1].start() if index + 1 < len(matches) else len(data)
        chunk = data[start:end]
        body_at = match.end() - start
        head, body = chunk[:body_at], chunk[body_at:]
        if _KEEP.search(body) or b"RECOMP_REGS_LOCALS" not in body:
            body = (_scalar_body(body) if b"RECOMP_REGS_LOCALS" in body else
                    _SI.sub(br"l_si\1", _ST.sub(br"l_st\1", body)))
        else:
            body = _integer_body(body)
        if match[1] in _EMPTY_ENTRY:
            out.append(_empty_entry_versions(match[1], body))
            continue
        out.append(head)
        out.append(body)
    return b"".join(out)


def main(argv):
    if len(argv) != 3:
        print("usage: x87_scalar.py INPUT OUTPUT", file=sys.stderr)
        return 2
    src = Path(argv[1]).read_bytes()
    Path(argv[2]).write_bytes(rewrite(src))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
