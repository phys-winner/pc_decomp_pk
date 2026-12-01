/* Host test for android/host/pk_hull_cache.h.

   Executes the cache helpers the convex cook uses: store, lookup, reset,
   eviction, and pk_hull_cache_serve. The allocator models Havok's flag-6
   header (magic 0x02345656, user size, flags, 0xDEADBEEF on free) and a
   per-block live count. It is not a shape refcount: each publish gets its
   own block, and the cache keeps no guest pointer.

   This file does not run qhull, does not enter pk_convex_cook, and does not
   link the guest VM. On-device hullcheck is what compares the replay with
   the lifted cook.
*/
#include "pk_hull_cache.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pk_hull_cache g;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local int tls_held;
static atomic_int g_lock_enters;
static atomic_int g_lock_exits;
static atomic_int g_depth_bad;
static int g_fails;

static void expect(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", msg);
        g_fails++;
    }
}

static void test_lock(void *ctx)
{
    pthread_mutex_lock((pthread_mutex_t *)ctx);
    tls_held++;
    atomic_fetch_add(&g_lock_enters, 1);
}

static void test_unlock(void *ctx)
{
    if (tls_held <= 0) atomic_fetch_add(&g_depth_bad, 1);
    else tls_held--;
    atomic_fetch_add(&g_lock_exits, 1);
    pthread_mutex_unlock((pthread_mutex_t *)ctx);
}

enum { HK_SLOTS = 32, HK_USER = 128 };

typedef struct hk_block {
    uint32_t magic;
    uint32_t user_size;
    uint32_t flags;
    uint32_t state;
    uint8_t user[HK_USER];
    int slot_used;
} hk_block;

static hk_block g_pool[HK_SLOTS];
static int g_free_ids[HK_SLOTS];
static int g_free_n;
static int g_live;
static int g_double_free;
static int g_bad_flags;
static int g_serve_fail_once;
static int g_in_cook;
static int g_cooks;
static int g_cook_allocs;
static int g_serve_allocs;
static int g_cook_fail;
static int g_cook_bad_size;
static int g_cook_salt;
static uint32_t g_last_flags;

static void reset_pool(void)
{
    memset(g_pool, 0, sizeof g_pool);
    g_free_n = 0;
    g_live = 0;
    g_double_free = 0;
    g_bad_flags = 0;
    g_serve_fail_once = 0;
    g_in_cook = 0;
    g_cooks = 0;
    g_cook_allocs = 0;
    g_serve_allocs = 0;
    g_cook_fail = 0;
    g_cook_bad_size = 0;
    g_cook_salt = 0;
    g_last_flags = 0;
}

static void fresh(void)
{
    pk_hull_cache_init(&g);
    g.lock = test_lock;
    g.unlock = test_unlock;
    g.lock_ctx = &g_mu;
    reset_pool();
}

static void snap(pk_hull_cache_stats *s)
{
    pk_hull_cache_copy_stats(&g, s);
}

static uint8_t *user_of(uint32_t id)
{
    return g_pool[id - 1].user;
}

static void hk_free(uint32_t id)
{
    hk_block *b;
    if (id == 0 || id > HK_SLOTS) {
        g_double_free++;
        return;
    }
    b = &g_pool[id - 1];
    if (b->state != 1) {
        g_double_free++;
        return;
    }
    b->state = 0xDEADBEEFu;
    b->magic = 0;
    memset(b->user, 0xDD, b->user_size ? b->user_size : HK_USER);
    if (g_live) g_live--;
    g_free_ids[g_free_n++] = (int)id - 1;
}

static int test_alloc(void *ctx, uint32_t nbytes, uint32_t flags, pk_hull_span *out)
{
    int id = -1;
    hk_block *b;
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (tls_held) atomic_fetch_add(&g_depth_bad, 1);
    g_last_flags = flags;
    if (flags != PK_HULL_ALLOC_FLAGS) {
        g_bad_flags++;
        return 0;
    }
    if (g_in_cook) g_cook_allocs++;
    else g_serve_allocs++;
    if (!g_in_cook && g_serve_fail_once) {
        g_serve_fail_once = 0;
        return 0;
    }
    if (nbytes == 0 || nbytes > HK_USER) return 0;
    if (g_free_n > 0) id = g_free_ids[--g_free_n];
    else {
        int i;
        for (i = 0; i < HK_SLOTS; i++) {
            if (!g_pool[i].slot_used) {
                id = i;
                g_pool[i].slot_used = 1;
                break;
            }
        }
    }
    if (id < 0) return 0;
    b = &g_pool[id];
    b->magic = 0x02345656u;
    b->user_size = nbytes;
    b->flags = flags;
    b->state = 1;
    memset(b->user, 0xCD, nbytes);
    g_live++;
    out->id = (uint32_t)id + 1u;
    out->bytes = b->user;
    out->size = nbytes;
    return 1;
}

static int test_cook(void *ctx, int32_t numpoints, const void *points, uint32_t point_bytes,
    int32_t *count, void **indices, uint32_t *index_bytes, uint32_t *guest_id)
{
    uint32_t h = 2166136261u;
    const uint8_t *bytes = (const uint8_t *)points;
    uint32_t i;
    int32_t n = 2;
    pk_hull_span span;
    uint32_t *dwords;
    int ok;
    (void)ctx;
    (void)numpoints;
    if (tls_held) atomic_fetch_add(&g_depth_bad, 1);
    g_cooks++;
    if (g_cook_fail) {
        g_cook_fail = 0;
        return 0;
    }
    for (i = 0; i < point_bytes; i++) h = h * 16777619u ^ bytes[i];
    h += (uint32_t)g_cook_salt;
    g_in_cook = 1;
    ok = test_alloc(NULL, g_cook_bad_size ? 8u : (uint32_t)n * 12u, PK_HULL_ALLOC_FLAGS, &span);
    g_in_cook = 0;
    if (!ok) return 0;
    if (!g_cook_bad_size) {
        dwords = (uint32_t *)span.bytes;
        for (i = 0; i < 6; i++) dwords[i] = h + i;
        *index_bytes = (uint32_t)n * 12u;
    } else {
        memset(span.bytes, 0xAB, 8);
        *index_bytes = 8;
    }
    *count = n;
    *indices = span.bytes;
    *guest_id = span.id;
    return 1;
}

static int serve_pts(int mode, uint32_t options, const void *points, int32_t numpoints,
    int32_t *count, uint32_t *guest, int *ran)
{
    return pk_hull_cache_serve(&g, mode, options, numpoints, points, (uint32_t)numpoints * 12u,
        test_cook, NULL, test_alloc, NULL, count, guest, ran);
}

static void fill4(uint8_t *dst, uint32_t tag)
{
    memset(dst, 0, 48);
    memcpy(dst, &tag, 4);
}

static void idx3(uint8_t *dst, uint32_t a, uint32_t b, uint32_t c)
{
    memcpy(dst, &a, 4);
    memcpy(dst + 4, &b, 4);
    memcpy(dst + 8, &c, 4);
}

static int lookup4(uint32_t options, const uint8_t *points, uint8_t *dst, int32_t *count)
{
    uint32_t n = 0;
    return pk_hull_cache_lookup(&g, options, 4, points, 48, count, dst, 12, &n) && n == 12;
}

static void test_hash_and_key_rules(void)
{
    uint8_t a[48], b[48], dummy = 0;
    uint8_t idx[12];
    pk_hull_cache_stats s;
    fresh();
    fill4(a, 1);
    memcpy(b, a, 48);
    expect(pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, a, 48) == pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, b, 48),
        "equal bytes hash equal");
    b[10] ^= 1;
    expect(pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, a, 48) != pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, b, 48),
        "one mutated byte changes the hash");
    memcpy(b, a + 12, 12);
    memcpy(b + 12, a, 12);
    memcpy(b + 24, a + 24, 24);
    expect(pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, a, 48) != pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, b, 48),
        "point order changes the hash");
    expect(pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, a, 48) != pk_hull_cache_hash(PK_HULL_OPTIONS_TAG + 1, 4, a, 48),
        "options tag changes the hash");
    idx3(idx, 1, 2, 3);
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 3, a, 36, 1, idx, 12), "numpoints 3 rejected");
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 16385, &dummy, 16385u * 12u, 1, idx, 12),
        "numpoints 16385 rejected");
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 47, 1, idx, 12), "short point span rejected");
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, NULL, 48, 1, idx, 12), "null points rejected");
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, idx, 8), "index size rejected");
    snap(&s);
    expect(s.entries == 0 && s.live_bytes == 0 && s.rejects >= 5, "rejects leave the table empty");
}

static void test_identity_mutation_order(void)
{
    uint8_t a[48], other[48], swapped[48], saved[24];
    int32_t count = 0;
    uint32_t id1 = 0, id2 = 0;
    int ran = 0;
    int cooks;
    fresh();
    fill4(a, 7);
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1, "first cook");
    expect(ran == 1 && g_cooks == 1 && g_serve_allocs == 0 && g_cook_allocs == 1, "miss cooks and does not hit-alloc");
    expect(count == 2 && id1 != 0, "miss returns the cook buffer");
    memcpy(saved, user_of(id1), 24);
    memcpy(other, a, 48);
    ran = 0;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, other, 4, &count, &id2, &ran) == 1, "equal bytes at a new address");
    expect(ran == 0 && g_cooks == 1 && g_serve_allocs == 1, "second address is a hit");
    expect(id2 != id1 && memcmp(user_of(id2), saved, 24) == 0, "hit bytes match and the block is new");
    memset(user_of(id1), 0xA5, 24);
    expect(memcmp(user_of(id2), saved, 24) == 0, "overwriting the first guest buffer leaves the hit");
    a[5] ^= 0x5A;
    cooks = g_cooks;
    ran = 0;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1 && ran == 1 && g_cooks == cooks + 1,
        "one mutated byte misses");
    a[5] ^= 0x5A;
    ran = 0;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1 && ran == 0 && g_cooks == cooks + 1,
        "restoring the byte hits");
    memcpy(swapped, a, 48);
    memcpy(swapped, a + 12, 12);
    memcpy(swapped + 12, a, 12);
    ran = 0;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, swapped, 4, &count, &id1, &ran) == 1 && ran == 1,
        "swapped point order misses");
    ran = 0;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG + 1, a, 4, &count, &id1, &ran) == 1 && ran == 1,
        "a different options tag misses");
    {
        uint8_t five[60];
        memset(five, 0, sizeof five);
        memcpy(five, a, 48);
        ran = 0;
        cooks = g_cooks;
        expect(serve_pts(1, PK_HULL_OPTIONS_TAG, five, 5, &count, &id1, &ran) == 1 && ran == 1 && g_cooks == cooks + 1,
            "a different point count misses");
    }
}

static void test_collisions(void)
{
    uint8_t a[48], b[48], c[48], da[12], db[12], out[12];
    int32_t count = 0;
    uint32_t n;
    uint64_t ha;
    int found = 0;
    fresh();
    fill4(a, 1);
    ha = pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, a, 48);
    for (n = 2; n < 200000; n++) {
        memset(b, 0, 48);
        memcpy(b, &n, 4);
        {
            uint64_t hb = pk_hull_cache_hash(PK_HULL_OPTIONS_TAG, 4, b, 48);
            if (hb != ha && ((uint32_t)hb & 511u) == ((uint32_t)ha & 511u)) {
                found = 1;
                break;
            }
        }
    }
    expect(found, "found two different keys in one bucket");
    idx3(da, 10, 11, 12);
    idx3(db, 20, 21, 22);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, da, 12), "store bucket A");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, db, 12), "store bucket B");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count) && count == 1 && memcmp(out, da, 12) == 0, "bucket A value");
    expect(lookup4(PK_HULL_OPTIONS_TAG, b, out, &count) && memcmp(out, db, 12) == 0, "bucket B value");

    fresh();
    fill4(a, 1);
    fill4(b, 2);
    fill4(c, 3);
    pk_hull_cache_debug_hash(&g, 1, 0xC0FFEEULL);
    idx3(da, 1, 1, 1);
    idx3(db, 2, 2, 2);
    idx3(out, 3, 3, 3);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, da, 12), "forced-hash A");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, db, 12), "forced-hash B");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, c, 48, 1, out, 12), "forced-hash C");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, da, &count) && da[0] == 1, "forced A distinguished by bytes");
    expect(lookup4(PK_HULL_OPTIONS_TAG, b, db, &count) && db[0] == 2, "forced B distinguished by bytes");
    pk_hull_cache_limits(&g, 3, PK_HULL_MAX_BYTES);
    {
        uint8_t d[48], dd[12];
        pk_hull_cache_stats s;
        fill4(d, 4);
        idx3(dd, 4, 4, 4);
        expect(lookup4(PK_HULL_OPTIONS_TAG, b, db, &count), "touch B");
        expect(lookup4(PK_HULL_OPTIONS_TAG, c, out, &count), "touch C");
        expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, d, 48, 1, dd, 12), "evict chain tail");
        expect(!pk_hull_cache_lookup(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, &count, da, 12, &n), "oldest chain node evicted");
        expect(lookup4(PK_HULL_OPTIONS_TAG, b, db, &count) && db[0] == 2, "chain survives unlinking the tail");
        expect(lookup4(PK_HULL_OPTIONS_TAG, c, out, &count) && out[0] == 3, "chain head survives");
        snap(&s);
        expect(s.entries == 3 && s.evictions >= 1, "chain eviction counted");
    }
    pk_hull_cache_debug_hash(&g, 0, 0);
    expect(!lookup4(PK_HULL_OPTIONS_TAG, b, db, &count), "debug hash does not match the real hash");
}

static void test_lru_and_caps(void)
{
    uint8_t a[48], b[48], c[96], ia[12], ib[12], ic[12], out[12];
    int32_t count = 0;
    uint32_t nbytes = 0;
    pk_hull_cache_stats s;
    fresh();
    pk_hull_cache_limits(&g, 2, PK_HULL_MAX_BYTES);
    fill4(a, 1);
    fill4(b, 2);
    fill4(c, 3);
    idx3(ia, 1, 0, 0);
    idx3(ib, 2, 0, 0);
    idx3(ic, 3, 0, 0);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, ia, 12), "lru A");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, ib, 12), "lru B");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count), "touch A so B is oldest");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, c, 48, 1, ic, 12), "lru C evicts B");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count) && out[0] == 1, "touched A stayed");
    expect(!lookup4(PK_HULL_OPTIONS_TAG, b, out, &count), "untouched B evicted");
    expect(lookup4(PK_HULL_OPTIONS_TAG, c, out, &count) && out[0] == 3, "C stored");
    snap(&s);
    expect(s.entries == 2 && s.live_bytes == 120 && s.evictions >= 1, "two entries, 60 bytes each");

    fresh();
    pk_hull_cache_limits(&g, PK_HULL_MAX_ENTRIES, 100);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, ia, 12), "byte-cap A");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, ib, 12), "byte-cap B evicts A");
    expect(!lookup4(PK_HULL_OPTIONS_TAG, a, out, &count), "A evicted by the byte cap");
    expect(lookup4(PK_HULL_OPTIONS_TAG, b, out, &count), "B fits alone");

    fresh();
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, ia, 12), "keep A");
    pk_hull_cache_limits(&g, PK_HULL_MAX_ENTRIES, 50);
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, ib, 12), "entry larger than the cap");
    snap(&s);
    expect(s.entries == 1 && s.rejects >= 1 && lookup4(PK_HULL_OPTIONS_TAG, a, out, &count),
        "oversize reject leaves the table");

    fresh();
    pk_hull_cache_limits(&g, PK_HULL_MAX_ENTRIES, 120);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, ia, 12), "small A");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, ib, 12), "small B fills 120");
    memset(c, 0x11, 96);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 8, c, 96, 1, ic, 12), "large entry evicts both");
    snap(&s);
    expect(s.entries == 1 && s.live_bytes == 108, "only the 108-byte entry remains");
    expect(!pk_hull_cache_lookup(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, &count, out, 12, &nbytes), "A gone");
    expect(pk_hull_cache_lookup(&g, PK_HULL_OPTIONS_TAG, 8, c, 96, &count, out, 12, &nbytes) && out[0] == 3,
        "large entry retrieved");
}

static void test_replace_fail_and_sentinels(void)
{
    uint8_t a[48], b[48], v1[12], v2[24], out[24];
    int32_t count = 0;
    uint32_t nbytes = 0;
    int32_t sent[3];
    pk_hull_cache_stats s;
    fresh();
    fill4(a, 9);
    fill4(b, 10);
    idx3(v1, 5, 6, 7);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "original value");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "identical replace");
    snap(&s);
    expect(s.stores == 1 && s.entries == 1, "identical bytes do not count as another store");
    memset(v2, 0, sizeof v2);
    idx3(v2, 8, 9, 10);
    pk_hull_cache_debug_fail_alloc(&g, 1);
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v2, 12), "replace malloc failure");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count) && memcmp(out, v1, 12) == 0, "old value kept");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v2, 12), "replace after malloc works");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count) && memcmp(out, v2, 12) == 0 && count == 1, "new value visible");

    fresh();
    pk_hull_cache_debug_fail_alloc(&g, 1);
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "key malloc failure");
    snap(&s);
    expect(s.entries == 0 && s.live_bytes == 0, "failed store takes no slot");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "store after the key failure");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count), "stored value looks up");

    fresh();
    pk_hull_cache_debug_fail_alloc_after(&g, 1, 1);
    expect(!pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "value malloc failure after the key");
    snap(&s);
    expect(s.entries == 0 && s.live_bytes == 0, "value failure takes no slot");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "store after the value failure");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count), "value after the failure looks up");

    fresh();
    pk_hull_cache_limits(&g, 8, 120);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, v1, 12), "cap A");
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, b, 48, 1, v1, 12), "cap B");
    memset(v2, 0x22, sizeof v2);
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 2, v2, 24), "grow A and evict B");
    expect(!lookup4(PK_HULL_OPTIONS_TAG, b, out, &count), "B evicted to fit the replacement");
    expect(pk_hull_cache_lookup(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, &count, out, 24, &nbytes) &&
        count == 2 && nbytes == 24 && memcmp(out, v2, 24) == 0, "grown value");
    snap(&s);
    expect(s.entries == 1 && s.live_bytes == 72, "48-byte key plus 24-byte value");

    fresh();
    sent[0] = -1;
    sent[1] = -2;
    sent[2] = -3;
    expect(pk_hull_cache_store(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, 1, sent, 12), "store raw point ids");
    expect(lookup4(PK_HULL_OPTIONS_TAG, a, out, &count) && memcmp(out, sent, 12) == 0, "negative qh_pointid values round-trip");
}

static void test_serve_modes_and_lifetime(void)
{
    uint8_t a[48], saved[24], poisoned[24];
    int32_t count = 0;
    uint32_t id1 = 0, id2 = 0, id3 = 0;
    int ran = 0;
    pk_hull_cache_stats before, after;
    hk_block *b;
    fresh();
    fill4(a, 42);
    expect(serve_pts(0, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1 && ran == 1, "mode 0 cooks");
    expect(serve_pts(0, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 1 && g_cooks == 2,
        "mode 0 cooks again");
    snap(&after);
    expect(after.entries == 0 && after.stores == 0, "mode 0 stores nothing");
    hk_free(id1);
    hk_free(id2);

    fresh();
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1 && ran == 1, "mode 1 miss");
    memcpy(saved, user_of(id1), 24);
    b = &g_pool[id1 - 1];
    expect(b->magic == 0x02345656u && b->flags == 6 && b->user_size == 24 && b->state == 1, "cook block header");
    memset(user_of(id1), 0xA5, 24);
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 0, "mode 1 hit");
    expect(g_cooks == 1 && g_serve_allocs == 1 && id2 != id1, "hit allocates a second block and does not cook");
    expect(memcmp(user_of(id2), saved, 24) == 0, "hit restores the bytes wiped in the first block");
    expect(g_pool[id2 - 1].magic == 0x02345656u && g_pool[id2 - 1].flags == 6, "hit block header");
    memcpy(poisoned, user_of(id2), 24);
    hk_free(id1);
    expect(g_pool[id1 - 1].state == 0xDEADBEEFu, "free stamps 0xDEADBEEF");
    expect(memcmp(user_of(id2), poisoned, 24) == 0 && g_live == 1, "freeing the first block leaves the second");
    {
        uint8_t looked[24];
        uint32_t nb = 0;
        expect(pk_hull_cache_lookup(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, &count, looked, 24, &nb) &&
            nb == 24 && memcmp(looked, saved, 24) == 0, "cache holds its own copy after the guest free");
    }
    hk_free(id1);
    expect(g_double_free == 1 && g_live == 1, "double-free is counted and does not drop the live block");
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id3, &ran) == 1 && ran == 0 && id3 == id1,
        "hit recycles the freed slot");
    expect(memcmp(user_of(id3), saved, 24) == 0, "recycled block is rewritten with the cached indices");
    expect(g_pool[id3 - 1].state == 1 && g_pool[id3 - 1].magic == 0x02345656u, "recycled header is live again");
    hk_free(id2);
    hk_free(id3);
    expect(g_live == 0 && g_bad_flags == 0 && g_last_flags == PK_HULL_ALLOC_FLAGS, "live returns to 0 and flags stay 6");

    fresh();
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1, "seed the cache");
    memcpy(saved, user_of(id1), 24);
    g_serve_fail_once = 1;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 1, "guest alloc failure falls back to cook");
    snap(&after);
    expect(after.fallbacks >= 1 && g_cooks == 2 && memcmp(user_of(id2), saved, 24) == 0, "fallback result matches");
    expect(after.entries == 1, "fallback does not drop the entry");
    hk_free(id1);
    hk_free(id2);

    fresh();
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1, "seed before host malloc failure");
    memcpy(saved, user_of(id1), 24);
    pk_hull_cache_debug_fail_alloc(&g, 1);
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 1 && g_cooks == 2,
        "host copy failure cooks again");
    snap(&after);
    expect(after.fallbacks >= 1 && after.entries == 1 && memcmp(user_of(id2), saved, 24) == 0,
        "result still correct after the host malloc failure");
    hk_free(id1);
    hk_free(id2);

    fresh();
    g_cook_fail = 1;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 0 && ran == 1, "cook failure");
    snap(&after);
    expect(after.failures == 1 && after.misses == 1 && after.entries == 0 && after.stores == 0, "failure is not stored");
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1, "later cook can store");
    snap(&after);
    expect(after.entries == 1 && after.stores == 1, "success after a failure is stored");
    hk_free(id1);

    fresh();
    g_cook_bad_size = 1;
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1 && ran == 1, "cook with a short index buffer");
    g_cook_bad_size = 0;
    snap(&after);
    expect(after.entries == 0 && after.rejects >= 1, "short index buffer is not stored");
    hk_free(id1);

    fresh();
    {
        uint8_t three[36];
        int cooks;
        memset(three, 1, sizeof three);
        cooks = g_cooks;
        expect(serve_pts(1, PK_HULL_OPTIONS_TAG, three, 3, &count, &id1, &ran) == 1 && ran == 1 && g_cooks == cooks + 1,
            "numpoints 3 still cooks");
        snap(&after);
        expect(after.entries == 0, "numpoints 3 is not cached");
        hk_free(id1);
    }

    fresh();
    ran = 1;
    expect(pk_hull_cache_serve(&g, 1, PK_HULL_OPTIONS_TAG, 4, a, 48, NULL, NULL, test_alloc, NULL,
        &count, &id1, &ran) == 0 && ran == 0 && g_cooks == 0, "null cook does not run");

    fresh();
    expect(serve_pts(2, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1 && ran == 1, "check mode cooks");
    expect(serve_pts(2, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 1 && g_cooks == 2, "check mode cooks again");
    snap(&after);
    expect(after.checks == 2 && after.compared == 1 && after.stores == 1 && after.mismatches == 0 && after.hits == 0, "matching check stores once and compares once");
    hk_free(id1);
    hk_free(id2);

    fresh();
    expect(serve_pts(2, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1, "check seed");
    g_cook_salt = 1;
    expect(serve_pts(2, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 1, "salted check cook");
    snap(&after);
    expect(after.checks == 2 && after.compared == 1 && after.mismatches == 1 && after.stores == 2, "mismatch counted and the new bytes stored");
    {
        uint8_t looked[24];
        uint32_t nb = 0;
        expect(pk_hull_cache_lookup(&g, PK_HULL_OPTIONS_TAG, 4, a, 48, &count, looked, 24, &nb) &&
            memcmp(looked, user_of(id2), 24) == 0, "lookup returns the replacement, not the old cook");
    }
    hk_free(id1);
    hk_free(id2);

    fresh();
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id1, &ran) == 1, "reset seed miss");
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id2, &ran) == 1 && ran == 0, "reset seed hit");
    memcpy(saved, user_of(id2), 24);
    snap(&before);
    pk_hull_cache_reset(&g);
    snap(&after);
    expect(before.hits == 1 && before.misses == 1 && after.hits == 1 && after.misses == 1, "reset keeps counters");
    expect(after.entries == 0 && after.live_bytes == 0, "reset drops host entries");
    expect(memcmp(user_of(id2), saved, 24) == 0 && g_pool[id2 - 1].state == 1, "reset does not free the guest block");
    expect(!lookup4(PK_HULL_OPTIONS_TAG, a, (uint8_t *)saved, &count), "reset key misses");
    expect(g.lock == test_lock && g.unlock == test_unlock, "reset keeps the lock callbacks");
    expect(serve_pts(1, PK_HULL_OPTIONS_TAG, a, 4, &count, &id3, &ran) == 1 && ran == 1, "after reset the next cook is a miss");
    hk_free(id1);
    hk_free(id2);
    hk_free(id3);
    expect(g_live == 0, "lifetime test returns every block");
}

typedef struct thread_arg { int id; int fails; } thread_arg;

static _Thread_local uint8_t tls_idx[16];
static void *g_leaks[512];
static atomic_int g_leak_n;
static atomic_int g_thread_bad_flags;
static atomic_int g_thread_cooks;

static int thread_cook(void *ctx, int32_t numpoints, const void *points, uint32_t point_bytes,
    int32_t *count, void **indices, uint32_t *index_bytes, uint32_t *guest_id)
{
    uint32_t h = 2166136261u;
    const uint8_t *bytes = (const uint8_t *)points;
    uint32_t i;
    uint32_t *d;
    (void)ctx;
    (void)numpoints;
    if (tls_held) atomic_fetch_add(&g_depth_bad, 1);
    atomic_fetch_add(&g_thread_cooks, 1);
    for (i = 0; i < point_bytes; i++) h = h * 16777619u ^ bytes[i];
    d = (uint32_t *)tls_idx;
    d[0] = h;
    d[1] = h ^ 1u;
    d[2] = h ^ 2u;
    *count = 1;
    *indices = tls_idx;
    *index_bytes = 12;
    *guest_id = 1;
    return 1;
}

static int thread_alloc(void *ctx, uint32_t nbytes, uint32_t flags, pk_hull_span *out)
{
    uint8_t *p;
    int slot;
    (void)ctx;
    if (tls_held) atomic_fetch_add(&g_depth_bad, 1);
    if (flags != PK_HULL_ALLOC_FLAGS) {
        atomic_fetch_add(&g_thread_bad_flags, 1);
        return 0;
    }
    p = (uint8_t *)malloc(nbytes ? nbytes : 1);
    if (!p) return 0;
    slot = atomic_fetch_add(&g_leak_n, 1);
    if (slot >= 0 && slot < 512) g_leaks[slot] = p;
    out->id = 1;
    out->bytes = p;
    out->size = nbytes;
    return 1;
}

static uint8_t g_shared[48];

static void *worker(void *arg)
{
    thread_arg *ta = (thread_arg *)arg;
    uint8_t mine[48];
    int i;
    memset(mine, 0, sizeof mine);
    mine[0] = (uint8_t)(ta->id + 1);
    for (i = 0; i < 40; i++) {
        int32_t count = 0;
        uint32_t guest = 0;
        int ran = 0;
        int ok = pk_hull_cache_serve(&g, 1, PK_HULL_OPTIONS_TAG, 4, mine, 48,
            thread_cook, NULL, thread_alloc, NULL, &count, &guest, &ran);
        if (!ok || count != 1) ta->fails++;
        ok = pk_hull_cache_serve(&g, 1, PK_HULL_OPTIONS_TAG, 4, g_shared, 48,
            thread_cook, NULL, thread_alloc, NULL, &count, &guest, &ran);
        if (!ok || count != 1) ta->fails++;
    }
    return NULL;
}

static void test_fpu_control_word(void)
{
    uint8_t a[48];
    int32_t count = 0;
    uint32_t id = 0;
    int ran = 0;
    int cooks;
    fresh();
    fill4(a, 11);
    expect(pk_hull_cache_options(0x027F) != pk_hull_cache_options(0x067F), "rounding changes the options word");
    expect(pk_hull_cache_options(0x027F) != pk_hull_cache_options(0x027E), "an exception mask changes the options word");
    expect(pk_hull_cache_options(0x027F) != pk_hull_cache_options((uint16_t)(0x027F ^ 0x0300)),
        "the precision field changes the options word");
    expect(pk_hull_cache_options(0x027F) == pk_hull_cache_options(0x027F), "the same control word is stable");
    expect((pk_hull_cache_options(0x027F) & 0xFFFFu) == (PK_HULL_OPTIONS_TAG & 0xFFFFu),
        "the command tag stays in the low half");
    expect(serve_pts(1, pk_hull_cache_options(0x027F), a, 4, &count, &id, &ran) == 1 && ran == 1, "cook under 0x027F");
    cooks = g_cooks;
    expect(serve_pts(1, pk_hull_cache_options(0x027F), a, 4, &count, &id, &ran) == 1 && ran == 0 && g_cooks == cooks,
        "the same control word hits");
    expect(serve_pts(1, pk_hull_cache_options(0x067F), a, 4, &count, &id, &ran) == 1 && ran == 1 && g_cooks == cooks + 1,
        "a different rounding mode misses");
    cooks = g_cooks;
    expect(serve_pts(1, pk_hull_cache_options(0x067F), a, 4, &count, &id, &ran) == 1 && ran == 0 && g_cooks == cooks,
        "that rounding mode then hits on its own");
    expect(serve_pts(1, pk_hull_cache_options((uint16_t)(0x027F ^ 0x0300)), a, 4, &count, &id, &ran) == 1 && ran == 1,
        "a precision-only control-word difference misses");
}

static void test_threads(void)
{
    pthread_t th[2];
    thread_arg args[2];
    pk_hull_cache_stats s;
    uint8_t out[12];
    int32_t count = 0;
    int i, nleaks;
    fresh();
    atomic_store(&g_thread_cooks, 0);
    atomic_store(&g_leak_n, 0);
    atomic_store(&g_thread_bad_flags, 0);
    memset(g_shared, 0, sizeof g_shared);
    g_shared[2] = 9;
    args[0].id = 0;
    args[1].id = 1;
    args[0].fails = 0;
    args[1].fails = 0;
    expect(pthread_create(&th[0], NULL, worker, &args[0]) == 0, "thread 0");
    expect(pthread_create(&th[1], NULL, worker, &args[1]) == 0, "thread 1");
    if (g_fails) return;
    pthread_join(th[0], NULL);
    pthread_join(th[1], NULL);
    expect(args[0].fails == 0 && args[1].fails == 0, "both threads got a count");
    snap(&s);
    expect(s.hits + s.misses == 160 && s.misses >= 3 && s.misses <= 4, "160 serves, one miss per distinct key");
    expect(s.entries == 3, "two private keys and one shared key");
    expect(atomic_load(&g_thread_cooks) == (int)s.misses, "each miss cooked once");
    expect(atomic_load(&g_thread_bad_flags) == 0, "threaded allocs used flag 6");
    {
        uint8_t mine[48];
        memset(mine, 0, sizeof mine);
        mine[0] = 1;
        expect(lookup4(PK_HULL_OPTIONS_TAG, mine, out, &count) && count == 1, "thread 0 key");
        mine[0] = 2;
        expect(lookup4(PK_HULL_OPTIONS_TAG, mine, out, &count) && count == 1, "thread 1 key");
        expect(lookup4(PK_HULL_OPTIONS_TAG, g_shared, out, &count) && count == 1, "shared key");
    }
    nleaks = atomic_load(&g_leak_n);
    if (nleaks > 512) nleaks = 512;
    for (i = 0; i < nleaks; i++) free(g_leaks[i]);
}

int main(void)
{
    test_hash_and_key_rules();
    test_identity_mutation_order();
    test_collisions();
    test_lru_and_caps();
    test_replace_fail_and_sentinels();
    test_serve_modes_and_lifetime();
    test_fpu_control_word();
    test_threads();
    expect(atomic_load(&g_depth_bad) == 0, "cook and alloc run without this thread holding the cache lock");
    expect(atomic_load(&g_lock_enters) == atomic_load(&g_lock_exits) && atomic_load(&g_lock_enters) > 0,
        "lock and unlock are paired");
    if (g_fails) {
        fprintf(stderr, "%d failed\n", g_fails);
        return 1;
    }
    printf("pk_hull_cache: ok (helpers only, qhull not run)\n");
    return 0;
}
