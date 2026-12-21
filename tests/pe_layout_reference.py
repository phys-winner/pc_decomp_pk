"""Reference-derived immutable PE ranges. Regenerate with --write; never executes a PE.

All bytes are immutable except writable, non-executable section data. Relocated and
image-address words, directories, import tables/names and TLS metadata stay immutable
even inside writable sections. Thus code/vtables and known initial PE address bindings
are pinned. Remaining writable values are not a semantic compatibility guarantee.
"""
import hashlib
import json
from pathlib import Path
import struct
import sys

import pefile

ROOT = Path(__file__).resolve().parents[1]


def reference_specs():
    modules = json.loads((ROOT / "config/modules.json").read_text(encoding="utf-8"))["modules"]
    image_ranges = []
    for module in modules:
        source = (ROOT / module["path"]).read_bytes()
        assert hashlib.sha256(source).hexdigest() == module["sha256"]
        pe = pefile.PE(data=source, fast_load=True)
        image_ranges.append((pe.OPTIONAL_HEADER.ImageBase, pe.OPTIONAL_HEADER.ImageBase + pe.OPTIONAL_HEADER.SizeOfImage))
        private_base = int(module["base"], 16)
        image_ranges.append((private_base, private_base + pe.OPTIONAL_HEADER.SizeOfImage))
    result = []
    for module in modules:
        if module["file"] not in ("Engine.dll", "Painkiller.exe"):
            continue
        data = (ROOT / module["path"]).read_bytes()
        assert hashlib.sha256(data).hexdigest() == module["sha256"]
        pe = pefile.PE(data=data)
        mutable = bytearray(len(data))
        for section in pe.sections:
            if section.Characteristics & 0x80000000 and not section.Characteristics & 0x20000000:
                start = section.PointerToRawData
                mutable[start:start + section.SizeOfRawData] = b"\x01" * section.SizeOfRawData

        def protect(offset, size):
            assert 0 <= offset <= len(data) and 0 <= size <= len(data) - offset
            mutable[offset:offset + size] = b"\0" * size

        def rva(offset, size, virtual_ok=False):
            if size:
                section = pe.get_section_by_rva(offset)
                if virtual_ok and section and offset >= section.VirtualAddress + section.SizeOfRawData:
                    assert offset + size <= section.VirtualAddress + section.Misc_VirtualSize
                    return  # zero-initialized BSS; its layout is pinned by the section table
                protect(pe.get_offset_from_rva(offset), size)

        for index, directory in enumerate(pe.OPTIONAL_HEADER.DATA_DIRECTORY):
            if directory.VirtualAddress and directory.Size:
                if index == 4:
                    protect(directory.VirtualAddress, directory.Size)
                else:
                    rva(directory.VirtualAddress, directory.Size)
        for group in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
            rva(group.struct.Name, len(group.dll) + 1)
            rva(group.struct.FirstThunk, (len(group.imports) + 1) * 4)
            if group.struct.OriginalFirstThunk:
                rva(group.struct.OriginalFirstThunk, (len(group.imports) + 1) * 4)
            for entry in group.imports:
                if entry.name and not entry.import_by_ordinal:
                    protect(entry.name_offset - 2, len(entry.name) + 3)
        for group in getattr(pe, "DIRECTORY_ENTRY_DELAY_IMPORT", []):
            assert group.struct.grAttrs == 1, "reference delayed imports must use RVAs"
            rva(group.struct.szName, len(group.dll) + 1)
            rva(group.struct.phmod, 4, virtual_ok=True)
            for name in ("pIAT", "pINT", "pBoundIAT", "pUnloadIAT"):
                if getattr(group.struct, name):
                    rva(getattr(group.struct, name), (len(group.imports) + 1) * 4)
            for entry in group.imports:
                if entry.name and not entry.import_by_ordinal:
                    protect(entry.name_offset - 2, len(entry.name) + 3)
        for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
            for entry in block.entries:
                assert entry.type in (0, 3)
                if entry.type == 3:
                    rva(entry.rva, 4)
        tls = getattr(pe, "DIRECTORY_ENTRY_TLS", None)
        if tls:
            base = pe.OPTIONAL_HEADER.ImageBase
            if tls.struct.AddressOfIndex:
                rva(tls.struct.AddressOfIndex - base, 4, virtual_ok=True)
            if tls.struct.StartAddressOfRawData:
                rva(tls.struct.StartAddressOfRawData - base, tls.struct.EndAddressOfRawData - tls.struct.StartAddressOfRawData)
            if tls.struct.AddressOfCallBacks:
                at = pe.get_offset_from_rva(tls.struct.AddressOfCallBacks - base)
                while True:
                    value, = struct.unpack_from("<I", data, at)
                    protect(at, 4)
                    at += 4
                    if not value:
                        break
        for debug in getattr(pe, "DIRECTORY_ENTRY_DEBUG", []):
            if debug.struct.SizeOfData:
                protect(debug.struct.PointerToRawData, debug.struct.SizeOfData)
        config = getattr(pe, "DIRECTORY_ENTRY_LOAD_CONFIG", None)
        if config:
            for name in ("SEHandler", "GuardCFFunction"):
                table = getattr(config.struct, name + "Table", 0)
                count = getattr(config.struct, name + "Count", 0)
                if count:
                    rva(table - pe.OPTIONAL_HEADER.ImageBase, count * 4)
        # Also pin initial image pointers that a producer omitted from the relocations.
        for section in pe.sections:
            if section.Characteristics & 0x80000000:
                for at in range(section.PointerToRawData, section.PointerToRawData + section.SizeOfRawData - 3):
                    value, = struct.unpack_from("<I", data, at)
                    if any(low <= value < high for low, high in image_ranges):
                        protect(at, 4)
        ranges = []
        at = 0
        normalized = bytearray(data)
        while at < len(data):
            if not mutable[at]:
                at += 1
                continue
            start = at
            while at < len(data) and mutable[at]:
                at += 1
            ranges.append((start, at - start))
            normalized[start:at] = b"\0" * (at - start)
        result.append(dict(name=module["file"], size=len(data), sha256=module["sha256"],
                           layout=hashlib.sha256(normalized).hexdigest(), ranges=ranges))
    return result


def java_source(specs):
    rows = []
    for spec in specs:
        ranges = ";".join(f"{a:x}:{b:x}" for a, b in spec["ranges"])
        rows.append(f'        new Spec("{spec["name"]}", {spec["size"]}, "{spec["sha256"]}", "{spec["layout"]}",\n            "{ranges}")')
    return '''package org.painkiller.port;

import java.io.*;
import java.util.*;

/** Generated reference constants: tests/pe_layout_reference.py --write; source hashes are pinned. */
final class ExecutableLayout {
    static final class Spec {
        final String name, sourceHash, layoutHash;
        final int size;
        final int[][] mutable;
        Spec(String name,int size,String sourceHash,String layoutHash,String ranges) {
            this.name=name; this.size=size; this.sourceHash=sourceHash; this.layoutHash=layoutHash;
            String[] parts=ranges.split(";"); mutable=new int[parts.length][2];
            for (int i=0;i<parts.length;i++) {
                String[] pair=parts[i].split(":");
                mutable[i][0]=Integer.parseInt(pair[0],16); mutable[i][1]=Integer.parseInt(pair[1],16);
            }
        }
    }
    static final Spec[] SPECS={
''' + ",\n".join(rows) + '''
    };
    static Spec spec(String name) {
        for (Spec spec:SPECS) if (spec.name.equalsIgnoreCase(name)) return spec;
        return null;
    }
    static boolean compatible(String name,byte[] image) throws IOException {
        Spec spec=spec(name);
        if (spec==null || image.length!=spec.size) return false;
        byte[] normalized=image.clone();
        for (int[] range:spec.mutable) Arrays.fill(normalized,range[0],range[0]+range[1],(byte)0);
        return spec.layoutHash.equals(ExecutableCheck.sha256(new ByteArrayInputStream(normalized)));
    }
}
'''


def c_source(specs):
    rows = []
    for index, spec in enumerate(specs):
        rows.append(f'static const uint32_t pk_mutable_{index}[][2]={{\n' +
                    ",\n".join(f'    {{0x{a:x}u,0x{b:x}u}}' for a, b in spec["ranges"]) + "\n};")
    rows.append('''static int pk_exe_layout_ok(const char *name,const uint8_t *bytes,size_t size)
{
    const uint32_t (*ranges)[2]=NULL; size_t count=0;
    const char *expected=NULL;
''')
    for index, spec in enumerate(specs):
        rows.append(f'    {"else " if index else ""}if (!strcmp(name,"{spec["name"]}")) {{\n'
                    f'        if (size!={spec["size"]}u) return 0;\n'
                    f'        ranges=pk_mutable_{index}; count=sizeof pk_mutable_{index}/sizeof pk_mutable_{index}[0];\n'
                    f'        expected="{spec["layout"]}";\n    }}')
    rows.append('''    else return 0;
    uint8_t *copy=malloc(size), digest[32];
    if (!copy) return 0;
    memcpy(copy,bytes,size);
    for (size_t i=0;i<count;i++) memset(copy+ranges[i][0],0,ranges[i][1]);
    sha256(copy,size,digest); free(copy);
    static const char hex[]="0123456789abcdef";
    for (int i=0;i<32;i++) if (hex[digest[i]>>4]!=expected[i*2] || hex[digest[i]&15]!=expected[i*2+1]) return 0;
    return 1;
}
''')
    return "/* Generated by tests/pe_layout_reference.py --write from config/modules.json SHA-256 inputs. */\n" + "\n".join(rows)


if __name__ == "__main__":
    specs = reference_specs()
    print(json.dumps([{k: v for k, v in spec.items() if k != "ranges"} | {"mutable_ranges": len(spec["ranges"])} for spec in specs], indent=2))
    if "--write" in sys.argv:
        (ROOT / "android/app/src/org/painkiller/port/ExecutableLayout.java").write_text(java_source(specs), encoding="utf-8", newline="\n")
        (ROOT / "android/host/pk_exe_layout.h").write_text(c_source(specs), encoding="utf-8", newline="\n")
