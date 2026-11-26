/* Global write provenance and a bounded floating-point operand trace. */
enum { WNAN_POINT_COUNT = 1u << 20, WNAN_PROBES = 4, WNAN_FILL_COUNT = 4096,
       WNAN_LIMIT = 400, WNAN_ANY_LIMIT = 64, WNAN_CONTROL_VA = 0x10206111 };

typedef struct {
    uint64_t t;
    const char *host;
    uint32_t va, ret;
    enum WnanKind kind;
} WnanWriter;

typedef struct {
    WnanWriter writer;
    uint32_t addr, bits, src;
} WnanPoint;

typedef struct {
    WnanWriter writer;
    uint64_t hi;
    uint32_t lo, pattern;
} WnanFill;

uint64_t pk_wnan_pages[1u << 20];
unsigned char pk_wnan_pending = WNAN_ONES_PENDING | WNAN_ANY_PENDING;
static pthread_mutex_t wnan_lock = PTHREAD_MUTEX_INITIALIZER;
static WnanPoint wnan_points[WNAN_POINT_COUNT];
static uint16_t wnan_page_counts[1u << 20];
static WnanFill wnan_fills[WNAN_FILL_COUNT];
static unsigned wnan_fill_next, wnan_fill_used;
static const char wnan_control_site[] = "pk_wnan_control_store";
static bool wnan_control_logged;

static bool wnan_ones(uint32_t bits)
{
    return (bits | 0x80000000u) == UINT32_MAX;
}

static uint32_t wnan_hash(uint32_t key)
{
    key ^= key >> 16;
    key *= 0x7feb352du;
    return key ^ (key >> 15);
}

/* Search a fixed probe window. Clear slots can be reused immediately since
 * lookups examine the entire window. A full window replaces its oldest item. */
static WnanPoint *wnan_slot(uint32_t addr, bool insert)
{
    uint32_t first = wnan_hash(addr) & (WNAN_POINT_COUNT - WNAN_PROBES);
    WnanPoint *oldest = &wnan_points[first], *empty = NULL;
    for (unsigned i = 0; i < WNAN_PROBES; ++i) {
        WnanPoint *p = &wnan_points[first + i];
        if (p->writer.kind && p->addr == addr) return p;
        if (!p->writer.kind) empty = p;
        else if (p->writer.t < oldest->writer.t) oldest = p;
    }
    return insert ? (empty ? empty : oldest) : NULL;
}

static uint32_t wnan_overlap_start(uint32_t addr) { return addr >= 3u ? addr - 3u : 0; }

static void wnan_mark_pages(uint32_t addr, bool add)
{
    uint32_t lo = wnan_overlap_start(addr), hi = addr + 3u;
    uint32_t first = lo >> 12, last = hi >> 12;
    for (uint32_t page = first; page <= last; ++page) {
        if (add) {
            ++wnan_page_counts[page];
            unsigned a = page == first ? (lo >> 6) & 63u : 0;
            unsigned b = page == last ? (hi >> 6) & 63u : 63u;
            uint64_t mask = (UINT64_C(1) << a) | (UINT64_C(1) << b);
            uint64_t old = __atomic_load_n(&pk_wnan_pages[page], __ATOMIC_RELAXED);
            if ((old & mask) != mask)
                __atomic_store_n(&pk_wnan_pages[page], old | mask, __ATOMIC_RELAXED);
        } else if (!--wnan_page_counts[page]) {
            __atomic_store_n(&pk_wnan_pages[page], 0, __ATOMIC_RELAXED);
        }
    }
}

static void wnan_remove(WnanPoint *p)
{
    wnan_mark_pages(p->addr, false);
    p->writer.kind = 0;
}

static void wnan_record(uint32_t addr, uint32_t bits, uint32_t src, WnanWriter *writer)
{
    if (!writer->t) writer->t = void_perf_now_ns();
    WnanPoint *p = wnan_slot(addr, true);
    if (p->writer.kind && p->addr != addr) wnan_remove(p);
    if (!p->writer.kind) wnan_mark_pages(addr, true);
    *p = (WnanPoint){*writer, addr, bits, src};
}

/* Check all dword starts, including unaligned and partial overlaps. A bulk
 * write on an unmarked page can skip straight to candidate low bytes. */
static void wnan_scan(uint32_t lo, uint64_t hi, uint32_t dst, uint32_t src,
                      WnanWriter *writer, bool look_for_ones)
{
    for (uint64_t at = lo; at < hi;) {
        uint64_t page_end = (at | 4095u) + 1u, end = page_end;
        if (end > hi) end = hi;
        uint64_t stripes = __atomic_load_n(&pk_wnan_pages[at >> 12], __ATOMIC_RELAXED);
        bool readable_page = look_for_ones && void_vm_readable((uint32_t)at, 1);
        if (!stripes && !readable_page) {
            at = end;
            continue;
        }
        uint64_t readable_end = end;
        if (readable_page && end > page_end - 3u && !void_vm_readable((uint32_t)page_end, 1))
            readable_end = page_end - 3u;
        for (; at < end; ++at) {
            bool marked = (stripes >> ((at >> 6) & 63u)) & 1u;
            if (!readable_page && !marked) {
                uint64_t next = (at | 63u) + 1u;
                at = (next < end ? next : end) - 1u;
                continue;
            }
            if (readable_page && !stripes && at + 32u <= readable_end) {
                const void *match = memchr((const void *)ADDR(at), 0xff, (size_t)(readable_end - at));
                if (!match) {
                    at = readable_end - 1u;
                    continue;
                }
                at = (uintptr_t)match - ADDR(0);
            }
            uint32_t addr = (uint32_t)at;
            if (readable_page && (at < readable_end || void_vm_readable(addr, 4))) {
                uint32_t bits = L32(addr);
                if (wnan_ones(bits)) {
                    uint64_t source = (uint64_t)src + at - dst;
                    uint32_t from = src != WNAN_NO_SOURCE && source < UINT32_MAX ? (uint32_t)source : WNAN_NO_SOURCE;
                    wnan_record(addr, bits, from, writer);
                    continue;
                }
            }
            if (marked) {
                WnanPoint *p = wnan_slot(addr, false);
                if (p) wnan_remove(p);
            }
        }
    }
}

/* One past the maximum address of a complete dword in the guest window. */
#define WNAN_END (UINT64_C(0x100000000) - 3u)

void pk_wnan_write(uint32_t addr, uint64_t size, uint32_t va, const char *host,
                   enum WnanKind kind, uint32_t src)
{
    if (!size || size > UINT64_C(0x100000000) - addr) return;
    int error = errno;
    uint64_t end = addr + size;
    WnanWriter writer = {0, host, va, pk_wtrace_guest_ret, kind};
    pthread_mutex_lock(&wnan_lock);
    wnan_scan(wnan_overlap_start(addr), end < WNAN_END ? end : WNAN_END, addr, src, &writer, true);
    pthread_mutex_unlock(&wnan_lock);
    errno = error;
}

void pk_wnan_fill(uint32_t addr, uint64_t size, uint32_t va, const char *host,
                  uint32_t value, unsigned width)
{
    if (!size || size > UINT64_C(0x100000000) - addr) return;
    uint32_t pattern = width == 1 ? (value & 0xffu) * 0x01010101u :
                       width == 2 ? (value & 0xffffu) * 0x00010001u : value;
    bool has_ones = wnan_ones(pattern) || pattern == 0xffffff7fu ||
                    pattern == 0xffff7fffu || pattern == 0xff7fffffu;
    int error = errno;
    uint64_t end = addr + size, scan_end = end < WNAN_END ? end : WNAN_END;
    WnanWriter writer = {0, host, va, pk_wtrace_guest_ret, WNAN_FILL};
    pthread_mutex_lock(&wnan_lock);
    if (size >= 4) {
        uint32_t interior_end = (uint32_t)(end - 3);
        wnan_scan(wnan_overlap_start(addr), addr, addr, WNAN_NO_SOURCE, &writer, true);
        wnan_scan(addr, interior_end, addr, WNAN_NO_SOURCE, &writer, false);
        wnan_scan(interior_end, scan_end, addr, WNAN_NO_SOURCE, &writer, true);
    } else wnan_scan(wnan_overlap_start(addr), scan_end, addr, WNAN_NO_SOURCE, &writer, true);
    if (has_ones) {
        if (!writer.t) writer.t = void_perf_now_ns();
        wnan_fills[wnan_fill_next] = (WnanFill){writer, end, addr, pattern};
        wnan_fill_next = (wnan_fill_next + 1) % WNAN_FILL_COUNT;
        if (wnan_fill_used < WNAN_FILL_COUNT) ++wnan_fill_used;
    }
    pthread_mutex_unlock(&wnan_lock);
    errno = error;
}

static WnanPoint wnan_lookup(uint32_t addr, uint32_t bits)
{
    WnanPoint *p = wnan_slot(addr, false);
    if (p) return p->bits == bits ? *p : (WnanPoint){0};
    for (unsigned n = 0; n < wnan_fill_used; ++n) {
        WnanFill *f = &wnan_fills[(wnan_fill_next - 1u - n) % WNAN_FILL_COUNT];
        if (addr < f->lo || (uint64_t)addr + 4u > f->hi) continue;
        unsigned shift = ((addr - f->lo) & 3u) * 8u;
        uint32_t value = (f->pattern >> shift) | (f->pattern << ((32u - shift) & 31u));
        if (value == bits) return (WnanPoint){f->writer, addr, bits, WNAN_NO_SOURCE};
    }
    return (WnanPoint){0};
}

/* An ordinary NaN at a site can precede its first all-ones operand. */
static bool wnan_first(uint32_t va, bool any, bool control_pending, bool control)
{
    enum { SEEN_SLOTS = 1024 };
    static uint64_t seen[2][SEEN_SLOTS];
    static unsigned count[2];
    unsigned n = count[any];
    unsigned total = count[0] + count[1];
    if (total >= WNAN_LIMIT || (any && n >= WNAN_ANY_LIMIT) ||
        (control_pending && !control && (total + 1 == WNAN_LIMIT || (!any && va == WNAN_CONTROL_VA))))
        return false;
    uint64_t key = (uint64_t)va + 1;
    unsigned slot = wnan_hash(va) % SEEN_SLOTS;
    while (seen[any][slot]) {
        if (seen[any][slot] == key) return false;
        slot = (slot + 1) % SEEN_SLOTS;
    }
    seen[any][slot] = key;
    count[any] = ++n;
    if (control) wnan_control_logged = true;
    if (++total == WNAN_LIMIT) __atomic_store_n(&pk_wnan_pending, 0, __ATOMIC_RELAXED);
    else if (any && n == WNAN_ANY_LIMIT)
        __atomic_fetch_and(&pk_wnan_pending, ~WNAN_ANY_PENDING, __ATOMIC_RELAXED);
    return true;
}

void pk_wnan_load(uint32_t va, uint32_t addr, uint64_t bits, unsigned width, uint16_t high)
{
    int error = errno;
    pthread_once(&wtrace_config_once, wtrace_config);
    bool any = width == 4 && !wnan_ones((uint32_t)bits);
    unsigned pending = any ? WNAN_ANY_PENDING : WNAN_ONES_PENDING;
    bool first = false;
    WnanPoint last = {0};
    if (__atomic_load_n(&pk_wnan_pending, __ATOMIC_RELAXED) & pending) {
        pthread_mutex_lock(&wnan_lock);
        bool control_pending = !wnan_control_logged &&
            (__atomic_load_n(&pk_wtrace_options, __ATOMIC_RELAXED) & WNAN_TEST_ON);
        bool control = control_pending && !any && va == WNAN_CONTROL_VA &&
            wnan_lookup(addr, (uint32_t)bits).writer.host == wnan_control_site;
        first = wnan_first(va, any, control_pending, control);
        if (first && !any) {
            last = wnan_lookup(addr, (uint32_t)bits);
            if (width >= 8) {
                WnanPoint upper = wnan_lookup(addr + 4u, (uint32_t)(bits >> 32));
                if (upper.writer.t > last.writer.t) last = upper;
            }
        }
        pthread_mutex_unlock(&wnan_lock);
    }
    if (first) {
        static const char *const kinds[] = {"none", "int", "x87", "sse", "fill", "copy", "host"};
        uint64_t t = void_perf_now_ns();
        char chain[220], raw[21], writer_va[9], src[9] = "-";
        uintptr_t lr[8];
        unsigned depth = pk_trace_frames(__builtin_frame_address(0), lr);
        pk_trace_chain(chain, sizeof chain, lr, depth);
        if (width == 10) snprintf(raw, sizeof raw, "%04X%016llX", high, (unsigned long long)bits);
        else snprintf(raw, sizeof raw, "%0*llX", (int)width * 2, (unsigned long long)bits);
        snprintf(writer_va, sizeof writer_va, "%08X", last.writer.va);
        if (last.writer.kind == WNAN_COPY && last.src != WNAN_NO_SOURCE)
            snprintf(src, sizeof src, "%08X", last.src);
        const char *name = last.writer.host ? last.writer.host : last.writer.kind ? writer_va : "none";
        void_log("[wnan] t_ns=%llu load=%08X addr=%08X bits=%s last=%s%s last_kind=%s "
                 "last_t_ns=%llu last_ret=%08X copy_src=%s ret=%08X chain=%s%s",
                 (unsigned long long)t, va, addr, raw,
                 last.writer.kind == WNAN_FILL ? "fill:" : "", name, kinds[last.writer.kind],
                 (unsigned long long)last.writer.t, last.writer.ret, src, pk_wtrace_guest_ret, chain,
                 any ? " kind=nanload-any" : "");
    }
    errno = error;
}

int pk_wnan_control_store(uint32_t addr, uint32_t *original)
{
    static bool used;
    if (__atomic_load_n(&used, __ATOMIC_RELAXED) || addr < 0xe4u) return 0;
    uint32_t body = addr - 0xe4u, bits = MEM32(addr);
    if ((bits & 0x7f800000u) == 0x7f800000u) return 0;
    pthread_mutex_lock(&wtrace_lock);
    size_t i = wtrace_lower_bound(body);
    bool take = !__atomic_load_n(&used, __ATOMIC_RELAXED) &&
        i < wtrace_bodies_count && wtrace_bodies[i].body == body && wtrace_bodies[i].live;
    if (take) __atomic_store_n(&used, true, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&wtrace_lock);
    if (!take) return 0;
    *original = bits;
    MEM32(addr) = UINT32_MAX;
    pk_wnan_after32(addr, UINT32_MAX, 0, wnan_control_site, WNAN_HOST, WNAN_NO_SOURCE);
    return 1;
}
