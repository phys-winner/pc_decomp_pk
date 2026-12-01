"""Compile the real UpgradeMigration class and run its host lifecycle checks."""
from pathlib import Path
import shutil
import subprocess
import tempfile


def toolchain(name):
    found = shutil.which(name)
    if found:
        return found
    portable = Path(r"C:\Portable\jdk-24.0.1\bin") / (name + ".exe")
    if portable.is_file():
        return str(portable)
    raise SystemExit(name + " not found")


def main():
    root = Path(__file__).resolve().parents[1]
    source = root / "android/app/src/org/painkiller/port/UpgradeMigration.java"
    test = root / "tests/UpgradeMigrationTest.java"
    javac = toolchain("javac")
    java = toolchain("java")
    with tempfile.TemporaryDirectory(prefix="pk-upgrade-migration-") as temporary:
        subprocess.run([javac, "--release", "8", "-encoding", "UTF-8", "-d", temporary, str(source), str(test)], check=True)
        subprocess.run([java, "-cp", temporary, "org.painkiller.port.UpgradeMigrationTest"], check=True)


if __name__ == "__main__":
    main()
