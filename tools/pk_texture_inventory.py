"""Texture inventory of Painkiller's Data archives with the port's own pack reader (tools/pkpak.py).

Every entry of every *.pak / *.pkm in the folder is read (zlib entries inflated); images are counted
by kind (DDS, TGA, JPG, BMP, PNG), DDS files by format (DXT1-5 or the uncompressed pixel format),
with level-0 alpha use, mip chains, cube maps and volumes. A file listed in several archives is
counted once per archive entry and once by content hash ("unique" column), the way the launcher's
converter (android/texconv/pktexconv.cpp) deduplicates its cache.

    python tools/pk_texture_inventory.py DATA_FOLDER [--json OUT.json]

DDS of Direct3D 9 carries no colour space: the engine has no sRGB textures (the native renderer
never sets an sRGB view), so every DXT format here is the linear (UNORM) BCn variant.
"""
import argparse
import collections
import hashlib
import json
import mmap
import struct
import sys
import zlib
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pkpak  # noqa: E402

DDPF_ALPHAPIXELS, DDPF_FOURCC, DDPF_RGB, DDPF_LUMINANCE, DDPF_BUMPDUDV = 0x1, 0x4, 0x40, 0x20000, 0x80000
CAPS2_CUBEMAP, CAPS2_VOLUME = 0x200, 0x200000


def uncompressed_name(flags, bits, r, g, b, a):
    known = {
        (32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000): "A8R8G8B8", (32, 0xFF0000, 0xFF00, 0xFF, 0): "X8R8G8B8",
        (24, 0xFF0000, 0xFF00, 0xFF, 0): "R8G8B8", (16, 0xF800, 0x7E0, 0x1F, 0): "R5G6B5",
        (16, 0x7C00, 0x3E0, 0x1F, 0x8000): "A1R5G5B5", (16, 0x7C00, 0x3E0, 0x1F, 0): "X1R5G5B5",
        (16, 0xF00, 0xF0, 0xF, 0xF000): "A4R4G4B4", (32, 0xFF, 0xFF00, 0xFF0000, 0xFF000000): "A8B8G8R8",
    }
    if flags & DDPF_RGB:
        return known.get((bits, r, g, b, a if flags & DDPF_ALPHAPIXELS else 0), f"RGB{bits} {r:X}/{g:X}/{b:X}/{a:X}")
    if flags & DDPF_LUMINANCE:
        return "A8L8" if bits == 16 else "L8" if bits == 8 else f"L{bits}"
    if flags & DDPF_BUMPDUDV:
        return "V8U8" if bits == 16 else f"DUDV{bits}"
    if flags & DDPF_ALPHAPIXELS and bits == 8:
        return "A8"
    return f"pixel format flags {flags:X}, {bits} bits"


def level0_alpha(four, blocks):
    """True when level 0 has a texel with alpha below 255 (numpy over the 4x4 blocks)."""
    if four == "DXT1":
        b = np.frombuffer(blocks, dtype="<u2").reshape(-1, 4)
        c0, c1 = b[:, 0], b[:, 1]
        bits = b[:, 2].astype(np.uint32) | (b[:, 3].astype(np.uint32) << 16)
        punch = c0 <= c1
        if not punch.any():
            return False
        sel = bits[punch]
        idx = np.stack([(sel >> (2 * i)) & 3 for i in range(16)], axis=1)
        return bool((idx == 3).any())
    if four in ("DXT2", "DXT3"):
        b = np.frombuffer(blocks, dtype=np.uint8).reshape(-1, 16)[:, :8]
        return bool((b != 0xFF).any())
    b = np.frombuffer(blocks, dtype=np.uint8).reshape(-1, 16)
    a0, a1 = b[:, 0].astype(np.int32), b[:, 1].astype(np.int32)
    if ((a0 == 255) & (a1 == 255)).all():
        return False
    raw = b[:, 2:8].astype(np.uint64)
    bits = sum(raw[:, i] << np.uint64(8 * i) for i in range(6))
    idx = np.stack([(bits >> np.uint64(3 * i)) & np.uint64(7) for i in range(16)], axis=1).astype(np.int64)
    # the alpha palette exactly as the renderer's and the converter's decoders build it
    pal = np.zeros((len(b), 8), dtype=np.int32)
    pal[:, 0], pal[:, 1] = a0, a1
    eight = a0 > a1
    for i in range(1, 7):
        pal[:, 1 + i] = np.where(eight, ((7 - i) * a0 + i * a1 + 3) // 7, 0)
    for i in range(1, 5):
        pal[:, 1 + i] = np.where(eight, pal[:, 1 + i], ((5 - i) * a0 + i * a1 + 2) // 5)
    pal[:, 6] = np.where(eight, pal[:, 6], 0)
    pal[:, 7] = np.where(eight, pal[:, 7], 255)
    values = np.take_along_axis(pal, idx, axis=1)
    return bool((values < 255).any())


def full_levels(w, h):
    n = 1
    while w > 1 or h > 1:
        w, h, n = max(1, w // 2), max(1, h // 2), n + 1
    return n


def dds_record(data):
    if len(data) < 128 or data[:4] != b"DDS ":
        return None
    (size, flags, height, width, pitch, depth, mips) = struct.unpack_from("<7I", data, 4)
    pf_flags, four_raw, bits, r, g, b, a = struct.unpack_from("<I4s5I", data, 80)
    caps2 = struct.unpack_from("<I", data, 112)[0]
    if not (flags & 0x20000) or not mips:
        mips = 1
    rec = {"w": width, "h": height, "mips": mips, "cube": bool(caps2 & CAPS2_CUBEMAP),
           "volume": bool(caps2 & CAPS2_VOLUME), "full": mips >= full_levels(width, height) and full_levels(width, height) > 1}
    if pf_flags & DDPF_FOURCC:
        four = four_raw.decode("latin-1")
        rec["format"] = four
        if four in ("DXT1", "DXT2", "DXT3", "DXT4", "DXT5") and not rec["volume"]:
            step = 8 if four == "DXT1" else 16
            n = ((width + 3) // 4) * ((height + 3) // 4) * step
            blocks = data[128:128 + n]
            rec["alpha"] = level0_alpha(four, blocks) if len(blocks) == n else None
            rec["short"] = len(blocks) != n
    else:
        rec["format"] = uncompressed_name(pf_flags, bits, r, g, b, a)
    return rec


def archive_entries(path):
    with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        for entry in pkpak.entries(m):
            name, offset, size, stored, compressed = entry
            if not size:
                continue
            blob = m[offset:offset + (stored if compressed else size)]
            yield name, (zlib.decompress(blob) if compressed else bytes(blob))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("data", type=Path)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()
    archives = sorted([p for p in args.data.iterdir() if p.suffix.lower() in (".pak", ".pkm")], key=lambda p: p.name.lower())
    report = {"archives": {}, "formats": collections.Counter(), "unique": collections.Counter(), "images": collections.Counter(),
              "dxt": collections.defaultdict(collections.Counter), "unreadable": []}
    seen = set()
    for path in archives:
        per = collections.Counter()
        try:
            for name, data in archive_entries(path):
                ext = name.rsplit(".", 1)[-1].lower() if "." in name else ""
                if ext not in ("dds", "tga", "jpg", "jpeg", "bmp", "png"):
                    continue
                report["images"][ext] += 1
                per[ext] += 1
                if ext != "dds":
                    continue
                rec = dds_record(data)
                if rec is None:
                    per["dds without header"] += 1
                    continue
                fmt = rec["format"]
                per[fmt] += 1
                report["formats"][fmt] += 1
                digest = hashlib.sha256(data).digest()
                fresh = digest not in seen
                seen.add(digest)
                if fresh:
                    report["unique"][fmt] += 1
                if fmt.startswith("DXT"):
                    c = report["dxt"][fmt]
                    c["entries"] += 1
                    c["unique"] += fresh
                    c["cube"] += rec["cube"]
                    c["volume"] += rec["volume"]
                    c["mip chain full"] += rec["full"]
                    c["single level"] += rec["mips"] == 1
                    c["partial chain"] += rec["mips"] > 1 and not rec["full"]
                    c["alpha used (level 0)"] += bool(rec.get("alpha"))
                    c["opaque (level 0)"] += rec.get("alpha") is False
                    c["short file"] += bool(rec.get("short"))
                    c["non-multiple-of-4"] += (rec["w"] % 4 != 0 or rec["h"] % 4 != 0)
                    c["max side"] = max(c["max side"], rec["w"], rec["h"])
        except Exception as exc:  # an archive this reader cannot open
            report["unreadable"].append(f"{path.name}: {exc}")
            continue
        report["archives"][path.name] = dict(per)
    out = {k: (dict(v) if isinstance(v, collections.Counter) else {f: dict(c) for f, c in v.items()} if k == "dxt" else v)
           for k, v in report.items()}
    text = json.dumps(out, indent=2, sort_keys=True)
    print(text)
    if args.json:
        args.json.write_text(text + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
