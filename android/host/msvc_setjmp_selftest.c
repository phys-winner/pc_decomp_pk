/* Drives RECOMP_MSVC_SETJMP and void_guest_jmp_try_resume. The lifted CRT
 * saves RECOMP_RETADDR and returns; longjmp must land in this function with
 * the longjmp value instead of returning from the callee. */
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"

extern void void_log(const char *fmt, ...);
extern void void_fatal(const char *fmt, ...);
extern uint32_t void_galloc(uint32_t size);
extern void void_gfree(uint32_t va);

static int g_longjmp_returned;

static void fake_setjmp(void)
{
    uint32_t env = MEM32(esp + 4);
    MEM32(env) = ebp;
    MEM32(env + 4) = ebx;
    MEM32(env + 8) = edi;
    MEM32(env + 12) = esi;
    MEM32(env + 0x10) = esp;
    MEM32(env + 0x14) = MEM32(esp);
    MEM32(env + 0x18) = g_fs_base;
    MEM32(env + 0x20) = 0x56433230u;
    eax = 0;
    esp += 4;
}

static void fake_longjmp(void)
{
    uint32_t env = MEM32(esp + 4);
    uint32_t value = MEM32(esp + 8);
    ebp = MEM32(env);
    ebx = MEM32(env + 4);
    edi = MEM32(env + 8);
    esi = MEM32(env + 12);
    eax = value ? value : 1;
    esp = MEM32(env + 0x10) + 4;
    void_guest_jmp_try_resume();
    g_longjmp_returned = 1;
}

void void_msvc_setjmp_selftest(void)
{
    uint32_t _cf = 0;
    uint32_t _flag_k = 0;
    uint32_t _flag_a = 0, _flag_b = 0;
    uint32_t saved_eax = g_eax, saved_ecx = g_ecx, saved_edx = g_edx, saved_ebx = g_ebx;
    uint32_t saved_esp = g_esp, saved_ebp = g_ebp, saved_esi = g_esi, saved_edi = g_edi;
    uint32_t stack = void_galloc(0x1000);
    uint32_t env = void_galloc(0x40);
    uint32_t top;
    if (!stack || !env) void_fatal("static setjmp selftest allocation failed");
    top = (stack + 0x1000u) & ~3u;
    g_esp = top;
    g_ebx = 0x10;
    g_esi = 0x20;
    g_edi = 0x30;
    g_ebp = 0x40;
    g_longjmp_returned = 0;

    PUSH32(esp, 0);
    PUSH32(esp, env);
    RECOMP_MSVC_SETJMP(fake_setjmp);
    if (eax != 0) void_fatal("static setjmp first return is %08X", eax);
    esp += 8;
    if (esp != top) void_fatal("static setjmp success esp %08X", esp);

    g_ebx = 0x11111111;
    g_esi = 0x22222222;
    g_edi = 0x33333333;
    g_ebp = 0x44444444;
    PUSH32(esp, 0);
    PUSH32(esp, env);
    RECOMP_MSVC_SETJMP(fake_setjmp);
    if (eax == 0) {
        PUSH32(esp, 7);
        PUSH32(esp, env);
        RECOMP_CALL(fake_longjmp);
        void_fatal("static longjmp returned into its caller");
    }
    if (eax != 7 || g_longjmp_returned || ebx != 0x11111111 || esi != 0x22222222 ||
        edi != 0x33333333 || ebp != 0x44444444)
        void_fatal("static longjmp resume eax=%08X fell=%d ebx=%08X esi=%08X edi=%08X ebp=%08X",
            eax, g_longjmp_returned, ebx, esi, edi, ebp);
    esp += 8;
    if (esp != top) void_fatal("static longjmp esp %08X expected %08X", esp, top);

    g_eax = saved_eax; g_ecx = saved_ecx; g_edx = saved_edx; g_ebx = saved_ebx;
    g_esp = saved_esp; g_ebp = saved_ebp; g_esi = saved_esi; g_edi = saved_edi;
    void_gfree(env);
    void_gfree(stack);
    void_log("[selftest] static MSVC setjmp/longjmp PASS");
}
