"""Materialize pinned submodule sources and local patches under build/dependencies."""
import hashlib
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "config/dependencies.json"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def prepare(name):
    spec = json.loads(MANIFEST.read_text(encoding="utf-8"))[name]
    source = ROOT / "reference" / name
    if not (source / ".git").exists():
        raise SystemExit("Missing submodule: run git submodule update --init")
    revision = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"], text=True).strip()
    if revision != spec["revision"]:
        raise SystemExit(f"{source}: checkout differs from config/dependencies.json")
    if subprocess.run(["git", "-C", str(source), "diff", "--quiet", "HEAD", "--"]).returncode:
        raise SystemExit(f"{source}: keep submodules clean; put local changes in patches/dependencies")
    patch = ROOT / spec["patch"] if spec.get("patch") else None
    stamp_value = hashlib.sha256(json.dumps(spec, sort_keys=True).encode()
                                 + (patch.read_bytes() if patch else b"")).hexdigest()
    target = ROOT / "build/dependencies" / name
    stamp = target / ".prepared"
    if (stamp.is_file() and stamp.read_text(encoding="ascii") == stamp_value
            and all((target / path).is_file() and digest(target / path) == entry["sha256"]
                    for path, entry in spec["files"].items())):
        return target
    target.mkdir(parents=True, exist_ok=True)
    stamp.unlink(missing_ok=True)
    for path, entry in spec["files"].items():
        output = target / path
        output.parent.mkdir(parents=True, exist_ok=True)
        original = source / entry["source"]
        if original.is_file():
            output.write_bytes(original.read_bytes().replace(b"\r\n", b"\n"))
        else:
            output.unlink(missing_ok=True)
    if patch:
        subprocess.run(["git", "apply", "--unsafe-paths", "--directory=" + target.as_posix(),
                        str(patch)], cwd=ROOT, check=True)
    for path, entry in spec["files"].items():
        if not (target / path).is_file() or digest(target / path) != entry["sha256"]:
            raise SystemExit(f"{target / path}: prepared source differs from the pinned hash")
    stamp.write_text(stamp_value, encoding="ascii")
    return target


def prepare_all():
    for name in json.loads(MANIFEST.read_text(encoding="utf-8")):
        prepare(name)


if __name__ == "__main__":
    prepare_all()
    print("Dependency sources and patches verified; no binaries built.")
