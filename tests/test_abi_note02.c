/* Note 02 minimum checks 1-5 against the shipped host ABI.
 * The binary links the host objects; it does not reimplement them.
 * Check 6 (same scene versus the original PC) is not this program.
 */
#include "host.h"

#include <fenv.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static pthread_mutex_t expect_lock = PTHREAD_MUTEX_INITIALIZER;

static void expect(int condition, const char *name)
{
    pthread_mutex_lock(&expect_lock);
    if (condition) printf("PASS %s\n", name);
    else {
        printf("FAIL %s\n", name);
        ++failures;
    }
    pthread_mutex_unlock(&expect_lock);
}

static void expect_u32(const char *name, uint32_t got, uint32_t want)
{
    pthread_mutex_lock(&expect_lock);
    if (got == want) printf("PASS %s\n", name);
    else {
        printf("FAIL %s got %08X want %08X\n", name, got, want);
        ++failures;
    }
    pthread_mutex_unlock(&expect_lock);
}

static void expect_i64(const char *name, int64_t got, int64_t want)
{
    pthread_mutex_lock(&expect_lock);
    if (got == want) printf("PASS %s\n", name);
    else {
        printf("FAIL %s got %lld want %lld\n", name, (long long)got, (long long)want);
        ++failures;
    }
    pthread_mutex_unlock(&expect_lock);
}

static void expect_f64(const char *name, double got, double want)
{
    pthread_mutex_lock(&expect_lock);
    if (got == want) printf("PASS %s\n", name);
    else {
        printf("FAIL %s got %.17g want %.17g\n", name, got, want);
        ++failures;
    }
    pthread_mutex_unlock(&expect_lock);
}

static double from_bits(uint64_t bits)
{
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static uint64_t to_bits(double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

/* The game's ExitProcess lives in main.c, which this suite does not link.
 * Nothing under test calls it; a trap would exit the process either way. */
void void_process_exit(uint32_t code, int run_detach)
{
    void_log("[abi] process exit %u detach %d", code, run_detach);
    _exit(70);
}

/* ---- check 4: shipped rounding helpers, no guest image ---- */

static void check_rounding(void)
{
    const uint16_t near = 0x027F; /* RC = nearest-even */
    const uint16_t down = 0x067F; /* RC = floor */
    const uint16_t up = 0x0A7F;   /* RC = ceil */
    const uint16_t chop = 0x0E7F; /* RC = trunc */
    const double indefinite = -2147483648.0;

    fesetround(FE_TONEAREST);
    expect_f64("half 1.5 nearest-even", fp_round_cw(1.5, near), 2.0);
    expect_f64("half 2.5 nearest-even", fp_round_cw(2.5, near), 2.0);
    expect_f64("half 0.5 nearest-even", fp_round_cw(0.5, near), 0.0);
    expect_f64("half -1.5 nearest-even", fp_round_cw(-1.5, near), -2.0);
    expect_f64("half 1.5 floor", fp_round_cw(1.5, down), 1.0);
    expect_f64("half 1.5 ceil", fp_round_cw(1.5, up), 2.0);
    expect_f64("half 1.5 trunc", fp_round_cw(1.5, chop), 1.0);
    expect_f64("half -1.5 floor", fp_round_cw(-1.5, down), -2.0);
    expect_f64("half -1.5 ceil", fp_round_cw(-1.5, up), -1.0);
    expect_f64("half -1.5 trunc", fp_round_cw(-1.5, chop), -1.0);

    expect_f64("int32 max stays", fp_round_i32(2147483647.0, near), 2147483647.0);
    expect_f64("int32 min stays", fp_round_i32(-2147483648.0, near), indefinite);
    expect_f64("int32 one past max is indefinite", fp_round_i32(2147483648.0, near), indefinite);
    expect_f64("half past int32 max is indefinite", fp_round_i32(2147483647.5, near), indefinite);
    expect_f64("NaN fistp is indefinite", fp_round_i32(NAN, near), indefinite);
    expect_f64("+inf fistp is indefinite", fp_round_i32(INFINITY, chop), indefinite);
    expect_f64("-inf fistp is indefinite", fp_round_i32(-INFINITY, down), indefinite);

    expect_i64("fistp qword uses the exact shadow", fp_st0_to_i64(3.0, 3, near), 3);
    expect_i64("fistp qword half nearest-even", fp_st0_to_i64(1.5, 0, near), 2);
    expect_i64("fistp qword half floor", fp_st0_to_i64(1.5, 0, down), 1);
    expect_i64("fistp qword NaN is indefinite", fp_st0_to_i64(NAN, 0, near), INT64_MIN);
    expect_i64("fistp qword +inf is indefinite", fp_st0_to_i64(INFINITY, 0, near), INT64_MIN);
    expect_i64("fistp qword out of range is indefinite", fp_st0_to_i64(1.0e20, 0, chop), INT64_MIN);

    /* Tie on the float significand: low 29 bits == 0x10000000, kept LSB is bit 29. */
    uint64_t even_tie = UINT64_C(0x3FF0000000000000) | UINT64_C(0x10000000);
    uint64_t odd_tie = UINT64_C(0x3FF0000000000000) | UINT64_C(0x20000000) | UINT64_C(0x10000000);
    expect(to_bits(fp_round24(from_bits(even_tie), 0)) == (even_tie - UINT64_C(0x10000000)),
        "24-bit nearest-even keeps an even tie");
    expect(to_bits(fp_round24(from_bits(odd_tie), 0)) == (odd_tie - UINT64_C(0x10000000) + UINT64_C(0x20000000)),
        "24-bit nearest-even steps an odd tie");
    expect(to_bits(fp_round24(from_bits(odd_tie), 1)) == (odd_tie - (odd_tie & UINT64_C(0x1FFFFFFF))),
        "24-bit floor of a positive value chops");
    expect(isnan(fp_round24(NAN, 0)) && isinf(fp_round24(INFINITY, 2)) && fp_round24(-INFINITY, 3) == -INFINITY,
        "24-bit rounding leaves NaN and infinities");

    fp_cw_masks(0x027F);
    expect(g_fp_round_mask == ~0ull && g_fp_store_mask == ~0ull, "default control word keeps the double");
    fp_cw_masks(0x0C7F);
    expect(g_fp_round_mask == ~UINT64_C(0x1FFFFFFF) && g_fp_store_mask == ~UINT64_C(0x1FFFFFFF),
        "24-bit chop control word masks the extra significand");
    expect(fp_pc_round(from_bits(odd_tie)) == from_bits(odd_tie & ~UINT64_C(0x1FFFFFFF)),
        "arithmetic result uses the control-word mask");

    uint8_t ext[10];
    fp_st80(ext, 1.5);
    expect_f64("fld/fstp xword round-trip 1.5", fp_ld80(ext), 1.5);
    fp_st80(ext, -0.0);
    expect(fp_ld80(ext) == 0.0 && signbit(fp_ld80(ext)), "negative zero survives the 80-bit store");
    fp_st80(ext, INFINITY);
    uint64_t mantissa;
    uint16_t se;
    memcpy(&mantissa, ext, 8);
    memcpy(&se, ext + 8, 2);
    expect(mantissa == UINT64_C(0x8000000000000000) && se == 0x7FFF && isinf(fp_ld80(ext)),
        "+inf is the 80-bit infinity encoding");
    fp_st80(ext, -INFINITY);
    memcpy(&se, ext + 8, 2);
    expect(se == 0xFFFF && fp_ld80(ext) == -INFINITY, "-inf keeps the sign in the 80-bit encoding");
    fp_st80(ext, NAN);
    memcpy(&mantissa, ext, 8);
    memcpy(&se, ext + 8, 2);
    expect(mantissa == UINT64_C(0xC000000000000000) && (se & 0x7FFF) == 0x7FFF && isnan(fp_ld80(ext)),
        "NaN is the 80-bit quiet encoding");
    uint8_t raw_nan[10] = {0};
    raw_nan[0] = 1;
    raw_nan[8] = 0xFF;
    raw_nan[9] = 0x7F;
    expect(isnan(fp_ld80(raw_nan)), "a non-zero 80-bit NaN payload loads as NaN");
}

/* ---- checks 1 and 2: a real guest call through void_call_guest ---- */

static void guest_publish(void)
{
    expect_u32("callee sees the pushed argument", MEM32(g_esp + 4), 0xA11CE001u);
    g_eax = 0xA0000001u;
    g_ecx = 0xC0000002u;
    g_edx = 0xD0000003u;
    g_ebx = 0xBAD0BAD0u;
    g_esi = 0xBAD0BAD1u;
    g_edi = 0xBAD0BAD2u;
    g_ebp = 0xBAD0BAD3u;
    g_flag_k = 7;
    g_flag_a = 0x11111111u;
    g_flag_b = 0x22222222u;
    g_flag_cf = 1;
    fp_push(42.5);
    g_st_i64[0] = 42;
    g_xmm[0].u64[0] = UINT64_C(0x0123456789ABCDEF);
    g_xmm[0].u64[1] = UINT64_C(0xFEDCBA9876543210);
    g_mm[0] = UINT64_C(0x0BADF00D0BADF00D);
    g_mxcsr = 0x1FBFu;
    g_esp += 8; /* stdcall: argument plus the return word */
}

static void check_call_return(void)
{
    int sp = g_fp_sp;
    g_ebx = 0xB1B1B1B1u;
    g_esi = 0xE1E1E1E1u;
    g_edi = 0xD1D1D1D1u;
    g_ebp = 0xA1A1A1A1u;
    g_flag_k = 1;
    g_flag_a = 0x01010101u;
    g_flag_b = 0x02020202u;
    g_flag_cf = 0;
    g_st[0] = 3.25;
    g_st_i64[0] = 3;
    g_xmm[0].u64[0] = UINT64_C(0x1111000011110000);
    g_xmm[0].u64[1] = UINT64_C(0x2222000022220000);
    g_mm[0] = UINT64_C(0x3333000033330000);
    uint32_t arg = 0xA11CE001u;
    uint32_t va = void_thunk(guest_publish, "abi_publish");
    uint32_t eax = void_call_guest(va, 1, &arg, 1);
    expect_u32("call returns the callee EAX", eax, 0xA0000001u);
    expect_u32("call leaves the callee ECX", g_ecx, 0xC0000002u);
    expect_u32("call leaves the callee EDX", g_edx, 0xD0000003u);
    expect_u32("call restores EBX", g_ebx, 0xB1B1B1B1u);
    expect_u32("call restores ESI", g_esi, 0xE1E1E1E1u);
    expect_u32("call restores EDI", g_edi, 0xD1D1D1D1u);
    expect_u32("call restores EBP", g_ebp, 0xA1A1A1A1u);
    expect_u32("call returns with the callee flags", g_flag_k, 7);
    expect_u32("call returns the callee flag A", g_flag_a, 0x11111111u);
    expect_u32("call returns the callee flag B", g_flag_b, 0x22222222u);
    expect_u32("call returns the callee carry", g_flag_cf, 1);
    expect(g_fp_sp == sp - 1, "call leaves the callee x87 push");
    expect_f64("call leaves the callee ST0", g_st[0], 42.5);
    expect_i64("call leaves the callee integer shadow", g_st_i64[0], 42);
    expect(g_xmm[0].u64[0] == UINT64_C(0x0123456789ABCDEF) &&
           g_xmm[0].u64[1] == UINT64_C(0xFEDCBA9876543210),
        "call leaves the callee SSE register");
    expect(g_mm[0] == UINT64_C(0x0BADF00D0BADF00D), "call leaves the callee MMX register");
    expect_u32("call leaves the callee MXCSR", g_mxcsr, 0x1FBFu);
}

static void guest_interrupt(void)
{
    g_eax = 0x11111111u;
    g_ecx = 0x22222222u;
    g_edx = 0x33333333u;
    g_ebx = 0x44444444u;
    g_esi = 0x55555555u;
    g_edi = 0x66666666u;
    g_ebp = 0x77777777u;
    g_flag_k = 4;
    g_flag_a = 0xABCDEFABu;
    g_flag_b = 0x12345678u;
    g_flag_cf = 1;
    g_st_win[g_fp_sp] = 99.0; /* clobber the slot the snapshot must put back */
    fp_push(9.0);
    g_st_i64[0] = 9;
    g_xmm[2].u64[0] = UINT64_C(0xDEADDEADDEADDEAD);
    g_xmm[2].u64[1] = UINT64_C(0xBEEFBEEFBEEFBEEF);
    g_mm[3] = UINT64_C(0xCAFECAFECAFECAFE);
    g_mxcsr = 0x9FC0u;
    g_fpu_cw = 0x0C7Fu;
    g_fp_round_mask = 0;
    g_fp_store_mask = 0;
    g_esp += 4;
}

static void check_callback_restore(void)
{
    g_fp_sp = 128;
    g_fp_top = 2;
    g_st[0] = 1.5;
    g_st[1] = 2.5;
    g_st_i64[0] = 100;
    g_st_i64[1] = 200;
    g_eax = 0xA1000001u;
    g_ecx = 0xC1000001u;
    g_edx = 0xD1000001u;
    g_ebx = 0xB1000001u;
    g_esi = 0x51000001u;
    g_edi = 0xD1000002u;
    g_ebp = 0xE1000001u;
    g_flag_k = 2;
    g_flag_a = 0x0A0A0A0Au;
    g_flag_b = 0x0B0B0B0Bu;
    g_flag_cf = 0;
    g_xmm[2].u64[0] = UINT64_C(0x1000000000000001);
    g_xmm[2].u64[1] = UINT64_C(0x2000000000000002);
    g_mm[3] = UINT64_C(0x3000000000000003);
    g_mxcsr = 0x1F80u;
    g_fpu_cw = 0x027Fu;
    fp_cw_masks(g_fpu_cw);
    int sp = g_fp_sp;
    double st0 = g_st[0];
    int64_t shadow = g_st_i64[0];

    void_regs regs;
    void_regs_save(&regs);
    uint32_t va = void_thunk(guest_interrupt, "abi_interrupt");
    void_call_guest(va, 0, NULL, 1);
    expect(g_fp_sp != sp, "the callback slides the x87 window before the restore");
    void_regs_load(&regs);

    expect(g_fp_sp == sp, "callback restore puts the x87 window back");
    expect_f64("callback restore puts ST0 back", g_st[0], st0);
    expect(g_st_win[sp] == st0, "callback restore writes ST0 at the saved window index");
    expect_f64("callback restore puts ST1 back", g_st[1], 2.5);
    expect_i64("callback restore puts the integer shadow back", g_st_i64[0], shadow);
    expect_i64("callback restore puts the second shadow back", g_st_i64[1], 200);
    expect(g_fp_top == 2, "callback restore puts the x87 top back");
    expect_u32("callback restore puts EAX back", g_eax, 0xA1000001u);
    expect_u32("callback restore puts ECX back", g_ecx, 0xC1000001u);
    expect_u32("callback restore puts EDX back", g_edx, 0xD1000001u);
    expect_u32("callback restore puts EBX back", g_ebx, 0xB1000001u);
    expect_u32("callback restore puts ESI back", g_esi, 0x51000001u);
    expect_u32("callback restore puts EDI back", g_edi, 0xD1000002u);
    expect_u32("callback restore puts EBP back", g_ebp, 0xE1000001u);
    expect_u32("callback restore puts flags back", g_flag_k, 2);
    expect_u32("callback restore puts flag A back", g_flag_a, 0x0A0A0A0Au);
    expect_u32("callback restore puts flag B back", g_flag_b, 0x0B0B0B0Bu);
    expect_u32("callback restore puts carry back", g_flag_cf, 0);
    expect(g_xmm[2].u64[0] == UINT64_C(0x1000000000000001) &&
           g_xmm[2].u64[1] == UINT64_C(0x2000000000000002),
        "callback restore puts SSE back");
    expect(g_mm[3] == UINT64_C(0x3000000000000003), "callback restore puts MMX back");
    expect_u32("callback restore puts MXCSR back", g_mxcsr, 0x1F80u);
    expect_u32("callback restore puts the control word back", g_fpu_cw, 0x027Fu);
    expect(g_fp_round_mask == ~0ull && g_fp_store_mask == ~0ull,
        "callback restore puts the precision masks back");
}

/* ---- check 3: two guest threads, real machine enter/leave ---- */

static uint32_t thread_a_fs;
static recomp_ehframe_t frame_a, frame_b;
static int stage;

static void *thread_b_main(void *unused)
{
    (void)unused;
    while (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) < 1) sched_yield();
    void_machine_enter();
    expect(g_fp_sp == RECOMP_X87_SLOTS / 2, "a new thread starts at the default x87 window");
    expect_f64("a new thread does not see the other thread's ST0", g_st[0], 0.0);
    expect_u32("a new thread has the default control word", g_fpu_cw, 0x027Fu);
    expect_u32("a new thread has the default MXCSR", g_mxcsr, 0x1F80u);
    expect(g_eh_frames == NULL, "a new thread has no C++ frame");
    expect(g_fs_base != thread_a_fs, "the two threads have different TLS bases");
    expect_u32("a new thread's TLS slot is empty", MEM32(g_fs_base + 0xE10), 0);
    expect_u32("a new thread's last error is clear", void_get_last_error(), 0);

    g_fp_sp = 140;
    g_st[0] = 22.5;
    g_st_i64[0] = 22;
    g_fpu_cw = 0x0C7Fu;
    g_fp_round_mask = ~UINT64_C(0x1FFFFFFF);
    g_fp_store_mask = 0;
    g_mxcsr = 0x9FC0u;
    g_flag_k = 9;
    g_xmm[4].u64[0] = UINT64_C(0xB0B0B0B0B0B0B0B0);
    recomp_eh_push(&frame_b);
    g_eh_obj = 0xB0B0B0B0u;
    g_eh_info = 0xB1B1B1B1u;
    MEM32(g_fs_base + 0xE10) = 0x22220002u;
    void_set_last_error(0x222u);
    void_machine_leave();
    __atomic_store_n(&stage, 2, __ATOMIC_RELEASE);

    while (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) < 3) sched_yield();
    void_machine_enter();
    expect(g_fp_sp == 140, "thread B keeps its own x87 window");
    expect_f64("thread B keeps its own ST0", g_st[0], 22.5);
    expect(g_st_win[140] == 22.5, "thread B's ST0 is at its own window index");
    expect_i64("thread B keeps its own integer shadow", g_st_i64[0], 22);
    expect_u32("thread B keeps its control word", g_fpu_cw, 0x0C7Fu);
    expect(g_fp_round_mask == ~UINT64_C(0x1FFFFFFF) && g_fp_store_mask == 0,
        "thread B keeps its precision masks");
    expect_u32("thread B keeps its MXCSR", g_mxcsr, 0x9FC0u);
    expect_u32("thread B keeps its flags", g_flag_k, 9);
    expect(g_xmm[4].u64[0] == UINT64_C(0xB0B0B0B0B0B0B0B0), "thread B keeps its SSE register");
    expect(g_eh_frames == &frame_b && g_eh_obj == 0xB0B0B0B0u && g_eh_info == 0xB1B1B1B1u,
        "thread B keeps its own EH state");
    expect_u32("thread B keeps its TLS slot", MEM32(g_fs_base + 0xE10), 0x22220002u);
    expect_u32("thread B keeps its last error", void_get_last_error(), 0x222u);
    expect_u32("thread B's last error is in its TIB", MEM32(g_fs_base + 0x34), 0x222u);
    void_machine_leave();
    __atomic_store_n(&stage, 4, __ATOMIC_RELEASE);
    return NULL;
}

static void check_two_threads(void)
{
    void_machine_enter();
    g_fp_sp = 120;
    g_st[0] = 11.5;
    g_st_i64[0] = 11;
    g_fpu_cw = 0x067Fu;
    g_fp_round_mask = 1;
    g_fp_store_mask = 2;
    g_mxcsr = 0x3F80u;
    g_flag_k = 5;
    g_xmm[4].u64[0] = UINT64_C(0xA0A0A0A0A0A0A0A0);
    frame_a.entry_esp = 0x1200;
    recomp_eh_push(&frame_a);
    g_eh_obj = 0xA0A0A0A0u;
    g_eh_info = 0xA1A1A1A1u;
    thread_a_fs = g_fs_base;
    MEM32(g_fs_base + 0xE10) = 0x11110001u;
    void_set_last_error(0x111u);
    __atomic_store_n(&stage, 1, __ATOMIC_RELEASE);
    void_machine_leave();

    while (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) < 2) sched_yield();
    void_machine_enter();
    expect(g_fp_sp == 120, "thread A keeps its own x87 window");
    expect_f64("thread A keeps its own ST0", g_st[0], 11.5);
    expect(g_st_win[120] == 11.5, "thread A's ST0 is at its own window index");
    expect_i64("thread A keeps its own integer shadow", g_st_i64[0], 11);
    expect_u32("thread A keeps its control word", g_fpu_cw, 0x067Fu);
    expect(g_fp_round_mask == 1 && g_fp_store_mask == 2, "thread A keeps its precision masks");
    expect_u32("thread A keeps its MXCSR", g_mxcsr, 0x3F80u);
    expect_u32("thread A keeps its flags", g_flag_k, 5);
    expect(g_xmm[4].u64[0] == UINT64_C(0xA0A0A0A0A0A0A0A0), "thread A keeps its SSE register");
    expect(g_eh_frames == &frame_a && g_eh_obj == 0xA0A0A0A0u && g_eh_info == 0xA1A1A1A1u,
        "thread A keeps its own EH state");
    expect_u32("thread A keeps its TLS base", g_fs_base, thread_a_fs);
    expect_u32("thread A keeps its TLS slot", MEM32(g_fs_base + 0xE10), 0x11110001u);
    expect_u32("thread A keeps its last error", void_get_last_error(), 0x111u);
    void_eh_reset_thread();
    void_machine_leave();
    __atomic_store_n(&stage, 3, __ATOMIC_RELEASE);
    while (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) < 4) sched_yield();
}

/* ---- check 5: shipped API error, a caught C++ exception, cleanup ---- */

static void catch_funclet(void)
{
    g_eax = 0xCA7C0001u;
}

/* The export entries are static. The shim record is the address the loader
 * calls, so the test names that record instead of copying the body. */
extern const void_shim Beep_shim;
extern const void_shim RaiseException_shim;

static void check_error_exception_cleanup(void)
{
    expect(Beep_shim.fn != NULL && Beep_shim.name && !strcmp(Beep_shim.name, "Beep"),
        "Beep is the shipped kernel32 stub");
    uint32_t beep_args[2] = {440u, 10u};
    uint32_t eax = void_call_guest(void_thunk(Beep_shim.fn, Beep_shim.name), 2, beep_args, 1);
    expect_u32("Beep fails", eax, 0);
    expect_u32("Beep sets ERROR_NOT_SUPPORTED", void_get_last_error(), ERROR_NOT_SUPPORTED_);
    expect_u32("Beep writes the TIB last-error slot", MEM32(g_fs_base + 0x34), ERROR_NOT_SUPPORTED_);

    expect(RaiseException_shim.fn != NULL && RaiseException_shim.name &&
           !strcmp(RaiseException_shim.name, "RaiseException"),
        "RaiseException is the shipped exception entry");
    uint32_t block = void_galloc(0x400);
    expect(block != 0, "exception metadata has guest memory");
    if (!block) return;

    uint32_t funclet = void_thunk(catch_funclet, "abi_catch");
    uint8_t *stub = GPTR(block);
    uint32_t info = block + 0x10u;
    stub[0] = 0xB8;
    memcpy(stub + 1, &info, 4);
    stub[5] = 0xE9;
    memset(stub + 6, 0, 4);
    MEM32(info) = 0x19930522u;
    MEM32(info + 4) = 1;
    MEM32(info + 8) = block + 0x30u;
    MEM32(info + 12) = 1;
    MEM32(info + 16) = block + 0x40u;
    MEM32(block + 0x30u) = 0xFFFFFFFFu;
    MEM32(block + 0x34u) = 0;
    MEM32(block + 0x40u) = 0;
    MEM32(block + 0x44u) = 0;
    MEM32(block + 0x4Cu) = 1;
    MEM32(block + 0x50u) = block + 0x60u;
    MEM32(block + 0x60u) = 0;
    MEM32(block + 0x64u) = 0;
    MEM32(block + 0x68u) = 0;
    MEM32(block + 0x6Cu) = funclet;
    uint32_t rec = block + 0x80u;
    MEM32(rec) = 0xFFFFFFFFu;
    MEM32(rec + 4) = block;
    MEM32(rec + 8) = 0;
    MEM32(rec + 12) = 0;
    MEM32((rec + 12u) - 0x10u) = g_esp;

    recomp_ehframe_t frame;
    memset(&frame, 0, sizeof frame);
    frame.entry_esp = (rec + 12u) + 4u;
    g_eh_obj = 0x0B7EC700u;
    g_eh_info = 0x0B7EC701u;
    recomp_eh_push(&frame);
    int jumped = _setjmp(frame.jb);
    if (jumped == 0) {
        MEM32(g_fs_base) = rec;
        uint32_t record = block + 0xC0u;
        MEM32(record) = 0x19930522u;
        MEM32(record + 4) = 0;
        MEM32(record + 8) = info;
        uint32_t args[4] = {0xE06D7363u, 1u, 3u, record};
        void_call_guest(void_thunk(RaiseException_shim.fn, RaiseException_shim.name), 4, args, 1);
        expect(0, "RaiseException reached a catch instead of returning");
    } else {
        expect_u32("the catch funclet's value is the exception result", g_eax, 0xCA7C0001u);
        expect(g_eh_frames == &frame, "the catch lands in the frame that was pushed");
        expect_u32("the exception restores the previous object", g_eh_obj, 0x0B7EC700u);
        expect_u32("the exception restores the previous info", g_eh_info, 0x0B7EC701u);
    }
    void_eh_reset_thread();
    expect(g_eh_frames == NULL, "thread cleanup drops the EH chain");
    expect_u32("thread cleanup clears the exception object", g_eh_obj, 0);
    expect_u32("thread cleanup clears the exception info", g_eh_info, 0);
    void_gfree(block);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setenv("VOID_BIG_CORES", "0", 1);
    check_rounding();
    if (!void_guest_reserve()) {
        printf("FAIL guest window reservation\n");
        return 2;
    }
    void_machine_enter();
    expect(g_fp_sp == RECOMP_X87_SLOTS / 2, "the first thread starts at the default x87 window");
    check_call_return();
    check_callback_restore();
    void_machine_leave();

    pthread_t other;
    if (pthread_create(&other, NULL, thread_b_main, NULL) != 0) {
        printf("FAIL second guest thread\n");
        ++failures;
    } else {
        check_two_threads();
        pthread_join(other, NULL);
    }

    void_machine_enter();
    check_error_exception_cleanup();
    void_machine_leave();

    if (failures) {
        fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
