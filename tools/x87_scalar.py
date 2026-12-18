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
_FN = re.compile(br"(?m)^void (sub_[0-9A-Fa-f]+)\(void\) \{")
_KEEP = re.compile(
    br"fp_push|fp_pop|fp_xch|fp_push_i64|_st\[|g_st_i64\[|void_fpu_|_fpu_cmp|FPU_"
    br"|lift32_|fp_occupy|RECOMP_EH_ENTER|RECOMP_MSVC_SETJMP|RECOMP_SETJMP|CPUID\(|RECOMP_RET_JUMP\("
)


def _integer_body(body: bytes) -> bytes:
    body = body.replace(b"RECOMP_REGS_LOCALS", b"RECOMP_REGS_LOCALS_INT")
    body = body.replace(b"RECOMP_REGS_OUT()", b"RECOMP_REGS_OUT_INT()")
    body = body.replace(b"RECOMP_REGS_IN()", b"RECOMP_REGS_IN_INT()")
    body = body.replace(b"RECOMP_ITAIL(", b"RECOMP_ITAIL_INT(")
    body = body.replace(b"RECOMP_ICALL(", b"RECOMP_ICALL_INT(")
    body = body.replace(b"RECOMP_CALL(", b"RECOMP_CALL_INT(")
    body = body.replace(b"RECOMP_BACKEDGE()", b"RECOMP_BACKEDGE_INT()")
    return body


def rewrite(data: bytes) -> bytes:
    matches = list(_FN.finditer(data))
    if not matches:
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
            body = _SI.sub(br"l_si\1", _ST.sub(br"l_st\1", body))
        else:
            body = _integer_body(body)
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
