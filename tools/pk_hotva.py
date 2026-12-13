"""Map hot PCs of a line-table twin back to guest instructions.

    python tools/pk_hotva.py --lib build/r4/r4p-lines-libpainkiller.so 0x4324fc 0x4336d0

For each address: llvm-symbolizer gives the innermost function and the line of
the lifted C (`<stdin>:<line>`, the build compiles the rewritten source from a
pipe). The line indexes the same build-time rewrites of the
generated/engine/functions_*.c that defines the function; the nearest
`/* 0xVA: ... */` comment above it names the guest instruction.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import x87_precision  # noqa: E402
import x87_scalar  # noqa: E402
import script_recovery  # noqa: E402
import engine_files  # noqa: E402

NDK_BIN = Path.home() / "AppData/Local/Android/Sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/windows-x86_64/bin"
_sources = {}


def source_of(func):
    if func in _sources:
        return _sources[func]
    pat = re.compile(rb"^[^\n;]*\b" + re.escape(func.encode()) + rb"\([^;]*$", re.M)
    for path in sorted((ROOT / "generated/engine").glob("functions_*.c")):
        raw = path.read_bytes()
        raw = x87_scalar.rewrite(x87_precision.rewrite(raw))
        raw = engine_files.rewrite(script_recovery.rewrite(raw))
        if func.encode() + b"(" in raw and pat.search(raw):
            text = raw.decode("utf-8", "replace").split("\n")
            _sources[func] = (path.name, text)
            return _sources[func]
    _sources[func] = None
    return None


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--lib", required=True)
    p.add_argument("--context", type=int, default=2, help="lifted C lines to print around the hit")
    p.add_argument("addresses", nargs="+")
    a = p.parse_args()
    stdin = "".join(f"{x}\n" for x in a.addresses)
    out = subprocess.run([str(NDK_BIN / "llvm-symbolizer.exe"), "--obj", a.lib, "--inlining"],
                         input=stdin, capture_output=True, text=True, check=True).stdout
    blocks = out.strip().split("\n\n")
    for addr, block in zip(a.addresses, blocks):
        lines = block.split("\n")
        func, loc = lines[0], lines[1] if len(lines) > 1 else "?"
        m = re.search(r":(\d+)(?::\d+)?$", loc)
        print(f"== {addr} {func} {loc}")
        found = source_of(func) if m else None
        if not found:
            print("   (no generated source)")
            continue
        name, text = found
        n = int(m.group(1))
        va = None
        for i in range(n - 1, max(0, n - 400), -1):
            c = re.search(r"/\* (0x[0-9A-Fa-f]+): ([^*]*)\*/", text[i])
            if c:
                va = c
                break
        print(f"   {name}:{n}  guest {va.group(1) if va else '?'}  {va.group(2).strip() if va else ''}")
        for i in range(max(0, n - 1 - a.context), min(len(text), n + a.context)):
            print(f"   {'>' if i == n - 1 else ' '} {text[i].strip()[:150]}")


if __name__ == "__main__":
    main()
