"""Generate content-free stock script fingerprints from an owned game folder."""
import argparse
import json
from pathlib import Path
import zlib
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from pkpak import entries, read


def stock_scripts(folder):
    root = Path(folder)
    data = root if root.name.lower() == 'data' else next(p for p in root.iterdir() if p.name.lower() == 'data')
    pak = next(p for p in data.iterdir() if p.name.lower() == 'lscripts.pak')
    data = pak.read_bytes()
    result = {}
    for entry in entries(data):
        name = entry[0].replace('\\', '/').lower()
        blob = read(data, entry)
        result['lscripts/' + name] = {'size': len(blob), 'crc32': f'{zlib.crc32(blob):08x}'}
    return dict(sorted(result.items()))


def asset_bytes(spec):
    return ''.join(f"{value['crc32']} {value['size']} {name}\n" for name, value in sorted(spec.items())).encode('utf-8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    args.output.write_text(json.dumps(stock_scripts(args.game), indent=2) + '\n', encoding='utf-8')
