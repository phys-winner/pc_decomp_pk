/* Register file, dispatch, CPUID, x87 helpers and fatal diagnostics. */
#define _GNU_SOURCE
#include "host.h"
#include "com.h"
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <ucontext.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#ifdef __ANDROID__
#include <android/log.h>
#include <sys/system_properties.h>
#endif

/* ------------------------------------------------------------ register file */
VOID_HIDDEN recomp_gpr_file g_gpr;
#ifdef RECOMP_X87_WINDOW
VOID_HIDDEN double g_st_win[RECOMP_X87_SLOTS];
VOID_HIDDEN int64_t g_st_i64_win[RECOMP_X87_SLOTS];
VOID_HIDDEN int g_fp_sp = RECOMP_X87_SLOTS / 2;
#else
VOID_HIDDEN double g_st[8];
#endif
VOID_HIDDEN int g_fp_top;
VOID_HIDDEN uint16_t g_fpu_cw = 0x027F, g_fpu_sw, g_fpu_tw = 0xFFFF, g_fpu_cs, g_fpu_ds, g_fpu_opcode;
unsigned g_fpu_top_bias;
VOID_HIDDEN uint32_t g_fpu_ip, g_fpu_op;
VOID_HIDDEN uint64_t g_fp_round_mask = ~0ull, g_fp_store_mask = ~0ull;   /* of 0x027F (fp_cw_masks) */
VOID_HIDDEN uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;
VOID_HIDDEN uint64_t g_mm[8];
VOID_HIDDEN xmm_t g_xmm[8];
VOID_HIDDEN uint32_t g_mxcsr = 0x1F80;
VOID_HIDDEN uint32_t g_fs_base, g_gs_base, g_es_base;
VOID_HIDDEN ptrdiff_t g_mem_base = (ptrdiff_t)VOID_GUEST_BASE;
VOID_HIDDEN uint32_t g_cur_func;
VOID_HIDDEN uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE];
VOID_HIDDEN uint32_t g_icall_trace_idx, g_icall_count;
VOID_HIDDEN int void_fpu_cmp = 1;
#ifndef RECOMP_X87_WINDOW
VOID_HIDDEN int64_t g_st_i64[8];
#endif
VOID_HIDDEN void (*recomp_yield_hook)(void);
#if defined(PK_SOLVER_PROBE)
#define VOID_ENTER_RING 8192
#else
#define VOID_ENTER_RING 1024
#endif
VOID_HIDDEN uint32_t g_enter_trace[VOID_ENTER_RING];
VOID_HIDDEN uint32_t g_enter_idx;

int void_verbose;

void void_regs_save(void_regs *r)
{
    r->eax = g_eax; r->ecx = g_ecx; r->edx = g_edx; r->ebx = g_ebx;
    r->esp = g_esp; r->ebp = g_ebp; r->esi = g_esi; r->edi = g_edi;
    r->fs = g_fs_base; r->cur = g_cur_func;
    r->flag_k = g_flag_k; r->flag_a = g_flag_a; r->flag_b = g_flag_b; r->flag_cf = g_flag_cf;
    memcpy(r->st, g_st, sizeof g_st);
    memcpy(r->st_i64, g_st_i64, sizeof g_st_i64);
#ifdef RECOMP_X87_WINDOW
    r->fp_sp = g_fp_sp;
#endif
    r->fp_top = g_fp_top; r->fpu_cmp = void_fpu_cmp; r->fpu_cw = g_fpu_cw;
    r->fpu_sw = g_fpu_sw; r->fpu_tw = g_fpu_tw; r->fpu_top_bias = g_fpu_top_bias;
    r->fpu_cs = g_fpu_cs; r->fpu_ds = g_fpu_ds; r->fpu_opcode = g_fpu_opcode;
    r->fpu_ip = g_fpu_ip; r->fpu_op = g_fpu_op;
    r->fp_round_mask = g_fp_round_mask; r->fp_store_mask = g_fp_store_mask;
    memcpy(r->mm, g_mm, sizeof g_mm);
    memcpy(r->xmm, g_xmm, sizeof g_xmm);
    r->mxcsr = g_mxcsr;
    r->eh_frames = g_eh_frames; r->eh_obj = g_eh_obj; r->eh_info = g_eh_info;
    r->backedges = g_backedges;
}

void void_regs_load(const void_regs *r)
{
    g_eax = r->eax; g_ecx = r->ecx; g_edx = r->edx; g_ebx = r->ebx;
    g_esp = r->esp; g_ebp = r->ebp; g_esi = r->esi; g_edi = r->edi;
    g_fs_base = r->fs; g_cur_func = r->cur;
    g_flag_k = r->flag_k; g_flag_a = r->flag_a; g_flag_b = r->flag_b; g_flag_cf = r->flag_cf;
#ifdef RECOMP_X87_WINDOW
    /* g_st is the eight slots at g_fp_sp. Restore the index first. */
    g_fp_sp = r->fp_sp;
#endif
    memcpy(g_st, r->st, sizeof g_st);
    memcpy(g_st_i64, r->st_i64, sizeof g_st_i64);
    g_fp_top = r->fp_top; void_fpu_cmp = r->fpu_cmp; g_fpu_cw = r->fpu_cw;
    g_fpu_sw = r->fpu_sw; g_fpu_tw = r->fpu_tw; g_fpu_top_bias = r->fpu_top_bias;
    g_fpu_cs = r->fpu_cs; g_fpu_ds = r->fpu_ds; g_fpu_opcode = r->fpu_opcode;
    g_fpu_ip = r->fpu_ip; g_fpu_op = r->fpu_op;
    g_fp_round_mask = r->fp_round_mask; g_fp_store_mask = r->fp_store_mask;
    memcpy(g_mm, r->mm, sizeof g_mm);
    memcpy(g_xmm, r->xmm, sizeof g_xmm);
    g_mxcsr = r->mxcsr;
    g_eh_frames = (recomp_ehframe_t *)r->eh_frames; g_eh_obj = r->eh_obj; g_eh_info = r->eh_info;
    g_backedges = r->backedges;
}

static void fpu_store_m80(uint32_t out, double value)
{
    uint64_t bits, mantissa = 0;
    memcpy(&bits, &value, sizeof bits);
    unsigned sign = bits >> 63;
    int exponent = 0;
    if (isnan(value)) {
        exponent = 0x7FFF;
        mantissa = UINT64_C(0xC000000000000000) | (bits & UINT64_C(0x000FFFFFFFFFFFFF));
    } else if (isinf(value)) {
        exponent = 0x7FFF;
        mantissa = UINT64_C(0x8000000000000000);
    } else if (value != 0.0) {
        int power;
        double fraction = frexp(fabs(value), &power);
        exponent = power - 1 + 16383;
        if (exponent > 0) mantissa = (uint64_t)ldexp(fraction, 64);
        else {
            mantissa = (uint64_t)ldexp(fabs(value), 16383);
            exponent = 0;
        }
    }
    MEM64(out) = mantissa;
    MEM16(out + 8) = (uint16_t)((sign << 15) | exponent);
}

static double fpu_load_m80(uint32_t address)
{
    uint64_t mantissa = MEM64(address);
    unsigned encoded = MEM16(address + 8), exponent = encoded & 0x7FFF;
    double value;
    if (!mantissa) value = 0.0;
    else if (exponent == 0x7FFF) {
        if (mantissa == UINT64_C(0x8000000000000000)) value = INFINITY;
        else return NAN;
    } else value = ldexp((double)mantissa, (int)exponent - 16383 - 63);
    return encoded & 0x8000 ? -value : value;
}

static uint16_t fpu_status_now(void)
{
    unsigned top = (8 - g_fp_top) & 7, condition;
    if (void_fpu_cmp >= 0x10000) condition = (unsigned)void_fpu_cmp & 0x4700;
    else if (void_fpu_cmp == 2) condition = 0x4500;
    else if (void_fpu_cmp < 0) condition = 0x0100;
    else if (void_fpu_cmp == 0) condition = 0x4000;
    else condition = 0;
    return (uint16_t)((g_fpu_sw & 0x807Fu) | (top << 11) | condition);
}

int void_fpu_save32(uint32_t address)
{
    if (!address || (uint64_t)address + 108 > UINT64_C(0x100000000) || !void_vm_writable(address, 108)) return 0;
    memset(GPTR(address), 0, 108);
    MEM16(address) = g_fpu_cw;
    MEM16(address + 4) = fpu_status_now();
    MEM16(address + 8) = 0;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned tag = i >= (unsigned)g_fp_top ? 3 : (isnan(g_st[i]) || isinf(g_st[i]) || g_st[i] == 0.0) ? 1 : 0;
        if (void_verbose) void_log("[fpu] save register=%u top=%d value=%g tag=%u", i, g_fp_top, g_st[i], tag);
        MEM16(address + 8) |= (uint16_t)(tag << (2 * i));
    }
    MEM32(address + 12) = g_fpu_ip;
    MEM16(address + 16) = g_fpu_cs;
    MEM16(address + 18) = g_fpu_opcode;
    MEM32(address + 20) = g_fpu_op;
    MEM16(address + 24) = g_fpu_ds;
    for (unsigned i = 0; i < 8; ++i) fpu_store_m80(address + 28 + i * 10, g_st[i]);
    g_fpu_cw = 0x037F;
    fp_cw_masks(g_fpu_cw);
    g_fp_top = 0;
    g_fpu_sw = 0;
    g_fpu_tw = 0xFFFF;
    g_fpu_ip = g_fpu_op = 0;
    g_fpu_cs = g_fpu_ds = g_fpu_opcode = 0;
    void_fpu_cmp = 1;
    return 1;
}

int void_fpu_restore32(uint32_t address)
{
    if (!address || (uint64_t)address + 108 > UINT64_C(0x100000000) || !void_vm_readable(address, 108)) return 0;
    g_fpu_cw = MEM16(address);
    fp_cw_masks(g_fpu_cw);
    g_fpu_sw = MEM16(address + 4);
    g_fpu_tw = MEM16(address + 8);
    g_fpu_ip = MEM32(address + 12);
    g_fpu_cs = MEM16(address + 16);
    g_fpu_opcode = MEM16(address + 18);
    g_fpu_op = MEM32(address + 20);
    g_fpu_ds = MEM16(address + 24);
    unsigned top = (g_fpu_sw >> 11) & 7;
    g_fp_top = (8 - top) & 7;
    if (!g_fp_top && g_fpu_tw != 0xFFFF) g_fp_top = 8;
#ifdef RECOMP_X87_WINDOW
    g_fp_sp = RECOMP_X87_SLOTS / 2;
#endif
    memset(g_st, 0, sizeof g_st);
    memset(g_st_i64, 0, sizeof g_st_i64);
    for (unsigned i = 0; i < 8; ++i) {
        double value = fpu_load_m80(address + 28 + i * 10);
        g_st[i] = value;
        if (isfinite(value) && trunc(value) == value && value >= -9223372036854775808.0 && value < 9223372036854775808.0)
            g_st_i64[i] = (int64_t)value;
    }
    unsigned condition = g_fpu_sw & 0x4700;
    void_fpu_cmp = (condition & 0x0400) && !(condition & 0x4500) ? 1 :
        condition == 0x4500 ? 2 : condition == 0x4000 ? 0 : condition == 0x0100 ? -1 : 1;
    return 1;
}

/* FNSTENV stores the 28-byte environment and then masks exceptions. It does
 * not write the register file and it does not empty the stack. FLDENV loads
 * that environment. A changed TOP rotates which physical register is ST(0);
 * the logical slots follow that rotation so the guest sees the same window. */
static void fpu_write_tags(uint32_t address)
{
    MEM16(address + 8) = 0;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned tag = i >= (unsigned)g_fp_top ? 3 : (isnan(g_st[i]) || isinf(g_st[i]) || g_st[i] == 0.0) ? 1 : 0;
        MEM16(address + 8) |= (uint16_t)(tag << (2 * i));
    }
}

static void fpu_apply_status(uint16_t status)
{
    unsigned condition = status & 0x4700;
    void_fpu_cmp = (condition & 0x0400) && !(condition & 0x4500) ? 1 :
        condition == 0x4500 ? 2 : condition == 0x4000 ? 0 : condition == 0x0100 ? -1 : 1;
}

int void_fpu_stenv32(uint32_t address)
{
    if (!address || (uint64_t)address + 28 > UINT64_C(0x100000000) || !void_vm_writable(address, 28)) return 0;
    memset(GPTR(address), 0, 28);
    MEM16(address) = g_fpu_cw;
    MEM16(address + 4) = fpu_status_now();
    fpu_write_tags(address);
    MEM32(address + 12) = g_fpu_ip;
    MEM16(address + 16) = g_fpu_cs;
    MEM16(address + 18) = g_fpu_opcode;
    MEM32(address + 20) = g_fpu_op;
    MEM16(address + 24) = g_fpu_ds;
    g_fpu_cw = (uint16_t)(g_fpu_cw | 0x3Fu);
    fp_cw_masks(g_fpu_cw);
    return 1;
}

int void_fpu_ldenv32(uint32_t address)
{
    double old_value[8];
    int64_t old_bits[8];
    int old_top, new_top, rot, i;
    if (!address || (uint64_t)address + 28 > UINT64_C(0x100000000) || !void_vm_readable(address, 28)) return 0;
    old_top = (8 - g_fp_top) & 7;
    g_fpu_cw = MEM16(address);
    fp_cw_masks(g_fpu_cw);
    g_fpu_sw = MEM16(address + 4);
    g_fpu_tw = MEM16(address + 8);
    g_fpu_ip = MEM32(address + 12);
    g_fpu_cs = MEM16(address + 16);
    g_fpu_opcode = MEM16(address + 18);
    g_fpu_op = MEM32(address + 20);
    g_fpu_ds = MEM16(address + 24);
    new_top = (g_fpu_sw >> 11) & 7;
    rot = (new_top - old_top) & 7;
    if (rot) {
        for (i = 0; i < 8; ++i) {
            old_value[i] = g_st[i];
            old_bits[i] = g_st_i64[i];
        }
        for (i = 0; i < 8; ++i) {
            g_st[i] = old_value[(i + rot) & 7];
            g_st_i64[i] = old_bits[(i + rot) & 7];
        }
    }
    g_fp_top = (8 - new_top) & 7;
    if (!g_fp_top && g_fpu_tw != 0xFFFF) g_fp_top = 8;
    fpu_apply_status(g_fpu_sw);
    return 1;
}

/* --------------------------------------------------------------- logging */
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *log_file;
enum { LOG_LIMIT = 16 * 1024 * 1024, LOG_STARTUP = 64 * 1024 };
static char log_path[1024], log_startup[LOG_STARTUP];
static size_t log_bytes, log_startup_bytes;

static void log_rotate(void)
{
    char tail[sizeof log_path + 8];
    snprintf(tail, sizeof tail, "%s.tail", log_path);
    fclose(log_file);
    log_file = NULL;
    /* Keep the prior chunk if reopening fails; stderr/logcat remain available. */
    if (rename(log_path, tail) != 0) return;
    log_file = fopen(log_path, "w");
    if (!log_file) return;
    setvbuf(log_file, NULL, _IOLBF, 0);
    fwrite(log_startup, 1, log_startup_bytes, log_file);
    const char marker[] = "[log] earlier session lines rotated to .log.tail\n";
    fwrite(marker, 1, sizeof marker - 1, log_file);
    log_bytes = log_startup_bytes + sizeof marker - 1;
}

void void_log_open(const char *path)
{
    pthread_mutex_lock(&log_lock);
    if (log_file) fclose(log_file);
    log_bytes = log_startup_bytes = 0;
    log_path[0] = 0;
    log_file = NULL;
    if (path && strlen(path) < sizeof log_path) {
        strcpy(log_path, path);
        log_file = fopen(path, "w");
    }
    if (log_file) setvbuf(log_file, NULL, _IOLBF, 0);
    pthread_mutex_unlock(&log_lock);
#ifdef __ANDROID__
    char model[PROP_VALUE_MAX] = {0}, release[PROP_VALUE_MAX] = {0}, sdk[PROP_VALUE_MAX] = {0}, soc[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.build.version.release", release);
    __system_property_get("ro.build.version.sdk", sdk);
    __system_property_get("ro.soc.model", soc);
    const char *version = getenv("PORT_VERSION_NAME"), *code = getenv("PORT_VERSION_CODE");
    void_log("[platform] model=%s android=%s api=%s soc=%s abi=arm64-v8a page=%ld version=%s code=%s",
        model, release, sdk, soc, sysconf(_SC_PAGESIZE), version ? version : "unknown", code ? code : "unknown");
#endif
}

static void log_va(const char *fmt, va_list ap)
{
    char line[2048];
    vsnprintf(line, sizeof line, fmt, ap);
    pthread_mutex_lock(&log_lock);
    fprintf(stderr, "%s\n", line);
    size_t bytes = strlen(line);
    if (log_file && log_bytes + bytes + 1 > LOG_LIMIT) log_rotate();
    if (log_file) {
        fprintf(log_file, "%s\n", line);
        log_bytes += bytes + 1;
        if (log_startup_bytes + bytes + 1 <= sizeof log_startup) {
            memcpy(log_startup + log_startup_bytes, line, bytes);
            log_startup_bytes += bytes;
            log_startup[log_startup_bytes++] = '\n';
        }
    }
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "painkiller", line);
#endif
    pthread_mutex_unlock(&log_lock);
}

void void_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_va(fmt, ap);
    va_end(ap);
}

void void_log_flush(void)
{
    pthread_mutex_lock(&log_lock);
    fflush(stderr);
    if (log_file) fflush(log_file);
    pthread_mutex_unlock(&log_lock);
}

/* ------------------------------------------------------------- dispatch */
typedef struct { uint32_t va; void_fn fn; } slot_t;
static slot_t *table;
static uint32_t table_mask, table_used;
static uint32_t image_lo[64], image_hi[64];
static int image_count;

static inline uint32_t hash_va(uint32_t va) { return (va * 0x9E3779B1u) >> 7; }

static void table_grow(void)
{
    uint32_t capacity = table ? (table_mask + 1) * 2 : 1u << 18;
    slot_t *old = table;
    uint32_t old_capacity = table ? table_mask + 1 : 0;
    table = (slot_t *)calloc(capacity, sizeof *table);
    if (!table) void_fatal("dispatch table allocation failed");
    table_mask = capacity - 1;
    table_used = 0;
    for (uint32_t i = 0; i < old_capacity; ++i)
        if (old[i].va) void_dispatch_add(old[i].va, old[i].fn);
    free(old);
}

/* A direct-mapped cache in front of the table for void_resolve. Indirect
 * calls (C++ virtual calls above all) hit the same few thousand targets over
 * and over, and the table (megabytes) misses the data cache on nearly every
 * probe. Only the thread holding the machine resolves, so plain stores do. */
#define RESOLVE_CACHE_BITS 12
/* Shared with the generated code's inlined probe (recomp_types.h, void_resolve_inline). */
_Static_assert(RESOLVE_CACHE_BITS == RECOMP_RESOLVE_CACHE_BITS, "resolve cache size");
VOID_HIDDEN struct void_resolve_entry void_resolve_cache[1u << RESOLVE_CACHE_BITS];
#define resolve_cache void_resolve_cache
static inline uint32_t resolve_slot(uint32_t va) { return (va * 0x9E3779B1u) >> (32 - RESOLVE_CACHE_BITS); }

void void_dispatch_add(uint32_t va, void_fn fn)
{
    if (!va) void_fatal("dispatch: VA 0 cannot be registered");
    resolve_cache[resolve_slot(va)].va = 0;   /* a re-registered VA must not keep its old target */
    if (!table || (table_used + 1) * 2 > table_mask + 1) table_grow();
    for (uint32_t i = hash_va(va) & table_mask;; i = (i + 1) & table_mask) {
        if (table[i].va == va) { table[i].fn = fn; return; }
        if (!table[i].va) { table[i].va = va; table[i].fn = fn; ++table_used; return; }
    }
}

void_fn void_dispatch_find(uint32_t va)
{
    if (!va || !table) return NULL;
    for (uint32_t i = hash_va(va) & table_mask;; i = (i + 1) & table_mask) {
        if (table[i].va == va) return table[i].fn;
        if (!table[i].va) return NULL;
    }
}

void void_dispatch_image(uint32_t lo, uint32_t hi)
{
    if (image_count < 64) { image_lo[image_count] = lo; image_hi[image_count] = hi; ++image_count; }
}

static int in_image(uint32_t va)
{
    for (int i = 0; i < image_count; ++i) if (va >= image_lo[i] && va < image_hi[i]) return 1;
    return 0;
}

#include "pk_menu_safety.h"
#include "pk_script_recovery.h"

void void_dispatch_init(void)
{
    for (uint32_t i = 0; i < recomp_dispatch_count; ++i) {
        if (i && recomp_dispatch_table[i].address <= recomp_dispatch_table[i - 1].address)
            void_fatal("dispatch table not strictly sorted at %u", i);
        void_dispatch_add(recomp_dispatch_table[i].address, recomp_dispatch_table[i].func);
    }
    pk_menu_safety_install();
    extern const unsigned pk_script_recovery_abi;
    void_log("[script] protected engine calls ABI %u", pk_script_recovery_abi);
    void_log("[void] dispatch: %u lifted entries", recomp_dispatch_count);
}

/* Synthetic VAs. Each thunk owns 16 bytes of a reserved, inaccessible range,
 * so a stray data access through one faults instead of reading garbage. */
#define MAX_THUNKS ((GUEST_THUNK_LIMIT - GUEST_THUNK_BASE) / 16u)
static const char **thunk_names;
static uint32_t thunk_count;

uint32_t void_thunk(void_fn fn, const char *name)
{
    if (!thunk_names) thunk_names = (const char **)calloc(MAX_THUNKS, sizeof *thunk_names);
    if (thunk_count >= MAX_THUNKS) void_fatal("thunk space exhausted");
    uint32_t va = GUEST_THUNK_BASE + 16u * thunk_count;
    thunk_names[thunk_count++] = name;
    void_dispatch_add(va, fn);
    return va;
}

const char *void_thunk_name(uint32_t va)
{
    if (va < GUEST_THUNK_BASE || va >= GUEST_THUNK_BASE + 16u * thunk_count || (va & 15u)) return NULL;
    return thunk_names[(va - GUEST_THUNK_BASE) / 16u];
}

/* x86 recomp_lookup*: the host code ported from Windows asks by kind. */
recomp_func_t recomp_lookup(uint32_t va)
{
    return in_image(va) ? (recomp_func_t)void_dispatch_find(va) : NULL;
}

recomp_func_t recomp_lookup_import(uint32_t va)
{
    return void_thunk_name(va) ? (recomp_func_t)void_dispatch_find(va) : NULL;
}

recomp_func_t recomp_lookup_manual(uint32_t va)
{
    (void)va;
    return NULL;
}

/* VOID_COUNT_THUNKS=1: count guest calls into each host thunk (Win32 and COM
 * methods all go through void_resolve) and log the busiest per frame. */
VOID_HIDDEN int void_resolve_count_thunks = -1;
#define count_thunks void_resolve_count_thunks
static uint32_t *thunk_calls;

void void_thunk_stats(uint32_t frames)
{
    if (count_thunks <= 0 || !thunk_calls || !frames) return;
    for (int rank = 0; rank < 12; ++rank) {
        uint32_t best = 0, best_i = 0;
        for (uint32_t i = 0; i < thunk_count; ++i) if (thunk_calls[i] > best) { best = thunk_calls[i]; best_i = i; }
        if (!best) break;
        void_log("[thunks] %8.1f/frame %s", (double)best / frames, thunk_names[best_i]);
        thunk_calls[best_i] = 0;
    }
    memset(thunk_calls, 0, thunk_count * sizeof *thunk_calls);
}

/* VOID_TRACE_CALLS=va[,va...] (hex, up to 8): indirect calls to these guest
 * functions log the object (ECX), the calling function and the EAX returned,
 * whenever the result for that object changes. Only the machine holder runs
 * guest code, so the bookkeeping needs no lock. */
#define TRACE_MAX 8
#define TRACE_OBJECTS 32
static int trace_n = -1;
static uint32_t trace_va[TRACE_MAX];
static void_fn trace_real[TRACE_MAX];
static struct { uint32_t ecx, eax, calls; } trace_obj[TRACE_MAX][TRACE_OBJECTS];

static void trace_call(int k)
{
    uint32_t ecx = g_ecx, caller = g_cur_func;
    if (void_verbose) void_log("[trace] enter %08X(ecx=%08X) from %08X", trace_va[k], ecx, caller);
    trace_real[k]();
    uint32_t eax = g_eax;
    int i = 0;
    while (i < TRACE_OBJECTS - 1 && trace_obj[k][i].ecx && trace_obj[k][i].ecx != ecx) ++i;
    if (trace_obj[k][i].ecx != ecx || trace_obj[k][i].eax != eax || !trace_obj[k][i].calls) {
        char peek[80] = "";
        if (eax >= 0x10000u && void_vm_readable(eax, 32)) {
            /* What the result points at: printable bytes, '.' for the rest (UTF-16 shows as "n.a.m.e."). */
            size_t n = (size_t)snprintf(peek, sizeof peek, " [");
            for (uint32_t b = 0; b < 32 && n < sizeof peek - 2; ++b) {
                uint8_t c = MEM8(eax + b);
                peek[n++] = (char)(c >= 32 && c < 127 ? c : '.');
            }
            peek[n++] = ']';
            peek[n] = 0;
        }
        void_log("[trace] %08X(ecx=%08X) from %08X -> %08X after %u calls%s", trace_va[k], ecx, caller, eax,
            trace_obj[k][i].calls, peek);
        trace_obj[k][i].ecx = ecx;
        trace_obj[k][i].eax = eax;
        trace_obj[k][i].calls = 0;
    }
    ++trace_obj[k][i].calls;
}

#define TRACE_TRAMPOLINE(k) static void trace_trampoline##k(void) { trace_call(k); }
TRACE_TRAMPOLINE(0) TRACE_TRAMPOLINE(1) TRACE_TRAMPOLINE(2) TRACE_TRAMPOLINE(3)
TRACE_TRAMPOLINE(4) TRACE_TRAMPOLINE(5) TRACE_TRAMPOLINE(6) TRACE_TRAMPOLINE(7)
static const void_fn trace_trampolines[TRACE_MAX] = {
    trace_trampoline0, trace_trampoline1, trace_trampoline2, trace_trampoline3,
    trace_trampoline4, trace_trampoline5, trace_trampoline6, trace_trampoline7,
};

static void_fn trace_wrap(uint32_t va, void_fn fn)
{
    if (trace_n < 0) {
        trace_n = 0;
        const char *env = getenv("VOID_TRACE_CALLS");
        for (char *end; env && *env && trace_n < TRACE_MAX; env = *end ? end + 1 : end) {
            uint32_t v = (uint32_t)strtoul(env, &end, 16);
            if (end == env) break;
            trace_va[trace_n++] = v;
        }
        void_log("[trace] configured %d targets", trace_n);
    }
    for (int k = 0; k < trace_n; ++k) {
        if (trace_va[k] != va) continue;
        trace_real[k] = fn;
        return trace_trampolines[k];
    }
    return fn;
}

/* Stand-in for a one-argument stdcall whose target VA was 0. The indirect
 * call pushes RECOMP_RETADDR before entering, on top of the `this` the guest
 * already pushed. */
static void com_null_slot_ok(void)
{
    g_eax = 0;
    g_esp += 8;
}

static __attribute__((noinline)) recomp_func_t resolve_slow(uint32_t va)
{
    void_module_prepare_call(va);
    if (__builtin_expect(count_thunks != 0, 0)) {
        if (count_thunks < 0) {
            const char *env = getenv("VOID_COUNT_THUNKS");
            count_thunks = env && *env == '1';
            if (count_thunks) thunk_calls = (uint32_t *)calloc(MAX_THUNKS, sizeof *thunk_calls);
        }
        if (count_thunks && va >= GUEST_THUNK_BASE && va < GUEST_THUNK_BASE + 16u * thunk_count)
            ++thunk_calls[(va - GUEST_THUNK_BASE) >> 4];
    }
    uint32_t slot = resolve_slot(va);
    if (__builtin_expect(resolve_cache[slot].va == va && va, 1)) return (recomp_func_t)resolve_cache[slot].fn;
    void_fn fn = void_dispatch_find(va);
    if (__builtin_expect(fn != NULL, 1)) {
        if (__builtin_expect(trace_n != 0, 0)) fn = trace_wrap(va, fn);
        resolve_cache[slot].fn = fn;
        resolve_cache[slot].va = va;
        return (recomp_func_t)fn;
    }
    if (va == RECOMP_RETADDR) void_lift_trap(va, "return-address marker used as a call target");
    if (va < 0x10000u) {
        /* RECOMP_ICALL pushes the dummy return address after this returns.
         * PreLoad's only stack argument is `this`, already pushed, so the
         * stand-in pops those two words and reports S_OK. */
        int count = -1;
        const char *name = void_com_class_name(g_eax, &count);
        uint32_t storage = 0, nvec = 0;
        if (void_vm_readable(g_ebp + 0x754, 8)) {
            storage = MEM32(g_ebp + 0x754);
            nvec = MEM32(g_ebp + 0x758);
        }
        if (name && count >= 0 && count < 10 && void_com_unbind_nonresource(g_eax, storage, g_esi)) {
            void_log("[d3d9] texture slot %u held %s guest %08X (%d methods, vec %u); dropped without Release",
                g_esi, name, g_eax, count, nvec);
            return com_null_slot_ok;
        }
        if (name)
            void_log("[d3d9] null call guest %08X class %s methods %d storage %08X count %u esi %08X",
                g_eax, name, count, storage, nvec, g_esi);
        void_lift_trap(va, "null or low guest control-flow target");
    }
    if (in_image(va)) void_lift_trap(va, "unresolved guest control-flow target (not lifted)");
    void_lift_trap(va, "control-flow target outside every lifted image and thunk");
    return NULL;
}

/* Keep the common cache hit free of the diagnostic/miss path's saved registers. */
recomp_func_t void_resolve(uint32_t va)
{
    if (__builtin_expect(count_thunks == 0, 1)) {
        uint32_t slot = resolve_slot(va);
        if (__builtin_expect(va && resolve_cache[slot].va == va, 1))
            return (recomp_func_t)resolve_cache[slot].fn;
    }
    return resolve_slow(va);
}

/* ---------------------------------------------------------------- traps */
static atomic_int dumping;

void void_dump_state(const char *why)
{
    void_log("[void] ===== state dump: %s =====", why ? why : "");
    void_log("[void] cur=%08X EAX=%08X ECX=%08X EDX=%08X EBX=%08X ESP=%08X EBP=%08X ESI=%08X EDI=%08X FS=%08X",
        g_cur_func, g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_fs_base);
    void_log("[void] x87 top=%d cw=%04X st0=%g st1=%g flags k=%u a=%08X b=%08X cf=%u",
        g_fp_top, g_fpu_cw, g_st[0], g_st[1], g_flag_k, g_flag_a, g_flag_b, g_flag_cf);
    if (void_vm_readable(g_esp, 64)) {
        void_log("[void] stack %08X: %08X %08X %08X %08X %08X %08X %08X %08X", g_esp,
            MEM32(g_esp), MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12),
            MEM32(g_esp + 16), MEM32(g_esp + 20), MEM32(g_esp + 24), MEM32(g_esp + 28));
    }
    char line[1024];
    size_t used = 0;
    uint32_t end = g_enter_idx, count = end < 48 ? end : 48;
    used += (size_t)snprintf(line + used, sizeof line - used, "[void] last entries:");
    for (uint32_t i = end - count; i != end; ++i) {
        used += (size_t)snprintf(line + used, sizeof line - used, " %08X", g_enter_trace[i & (VOID_ENTER_RING - 1)]);
        if (used > sizeof line - 16) { void_log("%s", line); used = 0; line[0] = 0; }
    }
    if (used) void_log("%s", line);
    end = g_icall_trace_idx; count = end < 24 ? end : 24;
    used = 0;
    used += (size_t)snprintf(line + used, sizeof line - used, "[void] last icalls (from->to):");
    for (uint32_t i = end - count; i != end; ++i) {
        uint32_t k = i & (ICALL_TRACE_SIZE - 1);
        const char *name = void_thunk_name(g_icall_trace[k]);
        used += (size_t)snprintf(line + used, sizeof line - used, " %08X->%08X%s%s",
            g_icall_from[k], g_icall_trace[k], name ? ":" : "", name ? name : "");
        if (used > sizeof line - 80) { void_log("%s", line); used = 0; line[0] = 0; }
    }
    if (used) void_log("%s", line);
    void_log_flush();
}

static void log_code_address(const char *what, uintptr_t pc);

/* The lifted callers of a host trap: generated functions keep frame records. */
static void log_caller_backtrace(void)
{
#if defined(__aarch64__)
    uintptr_t fp = (uintptr_t)__builtin_frame_address(0), low = fp;
    for (int depth = 0; depth < 48 && fp >= low && fp - low < (96u << 20) && !(fp & 15); ++depth) {
        const uintptr_t *record = (const uintptr_t *)fp;
        uintptr_t next = record[0], ret = record[1];
        log_code_address("caller", ret);
        if (next <= fp) break;
        fp = next;
    }
#endif
}

_Noreturn void void_fatal(const char *fmt, ...)
{
    va_list ap;
    char message[1024];
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    void_log("[void] FATAL: %s", message);
    if (!atomic_exchange(&dumping, 1)) {
        log_caller_backtrace();
        void_dump_state(message);
    }
    void_log_flush();
    _exit(70);
}

void void_lift_trap(uint32_t address, const char *instruction)
{
    extern void void_process_exit(uint32_t, int);
    if (address == 0x00668683u) void_process_exit(65, 0);
    const char *name = void_thunk_name(address);
    void_fatal("guest trap at %08X%s%s: %s (caller %08X)", address, name ? " " : "", name ? name : "",
        instruction, g_cur_func);
}

/* Validation builds (build_android.py --protocol-check) report each call site
 * whose callee changed a register its summary keeps, and each x87-rewritten
 * body that left the global stack window at the wrong depth; once each. */
static int seen_once(uint32_t key)
{
    static uint32_t seen[4096];
    static unsigned count;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    int fresh = 1;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < count; ++i)
        if (seen[i] == key) { fresh = 0; break; }
    if (fresh && count < sizeof seen / sizeof seen[0]) seen[count++] = key;
    pthread_mutex_unlock(&lock);
    return fresh;
}

void recomp_protocol_violation(uint32_t site, uint32_t target, uint32_t regs)
{
    if (seen_once(site ^ (regs << 24)))
        void_log("[protocol] site %08X target %08X regs %02X", site, target, regs);
}

void recomp_x87_violation(uint32_t va, int found, int expected)
{
    if (seen_once(va ^ 0x80000000u))
        void_log("[x87] %08X net %d expected %d", va, found, expected);
}

/* A host code address as module+offset (llvm-symbolizer resolves it against
 * the unstripped libut3.so); production builds keep no guest call trace. */
static void log_code_address(const char *what, uintptr_t pc)
{
    Dl_info info;
    if (pc && dladdr((void *)pc, &info) && info.dli_fbase) {
        const char *slash = info.dli_fname ? strrchr(info.dli_fname, '/') : NULL;
        const char *module = slash ? slash + 1 : info.dli_fname ? info.dli_fname : "?";
        void_log("[void] %s %p = %s+0x%lx%s%s", what, (void *)pc, module,
                 (unsigned long)(pc - (uintptr_t)info.dli_fbase), info.dli_sname ? " " : "",
                 info.dli_sname ? info.dli_sname : "");
    } else {
        void_log("[void] %s %p", what, (void *)pc);
    }
}

static void log_host_backtrace(const void *context)
{
#if defined(__aarch64__)
    const ucontext_t *uc = (const ucontext_t *)context;
    if (!uc) return;
    uintptr_t sp = (uintptr_t)uc->uc_mcontext.sp, fp = (uintptr_t)uc->uc_mcontext.regs[29];
    log_code_address("pc", (uintptr_t)uc->uc_mcontext.pc);
    log_code_address("lr", (uintptr_t)uc->uc_mcontext.regs[30]);
    /* Frame records live on the faulting thread's stack, above its SP. */
    for (int depth = 0; depth < 48 && fp >= sp && fp - sp < (96u << 20) && !(fp & 15); ++depth) {
        const uintptr_t *record = (const uintptr_t *)fp;
        uintptr_t next = record[0], ret = record[1];
        log_code_address("frame", ret);
        if (next <= fp) break;
        fp = next;
    }
#else
    (void)context;
#endif
}

/* android_get_abort_message arrived after the API 26 libc this binary links. */
typedef const char *(*abort_message_fn)(void);
static abort_message_fn abort_message_get;

/* The shared launcher's crash journal (launcher/native/replacements/crash_marker.h, PORT_CRASH_JOURNAL
 * from Launch.attach): the signal and the PID, written first and async-signal-safe, so that the next
 * start of the launcher names a native crash also on Android 8-10, where the OS keeps no exit reason.
 * The first presented frame is marked too (pkr_present.c), which separates a crash in the game from
 * one during start. */
#include "../launcher/native/replacements/crash_marker.h"
static int crash_marker_fd = -1;

void void_crash_marker_present(void)
{
    static atomic_int marked;
    if (crash_marker_fd >= 0 && !atomic_exchange(&marked, 1)) port_crash_marker_present(crash_marker_fd);
}

static void on_signal(int signo, siginfo_t *info, void *context)
{
    port_crash_marker_signal(crash_marker_fd, signo);
    uintptr_t fault = (uintptr_t)info->si_addr;
    char where[96] = "";
    if (fault >= VOID_GUEST_BASE && fault < VOID_GUEST_BASE + VOID_GUEST_SPAN)
        snprintf(where, sizeof where, " (guest VA %08X)", (uint32_t)(fault - VOID_GUEST_BASE));
    void_log("[void] host signal %d code %d at %p%s", signo, info->si_code, info->si_addr, where);
    if (!atomic_exchange(&dumping, 1)) {
        if (signo == SIGABRT && abort_message_get) {
            const char *abort_message = abort_message_get();
            if (abort_message && abort_message[0]) void_log("[void] abort message: %s", abort_message);
        }
        log_host_backtrace(context);
        void_dump_state("host signal");
    }
    void_log_flush();
    signal(signo, SIG_DFL);
    raise(signo);
}

void void_watchdog_start(void);

void void_install_fault_handlers(void)
{
    static char alt[256 * 1024];
    stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt, .ss_flags = 0 };
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    if (crash_marker_fd < 0) crash_marker_fd = port_crash_marker_open();
    abort_message_get = (abort_message_fn)dlsym(RTLD_DEFAULT, "android_get_abort_message");
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    int signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof signals / sizeof signals[0]; ++i) sigaction(signals[i], &sa, NULL);
    void_watchdog_start();
}

/* ------------------------------------------------------------ hang watchdog
 * Development, off unless debug.pk.watchdog=<seconds> is set at start. When the thread that
 * presents frames (pkr_record_present -> void_watchdog_beat) has not presented for that many
 * seconds, a watchdog thread interrupts it with a real-time signal up to five times, one
 * second apart. The handler only copies PC, LR, the frame-record chain (bounded by the
 * thread's own stack, so a bad FP cannot fault) and the guest ESP into static storage, which
 * is async-signal-safe; the watchdog thread logs them (module+offset: tools/pk_hotva.py maps a
 * libpainkiller.so offset of the -lines twin to the guest instruction) and the words on the
 * guest stack above ESP that look like return addresses into the game's code. Written for
 * the Shadowland combat hang (round 4): the game thread stops, audio goes on. */
#define WATCHDOG_FRAMES 64
static atomic_uint watchdog_beats;
static atomic_int watchdog_registered;
static pthread_t watchdog_target;
static uintptr_t watchdog_stack_lo, watchdog_stack_hi;
static uintptr_t watchdog_pcs[WATCHDOG_FRAMES];
static int watchdog_count;
static uint32_t watchdog_esp, watchdog_cur;
static atomic_int watchdog_answered;
static int watchdog_seconds;

void void_watchdog_beat(void)
{
    if (!watchdog_seconds) return;
    if (!atomic_load_explicit(&watchdog_registered, memory_order_acquire)) {
        pthread_attr_t attr;
        void *base = NULL;
        size_t size = 0;
        if (pthread_getattr_np(pthread_self(), &attr) == 0) {
            pthread_attr_getstack(&attr, &base, &size);
            pthread_attr_destroy(&attr);
        }
        watchdog_stack_lo = (uintptr_t)base;
        watchdog_stack_hi = (uintptr_t)base + size;
        watchdog_target = pthread_self();
        atomic_store_explicit(&watchdog_registered, 1, memory_order_release);
    }
    atomic_fetch_add_explicit(&watchdog_beats, 1, memory_order_relaxed);
}

static void on_watchdog_signal(int signo, siginfo_t *info, void *context)
{
    (void)signo; (void)info;
    int n = 0;
#if defined(__aarch64__)
    const ucontext_t *uc = (const ucontext_t *)context;
    uintptr_t sp = (uintptr_t)uc->uc_mcontext.sp, fp = (uintptr_t)uc->uc_mcontext.regs[29];
    watchdog_pcs[n++] = (uintptr_t)uc->uc_mcontext.pc;
    watchdog_pcs[n++] = (uintptr_t)uc->uc_mcontext.regs[30];
    uintptr_t lo = sp > watchdog_stack_lo ? sp : watchdog_stack_lo;
    while (n < WATCHDOG_FRAMES && fp >= lo && fp + 16 <= watchdog_stack_hi && !(fp & 15)) {
        const uintptr_t *record = (const uintptr_t *)fp;
        watchdog_pcs[n++] = record[1];
        if (record[0] <= fp) break;
        fp = record[0];
    }
#else
    (void)context;
#endif
    watchdog_count = n;
    watchdog_esp = g_esp;
    watchdog_cur = g_cur_func;
    atomic_store_explicit(&watchdog_answered, 1, memory_order_release);
}

static void watchdog_dump(unsigned still, unsigned sample)
{
    void_log("[watchdog] no frame for %u s (beats %u), sample %u: guest esp %08X cur %08X, %d host frames",
             still, atomic_load(&watchdog_beats), sample, watchdog_esp, watchdog_cur, watchdog_count);
    for (int i = 0; i < watchdog_count; ++i)
        log_code_address(i == 0 ? "wd pc" : i == 1 ? "wd lr" : "wd frame", watchdog_pcs[i]);
    /* Guest stack: words that fall into Painkiller.exe or Engine.dll code, with their slot. */
    char line[200];
    int used = 0, found = 0;
    uint32_t esp = watchdog_esp;
    for (uint32_t off = 0; esp && off < 0x2000u && found < 48; off += 4) {
        uint32_t slot = esp + off;
        if (!void_vm_readable(slot, 4)) break;
        uint32_t v = MEM32(slot);
        if (!((v >= 0x00401000u && v < 0x00800000u) || (v >= 0x10001000u && v < 0x102A0000u))) continue;
        used += snprintf(line + used, sizeof line - (size_t)used, " +%X:%08X", off, v);
        if (++found % 8 == 0) { void_log("[watchdog] guest stack%s", line); used = 0; }
    }
    if (used) void_log("[watchdog] guest stack%s", line);
}

static void *watchdog_main(void *arg)
{
    (void)arg;
    unsigned last = 0, still = 0, samples = 0;
    for (;;) {
        sleep(1);
        if (!atomic_load_explicit(&watchdog_registered, memory_order_acquire)) continue;
        unsigned beats = atomic_load_explicit(&watchdog_beats, memory_order_relaxed);
        if (beats != last) {
            if (samples) void_log("[watchdog] frames again after %u s", still);
            last = beats; still = samples = 0;
            continue;
        }
        if (++still < (unsigned)watchdog_seconds || samples >= 5) continue;
        atomic_store_explicit(&watchdog_answered, 0, memory_order_relaxed);
        if (pthread_kill(watchdog_target, SIGRTMIN + 7)) { samples = 5; continue; }
        for (int i = 0; i < 200 && !atomic_load_explicit(&watchdog_answered, memory_order_acquire); ++i) usleep(1000);
        ++samples;
        if (!atomic_load_explicit(&watchdog_answered, memory_order_acquire)) {
            void_log("[watchdog] no frame for %u s, sample %u: the thread did not answer the signal", still, samples);
            continue;
        }
        watchdog_dump(still, samples);
        void_log_flush();
    }
    return NULL;
}

void void_watchdog_start(void)
{
    char v[PROP_VALUE_MAX] = "";
    if (__system_property_get("debug.pk.watchdog", v) <= 0 || atoi(v) <= 0) return;
    watchdog_seconds = atoi(v);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_watchdog_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGRTMIN + 7, &sa, NULL);
    pthread_t thread;
    if (pthread_create(&thread, NULL, watchdog_main, NULL) == 0) pthread_detach(thread);
    void_log("[watchdog] on: dump the presenting thread after %d s without a frame", watchdog_seconds);
}

/* ---------------------------------------------------------------- CPUID */
/* Captured on the Windows PC the x86 build was validated on (Ryzen 7 5700X),
 * so the guest picks the same MMX/SSE/SSE2 library paths it ran there. */
static const uint32_t cpuid_table[][5] = {
    {0x00000000u, 0x00000010u, 0x68747541u, 0x444D4163u, 0x69746E65u},
    {0x00000001u, 0x00A20F12u, 0x08100800u, 0x7EF8320Bu, 0x178BFBFFu},
    {0x00000007u, 0x00000000u, 0x219C97A9u, 0x0040068Cu, 0x00000010u},
    {0x80000000u, 0x80000023u, 0x68747541u, 0x444D4163u, 0x69746E65u},
    {0x80000001u, 0x00A20F12u, 0x20000000u, 0x75C237FFu, 0x2FC3FBFFu},
    {0x80000002u, 0x20444D41u, 0x657A7952u, 0x2037206Eu, 0x30303735u},
    {0x80000003u, 0x2D382058u, 0x65726F43u, 0x6F725020u, 0x73736563u},
    {0x80000004u, 0x2020726Fu, 0x20202020u, 0x20202020u, 0x00202020u},
    {0x80000005u, 0xFF40FF40u, 0xFF40FF40u, 0x20080140u, 0x20080140u},
    {0x80000006u, 0x48002200u, 0x68004200u, 0x02006140u, 0x01009140u},
};

extern uint32_t void_guest_cpu_count(void);
extern uint32_t void_guest_cpu_id(void);
void void_cpuid(uint32_t leaf, uint32_t subleaf)
{
    (void)subleaf;
    if (leaf == 0x80000008u) {
        uint32_t count = void_guest_cpu_count();
        g_eax = 0x00002020u; /* Virtual 32-bit physical/linear address widths. */
        g_ebx = g_edx = 0;
        /* Legacy UE3 reads the entire ECX + 1 as its core count. A zero
         * APIC-width field also selects Valve's exact NC + 1 fallback. */
        g_ecx = count - 1;
        return;
    }
    for (size_t i = 0; i < sizeof cpuid_table / sizeof cpuid_table[0]; ++i) {
        if (cpuid_table[i][0] == leaf) {
            g_eax = cpuid_table[i][1]; g_ebx = cpuid_table[i][2];
            g_ecx = cpuid_table[i][3]; g_edx = cpuid_table[i][4];
            if (leaf == 1) {
                uint32_t count = void_guest_cpu_count();
                g_ebx = (g_ebx & 0x0000FFFFu) | (count << 16) | (void_guest_cpu_id() << 24);
                if (count == 1) g_edx &= ~(1u << 28);
            }
            return;
        }
    }
    g_eax = g_ebx = g_ecx = g_edx = 0;
}

uint64_t void_cmpxchg8b(uint32_t address, uint64_t expected, uint64_t replacement, uint32_t instruction)
{
    /* The caller owns the FIFO machine lock: no other guest load/store can run
     * during this instruction. Byte accesses also support unaligned and split
     * cache-line/page operands without ARM64's unaligned atomic fault. */
    if (!void_vm_readable(address, 8) || !void_vm_writable(address, 8))
        void_lift_trap(instruction, "CMPXCHG8B requires a readable/writable 8-byte operand");
    atomic_thread_fence(memory_order_seq_cst);
    volatile uint8_t *bytes = (volatile uint8_t *)GPTR(address);
    uint64_t old = 0;
    for (unsigned i = 0; i < 8; ++i) old |= (uint64_t)bytes[i] << (8 * i);
    uint64_t value = old == expected ? replacement : old;
    /* x86 performs a write cycle on failure too; validate all bytes before any write. */
    for (unsigned i = 0; i < 8; ++i) bytes[i] = (uint8_t)(value >> (8 * i));
    atomic_thread_fence(memory_order_seq_cst);
    return old;
}

void void_fpu_clear_exceptions(uint32_t address)
{
    /* FNCLEX clears IE..ES/SF and B; the existing condition/TOP encoding survives. */
    g_fpu_sw &= (uint16_t)~0x80FFu;
    if (void_fpu_cmp >= 0x10000 && void_fpu_cmp <= 0x1FFFF)
        void_fpu_cmp &= ~0x80FF;
    else if (void_fpu_cmp < -1 || void_fpu_cmp > 2)
        void_lift_trap(address, "invalid x87 status encoding at FNCLEX");
    /* shortcut: arithmetic does not accumulate x87 sticky exceptions; extend producers and FNSTSW before claiming full exception status. */
}

/* ----------------------------------------------------------- FPREM/FPREM1 */
/* The x86 host executed the real instruction on the two doubles; here the
 * same double-model operation is computed exactly: the IEEE remainder of two
 * doubles is exact, and so is the partial-remainder step for exponent gaps
 * below 64, which is every case the Windows host accepted. */
void void_fpu_remainder(uint32_t address, int nearest)
{
    /* g_fp_top is an unbounded balance counter, not architectural x87 tags. */
    if (nearest != 0 && nearest != 1)
        void_lift_trap(address, "unsupported FPREM mode");
    double x = g_st[0], y = g_st[1];
    uint16_t status = 0;
    if (isnan(y) || isnan(x)) {
        /* Quiet an SNaN, then keep the larger fraction. Equal fractions keep
         * the positive NaN. A single NaN operand is that value, quieted. */
        uint64_t xb, yb;
        memcpy(&xb, &x, sizeof xb);
        memcpy(&yb, &y, sizeof yb);
        int xn = (xb & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (xb & 0x000fffffffffffffull);
        int yn = (yb & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (yb & 0x000fffffffffffffull);
        uint64_t bits;
        if (xn && yn) {
            xb |= 0x0008000000000000ull;
            yb |= 0x0008000000000000ull;
            uint64_t fx = xb & 0x000fffffffffffffull, fy = yb & 0x000fffffffffffffull;
            if (fx != fy) bits = fx > fy ? xb : yb;
            else if ((xb ^ yb) & 0x8000000000000000ull) bits = (xb & 0x8000000000000000ull) ? yb : xb;
            else bits = xb;
        } else {
            bits = (xn ? xb : yb) | 0x0008000000000000ull;
        }
        memcpy(&g_st[0], &bits, sizeof bits);
        g_st_i64[0] = 0;
        void_fpu_cmp = (int)0x10000u;
        return;
    }
    if (isinf(x) || y == 0.0) {
        /* Masked invalid operation: the x87 "real indefinite" QNaN. */
        uint64_t indefinite = 0xFFF8000000000000ull;
        memcpy(&g_st[0], &indefinite, sizeof indefinite);
        g_st_i64[0] = 0;
        void_fpu_cmp = (int)0x10000u;
        return;
    }
    if (isinf(y) || x == 0.0) {
        g_st_i64[0] = 0;          /* x unchanged, quotient 0 */
        void_fpu_cmp = (int)0x10000u;
        return;
    }
    int ex, ey;
    frexp(x, &ex); frexp(y, &ey);
    if (ex - ey < 64) {
        /* fmod and remainder are exact in IEEE arithmetic. The quotient's
         * low three bits (C0 C3 C1 = Q2 Q1 Q0) come from the exact truncated
         * remainder modulo 8|y|: r8 - rt = q8 * y with q8 in 0..7, so the
         * rounded division is within an ulp of a small integer. */
        double rt = fmod(x, y);
        double r8 = fmod(x, 8.0 * y);
        if (isinf(8.0 * y)) r8 = x;   /* |y| near DBL_MAX: |q| < 8 already */
        uint32_t q = (uint32_t)nearbyint(fabs((r8 - rt) / y)) & 7u;
        double r = rt;
        if (nearest) {
            double rn = remainder(x, y);
            if (rn != rt) q = (q + 1u) & 7u;  /* quotient rounded away from zero */
            r = rn;
        }
        if (q & 1u) status |= 0x0200u;   /* C1 = Q0 */
        if (q & 2u) status |= 0x4000u;   /* C3 = Q1 */
        if (q & 4u) status |= 0x0100u;   /* C0 = Q2 */
        g_st[0] = r;
    } else {
        /* Partial reduction (C2 = 1): reduce by y * 2^(D - N), N in 32..63,
         * exactly; callers loop until C2 clears, and the remainder they reach
         * is the same exact fmod/remainder whichever N the hardware used. */
        int n = 32 + ((ex - ey) & 31);
        g_st[0] = fmod(x, ldexp(y, ex - ey - n));
        status |= 0x0400u;
    }
    g_st_i64[0] = 0;
    void_fpu_cmp = (int)(0x10000u | status);
}

int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc)
{
    uintptr_t offset=memory-(uintptr_t)ADDR(0);
    if (offset > UINT32_MAX || (uint64_t)offset+bytes > UINT64_C(0x100000000) ||
        (write ? !void_vm_writable((uint32_t)offset,bytes) :
                 !void_vm_readable((uint32_t)offset,bytes))) {
        void_lift_trap(pc,"x87 environment requires a complete readable/writable image");
        return 0;
    }
    return 1;
}
