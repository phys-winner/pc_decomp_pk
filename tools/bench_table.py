"""Before/after table of two bench surveys (development only).

    python tools/bench_table.py --before A.json [A2.json ...] --after B.json [B2.json ...] [--md out.md]

Joins the results by level (the last result of a level wins inside each side) and prints avg fps,
1 % and 0.1 % lows, game-thread CPU per frame, process CPU (percent of one core), GPU time per frame
and Mali utilization, with the change of the average.
"""
import argparse
import json


def load(paths):
    rows = {}
    for path in paths:
        for r in json.load(open(path, encoding="utf-8"))["results"]:
            key = r["level"] + ("_combat" if r.get("mode") == "combat" else "")
            if "fps" in r:
                rows[key] = r
            else:
                rows.setdefault(key, r)
    return rows


def cell(r, key, fmt):
    v = r.get(key) if r else None
    return format(v, fmt) if isinstance(v, (int, float)) else "-"


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--before", nargs="+", required=True)
    p.add_argument("--after", nargs="+", required=True)
    p.add_argument("--md")
    args = p.parse_args()
    before, after = load(args.before), load(args.after)
    levels = sorted(set(before) | set(after), key=lambda k: (before.get(k, {}).get("fps", 1e9), k))
    head = ("| Level | avg fps | 1% low | 0.1% low | game CPU ms | process CPU % | GPU ms | Mali % | avg change |\n"
            "|---|---|---|---|---|---|---|---|---|")
    lines = [head]
    for k in levels:
        b, a = before.get(k), after.get(k)
        def pair(key, fmt=".1f"):
            return f"{cell(b, key, fmt)} -> {cell(a, key, fmt)}"
        change = "-"
        if b and a and "fps" in b and "fps" in a and b["fps"]:
            change = f"{(a['fps'] / b['fps'] - 1) * 100:+.0f}%"
        note = ""
        if b and "error" in b:
            note = " (before: " + b["error"].split(":")[0] + ")"
        lines.append(f"| {k}{note} | {pair('fps')} | {pair('low1')} | {pair('low01')} | {pair('game_ms', '.2f')} | "
                     f"{pair('proc_pct', '.0f')} | {pair('gpu_ms', '.2f')} | {pair('gpu_util', '.0f')} | {change} |")
    text = "\n".join(lines)
    print(text)
    if args.md:
        open(args.md, "w", encoding="utf-8").write(text + "\n")


if __name__ == "__main__":
    main()
