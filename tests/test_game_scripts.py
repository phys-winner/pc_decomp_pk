"""Compile the pure Java script detector; optional arguments inspect real game folders."""
from pathlib import Path
import json
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(ROOT / 'tests'))
from stock_scripts import asset_bytes
from test_upgrade_migration import toolchain


def main():
    with tempfile.TemporaryDirectory(prefix='pk-game-scripts-') as temporary:
        out = Path(temporary)
        subprocess.run([toolchain('javac'), '--release', '8', '-encoding', 'UTF-8', '-d', str(out),
                        str(ROOT / 'android/app/src/org/painkiller/port/GameScripts.java'),
                        str(ROOT / 'tests/GameScriptsTest.java')], check=True)
        command = [toolchain('java'), '-cp', str(out), 'org.painkiller.port.GameScriptsTest']
        subprocess.run(command, cwd=ROOT, check=True)
        if sys.argv[1:]:
            manifest = out / 'stock-scripts.txt'
            manifest.write_bytes(asset_bytes(json.loads((ROOT / 'config/stock-scripts.json').read_text(encoding='utf-8'))))
            subprocess.run(command + [str(manifest)] + sys.argv[1:], cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
