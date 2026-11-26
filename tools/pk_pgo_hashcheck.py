"""Check lifted or host sources against a PGO profile: report functions whose CFG hash no longer matches.

Compiles each file the way tools/build_android.py does for --pgo-use (lifted files through
x87_scalar.rewrite(x87_precision.rewrite(src)) from stdin), with -Wbackend-plugin switched on, and
prints the "hash mismatch" / "no profile data" warnings. Host files are compiled from their absolute
path, because static functions are named "<path>;<name>" in the profile.

Hash rules learned in round 4: a select (e.g. `k * umin(x, 1u)`) or a goto adds to the hash and
breaks it; a pointer umin and plain arithmetic keep it.

Usage: python tools/pk_pgo_hashcheck.py [--profile build/r4/pk.profdata] <file.c> ...
"""
import argparse
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_android
import x87_precision
import x87_scalar

ROOT = build_android.ROOT


def main():
    build_android.prepare_all()
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", type=Path, default=ROOT / "build/r4/pk.profdata")
    parser.add_argument("--all-warnings", action="store_true", help="also print 'no profile data' lines")
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    generated = ROOT / "generated"
    common = [
        "--target=aarch64-linux-android26", "-O2", "-fno-strict-aliasing", "-fwrapv",
        "-fvisibility=hidden", "-fPIC", "-ffp-contract=off", "-fno-math-errno", "-g0",
        "-DRECOMP_X87_WINDOW", "-Iandroid/runtime", "-Iandroid/host", "-I" + str(generated),
        "-fprofile-use=" + str(args.profile.resolve()),
    ]
    bad = 0
    for path in args.files:
        source = path.resolve()
        if generated in source.parents:
            payload = x87_scalar.rewrite(x87_precision.rewrite(source.read_bytes()))
            cmd = [str(build_android.CLANG), "-I", str(source.parent), *common, "-std=gnu11", "-Wno-everything",
                   "-Wbackend-plugin", "-DRECOMP_GUEST_PROVENANCE", "-DRECOMP_LOCAL_REGS",
                   "-DRECOMP_PLAIN_MEMORY", "-DRECOMP_X87_SCALAR", "-x", "c", "-c", "-", "-o", "NUL"]
            result = subprocess.run(cmd, input=payload, capture_output=True, cwd=ROOT)
        else:
            cmd = [str(build_android.CLANG), *common, "-std=gnu11", "-Wno-everything", "-Wbackend-plugin",
                   "-DCRASHDAY_ANDROID_APP",
                   "-Ibuild/dependencies/mojoshader", "-c", str(source), "-o", "NUL"]
            result = subprocess.run(cmd, capture_output=True, cwd=ROOT)
        text = result.stderr.decode("utf-8", "replace")
        lines = [l for l in text.splitlines()
                 if "mismatch" in l or (args.all_warnings and "profile" in l and "warning" in l)]
        errors = [l for l in text.splitlines() if "error:" in l]
        status = "FAIL" if result.returncode else ("MISMATCH" if any("mismatch" in l for l in lines) else "ok")
        bad += status != "ok"
        print(f"{path}: {status}")
        for line in (errors + lines)[:20]:
            print("  " + line.strip()[:200])
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
