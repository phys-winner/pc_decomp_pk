"""Profile the running Painkiller game thread with simpleperf (development only).

    python tools/pk_profile.py -s SERIAL --seconds 15 --out build/bench/prof/c5l1
        # flat profile of every thread: by thread, by library, by symbol (<out>.txt)
    python tools/pk_profile.py -s SERIAL --seconds 10 --callers --out build/bench/prof/c5l1-gl
        # the game thread with DWARF call graphs: which port functions the GL/Vulkan driver time comes from

Root (su) is used when the device has it, so kernel symbols are named; otherwise --app.
"""
import argparse
import re
import subprocess
import shlex
from pathlib import Path

PACKAGE = "org.painkiller.port"


def adb(serial, *args, check=True):
    return subprocess.run(["adb", "-s", serial, *args], capture_output=True, check=check).stdout.decode("utf-8", "replace")


def sh(serial, cmd, root):
    if root:
        return adb(serial, "shell", "su", "-c", shlex.quote(cmd), check=False)
    return adb(serial, "shell", cmd, check=False)


RENDER_HOST = ("pkr_", "gl_", "vk_", "slot_", "stage_get", "program_get", "setup_vertices", "bind_", "apply_raster",
               "upload_block", "sampler_for", "mul44", "buf_mark_used", "ring_", "census", "fbo_for", "frames_")


def subsystem(dso, symbol):
    """A coarse owner of a sample: the game's code by address range (Engine.dll VAs), the port, libraries."""
    if "libGLES" in dso or "vulkan" in dso.lower() or "libEGL" in dso or "mali" in dso.lower() or "panfrost" in dso:
        return "gpu driver"
    if "kernel" in dso:
        return "kernel"
    if "libc.so" in dso or "libm.so" in dso:
        return "libc/libm"
    if "libpainkiller" not in dso:
        return "other libraries"
    m = re.match(r"sub_([0-9A-Fa-f]{8})", symbol)
    if m:
        va = int(m.group(1), 16)
        if 0x10147000 <= va < 0x10160000:
            return "lifted Lua 5.0"
        if 0x101FA000 <= va < 0x10286000:
            return "lifted Havok"
        if 0x10286000 <= va < 0x102A0000:
            return "lifted MSVC CRT"
        if 0x10000000 <= va < 0x14000000:
            return "lifted engine"
        if 0x00400000 <= va < 0x00600000:
            return "lifted Painkiller.exe"
        if 0x21000000 <= va < 0x28000000:
            return "lifted Miles"
        if 0x18000000 <= va < 0x18100000:
            return "lifted Bink"
        return "lifted other"
    if symbol.startswith(RENDER_HOST):
        return "port renderer"
    if symbol.startswith(("pk_lua", "pk_hk", "pk_ftol", "pk_ci", "pk_floor", "pk_ceil", "get", "getstr", "getnum")):
        return "port native bodies"
    return "port host"


def subsystems(report):
    totals = {}
    for line in report.splitlines():
        m = re.match(r"\s*([\d.]+)%\s+(\S+)\s+(\S+)", line)
        if not m:
            continue
        key = subsystem(m.group(2), m.group(3))
        totals[key] = totals.get(key, 0.0) + float(m.group(1))
    return "\n".join(f"{v:6.2f}%  {k}" for k, v in sorted(totals.items(), key=lambda kv: -kv[1]))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-s", "--serial", required=True)
    p.add_argument("--seconds", type=int, default=15)
    p.add_argument("--offcpu", action="store_true", help="the game thread's waits too (simpleperf --trace-offcpu, root)")
    p.add_argument("--callers", action="store_true")
    p.add_argument("--limit", type=float, default=0.25)
    p.add_argument("--thread", default="painkiller.port", help="thread name for --callers/--offcpu (e.g. pk-gl)")
    p.add_argument("--out", required=True)
    args = p.parse_args()
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    root = "uid=0" in adb(args.serial, "shell", "su", "-c", "id", check=False)
    pid = adb(args.serial, "shell", "pidof", PACKAGE).strip()
    if not pid:
        raise SystemExit("the game is not running")
    # the game thread: the busiest thread named like the process
    tids = sh(args.serial, f"for t in /proc/{pid}/task/*; do echo $(basename $t) $(cat $t/comm) "
                           f"$(cut -d' ' -f14,15 $t/stat); done", root)
    rows = []
    for line in tids.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[1] == args.thread:
            rows.append((int(parts[2]) + int(parts[3]), parts[0]))
    game_tid = max(rows)[1] if rows else None
    data = "/data/local/tmp/pk_prof.data"
    target = f"-p {pid}" if root else f"--app {PACKAGE}"
    if args.offcpu:
        # where the game thread waits: cpu-clock samples plus one at every switch off the CPU
        record = (f"simpleperf record -t {game_tid} -e cpu-clock -f 1000 --trace-offcpu --call-graph dwarf,16384 "
                  f"--duration {args.seconds} -o {data}")
        args.callers = True
    elif args.callers:
        record = (f"simpleperf record {target} -t {game_tid} -e cpu-clock -f 1000 --call-graph dwarf,16384 "
                  f"--duration {args.seconds} -o {data}")
    else:
        record = f"simpleperf record {target} -e cpu-clock -f 2000 --duration {args.seconds} -o {data}"
    log = sh(args.serial, record + " 2>&1", root)
    report = [f"# {record}\n# game thread {game_tid}\n{log}"]
    if args.callers:
        # -p with -t records every thread of the process: the report keeps the chosen one
        report.append(sh(args.serial, f"simpleperf report -i {data} --tids {game_tid} --children --sort dso,symbol "
                                      f"--percent-limit {args.limit} 2>/dev/null", root))
    else:
        report.append(sh(args.serial, f"simpleperf report -i {data} --sort comm --percent-limit 0.3 2>/dev/null", root))
        if game_tid:
            report.append(sh(args.serial, f"simpleperf report -i {data} --tids {game_tid} --sort dso "
                                          f"--percent-limit 0.2 2>/dev/null", root))
            full = sh(args.serial, f"simpleperf report -i {data} --tids {game_tid} --sort dso,symbol 2>/dev/null", root)
            report.append("# game thread by owner (all symbols)\n" + subsystems(full))
            limited = [l for l in full.splitlines()
                       if not re.match(r"\s*([\d.]+)%", l) or float(re.match(r"\s*([\d.]+)%", l).group(1)) >= args.limit]
            report.append("\n".join(limited))
    text = "\n".join(report)
    text = text.replace("/data/app/", "APP/")
    out.with_suffix(".txt").write_text(text, encoding="utf-8")
    adb(args.serial, "pull", data, str(out.with_suffix(".data")), check=False)
    print(out.with_suffix(".txt"))


if __name__ == "__main__":
    main()
