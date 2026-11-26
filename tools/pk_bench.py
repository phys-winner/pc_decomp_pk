"""Painkiller Android port: benchmark driver over adb (development only).

Starts the game, applies a graphics preset (tools/bench/Bench.lua), loads levels the way the
level map's "Play" does and measures a window per level with the renderer's QA window
(android/render/pkr_bench.c: average fps, 1 % and 0.1 % lows, frame time percentiles, game
thread and process CPU, threads, GPU loading). Optionally a combat window: a horde of the
level's own monsters in front of the player while the player holds fire.

    python tools/pk_bench.py -s SERIAL --renderer gles --preset min --cap 1000 \
        --levels all --seconds 20 --out build/bench/min-gles.json
    python tools/pk_bench.py -s SERIAL --levels C5L1_City_On_Water --combat 30 --seconds 30

Every line of the game's log goes to <out>.log as well.
--levels C5L1_Benchmark measures the original camera route in full (rather than --seconds).
"""
import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = "org.painkiller.port"
BENCH_LUA = ROOT / "tools/bench/Bench.lua"
BUILTIN_LUA = ROOT / "tools/bench/Builtin.lua"
OVERLAY_LUA = "/sdcard/Painkiller/userdata/overlay/Data/LScripts/Port/Bench.lua"

MAIN_LEVELS = [
    "C1L4_Cemetery", "C1L2_Atrium_Complex", "C1L3_Catacombs", "C1L1_Cathedral", "C1L5_Enclave",
    "C2L2_Prison", "C2L3_Opera", "C2L4_Asylum", "C2L1_Bridge", "C2L5_Town", "C2L6_Swamp",
    "C3L1_Train_Station", "C3L2_Factory", "C3L3_Military_Base", "C3L5_Ruins",
    "C3L4_Castle", "C4L1_Oriental_Castle", "C4L2_Babel", "C3L6_Forest", "C4L4_Alastor",
    "C5L1_City_On_Water", "C5L2_Docks", "C5L3_Monastery", "C5L4_Hell",
]
ADDON_LEVELS = [
    "C6L1_Orphanage", "C6L2_LoonyPark", "C6L3_Lab", "C6L4_Pentagon", "C6L4_City", "C6L5_Leningrad",
    "C6L6_Colloseum", "C6L8_Mines", "C6L9_mine", "C6L10_Shadowland",
]

BENCH_RE = re.compile(
    r"\[bench\] (?P<label>\S+): (?P<frames>\d+) frames in (?P<wall>[\d.]+) s, avg (?P<fps>[\d.]+) fps, "
    r"1% low (?P<low1>[\d.]+) fps, 0\.1% low (?P<low01>[\d.]+) fps; frame ms p50 (?P<p50>[\d.]+) "
    r"p99 (?P<p99>[\d.]+) p99\.9 (?P<p999>[\d.]+) max (?P<max>[\d.]+); over 25 ms (?P<over25>\d+), "
    r"over 34 ms (?P<over34>\d+); game thread (?P<game_ms>[\d.]+) ms cpu/frame \((?P<game_pct>[\d.]+)%\); "
    r"process cpu (?P<proc_pct>[\d.]+)% of a core \((?P<proc_all_pct>[\d.]+)% of (?P<cores>\d+)\); "
    r"(?P<draws>[\d.]+) draws/frame; (?P<gpu>.*)$")
GPU_RE = re.compile(r"gpu (?P<gpu_ms>[\d.]+) ms/frame \((?P<gpu_busy>[\d.]+)% busy, max (?P<gpu_max>[\d.]+) ms")
CLOCK_RE = re.compile(r"clock (?P<gpu_mhz>[\d.]+) MHz")


def check_allowlist(serial):
    """PK_QA_ALLOW=SERIAL1,SERIAL2 restricts every adb action of a run to those devices:
    a serial outside the list stops the run before adb is called."""
    allow = {s.strip() for s in os.environ.get("PK_QA_ALLOW", "").split(",") if s.strip()}
    if allow and serial not in allow:
        sys.exit(f"pk_bench: serial {serial!r} is not in PK_QA_ALLOW; refusing to touch it")


class Device:
    def __init__(self, serial, log_path):
        check_allowlist(serial)
        self.serial = serial
        self.adb = ["adb", "-s", serial]
        self.log_path = log_path
        self.lines = []
        self.lock = threading.Lock()
        self.lua_serial = 0
        self.proc = None

    def shell(self, *args, check=False, timeout=60):
        result = subprocess.run(self.adb + ["shell", shlex.join(args)], capture_output=True, timeout=timeout)
        if check and result.returncode:
            raise RuntimeError(result.stderr.decode("utf-8", "replace"))
        return result.stdout.decode("utf-8", "replace")

    def start_log(self):
        subprocess.run(self.adb + ["logcat", "-c"], check=False)
        self.log_file = open(self.log_path, "a", encoding="utf-8")
        self.proc = subprocess.Popen(self.adb + ["logcat", "-v", "time", "-s", "painkiller"],
                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        for raw in self.proc.stdout:
            line = raw.decode("utf-8", "replace").rstrip()
            with self.lock:
                self.lines.append(line)
            self.log_file.write(line + "\n")
            self.log_file.flush()

    def stop_log(self):
        if self.proc:
            self.proc.terminate()

    def mark(self):
        with self.lock:
            return len(self.lines)

    def since(self, mark):
        with self.lock:
            return self.lines[mark:]

    def wait(self, predicate, timeout, mark=0, what="log line"):
        deadline = time.monotonic() + timeout
        next_check = time.monotonic() + 3
        while time.monotonic() < deadline:
            for line in self.since(mark):
                if predicate(line):
                    return line
            if time.monotonic() >= next_check:
                next_check = time.monotonic() + 3
                if not self.running():
                    raise RuntimeError(f"game process ended while waiting for {what}")
            time.sleep(0.25)
        raise TimeoutError(f"no {what} within {timeout} s")

    def running(self):
        """pidof over adb fails now and then: the process is gone only when two checks agree."""
        for attempt in range(3):
            try:
                if self.shell("pidof", PACKAGE, timeout=10).strip():
                    return True
            except subprocess.TimeoutExpired:
                return True
            time.sleep(1.0)
        return False

    def lua(self, text):
        self.lua_serial += 1
        value = f"{text}--{self.lua_serial}"
        assert len(value.encode()) <= 91, value
        self.shell("setprop", "debug.pk.lua", value)

    def state(self):
        states = [line.split("[port] game state", 1)[1].strip() for line in self.since(0) if "[port] game state" in line]
        return states[-1] if states else ""

    def temperature(self):
        out = self.shell("dumpsys", "battery")
        m = re.search(r"temperature: (\d+)", out)
        return int(m.group(1)) / 10 if m else None


# The port's development switches (android/host/pk_native.c, render/pkr_glthread.h, render/pkr_texture.c).
PORT_PROPS = ("debug.pk.native", "debug.pk.glthread", "debug.pk.dxt16", "debug.pk.census", "debug.pk.shadowexp",
              "debug.pk.glexp", "debug.pk.glexp_n", "debug.pk.glflush")


def start_game(dev, renderer):
    dev.shell("am", "force-stop", PACKAGE)
    time.sleep(1.5)
    dev.shell("setprop", "debug.pk.lua", " ")
    mark = dev.mark()
    dev.shell("am", "start", "-W", "-n", PACKAGE + "/.GameActivity", "--ez", "skipIntro", "true",
              "--es", "renderer", renderer)
    dev.wait(lambda l: "[port] game state menu" in l, 60, mark, "menu state")
    # skip the startup movies until the main menu presents
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        if any("menu presenting" in l for l in dev.since(mark)):
            break
        dev.shell("input", "keyevent", "4")
        time.sleep(2.0)
    else:
        raise TimeoutError("main menu did not present")
    time.sleep(1.0)
    load_bench_lua(dev)


def load_bench_lua(dev):
    mark = dev.mark()
    dev.lua("DoFile('../Data/LScripts/Port/Bench.lua',false)")
    dev.wait(lambda l: "[port] page: bench_lua" in l, 15, mark, "Bench.lua")


def parse_bench(lines, label):
    out = {}
    for line in lines:
        if f"[bench] {label}:" in line and "frames in" in line:
            m = BENCH_RE.search(line)
            if m:
                out.update({k: (float(v) if k not in ("label", "gpu") else v) for k, v in m.groupdict().items()})
                g = GPU_RE.search(m.group("gpu"))
                if g:
                    out.update({k: float(v) for k, v in g.groupdict().items()})
                c = CLOCK_RE.search(m.group("gpu"))
                if c:
                    out["gpu_mhz"] = float(c.group("gpu_mhz"))
        if f"[bench] {label} threads:" in line:
            out["threads"] = line.split("threads:", 1)[1].strip()
        m = re.search(r"game thread sched: running ([\d.]+)%, runnable waiting ([\d.]+)%", line)
        if f"[bench] {label} game thread sched" in line and m:
            out["sched_run"], out["sched_wait"] = float(m.group(1)), float(m.group(2))
        if f"[bench] {label} slowest" in line:
            out["slowest"] = line.split("):", 1)[1].strip()
        m = re.search(rf"\[bench\] {re.escape(label)} lua gc: (\d+) collections, ([\d.]+) ms each, max ([\d.]+) ms", line)
        if m:
            out["gc_count"], out["gc_ms"], out["gc_max_ms"] = int(m.group(1)), float(m.group(2)), float(m.group(3))
    return out


SAMPLER = ("timeout {t} sh -c 'while :; do cat /proc/mali/utilization; "
           "echo cpu $(cat /sys/devices/system/cpu/cpu7/cpufreq/scaling_cur_freq) "
           "$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq); sleep 0.1; done'")


def sample_root(dev, seconds):
    """Mali utilization and CPU clocks every 0.1 s with root (MediaTek nodes); None without root."""
    return subprocess.Popen(dev.adb + ["shell", "su", "-c", shlex.quote(SAMPLER.format(t=int(seconds)))],
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)


def parse_root(text):
    util = [int(m.group(1)) for m in re.finditer(r"gpu/cljs0/cljs1=(\d+)/", text)]
    big = [int(m.group(1)) for m in re.finditer(r"^cpu (\d+) (\d+)", text, re.M)]
    little = [int(m.group(2)) for m in re.finditer(r"^cpu (\d+) (\d+)", text, re.M)]
    out = {}
    if util:
        out["gpu_util"] = round(sum(util) / len(util), 1)
    if big:
        out["cpu7_mhz"] = round(sum(big) / len(big) / 1000)
        out["cpu0_mhz"] = round(sum(little) / len(little) / 1000)
    return out


def measure(dev, label, seconds):
    mark = dev.mark()
    sampler = sample_root(dev, seconds - 0.5)
    dev.lua(f"PKB.Bench({seconds},'{label}')")
    dev.wait(lambda l: f"[bench] {label} threads:" in l, seconds + 30, mark, f"bench result {label}")
    result = parse_bench(dev.since(mark), label)
    try:
        text = sampler.communicate(timeout=20)[0].decode("utf-8", "replace")
        result.update(parse_root(text))
    except subprocess.TimeoutExpired:
        sampler.kill()
    return result


def run_level(dev, level, args):
    mark = dev.mark()
    t0 = time.monotonic()
    dev.lua(f"PKB.Load('{level}')")
    dev.wait(lambda l: f"[port] page: bench_play/{level}" in l, args.load_timeout, mark, f"load of {level}")
    load_s = time.monotonic() - t0
    m = None
    builtin = level == "C5L1_Benchmark" and not args.combat and not args.die
    if not builtin:
        dev.lua("PKB.Ready()")
        time.sleep(args.settle)
    result = {"level": level, "load_s": float(m.group(1)) if m else round(load_s, 2),
              "temp_start": dev.temperature()}
    if builtin:
        result["mode"] = "builtin"
    elif args.combat:
        dev.lua(f"PKB.Combat({args.combat},{args.weapon},{args.fire})")
        time.sleep(args.combat_settle)
        result["mode"] = "combat"
    elif args.die:
        dev.lua("PKB.Die()")
        time.sleep(4)
        result["mode"] = "dead"
    else:
        result["mode"] = "standing"
    label = level + ("_combat" if args.combat else "_dead" if args.die else "")
    if args.hold:
        return result
    if builtin:
        mark = dev.mark()
        dev.lua("DoFile('../Data/LScripts/Port/Builtin.lua',false)")
        dev.wait(lambda l: "page: builtin_ready" in l, 15, mark, "original benchmark helper")
        dev.lua("PKB.BuiltinStart()")
        dev.wait(lambda l: f"[bench] {label} threads:" in l, 630, mark, "original camera route")
        lines = dev.since(mark)
        result.update(parse_bench(lines, label))
        result["route_done"] = [l for l in lines if "builtin_done/" in l]
        if not result["route_done"]:
            raise TimeoutError("original benchmark controller did not finish its camera route")
    else:
        result.update(measure(dev, label, args.seconds))
    if args.combat:
        dev.lua("PKB.StopCombat()")
        time.sleep(1)
        combat = [l.split("page: ", 1)[-1] for l in dev.since(mark) if "page: bench_combat" in l]
        result["combat_lines"] = sorted(set(combat))
        # the player died (a death zone ignores god mode): the window measured the game-over camera
        result["player_died"] = any("page: bench_died" in l for l in dev.since(mark))
    result["temp_end"] = dev.temperature()
    if args.screenshots:
        shot = Path(args.out).with_suffix("") / f"{label}.png"
        shot.parent.mkdir(parents=True, exist_ok=True)
        data = subprocess.run(dev.adb + ["exec-out", "screencap", "-p"], capture_output=True).stdout
        shot.write_bytes(data[data.find(b"\x89PNG"):])
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-s", "--serial", required=True)
    p.add_argument("--renderer", default="gles")
    p.add_argument("--preset", choices=["min", "max"], help="apply and restart before measuring")
    p.add_argument("--cap", type=float, help="frame limit to set with the preset (1000 = off)")
    p.add_argument("--levels", default="all", help="all, main, addon or a comma list")
    p.add_argument("--seconds", type=int, default=20)
    p.add_argument("--settle", type=float, default=4.0)
    p.add_argument("--repeat", type=int, default=1)
    p.add_argument("--combat", type=int, default=0, help="monsters kept alive in front of the player")
    p.add_argument("--weapon", type=int, default=4)
    p.add_argument("--fire", type=int, default=1, help="TouchInput bits to hold (1 fire, 2 alt fire)")
    p.add_argument("--combat-settle", type=float, default=4.0)
    p.add_argument("--load-timeout", type=float, default=120)
    p.add_argument("--no-start", action="store_true", help="use the running game (Bench.lua loaded again)")
    p.add_argument("--screenshots", action="store_true")
    p.add_argument("--die", action="store_true", help="measure the game-over camera (the player is killed first)")
    p.add_argument("--cfg", action="append", default=[], help="Cfg.KEY=LUA_VALUE after the preset (restarts the game)")
    p.add_argument("--skip", default="", type=lambda v: set(filter(None, v.split(","))),
                   help="levels to leave out (e.g. ones a build is known to hang on)")
    p.add_argument("--prop", action="append", default=[], help="KEY=VALUE system property set before the game starts")
    p.add_argument("--hold", action="store_true", help="load (and start the combat), then leave the game there (profiling)")
    p.add_argument("--out", required=True)
    args = p.parse_args()

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    dev = Device(args.serial, out.with_suffix(".log"))
    subprocess.run(dev.adb + ["push", str(BENCH_LUA), OVERLAY_LUA], check=True, capture_output=True)
    subprocess.run(dev.adb + ["push", str(BUILTIN_LUA), OVERLAY_LUA.replace("Bench.lua", "Builtin.lua")],
                   check=True, capture_output=True)
    # debug.* properties live until a reboot: a run without --prop must not inherit the
    # previous run's (a "check" in debug.pk.native turns on every checked mode).
    props = {key: "" for key in PORT_PROPS}
    for kv in args.prop:
        key, _, value = kv.partition("=")
        props[key] = value
    for key, value in props.items():
        dev.shell("setprop", key, value)      # shlex.join turns "" into '': an empty value
    dev.start_log()
    levels = (MAIN_LEVELS + ADDON_LEVELS if args.levels == "all" else MAIN_LEVELS if args.levels == "main"
              else ADDON_LEVELS if args.levels == "addon" else args.levels.split(","))
    results = []
    meta = {"serial": "SERIAL", "renderer": args.renderer, "preset": args.preset, "cap": args.cap, "props": args.prop, "cfg": args.cfg,
            "seconds": args.seconds, "combat": args.combat, "started": time.strftime("%Y-%m-%d %H:%M:%S")}
    try:
        if not args.no_start:
            start_game(dev, args.renderer)
        else:
            load_bench_lua(dev)
        if args.preset or args.cfg:
            if args.preset:
                dev.lua(f"PKB.Preset('{args.preset}'{',' + str(args.cap) if args.cap else ''})")
                time.sleep(2)
            for kv in args.cfg:
                key, _, value = kv.partition("=")
                key = key.removeprefix("Cfg.")     # both "Cfg.KEY=V" and "KEY=V"
                dev.lua(f"Cfg.{key}={value};Cfg:Save();if PortMenu then PortMenu:Apply() end")
                time.sleep(0.5)
            time.sleep(2)
            start_game(dev, args.renderer)
        elif args.cap:
            dev.lua(f"PKB.Cap({args.cap})")
            time.sleep(1)
        for rep in range(args.repeat):
            for level in levels:
                if level in args.skip:
                    results.append({"level": level, "error": "skipped (--skip)", "repeat": rep})
                    continue
                try:
                    r = run_level(dev, level, args)
                except (TimeoutError, RuntimeError) as e:
                    r = {"level": level, "error": str(e)}
                    print(f"{level}: {e}", flush=True)
                    # a hung load (or a crash) leaves nothing to measure in: a fresh game
                    start_game(dev, args.renderer)
                r["repeat"] = rep
                results.append(r)
                if args.hold:
                    print(f"{level}: holding", flush=True)
                    return
                if "fps" in r:
                    print(f"{level:24s} {r['mode']:8s} avg {r['fps']:6.1f}  1% {r['low1']:6.1f}  0.1% {r['low01']:6.1f}  "
                          f"game {r['game_ms']:5.2f} ms ({r['game_pct']:4.1f}%)  proc {r['proc_pct']:5.1f}%  "
                          f"draws {r['draws']:5.0f}  gpu {r.get('gpu_ms', 0):5.2f} ms util {r.get('gpu_util', '-')}% "
                          f"{r.get('gpu_mhz', 0):.0f} MHz  cpu7 {r.get('cpu7_mhz', '-')}  T {r.get('temp_end')}"
                          f"{'  PLAYER DIED' if r.get('player_died') else ''}", flush=True)
                out.write_text(json.dumps({"meta": meta, "results": results}, indent=1), encoding="utf-8")
    finally:
        dev.stop_log()
        out.write_text(json.dumps({"meta": meta, "results": results}, indent=1), encoding="utf-8")


if __name__ == "__main__":
    main()
