"""Painkiller .pak reader (Engine.dll GPack::OpenPack / GetFile, 0x101811B0 / 0x101813C0).

Layout: byte 0 compressed flag, u32 directory offset; at the directory u32 count, then per entry
u32 name length, the name (byte k XOR (index + len % 5 + 2 * (k + len))), u32 offset, u32 size,
u32 stored size. Directories have size 0. Compressed entries are zlib streams.

    python tools/pkpak.py list PAK
    python tools/pkpak.py extract PAK OUT_DIR
"""
import os
import struct
import sys
import zlib


def entries(data):
    compressed = data[0] != 0
    (off,) = struct.unpack_from('<I', data, 1)
    (count,) = struct.unpack_from('<I', data, off)
    p = off + 4
    out = []
    for i in range(count):
        (n,) = struct.unpack_from('<I', data, p)
        raw = data[p + 4:p + 4 + n]
        p += 4 + n
        name = bytes(b ^ ((i + n % 5 + 2 * (k + n)) & 255) for k, b in enumerate(raw)).decode('latin-1')
        offset, size, stored = struct.unpack_from('<III', data, p)
        p += 12
        out.append((name, offset, size, stored, compressed))
    return out


def read(data, entry):
    name, offset, size, stored, compressed = entry
    if not size:
        return b''
    blob = data[offset:offset + (stored if compressed else size)]
    return zlib.decompress(blob) if compressed else blob


def load_bytes(data):
    """{lower-case name with '/': (stored name, contents)} of a pak's files."""
    return {e[0].replace('\\', '/').lower(): (e[0], read(data, e)) for e in entries(data) if e[2]}


def load(path):
    with open(path, 'rb') as f:
        return load_bytes(f.read())


def main(argv):
    if len(argv) >= 2 and argv[0] == 'list':
        with open(argv[1], 'rb') as f:
            data = f.read()
        for e in entries(data):
            print(f'{e[2]:9d} {e[3]:9d} {e[0]}')
        return 0
    if len(argv) >= 3 and argv[0] == 'extract':
        for _, (name, blob) in load(argv[1]).items():
            dst = os.path.join(argv[2], *name.replace('\\', '/').split('/'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, 'wb') as f:
                f.write(blob)
        return 0
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
