/* Host copy of the index buffer sub_1023FD80 returns.
 *
 * sub_1023FD80 cooks "qhull Qt Pp W1e-7 E1e-7" and, on success, allocates
 * count*12 bytes (Havok thread memory, vtable slot 0, flag 6) of qh_pointid
 * integers. The caller copies them and frees that buffer. qhT and qhmem are
 * wiped before the function returns, so the only reusable output is those
 * integers. A hit allocates a fresh guest buffer and copies the host bytes
 * into it. It does not retain the guest pointer, does not touch qhull globals,
 * and does not share a shape object.
 *
 * The key is numpoints, the exact packed xyz bytes (order included), and an
 * options tag for dim / ismalloc / the command. Equal bytes at another address
 * hit. A different byte, count, or tag misses. Failures are not stored.
 * The helpers are not thread-safe. pk_convex_cook locks around the table and
 * drops the lock across qhull and the guest allocator.
 */
#ifndef PK_HULL_CACHE_H
#define PK_HULL_CACHE_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Bump if the hooked command, dim, or ismalloc stops being the constants in
 * pk_convex_cook. sub_1023FEB0 ("qhull n ...") is a different function and
 * must not use this tag. The low 16 bits are that tag. The high 16 bits are
 * the caller's full g_fpu_cw (pk_hull_cache_options). */
#define PK_HULL_OPTIONS_TAG 0x51315401u
#define PK_HULL_ALLOC_FLAGS 6u

/* pk_hull_build clears only the x87 precision field for qh_new_qhull and then
 * restores the caller's control word, so rounding and exception masks still
 * change a miss. The whole word is part of the key, including the precision
 * field: two words that differ only there miss instead of replaying a cook
 * that observed a different word. */
static uint32_t pk_hull_cache_options(uint16_t fpu_cw)
{
    return ((uint32_t)fpu_cw << 16) | (PK_HULL_OPTIONS_TAG & 0xFFFFu);
}

enum {
    PK_HULL_MAX_ENTRIES = 512,
    PK_HULL_BUCKETS = 512,
    PK_HULL_MAX_BYTES = 4u * 1024u * 1024u,
    PK_HULL_MAX_ENTRY = 1024u * 1024u
};

typedef struct pk_hull_cache_stats {
    uint64_t hits;
    uint64_t misses;
    uint64_t stores;
    uint64_t failures;
    uint64_t fallbacks;
    uint64_t evictions;
    uint64_t mismatches;
    uint64_t rejects;
    uint64_t checks;
    uint64_t compared;
    uint32_t entries;
    uint32_t live_bytes;
} pk_hull_cache_stats;

typedef struct pk_hull_span {
    uint32_t id;
    void *bytes;
    uint32_t size;
} pk_hull_span;

/* Return 1 and a writable user block of at least nbytes. flags is the Havok
 * memory class (6 on this path). Return 0 to force a qhull fallback. Must not
 * call back into this cache. */
typedef int (*pk_hull_alloc_fn)(void *ctx, uint32_t nbytes, uint32_t flags, pk_hull_span *out);

/* Stand-in for sub_1023FD80_lifted. On success the index bytes stay valid
 * until serve returns; serve copies them before returning. guest_id is the
 * buffer the caller already owns (the miss path returns it as-is). */
typedef int (*pk_hull_cook_fn)(void *ctx, int32_t numpoints, const void *points, uint32_t point_bytes,
    int32_t *count, void **indices, uint32_t *index_bytes, uint32_t *guest_id);

typedef struct pk_hull_entry {
    uint64_t hash;
    uint64_t stamp;
    uint32_t options;
    int32_t numpoints;
    int32_t count;
    uint32_t key_bytes;
    uint32_t val_bytes;
    uint8_t *key;
    uint8_t *val;
    int32_t chain;
    int32_t bucket;
    int live;
} pk_hull_entry;

typedef struct pk_hull_cache {
    pk_hull_entry ent[PK_HULL_MAX_ENTRIES];
    int32_t buckets[PK_HULL_BUCKETS];
    int32_t free_head;
    uint32_t live_entries;
    uint32_t live_bytes;
    uint32_t max_entries;
    uint32_t max_bytes;
    uint64_t tick;
    uint64_t hits, misses, stores, failures, fallbacks, evictions, mismatches, rejects, checks, compared;
    int debug_hash_on;
    uint64_t debug_hash;
    int pass_alloc;
    int fail_alloc;
    void (*lock)(void *);
    void (*unlock)(void *);
    void *lock_ctx;
    int ready;
} pk_hull_cache;

static uint64_t pk_hull_cache_hash(uint32_t options, int32_t numpoints,
    const void *points, uint32_t point_bytes)
{
    uint64_t h = 14695981039346656037ull;
    const uint8_t *bytes = (const uint8_t *)points;
    uint8_t hdr[8];
    uint32_t i;
    memcpy(hdr, &options, 4);
    memcpy(hdr + 4, &numpoints, 4);
    for (i = 0; i < 8; i++) {
        h ^= hdr[i];
        h *= 1099511628211ull;
    }
    for (i = 0; i < point_bytes; i++) {
        h ^= bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void pk_hull_cache_init(pk_hull_cache *c)
{
    uint32_t i;
    memset(c, 0, sizeof *c);
    for (i = 0; i < PK_HULL_BUCKETS; i++) c->buckets[i] = -1;
    for (i = 0; i < PK_HULL_MAX_ENTRIES; i++) {
        c->ent[i].chain = (int32_t)i + 1;
        c->ent[i].bucket = -1;
    }
    c->ent[PK_HULL_MAX_ENTRIES - 1].chain = -1;
    c->free_head = 0;
    c->max_entries = PK_HULL_MAX_ENTRIES;
    c->max_bytes = PK_HULL_MAX_BYTES;
    c->ready = 1;
}

static void pk_hull_cache_limits(pk_hull_cache *c, uint32_t max_entries, uint32_t max_bytes)
{
    if (!max_entries || max_entries > PK_HULL_MAX_ENTRIES) max_entries = PK_HULL_MAX_ENTRIES;
    if (!max_bytes) max_bytes = PK_HULL_MAX_BYTES;
    c->max_entries = max_entries;
    c->max_bytes = max_bytes;
}

static void pk_hull_cache_copy_stats(const pk_hull_cache *c, pk_hull_cache_stats *s)
{
    s->hits = c->hits;
    s->misses = c->misses;
    s->stores = c->stores;
    s->failures = c->failures;
    s->fallbacks = c->fallbacks;
    s->evictions = c->evictions;
    s->mismatches = c->mismatches;
    s->rejects = c->rejects;
    s->checks = c->checks;
    s->compared = c->compared;
    s->entries = c->live_entries;
    s->live_bytes = c->live_bytes;
}

static void pk_hull_cache_debug_hash(pk_hull_cache *c, int armed, uint64_t hash)
{
    c->debug_hash_on = armed ? 1 : 0;
    c->debug_hash = hash;
}

static void pk_hull_cache_debug_fail_alloc(pk_hull_cache *c, int n)
{
    c->pass_alloc = 0;
    c->fail_alloc = n > 0 ? n : 0;
}

/* Let the next `pass` internal mallocs succeed, then fail the next `n`. */
static void pk_hull_cache_debug_fail_alloc_after(pk_hull_cache *c, int pass, int n)
{
    c->pass_alloc = pass > 0 ? pass : 0;
    c->fail_alloc = n > 0 ? n : 0;
}

static void *pk_hull_cache_alloc(pk_hull_cache *c, size_t n)
{
    if (c->pass_alloc > 0) {
        c->pass_alloc--;
        return malloc(n);
    }
    if (c->fail_alloc > 0) {
        c->fail_alloc--;
        return NULL;
    }
    return malloc(n);
}

static void pk_hull_cache_lock(pk_hull_cache *c)
{
    if (c->lock) c->lock(c->lock_ctx);
}

static void pk_hull_cache_unlock(pk_hull_cache *c)
{
    if (c->unlock) c->unlock(c->lock_ctx);
}

static uint64_t pk_hull_cache_key_hash(pk_hull_cache *c, uint32_t options, int32_t numpoints,
    const void *points, uint32_t point_bytes)
{
    if (c->debug_hash_on) return c->debug_hash;
    return pk_hull_cache_hash(options, numpoints, points, point_bytes);
}

static int pk_hull_cache_key_ok(int32_t numpoints, uint32_t point_bytes)
{
    if (numpoints < 4 || numpoints > 16384) return 0;
    return point_bytes == (uint32_t)numpoints * 12u;
}

static void pk_hull_cache_unlink(pk_hull_cache *c, int32_t idx)
{
    pk_hull_entry *e = &c->ent[idx];
    int32_t b = e->bucket;
    int32_t *pp;
    if (b < 0 || (uint32_t)b >= PK_HULL_BUCKETS) return;
    pp = &c->buckets[b];
    while (*pp >= 0 && *pp != idx) pp = &c->ent[*pp].chain;
    if (*pp == idx) *pp = e->chain;
    e->bucket = -1;
}

static void pk_hull_cache_destroy(pk_hull_cache *c, int32_t idx)
{
    pk_hull_entry *e = &c->ent[idx];
    uint32_t bytes = e->key_bytes + e->val_bytes;
    pk_hull_cache_unlink(c, idx);
    if (e->key) {
        memset(e->key, 0xDD, e->key_bytes);
        free(e->key);
    }
    if (e->val) {
        memset(e->val, 0xDD, e->val_bytes);
        free(e->val);
    }
    if (c->live_bytes >= bytes) c->live_bytes -= bytes;
    else c->live_bytes = 0;
    if (c->live_entries) c->live_entries--;
    memset(e, 0, sizeof *e);
    e->bucket = -1;
    e->chain = c->free_head;
    c->free_head = idx;
}

static void pk_hull_cache_reset(pk_hull_cache *c)
{
    uint32_t i, max_entries, max_bytes;
    void (*lock)(void *) = c->lock;
    void (*unlock)(void *) = c->unlock;
    void *lock_ctx = c->lock_ctx;
    pk_hull_cache_stats saved;
    pk_hull_cache_copy_stats(c, &saved);
    for (i = 0; i < PK_HULL_MAX_ENTRIES; i++) {
        if (c->ent[i].live) pk_hull_cache_destroy(c, (int32_t)i);
    }
    max_entries = c->max_entries;
    max_bytes = c->max_bytes;
    pk_hull_cache_init(c);
    c->lock = lock;
    c->unlock = unlock;
    c->lock_ctx = lock_ctx;
    c->max_entries = max_entries ? max_entries : PK_HULL_MAX_ENTRIES;
    c->max_bytes = max_bytes ? max_bytes : PK_HULL_MAX_BYTES;
    c->hits = saved.hits;
    c->misses = saved.misses;
    c->stores = saved.stores;
    c->failures = saved.failures;
    c->fallbacks = saved.fallbacks;
    c->evictions = saved.evictions;
    c->mismatches = saved.mismatches;
    c->rejects = saved.rejects;
    c->checks = saved.checks;
    c->compared = saved.compared;
}

static int32_t pk_hull_cache_find(pk_hull_cache *c, uint32_t options, int32_t numpoints,
    const void *points, uint32_t point_bytes)
{
    uint64_t h;
    uint32_t b;
    int32_t i;
    if (!pk_hull_cache_key_ok(numpoints, point_bytes) || !points) return -1;
    h = pk_hull_cache_key_hash(c, options, numpoints, points, point_bytes);
    b = (uint32_t)h & (PK_HULL_BUCKETS - 1u);
    for (i = c->buckets[b]; i >= 0; i = c->ent[i].chain) {
        pk_hull_entry *e = &c->ent[i];
        if (!e->live || e->hash != h || e->options != options || e->numpoints != numpoints) continue;
        if (e->key_bytes == point_bytes && e->key && memcmp(e->key, points, point_bytes) == 0) return i;
    }
    return -1;
}

static int pk_hull_cache_evict(pk_hull_cache *c, int32_t except_idx)
{
    uint32_t i;
    int32_t oldest = -1;
    uint64_t stamp = UINT64_MAX;
    for (i = 0; i < PK_HULL_MAX_ENTRIES; i++) {
        pk_hull_entry *e = &c->ent[i];
        if (!e->live || (int32_t)i == except_idx) continue;
        if (oldest < 0 || e->stamp < stamp) {
            oldest = (int32_t)i;
            stamp = e->stamp;
        }
    }
    if (oldest < 0) return 0;
    pk_hull_cache_destroy(c, oldest);
    c->evictions++;
    return 1;
}

/* Insert or replace. Caller has already validated the key. Returns 1 when the
 * value is in the table. A malloc failure leaves the previous entries in place. */
static int pk_hull_cache_put(pk_hull_cache *c, uint32_t options, int32_t numpoints,
    const void *points, uint32_t point_bytes, int32_t count, const void *indices, uint32_t index_bytes)
{
    uint32_t need, have;
    int32_t idx;
    uint8_t *key = NULL;
    uint8_t *val = NULL;
    uint64_t h;
    uint32_t b;
    pk_hull_entry *e;
    if (count <= 0 || (uint32_t)count > (UINT32_MAX / 12u) || !indices ||
        index_bytes != (uint32_t)count * 12u) {
        c->rejects++;
        return 0;
    }
    if (index_bytes > PK_HULL_MAX_ENTRY || point_bytes > PK_HULL_MAX_ENTRY) {
        c->rejects++;
        return 0;
    }
    need = point_bytes + index_bytes;
    if (need > c->max_bytes || need > PK_HULL_MAX_ENTRY) {
        c->rejects++;
        return 0;
    }
    idx = pk_hull_cache_find(c, options, numpoints, points, point_bytes);
    if (idx >= 0) {
        e = &c->ent[idx];
        if (e->val_bytes == index_bytes && e->count == count && e->val &&
            memcmp(e->val, indices, index_bytes) == 0) {
            e->stamp = ++c->tick;
            return 1;
        }
        val = (uint8_t *)pk_hull_cache_alloc(c, index_bytes);
        if (!val) {
            c->rejects++;
            return 0;
        }
        have = e->key_bytes + e->val_bytes;
        for (;;) {
            uint32_t others = c->live_bytes > have ? c->live_bytes - have : 0;
            if ((uint64_t)others + need <= c->max_bytes) break;
            if (!pk_hull_cache_evict(c, idx)) {
                free(val);
                c->rejects++;
                return 0;
            }
        }
        memcpy(val, indices, index_bytes);
        e = &c->ent[idx];
        if (e->val) {
            memset(e->val, 0xDD, e->val_bytes);
            free(e->val);
        }
        {
            uint32_t others = c->live_bytes > have ? c->live_bytes - have : 0;
            c->live_bytes = others + need;
        }
        e->val = val;
        e->val_bytes = index_bytes;
        e->count = count;
        e->stamp = ++c->tick;
        c->stores++;
        return 1;
    }
    key = (uint8_t *)pk_hull_cache_alloc(c, point_bytes);
    val = key ? (uint8_t *)pk_hull_cache_alloc(c, index_bytes) : NULL;
    if (!key || !val) {
        free(key);
        free(val);
        c->rejects++;
        return 0;
    }
    while (c->live_entries >= c->max_entries ||
           (uint64_t)c->live_bytes + need > c->max_bytes) {
        if (!pk_hull_cache_evict(c, -1)) {
            free(key);
            free(val);
            c->rejects++;
            return 0;
        }
    }
    if (c->free_head < 0) {
        free(key);
        free(val);
        c->rejects++;
        return 0;
    }
    idx = c->free_head;
    e = &c->ent[idx];
    c->free_head = e->chain;
    memcpy(key, points, point_bytes);
    memcpy(val, indices, index_bytes);
    h = pk_hull_cache_key_hash(c, options, numpoints, points, point_bytes);
    b = (uint32_t)h & (PK_HULL_BUCKETS - 1u);
    memset(e, 0, sizeof *e);
    e->hash = h;
    e->stamp = ++c->tick;
    e->options = options;
    e->numpoints = numpoints;
    e->count = count;
    e->key_bytes = point_bytes;
    e->val_bytes = index_bytes;
    e->key = key;
    e->val = val;
    e->live = 1;
    e->bucket = (int32_t)b;
    e->chain = c->buckets[b];
    c->buckets[b] = idx;
    c->live_entries++;
    c->live_bytes += need;
    c->stores++;
    return 1;
}

static int pk_hull_cache_store(pk_hull_cache *c, uint32_t options, int32_t numpoints,
    const void *points, uint32_t point_bytes, int32_t count, const void *indices, uint32_t index_bytes)
{
    if (!c->ready) pk_hull_cache_init(c);
    if (!pk_hull_cache_key_ok(numpoints, point_bytes) || !points) {
        c->rejects++;
        return 0;
    }
    return pk_hull_cache_put(c, options, numpoints, points, point_bytes, count, indices, index_bytes);
}

static int pk_hull_cache_lookup(pk_hull_cache *c, uint32_t options, int32_t numpoints,
    const void *points, uint32_t point_bytes, int32_t *count, void *dst, uint32_t dst_cap, uint32_t *out_bytes)
{
    int32_t idx;
    pk_hull_entry *e;
    if (!c->ready) return 0;
    idx = pk_hull_cache_find(c, options, numpoints, points, point_bytes);
    if (idx < 0) return 0;
    e = &c->ent[idx];
    if (dst_cap < e->val_bytes || !dst) return 0;
    memcpy(dst, e->val, e->val_bytes);
    *count = e->count;
    if (out_bytes) *out_bytes = e->val_bytes;
    e->stamp = ++c->tick;
    return 1;
}

static int pk_hull_cache_serve(pk_hull_cache *c, int mode, uint32_t options,
    int32_t numpoints, const void *points, uint32_t point_bytes,
    pk_hull_cook_fn cook, void *cook_ctx, pk_hull_alloc_fn alloc, void *alloc_ctx,
    int32_t *out_count, uint32_t *out_guest, int *ran_cook)
{
    int32_t found = -1;
    int32_t count = 0;
    uint32_t nbytes = 0;
    uint8_t *tmp = NULL;
    uint8_t *old = NULL;
    uint32_t old_n = 0;
    int32_t old_count = 0;
    int ok;
    void *indices = NULL;
    uint32_t guest = 0;
    pk_hull_span span;

    if (!c->ready) pk_hull_cache_init(c);
    *ran_cook = 0;
    *out_count = 0;
    *out_guest = 0;
    if (!cook) return 0;
    if (mode != 1 && mode != 2) mode = 0;
    if (!pk_hull_cache_key_ok(numpoints, point_bytes) || !points) mode = 0;

    if (mode == 1 && alloc) {
        pk_hull_cache_lock(c);
        found = pk_hull_cache_find(c, options, numpoints, points, point_bytes);
        if (found >= 0) {
            pk_hull_entry *e = &c->ent[found];
            tmp = (uint8_t *)pk_hull_cache_alloc(c, e->val_bytes);
            if (tmp) {
                memcpy(tmp, e->val, e->val_bytes);
                count = e->count;
                nbytes = e->val_bytes;
                e->stamp = ++c->tick;
            } else {
                c->fallbacks++;
                found = -1;
            }
        }
        pk_hull_cache_unlock(c);
        if (tmp) {
            memset(&span, 0, sizeof span);
            if (alloc(alloc_ctx, nbytes, PK_HULL_ALLOC_FLAGS, &span) && span.bytes && span.size >= nbytes) {
                memcpy(span.bytes, tmp, nbytes);
                free(tmp);
                pk_hull_cache_lock(c);
                c->hits++;
                pk_hull_cache_unlock(c);
                *out_count = count;
                *out_guest = span.id;
                return 1;
            }
            free(tmp);
            tmp = NULL;
            pk_hull_cache_lock(c);
            c->fallbacks++;
            pk_hull_cache_unlock(c);
        }
    } else if (mode == 2) {
        pk_hull_cache_lock(c);
        found = pk_hull_cache_find(c, options, numpoints, points, point_bytes);
        if (found >= 0) {
            pk_hull_entry *e = &c->ent[found];
            old = (uint8_t *)pk_hull_cache_alloc(c, e->val_bytes);
            if (old) {
                memcpy(old, e->val, e->val_bytes);
                old_n = e->val_bytes;
                old_count = e->count;
            }
        }
        pk_hull_cache_unlock(c);
    }

    ok = cook(cook_ctx, numpoints, points, point_bytes, &count, &indices, &nbytes, &guest);
    *ran_cook = 1;
    if (!ok) {
        free(old);
        pk_hull_cache_lock(c);
        c->failures++;
        if (mode == 1) c->misses++;
        if (mode == 2) c->checks++;
        pk_hull_cache_unlock(c);
        return 0;
    }
    *out_count = count;
    *out_guest = guest;
    if (mode == 0) {
        free(old);
        return 1;
    }
    pk_hull_cache_lock(c);
    if (mode == 1) c->misses++;
    if (mode == 2) {
        c->checks++;
        if (old) {
            c->compared++;
            if (old_n != nbytes || old_count != count || !indices || memcmp(old, indices, old_n) != 0)
                c->mismatches++;
        }
    }
    if (nbytes != (uint32_t)count * 12u || !indices)
        c->rejects++;
    else
        pk_hull_cache_put(c, options, numpoints, points, point_bytes, count, indices, nbytes);
    pk_hull_cache_unlock(c);
    free(old);
    return 1;
}

#endif
