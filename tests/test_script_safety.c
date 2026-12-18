/* Exercise the real PMENU adapters with a guest Lua-stack/register fixture. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t memory[4096];
/* GEngine lies far above the fixture: its pointer gets the last word. */
#define GPTR(a) ((uint8_t *)memory + ((a) == 0x14FEBE68u ? sizeof memory - 4u : (a)))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEM8(a) (*(uint8_t *)GPTR(a))
typedef void (*void_fn)(void);
typedef struct { uint32_t words[24]; } void_regs;
static void_regs registers;
#define g_eax registers.words[0]
#define g_esp registers.words[4]
static void void_regs_save(void_regs *r) { *r = registers; }
static void void_regs_load(const void_regs *r) { registers = *r; }
static unsigned logs, interns, calls, expected_mask, expected_top;
static void_regs expected_registers;
static void void_log(const char *fmt, ...) { (void)fmt; ++logs; }
static void void_fatal(const char *fmt, ...) { (void)fmt; abort(); }
static uint32_t void_gstrdup(const char *s) { assert(!*s); return 8000; }
static uint32_t void_call_guest(uint32_t va, int n, const uint32_t *args, int pops)
{
    assert(va == 0x10157D90u && n == 3 && !pops);
    assert(args[0] == 256 && args[1] == 8000 && !args[2]);
    ++interns;
    memset(&registers, 0xCD, sizeof registers); /* helper may clobber any register */
    return 9000;
}
static void original(void)
{
    assert(!memcmp(&registers, &expected_registers, sizeof registers));
    assert(MEM32(g_esp) == 0xDEADBEEF && MEM32(g_esp + 4) == 256);
    assert(MEM32(256 + 8) == expected_top);
    for (unsigned arg = 1; arg <= 8; ++arg) {
        uint32_t slot = 1024 + 16 * (arg - 1);
        if (expected_mask & (1u << (arg - 1)))
            assert(MEM32(slot) == 4 && MEM32(slot + 8) == 9000);
    }
    ++calls;
    g_esp += 4; /* original cdecl callback consumes only its return slot */
    registers.words[0] = 0;
}
/* Independent signatures, not derived from the adapter's own masks. */
static const struct { uint32_t va; unsigned mask; } signatures[] = {
    {0x10075A40,6}, {0x10075C90,6}, {0x10075F00,6}, {0x100761E0,6},
    {0x10078500,2}, {0x10079750,2}, {0x100798C0,2}, {0x100764C0,63},
    {0x10076A20,2}, {0x10076C80,6}, {0x10076ED0,22}, {0x100771C0,6},
    {0x100774A0,6}, {0x10077720,22}, {0x10077A10,22}, {0x10078270,6},
    {0x100786D0,63}, {0x100794F0,7}, {0x10079050,7}, {0x100792A0,7},
    {0x1007BBD0,3}, {0x1007BD50,63},
    {0x10079DE0,10}, {0x1007A000,6}, {0x1007AC50,6}
};
#define COUNT (sizeof signatures / sizeof *signatures)
static void_fn dispatch[COUNT + 1]; /* the last one: AddServerToList */
static void_fn void_dispatch_find(uint32_t va);
static void void_dispatch_add(uint32_t va, void_fn fn);
#include "../android/host/pk_menu_safety.h"
static unsigned find_index(uint32_t va)
{
    for (unsigned i = 0; i < COUNT; ++i) if (signatures[i].va == va) return i;
    if (va == 0x1007E3B0u) return COUNT;
    abort();
}
static void_fn void_dispatch_find(uint32_t va) { return dispatch[find_index(va)]; }
static void void_dispatch_add(uint32_t va, void_fn fn) { dispatch[find_index(va)] = fn; }
static void setup(unsigned count)
{
    memset(memory, 0, sizeof memory);
    for (unsigned i = 0; i < 24; ++i) registers.words[i] = 0x12340000 + i;
    g_esp = 128;
    MEM32(g_esp) = 0xDEADBEEF;
    MEM32(g_esp + 4) = 256;
    MEM32(256 + 12) = 1024;
    MEM32(256 + 8) = 1024 + 16 * count;
    MEM32(1024) = 4; MEM32(1032) = 8500; /* item name */
    expected_registers = registers;
    logs = interns = calls = expected_mask = 0;
    expected_top = MEM32(256 + 8);
}
int main(void)
{
    assert(COUNT == sizeof pk_menu_safe_entries / sizeof *pk_menu_safe_entries);
    for (unsigned i = 0; i <= COUNT; ++i) dispatch[i] = original;
    pk_menu_safety_install();
    pk_menu_safety_install(); /* repeated installation must not wrap itself */
    for (unsigned i = 0; i < COUNT; ++i) {
        unsigned mask = signatures[i].mask;
        assert(pk_menu_safe_entries[i].va == signatures[i].va);
        assert(pk_menu_safe_entries[i].strings == mask);
        setup(8); /* all text nil, optional/numeric arguments stay nil */
        expected_mask = mask & ~1u;
        dispatch[i]();
        assert(logs == 1 && interns == 1 && calls == 1 && g_esp == 132);
        for (unsigned arg = 2; arg <= 8; ++arg)
            if (!(mask & (1u << (arg-1)))) assert(!MEM32(1024+16*(arg-1)));
        assert(MEM32(1032) == 8500);

        setup(8); /* number-to-string conversion stays with Lua */
        for (unsigned arg = 1; arg <= 8; ++arg) MEM32(1024+16*(arg-1)) = arg % 2 ? 4 : 3;
        dispatch[i]();
        assert(!logs && !interns && calls == 1 && MEM32(1040) == 3);

        setup(1); /* omitted text/description */
        expected_mask = mask & ~1u;
        for (unsigned arg = 1; arg <= 6; ++arg)
            if (mask & (1u << (arg-1))) expected_top = 1024+16*arg;
        dispatch[i]();
        assert(logs == 1 && calls == 1 && g_esp == 132);

        setup(8); /* bool/table cannot be converted to a C string */
        MEM32(1040) = 1; MEM32(1056) = 5;
        expected_mask = mask & ~1u;
        dispatch[i]();
        assert(logs == 1 && calls == 1);
        if (mask & 1u) {
            setup(0); /* missing name also feeds the non-null constructor */
            expected_mask = mask;
            for (unsigned arg = 1; arg <= 6; ++arg)
                if (mask & (1u << (arg-1))) expected_top = 1024+16*arg;
            dispatch[i]();
            assert(logs == 1 && calls == 1);
        }
    }
    /* AddServerToList: the original runs only when the engine has a server browser. */
    setup(2);
    dispatch[COUNT]();
    assert(!calls && !g_eax && g_esp == 132);           /* no engine */
    setup(2);
    MEM32(0x14FEBE68u) = 12000;
    dispatch[COUNT]();
    assert(!calls && !g_eax && g_esp == 132);           /* master: unavailable */
    setup(2);
    MEM32(0x14FEBE68u) = 12000;
    MEM8(12380) = 1;
    dispatch[COUNT]();
    assert(calls == 1 && g_esp == 132);
    puts("PASS PMENU text guards, dispatch, cdecl stack and register preservation");
    return 0;
}
