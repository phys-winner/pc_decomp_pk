"""Replace libpainkiller.so of the installed APK in place with root (development only).

    python tools/pk_swaplib.py -s SERIAL LIB_OR_APK

For a device without the free storage an install needs (Android keeps a reserve): the game's
other files (APK assets, Java) must be those of the installed APK; only the native library
changes. LIB_OR_APK is a libpainkiller.so or an APK to take lib/arm64-v8a/libpainkiller.so from.
The file is written through `cat >` so it keeps its owner and SELinux label; the hash of the
installed file is checked afterwards.
"""
import argparse
import hashlib
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

PACKAGE = "org.painkiller.port"


def adb(serial, *args):
    r = subprocess.run(["adb", "-s", serial, *args], capture_output=True)
    return r.stdout.decode("utf-8", "replace").strip()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("-s", "--serial", required=True)
    p.add_argument("lib")
    args = p.parse_args()
    src = Path(args.lib)
    with tempfile.TemporaryDirectory() as tmp:
        if src.suffix == ".apk":
            with zipfile.ZipFile(src) as z:
                data = z.read("lib/arm64-v8a/libpainkiller.so")
            src = Path(tmp) / "libpainkiller.so"
            src.write_bytes(data)
        digest = hashlib.sha256(src.read_bytes()).hexdigest()
        apk = adb(args.serial, "shell", "pm", "path", PACKAGE).split(":", 1)[-1]
        if not apk:
            sys.exit("the package is not installed")
        target = apk.rsplit("/", 1)[0] + "/lib/arm64/libpainkiller.so"
        adb(args.serial, "shell", "am", "force-stop", PACKAGE)
        subprocess.run(["adb", "-s", args.serial, "push", str(src), "/data/local/tmp/pk_swap.so"],
                       check=True, capture_output=True, env={**__import__("os").environ, "MSYS_NO_PATHCONV": "1"})
        adb(args.serial, "shell", "su", "-c", f"'cat /data/local/tmp/pk_swap.so > {target} && rm /data/local/tmp/pk_swap.so'")
        got = adb(args.serial, "shell", "su", "-c", f"'sha256sum {target}'").split()[0]
    print(f"{target}: {got}")
    if got != digest:
        sys.exit(f"hash mismatch: wanted {digest}")


if __name__ == "__main__":
    main()
