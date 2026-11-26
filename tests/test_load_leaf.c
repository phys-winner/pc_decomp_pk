/* Drives the shipped sub_1905B942 from generated/d3dev/functions_0012.c.
 * The reference object is that file with the load flags, including
 * RECOMP_PLAIN_MEMORY, and the global x87 window. The shipped object is the
 * same file after tools/x87_scalar.py, plus -DRECOMP_X87_SCALAR, which is how
 * tools/build_android.py compiles it. Both run the leaf from the same guest
 * start state. Guest memory, GPRs and the visible eight x87 slots must match.
 * Slots outside those eight are backing storage for the window index.
 *
 * aarch64, NDK clang, same -O2 flags as tools/build_android.py:
 *   clang --target=aarch64-linux-android26 -std=gnu11 -O2 -fno-strict-aliasing
 *     -fwrapv -fPIC -ffp-contract=off -fno-math-errno -ffunction-sections
 *     -fdata-sections -DRECOMP_X87_WINDOW -DRECOMP_GUEST_PROVENANCE
 *     -DRECOMP_LOCAL_REGS -DRECOMP_PLAIN_MEMORY -Iandroid/runtime
 *     -Igenerated/d3dev -c generated/d3dev/functions_0012.c
 *   the shipped object is python tools/x87_scalar.py on that file, then the
 *   same compile with -DRECOMP_X87_SCALAR added.
 *   llvm-objcopy --redefine-syms prefixes defined symbols of the reference
 *   object with ref_. Link both with android/host/guest_mem.c, this file,
 *   -Wl,--gc-sections -lm and run on the device.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>

#define VOID_GUEST_BASE 0x2000000000ull

void sub_1905B942(void);
void ref_sub_1905B942(void);

typedef struct {
    uint32_t r_eax, r_ecx, r_edx, r_ebx, r_esp, r_esi, r_edi, r_ebp;
    uint32_t r_flag_k, r_flag_a, r_flag_b, r_flag_cf;
    uint32_t r_backedges;
} recomp_gpr_file;
recomp_gpr_file g_gpr;
#define g_eax g_gpr.r_eax
#define g_ecx g_gpr.r_ecx
#define g_edx g_gpr.r_edx
#define g_ebx g_gpr.r_ebx
#define g_esp g_gpr.r_esp
#define g_esi g_gpr.r_esi
#define g_edi g_gpr.r_edi
#define g_ebp g_gpr.r_ebp
#define g_flag_k g_gpr.r_flag_k
#define g_flag_a g_gpr.r_flag_a
#define g_flag_b g_gpr.r_flag_b
#define g_flag_cf g_gpr.r_flag_cf
#define g_backedges g_gpr.r_backedges
uint64_t g_mm[8];
double g_st_win[256];
int64_t g_st_i64_win[256];
int g_fp_sp, g_fp_top;
uint16_t g_fpu_cw;
int void_fpu_cmp;
uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;
void (*recomp_yield_hook)(void);
uint32_t g_fs_base, g_gs_base, g_es_base;

enum { STACK_VA = 0x00100000u, STACK_N = 0x00100000u };
enum { DATA_VA = 0x00200000u, DATA_N = 0x00010000u };
enum { CONST_VA = 0x190E0000u, CONST_N = 0x00050000u };
enum { SP = 0x00180000u, VERT = 0x00200000u, OUT_A = 0x00201000u, OUT_B = 0x00201100u };

static int failures;
static uintptr_t ref_entry;

static void put_hex(char *p, uintptr_t v)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = (int)(sizeof(uintptr_t) * 2) - 1; i >= 0; --i)
        p[(sizeof(uintptr_t) * 2 - 1) - i] = hex[(v >> (i * 4)) & 0xF];
}

static void on_fault(int sig, siginfo_t *si, void *uc)
{
    uintptr_t pc = 0;
    if (uc) memcpy(&pc, (unsigned char *)uc + 0x1B8, sizeof pc);
    char buf[80];
    char *p = buf;
    memcpy(p, "FAULT ", 6); p += 6;
    *p++ = (char)('0' + (sig / 10) % 10);
    *p++ = (char)('0' + sig % 10);
    memcpy(p, " addr ", 6); p += 6;
    put_hex(p, (uintptr_t)(si ? si->si_addr : 0)); p += 16;
    memcpy(p, " pc ", 4); p += 4;
    put_hex(p, pc); p += 16;
    memcpy(p, " off ", 5); p += 5;
    put_hex(p, pc - ref_entry); p += 16;
    *p++ = '\n';
    write(2, buf, (size_t)(p - buf));
    _exit(139);
}

static void arm_fault(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGFPE, &sa, 0);
}

static void *guest(uint32_t va)
{
    return (void *)(uintptr_t)(VOID_GUEST_BASE + va);
}

static int map_span(uint32_t va, uint32_t size)
{
    uintptr_t start = (uintptr_t)VOID_GUEST_BASE + (va & ~0xFFFu);
    uintptr_t end = (uintptr_t)VOID_GUEST_BASE + ((va + size + 0xFFFu) & ~0xFFFu);
    void *got = mmap((void *)start, end - start, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (got != (void *)start) {
        printf("FAIL map %08X %p\n", va, got);
        return 0;
    }
    memset(got, 0, end - start);
    return 1;
}

static void poke(uint32_t va, uint32_t bits)
{
    memcpy(guest(va), &bits, 4);
}

static void plant_constants(void)
{
    static const uint32_t words[][2] = {
        {0x190ED398u, 0x3F000000u},
        {0x190ED9A8u, 0x4F800000u},
        {0x190EEA18u, 0x3E000000u},
        {0x190EEA1Cu, 0xBF800000u},
        {0x190F0A5Cu, 0x00800000u},
        {0x190FF424u, 0x37800000u},
        {0x190FF428u, 0x39800000u},
        {0x190FF42Cu, 0x00000000u},
        {0x190FF43Cu, 0x3F800000u},
        {0x190FF44Cu, 0x00000000u},
        {0x190FF458u, 0x3F800000u},
        {0x19118A84u, 0x00000000u},
        {0x19121D00u, 0x3E981530u},
        {0x19121D04u, 0x3F800000u},
        {0x19121D08u, 0x3DCE6734u},
        {0x19121D0Cu, 0x3F800000u},
    };
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i)
        poke(words[i][0], words[i][1]);
}

static void plant_vertices(void)
{
    for (int i = 0; i < 16; ++i) {
        float v[4];
        v[0] = (float)(i - 8) * 1.5f;
        v[1] = (float)(i % 5) * 0.25f - 1.f;
        v[2] = (float)((i * 3) % 7) * 0.5f;
        v[3] = 1.f;
        memcpy(guest(VERT + (uint32_t)i * 16u), v, sizeof v);
    }
}

static void plant_stack(uint32_t mode)
{
    uint32_t sp = SP;
    poke(sp + 0, 0);
    poke(sp + 4, OUT_A);
    poke(sp + 8, OUT_B);
    poke(sp + 12, VERT);
    poke(sp + 16, mode);
}

static void reset_regs(void)
{
    g_eax = g_ecx = g_edx = g_esi = g_edi = g_ebp = 0;
    g_ebx = 3;
    g_esp = SP;
    g_fp_sp = 128;
    g_fp_top = 0;
    g_fpu_cw = 0x037F;
    g_flag_k = g_flag_a = g_flag_b = g_flag_cf = 0;
    void_fpu_cmp = 0;
    g_backedges = 0;
    memset(g_st_win, 0, sizeof g_st_win);
    memset(g_st_i64_win, 0, sizeof g_st_i64_win);
    memset(g_mm, 0, sizeof g_mm);
}

typedef struct {
    uint32_t gpr[8];
    uint32_t flag[4];
    uint32_t backedges;
    int fp_sp;
    int fp_top;
    uint16_t cw;
    int fpu_cmp;
    double st[256];
    int64_t sti[256];
    uint8_t stack[STACK_N];
    uint8_t data[DATA_N];
    uint8_t consts[CONST_N];
} snap_t;

static void capture(snap_t *s)
{
    s->gpr[0] = g_eax; s->gpr[1] = g_ecx; s->gpr[2] = g_edx; s->gpr[3] = g_ebx;
    s->gpr[4] = g_esp; s->gpr[5] = g_esi; s->gpr[6] = g_edi; s->gpr[7] = g_ebp;
    s->flag[0] = g_flag_k; s->flag[1] = g_flag_a; s->flag[2] = g_flag_b; s->flag[3] = g_flag_cf;
    s->backedges = g_backedges;
    s->fp_sp = g_fp_sp;
    s->fp_top = g_fp_top;
    s->cw = g_fpu_cw;
    s->fpu_cmp = void_fpu_cmp;
    memcpy(s->st, g_st_win, sizeof s->st);
    memcpy(s->sti, g_st_i64_win, sizeof s->sti);
    memcpy(s->stack, guest(STACK_VA), STACK_N);
    memcpy(s->data, guest(DATA_VA), DATA_N);
    memcpy(s->consts, guest(CONST_VA), CONST_N);
}

static void restore_guest(const snap_t *init)
{
    memcpy(guest(STACK_VA), init->stack, STACK_N);
    memcpy(guest(DATA_VA), init->data, DATA_N);
    memcpy(guest(CONST_VA), init->consts, CONST_N);
}

static int same_mem(const void *a, const void *b, size_t n, const char *name, uint32_t mode)
{
    if (!memcmp(a, b, n)) return 1;
    const uint8_t *x = a, *y = b;
    size_t i = 0;
    while (i < n && x[i] == y[i]) ++i;
    printf("FAIL mode %u %s at +%zu\n", mode, name, i);
    ++failures;
    return 0;
}

static void run_mode(uint32_t mode)
{
    plant_stack(mode);
    snap_t *init = malloc(sizeof *init);
    snap_t *ref = malloc(sizeof *ref);
    snap_t *opt = malloc(sizeof *opt);
    if (!init || !ref || !opt) {
        printf("FAIL alloc\n");
        ++failures;
        free(init);
        free(ref);
        free(opt);
        return;
    }
    fprintf(stderr, "capture mode %u\n", mode);
    capture(init);
    reset_regs();
    fprintf(stderr, "call ref mode %u esp %08x fp %d\n", mode, g_esp, g_fp_sp);
    ref_sub_1905B942();
    fprintf(stderr, "ref done mode %u\n", mode);
    capture(ref);
    restore_guest(init);
    reset_regs();
    sub_1905B942();
    capture(opt);
    int ok = 1;
    ok &= same_mem(ref->gpr, opt->gpr, sizeof ref->gpr, "gpr", mode);
    ok &= same_mem(ref->flag, opt->flag, sizeof ref->flag, "flags", mode);
    ok &= same_mem(&ref->backedges, &opt->backedges, sizeof ref->backedges, "backedges", mode);
    ok &= same_mem(&ref->fp_sp, &opt->fp_sp, sizeof ref->fp_sp, "fp_sp", mode);
    ok &= same_mem(&ref->fp_top, &opt->fp_top, sizeof ref->fp_top, "fp_top", mode);
    ok &= same_mem(&ref->cw, &opt->cw, sizeof ref->cw, "fpu_cw", mode);
    ok &= same_mem(&ref->fpu_cmp, &opt->fpu_cmp, sizeof ref->fpu_cmp, "fpu_cmp", mode);
    if (ref->fp_sp == opt->fp_sp && ref->fp_sp >= 0 && ref->fp_sp <= 256 - 8) {
        size_t off = (size_t)ref->fp_sp;
        ok &= same_mem(ref->st + off, opt->st + off, 8 * sizeof(double), "x87", mode);
        ok &= same_mem(ref->sti + off, opt->sti + off, 8 * sizeof(int64_t), "x87_i64", mode);
    } else {
        printf("FAIL mode %u x87 base ref %d opt %d\n", mode, ref->fp_sp, opt->fp_sp);
        ++failures;
        ok = 0;
    }
    ok &= same_mem(ref->stack, opt->stack, sizeof ref->stack, "stack", mode);
    ok &= same_mem(ref->data, opt->data, sizeof ref->data, "vertices", mode);
    ok &= same_mem(ref->consts, opt->consts, sizeof ref->consts, "constants", mode);
    free(init);
    free(ref);
    free(opt);
    if (ok) printf("PASS mode %u\n", mode);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    setvbuf(stderr, 0, _IONBF, 0);
    ref_entry = (uintptr_t)ref_sub_1905B942;
    arm_fault();
    fprintf(stderr, "start ref %p\n", (void *)ref_entry);
    if (!map_span(STACK_VA, STACK_N) || !map_span(DATA_VA, DATA_N) || !map_span(CONST_VA, CONST_N))
        return 1;
    fprintf(stderr, "mapped\n");
    plant_constants();
    plant_vertices();
    fprintf(stderr, "const %08x\n", *(uint32_t *)guest(0x190ED398u));
    /* The caller (sub_1905BEC2) pushes 3 or 4 as the fourth argument.
     * 0 is not a count it uses: fild of (count-1) then becomes 2^32. */
    run_mode(3);
    run_mode(4);
    if (failures) {
        printf("FAIL %d\n", failures);
        return 1;
    }
    printf("PASS sub_1905B942 scalar matches window\n");
    return 0;
}
