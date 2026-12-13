/* Included in the extracted real host/Lua test translation unit. */
#include <time.h>
unsigned char test_memory[1 << 20];
struct void_resolve_entry void_resolve_cache[1u << RECOMP_RESOLVE_CACHE_BITS];
int void_resolve_count_thunks = 1;
static unsigned reports, logs, original_calls, executions;
static uint32_t fail_status = 1, fail_type = 4;
static int fail_report, mode;
enum { L = 0x1000, G = 0x2000, STACK = 0x3000, CI = 0x6000, UV = 0x7000, STR = 0x8000, CSTACK = 0xF000 };

void void_log(const char *fmt, ...) { (void)fmt; ++logs; }
void void_fatal(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); abort();
}
void void_lift_trap(uint32_t va, const char *why) { void_fatal("trap %08x %s", va, why); }
int void_vm_writable(uint32_t address, uint32_t size) { return address && address + size < sizeof test_memory; }
char *void_path_to_host(const char *path) { (void)path; return NULL; }
void sub_1014E5C0(void) { abort(); } /* enlarged CallInfo array is not used */
void sub_10287C64(void) { abort(); } /* reaching exit(1) fails the test */
void sub_10286CEC(void) { abort(); } /* no changed guest SEH chain in fixture */
void sub_10286D2E(void) { abort(); }
void sub_10286DC2(void) { g_esp += 4; } /* CRT unwind notification, no SEH frames */
void sub_10292617(void) { g_eax = 1; g_esp += 4; } /* readable jmp_buf */
void sub_10157D90(void) { g_eax = STR; g_esp += 4; } /* OOM's preinterned string */

static void raise_error(uint32_t status)
{
    uint32_t args[2] = {L, status};
    void_call_guest(0x1014E450, 2, args, 0);
    abort();
}
static void panic_fixture(void)
{
    ++reports;
    assert(pk_script_reporting && MEM32(L + 0x14) == CI + 24);
    assert(MEM32(L + 0x58) && MEM16(L + 0x2E) == 7);
    if (fail_report) raise_error(4);
    /* A real panic reporter may reallocate the Lua stack. Move it and the
     * open upvalue, as luaD_reallocstack does, before returning. */
    if (mode == 3) {
        memcpy(GPTR(STACK + 0x1000), GPTR(STACK), 0x100);
        MEM32(L + 0x1C) += 0x1000;
        MEM32(L + 8) += 0x1000;
        MEM32(L + 12) += 0x1000;
        MEM32(CI) += 0x1000;
        MEM32(CI + 24) += 0x1000;
        MEM32(UV + 8) += 0x1000;
    }
    g_esp += 4;
    g_eax = 0;
}

/* A Lua function with nested frames, captured locals and a pending error.
 * Lua's actual luaD_pcall/luaF_close must undo all these changes. */
__attribute__((noinline)) void sub_1014EBE0(void)
{
    ++executions;
    uint32_t func = MEM32(g_esp + 8), nresults = MEM32(g_esp + 12);
    if (mode == 1) {
        uint32_t count = (int32_t)nresults < 0 ? 2 : nresults;
        for (uint32_t i = 0; i < count; ++i) { MEM32(func + 16 * i) = 3; MEM32(func + 16 * i + 8) = 42 + i; }
        MEM32(L + 8) = func + 16 * count;
        g_esp += 4;
        return;
    }
    if (mode == 2) { /* nested Lua pcall: catch without entering our reporter */
        uint32_t oldtop = MEM32(L + 8) - MEM32(L + 0x1C);
        uint32_t args[5] = {L, 0x1234, 0, oldtop, 0};
        assert(void_call_guest(0x1014F010, 5, args, 0) == 1);
        MEM32(L + 8) = func;
        g_esp += 4;
        return;
    }
    MEM16(L + 0x2E) = 7;
    MEM8(L + 0x31) = 0; /* as while running __gc */
    MEM32(L + 0x14) = CI + 24;
    MEM32(L + 12) = func + 16;
    MEM32(CI + 24) = func + 16;
    MEM32(L + 0x50) = UV;
    MEM32(UV) = 0;
    MEM32(UV + 8) = func + 16;
    MEM32(func + 16) = 3;
    MEM32(func + 24) = 99;
    MEM32(func + 32) = fail_type;
    MEM32(func + 40) = STR;
    MEM32(L + 8) = func + 48;
    g_fp_top = 5;
    g_fp_sp += 3;
    g_ebx = 0xBAD; g_esi = 0xBAD; g_edi = 0xBAD; g_ebp = 0xBAD;
    raise_error(fail_status);
}
static void inner_error(void) { raise_error(1); }
/* Nested path is intentionally not protected again by the adapter. */
static void original_lua_call(void) { ++original_calls; g_esp += 4; }
static void lua_call_entry(void) { if (!pk_script_call()) original_lua_call(); }
recomp_func_t void_resolve(uint32_t va)
{
    switch (va) {
    case 0x1014E450: return sub_1014E450;
    case 0x1014F010: return sub_1014F010;
    case 0x10148610: return sub_10148610;
    case 0xABCD: return panic_fixture;
    case 0x1234: return inner_error;
    }
    void_fatal("unresolved %08x", va); return NULL;
}

static void setup(void)
{
    memset(test_memory, 0, 0x10000);
    g_fs_base = 0x200;
    MEM32(g_fs_base) = 0xFFFFFFFF;
    g_esp = CSTACK;
    MEM32(g_esp) = RECOMP_RETADDR;
    MEM32(g_esp + 4) = L; MEM32(g_esp + 8) = 1; MEM32(g_esp + 12) = 0;
    g_ebx = 11; g_esi = 22; g_edi = 33; g_ebp = 44;
    g_fp_top = 0;
    g_fp_sp = RECOMP_X87_SLOTS / 2;
    MEM32(L + 0x10) = G;
    MEM32(G + 0x28) = 0xABCD;
    MEM32(G + 0x20) = 0x100000;
    MEM32(L + 0x1C) = STACK;
    MEM32(L + 0x20) = 64;
    MEM32(L + 0x28) = CI;
    MEM32(L + 0x14) = CI;
    MEM32(CI) = STACK;
    MEM32(L + 12) = STACK;
    MEM32(L + 8) = STACK + 32;
    MEM16(L + 0x2E) = 1;
    MEM8(L + 0x31) = 1;
    MEM32(L + 0x5C) = 0x123;
    memcpy(GPTR(STR + 16), "test script failure", 20);
    MEM32(STR + 12) = 19;
    /* Original Engine.dll luaD_seterrorobj switch table, statuses 1..5. */
    const uint32_t labels[5] = {0x1014E414, 0x1014E42B, 0x1014E414, 0x1014E3D2, 0x1014E3F3};
    memcpy(GPTR(0x1014E434), labels, sizeof labels);
}
static void failed_call(int32_t results)
{
    setup(); MEM32(CSTACK + 12) = (uint32_t)results;
    lua_call_entry();
    uint32_t base = mode == 3 ? STACK + 0x1000 : STACK;
    uint32_t count = results < 0 ? 0 : (uint32_t)results;
    assert(g_esp == CSTACK + 4 && g_ebp == 44 && g_ebx == 11 && g_esi == 22 && g_edi == 33);
    assert(MEM32(L + 8) == base + 16 * count && MEM32(L + 12) == base);
    for (uint32_t i = 0; i < count; ++i) assert(!MEM32(base + 16 * i));
    assert(!MEM32(L + 0x58) && MEM32(L + 0x14) == CI && MEM16(L + 0x2E) == 1);
    assert(MEM8(L + 0x31) == 1 && MEM32(L + 0x5C) == 0x123);
    assert(!MEM32(L + 0x50) && MEM32(UV + 8) == UV + 16 && MEM32(UV + 24) == 99);
    assert(MEM32(G + 0x20) == 0x100000 && !pk_script_reporting && !pk_script_active && !g_fp_top);
    assert(g_fp_sp == RECOMP_X87_SLOTS / 2);
}

static void benchmark(void)
{
    const unsigned n = 1000000;
    mode = 1; setup();
    clock_t start = clock();
    for (unsigned i = 0; i < n; ++i) {
        g_esp = CSTACK;
        MEM32(L + 8) = STACK + 32;
        lua_call_entry();
    }
    double protected_ns = (double)(clock() - start) * 1e9 / CLOCKS_PER_SEC / n;
    start = clock();
    MEM32(CSTACK + 8) = STACK;
    for (unsigned i = 0; i < n; ++i) {
        g_esp = CSTACK;
        MEM32(L + 8) = STACK + 32;
        sub_1014EBE0();
    }
    double direct_ns = (double)(clock() - start) * 1e9 / CLOCKS_PER_SEC / n;
    printf("PC fixture boundary: protected %.0f ns/call, direct body %.0f ns/call, delta %.0f ns/call (not an Android measurement)\n",
           protected_ns, direct_ns, protected_ns - direct_ns);
}

int main(void)
{
    failed_call(0); assert(reports == 1);
    failed_call(1); failed_call(4); failed_call(-1); assert(reports == 1);
    fail_type = 5; failed_call(2); assert(reports == 2); /* table error */
    fail_type = 4;
    mode = 3; /* force another distinct error so the reporter reallocates */
    fail_status = 3; failed_call(1); assert(reports == 3);
    mode = 0; fail_status = 4; failed_call(0); assert(reports == 3);
    fail_status = 5; failed_call(0); assert(reports == 3);
    fail_status = 2; fail_report = 1; failed_call(2); assert(reports == 4);
    fail_report = 0; fail_status = 1;
    for (int i = 0; i < 10000; ++i) failed_call(1);
    assert(reports == 4 && logs < 40); /* includes the host's first 16 [jmp] diagnostics */
    mode = 2; setup(); lua_call_entry(); assert(reports == 4 && !MEM32(L + 0x58));
    setup(); MEM32(L + 0x58) = 0x500; lua_call_entry(); assert(original_calls == 1);
    mode = 1;
    for (int results = -1; results <= 3; ++results) {
        setup(); MEM32(CSTACK + 12) = (uint32_t)results; lua_call_entry();
        assert(g_esp == CSTACK + 4 && MEM32(L + 8) == STACK + 16 * (results < 0 ? 2 : results));
        if (results) assert(MEM32(STACK) == 3 && MEM32(STACK + 8) == 42);
    }
    setup();
    for (unsigned i = 0; i < 600; ++i) {
        g_esp = CSTACK - i * 32;
        MEM32(g_esp) = RECOMP_RETADDR;
        MEM32(g_esp + 4) = L; MEM32(g_esp + 8) = 1; MEM32(g_esp + 12) = 0;
        MEM32(L + 8) = STACK + 32;
        lua_call_entry();
    }
    assert(guest_jmp_count < 16);
    setup();
    unsigned full = 0, logs_before = logs;
    for (unsigned i = 0; i < 10000; ++i) {
        int len = snprintf((char *)GPTR(STR + 16), 64, "distinct error %u", i);
        MEM32(STR + 12) = (uint32_t)len;
        MEM32(STACK + 16) = 4; MEM32(STACK + 24) = STR;
        full += pk_script_first(L, 2);
    }
    assert(full < 64 && pk_script_message_count == 64 && logs - logs_before < 12);
    puts("PASS actual lifted Lua cleanup, MSVC longjmp, nil results, upvalues, __gc hooks, OOM, reporter failure, stack relocation, nested pcall and 10000 errors");
    benchmark();
    return 0;
}
