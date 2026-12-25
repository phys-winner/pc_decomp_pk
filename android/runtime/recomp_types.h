/*
 * The Void ARM64 runtime header: a private copy of pcrecomp
 * runtime/recomp32/recomp_types.h (MIT, revision
 * 904ac3129d0c9d05efbeec19a1dce6abbe7f5d26, SHA-256
 * 3c0afef3412074932f0134af4462ec31c05402ccbe38d5692b38e9271bf687cf).
 *
 * The generated x86 C is unchanged; only what the macros expand to differs:
 *   - guest addresses live in one reserved 4 GiB host window at the constant
 *     VOID_GUEST_BASE, so ADDR() is a single add and needs no global load;
 *   - published flags, the shared x87 condition word and the exact int64 x87
 *     shadows are ordinary globals, swapped with the registers when the guest
 *     machine changes hands (the native32 model, without Windows TLS);
 *   - float -> int conversions reproduce x86's "integer indefinite" instead of
 *     C's undefined (and ARM64's saturating) out-of-range result;
 *   - CPUID answers from a fixed table instead of the host CPU.
 *
 * All recompiled functions include this header.
 */

#ifndef RECOMP_TYPES_H
#define RECOMP_TYPES_H

#include <stdint.h>
#include <stddef.h>   /* ptrdiff_t (g_mem_base); MSVC pulls it in transitively, gcc/clang do not */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(_MSC_VER) || !defined(__aarch64__)
#error "This header is the ARM64 runtime model; x86 builds use native/recomp_types.h"
#endif

#define VOID_HIDDEN __attribute__((visibility("hidden")))

/* The guest window. Every guest VA is an offset into it; the host reserves it
 * once at exactly this address (void_guest_reserve) and fails otherwise. */
#ifndef VOID_GUEST_BASE
#define VOID_GUEST_BASE 0x2000000000ull
#endif
#define VOID_GUEST_SPAN 0x100000000ull

/* ============================================================
 * Global Register Model
 *
 * x86 registers are global variables. ebp is local per-function
 * since most VC6 code uses FPO (Frame Pointer Omission).
 * ============================================================ */

/* One object so a lifted prologue addresses every GPR, the flags and the
 * yield counter from a single base. Separate symbols made clang emit a fresh
 * adrp for each of them at every call. ebp stays global: MSVC's __EH_prolog
 * sets its caller's frame pointer and returns. */
typedef struct {
    uint32_t r_eax, r_ecx, r_edx, r_ebx, r_esp, r_esi, r_edi, r_ebp;
    uint32_t r_flag_k, r_flag_a, r_flag_b, r_flag_cf;
    uint32_t r_backedges;
} recomp_gpr_file;
extern VOID_HIDDEN recomp_gpr_file g_gpr;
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
extern VOID_HIDDEN uint64_t g_mm[8];

/* The x87 FPU stack is GLOBAL (8 shared registers), not per-function: helpers
 * like __ftol receive their argument on the FPU stack from the caller, and the
 * control word persists across calls. A per-function local stack would make every
 * cross-call FPU value read as 0. */
#ifdef RECOMP_X87_WINDOW
/* Adapted from NFSU2 patch 0014; keep array semantics for register snapshots. */
#define RECOMP_X87_SLOTS 256
extern VOID_HIDDEN double g_st_win[RECOMP_X87_SLOTS];
extern VOID_HIDDEN int64_t g_st_i64_win[RECOMP_X87_SLOTS];
extern VOID_HIDDEN int g_fp_sp;
#define g_st (*(double (*)[8])(g_st_win + g_fp_sp))
#define g_st_i64 (*(int64_t (*)[8])(g_st_i64_win + g_fp_sp))
_Static_assert(sizeof g_st == 8 * sizeof(double), "x87 snapshot array size");
_Static_assert(sizeof g_st_i64 == 8 * sizeof(int64_t), "x87 shadow snapshot array size");
#else
extern VOID_HIDDEN double   g_st[8];
#endif
extern VOID_HIDDEN int      g_fp_top;
extern VOID_HIDDEN uint16_t g_fpu_cw;
extern VOID_HIDDEN uint16_t g_fpu_sw, g_fpu_tw;
extern unsigned g_fpu_top_bias;

/* The arithmetic flags a function RETURNS with. The lazy flag state is local
 * to each lifted function, but assembly and the CRT return results in flags:
 * MSVC's sin/cos call a helper that returns ZF = "argument is Inf/NaN", and
 * the caller's `je` read its own stale flags instead -- every sin took the
 * NaN path (Gunman's view vectors, and with them the whole frame, went
 * black). So every `ret` publishes the state and every call picks it back up;
 * where the caller overwrites the flags first, the compiler drops the loads.
 * Defined here, weakly, so no project's runtime has to. */
#define RECOMP_WEAK __attribute__((weak))
/* Ordinary globals here: the machine lock swaps them with the registers. */
#define RECOMP_FLAGS_OUT() (g_flag_k = _flag_k, g_flag_a = _flag_a, g_flag_b = _flag_b, g_flag_cf = _cf)
#define RECOMP_FLAGS_IN()  (_flag_k = g_flag_k, _flag_a = g_flag_a, _flag_b = g_flag_b, _cf = g_flag_cf)

/* The project's shared x87 condition encoding (native/recomp_types.h): the
 * generated FCOM/FNSTSW pairs may sit in different functions. */
extern VOID_HIDDEN int void_fpu_cmp;
void void_fpu_remainder(uint32_t address, int nearest);
int void_fpu_save32(uint32_t address);
int void_fpu_restore32(uint32_t address);
int void_fpu_stenv32(uint32_t address);
int void_fpu_ldenv32(uint32_t address);
#ifdef RECOMP_GENERATED_CODE
#define _fpu_cmp void_fpu_cmp
#endif

/* Segment registers (flat mode Win32 - effectively unused) */
extern VOID_HIDDEN uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;

/* Function pointer type for recompiled functions */
typedef void (*recomp_func_t)(void);

/* Dispatch table entry */
typedef struct {
    uint32_t address;
    recomp_func_t func;
} recomp_dispatch_entry_t;

/* Dispatch table (generated) */
extern const recomp_dispatch_entry_t recomp_dispatch_table[];
extern const uint32_t recomp_dispatch_count;

/* ============================================================
 * Register Name Aliases (used in generated code)
 * ============================================================ */

#if defined(RECOMP_GENERATED_CODE) && defined(RECOMP_LOCAL_REGS)
/* RECOMP_LOCAL_REGS: each lifted function works on local copies of the eight
 * registers, loaded on entry and written back before every call, tail call
 * and return (and reloaded after calls, which may run native code, callbacks
 * or other lifted functions). Globals can alias any guest memory store, so
 * the optimiser had to reload them after every MEM32 write; locals whose
 * address is never taken stay in host registers. Opt-in: every exit from a
 * body must pass RECOMP_REGS_OUT, which generate.py arranges. */
#define eax l_eax
#define ecx l_ecx
#define edx l_edx
#define ebx l_ebx
#define esp l_esp
#define esi l_esi
#define edi l_edi
#define ebp l_ebp
#define RECOMP_REGS_LOCALS uint32_t l_eax = g_eax, l_ecx = g_ecx, l_edx = g_edx, l_ebx = g_ebx, l_esp = g_esp, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp;
#define RECOMP_REGS_OUT() (g_eax = l_eax, g_ecx = l_ecx, g_edx = l_edx, g_ebx = l_ebx, g_esp = l_esp, g_esi = l_esi, g_edi = l_edi, g_ebp = l_ebp, RECOMP_XMM_OUT(), RECOMP_BACKEDGE_OUT())
#define RECOMP_REGS_IN() (l_eax = g_eax, l_ecx = g_ecx, l_edx = g_edx, l_ebx = g_ebx, l_esp = g_esp, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp, RECOMP_XMM_IN(), RECOMP_BACKEDGE_IN())
/* The SSE file travels the same way in the bodies that use it:
 * tools/build_android.py wraps each of them in definitions that make _xmm a
 * local l_xmm[8] and these two macros copy it (generated code indexes the
 * file only by constants, so the copies stay in NEON registers). */
#define RECOMP_XMM_OUT() ((void)0)
#define RECOMP_XMM_IN() ((void)0)
#define RECOMP_BACKEDGE_OUT() ((void)0)
#define RECOMP_BACKEDGE_IN() ((void)0)
#else
#define RECOMP_REGS_LOCALS
#define RECOMP_REGS_OUT() ((void)0)
#define RECOMP_REGS_IN() ((void)0)
#endif

#if defined(RECOMP_GENERATED_CODE) && !defined(RECOMP_LOCAL_REGS)
#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define ebx g_ebx
#define esp g_esp
#define esi g_esi
#define edi g_edi
#define ebp g_ebp
#endif
#ifdef RECOMP_GENERATED_CODE
/* x87 FPU stack is global; _fpu_cmp stays per-function (set+used within one fn) */
#define _st g_st
#define _fp_top g_fp_top
#define _fpu_cw g_fpu_cw
/* MMX file is global too. The lifter emits _mm[n] (see lift32.MMX_REGS), so the
 * alias has to exist alongside the others or every MMX body fails to compile. */
#define _mm g_mm
/* And the SSE file (lift32_sse.py emits _xmm[n]). */
#define _xmm g_xmm
#define _seg_cs g_seg_cs
#define _seg_ds g_seg_ds
#define _seg_es g_seg_es
#define _seg_fs g_seg_fs
#define _seg_gs g_seg_gs
#define _seg_ss g_seg_ss
#endif

/* ============================================================
 * Sub-register Access
 * ============================================================ */

#define LO8(r)       ((uint8_t)((r) & 0xFF))
#define HI8(r)       ((uint8_t)(((r) >> 8) & 0xFF))
#define LO16(r)      ((uint16_t)((r) & 0xFFFF))

#define SET_LO8(r, v)   ((r) = ((r) & 0xFFFFFF00u) | ((uint32_t)(uint8_t)(v)))
#define SET_HI8(r, v)   ((r) = ((r) & 0xFFFF00FFu) | (((uint32_t)(uint8_t)(v)) << 8))
#define SET_LO16(r, v)  ((r) = ((r) & 0xFFFF0000u) | ((uint32_t)(uint16_t)(v)))

/* ============================================================
 * Memory Access
 *
 * The original XWA binary uses a fixed image base of 0x00400000.
 * We map the original data sections at their original VAs using
 * VirtualAlloc/CreateFileMapping so that address-dependent code
 * works correctly.
 *
 * g_mem_base is the offset from original VA to actual mapped address.
 * For fixed-base mapping, this is 0.
 * ============================================================ */

/* Equal to VOID_GUEST_BASE once the window is reserved; kept for code that
 * still reads it. Generated code does not: ADDR folds the constant. */
extern VOID_HIDDEN ptrdiff_t g_mem_base;

#if defined(_WIN32) && defined(__i386__) && defined(RECOMP_GENERATED_CODE) && defined(RECOMP_GUEST_PROVENANCE)
/* PC: guest VAs are host addresses. Generated code reaches guest memory
 * through g_guest_mem, an absolute symbol at address 0 (native/windows_host.c):
 * the same addresses, but the optimiser sees one object distinct from every
 * host global, so a guest store can no longer clobber the VM register file,
 * the x87 window or the loop counter, and their loads fold away. Other guest
 * threads only run inside calls, which still clobber everything. */
extern uint8_t g_guest_mem[];
#define ADDR(va)     ((uintptr_t)(g_guest_mem + (uint32_t)(va)))
#define RECOMP_GUEST_PTR(va) ((void *)(g_guest_mem + (uint32_t)(va)))
#elif defined(__ANDROID__) && defined(__aarch64__) && defined(RECOMP_GENERATED_CODE) && defined(RECOMP_GUEST_PROVENANCE)
/* ARM: the same single-object provenance. g_guest_mem is a hidden absolute
 * symbol at the guest window (android/host/core.c); the window lies beyond
 * PC-relative range, so a body loads it once from the GOT. */
/* Default visibility so each body loads the absolute window through the GOT.
 * A hidden declaration becomes a PC-relative ADRP, which cannot name an
 * absolute symbol outside the DSO. */
extern __attribute__((visibility("default"))) uint8_t g_guest_mem[];
#define ADDR(va)     ((uintptr_t)(g_guest_mem + (uint32_t)(va)))
#define RECOMP_GUEST_PTR(va) ((void *)(g_guest_mem + (uint32_t)(va)))
#else
#define ADDR(va)     ((uintptr_t)(uint32_t)(va) + (uintptr_t)VOID_GUEST_BASE)
#define RECOMP_GUEST_PTR(va) ((void *)ADDR(va))
#endif
#if defined(RECOMP_GUEST_STATE_SEPARATE) && defined(__ANDROID__) && defined(__aarch64__) && defined(RECOMP_GENERATED_CODE) && \
    !defined(RECOMP_GUEST_PROVENANCE)
#if !__has_builtin(__builtin_assume_separate_storage)
#error "Guest state separation requires separate-storage support"
#endif
_Static_assert(VOID_GUEST_BASE == 0x2000000000ull, "fixed ARM guest window required");
/* Native register objects predate the non-overlapping guest reservation.
 * Keep backedges, flags and hooks unrestricted so guest polling still reloads. */
static inline __attribute__((always_inline)) uintptr_t recomp_mem_addr(uint32_t va)
{
    uintptr_t pointer = (uintptr_t)va + (uintptr_t)VOID_GUEST_BASE;
    __builtin_assume_separate_storage((const void *)pointer, g_mm);
    __builtin_assume_separate_storage((const void *)pointer, &g_eax);
    __builtin_assume_separate_storage((const void *)pointer, &g_ecx);
    __builtin_assume_separate_storage((const void *)pointer, &g_edx);
    __builtin_assume_separate_storage((const void *)pointer, &g_ebx);
    __builtin_assume_separate_storage((const void *)pointer, &g_esp);
    __builtin_assume_separate_storage((const void *)pointer, &g_esi);
    __builtin_assume_separate_storage((const void *)pointer, &g_edi);
    __builtin_assume_separate_storage((const void *)pointer, &g_ebp);
    return pointer;
}
#define RECOMP_SEPARATE_MEM_ADDR(va) recomp_mem_addr((uint32_t)(va))
#else
#define RECOMP_SEPARATE_MEM_ADDR(va) RECOMP_GUEST_PTR(va)
#endif
#define RECOMP_MEM_ADDR(va) RECOMP_GUEST_PTR(va)
/* rep movsd / rep movsb with DF=0 (tools/build_android.py fast_rep_movs): a
 * forward copy is exactly memmove unless the destination starts inside the
 * source (the copy then replicates a pattern) or a range wraps the 4 GB guest
 * space. Those, and DF=1 copies, keep the lifted loop. */
static inline int recomp_movs_fast(uint32_t d, uint32_t s, uint32_t count, uint32_t unit)
{
    uint64_t bytes = (uint64_t)count * unit;
    if (!bytes || (uint64_t)d + bytes > 0x100000000ull || (uint64_t)s + bytes > 0x100000000ull) return 0;
    if (d > s && (uint64_t)(d - s) < bytes) return 0;
    memmove(RECOMP_GUEST_PTR(d), RECOMP_GUEST_PTR(s), (size_t)bytes);
    return 1;
}
/* Host pointer <-> guest VA for host code. */
#define GPTR(va)     ((void *)ADDR(va))
#define GVA(p)       ((uint32_t)((uintptr_t)(p) - (uintptr_t)VOID_GUEST_BASE))

/* Thread-relative segment bases. In Win32, fs: points at the TIB/TEB; gs is
 * unused on x86. The lifter emits fs:/gs: accesses as FS_BASE/GS_BASE + addr,
 * so the runtime points g_fs_base at a simulated TIB (VA). cs/ds/es/ss are flat. */
extern VOID_HIDDEN uint32_t g_fs_base;
extern VOID_HIDDEN uint32_t g_gs_base;
/* generated/fs-x86/fs_entry.h reuses the name FS_BASE for FS.dll's image
 * base; host code that needs both reads the module base through its own
 * constant (VOID_FS_IMAGE_BASE) instead of including that header here. */
#define FS_BASE  g_fs_base
#define GS_BASE  g_gs_base

/* DOS-extender hooks: what Lifter(dos=True) emits for int, port I/O, cli/sti,
 * hlt and segment loads (tools/lift/lift32.py _lift_dos). A DOS host such as
 * runtime/dos32 defines them; nothing else references them. Under DOS/4GW es
 * is a real selector (the PSP, the environment), so es: overrides get a base. */
extern VOID_HIDDEN uint32_t g_es_base;
#define ES_BASE  g_es_base
void     recomp_int(int n);
uint8_t  recomp_in8(uint32_t port);
uint16_t recomp_in16(uint32_t port);
uint32_t recomp_in32(uint32_t port);
void     recomp_out8(uint32_t port, uint8_t v);
void     recomp_out16(uint32_t port, uint16_t v);
void     recomp_out32(uint32_t port, uint32_t v);
void     recomp_ins(uint32_t port, uint32_t va, int size, uint32_t count, int dir);
void     recomp_outs(uint32_t port, uint32_t va, int size, uint32_t count, int dir);
void     recomp_cli(void);
void     recomp_sti(void);
void     recomp_hlt(void);
void     recomp_set_seg(int sreg, uint32_t selector);

/* Guest memory accesses are volatile by default, as upstream has them.
 * RECOMP_PLAIN_MEMORY (generated code only) makes them ordinary accesses the
 * optimiser may combine, forward and reuse. Only the thread holding the
 * machine runs lifted code, and the machine changes hands only inside calls,
 * which the compiler treats as clobbering memory. A polling loop still
 * reloads: RECOMP_BACKEDGE may call recomp_yield_hook, and that call is the
 * clobber. Provenance puts guest memory in a different object from
 * g_backedges, so the counter store alone does not reload a flag. Do not LTO
 * this with a yield hook whose body the compiler can see. -fno-strict-aliasing
 * keeps mixed-type views of one address (MEM32 store, MEMF load) well defined. */
#if defined(RECOMP_GENERATED_CODE) && defined(RECOMP_PLAIN_MEMORY)
#define RECOMP_MEM_QUAL
#else
#define RECOMP_MEM_QUAL volatile
#endif
#define MEM8(addr)   (*(RECOMP_MEM_QUAL uint8_t  *)RECOMP_MEM_ADDR(addr))
#define MEM16(addr)  (*(RECOMP_MEM_QUAL uint16_t *)RECOMP_MEM_ADDR(addr))
#define MEM32(addr)  (*(RECOMP_MEM_QUAL uint32_t *)RECOMP_MEM_ADDR(addr))
#define MEM64(addr)  (*(RECOMP_MEM_QUAL uint64_t *)RECOMP_MEM_ADDR(addr))
#define MEMF(addr)   (*(RECOMP_MEM_QUAL float    *)RECOMP_MEM_ADDR(addr))
#define MEMD(addr)   (*(RECOMP_MEM_QUAL double   *)RECOMP_MEM_ADDR(addr))

/* Set 32-bit values in memory (for rep stosd) */
static inline void MEMSET32(void* dst, uint32_t val, uint32_t count) {
    uint32_t* p = (uint32_t*)dst;
    for (uint32_t i = 0; i < count; i++) p[i] = val;
}

/* And 16-bit, for `rep stosw` -- which is how a run-length codec writes a run
 * of one colour, and so how most of a 1990s background image gets drawn. */
static inline void MEMSET16(void* dst, uint16_t val, uint32_t count) {
    uint16_t* p = (uint16_t*)dst;
    for (uint32_t i = 0; i < count; i++) p[i] = val;
}

/* ============================================================
 * Stack Operations
 * ============================================================ */

/* Evaluate the operand BEFORE moving esp. x86 reads the source of
 * push dword ptr [esp+N] at the OLD esp; decrementing first makes every
 * esp-relative push read one slot too low -- which lands on the return
 * address the caller pushed, so the callee sees RECOMP_RETADDR as an
 * argument. */
#define PUSH32(sp, val) do { \
    uint32_t _pv = (uint32_t)(val); \
    (sp) -= 4; \
    MEM32(sp) = _pv; \
} while(0)

#if defined(PK_NAN_TRACE) && defined(RECOMP_GENERATED_CODE)
#include "pk_wtrace.h"
/* RECOMP_CALL and its variants use this for the dummy return slot. */
#undef PUSH32
#define PUSH32(sp, val) PK_WTRACE_PUSH(32, pk_wtrace_call_site, (val))
#endif

#define POP32_VAL(sp) ({ \
    uint32_t _v = MEM32(sp); \
    (sp) += 4; \
    _v; \
})

/* MSVC doesn't support statement expressions, so use a function */
#ifdef _MSC_VER
static inline uint32_t _pop32(uint32_t* sp) {
    uint32_t v = MEM32(*sp);
    *sp += 4;
    return v;
}
#undef POP32_VAL
#define POP32_VAL(sp) _pop32(&(sp))
#endif

/* Two-arg pop: store the popped value into an lvalue destination (register or
 * MEM32(...)). The lifter emits this form for `pop r/m32`. Defined via POP32_VAL
 * so it picks up the GCC statement-expr / MSVC inline-function variant above. */
#define POP32(sp, dest) do { (dest) = POP32_VAL(sp); } while(0)

/*
 * The 16-bit forms. `push bp` / `pop bp` (66 55 / 66 5D) move esp by TWO, and
 * the pop writes only BP -- the top half of EBP is untouched.
 *
 * Lifting them as their 32-bit cousins looks harmless while a push and a pop
 * are paired, because the stack still balances. The register does not: a
 * 32-bit pop into ebp replaces the whole of it with the zero-extended word, so
 * `push bp ... pop bp ... leave` came back with ebp = 0x0000FD48 instead of
 * 0x022AFD48, handed that to esp, and the next stack read was at 64 KB. This
 * game's sprite code is full of 16-bit register traffic; that is where it bit.
 */
#define PUSH16(sp, val) do { \
    uint16_t _pv = (uint16_t)(val); \
    (sp) -= 2; \
    MEM16(sp) = _pv; \
} while(0)

static inline uint16_t _pop16(uint32_t *sp) {
    uint16_t v = MEM16(*sp);
    *sp += 2;
    return v;
}
#define POP16_VAL(sp) _pop16(&(sp))

#define PUSHAD() do { \
    uint32_t _tmp_esp = esp; \
    PUSH32(esp, eax); PUSH32(esp, ecx); PUSH32(esp, edx); PUSH32(esp, ebx); \
    PUSH32(esp, _tmp_esp); PUSH32(esp, ebp); PUSH32(esp, esi); PUSH32(esp, edi); \
} while(0)

#define POPAD() do { \
    edi = POP32_VAL(esp); esi = POP32_VAL(esp); ebp = POP32_VAL(esp); \
    esp += 4; /* skip saved ESP */ \
    ebx = POP32_VAL(esp); edx = POP32_VAL(esp); ecx = POP32_VAL(esp); eax = POP32_VAL(esp); \
} while(0)

/* ============================================================
 * Condition Macros
 *
 * Pattern-matched from flag-setter (cmp/test/sub/etc.) to
 * flag-consumer (jcc/setcc/cmovcc).
 * ============================================================ */

/* Compare-based conditions (from cmp a, b) */
#define CMP_EQ(a, b)   ((uint32_t)(a) == (uint32_t)(b))
#define CMP_NE(a, b)   ((uint32_t)(a) != (uint32_t)(b))
#define CMP_B(a, b)    ((uint32_t)(a) < (uint32_t)(b))      /* unsigned < */
#define CMP_BE(a, b)   ((uint32_t)(a) <= (uint32_t)(b))     /* unsigned <= */
#define CMP_A(a, b)    ((uint32_t)(a) > (uint32_t)(b))      /* unsigned > */
#define CMP_AE(a, b)   ((uint32_t)(a) >= (uint32_t)(b))     /* unsigned >= */
#define CMP_L(a, b)    ((int32_t)(a) < (int32_t)(b))        /* signed < */
#define CMP_LE(a, b)   ((int32_t)(a) <= (int32_t)(b))       /* signed <= */
#define CMP_G(a, b)    ((int32_t)(a) > (int32_t)(b))        /* signed > */
#define CMP_GE(a, b)   ((int32_t)(a) >= (int32_t)(b))       /* signed >= */
#define CMP_S(a, b)    ((int32_t)((uint32_t)(a) - (uint32_t)(b)) < 0)  /* sign flag */
#define CMP_NS(a, b)   ((int32_t)((uint32_t)(a) - (uint32_t)(b)) >= 0)
/* Overflow of a - b: the operands differ in sign and the result's sign differs from a's. */
#define CMP_O(a, b)    (((((uint32_t)(a) ^ (uint32_t)(b)) & ((uint32_t)(a) ^ ((uint32_t)(a) - (uint32_t)(b)))) >> 31) != 0)
#define CMP_NO(a, b)   (!CMP_O(a, b))
#define CMP_P(a, b)    ((int)recomp_parity8((uint8_t)((uint32_t)(a) - (uint32_t)(b))))
#define CMP_NP(a, b)   (!CMP_P(a, b))

/* Test-based conditions (from test a, b) */
#define TEST_Z(a, b)   (((uint32_t)(a) & (uint32_t)(b)) == 0)
#define TEST_NZ(a, b)  (((uint32_t)(a) & (uint32_t)(b)) != 0)
#define TEST_S(a, b)   ((int32_t)((uint32_t)(a) & (uint32_t)(b)) < 0)
#define TEST_NS(a, b)  ((int32_t)((uint32_t)(a) & (uint32_t)(b)) >= 0)
#define TEST_G(a, b)   ((int32_t)((uint32_t)(a) & (uint32_t)(b)) > 0)
#define TEST_LE(a, b)  ((int32_t)((uint32_t)(a) & (uint32_t)(b)) <= 0)

/* Bit test (from bt) */
#define BT_CF(base, bit) (((uint32_t)(base) >> ((uint32_t)(bit) & 31)) & 1)

/*
 * Runtime flag kind.
 *
 * A jcc is normally paired with its flag-setter at lift time, but the setter
 * is not always statically known: MSVC routinely branches into a block whose
 * predecessors set the flags with different instructions (the signed-modulo
 * idiom `and/jns/dec/or/inc/je` is one join, 64-bit compares another). The
 * lifter used to fall back to a stale _cf at those sites, which made the
 * branch read whatever carry happened to be lying around.
 *
 * _flag_a/_flag_b already survive across blocks -- they are plain function
 * locals -- so recording which *kind* of instruction wrote them is enough to
 * evaluate any condition exactly, wherever the branch turns up.
 */
enum {
    FK_NONE = 0,
    FK_CMP,     /* cmp, sub       -- a - b            */
    FK_ADD,     /* add            -- a + b            */
    FK_TEST,    /* and/or/xor/test/shift -- a & b     */
    FK_BT,      /* bt             -- CF = bit b of a  */
    FK_FCOM,    /* fcom           -- a is -1/0/1, 2 = unordered */
    /* INC and DEC are ADD and SUB that do NOT write CF. No condition can tell
     * them apart (a jcc reading CF after an inc is reading a flag the
     * instruction never wrote), but PUSHFD can: it has to report the carry
     * that was already there rather than the one the addition would have
     * produced. */
    FK_INC,     /* inc            -- a + b, CF preserved */
    FK_DEC,     /* dec            -- a - b, CF preserved */
    /* The flags as a literal word, from POPFD. Nothing is derived: every flag
     * is read from its own bit. The lazy triple cannot express an arbitrary
     * combination of flags, and a program that restores a saved EFLAGS is
     * asking for exactly that. */
    FK_EFLAGS
};

/* A NARROW setter's kind carries its left-align shift (24 for 8-bit, 16 for
 * 16-bit) in bits 8 and up. CF, ZF, SF and OF come out of the left-aligned
 * operands at 32 bits unchanged (lift32's _flag_capture); PF and AF are read
 * off the result's LOW byte, and only the shift says where that byte is. The
 * lifter knows the width statically, but a jcc at a join point reads the kind
 * at runtime, and there `fnstsw ax; test ah, 5; jp` -- MSVC's `x < 0.0` --
 * needs the parity of AH. Every reader masks the kind with FK_KIND. */
#define FK_NARROW(k, shift) ((uint32_t)(k) | ((uint32_t)(shift) << 8))
#define FK_KIND(k)          ((k) & 0xFFu)
#define FK_SHIFT(k)         ((k) >> 8)

enum {
    CC_E = 0, CC_NE, CC_S, CC_NS, CC_G, CC_GE, CC_L, CC_LE,
    CC_A, CC_AE, CC_B, CC_BE, CC_O, CC_NO, CC_P, CC_NP
};

static inline uint32_t recomp_parity8(uint8_t v);

static inline int recomp_cond(uint32_t kind, uint32_t a, uint32_t b, int cc) {
    uint32_t r, sh = FK_SHIFT(kind);
    int zf, sf, cf, of, pf;

    kind = FK_KIND(kind);
    if (kind == FK_EFLAGS) {
        cf = (int)(a & 1u);
        pf = (int)((a >> 2) & 1u);
        zf = (int)((a >> 6) & 1u);
        sf = (int)((a >> 7) & 1u);
        of = (int)((a >> 11) & 1u);
        goto decide;
    }

    if (kind == FK_FCOM) {
        int32_t v = (int32_t)a;          /* -1 less, 0 equal, 1 greater, 2 unordered */
        if (v == 2) {                    /* NaN: ZF = PF = CF = 1, as fcomi/sahf leave them */
            switch (cc) {
            case CC_E: case CC_B: case CC_BE: case CC_P: return 1;
            default:                                     return 0;
            }
        }
        switch (cc) {
        case CC_NP:               return 1;
        case CC_E:                return v == 0;
        case CC_NE:               return v != 0;
        case CC_B:  case CC_L:    return v <  0;
        case CC_BE: case CC_LE:   return v <= 0;
        case CC_A:  case CC_G:    return v >  0;
        case CC_AE: case CC_GE:   return v >= 0;
        default:                  return 0;
        }
    }

    switch (kind) {
    case FK_ADD:
    case FK_INC:                          /* CF here is the ADD's; after INC the
                                             real CF is the preserved one --
                                             see recomp_cond_cf */
        r  = a + b;
        cf = (r < a);
        of = (int)((~(a ^ b) & (a ^ r)) >> 31);
        break;
    case FK_TEST:
        r  = a & b;
        cf = 0;
        of = 0;
        break;
    case FK_BT:
        r  = 0;
        cf = (int)((a >> (b & 31)) & 1u);
        of = 0;
        break;
    default:                              /* FK_CMP, FK_DEC and FK_NONE */
        r  = a - b;
        cf = (a < b);
        of = (int)(((a ^ b) & (a ^ r)) >> 31);
        break;
    }
    zf = (r == 0);
    sf = (int)(r >> 31);
    pf = (int)recomp_parity8((uint8_t)(r >> sh));

decide:
    switch (cc) {
    case CC_E:   return zf;
    case CC_NE:  return !zf;
    case CC_S:   return sf;
    case CC_NS:  return !sf;
    case CC_G:   return !zf && (sf == of);
    case CC_GE:  return sf == of;
    case CC_L:   return sf != of;
    case CC_LE:  return zf || (sf != of);
    case CC_A:   return !cf && !zf;
    case CC_AE:  return !cf;
    case CC_B:   return cf;
    case CC_BE:  return cf || zf;
    case CC_O:   return of;
    case CC_NO:  return !of;
    case CC_P:   return pf;
    case CC_NP:  return !pf;
    }
    return 0;
}

/* recomp_cond, with the carry that inc/dec PRESERVE. `cmp; inc; jae` reads
 * the cmp's CF, which the lifted code still has in _cf; deriving it from the
 * inc's operands is wrong (it corrupted MSVC 6's small-block heap). */
/* x87 compare outcome: -1 less, 0 equal, 1 greater, 2 unordered (a NaN). */
#define FPU_CMP(x, y) ((x) < (y) ? -1 : (x) > (y) ? 1 : (x) == (y) ? 0 : 2)

static inline int recomp_cond_cf(uint32_t kind, uint32_t a, uint32_t b, int cc,
                                 uint32_t cf) {
    if ((FK_KIND(kind) == FK_INC || FK_KIND(kind) == FK_DEC) &&
        (cc == CC_B || cc == CC_AE || cc == CC_A || cc == CC_BE)) {
        int zf = recomp_cond(kind, a, b, CC_E);
        switch (cc) {
        case CC_B:  return cf != 0;
        case CC_AE: return cf == 0;
        case CC_A:  return cf == 0 && !zf;
        default:    return cf != 0 || zf;
        }
    }
    return recomp_cond(kind, a, b, cc);
}

/* CF as adc/sbb read it: derived from an add/sub/cmp's operands (which do
 * not write `_cf`), otherwise the `_cf` the instruction kept (adc, sbb, shifts,
 * logic ops, inc/dec, popfd/sahf). The lifter's precise_carry option. */
static inline uint32_t recomp_carry(uint32_t kind, uint32_t a, uint32_t b, uint32_t cf) {
    switch (FK_KIND(kind)) {
    case FK_ADD: return a + b < a;
    case FK_CMP: return a < b;
    default:     return cf;
    }
}

/* Bit 1 reads as 1 on every x86, and IF is set in any process this runtime
 * will ever host. A PUSHFD that omitted them differs from hardware in a way
 * guest CPU-detection code notices. */
#define RECOMP_EFLAGS_FIXED 0x00000202u

static inline uint32_t recomp_parity8(uint8_t v) {
    v ^= (uint8_t)(v >> 4);
    v ^= (uint8_t)(v >> 2);
    v ^= (uint8_t)(v >> 1);
    return (uint32_t)((~v) & 1u);
}

/* PF of a lazily captured result: parity of its low byte. `shift` undoes the
 * left-alignment _flag_capture gives narrow operands (24 for 8-bit). */
#define RECOMP_PF(r, shift) ((int)recomp_parity8((uint8_t)((uint32_t)(r) >> (shift))))

/* The six arithmetic flags as a word, given a result and the three that do
 * not come from it. */
static inline uint32_t recomp_flags_pack(uint32_t r, uint32_t cf, uint32_t af,
                                         uint32_t of) {
    uint32_t e = RECOMP_EFLAGS_FIXED | (cf & 1u) | ((af & 1u) << 4) | ((of & 1u) << 11);
    if (r == 0) e |= 0x40u;               /* ZF */
    e |= (r >> 31) << 7;                  /* SF */
    e |= recomp_parity8((uint8_t)r) << 2; /* PF */
    return e;
}

/*
 * The flags as one word: PUSHFD, and the flag oracle the differential harness
 * compares against.
 *
 * The lazy tuple already holds everything the six arithmetic flags derive
 * from, so this is that derivation done all at once instead of one flag at a
 * time. CF is the exception: the tuple carries it for ADD/SUB/CMP, while
 * shifts, rotates, NEG, STC/CLC/CMC and ADC/SBB maintain the running `_cf` --
 * so every other kind takes the carry it is handed.
 *
 * AF exists here and nowhere else in the 32-bit model. It costs nothing --
 * (a ^ b ^ r) bit 4 comes out of operands the tuple already stored -- and
 * PUSHFD round-trips it, so code that saves and restores flags around a call
 * does not silently drop a flag it never mentions. Hardware leaves AF
 * undefined after a logic op; this reports 0 there, deterministically.
 */
static inline uint32_t recomp_eflags(uint32_t kind, uint32_t a, uint32_t b,
                                     uint32_t cf_in, int df) {
    uint32_t r, e, sh = FK_SHIFT(kind);
    uint32_t cf = cf_in & 1u, of = 0, af = 0;

    kind = FK_KIND(kind);

    if (kind == FK_EFLAGS) {
        /* Already a word. DF still comes from `_df`: a CLD after the POPFD
           moved it and the saved word did not follow.

           AC (18) and ID (21) ride along because a POPFD/PUSHFD pair is how
           every 1990s binary asks the CPU a yes/no question about itself: write
           the bit, read it back, see whether it stuck. ID is the CPUID probe --
           drop it here and the readback matches the original word, the program
           concludes there is no CPUID, and a game that needs MMX puts up "This
           CPU does not have an MMX unit" and quits. They are the only two bits
           user mode can actually toggle, so carrying them costs one mask. */
        e = (a & (1u | 4u | 0x10u | 0x40u | 0x80u | 0x800u
                  | 0x40000u | 0x200000u)) | RECOMP_EFLAGS_FIXED;
        return (df < 0) ? (e | 0x400u) : e;
    }

    switch (kind) {
    case FK_ADD: case FK_INC:
        r  = a + b;
        if (kind == FK_ADD) cf = (r < a);
        of = (~(a ^ b) & (a ^ r)) >> 31;
        af = ((a ^ b ^ r) >> (sh + 4)) & 1u;
        break;
    case FK_TEST:
        /* and/or/xor/test clear CF (the lifter stores that); a shift leaves
           the bit it shifted out in `_cf`. Either way the carry is `cf_in`. */
        r  = a & b;
        break;
    case FK_BT:
        r  = 0;
        cf = (a >> (b & 31)) & 1u;
        break;
    case FK_NONE: case FK_FCOM:
        /* Nothing has written the arithmetic flags (or fcom wrote a comparison
           this word cannot express). Report the carry we hold and leave the
           rest clear: deriving ZF and PF from an invented zero result would
           report two flags as set that no instruction ever set. */
        e = RECOMP_EFLAGS_FIXED | cf;
        return (df < 0) ? (e | 0x400u) : e;
    default:                              /* FK_CMP, FK_DEC */
        r  = a - b;
        if (kind == FK_CMP) cf = (a < b);
        of = ((a ^ b) & (a ^ r)) >> 31;
        af = ((a ^ b ^ r) >> (sh + 4)) & 1u;
        break;
    }

    e = recomp_flags_pack(r, cf, af, of);
    if (sh)                               /* narrow: PF of the low byte, at bit sh */
        e = (e & ~4u) | (recomp_parity8((uint8_t)(r >> sh)) << 2);
    if (df < 0) e |= 0x400u;              /* DF */
    return e;
}

/*
 * ADC and SBB take the carry as a THIRD input, and the lazy triple cannot hold
 * one: folding it into the source (`a + (b + c)`) loses it whenever b is all
 * ones, and modelling `a - b - c` as a SUB of `b + c` gets the borrow wrong
 * whenever a != b. So they compute their flags at the instruction and hand
 * back the finished word, which the caller stores as FK_EFLAGS -- the same
 * escape hatch POPFD uses.
 */
static inline uint32_t recomp_flags_adc(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t r = a + b + c;
    return recomp_flags_pack(r,
                             c ? (r <= a) : (r < a),
                             ((a ^ b ^ r) >> 4) & 1u,
                             (~(a ^ b) & (a ^ r)) >> 31);
}

static inline uint32_t recomp_flags_sbb(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t r = a - b - c;
    return recomp_flags_pack(r,
                             c ? (a <= b) : (a < b),
                             ((a ^ b ^ r) >> 4) & 1u,
                             ((a ^ b) & (a ^ r)) >> 31);
}

/*
 * A rotate writes CF and leaves ZF, SF and OF alone.
 *
 * The lazy flag triple cannot say that: it holds one instruction's operands, so
 * publishing the rotate's carry through it would have to throw away the compare
 * that set ZF, and NOT publishing it leaves a following `jae`/`jb` reading the
 * carry of whatever came before. The RLE sprite decoder in Gizmos & Gadgets
 * does exactly this -- `sub bx,cx; rcr cl,1; rep movsw; jae` -- where the jae
 * is asking whether the count was odd, and answering it with the sub's borrow
 * ran the decoder off the end of both the sprite and the framebuffer.
 *
 * So a rotate freezes the flags into a word, the same escape hatch ADC and
 * POPFD use, and overwrites just the carry.
 *
 * OF is carried over rather than recomputed: x86 only defines it for a rotate
 * of exactly 1, and no compiler emits a branch on it.
 */
static inline uint32_t recomp_eflags_setcf(uint32_t kind, uint32_t a, uint32_t b,
                                           uint32_t cf, int df) {
    return (recomp_eflags(kind, a, b, cf, df) & ~1u) | (cf & 1u);
}

/* ============================================================
 * Bit Manipulation
 * ============================================================ */

#define ROL32(val, n) (((uint32_t)(val) << ((n) & 31)) | ((uint32_t)(val) >> (32 - ((n) & 31))))
#define ROR32(val, n) (((uint32_t)(val) >> ((n) & 31)) | ((uint32_t)(val) << (32 - ((n) & 31))))
#define BSWAP32(val)  ( (((val) & 0xFF) << 24) | (((val) & 0xFF00) << 8) | \
                        (((val) >> 8) & 0xFF00) | (((val) >> 24) & 0xFF) )

/* ============================================================
 * MMX
 *
 * Eight 64-bit registers holding packed bytes/words/dwords. On real hardware
 * they alias the x87 stack, which is why MMX code must `emms` before touching
 * the FPU again; we keep the two apart, so `emms` is a no-op here and code that
 * deliberately interleaved them would behave differently. POD does not: it is
 * the MMX build, and its rasterizer is a well-formed MMX block per span.
 *
 * Global, like the rest of the register file here; a multi-threaded target
 * wants them thread-local instead.
 * ============================================================ */

#define MM_W(v, i)  ((int16_t)((uint64_t)(v) >> ((i) * 16)))
#define MM_D(v, i)  ((int32_t)((uint64_t)(v) >> ((i) * 32)))
#define MM_PUT_W(i, x) ((uint64_t)(uint16_t)(x) << ((i) * 16))
#define MM_PUT_D(i, x) ((uint64_t)(uint32_t)(x) << ((i) * 32))


/* Clang lowers these exact integer lanes to the host's packed instructions.
 * Raw MMX storage stays uint64_t; no floating-point state or arithmetic is used. */
#if defined(__clang__)
#if __has_builtin(__builtin_elementwise_add_sat) && __has_builtin(__builtin_elementwise_sub_sat) && __has_builtin(__builtin_elementwise_min) && __has_builtin(__builtin_elementwise_max)
#define RECOMP_MMX_PACKED 1
typedef uint8_t mmx_u8x8 __attribute__((vector_size(8)));
typedef uint16_t mmx_u16x4 __attribute__((vector_size(8)));
typedef int16_t mmx_s16x4 __attribute__((vector_size(8)));
typedef uint32_t mmx_u32x2 __attribute__((vector_size(8)));
typedef int32_t mmx_s32x2 __attribute__((vector_size(8)));
typedef int32_t mmx_s32x4 __attribute__((vector_size(16)));
typedef uint32_t mmx_u32x4 __attribute__((vector_size(16)));
typedef int16_t mmx_s16x8 __attribute__((vector_size(16)));
typedef union {
    uint64_t raw;
    mmx_u8x8 bytes;
    mmx_u16x4 words;
    mmx_s16x4 signed_words;
    mmx_u32x2 dwords;
    mmx_s32x2 signed_dwords;
} mmx_bits;
#define MMX_VIEW(member, value) ((mmx_bits){.raw = (value)}.member)
#define MMX_RAW(member, value) ((mmx_bits){.member = (value)}.raw)
#endif
#endif

static inline int16_t mmx_sat16(int32_t v) {
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static inline uint64_t mmx_paddw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(words, MMX_VIEW(words, a) + MMX_VIEW(words, b));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, MM_W(a, i) + MM_W(b, i));
    return r;
#endif
}
static inline uint64_t mmx_psubw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(words, MMX_VIEW(words, a) - MMX_VIEW(words, b));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, MM_W(a, i) - MM_W(b, i));
    return r;
#endif
}
static inline uint64_t mmx_paddd(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(dwords, MMX_VIEW(dwords, a) + MMX_VIEW(dwords, b));
#else
    return MM_PUT_D(0, MM_D(a, 0) + MM_D(b, 0)) | MM_PUT_D(1, MM_D(a, 1) + MM_D(b, 1));
#endif
}
static inline uint64_t mmx_psubd(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(dwords, MMX_VIEW(dwords, a) - MMX_VIEW(dwords, b));
#else
    return MM_PUT_D(0, MM_D(a, 0) - MM_D(b, 0)) | MM_PUT_D(1, MM_D(a, 1) - MM_D(b, 1));
#endif
}
static inline uint64_t mmx_paddsw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(signed_words, __builtin_elementwise_add_sat(MMX_VIEW(signed_words, a), MMX_VIEW(signed_words, b)));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, mmx_sat16(MM_W(a, i) + MM_W(b, i)));
    return r;
#endif
}
static inline uint64_t mmx_psubsw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(signed_words, __builtin_elementwise_sub_sat(MMX_VIEW(signed_words, a), MMX_VIEW(signed_words, b)));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, mmx_sat16(MM_W(a, i) - MM_W(b, i)));
    return r;
#endif
}
/* High half of each signed 16x16 product -- the fixed-point multiply an MMX
 * rasterizer scales colour and texture coordinates with. */
static inline uint64_t mmx_pmulhw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    mmx_s32x4 product = __builtin_convertvector(MMX_VIEW(signed_words, a), mmx_s32x4) * __builtin_convertvector(MMX_VIEW(signed_words, b), mmx_s32x4);
    return MMX_RAW(signed_words, __builtin_convertvector(product >> 16, mmx_s16x4));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++)
        r |= MM_PUT_W(i, (int16_t)(((int32_t)MM_W(a, i) * MM_W(b, i)) >> 16));
    return r;
#endif
}
static inline uint64_t mmx_pmullw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(words, MMX_VIEW(words, a) * MMX_VIEW(words, b));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, (int16_t)((int32_t)MM_W(a, i) * MM_W(b, i)));
    return r;
#endif
}
/* Two dwords, each the sum of a neighbouring pair of 16x16 products. */
static inline uint64_t mmx_pmaddwd(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    mmx_s32x4 product = __builtin_convertvector(MMX_VIEW(signed_words, a), mmx_s32x4) * __builtin_convertvector(MMX_VIEW(signed_words, b), mmx_s32x4);
    mmx_u32x4 bits = __builtin_convertvector(product, mmx_u32x4);
    /* The exceptional (-32768 * -32768) pair wraps to 0x80000000. */
    return MMX_RAW(dwords, __builtin_shufflevector(bits, bits, 0, 2) + __builtin_shufflevector(bits, bits, 1, 3));
#else
    uint64_t r = 0;
    for (int i = 0; i < 2; i++)
        r |= MM_PUT_D(i, (int32_t)MM_W(a, i*2) * MM_W(b, i*2)
                       + (int32_t)MM_W(a, i*2+1) * MM_W(b, i*2+1));
    return r;
#endif
}
/* Interleave: the low (or high) halves of a and b, a's element first. */
static inline uint64_t mmx_punpcklwd(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(words, __builtin_shufflevector(MMX_VIEW(words, a), MMX_VIEW(words, b), 0, 4, 1, 5));
#else
    return MM_PUT_W(0, MM_W(a,0)) | MM_PUT_W(1, MM_W(b,0))
         | MM_PUT_W(2, MM_W(a,1)) | MM_PUT_W(3, MM_W(b,1));
#endif
}
static inline uint64_t mmx_punpckhwd(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(words, __builtin_shufflevector(MMX_VIEW(words, a), MMX_VIEW(words, b), 2, 6, 3, 7));
#else
    return MM_PUT_W(0, MM_W(a,2)) | MM_PUT_W(1, MM_W(b,2))
         | MM_PUT_W(2, MM_W(a,3)) | MM_PUT_W(3, MM_W(b,3));
#endif
}
static inline uint64_t mmx_punpcklbw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(bytes, __builtin_shufflevector(MMX_VIEW(bytes, a), MMX_VIEW(bytes, b), 0, 8, 1, 9, 2, 10, 3, 11));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) {
        r |= (uint64_t)(uint8_t)(a >> (i*8)) << (i*16);
        r |= (uint64_t)(uint8_t)(b >> (i*8)) << (i*16 + 8);
    }
    return r;
#endif
}
static inline uint64_t mmx_punpckhbw(uint64_t a, uint64_t b) {
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) {
        r |= (uint64_t)(uint8_t)(a >> (32 + i*8)) << (i*16);
        r |= (uint64_t)(uint8_t)(b >> (32 + i*8)) << (i*16 + 8);
    }
    return r;
}
static inline uint64_t mmx_punpckldq(uint64_t a, uint64_t b) {
    return (uint64_t)(uint32_t)a | ((uint64_t)(uint32_t)b << 32);
}
static inline uint64_t mmx_punpckhdq(uint64_t a, uint64_t b) {
    return (uint64_t)(uint32_t)(a >> 32) | ((uint64_t)(uint32_t)(b >> 32) << 32);
}
/* Shifts. A count wider than the element is not a wrapped shift on x86: the
 * logical forms produce zero and the arithmetic ones produce the sign. */
static inline uint64_t mmx_psllq(uint64_t a, uint32_t c) { return c > 63 ? 0 : a << c; }
static inline uint64_t mmx_psrlq(uint64_t a, uint32_t c) { return c > 63 ? 0 : a >> c; }
static inline uint64_t mmx_psllw(uint64_t a, uint32_t c) {
#ifdef RECOMP_MMX_PACKED
    if (c > 15) return 0;
    return MMX_RAW(words, MMX_VIEW(words, a) << c);
#else
    uint64_t r = 0;
    if (c > 15) return 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, (uint16_t)MM_W(a, i) << c);
    return r;
#endif
}
static inline uint64_t mmx_psrlw(uint64_t a, uint32_t c) {
#ifdef RECOMP_MMX_PACKED
    if (c > 15) return 0;
    return MMX_RAW(words, MMX_VIEW(words, a) >> c);
#else
    uint64_t r = 0;
    if (c > 15) return 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, (uint16_t)MM_W(a, i) >> c);
    return r;
#endif
}
static inline uint64_t mmx_psraw(uint64_t a, uint32_t c) {
#ifdef RECOMP_MMX_PACKED
    if (c > 15) c = 15;
    return MMX_RAW(signed_words, MMX_VIEW(signed_words, a) >> c);
#else
    uint64_t r = 0;
    if (c > 15) c = 15;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, (int16_t)(MM_W(a, i) >> c));
    return r;
#endif
}
static inline uint64_t mmx_pslld(uint64_t a, uint32_t c) {
    if (c > 31) return 0;
    return MM_PUT_D(0, (uint32_t)MM_D(a,0) << c) | MM_PUT_D(1, (uint32_t)MM_D(a,1) << c);
}
static inline uint64_t mmx_psrld(uint64_t a, uint32_t c) {
    if (c > 31) return 0;
    return MM_PUT_D(0, (uint32_t)MM_D(a,0) >> c) | MM_PUT_D(1, (uint32_t)MM_D(a,1) >> c);
}
static inline uint64_t mmx_psrad(uint64_t a, uint32_t c) {
#ifdef RECOMP_MMX_PACKED
    if (c > 31) c = 31;
    return MMX_RAW(signed_dwords, MMX_VIEW(signed_dwords, a) >> c);
#else
    if (c > 31) c = 31;
    return MM_PUT_D(0, MM_D(a,0) >> c) | MM_PUT_D(1, MM_D(a,1) >> c);
#endif
}
/* Pack with saturation, a's elements low. */
/* These packed forms have a different CFG from their scalar PGO ancestors. */
static inline __attribute__((no_profile_instrument_function)) uint64_t mmx_packssdw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    mmx_s32x4 values = __builtin_shufflevector(MMX_VIEW(signed_dwords, a), MMX_VIEW(signed_dwords, b), 0, 1, 2, 3);
    values = __builtin_elementwise_max(values, (mmx_s32x4){-32768,-32768,-32768,-32768});
    values = __builtin_elementwise_min(values, (mmx_s32x4){32767,32767,32767,32767});
    return MMX_RAW(signed_words, __builtin_convertvector(values, mmx_s16x4));
#else
    return MM_PUT_W(0, mmx_sat16(MM_D(a,0))) | MM_PUT_W(1, mmx_sat16(MM_D(a,1)))
         | MM_PUT_W(2, mmx_sat16(MM_D(b,0))) | MM_PUT_W(3, mmx_sat16(MM_D(b,1)));
#endif
}
static inline uint64_t mmx_packuswb(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    mmx_s16x8 words = __builtin_shufflevector(MMX_VIEW(signed_words, a), MMX_VIEW(signed_words, b), 0, 1, 2, 3, 4, 5, 6, 7);
    words = __builtin_elementwise_max(words, (mmx_s16x8){0,0,0,0,0,0,0,0});
    words = __builtin_elementwise_min(words, (mmx_s16x8){255,255,255,255,255,255,255,255});
    return MMX_RAW(bytes, __builtin_convertvector(words, mmx_u8x8));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) {
        int16_t v = MM_W(a, i); uint8_t p = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        r |= (uint64_t)p << (i * 8);
        v = MM_W(b, i);         p = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        r |= (uint64_t)p << (32 + i * 8);
    }
    return r;
#endif
}
static inline uint64_t mmx_pcmpeqw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(signed_words, MMX_VIEW(words, a) == MMX_VIEW(words, b));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, MM_W(a,i) == MM_W(b,i) ? 0xFFFF : 0);
    return r;
#endif
}
static inline __attribute__((no_profile_instrument_function)) uint64_t mmx_pcmpgtw(uint64_t a, uint64_t b) {
#ifdef RECOMP_MMX_PACKED
    return MMX_RAW(signed_words, MMX_VIEW(signed_words, a) > MMX_VIEW(signed_words, b));
#else
    uint64_t r = 0;
    for (int i = 0; i < 4; i++) r |= MM_PUT_W(i, MM_W(a,i) > MM_W(b,i) ? 0xFFFF : 0);
    return r;
#endif
}
static inline uint64_t mmx_pcmpeqd(uint64_t a, uint64_t b) {
    return MM_PUT_D(0, MM_D(a,0) == MM_D(b,0) ? -1 : 0) | MM_PUT_D(1, MM_D(a,1) == MM_D(b,1) ? -1 : 0);
}
static inline uint64_t mmx_pcmpgtd(uint64_t a, uint64_t b) {
    return MM_PUT_D(0, MM_D(a,0) > MM_D(b,0) ? -1 : 0) | MM_PUT_D(1, MM_D(a,1) > MM_D(b,1) ? -1 : 0);
}

/* Bytes, and the unsigned-saturating forms. A software renderer's translucency
 * is one paddusb per pixel: the texel's colour added to the screen's, each
 * channel stopping at 255. */
#define MM_B(v, i)     ((int8_t)((uint64_t)(v) >> ((i) * 8)))
#define MM_UB(v, i)    ((uint8_t)((uint64_t)(v) >> ((i) * 8)))
#define MM_UW(v, i)    ((uint16_t)((uint64_t)(v) >> ((i) * 16)))
#define MM_PUT_B(i, x) ((uint64_t)(uint8_t)(x) << ((i) * 8))
#define MMX_LANES(n, put, expr) do { for (int i = 0; i < (n); i++) r |= put(i, (expr)); } while (0)
static inline int mmx_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline uint64_t mmx_paddb(uint64_t a, uint64_t b)   { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, MM_UB(a,i) + MM_UB(b,i)); return r; }
static inline uint64_t mmx_psubb(uint64_t a, uint64_t b)   { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, MM_UB(a,i) - MM_UB(b,i)); return r; }
static inline uint64_t mmx_paddsb(uint64_t a, uint64_t b)  { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, mmx_clamp(MM_B(a,i) + MM_B(b,i), -128, 127)); return r; }
static inline uint64_t mmx_psubsb(uint64_t a, uint64_t b)  { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, mmx_clamp(MM_B(a,i) - MM_B(b,i), -128, 127)); return r; }
static inline uint64_t mmx_paddusb(uint64_t a, uint64_t b) { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, mmx_clamp(MM_UB(a,i) + MM_UB(b,i), 0, 255)); return r; }
static inline uint64_t mmx_psubusb(uint64_t a, uint64_t b) { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, mmx_clamp(MM_UB(a,i) - MM_UB(b,i), 0, 255)); return r; }
static inline uint64_t mmx_paddusw(uint64_t a, uint64_t b) { uint64_t r = 0; MMX_LANES(4, MM_PUT_W, mmx_clamp(MM_UW(a,i) + MM_UW(b,i), 0, 65535)); return r; }
static inline uint64_t mmx_psubusw(uint64_t a, uint64_t b) { uint64_t r = 0; MMX_LANES(4, MM_PUT_W, mmx_clamp(MM_UW(a,i) - MM_UW(b,i), 0, 65535)); return r; }
static inline uint64_t mmx_pcmpeqb(uint64_t a, uint64_t b) { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, MM_UB(a,i) == MM_UB(b,i) ? 0xFF : 0); return r; }
static inline uint64_t mmx_pcmpgtb(uint64_t a, uint64_t b) { uint64_t r = 0; MMX_LANES(8, MM_PUT_B, MM_B(a,i) > MM_B(b,i) ? 0xFF : 0); return r; }
/* Signed words to signed bytes with saturation, a's elements low. */
static inline uint64_t mmx_packsswb(uint64_t a, uint64_t b) {
    uint64_t r = 0;
    MMX_LANES(4, MM_PUT_B, mmx_clamp(MM_W(a,i), -128, 127));
    for (int i = 0; i < 4; i++) r |= MM_PUT_B(4 + i, mmx_clamp(MM_W(b,i), -128, 127));
    return r;
}

/* AMD 3DNow. Each MMX register is two float32 lanes. Inputs that are
 * denormal flush to a signed zero before the operation, matching the
 * 3DNow DAZ rule. Reciprocal seeds are exact, so the Newton steps below are
 * an identity when the compiler runs the full iteration on that seed:
 *   pfrcpit1: dest = 2 - dest*src
 *   pfrcpit2: dest = dest*src
 *   pfrsqit1: dest = 0.5*dest*(3 - src*dest*dest)
 * PFRCP / PFRSQRT read only the low lane and broadcast the result. */
static inline uint32_t pk_f32_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, 4);
    return bits;
}
static inline float pk_bits_f32(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, 4);
    return value;
}
static inline float pk_daz(uint32_t bits)
{
    if ((bits & 0x7f800000u) == 0) bits &= 0x80000000u;
    return pk_bits_f32(bits);
}
static inline uint64_t pk_pack_f32(uint32_t lo, uint32_t hi)
{
    return (uint64_t)lo | ((uint64_t)hi << 32);
}
static inline uint64_t mmx_pf_apply(uint64_t a, uint64_t b, int op)
{
    uint32_t out0, out1;
    int lane;
    out0 = out1 = 0;
    for (lane = 0; lane < 2; ++lane) {
        float fa = pk_daz((uint32_t)(a >> (32 * lane)));
        float fb = pk_daz((uint32_t)(b >> (32 * lane)));
        float result = 0.f;
        uint32_t bits;
        if (op == 0) result = fa + fb;
        else if (op == 1) result = fa - fb;
        else if (op == 2) result = fb - fa;
        else if (op == 3) result = fa * fb;
        else if (op == 4) {
            if (isnan(fa)) result = fb;
            else if (isnan(fb)) result = fa;
            else result = fa >= fb ? fa : fb;
        } else if (op == 5) {
            if (isnan(fa)) result = fb;
            else if (isnan(fb)) result = fa;
            else result = fa <= fb ? fa : fb;
        }
        if (op >= 6) {
            int pass = op == 6 ? fa == fb : op == 7 ? fa > fb : fa >= fb;
            bits = pass ? 0xffffffffu : 0u;
        } else bits = pk_f32_bits(result);
        if (lane == 0) out0 = bits;
        else out1 = bits;
    }
    return pk_pack_f32(out0, out1);
}
static inline uint64_t mmx_pfadd(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 0); }
static inline uint64_t mmx_pfsub(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 1); }
static inline uint64_t mmx_pfsubr(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 2); }
static inline uint64_t mmx_pfmul(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 3); }
static inline uint64_t mmx_pfmax(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 4); }
static inline uint64_t mmx_pfmin(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 5); }
static inline uint64_t mmx_pfcmpeq(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 6); }
static inline uint64_t mmx_pfcmpgt(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 7); }
static inline uint64_t mmx_pfcmpge(uint64_t a, uint64_t b) { return mmx_pf_apply(a, b, 8); }
static inline uint64_t mmx_pf_horiz(uint64_t a, uint64_t b, int op)
{
    float a0 = pk_daz((uint32_t)a), a1 = pk_daz((uint32_t)(a >> 32));
    float b0 = pk_daz((uint32_t)b), b1 = pk_daz((uint32_t)(b >> 32));
    float lo = op == 1 || op == 2 ? a0 - a1 : a0 + a1;
    float hi = op == 1 ? b0 - b1 : b0 + b1;
    return pk_pack_f32(pk_f32_bits(lo), pk_f32_bits(hi));
}
static inline uint64_t mmx_pfacc(uint64_t a, uint64_t b) { return mmx_pf_horiz(a, b, 0); }
static inline uint64_t mmx_pfnacc(uint64_t a, uint64_t b) { return mmx_pf_horiz(a, b, 1); }
static inline uint64_t mmx_pfpnacc(uint64_t a, uint64_t b) { return mmx_pf_horiz(a, b, 2); }
static inline uint64_t mmx_pi2fd(uint64_t dest, uint64_t src)
{
    (void)dest;
    float lo = (float)(int32_t)(uint32_t)src;
    float hi = (float)(int32_t)(uint32_t)(src >> 32);
    return pk_pack_f32(pk_f32_bits(lo), pk_f32_bits(hi));
}
static inline uint32_t pk_pf2id_lane(float value)
{
    /* 2^31 is the first magnitude that does not fit in int32. -2^31 does. */
    if (!isfinite(value) || value >= 2147483648.f || value < -2147483648.f)
        return 0x80000000u;
    return (uint32_t)(int32_t)truncf(value);
}
static inline uint64_t mmx_pf2id(uint64_t dest, uint64_t src)
{
    (void)dest;
    return pk_pack_f32(pk_pf2id_lane(pk_daz((uint32_t)src)),
                       pk_pf2id_lane(pk_daz((uint32_t)(src >> 32))));
}
static inline uint64_t mmx_pswapd(uint64_t dest, uint64_t src)
{
    (void)dest;
    return (src >> 32) | (src << 32);
}
static inline uint64_t mmx_pfrcp(uint64_t dest, uint64_t src)
{
    float value = pk_daz((uint32_t)src);
    uint32_t bits = pk_f32_bits(1.f / value);
    (void)dest;
    return pk_pack_f32(bits, bits);
}
static inline uint64_t mmx_pfrsqrt(uint64_t dest, uint64_t src)
{
    float value = pk_daz((uint32_t)src);
    uint32_t bits = pk_f32_bits(1.f / sqrtf(value));
    (void)dest;
    return pk_pack_f32(bits, bits);
}
static inline uint64_t mmx_pfrcpit1(uint64_t dest, uint64_t src)
{
    int lane;
    uint32_t out[2];
    for (lane = 0; lane < 2; ++lane) {
        float d = pk_daz((uint32_t)(dest >> (32 * lane)));
        float s = pk_daz((uint32_t)(src >> (32 * lane)));
        out[lane] = pk_f32_bits(2.f - d * s);
    }
    return pk_pack_f32(out[0], out[1]);
}
static inline uint64_t mmx_pfrcpit2(uint64_t dest, uint64_t src)
{
    return mmx_pfmul(dest, src);
}
static inline uint64_t mmx_pfrsqit1(uint64_t dest, uint64_t src)
{
    int lane;
    uint32_t out[2];
    for (lane = 0; lane < 2; ++lane) {
        float d = pk_daz((uint32_t)(dest >> (32 * lane)));
        float s = pk_daz((uint32_t)(src >> (32 * lane)));
        out[lane] = pk_f32_bits(0.5f * d * (3.f - s * d * d));
    }
    return pk_pack_f32(out[0], out[1]);
}
static inline uint64_t mmx_pmaxsw(uint64_t a, uint64_t b)
{
    uint64_t result = 0;
    int lane;
    for (lane = 0; lane < 4; ++lane) {
        int16_t left = MM_W(a, lane), right = MM_W(b, lane);
        result |= MM_PUT_W(lane, left > right ? left : right);
    }
    return result;
}
static inline uint32_t mmx_pmovmskb(uint64_t value)
{
    uint32_t mask = 0;
    int lane;
    for (lane = 0; lane < 8; ++lane)
        if (((value >> (8 * lane)) & 0x80u) != 0) mask |= 1u << lane;
    return mask;
}

/* ============================================================
 * SSE / SSE2
 *
 * Eight 128-bit registers, global like the rest of the register file; the
 * lifter emits _xmm[n] (tools/lift/lift32_sse.py has the instruction side).
 * Lanes are read through the union, so a register holds whatever bits were
 * put in it and a float lane never passes through the x87.
 *
 * MXCSR is kept for ldmxcsr/stmxcsr and its rounding field drives cvtss2si,
 * cvtsd2si and cvtps2pi. Exceptions stay masked, FTZ/DAZ are not modelled.
 * ============================================================ */

typedef union {
    float    f32[4];
    double   f64[2];
    uint64_t u64[2];
    uint32_t u32[4];
    int32_t  i32[4];
    uint16_t u16[8];
    int16_t  i16[8];
    uint8_t  u8[16];
} xmm_t;

extern VOID_HIDDEN xmm_t    g_xmm[8];
extern VOID_HIDDEN uint32_t g_mxcsr;

static inline xmm_t xmm_ld(uint32_t a) { xmm_t v; memcpy(&v, (const void*)ADDR(a), 16); return v; }
static inline void  xmm_st(uint32_t a, xmm_t v) { memcpy((void*)ADDR(a), &v, 16); }

static inline xmm_t recomp_palignr(xmm_t d, xmm_t s, unsigned count)
{
    xmm_t out;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned p = i + count;
        out.u8[i] = p < 16 ? s.u8[p] : p < 32 ? d.u8[p - 16] : 0;
    }
    return out;
}

static inline xmm_t recomp_punpckldq(xmm_t d, xmm_t s)
{
    xmm_t out = { .u32 = { d.u32[0], s.u32[0], d.u32[1], s.u32[1] } };
    return out;
}
static inline xmm_t recomp_punpcklwd(xmm_t d, xmm_t s)
{
    xmm_t out;
    int lane;
    for (lane = 0; lane < 4; ++lane) {
        out.u16[lane * 2] = d.u16[lane];
        out.u16[lane * 2 + 1] = s.u16[lane];
    }
    return out;
}
static inline xmm_t recomp_punpckhwd(xmm_t d, xmm_t s)
{
    xmm_t out;
    int lane;
    for (lane = 0; lane < 4; ++lane) {
        out.u16[lane * 2] = d.u16[4 + lane];
        out.u16[lane * 2 + 1] = s.u16[4 + lane];
    }
    return out;
}

/* PCMPISTRI: return CF/ZF/SF/OF and the element index through the pointer. */
static inline uint32_t recomp_pcmpistri(xmm_t d, xmm_t s, unsigned control, uint32_t *index_out)
{
    int words = control & 1u, sign = control & 2u, count = words ? 8 : 16;
    int32_t dv[16], sv[16];
    for (int i = 0; i < count; ++i) {
        dv[i] = words ? (sign ? (int32_t)(int16_t)d.u16[i] : (int32_t)d.u16[i])
                      : (sign ? (int32_t)(int8_t)d.u8[i] : (int32_t)d.u8[i]);
        sv[i] = words ? (sign ? (int32_t)(int16_t)s.u16[i] : (int32_t)s.u16[i])
                      : (sign ? (int32_t)(int8_t)s.u8[i] : (int32_t)s.u8[i]);
    }
    int dl = 0, sl = 0;
    while (dl < count && dv[dl]) ++dl;
    while (sl < count && sv[sl]) ++sl;
    uint32_t res = 0;
    for (int i = 0; i < sl; ++i) {
        int match = 0;
        switch ((control >> 2) & 3u) {
        case 0:
            for (int j = 0; j < dl; ++j) if (sv[i] == dv[j]) { match = 1; break; }
            break;
        case 1:
            for (int j = 0; j + 1 < dl; j += 2)
                if (dv[j] <= sv[i] && sv[i] <= dv[j + 1]) { match = 1; break; }
            break;
        case 2:
            if (i < dl && sv[i] == dv[i]) match = 1;
            break;
        default:
            match = i + sl <= dl;
            for (int j = 0; match && j < sl; ++j) if (sv[j] != dv[i + j]) match = 0;
            break;
        }
        if (control & 0x10u) match = !match;
        if ((control & 0x20u) && i >= dl) match = 0;
        if (match) res |= 1u << i;
    }
    uint32_t res2 = res;
    *index_out = res2 ? (control & 0x40u ? (uint32_t)(31 - __builtin_clz(res2))
                                         : (uint32_t)__builtin_ctz(res2)) : (uint32_t)count;
    return (sl < count ? 0x40u : 0u) | (dl < count ? 0x80u : 0u) |
           (res2 ? 1u : 0u) | ((res2 & 1u) ? 0x800u : 0u);
}

static inline float    sse_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t sse_u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline double   sse_f64(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline uint64_t sse_u64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

/* float/double -> int32 as cvt(t)ss2si does: NaN or out of range gives the
 * "integer indefinite" 0x80000000. Rounding is MXCSR's (bits 13-14), or
 * toward zero for the cvtt forms. */
static inline int32_t sse_cvt_i32(double v, int chop) {
    if (!chop)
        switch ((g_mxcsr >> 13) & 3) {
        case 0: v = nearbyint(v); break;            /* the host's default: nearest-even */
        case 1: v = floor(v); break;
        case 2: v = ceil(v); break;
        default: v = trunc(v); break;
        }
    if (!(v > -2147483649.0 && v < 2147483648.0)) return (int32_t)0x80000000u;
    return (int32_t)v;
}

/* minss/maxss: the SECOND operand whenever the compare is false, NaN or
 * equal (+0 vs -0) included. A C fminf/fmaxf would not. */
static inline float  sse_minf(float a, float b) { return a < b ? a : b; }
static inline float  sse_maxf(float a, float b) { return a > b ? a : b; }
static inline double sse_mind(double a, double b) { return a < b ? a : b; }
static inline double sse_maxd(double a, double b) { return a > b ? a : b; }

/* comiss/ucomiss/comisd/ucomisd and fcomi: the EFLAGS word, ZF PF CF, with
 * OF SF AF clear. Unordered sets all three. */
#define SSE_COMI(a, b) ((a) < (b) ? 0x01u : (a) > (b) ? 0x00u : (a) == (b) ? 0x40u : 0x45u)

/* cmpXXps/ss predicates 0-7: eq lt le unord neq nlt nle ord. */
static inline uint32_t sse_cmp_pred(double a, double b, int p) {
    int r;
    switch (p & 7) {
    case 0: r = a == b; break;
    case 1: r = a < b; break;
    case 2: r = a <= b; break;
    case 3: r = a != a || b != b; break;
    case 4: r = !(a == b); break;
    case 5: r = !(a < b); break;
    case 6: r = !(a <= b); break;
    default: r = a == a && b == b; break;
    }
    return r ? 0xFFFFFFFFu : 0;
}

/* ============================================================
 * FPU Stack Helpers
 * ============================================================ */

/* The x87 register is 80 bits with a 64-bit mantissa; ours is a double with 53.
 * That is invisible for arithmetic but not for `fild qword / fistp qword`, the
 * era's idiom for moving 8 bytes (a packed x,y pair, a 64-bit counter): through
 * a double, a large high dword rounds away the low bits. Nocturne's clipper
 * copies vertices that way and got x = -20/65536 where the original had 0, then
 * filled a 65535-pixel span. So each slot shadows the exact int64 `fild qword`
 * loaded, and `fistp qword` stores the shadow while the slot's double still
 * equals it (nothing has computed on it since).
 *
 * selectany/weak: one shared instance, defined by the header itself, so no
 * project runtime has to grow a definition for it. */
#define RECOMP_SHARED_DATA __attribute__((weak))
#ifndef RECOMP_X87_WINDOW
extern VOID_HIDDEN int64_t g_st_i64[8];
#endif

static inline void fp_push_local_impl(double* st, int64_t* shadow, int* top, double val) {
    /* Shift stack down, push new value */
    for (int i = 7; i > 0; i--) { st[i] = st[i-1]; shadow[i] = shadow[i-1]; }
    st[0] = val;
    shadow[0] = 0;
    (*top)++;
}

static inline double fp_pop_local_impl(double* st, int64_t* shadow, int* top) {
    double val = st[0];
    int64_t popped_shadow = shadow[0];
    for (int i = 0; i < 7; i++) { st[i] = st[i+1]; shadow[i] = shadow[i+1]; }
    /* Pop marks a physical slot empty; its payload remains observable after FLDENV. */
    st[7] = val;
    shadow[7] = popped_shadow;
    (*top)--;
    return val;
}

static inline void lift32_clear_c1(void);
static inline void fp_push_impl(double* st, int* top, double val) {
    fp_push_local_impl(st, g_st_i64, top, val);
    lift32_clear_c1();
    unsigned p=(g_fpu_top_bias-(unsigned)*top)&7;
    if(((g_fpu_tw>>(2*p))&3)!=3) { --*top; g_fpu_top_bias=(g_fpu_top_bias-1)&7; }
    g_fpu_tw &= ~(3u<<(2*p));
}

static inline double fp_pop_impl(double* st, int* top) {
    unsigned p=(g_fpu_top_bias-(unsigned)*top)&7;
    unsigned empty=((g_fpu_tw>>(2*p))&3)==3;
    g_fpu_tw |= 3u<<(2*p);
    double value=fp_pop_local_impl(st, g_st_i64, top);
    if(empty) { ++*top; g_fpu_top_bias=(g_fpu_top_bias+1)&7; }
    return value;
}

static inline void fp_push_tagged_local_impl(double* st, int64_t* shadow, int* top,
                                              uint16_t* tags, unsigned *bias, double val) {
    fp_push_local_impl(st,shadow,top,val);
    lift32_clear_c1();
    unsigned p=(*bias-(unsigned)*top)&7;
    if(((*tags>>(2*p))&3)!=3) { --*top; *bias=(*bias-1)&7; }
    *tags &= ~(3u<<(2*p));
}
static inline double fp_pop_tagged_local_impl(double* st, int64_t* shadow, int* top,
                                              uint16_t* tags, unsigned *bias) {
    unsigned p=(*bias-(unsigned)*top)&7;
    unsigned empty=((*tags>>(2*p))&3)==3;
    *tags |= 3u<<(2*p);
    double value=fp_pop_local_impl(st,shadow,top);
    if(empty) { ++*top; *bias=(*bias+1)&7; }
    return value;
}

#ifdef RECOMP_X87_WINDOW
/* Rare (the window edge): out of line, so its two block moves are not
 * copied into every push and pop. */
static __attribute__((noinline, cold)) void fp_window_recentre(void) {
    int to = RECOMP_X87_SLOTS / 2 - 4;
    memmove(g_st_win + to, g_st_win + g_fp_sp, sizeof g_st);
    memmove(g_st_i64_win + to, g_st_i64_win + g_fp_sp, sizeof g_st_i64);
    g_fp_sp = to;
}

static inline void fp_window_push(double value) {
    if (__builtin_expect(g_fp_sp <= 8, 0)) fp_window_recentre();
    --g_fp_sp;
    g_st[0] = value;
    g_st_i64[0] = 0;
    ++g_fp_top;
    lift32_clear_c1();
    unsigned p=(g_fpu_top_bias-(unsigned)g_fp_top)&7;
    if(((g_fpu_tw>>(2*p))&3)!=3) { --g_fp_top; g_fpu_top_bias=(g_fpu_top_bias-1)&7; }
    g_fpu_tw &= ~(3u<<(2*p));
}

static inline double fp_window_pop(void) {
    double value = g_st[0]; int64_t shadow = g_st_i64[0];
    unsigned p=(g_fpu_top_bias-(unsigned)g_fp_top)&7;
    unsigned empty=((g_fpu_tw>>(2*p))&3)==3;
    g_fpu_tw |= 3u<<(2*p);
    ++g_fp_sp;
    if (__builtin_expect(g_fp_sp > RECOMP_X87_SLOTS - 9, 0)) fp_window_recentre();
    /* Preserve the old model's inactive slots, including exact integer shadows. */
    g_st[7] = value;
    g_st_i64[7] = shadow;
    --g_fp_top;
    if(empty) { ++g_fp_top; g_fpu_top_bias=(g_fpu_top_bias+1)&7; }
    return value;
}
#define fp_push(val) fp_window_push((val))
#define fp_pop() fp_window_pop()
#else
#define fp_push(val) fp_push_impl(_st, &_fp_top, (val))
#define fp_pop()     fp_pop_impl(_st, &_fp_top)
#endif

/* x87 stack slots as C locals (tools/x87_locals.py): a body whose stack depth
 * is known everywhere keeps each slot and its integer shadow in a local and
 * touches the global window only at its x87 boundaries. */
#define X87_SET(s, i, v) ((s) = (double)(v), (i) = 0)
#define X87_SET_I64(s, i, v) do { int64_t _pv = (int64_t)(v); (s) = (double)_pv; (i) = _pv; } while (0)
#define X87_XCH(a, ai, b, bi) do { double _t = (a); (a) = (b); (b) = _t;     int64_t _ti = (ai); (ai) = (bi); (bi) = _ti; } while (0)
#define X87_GPUSH(s, i) do { fp_push(s); g_st_i64[0] = (i); } while (0)
#define X87_GPOP(s, i) do { (i) = g_st_i64[0]; (s) = fp_pop(); } while (0)
#ifdef RECOMP_PROTOCOL_CHECK
/* Validation builds: a rewritten body must leave the global window exactly
 * c values lower and p values higher than it found it. */
void recomp_x87_violation(uint32_t va, int found, int expected);
#define X87_CHECK_ENTER() int _x87_top0 = g_fp_top
/* u: a callee's float may pass through unseen (x87_locals.analyse_full). */
#define X87_CHECK_EXIT(va, c, p, u) do { int _x87_net = g_fp_top - _x87_top0;     if (_x87_net != (p) - (c) && !((u) && _x87_net == (p) - (c) + 1))     recomp_x87_violation((va), _x87_net, (p) - (c)); } while (0)
#else
#define X87_CHECK_ENTER() ((void)0)
#define X87_CHECK_EXIT(va, c, p, u) ((void)0)
#endif

/* fild qword: push with the exact value shadowed. */
#define fp_push_i64(v) do { int64_t _pv = (int64_t)(v); \
    fp_push((double)_pv); g_st_i64[0] = _pv; } while (0)
/* fxch st(i), keeping each slot's shadow with its value. */
#define fp_xch(i) do { double _t = _st[0]; _st[0] = _st[i]; _st[i] = _t; \
    int64_t _ti = g_st_i64[0]; g_st_i64[0] = g_st_i64[i]; g_st_i64[i] = _ti; lift32_clear_c1(); } while (0)

/* fist/fistp round by the control word's RC field (bits 10-11), not by C's
 * truncating cast. MSVC's __ftol sets chop before its fistp, so a plain cast
 * looked right for years; Quake-lineage rasterisers deliberately run fistp in
 * nearest (the default), floor or ceil mode, and a cast shifts every span and
 * texture coordinate by up to one. */
static inline double fp_round_cw(double v, uint16_t cw) {
    switch ((cw >> 10) & 3) {
    case 0:  return nearbyint(v);   /* nearest-even: the host default mode */
    case 1:  return floor(v);
    case 2:  return ceil(v);
    default: return trunc(v);
    }
}
/* Every generated use is `(int32_t)fp_to_int(x)` (fistp dword). x86 stores the
 * integer indefinite 0x80000000 for NaN and anything outside int32 after
 * rounding; C leaves that cast undefined and ARM64 saturates. Hand the cast a
 * value it converts exactly to what the x87 would have stored. */
static inline double fp_round_i32(double v, uint16_t cw) {
    double r = fp_round_cw(v, cw);
    return (r >= -2147483648.0 && r <= 2147483647.0) ? r : -2147483648.0;
}
#define fp_to_int(v) fp_round_i32((v), _fpu_cw)

/* The control word's precision (bits 8-9) and rounding (10-11) fields.
 * Direct3D 9 sets single precision, round to nearest, on the thread that
 * creates a device without D3DCREATE_FPU_PRESERVE, as H5's does, and H5 then
 * runs that thread truncating (0x0C7F, read from the original's main thread):
 * every x87 add, subtract, multiply, divide and square root there chops its
 * result to a 24-bit significand, keeping the x87's wide exponent, and every
 * store to a float chops. H5's game data (the LAN game checksum: its own
 * decimal parser accumulates digits this way) and its simulation carry those
 * bits, so tools/build_android.py passes each such result through fp_pc and
 * each float store through fp_f32. The host stays round-to-nearest (the SSE
 * code keeps its own MXCSR rounding, as on x86): the double result is
 * rounded again here, which is exact for products and quotients of floats
 * and for sums within 29 bits of each other. The model's double is the
 * 53-bit mode (10), the Windows default; 64-bit (11) stays double. */
static inline double fp_round24(double v, unsigned rc) {
    uint64_t b;
    memcpy(&b, &v, 8);
    uint64_t low = b & 0x1FFFFFFFull;                      /* the 29 bits past a float's significand */
    if (!low || __builtin_expect((b & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) return v;
    uint64_t toward_zero = b - low, away = toward_zero + 0x20000000ull;   /* a carry steps the exponent */
    switch (rc & 3) {
    case 0:  b = low > 0x10000000ull || (low == 0x10000000ull && (b & 0x20000000ull)) ? away : toward_zero; break;
    case 1:  b = b >> 63 ? away : toward_zero; break;      /* down */
    case 2:  b = b >> 63 ? toward_zero : away; break;      /* up */
    default: b = toward_zero; break;                       /* chop */
    }
    memcpy(&v, &b, 8);
    return v;
}
/* The control word as masks on a double's bits, set at every fldcw
 * (fp_set_cw) and when a thread takes the machine: an arithmetic result keeps
 * the bits of g_fp_round_mask, a float store those of g_fp_store_mask. ~0
 * keeps the double (53/64-bit precision; a store rounding to nearest), ~0x1FFFFFFF
 * chops to 24 bits (H5's 0x0C7F), 0 takes the exact rounding of the other
 * modes. H5's main thread runs chopping: one load and one AND per result. */
extern VOID_HIDDEN uint64_t g_fp_round_mask, g_fp_store_mask;
static inline void fp_cw_masks(uint16_t cw) {
    unsigned rc = (cw >> 10) & 3u;
    g_fp_round_mask = (cw & 0x300) ? ~0ull : rc == 3 ? ~0x1FFFFFFFull : 0;
    g_fp_store_mask = rc == 0 ? ~0ull : rc == 3 ? ~0x1FFFFFFFull : 0;
}
#define fp_set_cw(v) (_fpu_cw = (uint16_t)(v), fp_cw_masks(_fpu_cw))
static inline double fp_bits_and(double v, uint64_t mask) {
#if defined(__aarch64__)
    return vget_lane_f64(vreinterpret_f64_u64(vand_u64(vreinterpret_u64_f64(vdup_n_f64(v)), vdup_n_u64(mask))), 0);
#else
    uint64_t b;
    memcpy(&b, &v, 8);
    b &= mask;
    memcpy(&v, &b, 8);
    return v;
#endif
}
/* Calls, not conditionals in the caller: clang's profile hash counts a
 * body's branches and conditionals, so the PGO profile still fits. */
static inline double fp_pc_round(double v) {
    uint64_t mask = g_fp_round_mask;
    if (__builtin_expect(!mask, 0)) return fp_round24(v, (unsigned)g_fpu_cw >> 10);
    return fp_bits_and(v, mask);
}
#define fp_pc(v) fp_pc_round(v)
/* fst/fstp dword: to a float by the rounding field. */
static inline float fp_f32_round(double v) {
    uint64_t mask = g_fp_store_mask;
    if (__builtin_expect(!mask, 0)) return (float)fp_round24(v, (unsigned)g_fpu_cw >> 10);
    return (float)fp_bits_and(v, mask);
}
#define fp_f32(v) fp_f32_round(v)

/* fistp qword: the exact shadow while st0 is still the value fild loaded;
 * otherwise the rounded value, or the 64-bit integer indefinite. */
static inline int64_t fp_st0_to_i64(double v0, int64_t shadow, uint16_t cw) {
    if (v0 == (double)shadow) return shadow;
    double r = fp_round_cw(v0, cw);
    return (r >= -9223372036854775808.0 && r < 9223372036854775808.0) ? (int64_t)r : INT64_MIN;
}

/* The 80-bit extended format, for `fld/fstp xword`. The model's stack is
 * double, so a load rounds to double and a store widens. The CRT keeps 2*pi
 * and friends as xword constants; a load that pushed 0.0 made sin/cos reduce
 * by fmod(x, 0) = NaN, and Gunman's AngleVectors drew nothing. */
static inline double fp_ld80(const uint8_t* p) {
    uint64_t m; uint16_t se;
    memcpy(&m, p, 8); memcpy(&se, p + 8, 2);
    int e = se & 0x7FFF;
    double v;
    if (e == 0x7FFF)
        v = (m << 1) ? NAN : INFINITY;
    else
        v = ldexp((double)m, (e ? e : 1) - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}
static inline void fp_st80(uint8_t* p, double v) {
    uint64_t m = 0; uint16_t se = signbit(v) ? 0x8000 : 0;
    if (isnan(v)) { se |= 0x7FFF; m = 0xC000000000000000ull; }
    else if (isinf(v)) { se |= 0x7FFF; m = 0x8000000000000000ull; }
    else if (v != 0.0) {
        int e; double f = frexp(fabs(v), &e);      /* f in [0.5, 1) */
        m = (uint64_t)ldexp(f, 64);                /* exact: 53 bits */
        se |= (uint16_t)(e - 1 + 16383);
    }
    memcpy(p, &m, 8); memcpy(p + 8, &se, 2);
}

/* ============================================================
 * CPUID stub
 * ============================================================ */

/* Feature bits the guest may see, ANDed into leaf 1 (edx/ecx) and leaf
 * 0x80000001 (edx: 3DNow!). All ones by default. Libraries that dispatch on
 * CPUID -- D3DX above all -- pick SSE/3DNow! paths on a modern host, and the
 * global-register lifter does not implement most of those instructions; a
 * host that clears the bits gets the x87 paths instead (The Movies: 16,977
 * unimplemented SIMD sites against a handful of x87 ones). */
/* There is no x86 CPU to ask. The host answers from a fixed table
 * (void_cpuid in the host runtime) describing the processor the generated
 * code was validated with on Windows. */
void void_cpuid(uint32_t leaf, uint32_t subleaf);
static inline void CPUID_impl(uint32_t eax_val, uint32_t ebx_val, uint32_t ecx_val, uint32_t edx_val) {
    (void)ebx_val; (void)edx_val;
    void_cpuid(eax_val, ecx_val);
}

/* CPUID_impl writes the global registers */
#define CPUID(a, b, c, d) do { RECOMP_REGS_OUT(); CPUID_impl(a, b, c, d); RECOMP_REGS_IN(); } while (0)

/* RDTSC: the ARM64 virtual counter rescaled to the 3.4 GHz invariant TSC of
 * the processor in the CPUID table, so cycle budgets keep their PC length.
 * It counts from g_tsc_base (host/kernel32.c: an hour before the game process
 * started, the uptime GetTickCount and QPC report), not from the phone's boot:
 * Engine.dll 0x10001450 divides the TSC by the cycles per millisecond with a
 * 64/32 DIV, whose quotient overflows (#DE) after 2^32 ms, 49.7 days. */
extern VOID_HIDDEN uint64_t g_tsc_base;
static inline uint64_t void_tsc_scale(uint64_t ticks, uint64_t base, uint64_t freq) {
    ticks -= base;
    return freq ? (uint64_t)(((unsigned __int128)ticks * 3400000000u) / freq) : ticks;
}
static inline uint64_t __rdtsc(void) {
    uint64_t ticks, freq;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(ticks));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    return void_tsc_scale(ticks, g_tsc_base, freq);
}

/* ============================================================
 * Indirect Call Dispatch
 * ============================================================ */

/* The VA of the function currently executing (see RECOMP_ENTER below); an
 * unresolved dispatch is far more useful with its caller named. */
extern VOID_HIDDEN uint32_t g_cur_func;

/* ICALL trace ring buffer for crash diagnostics.
 *
 * Both halves matter. A target on its own says which vtable slot ran; the
 * CALLER is what you actually need, because an indirect call is how a null
 * `this` or a null argument gets handed across a module boundary, and the
 * function that built the argument is the one to read. Recovering it by hand
 * means a --calltrace and guessing which nearby entry was still on the stack,
 * and the entry ring is no help when the answer is 33 entries back. */
/* 32 was too small the first time it mattered: a method that makes a few
 * indirect calls of its own scrolls its own entry out of the ring, so the
 * report showed it as a caller and never as a target, and the function that
 * handed it a null argument was already gone. 128 costs a kilobyte. */
#define ICALL_TRACE_SIZE 128
extern VOID_HIDDEN uint32_t g_icall_trace[ICALL_TRACE_SIZE];
extern VOID_HIDDEN uint32_t g_icall_from[ICALL_TRACE_SIZE];
extern VOID_HIDDEN uint32_t g_icall_trace_idx;
extern VOID_HIDDEN uint32_t g_icall_count;

/* Lookup functions */
recomp_func_t recomp_lookup(uint32_t va);          /* binary search in dispatch table */
recomp_func_t recomp_lookup_manual(uint32_t va);    /* manual overrides */
recomp_func_t recomp_lookup_import(uint32_t va);    /* import bridges */
/* The three above in their x86 order (manual, lifted, import) behind one hash
 * probe. Never returns NULL: an unresolved guest target is fatal, exactly as
 * the Windows host's strict recomp_lookup_manual makes it. */
recomp_func_t void_resolve(uint32_t va);
/* The resolver's hash probe inlined into every indirect call of the generated code; a miss
 * (or the thunk counter of VOID_COUNT_THUNKS) takes the function (android/host/core.c). */
#define RECOMP_RESOLVE_CACHE_BITS 12
struct void_resolve_entry { uint32_t va; void (*fn)(void); };
extern VOID_HIDDEN struct void_resolve_entry void_resolve_cache[1u << RECOMP_RESOLVE_CACHE_BITS];
extern VOID_HIDDEN int void_resolve_count_thunks;
#if defined(RECOMP_GENERATED_CODE)
static inline __attribute__((always_inline)) recomp_func_t void_resolve_inline(uint32_t va)
{
    const struct void_resolve_entry *e = &void_resolve_cache[(va * 0x9E3779B1u) >> (32 - RECOMP_RESOLVE_CACHE_BITS)];
    if (__builtin_expect(void_resolve_count_thunks == 0 && e->va == va && va, 1)) return (recomp_func_t)e->fn;
    return (void_resolve)(va);
}
#define void_resolve(va) void_resolve_inline(va)
#endif

/* The dummy return address pushed before a recompiled call. The callee's lifted
 * `ret` pops it. 0xDEAD0000 is a recognizable marker, but if a stack imbalance
 * ever leaks it into a value (e.g. a size argument) the high bits are destructive.
 * Projects that have hit such a leak can define RECOMP_RETADDR=0u so a leak is
 * benign while it's tracked down. */
#ifndef RECOMP_RETADDR
#define RECOMP_RETADDR 0xDEAD0000u
#endif

/* Flags cross every transfer, as on the CPU: each call and tail hands the
 * caller's flags over (RECOMP_FLAGS_OUT), every function starts from them
 * (RECOMP_ENTER), and `ret` hands the callee's back. Without the first two, a
 * function reached by a tail jump started from FK_NONE, and one whose first
 * conditional reads flags its predecessor set took an arbitrary branch: the
 * MSVC CRT's `cos` runs a load helper, then falls into `_CIcos`, a separate
 * function whose first `je` tests the helper's ZF (Bunghole in One's ball
 * never moved). */

/* Call-site diagnostics: the caller VA in g_cur_func and the indirect-call
 * ring. Each costs global stores at every call that guest stores may alias,
 * so they are opt-in (-DRECOMP_CALL_DIAG) for crash investigations. */
#ifdef RECOMP_CALL_DIAG
#define RECOMP_DIAG_CALLER uint32_t _caller = g_cur_func;
#define RECOMP_DIAG_RESTORE() (g_cur_func = _caller)
#define RECOMP_DIAG_ICALL(va) (g_icall_trace[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = (va), \
    g_icall_from[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = g_cur_func, g_icall_trace_idx++)
#else
#define RECOMP_DIAG_CALLER
#define RECOMP_DIAG_RESTORE() ((void)0)
#define RECOMP_DIAG_ICALL(va) ((void)0)
#endif

/* Direct call to a known recompiled function */
#define RECOMP_CALL(func) do { \
    RECOMP_DIAG_CALLER \
    PUSH32(esp, RECOMP_RETADDR); /* dummy return address */ \
    RECOMP_FLAGS_OUT(); \
    RECOMP_REGS_OUT(); \
    func(); \
    RECOMP_REGS_IN(); \
    RECOMP_DIAG_RESTORE(); \
} while(0)

extern __thread uint32_t g_setjmp_resume;
#define RECOMP_SETJMP_CALL(func, continuation) do { \
    g_setjmp_resume = (continuation); \
    RECOMP_CALL(func); \
} while(0)

/* Indirect call through dispatch. void_resolve traps instead of returning
 * NULL, so the x86 build's "unresolved: skip with eax = 0" path is gone; the
 * Windows host never reached it either (its manual lookup trapped first). */
#define RECOMP_ICALL(target_va) do { \
    uint32_t _va = (uint32_t)(target_va); \
    RECOMP_DIAG_ICALL(_va); \
    RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); \
    recomp_func_t _fn = void_resolve(_va); \
    RECOMP_DIAG_CALLER \
    PUSH32(esp, RECOMP_RETADDR); \
    g_esp = esp; \
    _fn(); \
    RECOMP_REGS_IN(); \
    RECOMP_DIAG_RESTORE(); \
} while(0)

/* Indirect tail call (jmp through dispatch) */
#define RECOMP_ITAIL(target_va) do { \
    uint32_t _va = (uint32_t)(target_va); \
    RECOMP_DIAG_ICALL(_va); \
    if (_va != RECOMP_RETADDR) { /* setjmp and friends return by jumping \
        to the saved return address; that is a return, not a missing target. */ \
        RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); \
        recomp_func_t _fn = void_resolve(_va); \
        _fn(); RECOMP_REGS_IN(); \
    } \
} while(0)

/* Masked call protocol (tools/call_protocol.py, applied by the builders).
 * Bit order matches the analysis: eax ecx edx ebx esp ebp esi edi.
 * eax/ecx/edx/esp cross every call and exit, so every body's entry values of
 * them are current; ebx/esi/edi/ebp only cross where a callee may read or
 * change them outside the MSVC callee-saved discipline. A body whose
 * prologue pushes a callee-saved register and pops it before every exit does
 * not publish it: its callers keep their own copy. The flags cross only into
 * bodies that read them on entry; `ret` publishes them only where a caller
 * reads them after the call. Dead reloads into locals fold away. */
#if defined(RECOMP_GENERATED_CODE) && defined(RECOMP_LOCAL_REGS)
#define RECOMP_PUBLISH(m) do { \
    if ((m) & 0x01u) g_eax = l_eax; if ((m) & 0x02u) g_ecx = l_ecx; \
    if ((m) & 0x04u) g_edx = l_edx; if ((m) & 0x08u) g_ebx = l_ebx; \
    if ((m) & 0x10u) g_esp = l_esp; if ((m) & 0x20u) g_ebp = l_ebp; \
    if ((m) & 0x40u) g_esi = l_esi; if ((m) & 0x80u) g_edi = l_edi; \
    RECOMP_XMM_OUT(); RECOMP_BACKEDGE_OUT(); } while (0)
#define RECOMP_RELOAD(m) do { \
    if ((m) & 0x01u) l_eax = g_eax; if ((m) & 0x02u) l_ecx = g_ecx; \
    if ((m) & 0x04u) l_edx = g_edx; if ((m) & 0x08u) l_ebx = g_ebx; \
    if ((m) & 0x10u) l_esp = g_esp; if ((m) & 0x20u) l_ebp = g_ebp; \
    if ((m) & 0x40u) l_esi = g_esi; if ((m) & 0x80u) l_edi = g_edi; \
    RECOMP_XMM_IN(); RECOMP_BACKEDGE_IN(); } while (0)
#else
#define RECOMP_PUBLISH(m) do { RECOMP_XMM_OUT(); RECOMP_BACKEDGE_OUT(); } while (0)
#define RECOMP_RELOAD(m) do { RECOMP_XMM_IN(); RECOMP_BACKEDGE_IN(); } while (0)
#endif
#ifdef RECOMP_PROTOCOL_CHECK
/* Validation build: publish and reload everything, and report every
 * callee-saved register a callee changed although its summary (or the ABI,
 * for indirect calls) says it is preserved. */
void recomp_protocol_violation(uint32_t site, uint32_t target, uint32_t regs);
#define RECOMP_CHECK_PRESERVED(rel, site, target) do { \
    uint32_t _bad = 0; \
    if (!((rel) & 0x08u) && g_ebx != l_ebx) _bad |= 0x08u; \
    if (!((rel) & 0x20u) && g_ebp != l_ebp) _bad |= 0x20u; \
    if (!((rel) & 0x40u) && g_esi != l_esi) _bad |= 0x40u; \
    if (!((rel) & 0x80u) && g_edi != l_edi) _bad |= 0x80u; \
    if (_bad) recomp_protocol_violation((site), (target), _bad); \
} while (0)
#define RECOMP_CALL_P(func, pub, rel, fl, site) do { \
    PUSH32(esp, RECOMP_RETADDR); \
    RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(0xFFu); \
    func(); \
    RECOMP_CHECK_PRESERVED(rel, site, 0); \
    RECOMP_RELOAD(0xFFu); \
} while (0)
#define RECOMP_ICALL_P(target_va, pub, rel, fl, site) do { \
    uint32_t _va = (uint32_t)(target_va); \
    recomp_func_t _fn = void_resolve(_va); \
    PUSH32(esp, RECOMP_RETADDR); \
    RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(0xFFu); \
    _fn(); \
    RECOMP_CHECK_PRESERVED(rel, site, _va); \
    RECOMP_RELOAD(0xFFu); \
} while (0)
#define RECOMP_TAIL_P(func, pub, fl) do { \
    RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(0xFFu); \
    func(); \
} while (0)
#define RECOMP_ITAIL_P(target_va, pub, fl) do { \
    uint32_t _va = (uint32_t)(target_va); \
    if (_va != RECOMP_RETADDR) { \
        recomp_func_t _fn = void_resolve(_va); \
        RECOMP_FLAGS_OUT(); \
        RECOMP_PUBLISH(0xFFu); \
        _fn(); \
    } else { RECOMP_PUBLISH(0xFFu); } \
} while (0)
#define RECOMP_EXIT_P(m) RECOMP_PUBLISH(0xFFu)
#else
#define RECOMP_CALL_P(func, pub, rel, fl, site) do { \
    PUSH32(esp, RECOMP_RETADDR); \
    if (fl) RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(pub); \
    func(); \
    RECOMP_RELOAD(rel); \
} while (0)
#define RECOMP_ICALL_P(target_va, pub, rel, fl, site) do { \
    uint32_t _va = (uint32_t)(target_va); \
    recomp_func_t _fn = void_resolve(_va); \
    PUSH32(esp, RECOMP_RETADDR); \
    if (fl) RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(pub); \
    _fn(); \
    RECOMP_RELOAD(rel); \
} while (0)
/* A tail call publishes the callee's inputs and this body's exit set; the
 * callee's own exit publishes the rest, so the caller returns at once. */
#define RECOMP_TAIL_P(func, pub, fl) do { \
    if (fl) RECOMP_FLAGS_OUT(); \
    RECOMP_PUBLISH(pub); \
    func(); \
} while (0)
#define RECOMP_ITAIL_P(target_va, pub, fl) do { \
    uint32_t _va = (uint32_t)(target_va); \
    if (_va != RECOMP_RETADDR) { \
        recomp_func_t _fn = void_resolve(_va); \
        if (fl) RECOMP_FLAGS_OUT(); \
        RECOMP_PUBLISH(pub); \
        _fn(); \
    } else { RECOMP_PUBLISH(pub); } \
} while (0)
#define RECOMP_EXIT_P(m) RECOMP_PUBLISH(m)
#endif

/* `push target; ret` (Lifter dos=True): a jump to a computed address. Its own
 * name, so generate.py does not take it for an intra-function indirect jump. */
#define RECOMP_RET_JUMP(target_va) RECOMP_ITAIL(target_va)

/* ============================================================
 * Optional function-entry tracer (enable with -DRECOMP_TRACE).
 *
 * Each lifted function records its VA into a ring buffer on entry, so a crash
 * or unexpected exit can dump the last N functions that ran -- a poor-man's
 * backtrace when no debugger is available. Zero cost unless RECOMP_TRACE is set.
 * ============================================================ */
/* Always-on: the VA of the function currently executing. A plain global store
 * (no call), so unlike the ring tracer below it doesn't force register reloads --
 * useful for pinning a crash to a function without perturbing codegen. */
extern VOID_HIDDEN uint32_t g_cur_func;

#if defined(PK_STACK_POISON)
/* Stack poison (development, tools/build_android.py --poison): every lifted function fills the
 * 1 KiB below its entry esp with a quiet NaN naming it, 0xFFC00000 | ((va >> 2) & 0x3FFFFF).
 * The area is dead by the Win32 ABI (no red zone), so behaviour only changes where code reads
 * an uninitialized local: that value then is a NaN whose payload names the function whose frame
 * holds the local (decode: va = module base + ((bits & 0x3FFFFF) << 2)). */
static inline void pk_stack_poison(uint32_t sp, uint32_t va) {
    uint32_t pat = 0xFFC00000u | ((va >> 2) & 0x3FFFFFu);
    uint32_t *p = (uint32_t *)GPTR(sp - 1024u);
    for (int i = 0; i < 256; ++i) p[i] = pat;
}
#define RECOMP_ENTER(va) (pk_stack_poison(esp, (va)), RECOMP_FLAGS_IN())
#elif defined(RECOMP_TRACE)
/* An inline ring of the last entries, written without a call so that tracing
 * costs two stores; the host dumps it on a trap or a fatal signal. */
#if defined(PK_SOLVER_PROBE)
#define RECOMP_ENTER_SIZE 8192
#else
#define RECOMP_ENTER_SIZE 1024
#endif
extern VOID_HIDDEN uint32_t g_enter_trace[RECOMP_ENTER_SIZE];
extern VOID_HIDDEN uint32_t g_enter_idx;
#if defined(PK_SOLVER_PROBE)
/* probe builds: a watch on guest values (android/host/pk_probe.c pk_watch_slow) */
extern VOID_HIDDEN uint32_t g_pk_watch_n;
void pk_watch_slow(uint32_t va);
#define PK_WATCH_HOOK(va) (__builtin_expect(g_pk_watch_n != 0, 0) ? pk_watch_slow(va) : (void)0)
#else
#define PK_WATCH_HOOK(va) ((void)0)
#endif
#define RECOMP_ENTER(va) (g_cur_func = (va), \
    g_enter_trace[g_enter_idx++ & (RECOMP_ENTER_SIZE - 1)] = (va), PK_WATCH_HOOK(va), RECOMP_FLAGS_IN())
#elif defined(RECOMP_CALL_DIAG)
#define RECOMP_ENTER(va) (g_cur_func = (va), RECOMP_FLAGS_IN())
#else
/* Production: no per-entry store. g_cur_func is maintained only under
 * RECOMP_CALL_DIAG/RECOMP_TRACE; host diagnostics otherwise read 0. */
#define RECOMP_ENTER(va) (RECOMP_FLAGS_IN())
#endif

/* Guest C++ exceptions (runtime/native32/eh32.c). A lifted function whose
 * prologue installs an MSVC EH frame gets a host landing pad: on a caught
 * throw the runtime longjmps here with the guest registers set for the
 * catch's continuation, and the local dispatch goes to its label.
 * entry_esp is esp at entry (at the return address): the frame's ebp + 4. */
#include <setjmp.h>
typedef struct recomp_ehframe {
    struct recomp_ehframe* prev;
    jmp_buf  jb;
    uint32_t entry_esp;
    uint32_t resume;
} recomp_ehframe_t;
void recomp_eh_push(recomp_ehframe_t* f);
void recomp_eh_pop(recomp_ehframe_t* f);

/* Statically linked MSVC setjmp/longjmp. The lifted setjmp stores the dummy
 * return word and then returns, so a later longjmp cannot unwind the host
 * frames by jumping at that word. The host setjmp has to live in the caller.
 * longjmp's epilogue calls void_guest_jmp_try_resume, which longjmps here. */
typedef struct guest_jmp_context {
    uint32_t env, j_esp, j_ebp, j_ebx, j_esi, j_edi, fs, resume_eip;
    recomp_ehframe_t *eh_frames;
    uintptr_t host_sp;
    int armed;
    jmp_buf host;
} guest_jmp_context;
guest_jmp_context *void_guest_jmp_enter(uint32_t env);
void void_guest_jmp_bind(guest_jmp_context *ctx, uintptr_t host_sp);
void void_guest_jmp_landed(void);
void void_guest_jmp_try_resume(void);
static inline __attribute__((always_inline)) uintptr_t void_guest_host_sp(void)
{
    uintptr_t sp;
#if defined(__aarch64__)
    __asm__ volatile("mov %0, sp" : "=r"(sp));
#elif defined(__x86_64__)
    __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
#else
    sp = (uintptr_t)__builtin_frame_address(0);
#endif
    return sp;
}
#define RECOMP_MSVC_SETJMP(func) do { \
    uintptr_t _sj_sp = void_guest_host_sp(); \
    guest_jmp_context *_sj = void_guest_jmp_enter(MEM32(esp)); \
    if (setjmp(_sj->host)) { \
        void_guest_jmp_landed(); \
        RECOMP_REGS_IN(); \
    } else { \
        RECOMP_CALL(func); \
        if (eax == 0) void_guest_jmp_bind(_sj, _sj_sp); \
    } \
} while (0)
/* _setjmp: bionic's setjmp also saves the signal mask, a system call on every
 * entry to a function with an EH frame. The dispatcher pairs it with _longjmp. */
#define RECOMP_EH_ENTER()                                                     \
    recomp_ehframe_t _ehf;                                                    \
    _ehf.entry_esp = g_esp;                                                   \
    recomp_eh_push(&_ehf);                                                    \
    if (_setjmp(_ehf.jb)) { RECOMP_REGS_IN(); _flag_k = FK_NONE;              \
                           _itail_tgt = _ehf.resume; goto _ljump; }
#define RECOMP_EH_LEAVE() recomp_eh_pop(&_ehf)
/* A backward branch in lifted code: a loop. Every RECOMP_YIELD_EVERY of them,
 * hand the machine to other guest threads if the host has a way to
 * (native32_yield). A lifted spin-wait makes no native call, and native32
 * hands its machine lock over only at native calls, so a loop waiting on
 * another guest thread's flag never let that thread run: Yuri's Revenge's
 * exit spins until its sound thread acknowledges a stop (0x0040A047) and hung
 * there. The registers go back to the globals around the hand-over, which is
 * all a native call does. The counter is global and unsynchronised on purpose:
 * only the thread holding the machine runs lifted code. */
extern VOID_HIDDEN void (*recomp_yield_hook)(void);
/* g_backedges is a field of g_gpr. */
#ifndef RECOMP_YIELD_EVERY
#define RECOMP_YIELD_EVERY 0x1000u
#endif
/* Private source copies keep the loop counter local, publishing it at transfers. */
#define RECOMP_BACKEDGE_COUNTER g_backedges
#if defined(RECOMP_YIELD_ON_WAITERS)
/* PC: count loop iterations only while another guest thread waits for the
 * machine (native32's g_mach_waiters); with nobody waiting a backward branch
 * is one load. The hand-over quantum is unchanged. */
extern volatile long g_mach_waiters;
#define RECOMP_BACKEDGE() do { \
    if (__builtin_expect(g_mach_waiters != 0, 0) && ++RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && \
        recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT(); recomp_yield_hook(); RECOMP_REGS_IN(); \
    } } while (0)
#else
#define RECOMP_BACKEDGE() do { \
    if (++RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT(); recomp_yield_hook(); RECOMP_REGS_IN(); \
    } } while (0)
#endif

/* x87 stack in eight scalars (generated code only, -DRECOMP_X87_SCALAR).
 * The window is a global, so under -fno-strict-aliasing every guest inttoptr
 * store is assumed to clobber it and a fld/fcomp/fstp pair spills four times
 * per value. Scalars do not alias guest memory: a balanced push/pop stays in
 * NEON registers and is published to the window only at calls, yields and
 * returns. tools/x87_scalar.py rewrites _st[n] and g_st_i64[n] to these
 * names; the visible eight slots are the architectural state. */
#if defined(RECOMP_GENERATED_CODE) && defined(RECOMP_LOCAL_REGS) && defined(RECOMP_X87_SCALAR) && defined(RECOMP_X87_WINDOW)
#undef RECOMP_BACKEDGE_OUT
#undef RECOMP_BACKEDGE_IN
#undef RECOMP_BACKEDGE_COUNTER
#undef RECOMP_REGS_LOCALS
#undef RECOMP_REGS_OUT
#undef RECOMP_REGS_IN
#undef fp_push
#undef fp_pop
#undef fp_xch
#undef fp_push_i64
#define RECOMP_BACKEDGE_OUT() (g_backedges = l_backedges)
#define RECOMP_BACKEDGE_IN() (l_backedges = g_backedges)
#define RECOMP_BACKEDGE_COUNTER l_backedges
/* Guest memory cannot alias the host x87 window. Keep unchanged slots there;
 * only touched logical slots need publishing before a reader/call/yield. */
#define RECOMP_ST(i) (*({ l_dirty |= 1u << (i); &l_st##i; }))
#define RECOMP_SI(i) (*({ l_dirty |= 1u << (i); &l_si##i; }))
/* Local tags are ST-relative: constant two-bit rotations replace a variable
 * physical-slot shift on every push/pop. Rotate only at publication boundaries. */
static inline uint16_t fp_tags_to_logical(uint16_t tags, unsigned top) {
    unsigned shift = 2 * top;
    return ((unsigned)tags >> shift) | ((unsigned)tags << (16 - shift));
}
static inline uint16_t fp_tags_to_physical(uint16_t tags, unsigned top) {
    unsigned shift = 2 * top;
    return ((unsigned)tags << shift) | ((unsigned)tags >> (16 - shift));
}
#define RECOMP_X87_FLUSH() do { \
    g_fp_sp = l_gsp; \
    g_fp_top = l_top; \
    g_fpu_tw = fp_tags_to_physical(l_tw, l_ptop); g_fpu_top_bias = (l_ptop + (unsigned)l_top) & 7; \
    g_fpu_sw = l_sw; void_fpu_cmp = l_fcmp; \
    if (l_dirty & 1u) { g_st_win[l_gsp + 0] = l_st0; g_st_i64_win[l_gsp + 0] = l_si0; } \
    if (l_dirty & 2u) { g_st_win[l_gsp + 1] = l_st1; g_st_i64_win[l_gsp + 1] = l_si1; } \
    if (l_dirty & 4u) { g_st_win[l_gsp + 2] = l_st2; g_st_i64_win[l_gsp + 2] = l_si2; } \
    if (l_dirty & 8u) { g_st_win[l_gsp + 3] = l_st3; g_st_i64_win[l_gsp + 3] = l_si3; } \
    if (l_dirty & 16u) { g_st_win[l_gsp + 4] = l_st4; g_st_i64_win[l_gsp + 4] = l_si4; } \
    if (l_dirty & 32u) { g_st_win[l_gsp + 5] = l_st5; g_st_i64_win[l_gsp + 5] = l_si5; } \
    if (l_dirty & 64u) { g_st_win[l_gsp + 6] = l_st6; g_st_i64_win[l_gsp + 6] = l_si6; } \
    if (l_dirty & 128u) { g_st_win[l_gsp + 7] = l_st7; g_st_i64_win[l_gsp + 7] = l_si7; } \
    l_dirty = 0; \
} while (0)
/* The window is recentred when a body loads it (entry, after a call or a yield) with
 * RECOMP_X87_MARGIN slots to spare on both sides, never in a push or pop: a body's own
 * pushes stay within the x87's eight registers between two loads, and a push or pop
 * without a cold path that needs all sixteen scalars in memory lets the compiler keep the
 * stack in registers (a 4x4 matrix product compiled to 11k instructions with the check).
 * Tags and physical TOP follow the same publication boundaries as the payloads.
 * TOP moves on every push/pop, including overflow/underflow; depth changes only
 * when a tag changes occupancy. Export derives bias = TOP + depth (mod 8). */
#define RECOMP_X87_MARGIN 72
#define RECOMP_X87_LOAD() do { \
    if (__builtin_expect(g_fp_sp < RECOMP_X87_MARGIN || g_fp_sp > RECOMP_X87_SLOTS - RECOMP_X87_MARGIN, 0)) \
        fp_window_recentre(); \
    l_gsp = g_fp_sp; \
    l_top = g_fp_top; \
    l_ptop = (g_fpu_top_bias - (unsigned)g_fp_top) & 7; \
    l_tw = fp_tags_to_logical(g_fpu_tw, l_ptop); \
    l_sw = g_fpu_sw; l_fcmp = void_fpu_cmp; \
    l_st0 = g_st_win[l_gsp + 0]; l_st1 = g_st_win[l_gsp + 1]; l_st2 = g_st_win[l_gsp + 2]; l_st3 = g_st_win[l_gsp + 3]; \
    l_st4 = g_st_win[l_gsp + 4]; l_st5 = g_st_win[l_gsp + 5]; l_st6 = g_st_win[l_gsp + 6]; l_st7 = g_st_win[l_gsp + 7]; \
    l_si0 = g_st_i64_win[l_gsp + 0]; l_si1 = g_st_i64_win[l_gsp + 1]; l_si2 = g_st_i64_win[l_gsp + 2]; l_si3 = g_st_i64_win[l_gsp + 3]; \
    l_si4 = g_st_i64_win[l_gsp + 4]; l_si5 = g_st_i64_win[l_gsp + 5]; l_si6 = g_st_i64_win[l_gsp + 6]; l_si7 = g_st_i64_win[l_gsp + 7]; \
    l_dirty = 0; \
} while (0)
#define RECOMP_X87_RECENTRE() do { RECOMP_X87_FLUSH(); fp_window_recentre(); RECOMP_X87_LOAD(); } while (0)
#define RECOMP_REGS_LOCALS \
    uint32_t l_eax = g_eax, l_ecx = g_ecx, l_edx = g_edx, l_ebx = g_ebx, l_esp = g_esp, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp; \
    uint32_t l_backedges = g_backedges; \
    double l_st0 = 0, l_st1 = 0, l_st2 = 0, l_st3 = 0, l_st4 = 0, l_st5 = 0, l_st6 = 0, l_st7 = 0; \
    int64_t l_si0 = 0, l_si1 = 0, l_si2 = 0, l_si3 = 0, l_si4 = 0, l_si5 = 0, l_si6 = 0, l_si7 = 0; \
    int l_gsp = 0, l_top = 0; \
    uint16_t l_tw = 0; unsigned l_ptop = 0; \
    uint16_t l_sw = 0; int l_fcmp = 0; \
    unsigned l_dirty = 0; \
    int l_x87_init = ({ RECOMP_X87_LOAD(); 0; });
#define RECOMP_REGS_OUT() do { \
    g_eax = l_eax; g_ecx = l_ecx; g_edx = l_edx; g_ebx = l_ebx; \
    g_esp = l_esp; g_esi = l_esi; g_edi = l_edi; g_ebp = l_ebp; \
    RECOMP_XMM_OUT(); \
    RECOMP_X87_FLUSH(); \
    RECOMP_BACKEDGE_OUT(); \
} while (0)
#define RECOMP_REGS_IN() do { \
    l_eax = g_eax; l_ecx = g_ecx; l_edx = g_edx; l_ebx = g_ebx; \
    l_esp = g_esp; l_esi = g_esi; l_edi = g_edi; l_ebp = g_ebp; \
    RECOMP_XMM_IN(); \
    RECOMP_X87_LOAD(); \
    RECOMP_BACKEDGE_IN(); \
} while (0)
/* The lifter emits { double _v = _st[i]; ...; fp_push(_v); }: no macro local may be called _v here. */
#define fp_push(val) do { \
    double _fp_pushed = (double)(val); \
    l_st7 = l_st6; l_st6 = l_st5; l_st5 = l_st4; l_st4 = l_st3; \
    l_st3 = l_st2; l_st2 = l_st1; l_st1 = l_st0; l_st0 = _fp_pushed; \
    l_si7 = l_si6; l_si6 = l_si5; l_si5 = l_si4; l_si4 = l_si3; \
    l_si3 = l_si2; l_si2 = l_si1; l_si1 = l_si0; l_si0 = 0; \
    l_dirty = ((l_dirty << 1) | 1u) & 255u; \
    --l_gsp; \
    lift32_clear_c1(); \
    l_ptop = (l_ptop - 1) & 7; \
    l_tw = (uint16_t)((l_tw << 2) | (l_tw >> 14)); \
    l_top += (l_tw & 3) == 3; \
    l_tw &= ~3u; \
} while (0)
#define fp_pop() ({ \
    double _v = l_st0; int64_t _s = l_si0; \
    unsigned _empty = (l_tw & 3) == 3; \
    l_tw |= 3u; \
    l_tw = (uint16_t)((l_tw >> 2) | (l_tw << 14)); \
    l_st0 = l_st1; l_st1 = l_st2; l_st2 = l_st3; l_st3 = l_st4; \
    l_st4 = l_st5; l_st5 = l_st6; l_st6 = l_st7; l_st7 = _v; \
    l_si0 = l_si1; l_si1 = l_si2; l_si2 = l_si3; l_si3 = l_si4; \
    l_si4 = l_si5; l_si5 = l_si6; l_si6 = l_si7; l_si7 = _s; \
    l_dirty = (l_dirty >> 1) | 128u; \
    ++l_gsp; \
    l_top -= !_empty; \
    l_ptop = (l_ptop + 1) & 7; \
    _v; \
})
#define fp_xch(i) do { \
    double _t; int64_t _ti; \
    int _fp_exchange = (int)(i); \
    l_dirty |= 1u | (1u << ((unsigned)_fp_exchange & 7)); \
    switch (_fp_exchange) { \
    case 1: _t = l_st0; l_st0 = l_st1; l_st1 = _t; _ti = l_si0; l_si0 = l_si1; l_si1 = _ti; break; \
    case 2: _t = l_st0; l_st0 = l_st2; l_st2 = _t; _ti = l_si0; l_si0 = l_si2; l_si2 = _ti; break; \
    case 3: _t = l_st0; l_st0 = l_st3; l_st3 = _t; _ti = l_si0; l_si0 = l_si3; l_si3 = _ti; break; \
    case 4: _t = l_st0; l_st0 = l_st4; l_st4 = _t; _ti = l_si0; l_si0 = l_si4; l_si4 = _ti; break; \
    case 5: _t = l_st0; l_st0 = l_st5; l_st5 = _t; _ti = l_si0; l_si0 = l_si5; l_si5 = _ti; break; \
    case 6: _t = l_st0; l_st0 = l_st6; l_st6 = _t; _ti = l_si0; l_si0 = l_si6; l_si6 = _ti; break; \
    case 7: _t = l_st0; l_st0 = l_st7; l_st7 = _t; _ti = l_si0; l_si0 = l_si7; l_si7 = _ti; break; \
    default: break; \
    } \
    lift32_clear_c1(); \
} while (0)
#define fp_push_i64(v) do { int64_t _pv = (int64_t)(v); fp_push((double)_pv); l_si0 = _pv; } while (0)
#define void_fpu_save32(address) ({ RECOMP_X87_FLUSH(); int _ok = (void_fpu_save32)(address); RECOMP_X87_LOAD(); _ok; })
#define void_fpu_restore32(address) ({ RECOMP_X87_FLUSH(); int _ok = (void_fpu_restore32)(address); RECOMP_X87_LOAD(); _ok; })
#define void_fpu_stenv32(address) ({ RECOMP_X87_FLUSH(); int _ok = (void_fpu_stenv32)(address); RECOMP_X87_LOAD(); _ok; })
#define void_fpu_ldenv32(address) ({ RECOMP_X87_FLUSH(); int _ok = (void_fpu_ldenv32)(address); RECOMP_X87_LOAD(); _ok; })
#define void_fpu_remainder(address, nearest) do { RECOMP_X87_FLUSH(); (void_fpu_remainder)((address), (nearest)); RECOMP_X87_LOAD(); } while (0)
/* Integer bodies never read or write the x87 file. The caller that owns the
 * scalars publishes them before the call, and a later reload picks up anything
 * a nested x87 callee or another guest thread wrote during a yield. Skipping
 * the 16-slot copy on these frames is the load-path call tax. */
#define RECOMP_REGS_LOCALS_INT \
    uint32_t l_eax = g_eax, l_ecx = g_ecx, l_edx = g_edx, l_ebx = g_ebx, l_esp = g_esp, l_esi = g_esi, l_edi = g_edi, l_ebp = g_ebp; \
    uint32_t l_backedges = g_backedges;
#define RECOMP_REGS_OUT_INT() do { \
    g_eax = l_eax; g_ecx = l_ecx; g_edx = l_edx; g_ebx = l_ebx; \
    g_esp = l_esp; g_esi = l_esi; g_edi = l_edi; g_ebp = l_ebp; \
    RECOMP_XMM_OUT(); \
    RECOMP_BACKEDGE_OUT(); \
} while (0)
#define RECOMP_REGS_IN_INT() do { \
    l_eax = g_eax; l_ecx = g_ecx; l_edx = g_edx; l_ebx = g_ebx; \
    l_esp = g_esp; l_esi = g_esi; l_edi = g_edi; l_ebp = g_ebp; \
    RECOMP_XMM_IN(); \
    RECOMP_BACKEDGE_IN(); \
} while (0)
#define RECOMP_CALL_INT(func) do { \
    RECOMP_DIAG_CALLER \
    PUSH32(esp, RECOMP_RETADDR); \
    RECOMP_FLAGS_OUT(); \
    RECOMP_REGS_OUT_INT(); \
    func(); \
    RECOMP_REGS_IN_INT(); \
    RECOMP_DIAG_RESTORE(); \
} while (0)
#define RECOMP_ICALL_INT(target_va) do { \
    uint32_t _va = (uint32_t)(target_va); \
    RECOMP_DIAG_ICALL(_va); \
    RECOMP_FLAGS_OUT(); \
    RECOMP_REGS_OUT_INT(); \
    recomp_func_t _fn = void_resolve(_va); \
    RECOMP_DIAG_CALLER \
    PUSH32(esp, RECOMP_RETADDR); \
    g_esp = esp; \
    _fn(); \
    RECOMP_REGS_IN_INT(); \
    RECOMP_DIAG_RESTORE(); \
} while (0)
#if defined(RECOMP_YIELD_ON_WAITERS)
#define RECOMP_BACKEDGE_INT() do { \
    if (__builtin_expect(g_mach_waiters != 0, 0) && ++RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && \
        recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT_INT(); recomp_yield_hook(); RECOMP_REGS_IN_INT(); \
    } } while (0)
#else
#define RECOMP_BACKEDGE_INT() do { \
    if (++RECOMP_BACKEDGE_COUNTER >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
        RECOMP_BACKEDGE_COUNTER = 0; \
        RECOMP_REGS_OUT_INT(); recomp_yield_hook(); RECOMP_REGS_IN_INT(); \
    } } while (0)
#endif
/* Same transfer as RECOMP_ITAIL, without the x87 file this frame does not hold. */
#define RECOMP_ITAIL_INT(target_va) do { \
    uint32_t _va = (uint32_t)(target_va); \
    RECOMP_DIAG_ICALL(_va); \
    if (_va != RECOMP_RETADDR) { \
        RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT_INT(); \
        recomp_func_t _fn = void_resolve(_va); \
        _fn(); RECOMP_REGS_IN_INT(); \
    } \
} while (0)
#endif

/* Always-callable trace dump (no-op unless RECOMP_TRACE). */
void recomp_dump_trace(const char* why);

/* Stub macro for unimplemented imports */
#define STUB(name) do { \
    static int _warned = 0; \
    if (!_warned) { fprintf(stderr, "STUB: %s called\n", name); _warned = 1; } \
} while(0)

/* Development probes inserted into lifted code (tools/lift_painkiller.py, android/host/pk_probe.c). */
#ifdef PK_SOLVER_PROBE
void pk_probe_fit(uint32_t need_end, uint32_t end, uint32_t isl, uint32_t sp);
void pk_probe_built(uint32_t sp, uint32_t base, uint32_t isl);
void pk_probe_recs(uint32_t base, uint32_t end, uint32_t sp);
void pk_probe_solved(uint32_t sp, uint32_t isl);
void pk_probe_pos(int site, uint32_t m, uint32_t a, uint32_t b);
void pk_probe_ctor(uint32_t sp, uint32_t cinfo);
void pk_probe_ctor_done(uint32_t body, uint32_t cinfo, uint32_t ret);
#define PK_PROBE(call) call
#else
#define PK_PROBE(call) ((void)0)
#endif

#define LIFT32_CW_CHANGED() fp_cw_masks(g_fpu_cw)
#include "instruction_math.h"
#if defined(RECOMP_GENERATED_CODE) && defined(RECOMP_LOCAL_REGS) && defined(RECOMP_X87_SCALAR) && defined(RECOMP_X87_WINDOW)
#undef fp_occupy
#define fp_occupy(i) do { \
    unsigned _p = (unsigned)(i) & 7; \
    l_top += ((l_tw >> (2*_p)) & 3) == 3; \
    l_tw &= ~(3u << (2*_p)); lift32_clear_c1(); \
} while (0)
#define lift32_clear_c1() do { l_sw &= ~0x200u; if(l_fcmp >= 0x10000) l_fcmp &= ~0x200; } while (0)
#define lift32_fnclex() do { l_sw &= ~0x80ffu; } while (0)
#define lift32_status() lift32_status_fields(l_sw,l_fcmp,g_fpu_cw,l_ptop)
#define lift32_fist_status(v,s,b,c,h) ({ \
    uint64_t _fp_q = lift32_fist_status_at((v),(s),(b),(c),(h),l_tw,0,lift32_status()); \
    l_sw = g_fpu_sw; l_fcmp = void_fpu_cmp; _fp_q; \
})
/* These uncommon helpers operate on status, not the register payloads. */
#define lift32_fscale(x,y) ({ \
    g_fpu_sw = l_sw; void_fpu_cmp = l_fcmp; \
    double _fp_scaled = (lift32_fscale)((x),(y)); \
    l_sw = g_fpu_sw; l_fcmp = void_fpu_cmp; _fp_scaled; \
})
#define lift32_shadow_sign(s,a) do { \
    lift32_clear_c1(); int64_t *_fp_sign = (s); \
    *_fp_sign = lift32_shadow_sign_value(*_fp_sign,(a)); \
} while (0)
#define lift32_env(m,s,l,r,p) do { RECOMP_X87_FLUSH(); (lift32_env)((m),(s),(l),(r),(p)); fp_cw_masks(g_fpu_cw); RECOMP_X87_LOAD(); } while (0)
#define lift32_fninit() do { RECOMP_X87_FLUSH(); (lift32_fninit)(); fp_cw_masks(g_fpu_cw); RECOMP_X87_LOAD(); } while (0)
#endif

#endif /* RECOMP_TYPES_H */
