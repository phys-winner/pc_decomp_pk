"""Layout-pinned SwitchMenu guard after a failed Game:Init (stock Engine.dll)."""


def rewrite(payload):
    marker = b"/* PK_MENU_INIT_GUARD */\n"
    if marker in payload or b"void sub_1001D770(void) {" not in payload:
        return payload
    conversion = b"    RECOMP_CALL(sub_10146CC0); /* 0x1001D8B1: call 0x10146cc0 */"
    name = b"    RECOMP_CALL(sub_10146FB0); /* 0x1001D8A2: call 0x10146fb0 */"
    if payload.count(conversion) != 1 or payload.count(name) != 1:
        raise RuntimeError("unexpected SwitchMenu Lev._Name layout")
    # Script::Object stores its type at +8 (10146E90). Its string conversion
    # 10146CC0 returns the TString payload at +0x10 without a type check.
    # eax/ecx address Lev._Name's temporary, before the C string constructor.
    hook = b'''    if (MEM32(ecx + 8) != 4 || !MEM32(ecx + 0x10)) {
        extern void void_log(const char *fmt, ...);
        extern void void_process_exit(uint32_t code, int detach);
        void_log("[script] initialization failed: Lev._Name is missing; process exit 65");
        void_process_exit(65, 0);
    }
'''
    return marker + payload.replace(conversion, hook + conversion)
