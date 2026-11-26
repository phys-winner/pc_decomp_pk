/* Included only in the PK_NAN_TRACE block of pk_native.c. */
#include <dlfcn.h>

unsigned char pk_wtrace_pages[1u << 20], pk_wtrace_options;
__thread uint32_t pk_wtrace_guest_ret, pk_wtrace_call_site;

static pthread_mutex_t wtrace_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t wtrace_config_once = PTHREAD_ONCE_INIT;

typedef struct {
    uint32_t body;
    bool live;
} WtraceBody;
static WtraceBody *wtrace_bodies;
static size_t wtrace_bodies_count, wtrace_bodies_cap;

typedef struct {
    uint32_t body, lane, old;
    bool live;
} WtraceLane;
static __thread WtraceLane *wtrace_lanes;
static __thread size_t wtrace_used, wtrace_cap;

static void wtrace_config(void)
{
    char prop[PROP_VALUE_MAX] = {0};
    __system_property_get("debug.pk.native", prop);
    const char *env = getenv("PK_WTRACE");
    unsigned char options = 0;
    if (strstr(prop, "wheap") || (env && strstr(env, "wheap"))) options |= WTRACE_HEAP_ON;
    if (strstr(prop, "wtest") || (env && strstr(env, "wtest"))) options |= WTRACE_TEST_ON;
    if (strstr(prop, "wnanoff") || (env && strstr(env, "wnanoff")))
        __atomic_store_n(&pk_wnan_pending, 0, __ATOMIC_RELAXED);
    else if (strstr(prop, "wltest") || (env && strstr(env, "wltest"))) options |= WNAN_TEST_ON;
    __atomic_store_n(&pk_wtrace_options, options, __ATOMIC_RELAXED);
}

/* Find the first body at or above addr. The caller holds wtrace_lock. */
static size_t wtrace_lower_bound(uint32_t addr)
{
    size_t lo = 0, hi = wtrace_bodies_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (wtrace_bodies[mid].body < addr) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void pk_wtrace_body(uint32_t body)
{
    if (body < 0x10000u || body > UINT32_MAX - 0xffu) return;
    pthread_once(&wtrace_config_once, wtrace_config);
    pthread_mutex_lock(&wtrace_lock);
    size_t i = wtrace_lower_bound(body);
    if (i == wtrace_bodies_count || wtrace_bodies[i].body != body) {
        if (wtrace_bodies_count == wtrace_bodies_cap) {
            wtrace_bodies_cap = wtrace_bodies_cap ? wtrace_bodies_cap * 2 : 256;
            WtraceBody *next = realloc(wtrace_bodies, wtrace_bodies_cap * sizeof *next);
            if (!next) void_fatal("wtrace body registry allocation failed");
            wtrace_bodies = next;
        }
        (memmove)(wtrace_bodies + i + 1, wtrace_bodies + i,
                  (wtrace_bodies_count - i) * sizeof *wtrace_bodies);
        wtrace_bodies_count++;
        wtrace_bodies[i].body = body;
        /* Keep the page marks after free so former lanes remain visible. */
        for (uint32_t p = (body + 0x40u) >> 12; p <= (body + 0xffu) >> 12; p++)
            __atomic_store_n(&pk_wtrace_pages[p], 1u, __ATOMIC_RELAXED);
    }
    wtrace_bodies[i].live = true;
    pthread_mutex_unlock(&wtrace_lock);
}

void pk_wtrace_pool_free(uint32_t body)
{
    pthread_mutex_lock(&wtrace_lock);
    size_t i = wtrace_lower_bound(body);
    if (i < wtrace_bodies_count && wtrace_bodies[i].body == body) wtrace_bodies[i].live = false;
    pthread_mutex_unlock(&wtrace_lock);
}

void pk_wtrace_heap_free(uint32_t block, uint32_t size)
{
    if (!size) return;
    uint64_t end = (uint64_t)block + size;
    pthread_mutex_lock(&wtrace_lock);
    /* A shrink can discard part of an object that starts before block. */
    for (size_t i = wtrace_lower_bound(block > 0xffu ? block - 0xffu : 0);
         i < wtrace_bodies_count && wtrace_bodies[i].body < end; ++i)
        wtrace_bodies[i].live = false;
    pthread_mutex_unlock(&wtrace_lock);
}

int pk_wtrace_take_test(uint32_t body)
{
    static bool used;
    pthread_mutex_lock(&wtrace_lock);
    size_t i = wtrace_lower_bound(body);
    bool take = !used && i < wtrace_bodies_count && wtrace_bodies[i].body == body &&
                wtrace_bodies[i].live && L32(body + 0xe4u) != 0xffffffffu;
    if (take) used = true;
    pthread_mutex_unlock(&wtrace_lock);
    return take;
}

static void wtrace_snapshot(uint32_t lo, uint64_t hi, WtraceBody body, uint32_t off)
{
    uint32_t lane = body.body + off;
    if ((uint64_t)lane + 4 <= lo || lane >= hi || !void_vm_readable(lane, 4)) return;
    if (wtrace_used == wtrace_cap) {
        wtrace_cap = wtrace_cap ? wtrace_cap * 2 : 64;
        WtraceLane *next = realloc(wtrace_lanes, wtrace_cap * sizeof *next);
        if (!next) void_fatal("wtrace lane snapshot allocation failed");
        wtrace_lanes = next;
    }
    wtrace_lanes[wtrace_used++] = (WtraceLane){body.body, lane, L32(lane), body.live};
}

size_t pk_wtrace_begin(uint32_t addr, uint64_t size)
{
    if (!size || size > UINT64_C(0x100000000) - addr) return 0;
    int error = errno;
    uint64_t end = addr + size;
    size_t start = wtrace_used;
    pthread_mutex_lock(&wtrace_lock);
    for (size_t i = wtrace_lower_bound(addr > 0xffu ? addr - 0xffu : 0);
         i < wtrace_bodies_count && wtrace_bodies[i].body < end; ++i) {
        WtraceBody body = wtrace_bodies[i];
        for (uint32_t off = 0x40; off < 0x60; off += 4) wtrace_snapshot(addr, end, body, off);
        for (uint32_t off = 0xe0; off < 0x100; off += 4) wtrace_snapshot(addr, end, body, off);
    }
    pthread_mutex_unlock(&wtrace_lock);
    errno = error;
    /* Marks stack naturally when a bulk helper contains another traced store. */
    return wtrace_used == start ? 0 : start + 1;
}

size_t pk_wtrace_ptr_begin(const void *ptr, uint64_t size)
{
    uintptr_t offset = (uintptr_t)ptr - ADDR(0);
    return offset <= UINT32_MAX ? pk_wtrace_check((uint32_t)offset, size) : 0;
}

static unsigned pk_trace_frames(uintptr_t *fp, uintptr_t lr[8])
{
    unsigned depth = 0;
    while (fp && depth < 8 && !((uintptr_t)fp & 15u)) {
        lr[depth++] = fp[1] & UINT64_C(0x00ffffffffffffff);
        uintptr_t *next = (uintptr_t *)fp[0];
        if ((uintptr_t)next <= (uintptr_t)fp || (uintptr_t)next - (uintptr_t)fp > (1u << 20)) break;
        fp = next;
    }
    return depth;
}

static void pk_trace_chain(char *buf, size_t size, const uintptr_t *lr, unsigned depth)
{
    Dl_info self;
    uintptr_t base = dladdr((void *)&pk_trace_chain, &self) ? (uintptr_t)self.dli_fbase : 0;
    size_t n = 0;
    if (!depth && size) snprintf(buf, size, "-");
    for (unsigned i = 0; i < depth && n + 24 < size; i++) {
        Dl_info di;
        bool in_lib = base && lr[i] >= base && dladdr((void *)lr[i], &di) && (uintptr_t)di.dli_fbase == base;
        n += (size_t)snprintf(buf + n, size - n, "%s%s%lx", i ? "," : "",
                              in_lib ? "+" : "", (unsigned long)(in_lib ? lr[i] - base : lr[i]));
    }
}

enum WtraceKind {
    WTRACE_LIVE, WTRACE_DEAD, WTRACE_CONTROL, WTRACE_UNDERFLOW, WTRACE_REF, WTRACE_HEAP, WTRACE_KINDS
};

static bool wtrace_first(enum WtraceKind kind, uint32_t va, const char *host)
{
    static struct { uint32_t va; const char *host; } seen[WTRACE_KINDS][512];
    static unsigned counts[WTRACE_KINDS];
    static const unsigned limit[] = {512, 256, 1, 256, 128, 2};
    bool first = false;
    pthread_mutex_lock(&wtrace_lock);
    unsigned n = counts[kind], i = 0;
    if (n < limit[kind]) {
        for (; i < n; i++) {
            if (seen[kind][i].va == va &&
                ((!host && !seen[kind][i].host) ||
                 (host && seen[kind][i].host && !strcmp(host, seen[kind][i].host)))) break;
        }
        if (i == n) {
            seen[kind][i].va = va;
            seen[kind][i].host = host;
            counts[kind]++;
            first = true;
        }
    }
    pthread_mutex_unlock(&wtrace_lock);
    return first;
}

static void wtrace_log(enum WtraceKind kind, uint32_t va, const char *host, uint32_t addr,
                       uint32_t body, uint32_t old, uint32_t value)
{
    if (!wtrace_first(kind, va, host)) return;
    static const char *const kinds[] = {"write", "write", "control", "underflow", "ref", "heap"};
    uintptr_t lr[8];
    unsigned depth = pk_trace_frames(__builtin_frame_address(0), lr);
    char chain[220], writer[16], lane[12];
    pk_trace_chain(chain, sizeof chain, lr, depth);
    snprintf(writer, sizeof writer, "%08X", va);
    if (kind <= WTRACE_CONTROL) snprintf(lane, sizeof lane, "+%02X", addr - body);
    else snprintf(lane, sizeof lane, "-");
    void_log("[wtrace] t_ns=%llu kind=%s writer=%s state=%s addr=%08X body=%08X lane=%s old=%08X new=%08X ret=%08X chain=%s",
             (unsigned long long)void_perf_now_ns(), kinds[kind], host ? host : writer,
             kind == WTRACE_DEAD ? "dead" : kind <= WTRACE_CONTROL ? "live" : "-",
             addr, body, lane, old, value, pk_wtrace_guest_ret, chain);
}

void pk_wtrace_end(size_t mark, uint32_t va, const char *host)
{
    int error = errno;
    size_t start = mark - 1;
    for (size_t i = start; i < wtrace_used; i++) {
        WtraceLane before = wtrace_lanes[i];
        if (!void_vm_readable(before.lane, 4)) continue;
        uint32_t value = L32(before.lane);
        if ((value | 0x80000000u) == 0xffffffffu && value != before.old) {
            enum WtraceKind kind = va == 0x102060e0u ? WTRACE_CONTROL :
                before.live ? WTRACE_LIVE : WTRACE_DEAD;
            wtrace_log(kind, va, host, before.lane, before.body, before.old, value);
        }
    }
    wtrace_used = start;
    errno = error;
}

void pk_wtrace_ref(uint32_t va, const char *host, uint32_t addr, uint32_t old, uint32_t value)
{
    int error = errno;
    wtrace_log(value == old - 1u ? WTRACE_UNDERFLOW : WTRACE_REF, va, host, addr, 0, old, value);
    errno = error;
}

void pk_wtrace_heap(uint32_t va, uint32_t scene, uint32_t count)
{
    wtrace_log(WTRACE_HEAP, va, NULL, scene + 0x18u, scene, count, count + 1u);
}

#include "pk_wnan.inc"
