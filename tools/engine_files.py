"""Guard the engine archive extractor against unreadable members."""


def rewrite(payload):
    marker = b"/* PK_EXTRACT_OPEN_GUARD */"
    if marker in payload or b"void sub_10181A80(void) {" not in payload:
        return payload
    read = b"    esi = eax; /* 0x10181C1B: mov esi, eax */"
    cleanup = b"    eax = MEM32(esp + 0x18); /* 0x10181C9E: mov eax, dword ptr [esp + 0x18] */"
    if payload.count(read) != 1 or payload.count(cleanup) != 1:
        raise RuntimeError("unexpected GPack::ExtractPack layout")
    # An empty-named member observed in a saved PAK cannot be addressed by
    # OpenFile; the original then dereferences its NULL result.
    # Preserve the archive bytes and the cleanup of the filename temporary,
    # advancing to the next member as for an empty stream. Named files retain
    # the original extraction path. This also handles a failed member open.
    hook = b"""    if (!eax) {
        extern void void_log(const char *fmt, ...);
        void_log("[files] ExtractPack: skipped unreadable member '%s'", (const char *)GPTR(ebp));
        goto pk_extract_cleanup;
    }
"""
    return marker + b"\n" + payload.replace(read, hook + read).replace(cleanup, b"pk_extract_cleanup:\n" + cleanup)
