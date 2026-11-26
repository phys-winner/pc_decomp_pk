"""Compare bench JSON files level by level (development only).

    python tools/bench_compare.py A.json B.json [C.json ...]
"""
import json
import sys


def load(path):
    rows = {}
    for r in json.load(open(path, encoding="utf-8"))["results"]:
        if "fps" in r:
            rows.setdefault(r["level"] + ("_combat" if r.get("mode") == "combat" else ""), []).append(r)
    return rows


def mean(values):
    values = [v for v in values if v is not None]
    return sum(values) / len(values) if values else float("nan")


def main(paths):
    sets = [load(p) for p in paths]
    levels = sorted(set().union(*sets))
    keys = (("fps", "avg"), ("low1", "1%"), ("low01", "0.1%"), ("game_ms", "game ms"), ("proc_pct", "proc %"),
            ("gpu_ms", "gpu ms"), ("gpu_util", "gpu %"))
    print("level".ljust(28) + "".join(f"{label:>10}" for _, label in keys) + "   file")
    for level in levels:
        for path, rows in zip(paths, sets):
            rs = rows.get(level)
            if not rs:
                continue
            cells = "".join(f"{mean([r.get(k) for r in rs]):10.2f}" for k, _ in keys)
            print(level.ljust(28) + cells + "   " + path.split("/")[-1] + (f" x{len(rs)}" if len(rs) > 1 else ""))
        print()


if __name__ == "__main__":
    main(sys.argv[1:])
