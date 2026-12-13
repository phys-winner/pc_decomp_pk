"""Wrap lifted Lua calls and release completed guest jump buffers in build payloads."""

ENTRIES = {
    b"sub_101485F0": b"if (pk_script_call()) return;",
    b"sub_1014E450": b"pk_script_before_throw();",
}


def rewrite(payload):
    marker = b"/* PK_SCRIPT_RECOVERY_WRAPPED */\n"
    if marker in payload:
        return payload
    changed = False
    # rawrunprotected's lj lives at ebp-0x48, with its MSVC jmp_buf at +4.
    # Both epilogues end identically. Keep this release inside the actual
    # owning function (a wrapper has a different host stack lifetime).
    start = payload.find(b"void sub_1014E490(void) {")
    if start >= 0:
        end = payload.index(b"\nvoid sub_", start + 10)
        body = payload[start:end]
        epilogue = b"    esp = ebp;"
        if body.count(epilogue) != 2 or b"RECOMP_MSVC_SETJMP(sub_10288344)" not in body:
            raise RuntimeError("unexpected luaD_rawrunprotected layout")
        body = body.replace(epilogue, b"    void_guest_jmp_leave(ebp - 0x44u);\n" + epilogue)
        payload = (b"extern void void_guest_jmp_leave(unsigned env);\n" +
                   payload[:start] + body + payload[end:])
        changed = True
    for symbol, hook in ENTRIES.items():
        signature = b"void " + symbol + b"(void) {"
        if signature not in payload:
            continue
        if payload.count(signature) != 1:
            raise RuntimeError("duplicate Lua entry: " + symbol.decode())
        original = symbol + b"_recovery_original"
        declaration = b"extern int pk_script_call(void);\nextern void pk_script_before_throw(void);\n"
        if symbol == b"sub_101485F0":
            # A normal build without the rewrite must fail at link time,
            # rather than silently ship lua_call without recovery again.
            declaration += b"const unsigned pk_script_recovery_abi = 1;\n"
        wrapper = (b"void " + original + b"(void);\n" + signature + b"\n    " + hook +
                   b"\n    " + original + b"();\n}\n\nvoid " + original + b"(void) {")
        payload = declaration + payload.replace(signature, wrapper)
        changed = True
    return marker + payload if changed else payload
