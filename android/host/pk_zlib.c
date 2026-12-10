#include "pk_zlib.h"

#include <errno.h>
#include <string.h>
#include <zlib.h>
#include <stdatomic.h>
#include <sys/syscall.h>
#include <unistd.h>
#ifdef PK_NAN_TRACE
#include "host.h"
#endif

/* Slot 16 is index 15, so the index field needs 5 bits (values 1..16). */
enum { PK_Z_INDEX_BITS = 5, PK_Z_INDEX_MASK = 31 };

struct pk_z_slot {
    int live;
    uint32_t generation;
    z_stream strm;
};

static struct pk_z_slot slots[PK_Z_SLOTS];
static _Atomic uint64_t st_inits, st_inflates, st_ends;
static _Atomic uint64_t st_in_bytes, st_out_bytes;
static _Atomic uint64_t st_native_ns, st_fallback_ns, st_fallbacks;
static _Atomic uint64_t st_window_zlib, st_window_raw;
static _Atomic uint64_t st_flush_finish, st_flush_sync, st_flush_other;

static uint64_t stat_load(_Atomic uint64_t *p)
{
    return atomic_load_explicit(p, memory_order_relaxed);
}

static void stat_add(_Atomic uint64_t *p, uint64_t n)
{
    atomic_fetch_add_explicit(p, n, memory_order_relaxed);
}

pk_z_stats pk_z_stats_snapshot(void)
{
    pk_z_stats s;
    s.inits = stat_load(&st_inits);
    s.inflates = stat_load(&st_inflates);
    s.ends = stat_load(&st_ends);
    s.in_bytes = stat_load(&st_in_bytes);
    s.out_bytes = stat_load(&st_out_bytes);
    s.native_ns = stat_load(&st_native_ns);
    s.fallback_ns = stat_load(&st_fallback_ns);
    s.fallbacks = stat_load(&st_fallbacks);
    s.window_zlib = stat_load(&st_window_zlib);
    s.window_raw = stat_load(&st_window_raw);
    s.flush_finish = stat_load(&st_flush_finish);
    s.flush_sync = stat_load(&st_flush_sync);
    s.flush_other = stat_load(&st_flush_other);
    return s;
}

void pk_z_note_native(uint64_t ns)
{
    stat_add(&st_native_ns, ns);
}

void pk_z_note_fallback(uint64_t ns)
{
    stat_add(&st_fallbacks, 1);
    stat_add(&st_fallback_ns, ns);
}

int pk_z_slots_live(void)
{
    int n = 0;
    for (int i = 0; i < PK_Z_SLOTS; ++i) n += slots[i].live != 0;
    return n;
}

#ifdef PK_ZLIB_CORE_ONLY
void pk_z_test_reset(void)
{
    for (int i = 0; i < PK_Z_SLOTS; ++i) {
        if (!slots[i].live) continue;
        inflateEnd(&slots[i].strm);
        slots[i].live = 0;
        slots[i].generation++;
        if (slots[i].generation == 0) slots[i].generation = 1;
    }
}
#endif

static int window_ok(int bits)
{
    if (bits >= 8 && bits <= 15) return 1;
    if (bits <= -8 && bits >= -15) return 1;
    if (bits >= 24 && bits <= 31) return 1;
    if (bits >= 40 && bits <= 47) return 1;
    return 0;
}

static int slot_of(uint32_t handle)
{
    uint32_t low = handle & PK_Z_INDEX_MASK;
    if (low < 1 || low > PK_Z_SLOTS) return -1;
    return (int)low - 1;
}

/* 1..slot: live and this image owns it. -1: not ours. -2: tagged native
 * but the slot is gone or the generation moved. -2 must not fall back:
 * lifted inflate would dereference the handle. */
static int lookup(const uint32_t *z)
{
    if (z[PK_Z_RESERVED] != PK_Z_MAGIC) return -1;
    int i = slot_of(z[PK_Z_STATE]);
    if (i < 0) return -2;
    if (!slots[i].live) return -2;
    if ((z[PK_Z_STATE] >> PK_Z_INDEX_BITS) != slots[i].generation) return -2;
    return i;
}

static void release_slot(int i)
{
    slots[i].live = 0;
    slots[i].generation++;
    if (slots[i].generation == 0) slots[i].generation = 1;
}

static int alloc_slot(void)
{
    for (int i = 0; i < PK_Z_SLOTS; ++i) {
        if (slots[i].live) continue;
        if (slots[i].generation == 0) slots[i].generation = 1;
        return i;
    }
    return -1;
}

static void write_progress(uint32_t *z, z_stream *s, uint32_t consumed, uint32_t produced)
{
#ifdef PK_NAN_TRACE
    size_t mark = pk_wtrace_ptr_begin(z, PK_Z_WORDS * sizeof *z);
#endif
    z[PK_Z_NEXT_IN] += consumed;
    z[PK_Z_AVAIL_IN] = s->avail_in;
    z[PK_Z_TOTAL_IN] = (uint32_t)s->total_in;
    z[PK_Z_NEXT_OUT] += produced;
    z[PK_Z_AVAIL_OUT] = s->avail_out;
    z[PK_Z_TOTAL_OUT] = (uint32_t)s->total_out;
    z[PK_Z_MSG] = 0;
    z[PK_Z_DATA_TYPE] = (uint32_t)s->data_type;
    z[PK_Z_ADLER] = (uint32_t)s->adler;
#ifdef PK_NAN_TRACE
    if (mark) pk_wtrace_end(mark, 0, __func__);
    uint32_t guest = pk_wnan_guest_addr(z);
    if (guest != WNAN_NO_SOURCE) pk_wnan_write(guest, PK_Z_WORDS * sizeof *z, 0, __func__, WNAN_HOST, WNAN_NO_SOURCE);
#endif
}

int pk_z_init2(uint32_t *z, int window_bits, int version_ok, int *code)
{
    if (!z || !code) return 0;
    if (!version_ok || !window_ok(window_bits)) {
        if (z[PK_Z_RESERVED] == PK_Z_MAGIC) {
            *code = Z_STREAM_ERROR;
            return 1;
        }
        return 0;
    }
    int owned = lookup(z);
    if (owned == -2) {
        z[PK_Z_STATE] = 0;
        z[PK_Z_RESERVED] = 0;
        z[PK_Z_MSG] = 0;
    } else if (owned >= 0) {
        int saved = errno;
        inflateEnd(&slots[owned].strm);
        errno = saved;
        release_slot(owned);
        z[PK_Z_STATE] = 0;
        z[PK_Z_RESERVED] = 0;
        z[PK_Z_MSG] = 0;
    }
    int i = alloc_slot();
    if (i < 0) {
        if (z[PK_Z_RESERVED] == PK_Z_MAGIC) {
            *code = Z_MEM_ERROR;
            return 1;
        }
        return 0;
    }
    z_stream *s = &slots[i].strm;
    memset(s, 0, sizeof *s);
    int saved = errno;
    int rc = inflateInit2(s, window_bits);
    errno = saved;
    if (rc != Z_OK) {
        *code = rc;
        return 1;
    }
    slots[i].live = 1;
    z[PK_Z_STATE] = (slots[i].generation << PK_Z_INDEX_BITS) | (uint32_t)(i + 1);
    z[PK_Z_RESERVED] = PK_Z_MAGIC;
    z[PK_Z_MSG] = 0;
    z[PK_Z_TOTAL_IN] = (uint32_t)s->total_in;
    z[PK_Z_TOTAL_OUT] = (uint32_t)s->total_out;
    z[PK_Z_ADLER] = (uint32_t)s->adler;
    z[PK_Z_DATA_TYPE] = (uint32_t)s->data_type;
    stat_add(&st_inits, 1);
    if (window_bits < 0) stat_add(&st_window_raw, 1);
    else stat_add(&st_window_zlib, 1);
    *code = Z_OK;
    return 1;
}

int pk_z_inflate(uint32_t *z, int flush, const uint8_t *next_in, uint8_t *next_out, int *code)
{
    if (!z || !code) return 0;
    int i = lookup(z);
    if (i == -1) return 0;
    if (i < 0) {
        *code = Z_STREAM_ERROR;
        return 1;
    }
    z_stream *s = &slots[i].strm;
    uint32_t ain = z[PK_Z_AVAIL_IN];
    uint32_t aout = z[PK_Z_AVAIL_OUT];
    if ((ain && !next_in) || (aout && !next_out)) {
        *code = Z_STREAM_ERROR;
        return 1;
    }
    uint8_t junk;
    s->next_in = (Bytef *)(ain ? next_in : NULL);
    s->avail_in = ain;
    s->next_out = next_out ? next_out : &junk;
    s->avail_out = next_out ? aout : 0;
    int saved = errno;
#ifdef PK_NAN_TRACE
    int rc = PK_WTRACE_HOST_BUFFER(s->next_out, s->avail_out,
                                  if (s->avail_out <= _wt_size) PK_WNAN_HOST_BYTES(_wt_size - s->avail_out),
                                  inflate(s, flush));
#else
    int rc = inflate(s, flush);
#endif
    errno = saved;
    if (s->avail_in > ain || s->avail_out > (next_out ? aout : 0)) {
        *code = Z_STREAM_ERROR;
        return 1;
    }
    uint32_t consumed = ain - s->avail_in;
    uint32_t produced = (next_out ? aout : 0) - s->avail_out;
    write_progress(z, s, consumed, produced);
    stat_add(&st_inflates, 1);
    stat_add(&st_in_bytes, consumed);
    stat_add(&st_out_bytes, produced);
    if (flush == Z_FINISH) stat_add(&st_flush_finish, 1);
    else if (flush == Z_SYNC_FLUSH) stat_add(&st_flush_sync, 1);
    else stat_add(&st_flush_other, 1);
    *code = rc;
    return 1;
}

int pk_z_end(uint32_t *z, int *code)
{
    if (!z || !code) return 0;
    int i = lookup(z);
    if (i == -1) return 0;
    if (i < 0) {
        *code = Z_STREAM_ERROR;
        return 1;
    }
    int saved = errno;
    int rc = inflateEnd(&slots[i].strm);
    errno = saved;
    release_slot(i);
    z[PK_Z_STATE] = 0;
    z[PK_Z_RESERVED] = 0;
    z[PK_Z_MSG] = 0;
    stat_add(&st_ends, 1);
    *code = rc;
    return 1;
}

#ifndef PK_ZLIB_CORE_ONLY
#include "host.h"
#include <stdio.h>
#include <unistd.h>

/* Missing file: native zlib. Present file: the lifted bodies, so one
 * location load can be timed against the other without a rebuild.
 * Cached for the process. am start cannot pass an environment variable. */
static int native_wanted(void)
{
    static int cached = -1;
    if (cached >= 0) return cached;
    if (access("/sdcard/Painkiller/native-zlib.off", F_OK) == 0) {
        cached = 0;
        void_log("[pk] zlib native off");
        return 0;
    }
    const char *root = void_root_dir();
    if (root && root[0]) {
        char path[512];
        snprintf(path, sizeof path, "%s/native-zlib.off", root);
        if (access(path, F_OK) == 0) {
            cached = 0;
            void_log("[pk] zlib native off");
            return 0;
        }
    }
    cached = 1;
    void_log("[pk] zlib native on");
    return 1;
}

static void pulse(void)
{
    static uint64_t last_calls, last_out;
    pk_z_stats s = pk_z_stats_snapshot();
    if (s.inflates + s.fallbacks < last_calls + 256 && s.out_bytes < last_out + (16ull << 20)) return;
    last_calls = s.inflates + s.fallbacks;
    last_out = s.out_bytes;
    void_log("[pk] zlib pulse calls %llu fb %llu in %.1f MiB out %.1f MiB cpu %.3f s fb-cpu %.3f s win %llu/%llu finish %llu sync %llu",
             (unsigned long long)s.inflates, (unsigned long long)s.fallbacks,
             (double)s.in_bytes / 1048576.0, (double)s.out_bytes / 1048576.0,
             (double)s.native_ns / 1e9, (double)s.fallback_ns / 1e9,
             (unsigned long long)s.window_zlib, (unsigned long long)s.window_raw,
             (unsigned long long)s.flush_finish, (unsigned long long)s.flush_sync);
}

static int finish(int handled, int code, uint64_t t0)
{
    if (!handled) return 0;
    uint64_t dt = void_perf_now_ns() - t0;
    pk_z_note_native(dt);
    void_perf_add(VOID_PERF_INFLATE, dt, 0);
    g_eax = (uint32_t)code;
    g_esp += 4;
    pulse();
    return 1;
}

static int load_stream(uint32_t strm, uint32_t z[PK_Z_WORDS])
{
    if (!strm || !void_vm_writable(strm, PK_Z_WORDS * 4u)) return 0;
    memcpy(z, GPTR(strm), PK_Z_WORDS * 4u);
    return 1;
}

static void store_stream(uint32_t strm, uint32_t z[PK_Z_WORDS], const uint32_t saved[PK_Z_WORDS])
{
    z[PK_Z_ZALLOC] = saved[PK_Z_ZALLOC];
    z[PK_Z_ZFREE] = saved[PK_Z_ZFREE];
    z[PK_Z_OPAQUE] = saved[PK_Z_OPAQUE];
    memcpy(GPTR(strm), z, PK_Z_WORDS * 4u);
}

/* cdecl: pop the dummy return only. Callers pop their own arguments.
 * Volatile registers and flags stay as the caller published them. */
int pk_inflate_init2_fast(void)
{
    if (!native_wanted()) return 0;
    if (!void_vm_readable(g_esp, 20)) return 0;
    uint32_t strm = MEM32(g_esp + 4);
    int window_bits = (int)MEM32(g_esp + 8);
    uint32_t version = MEM32(g_esp + 12);
    uint32_t stream_size = MEM32(g_esp + 16);
    int version_ok = stream_size == 56 && version && void_vm_readable(version, 1) && MEM8(version) == '1';
    uint32_t z[PK_Z_WORDS];
    if (!load_stream(strm, z)) return 0;
    uint32_t saved[PK_Z_WORDS];
    memcpy(saved, z, sizeof saved);
    int code = 0;
    uint64_t t0 = void_perf_now_ns();
    int handled = pk_z_init2(z, window_bits, version_ok, &code);
    if (!handled) return 0;
    store_stream(strm, z, saved);
    return finish(1, code, t0);
}

int pk_inflate_fast(void)
{
    if (!native_wanted()) return 0;
    if (!void_vm_readable(g_esp, 12)) return 0;
    uint32_t strm = MEM32(g_esp + 4);
    int flush = (int)MEM32(g_esp + 8);
    uint32_t z[PK_Z_WORDS];
    if (!load_stream(strm, z)) return 0;
    if (z[PK_Z_RESERVED] != PK_Z_MAGIC) return 0;
    uint32_t ain = z[PK_Z_AVAIL_IN];
    uint32_t aout = z[PK_Z_AVAIL_OUT];
    uint32_t in_va = z[PK_Z_NEXT_IN];
    uint32_t out_va = z[PK_Z_NEXT_OUT];
    if (ain && !void_vm_readable(in_va, ain)) {
        g_eax = (uint32_t)Z_STREAM_ERROR;
        g_esp += 4;
        return 1;
    }
    if (aout && !void_vm_writable(out_va, aout)) {
        g_eax = (uint32_t)Z_STREAM_ERROR;
        g_esp += 4;
        return 1;
    }
    uint32_t saved[PK_Z_WORDS];
    memcpy(saved, z, sizeof saved);
    const uint8_t *in = ain ? (const uint8_t *)GPTR(in_va) : NULL;
    uint8_t *out = aout ? (uint8_t *)GPTR(out_va) : NULL;
    int code = 0;
    uint64_t t0 = void_perf_now_ns();
    int handled = pk_z_inflate(z, flush, in, out, &code);
    if (!handled) return 0;
    store_stream(strm, z, saved);
    uint64_t produced = z[PK_Z_TOTAL_OUT] - saved[PK_Z_TOTAL_OUT];
    uint64_t dt = void_perf_now_ns() - t0;
    pk_z_note_native(dt);
    void_perf_add(VOID_PERF_INFLATE, dt, produced);
    g_eax = (uint32_t)code;
    g_esp += 4;
    pulse();
    return 1;
}

int pk_inflate_end_fast(void)
{
    if (!native_wanted()) return 0;
    if (!void_vm_readable(g_esp, 8)) return 0;
    uint32_t strm = MEM32(g_esp + 4);
    uint32_t z[PK_Z_WORDS];
    if (!load_stream(strm, z)) return 0;
    if (z[PK_Z_RESERVED] != PK_Z_MAGIC) return 0;
    uint32_t saved[PK_Z_WORDS];
    memcpy(saved, z, sizeof saved);
    int code = 0;
    uint64_t t0 = void_perf_now_ns();
    int handled = pk_z_end(z, &code);
    if (!handled) return 0;
    store_stream(strm, z, saved);
    return finish(1, code, t0);
}

uint64_t pk_zlib_now(void)
{
    return void_perf_now_ns();
}

void pk_zlib_lifted_done(uint64_t ns)
{
    pk_z_note_fallback(ns);
    void_perf_add(VOID_PERF_INFLATE, ns, 0);
    pulse();
}

static pk_z_stats marked;
static uint64_t mark_ns;
static uint64_t mark_perf_ns[VOID_PERF_COUNT];
static uint64_t mark_perf_calls[VOID_PERF_COUNT];
static uint64_t mark_perf_bytes[VOID_PERF_COUNT];
static char marked_path[260];

void pk_zlib_mark(const char *path)
{
    if (!path) path = "";
    if (strcmp(marked_path, path) == 0) return;
    snprintf(marked_path, sizeof marked_path, "%s", path);
    marked = pk_z_stats_snapshot();
    mark_ns = void_perf_now_ns();
    void_perf_copy(mark_perf_ns, mark_perf_calls, mark_perf_bytes);
    void_log("[pk] zlib mark %s", marked_path);
}

static void log_perf_delta(const char *tag, uint64_t wall_ns)
{
    char line[1024];
    int used = snprintf(line, sizeof line, "[pk] load %s wall %.3f s;", tag, wall_ns ? (double)wall_ns / 1e9 : 0.0);
    for (int i = 0; i < VOID_PERF_COUNT && used < (int)sizeof line - 80; ++i) {
        uint64_t calls = 0, ns = 0, bytes = 0;
        void_perf_delta(i, mark_perf_ns, mark_perf_calls, mark_perf_bytes, &ns, &calls, &bytes);
        if (!calls) continue;
        used += snprintf(line + used, sizeof line - (size_t)used, " %s %llu/%.1f ms",
                         void_perf_name(i), (unsigned long long)calls, (double)ns / 1e6);
        if (bytes) used += snprintf(line + used, sizeof line - (size_t)used, "/%.1f MiB", (double)bytes / 1048576.0);
        used += snprintf(line + used, sizeof line - (size_t)used, ";");
    }
    void_log("%s", line);
}

/* Engine.dll sub_10271E20 is zlib 1.2.1 uncompress: inflateInit (window 15),
 * inflate(Z_FINISH), and on Z_STREAM_END store total_out then inflateEnd.
 * The pack reader calls it once per member. Doing that loop in the guest
 * paid a full enter/leave around every member. */
void sub_10271E20_lifted(void);

static void uncompress_failure(int code, uint32_t source, uint32_t len,
                               uint32_t produced, uint32_t capacity)
{
    /* The engine probes with empty input (Z_BUF_ERROR, len 0) on every load; not a damaged member. */
    if (!len) return;
    static _Atomic unsigned failures;
    unsigned n = atomic_fetch_add_explicit(&failures, 1, memory_order_relaxed) + 1;
    if (n <= 16) {
        uint8_t head[4] = {0};
        uint32_t count = len < 4 ? len : 4;
        if (count && void_vm_readable(source, count)) memcpy(head, GPTR(source), count);
        void_log("[pk] zlib FAIL code=%d len=%u out=%u/%u head=%02x %02x %02x %02x tid=%ld",
                 code, len, produced, capacity, head[0], head[1], head[2], head[3], (long)syscall(SYS_gettid));
    } else if (n % 256 == 0) {
        void_log("[pk] zlib FAIL total=%u", n);
    }
}

static _Thread_local int uncompress_lifted_retry;

static int pk_uncompress(void)
{
    uncompress_lifted_retry = 0;
    if (!native_wanted()) return 0;
    if (!void_vm_readable(g_esp, 20)) return 0;
    uint32_t dest = MEM32(g_esp + 4);
    uint32_t dest_len_va = MEM32(g_esp + 8);
    uint32_t source = MEM32(g_esp + 12);
    uint32_t source_len = MEM32(g_esp + 16);
    if (!dest_len_va || !void_vm_writable(dest_len_va, 4)) return 0;
    uint32_t dest_len = MEM32(dest_len_va);
    if (source_len && !void_vm_readable(source, source_len)) return 0;
    if (dest_len && !void_vm_writable(dest, dest_len)) return 0;

    int retried = 0;
    uint32_t z[PK_Z_WORDS];
retry_member:
    memset(z, 0, sizeof z);
    z[PK_Z_NEXT_IN] = source;
    z[PK_Z_AVAIL_IN] = source_len;
    z[PK_Z_NEXT_OUT] = dest;
    z[PK_Z_AVAIL_OUT] = dest_len;

    int code = 0;
    uint64_t t0 = void_perf_now_ns();
    if (!pk_z_init2(z, 15, 1, &code)) {
        uncompress_failure(Z_STREAM_ERROR, source, source_len, 0, dest_len);
        return 0;
    }
    if (code != Z_OK) {
        uncompress_failure(code, source, source_len, 0, dest_len);
        void_perf_add(VOID_PERF_INFLATE, void_perf_now_ns() - t0, 0);
        g_eax = (uint32_t)code;
        g_esp += 4u;
        return 1;
    }
    const uint8_t *in = source_len ? (const uint8_t *)GPTR(source) : NULL;
    uint8_t *out = dest_len ? (uint8_t *)GPTR(dest) : NULL;
    if (!pk_z_inflate(z, Z_FINISH, in, out, &code)) code = Z_STREAM_ERROR;
    uint32_t produced = z[PK_Z_TOTAL_OUT];
    if (code == Z_STREAM_END) {
        if (retried) {
            static _Atomic unsigned fixed;
            unsigned n = atomic_fetch_add_explicit(&fixed, 1, memory_order_relaxed) + 1;
            if (n <= 32) void_log("[pk] pak reread fixed len=%u out=%u", source_len, produced);
            else if (n % 256 == 0) void_log("[pk] pak reread fixed total=%u", n);
        }
        MEM32(dest_len_va) = produced;
        int end_code = 0;
        if (!pk_z_end(z, &end_code)) end_code = Z_STREAM_ERROR;
        code = end_code;
    } else {
        uncompress_failure(code, source, source_len, produced, dest_len);
        uint64_t failed_dt = void_perf_now_ns() - t0;
        pk_z_note_native(failed_dt);
        void_perf_add(VOID_PERF_INFLATE, failed_dt, produced);
        int end_code = 0;
        pk_z_end(z, &end_code);
        if (!retried && source_len) {
            retried = 1;
            uint8_t *fresh = malloc(source_len);
            int64_t absolute = 0;
            if (fresh && pk_stdio_reread(source, source_len, fresh, &absolute)) {
                uint32_t first = 0;
                const uint8_t *guest = GPTR(source);
                while (first < source_len && fresh[first] == guest[first]) ++first;
                int differs = first != source_len;
                static _Atomic unsigned rereads;
                unsigned n = atomic_fetch_add_explicit(&rereads, 1, memory_order_relaxed) + 1;
                if (n <= 32)
                    void_log("[pk] pak reread off=%lld len=%u differs=%d first_diff=%u",
                             (long long)absolute, source_len, differs, first);
                else if (n % 256 == 0) void_log("[pk] pak reread total=%u", n);
                if (!differs || void_vm_writable(source, source_len)) {
                    if (differs) memcpy(GPTR(source), fresh, source_len);
                    free(fresh);
                    goto retry_member;
                }
            }
            free(fresh);
        }
        uncompress_lifted_retry = source_len != 0;
        return 0;
    }
    uint64_t dt = void_perf_now_ns() - t0;
    pk_z_note_native(dt);
    void_perf_add(VOID_PERF_INFLATE, dt, produced);
    pulse();
    g_eax = (uint32_t)code;
    g_esp += 4u;
    return 1;
}

void sub_10271E20(void)
{
    if (!pk_uncompress()) {
        int report = uncompress_lifted_retry;
        sub_10271E20_lifted();
        if (report) {
            static _Atomic unsigned lifted_retries;
            unsigned n = atomic_fetch_add_explicit(&lifted_retries, 1, memory_order_relaxed) + 1;
            if (n <= 32) void_log("[pk] zlib lifted retry code=%d", (int32_t)g_eax);
            else if (n % 256 == 0) void_log("[pk] zlib lifted retry total=%u", n);
        }
    }
}

void pk_zlib_log(const char *tag)
{
    pk_z_stats s = pk_z_stats_snapshot();
    uint64_t wall = mark_ns ? void_perf_now_ns() - mark_ns : 0;
    log_perf_delta(tag ? tag : "load", wall);
    void_log("[pk] zlib %s wall %.3f s calls %llu in %.2f MiB out %.2f MiB cpu %.3f s fb %llu/%.3f s win %llu/%llu finish %llu sync %llu other %llu",
             tag ? tag : "load", wall ? (double)wall / 1e9 : 0.0,
             (unsigned long long)(s.inflates - marked.inflates),
             (double)(s.in_bytes - marked.in_bytes) / 1048576.0,
             (double)(s.out_bytes - marked.out_bytes) / 1048576.0,
             (double)(s.native_ns - marked.native_ns) / 1e9,
             (unsigned long long)(s.fallbacks - marked.fallbacks),
             (double)(s.fallback_ns - marked.fallback_ns) / 1e9,
             (unsigned long long)(s.window_zlib - marked.window_zlib),
             (unsigned long long)(s.window_raw - marked.window_raw),
             (unsigned long long)(s.flush_finish - marked.flush_finish),
             (unsigned long long)(s.flush_sync - marked.flush_sync),
             (unsigned long long)(s.flush_other - marked.flush_other));
}
#endif
