"""Inline-aware attribution of a simpleperf profile of the game thread (development only).

tools/pk_profile.py pulls <out>.data; its report counts a sample for the outer function
only, so a lifted function that inlined its callees looks hot by itself. This script
reads the samples per address (host simpleperf, --sort vaddr_in_file), symbolizes them
with llvm-symbolizer --inlines against a library with line tables whose .text is the
same as the profiled one (tools/build_android.py --line-tables builds that twin), and
prints:

  - the share per innermost function (where the time really is),
  - for the top outer functions, the split over the functions inlined into them,
  - the hottest single addresses (a lone address with a large share is a stall,
    usually a load that misses the cache) with the inline chain and the instruction.

    python tools/pk_inline_profile.py --data build/bench/r4/prof-r4l-C3L5_Ruins.data \
        --tid 12952 --lib build/android-pgo-lines/libpainkiller.so
"""
import argparse
import collections
import re
import subprocess
from pathlib import Path

NDK = Path.home() / "AppData/Local/Android/Sdk/ndk/27.2.12479018"
SIMPLEPERF = NDK / "simpleperf/bin/windows/x86_64/simpleperf.exe"
LLVM_BIN = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin"
LINE = re.compile(r"^\s*([0-9.]+)%\s+(\S+)\s+(0x[0-9a-f]+)\s*$")


def samples(data, tid):
    """{address in libpainkiller.so: percent of the thread}, percent outside the library."""
    cmd = [str(SIMPLEPERF), "report", "-i", str(data), "--sort", "dso,vaddr_in_file"]
    if tid:
        cmd += ["--tids", str(tid)]
    text = subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
    inside, outside = {}, 0.0
    for line in text.splitlines():
        m = LINE.match(line)
        if not m:
            continue
        pct, dso, addr = float(m.group(1)), m.group(2), int(m.group(3), 16)
        if dso.endswith("libpainkiller.so"):
            inside[addr] = inside.get(addr, 0.0) + pct
        else:
            outside += pct
    return inside, outside


def symbolize(lib, addresses):
    """{address: [innermost function, ..., outer function]}."""
    stdin = "".join(f"0x{a:x}\n" for a in addresses)
    out = subprocess.run([str(LLVM_BIN / "llvm-symbolizer.exe"), "--obj=" + str(lib), "--inlines"],
                         input=stdin, capture_output=True, text=True, check=True).stdout
    # LLVM style: function / file:line:column pairs per frame, a blank line after each address.
    chains, blocks = {}, out.split("\n\n")
    for address, block in zip(addresses, blocks):
        lines = [l for l in block.splitlines() if l.strip()]
        chains[address] = [lines[i] for i in range(0, len(lines), 2)] or ["??"]
    return chains


def instruction(lib, address):
    out = subprocess.run([str(LLVM_BIN / "llvm-objdump.exe"), "-d", "--no-show-raw-insn",
                          f"--start-address=0x{address:x}", f"--stop-address=0x{address + 4:x}", str(lib)],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        if re.match(rf"^\s*{address:x}:", line):
            return " ".join(line.split(":", 1)[1].split())
    return ""


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--data", required=True, type=Path)
    p.add_argument("--tid", type=int, help="game thread id (the '# game thread' line of pk_profile.py's .txt)")
    p.add_argument("--lib", required=True, type=Path, help="the line-table twin of the profiled library")
    p.add_argument("--top", type=int, default=30)
    p.add_argument("--outer", type=int, default=8, help="outer functions to split by inlined callee")
    p.add_argument("--pcs", type=int, default=20, help="hottest single addresses to list")
    args = p.parse_args()

    if not args.tid:
        txt = args.data.with_suffix(".txt")
        if txt.is_file():
            m = re.search(r"# game thread (\d+)", txt.read_text(encoding="utf-8", errors="replace"))
            args.tid = int(m.group(1)) if m else None
    inside, outside = samples(args.data, args.tid)
    chains = symbolize(args.lib, sorted(inside))
    inner, outer = collections.Counter(), collections.Counter()
    split = collections.defaultdict(collections.Counter)
    for address, pct in inside.items():
        chain = chains[address]
        inner[chain[0]] += pct
        outer[chain[-1]] += pct
        split[chain[-1]][chain[0]] += pct

    total = sum(inside.values())
    print(f"# thread {args.tid}: libpainkiller.so {total:.2f} %, other objects {outside:.2f} %")
    print(f"\n# innermost function (inlined callees counted for themselves), top {args.top}")
    for name, pct in inner.most_common(args.top):
        print(f"{pct:6.2f}%  {name}")
    print(f"\n# outer function -> inlined callees, top {args.outer}")
    for name, pct in outer.most_common(args.outer):
        parts = ", ".join(f"{n} {v:.2f}" for n, v in split[name].most_common(6))
        print(f"{pct:6.2f}%  {name}: {parts}")
    print(f"\n# hottest addresses (a lone hot address is a stall: the instruction before it is often a missed load)")
    for address, pct in sorted(inside.items(), key=lambda kv: -kv[1])[:args.pcs]:
        prev = instruction(args.lib, address - 4)
        print(f"{pct:6.2f}%  0x{address:x}  {' <- '.join(chains[address])}  | prev: {prev}")


if __name__ == "__main__":
    main()
