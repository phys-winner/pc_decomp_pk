/* Drives android/host/pk_zlib.c. The assertions call the shipped core, not a
 * second inflater. Vectors come from the same zlib the core links. */
#include "../android/host/pk_zlib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static int failures;

static void expect(int condition, const char *name)
{
    if (condition) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    ++failures;
}

static void fill_pattern(uint8_t *p, uint32_t n, uint32_t seed)
{
    uint32_t x = seed ? seed : 1u;
    for (uint32_t i = 0; i < n; ++i) {
        x = x * 1664525u + 1013904223u;
        p[i] = (uint8_t)(x >> 24);
    }
}

static int deflate_raw(const uint8_t *src, uint32_t n, uint8_t **dst, uint32_t *dst_len)
{
    uLong bound = compressBound(n) + 64;
    uint8_t *buf = malloc(bound);
    if (!buf) return 0;
    z_stream s;
    memset(&s, 0, sizeof s);
    if (deflateInit2(&s, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        free(buf);
        return 0;
    }
    s.next_in = (Bytef *)src;
    s.avail_in = n;
    s.next_out = buf;
    s.avail_out = (uInt)bound;
    int rc = deflate(&s, Z_FINISH);
    *dst_len = (uint32_t)s.total_out;
    deflateEnd(&s);
    if (rc != Z_STREAM_END) {
        free(buf);
        return 0;
    }
    *dst = buf;
    return 1;
}

static int zlib_wrap(const uint8_t *src, uint32_t n, uint8_t **dst, uint32_t *dst_len)
{
    uLongf cap = compressBound(n);
    uint8_t *buf = malloc(cap);
    if (!buf) return 0;
    if (compress(buf, &cap, src, n) != Z_OK) {
        free(buf);
        return 0;
    }
    *dst = buf;
    *dst_len = (uint32_t)cap;
    return 1;
}

static void end_ok(uint32_t *z, const char *name)
{
    int code = 99;
    expect(pk_z_end(z, &code) == 1 && code == Z_OK, name);
    expect(z[PK_Z_STATE] == 0 && z[PK_Z_RESERVED] == 0 && z[PK_Z_MSG] == 0, "end clears handle");
}

static void test_wrapped_roundtrip(void)
{
    const uint32_t n = 256 * 1024;
    uint8_t *raw = malloc(n);
    fill_pattern(raw, n, 0xC0FFEE);
    uint8_t *comp = NULL;
    uint32_t comp_len = 0;
    expect(zlib_wrap(raw, n, &comp, &comp_len), "compress wrapped");
    uint8_t *out = malloc(n);
    memset(out, 0xA5, n);
    uint32_t z[PK_Z_WORDS];
    memset(z, 0, sizeof z);
    z[PK_Z_OPAQUE] = 0xABCD;
    int code = 0;
    expect(pk_z_init2(z, 15, 1, &code) == 1 && code == Z_OK, "init window 15");
    expect(z[PK_Z_RESERVED] == PK_Z_MAGIC && z[PK_Z_STATE] != 0, "cookie and handle");
    expect(z[PK_Z_OPAQUE] == 0xABCD && z[PK_Z_ZALLOC] == 0 && z[PK_Z_ZFREE] == 0, "allocators stay");
    expect(z[PK_Z_MSG] == 0, "msg stays 0");
    z[PK_Z_NEXT_IN] = 0x1000;
    z[PK_Z_AVAIL_IN] = comp_len;
    z[PK_Z_NEXT_OUT] = 0x800000;
    z[PK_Z_AVAIL_OUT] = n;
    expect(pk_z_inflate(z, Z_FINISH, comp, out, &code) == 1 && code == Z_STREAM_END, "finish wrapped");
    expect(z[PK_Z_TOTAL_OUT] == n && z[PK_Z_AVAIL_IN] == 0, "totals");
    expect(z[PK_Z_NEXT_IN] == 0x1000 + comp_len, "next_in advanced");
    expect(z[PK_Z_NEXT_OUT] == 0x800000 + n, "next_out advanced");
    expect(memcmp(out, raw, n) == 0, "wrapped bytes");
    expect(z[PK_Z_MSG] == 0, "msg stays 0 after inflate");
    end_ok(z, "end wrapped");
    expect(pk_z_slots_live() == 0, "slot released");
    free(raw);
    free(comp);
    free(out);
}

static int pump(uint32_t *z, const uint8_t *src, uint32_t src_len, uint8_t *dst, uint32_t dst_cap, uint32_t *produced)
{
    const uint8_t *ip = src;
    uint32_t left = src_len;
    uint8_t *op = dst;
    uint32_t space = dst_cap;
    const uint8_t *cur_in = src;
    uint8_t *cur_out = dst;
    z[PK_Z_AVAIL_IN] = 0;
    z[PK_Z_AVAIL_OUT] = 0;
    for (int guard = 0; guard < 1000000; ++guard) {
        if (z[PK_Z_AVAIL_IN] == 0 && left) {
            uint32_t n = left > 64 ? 64 : left;
            z[PK_Z_NEXT_IN] = 0x1000;
            z[PK_Z_AVAIL_IN] = n;
            cur_in = ip;
            ip += n;
            left -= n;
        }
        if (z[PK_Z_AVAIL_OUT] == 0) {
            if (!space) return -100;
            uint32_t n = space > 96 ? 96 : space;
            z[PK_Z_NEXT_OUT] = 0x8000;
            z[PK_Z_AVAIL_OUT] = n;
            cur_out = op;
        }
        int flush = (left == 0 && z[PK_Z_AVAIL_IN] == 0) ? Z_FINISH : Z_SYNC_FLUSH;
        uint32_t ain = z[PK_Z_AVAIL_IN];
        uint32_t aout = z[PK_Z_AVAIL_OUT];
        int code = 0;
        if (!pk_z_inflate(z, flush, cur_in, cur_out, &code)) return -1;
        uint32_t cin = ain - z[PK_Z_AVAIL_IN];
        uint32_t cout = aout - z[PK_Z_AVAIL_OUT];
        cur_in += cin;
        cur_out += cout;
        op += cout;
        space -= cout;
        if (code == Z_STREAM_END) {
            *produced = dst_cap - space;
            return 0;
        }
        if (code != Z_OK && code != Z_BUF_ERROR) return code;
    }
    return -2;
}

static void test_raw_chunks(void)
{
    const uint32_t n = 64 * 1024;
    uint8_t *raw = malloc(n);
    fill_pattern(raw, n, 99);
    uint8_t *comp = NULL;
    uint32_t comp_len = 0;
    expect(deflate_raw(raw, n, &comp, &comp_len), "deflate raw");
    uint8_t *out = malloc(n + 64);
    uint32_t z[PK_Z_WORDS];
    memset(z, 0, sizeof z);
    int code = 0;
    expect(pk_z_init2(z, -15, 1, &code) == 1 && code == Z_OK, "init window -15");
    uint32_t produced = 0;
    int prc = pump(z, comp, comp_len, out, n + 64, &produced);
    expect(prc == 0 && produced == n, "sync-flush chunks end");
    expect(memcmp(out, raw, n) == 0, "raw bytes");
    pk_z_stats s = pk_z_stats_snapshot();
    expect(s.flush_sync > 0 && s.flush_finish > 0 && s.window_raw > 0, "flush counters");
    end_ok(z, "end raw");
    free(raw);
    free(comp);
    free(out);
}

static void test_errors(void)
{
    uint8_t raw[128];
    fill_pattern(raw, sizeof raw, 7);
    uint8_t *comp = NULL;
    uint32_t comp_len = 0;
    expect(zlib_wrap(raw, sizeof raw, &comp, &comp_len), "compress for errors");
    uint8_t out[256];
    uint32_t z[PK_Z_WORDS];
    memset(z, 0, sizeof z);
    int code = 0;
    expect(pk_z_init2(z, 15, 1, &code) == 1, "init truncated");
    uint32_t half = comp_len / 2;
    if (half < 2) half = 1;
    z[PK_Z_AVAIL_IN] = half;
    z[PK_Z_AVAIL_OUT] = sizeof out;
    expect(pk_z_inflate(z, Z_FINISH, comp, out, &code) == 1 && code < 0, "truncated errors");
    expect(z[PK_Z_MSG] == 0, "error msg not a host pointer");
    end_ok(z, "end truncated");

    memset(z, 0, sizeof z);
    expect(pk_z_init2(z, 15, 1, &code) == 1, "init bad checksum");
    comp[comp_len - 1] ^= 0xFF;
    z[PK_Z_AVAIL_IN] = comp_len;
    z[PK_Z_AVAIL_OUT] = sizeof out;
    expect(pk_z_inflate(z, Z_FINISH, comp, out, &code) == 1 && code == Z_DATA_ERROR, "bad checksum");
    end_ok(z, "end bad checksum");
    memset(z, 0, sizeof z);
    expect(pk_z_init2(z, 15, 1, &code) == 1 && code == Z_OK, "init corrupt header");
    memset(comp, 0xA5, comp_len);
    memset(out, 0xCC, sizeof out);
    z[PK_Z_AVAIL_IN] = comp_len;
    z[PK_Z_AVAIL_OUT] = sizeof out;
    expect(pk_z_inflate(z, Z_FINISH, comp, out, &code) == 1 && code == Z_DATA_ERROR,
           "corrupt header returns data error");
    expect(z[PK_Z_TOTAL_OUT] == 0 && out[0] == 0xCC, "corrupt header produces no bytes");
    end_ok(z, "end corrupt header");
    free(comp);
}

static void test_slots(void)
{
    uint32_t zs[PK_Z_SLOTS][PK_Z_WORDS];
    int code = 0;
    for (int i = 0; i < PK_Z_SLOTS; ++i) {
        memset(zs[i], 0, sizeof zs[i]);
        expect(pk_z_init2(zs[i], 15, 1, &code) == 1 && code == Z_OK, "fill slot");
    }
    expect(pk_z_slots_live() == PK_Z_SLOTS, "16 live");
    int saw_last = 0;
    for (int i = 0; i < PK_Z_SLOTS; ++i) {
        if ((zs[i][PK_Z_STATE] & 31u) == (uint32_t)PK_Z_SLOTS) saw_last = 1;
    }
    expect(saw_last, "last slot handle fits");
    uint32_t extra[PK_Z_WORDS];
    memset(extra, 0x5A, sizeof extra);
    uint32_t saved[PK_Z_WORDS];
    memcpy(saved, extra, sizeof saved);
    code = 123;
    expect(pk_z_init2(extra, 15, 1, &code) == 0, "17th falls back");
    expect(code == 123 && memcmp(extra, saved, sizeof saved) == 0, "17th untouched");
    expect(pk_z_end(zs[3], &code) == 1 && code == Z_OK, "free one slot");
    expect(pk_z_init2(extra, 15, 1, &code) == 1 && code == Z_OK, "reuse after end");
    expect(pk_z_slots_live() == PK_Z_SLOTS, "full again");
    pk_z_end(extra, &code);
    for (int i = 0; i < PK_Z_SLOTS; ++i) {
        if (i == 3) continue;
        pk_z_end(zs[i], &code);
    }
    expect(pk_z_slots_live() == 0, "all ended");

    uint32_t again[PK_Z_WORDS];
    memset(again, 0, sizeof again);
    for (int i = 0; i < 64; ++i) {
        expect(pk_z_init2(again, -15, 1, &code) == 1 && code == Z_OK, "reinit");
        expect(pk_z_slots_live() == 1, "reinit keeps one");
        expect(pk_z_end(again, &code) == 1, "reinit end");
    }
    expect(pk_z_slots_live() == 0, "reinit leaked none");
}

static void test_reject(void)
{
    uint32_t z[PK_Z_WORDS];
    memset(z, 0x3C, sizeof z);
    uint32_t saved[PK_Z_WORDS];
    memcpy(saved, z, sizeof saved);
    int code = 77;
    expect(pk_z_init2(z, 15, 0, &code) == 0 && code == 77, "bad version falls back");
    expect(memcmp(z, saved, sizeof z) == 0, "bad version untouched");
    expect(pk_z_init2(z, 0, 1, &code) == 0 && memcmp(z, saved, sizeof z) == 0, "window 0 falls back");
    expect(pk_z_init2(z, 7, 1, &code) == 0, "window 7 falls back");
    expect(pk_z_init2(z, 100, 1, &code) == 0, "window 100 falls back");
    expect(pk_z_slots_live() == 0, "rejects allocate nothing");

    memset(z, 0, sizeof z);
    expect(pk_z_init2(z, 15, 1, &code) == 1, "live before bad reinit");
    uint32_t handle = z[PK_Z_STATE];
    uint32_t cookie = z[PK_Z_RESERVED];
    expect(pk_z_init2(z, 0, 1, &code) == 1 && code == Z_STREAM_ERROR, "bad reinit stays native");
    expect(z[PK_Z_STATE] == handle && z[PK_Z_RESERVED] == cookie, "bad reinit keeps slot");
    expect(pk_z_slots_live() == 1, "bad reinit did not free");
    end_ok(z, "end after bad reinit");
}

static void test_stale_and_isolated(void)
{
    uint8_t raw_a[200], raw_b[180];
    fill_pattern(raw_a, sizeof raw_a, 1);
    fill_pattern(raw_b, sizeof raw_b, 2);
    uint8_t *ca = NULL, *cb = NULL;
    uint32_t na = 0, nb = 0;
    expect(zlib_wrap(raw_a, sizeof raw_a, &ca, &na), "wrap a");
    expect(zlib_wrap(raw_b, sizeof raw_b, &cb, &nb), "wrap b");
    uint32_t a[PK_Z_WORDS], b[PK_Z_WORDS], stale[PK_Z_WORDS];
    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    int code = 0;
    expect(pk_z_init2(a, 15, 1, &code) == 1, "init a");
    memcpy(stale, a, sizeof stale);
    end_ok(a, "end a before reuse");
    expect(pk_z_init2(b, 15, 1, &code) == 1, "init b reuses generation");
    uint8_t out[256];
    b[PK_Z_AVAIL_IN] = nb;
    b[PK_Z_AVAIL_OUT] = sizeof out;
    b[PK_Z_NEXT_IN] = 0x2000;
    b[PK_Z_NEXT_OUT] = 0x4000;
    expect(pk_z_inflate(b, Z_FINISH, cb, out, &code) == 1 && code == Z_STREAM_END, "b inflates");
    expect(memcmp(out, raw_b, sizeof raw_b) == 0, "b bytes");
    expect(pk_z_inflate(stale, Z_FINISH, ca, out, &code) == 1 && code == Z_STREAM_ERROR, "stale handle errors");
    expect(memcmp(out, raw_b, sizeof raw_b) == 0, "stale did not clobber b");
    end_ok(b, "end b");
    expect(pk_z_slots_live() == 0, "isolated done");
    free(ca);
    free(cb);
}

static void test_interleaved(void)
{
    enum { N = PK_Z_SLOTS, LEN = 4096 };
    uint8_t *raw[N], *comp[N], *out[N];
    uint32_t clen[N];
    uint32_t z[N][PK_Z_WORDS];
    int code = 0;
    for (int i = 0; i < N; ++i) {
        raw[i] = malloc(LEN);
        out[i] = malloc(LEN);
        fill_pattern(raw[i], LEN, (uint32_t)(1000 + i));
        comp[i] = NULL;
        clen[i] = 0;
        expect(zlib_wrap(raw[i], LEN, &comp[i], &clen[i]), "interleave compress");
        memset(z[i], 0, sizeof z[i]);
        expect(pk_z_init2(z[i], 15, 1, &code) == 1, "interleave init");
        z[i][PK_Z_NEXT_IN] = 0x1000;
        z[i][PK_Z_AVAIL_IN] = clen[i];
        z[i][PK_Z_NEXT_OUT] = 0x8000;
        z[i][PK_Z_AVAIL_OUT] = 512;
    }
    int done = 0;
    for (int step = 0; step < 100000 && done < N; ++step) {
        for (int i = 0; i < N; ++i) {
            if (z[i][PK_Z_RESERVED] == 0) continue;
            if (z[i][PK_Z_AVAIL_OUT] == 0 && z[i][PK_Z_TOTAL_OUT] < LEN) {
                uint32_t have = z[i][PK_Z_TOTAL_OUT];
                uint32_t n = LEN - have;
                if (n > 512) n = 512;
                z[i][PK_Z_AVAIL_OUT] = n;
            }
            if (z[i][PK_Z_AVAIL_IN] == 0 && z[i][PK_Z_AVAIL_OUT] == 0) continue;
            const uint8_t *in = comp[i] + (z[i][PK_Z_NEXT_IN] - 0x1000);
            uint8_t *op = out[i] + (z[i][PK_Z_NEXT_OUT] - 0x8000);
            int rc = 0;
            expect(pk_z_inflate(z[i], Z_NO_FLUSH, in, op, &rc) == 1, "interleave inflate");
            if (rc == Z_STREAM_END || (rc == Z_OK && z[i][PK_Z_TOTAL_OUT] == LEN && z[i][PK_Z_AVAIL_IN] == 0)) {
                expect(memcmp(out[i], raw[i], LEN) == 0, "interleave bytes");
                end_ok(z[i], "interleave end");
                ++done;
            } else if (rc != Z_OK && rc != Z_BUF_ERROR) {
                expect(0, "interleave status");
                end_ok(z[i], "interleave abort");
                ++done;
            }
        }
    }
    expect(done == N && pk_z_slots_live() == 0, "sixteen streams");
    for (int i = 0; i < N; ++i) {
        free(raw[i]);
        free(comp[i]);
        free(out[i]);
    }
}

int main(void)
{
    pk_z_test_reset();
    test_wrapped_roundtrip();
    test_raw_chunks();
    test_errors();
    test_slots();
    test_reject();
    test_stale_and_isolated();
    test_interleaved();
    pk_z_test_reset();
    if (failures) {
        printf("%d FAILED\n", failures);
        return 1;
    }
    printf("ALL PASS\n");
    return 0;
}
