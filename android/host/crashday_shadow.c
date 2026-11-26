/* Crashday's static shadow bake (004DFD30) casts one any-hit ray per vertex
 * towards the sun, and the native sector walk (tools/native_math.py) asks
 * sub_006824D0 about every static object near the ray. The original tests
 * every triangle of the object's mesh part: Bleakroad sends ~246k rays through
 * thousands of triangles each, about half of the loading time.
 *
 * Here every mesh part gets a bounding volume hierarchy. A triangle is
 * skipped only when one of the original's own necessary conditions provably
 * fails for it; every triangle that remains goes through the original tests
 * in the original float order, and the lifted sub_006351D0 decides the point
 * test, so a reported hit is always one the original reports.
 *
 *  - Well-conditioned triangles carry the box of every point sub_006351D0 can
 *    accept: its three edge planes, recomputed with the same float operations,
 *    relaxed by the rounding of its dot products, cut by the slab around the
 *    triangle plane that the rounded intersection point can reach. The ray
 *    must pass within the rounding of that point of the box.
 *  - Other finite triangles keep their vertex box. They are skipped when that
 *    box misses the query box (the original's per-axis test) or lies on one
 *    side of the vertical ray plane beyond the float error of that test.
 *  - Triangles with non-finite data are tested for every ray.
 *
 * The answer is the first hit in the original's order, so the iterations of
 * its triangle and part loops are the original's as well; they are charged to
 * the loop counter after the query, with the hand-overs they reach. The few
 * backward branches inside its helpers sub_00635110 and sub_006351D0 are not
 * repeated, so hand-overs come slightly less often per ray than originally.
 * An index is keyed by its part and checked against a digest of the indexed
 * geometry once per bake call (crashday_shadow_epoch at 004DFD30's entry);
 * scene changes free the indexes.
 *
 * The error bounds assume query coordinates up to SHADOW_QUERY_LIMIT; other
 * queries, transformed objects and unreadable parts keep the original.
 *
 * <profile>/shadow-parity (QA profiles only) runs the original as well for
 * every query, publishes its answer and counts disagreements in the hit. */
#ifndef CRASHDAY_SHADOW_ORACLE
#include "host.h"
#include <time.h>
#include <unistd.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>

void sub_006351D0(void);
void sub_006824D0(void);

#define SHADOW_LEAF 4u
#define SHADOW_BUCKETS 4096u
#define SHADOW_NONE 0xFFFFFFFFu
#define SHADOW_QUERY_LIMIT 8192.0
#define SHADOW_VERTEX_LIMIT 1048576.0
#define SHADOW_U 0x1p-24   /* unit roundoff of float */

/* count 0: inner node, the left child follows it and first is the right child */
typedef struct { float lo[3], hi[3]; uint32_t first, count; } shadow_node;
typedef struct { float lo[3], hi[3]; } shadow_box;

typedef struct shadow_part {
    uint32_t part, triangles, vertices, count;
    uint32_t epoch;
    uint64_t digest;
    shadow_node *nodes;
    uint16_t *order;                 /* well-conditioned, other finite, then non-finite triangles */
    uint32_t good, ill, always;
    uint32_t good_root, ill_root;
    size_t bytes;                    /* index memory */
    int usable;                      /* 0: the part keeps the original path */
    struct shadow_part *next;
} shadow_part;

typedef struct {
    float p0[3], p1[3], dir[3], lo[3], hi[3], plane[4];
    double origin[3], delta[3], inverse[3], margin;
} shadow_query;

static shadow_part *shadow_table[SHADOW_BUCKETS];
static uint32_t shadow_epoch = 1;
static int shadow_busy, shadow_reset_pending;
static uint64_t stat_queries, stat_handled, stat_hits, stat_fallbacks, stat_candidates;
static uint64_t stat_parts, stat_good, stat_ill, stat_always, stat_rebuilds, stat_checks;
static uint64_t stat_index_ns, stat_check_ns;
static size_t shadow_bytes, shadow_peak_bytes;
static uint64_t parity_queries, parity_mismatches;
static int parity_mode = -1;

#ifdef CRASHDAY_SHADOW_ORACLE
static uint64_t shadow_now(void) { return 0; }
#else
static uint64_t shadow_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#endif

static void part_clear(shadow_part *p)
{
    free(p->nodes);
    free(p->order);
    shadow_bytes -= p->bytes;
    p->bytes = 0;
    p->nodes = NULL;
    p->order = NULL;
    p->good = p->ill = p->always = 0;
    p->good_root = p->ill_root = SHADOW_NONE;
    p->usable = 0;
}

static void world_free(void);
static uint64_t stat_world_queries, stat_world_candidates, stat_world_builds, stat_world_checks;

static void shadow_free_all(void)
{
    world_free();
    for (unsigned i = 0; i < SHADOW_BUCKETS; ++i) {
        for (shadow_part *p = shadow_table[i], *next; p; p = next) { next = p->next; part_clear(p); free(p); }
        shadow_table[i] = NULL;
    }
}

/* Every scene change (nativeUiScene, inside the guest machine) drops the
 * indexes; a query in progress finishes first. */
void crashday_shadow_reset(void)
{
    if (stat_queries || parity_queries)
        void_log("[shadow] %llu any-hit queries: %llu native (%llu hits, %.1f candidate triangles each), %llu original; "
                 "%llu parts indexed in %.3f s (%llu well-conditioned, %llu vertex-box, %llu non-finite triangles), "
                 "%.1f MiB at most, %llu digest checks in %.3f s, %llu rebuilt%s",
                 (unsigned long long)stat_queries, (unsigned long long)stat_handled, (unsigned long long)stat_hits,
                 stat_handled ? (double)stat_candidates / (double)stat_handled : 0.0, (unsigned long long)stat_fallbacks,
                 (unsigned long long)stat_parts, (double)stat_index_ns / 1e9, (unsigned long long)stat_good,
                 (unsigned long long)stat_ill, (unsigned long long)stat_always,
                 (double)shadow_peak_bytes / 1048576.0, (unsigned long long)stat_checks,
                 (double)stat_check_ns / 1e9, (unsigned long long)stat_rebuilds, parity_mode > 0 ? "; parity on" : "");
    if (stat_world_queries)
        void_log("[shadow] %llu indexed world walks, %.1f candidate objects each; %llu world indexes built, %llu checked",
                 (unsigned long long)stat_world_queries, (double)stat_world_candidates / (double)stat_world_queries,
                 (unsigned long long)stat_world_builds, (unsigned long long)stat_world_checks);
    if (parity_queries)
        void_log("[shadow] parity %llu queries, %llu mismatches", (unsigned long long)parity_queries,
                 (unsigned long long)parity_mismatches);
    stat_queries = stat_handled = stat_hits = stat_fallbacks = stat_candidates = 0;
    stat_parts = stat_good = stat_ill = stat_always = stat_rebuilds = stat_checks = 0;
    stat_index_ns = stat_check_ns = 0;
    stat_world_queries = stat_world_candidates = stat_world_builds = stat_world_checks = 0;
    parity_queries = parity_mismatches = 0;
    parity_mode = -1;
    if (shadow_busy) { shadow_reset_pending = 1; return; }
    shadow_free_all();
    shadow_peak_bytes = shadow_bytes;
}

/* 004DFD30's entry: the geometry of a part may have changed since the last bake call. */
void crashday_shadow_epoch(void)
{
    if (++shadow_epoch == 0) shadow_epoch = 1;
}

static int parity_enabled(void)
{
    if (parity_mode < 0) {
        parity_mode = 0;
#ifndef CRASHDAY_SHADOW_ORACLE
        char path[1100];
        const char *profile = strrchr(void_data_dir(), '/');
        if (profile && !strncmp(profile + 1, "userdata-", 9) &&
            snprintf(path, sizeof path, "%s/shadow-parity", void_data_dir()) < (int)sizeof path && !access(path, F_OK))
            parity_mode = 1;
#endif
    }
    return parity_mode;
}

/* The digest of what an index depends on: vertex numbers and normals of the
 * triangle records, positions of the vertices they use. Four independent
 * multiply chains (each step a bijection of its lane) joined by a finaliser. */
static int part_digest(uint32_t triangles, uint32_t vertices, uint32_t count, uint64_t *out)
{
    const uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t l0 = 0x243F6A8885A308D3ull, l1 = 0x13198A2E03707344ull, l2 = 0xA4093822299F31D0ull,
             l3 = 0x082EFA98EC4E6C89ull;
    uint32_t top = 0;
    if (count) {
        if ((uint64_t)triangles + 72ull * count > 0x100000000ull || !void_vm_readable(triangles, 72u * count)) return 0;
        const uint8_t *r = (const uint8_t *)GPTR(triangles);
        for (uint32_t i = 0; i < count; ++i, r += 72) {
            uint16_t index[3];
            uint32_t normal[3];
            memcpy(index, r, sizeof index);
            memcpy(normal, r + 60, sizeof normal);
            if (index[0] > top) top = index[0];
            if (index[1] > top) top = index[1];
            if (index[2] > top) top = index[2];
            l0 = (l0 ^ (index[0] | (uint64_t)index[1] << 16 | (uint64_t)index[2] << 32)) * k;
            l1 = (l1 ^ (normal[0] | (uint64_t)normal[1] << 32)) * k;
            l2 = (l2 ^ normal[2]) * k;
        }
        if ((uint64_t)vertices + 32ull * (top + 1u) > 0x100000000ull || !void_vm_readable(vertices, 32u * (top + 1u)))
            return 0;
        const uint8_t *v = (const uint8_t *)GPTR(vertices);
        for (uint32_t i = 0; i <= top; ++i, v += 32) {
            uint32_t position[3];
            memcpy(position, v, sizeof position);
            l3 = (l3 ^ (position[0] | (uint64_t)position[1] << 32)) * k;
            l2 = (l2 ^ position[2]) * k;
        }
    }
    uint64_t h = (uint64_t)count << 32 | top;
    h = (h ^ l0) * k; h ^= h >> 29;
    h = (h ^ l1) * k; h ^= h >> 29;
    h = (h ^ l2) * k; h ^= h >> 29;
    h = (h ^ l3) * k; h ^= h >> 32;
    *out = h;
    return 1;
}

/* Edge plane of sub_006351D0 along e = c - d with m = (a - n) - b, in its
 * float operations; `order` picks its summation of the squared length. */
static void edge_plane(const float a[3], const float b[3], const float c[3], const float d[3], const float n[3],
                       int order, float out[3])
{
    float mx = (a[0] - n[0]) - b[0], my = (a[1] - n[1]) - b[1], mz = (a[2] - n[2]) - b[2];
    float ex = c[0] - d[0], ey = c[1] - d[1], ez = c[2] - d[2];
    float x = ez * my - ey * mz, y = ex * mz - ez * mx, z = ey * mx - ex * my;
    float length = order == 1 ? (x * x + y * y) + z * z : (y * y + x * x) + z * z;
    if (length > 0.0f) {
        float root = (float)sqrt((double)length), f = (float)(1.0 / (double)root);
        x = f * x; y = f * y; z = f * z;
    }
    out[0] = x; out[1] = y; out[2] = z;
}

static double dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void cross3(const double a[3], const double b[3], double out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static float float_down(double x) { float f = (float)x; return (double)f > x ? nextafterf(f, -INFINITY) : f; }
static float float_up(double x) { float f = (float)x; return (double)f < x ? nextafterf(f, INFINITY) : f; }

/* The box of every point X for which sub_006351D0(T, v0, v1, v2, X) can
 * return true, where X is the rounded intersection of a query segment (all
 * coordinates within SHADOW_QUERY_LIMIT = Q) with T's plane. With M the
 * largest vertex coordinate and u = 2^-24:
 *  - each original test is fl(fl(X.pn) - fl(s.pn)) >= 0 for the edge plane pn
 *    through vertex s; the two dot products err by at most 5.22u(Q + M), a
 *    difference of floats is exact in sign, and pn below is the original's up
 *    to the rounding of its x87 reciprocal (|delta| <= 4u). So every accepted
 *    X has pn.(X - s) >= -E with E = 16u(Q + M);
 *  - the original's plane distances s0, s1 err by 7u(Q + M)|n|, its t by 2u,
 *    and the rounded point by 5uQ per coordinate, so X lies within
 *    h = u(24Q + 16M) of the plane through v0 with normal n.
 * 0: no tight bounded box (the triangle keeps its vertex box). */
static int acceptance_box(const float v[3][3], const float nf[3], shadow_box *out)
{
    double M = 1.0;
    for (int k = 0; k < 3; ++k)
        for (int a = 0; a < 3; ++a) M = fmax(M, fabs((double)v[k][a]));
    if (!(M <= SHADOW_VERTEX_LIMIT)) return 0;
    double n[3] = {nf[0], nf[1], nf[2]}, length = sqrt(dot3(n, n));
    if (!(length >= 1e-6) || !isfinite(length)) return 0;
    double nh[3] = {n[0] / length, n[1] / length, n[2] / length};
    float pf[3][3];
    edge_plane(v[0], v[0], v[1], v[0], nf, 0, pf[0]);
    edge_plane(v[1], v[1], v[2], v[1], nf, 1, pf[1]);
    edge_plane(v[0], v[2], v[0], v[2], nf, 0, pf[2]);
    double wall[5][3], bound[5];
    const double E = SHADOW_U * (16.0 * (SHADOW_QUERY_LIMIT + M)) + 1e-30;
    const double h = SHADOW_U * (24.0 * SHADOW_QUERY_LIMIT + 16.0 * M) + 1e-30;
    for (int i = 0; i < 3; ++i) {
        double s[3] = {v[i][0], v[i][1], v[i][2]};
        for (int a = 0; a < 3; ++a) wall[i][a] = pf[i][a];
        if (!isfinite(wall[i][0]) || !isfinite(wall[i][1]) || !isfinite(wall[i][2])) return 0;
        bound[i] = dot3(wall[i], s) - E;
    }
    double v0[3] = {v[0][0], v[0][1], v[0][2]}, w = dot3(nh, v0);
    for (int a = 0; a < 3; ++a) { wall[3][a] = -nh[a]; wall[4][a] = nh[a]; }
    bound[3] = -(w + h);
    bound[4] = w - h;
    /* The cut is bounded only when the walls' directions within the plane
     * surround it: consecutive projected normals turn the same way. */
    double axis[3] = {0, 0, 0}, ua[3], ub[3];
    int least = fabs(nh[0]) <= fabs(nh[1]) && fabs(nh[0]) <= fabs(nh[2]) ? 0 : fabs(nh[1]) <= fabs(nh[2]) ? 1 : 2;
    axis[least] = 1.0;
    cross3(nh, axis, ua);
    double ul = sqrt(dot3(ua, ua));
    for (int a = 0; a < 3; ++a) ua[a] /= ul;
    cross3(nh, ua, ub);
    double qx[3], qy[3], scale = 0.0;
    for (int i = 0; i < 3; ++i) {
        qx[i] = dot3(wall[i], ua);
        qy[i] = dot3(wall[i], ub);
        scale = fmax(scale, qx[i] * qx[i] + qy[i] * qy[i]);
    }
    if (!(scale > 0.0)) return 0;
    double turn[3];
    for (int i = 0; i < 3; ++i) {
        int j = (i + 1) % 3;
        turn[i] = (qx[i] * qy[j] - qy[i] * qx[j]) / scale;
    }
    if (!((turn[0] > 1e-6 && turn[1] > 1e-6 && turn[2] > 1e-6) ||
          (turn[0] < -1e-6 && turn[1] < -1e-6 && turn[2] < -1e-6))) return 0;
    /* Vertices of the polytope: three of its five planes (never both slab sides). */
    static const int triples[7][3] = {{0, 1, 3}, {0, 1, 4}, {1, 2, 3}, {1, 2, 4}, {2, 0, 3}, {2, 0, 4}, {0, 1, 2}};
    double lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
    int found = 0;
    for (int k = 0; k < 7; ++k) {
        const double *a0 = wall[triples[k][0]], *a1 = wall[triples[k][1]], *a2 = wall[triples[k][2]];
        double c0[3], c1[3], c2[3], x[3];
        cross3(a1, a2, c0);
        cross3(a2, a0, c1);
        cross3(a0, a1, c2);
        double det = dot3(a0, c0);
        if (!(fabs(det) > 1e-12)) continue;
        double b0 = bound[triples[k][0]], b1 = bound[triples[k][1]], b2 = bound[triples[k][2]];
        for (int a = 0; a < 3; ++a) x[a] = (b0 * c0[a] + b1 * c1[a] + b2 * c2[a]) / det;
        double size = fabs(x[0]) + fabs(x[1]) + fabs(x[2]) + 1.0;
        int feasible = isfinite(size);
        for (int p = 0; p < 5 && feasible; ++p)
            feasible = dot3(wall[p], x) >= bound[p] - 1e-9 * (size + fabs(bound[p]));
        if (!feasible) continue;
        found = 1;
        for (int a = 0; a < 3; ++a) { lo[a] = fmin(lo[a], x[a]); hi[a] = fmax(hi[a], x[a]); }
    }
    /* No point passes: the box of the vertices stays as a cheap reserve. */
    double grow = 0.0;
    for (int a = 0; a < 3; ++a) {
        double vlo = fmin((double)v[0][a], fmin((double)v[1][a], (double)v[2][a]));
        double vhi = fmax((double)v[0][a], fmax((double)v[1][a], (double)v[2][a]));
        if (!found) { lo[a] = vlo; hi[a] = vhi; }
        grow = fmax(grow, fmax(vlo - lo[a], hi[a] - vhi));
        lo[a] = fmin(lo[a], vlo);
        hi[a] = fmax(hi[a], vhi);
    }
    /* A sliver's accepting region reaches far beyond it; its vertex box prunes better. */
    double longest = 0.0;
    for (int i = 0; i < 3; ++i) {
        int j = (i + 1) % 3;
        double e[3] = {(double)v[j][0] - v[i][0], (double)v[j][1] - v[i][1], (double)v[j][2] - v[i][2]};
        longest = fmax(longest, sqrt(dot3(e, e)));
    }
    if (!(grow <= fmax(1.0, 0.5 * longest))) return 0;
    double pad = 1e-7 * (M + 1.0);
    for (int a = 0; a < 3; ++a) {
        out->lo[a] = float_down(lo[a] - pad);
        out->hi[a] = float_up(hi[a] + pad);
    }
    return 1;
}

static uint32_t build_node(shadow_part *p, const shadow_box *boxes, uint32_t first, uint32_t count, uint32_t *used)
{
    uint32_t index = (*used)++;
    shadow_node *n = &p->nodes[index];
    float clo[3] = {INFINITY, INFINITY, INFINITY}, chi[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (int a = 0; a < 3; ++a) { n->lo[a] = INFINITY; n->hi[a] = -INFINITY; }
    for (uint32_t i = first; i < first + count; ++i) {
        const shadow_box *b = &boxes[p->order[i]];
        for (int a = 0; a < 3; ++a) {
            float mid = b->lo[a] * 0.5f + b->hi[a] * 0.5f;
            if (b->lo[a] < n->lo[a]) n->lo[a] = b->lo[a];
            if (b->hi[a] > n->hi[a]) n->hi[a] = b->hi[a];
            if (mid < clo[a]) clo[a] = mid;
            if (mid > chi[a]) chi[a] = mid;
        }
    }
    n->first = first;
    n->count = count;
    if (count <= SHADOW_LEAF) return index;
    int axis = 0;
    for (int a = 1; a < 3; ++a) if (chi[a] - clo[a] > chi[axis] - clo[axis]) axis = a;
    /* Median split (quickselect on the box centres): at most ~17 levels. */
    uint32_t half = count / 2;
    uint16_t *o = p->order + first;
    int32_t lo = 0, hi = (int32_t)count - 1, k = (int32_t)half;
#define SHADOW_MID(t) (boxes[t].lo[axis] * 0.5f + boxes[t].hi[axis] * 0.5f)
    while (lo < hi) {
        float pivot = SHADOW_MID(o[(lo + hi) / 2]);
        int32_t i = lo, j = hi;
        while (i <= j) {
            while (SHADOW_MID(o[i]) < pivot) ++i;
            while (SHADOW_MID(o[j]) > pivot) --j;
            if (i <= j) { uint16_t t = o[i]; o[i] = o[j]; o[j] = t; ++i; --j; }
        }
        if (k <= j) hi = j;
        else if (k >= i) lo = i;
        else break;
    }
#undef SHADOW_MID
    build_node(p, boxes, first, half, used);
    uint32_t right = build_node(p, boxes, first + half, count - half, used);
    p->nodes[index].first = right;
    p->nodes[index].count = 0;
    return index;
}

static int part_build(shadow_part *p)
{
    uint64_t start = shadow_now();
    part_clear(p);
    if (!part_digest(p->triangles, p->vertices, p->count, &p->digest)) return 0;
    uint32_t count = p->count;
    if (!count) { p->usable = 1; return 1; }
    shadow_box *boxes = (shadow_box *)malloc(sizeof *boxes * count);
    uint8_t *kind = (uint8_t *)malloc(count);
    p->order = (uint16_t *)malloc(sizeof *p->order * count);
    p->nodes = (shadow_node *)malloc(sizeof *p->nodes * 2u * count);
    if (!boxes || !kind || !p->order || !p->nodes) { free(boxes); free(kind); part_clear(p); return 0; }
    for (uint32_t t = 0; t < count; ++t) {
        uint32_t record = p->triangles + 72u * t;
        float v[3][3], n[3] = {MEMF(record + 60), MEMF(record + 64), MEMF(record + 68)};
        int finite = isfinite(n[0]) && isfinite(n[1]) && isfinite(n[2]);
        for (int k = 0; k < 3; ++k) {
            uint32_t a = p->vertices + 32u * MEM16(record + 2u * (uint32_t)k);
            v[k][0] = MEMF(a); v[k][1] = MEMF(a + 4); v[k][2] = MEMF(a + 8);
            finite &= isfinite(v[k][0]) && isfinite(v[k][1]) && isfinite(v[k][2]);
        }
        if (!finite) { kind[t] = 2; continue; }
        kind[t] = acceptance_box(v, n, &boxes[t]) ? 0 : 1;
        if (kind[t] == 1)
            for (int a = 0; a < 3; ++a) {
                boxes[t].lo[a] = fminf(v[0][a], fminf(v[1][a], v[2][a]));
                boxes[t].hi[a] = fmaxf(v[0][a], fmaxf(v[1][a], v[2][a]));
            }
    }
    uint32_t used = 0, at = 0;
    for (int k = 0; k < 3; ++k)
        for (uint32_t t = 0; t < count; ++t)
            if (kind[t] == k) p->order[at++] = (uint16_t)t;
    for (uint32_t t = 0; t < count; ++t) {
        if (kind[t] == 0) ++p->good;
        else if (kind[t] == 1) ++p->ill;
        else ++p->always;
    }
    if (p->good) p->good_root = build_node(p, boxes, 0, p->good, &used);
    if (p->ill) p->ill_root = build_node(p, boxes, p->good, p->ill, &used);
    free(boxes);
    free(kind);
    if (used) {
        shadow_node *fit = (shadow_node *)realloc(p->nodes, sizeof *p->nodes * used);
        if (fit) p->nodes = fit;
    } else {
        free(p->nodes);
        p->nodes = NULL;
    }
    p->bytes = sizeof *p->nodes * used + sizeof *p->order * count;
    shadow_bytes += p->bytes;
    if (shadow_bytes > shadow_peak_bytes) shadow_peak_bytes = shadow_bytes;
    p->usable = 1;
    ++stat_parts;
    stat_good += p->good;
    stat_ill += p->ill;
    stat_always += p->always;
    stat_index_ns += shadow_now() - start;
    return 1;
}

static shadow_part *part_lookup(uint32_t part, uint32_t triangles, uint32_t vertices, uint32_t count)
{
    unsigned bucket = (part * 0x9E3779B1u) >> 20 & (SHADOW_BUCKETS - 1u);
    for (shadow_part *p = shadow_table[bucket]; p; p = p->next) {
        if (p->part != part || p->triangles != triangles || p->vertices != vertices || p->count != count) continue;
        if (p->epoch != shadow_epoch) {
            uint64_t start = shadow_now(), digest;
            ++stat_checks;
            int same = p->usable && part_digest(triangles, vertices, count, &digest) && digest == p->digest;
            stat_check_ns += shadow_now() - start;
            if (!same) { ++stat_rebuilds; part_build(p); }
            p->epoch = shadow_epoch;
        }
        return p;
    }
    shadow_part *p = (shadow_part *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->part = part; p->triangles = triangles; p->vertices = vertices; p->count = count;
    p->good_root = p->ill_root = SHADOW_NONE;
    p->epoch = shadow_epoch;
    p->next = shadow_table[bucket];
    shadow_table[bucket] = p;
    part_build(p);
    return p;
}

/* The lifted point test, without its own backward branch (0x00635622): the
 * loop counter follows the original's triangle and part loops only, and no
 * hand-over happens in the middle of a query. */
static int point_in_triangle(uint32_t record, uint32_t a, uint32_t b, uint32_t c, float x, float y, float z)
{
    uint32_t stack = g_esp, frame = (stack - 96u) & ~15u, point = frame + 48u, counter = g_backedges;
    MEMF(point) = x; MEMF(point + 4) = y; MEMF(point + 8) = z;
    MEM32(frame) = RECOMP_RETADDR;
    MEM32(frame + 4) = a; MEM32(frame + 8) = b; MEM32(frame + 12) = c; MEM32(frame + 16) = point;
    g_esp = frame;
    g_ecx = record;
    g_backedges = 0;
    sub_006351D0();
    g_backedges = counter;
    g_esp = stack;
    return (uint8_t)g_eax != 0;
}

/* The original static-object tests of one triangle, in its float order
 * (0x00682850-0x00682B9C). Each comparison keeps the unordered outcome of its
 * comiss/ucomiss branch: a NaN passes every test except the back-face one. */
static int triangle_hits(uint32_t record, uint32_t vertices, const shadow_query *q)
{
    ++stat_candidates;
    float nx = MEMF(record + 60), ny = MEMF(record + 64), nz = MEMF(record + 68);
    if ((ny * q->dir[1] + nx * q->dir[0]) + nz * q->dir[2] <= 0.0f) return 0;   /* comiss 0, v; jnb */
    uint32_t va = vertices + 32u * MEM16(record), vb = vertices + 32u * MEM16(record + 2),
             vc = vertices + 32u * MEM16(record + 4);
    float x0 = MEMF(va), y0 = MEMF(va + 4), z0 = MEMF(va + 8);
    float x1 = MEMF(vb), y1 = MEMF(vb + 4), z1 = MEMF(vb + 8);
    float x2 = MEMF(vc), y2 = MEMF(vc + 4), z2 = MEMF(vc + 8);
    /* comiss; jbe, jbe, ja: rejected only when all three compare greater */
    if (q->lo[0] > x0 && q->lo[0] > x1 && q->lo[0] > x2) return 0;
    if (x0 > q->hi[0] && x1 > q->hi[0] && x2 > q->hi[0]) return 0;
    if (q->lo[2] > z0 && q->lo[2] > z1 && q->lo[2] > z2) return 0;
    if (z0 > q->hi[2] && z1 > q->hi[2] && z2 > q->hi[2]) return 0;
    if (q->lo[1] > y0 && q->lo[1] > y1 && q->lo[1] > y2) return 0;
    if (y0 > q->hi[1] && y1 > q->hi[1] && y2 > q->hi[1]) return 0;
    float px = q->plane[0], py = q->plane[1], pz = q->plane[2], pw = q->plane[3];
    float d0 = ((py * y0 + px * x0) + pz * z0) - pw;
    float d1 = ((y1 * py + px * x1) + z1 * pz) - pw;
    float d2 = ((y2 * py + px * x2) + z2 * pz) - pw;
    /* 0x006829E2-0x00682A6D: on the positive side of d0 the triangle is
     * rejected when d1 and d2 are positive too, otherwise when both are negative. */
    if (d0 > 0.0f ? (d1 > 0.0f && d2 > 0.0f) : (d1 < 0.0f && d2 < 0.0f)) return 0;
    float w = (x0 * nx + y0 * ny) + z0 * nz;
    float s0 = ((q->p0[1] * ny + q->p0[0] * nx) + q->p0[2] * nz) - w;
    float s1 = ((q->p1[1] * ny + q->p1[0] * nx) + q->p1[2] * nz) - w;
    /* sub_00635110: both negative, both positive or equal (ucomiss, jnp) is a miss. */
    if ((s0 < 0.0f && s1 < 0.0f) || (s0 > 0.0f && s1 > 0.0f) || s0 == s1) return 0;
    float t = -(s0 / (s1 - s0));
    float x = (q->p1[0] - q->p0[0]) * t + q->p0[0];
    float y = (q->p1[1] - q->p0[1]) * t + q->p0[1];
    float z = (q->p1[2] - q->p0[2]) * t + q->p0[2];
    return point_in_triangle(record, va, vb, vc, x, y, z);
}

/* The segment meets the node's acceptance boxes grown by the rounding of the intersection point. */
static int segment_meets(const shadow_node *n, const shadow_query *q)
{
    double tmin = -1e-6, tmax = 1.0 + 1e-6;
    for (int a = 0; a < 3; ++a) {
        double lo = (double)n->lo[a] - q->margin, hi = (double)n->hi[a] + q->margin;
        if (q->delta[a] == 0.0) {
            if (q->origin[a] < lo || q->origin[a] > hi) return 0;
            continue;
        }
        double t1 = (lo - q->origin[a]) * q->inverse[a], t2 = (hi - q->origin[a]) * q->inverse[a];
        if (t1 > t2) { double t = t1; t1 = t2; t2 = t; }
        if (t1 > tmin) tmin = t1;
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return 0;
    }
    return 1;
}

/* Some vertex box of the node may pass the original's query-box and vertical-plane tests. */
static int vertices_may_pass(const shadow_node *n, const shadow_query *q)
{
    for (int a = 0; a < 3; ++a)
        if (q->lo[a] > n->hi[a] || n->lo[a] > q->hi[a]) return 0;
    double centre = 0.0, spread = 0.0, extent = 0.0, norm = 0.0;
    for (int a = 0; a < 3; ++a) {
        double mid = 0.5 * ((double)n->lo[a] + n->hi[a]), half = 0.5 * ((double)n->hi[a] - n->lo[a]);
        centre += (double)q->plane[a] * mid;
        spread += fabs((double)q->plane[a]) * half;
        extent = fmax(extent, fmax(fabs((double)n->lo[a]), fabs((double)n->hi[a])));
        norm += fabs((double)q->plane[a]);
    }
    centre -= q->plane[3];
    /* Each vertex's plane distance errs by at most u(4.1 M |p|1 + 1.01 |w|),
     * unless its float products could overflow. */
    double scale = extent * norm + fabs((double)q->plane[3]);
    if (!(scale < 1e36)) return 1;
    double error = SHADOW_U * (8.0 * extent * norm + 2.0 * fabs((double)q->plane[3])) + 1e-30;
    return !(centre - spread > error || centre + spread < -error);
}

static void tree_hits(const shadow_part *p, uint32_t root, int good, const shadow_query *q, uint32_t *best)
{
    uint32_t stack[64], depth = 0;
    stack[depth++] = root;
    while (depth) {
        uint32_t index = stack[--depth];
        const shadow_node *n = &p->nodes[index];
        if (good ? !segment_meets(n, q) : !vertices_may_pass(n, q)) continue;
        if (n->count) {
            for (uint32_t i = n->first; i < n->first + n->count; ++i) {
                uint32_t t = p->order[i];
                if (t < *best && triangle_hits(p->triangles + 72u * t, p->vertices, q)) *best = t;
            }
            continue;
        }
        stack[depth++] = n->first;
        stack[depth++] = index + 1u;
    }
}

/* The original's first hit in the part, or SHADOW_NONE. */
static uint32_t part_first_hit(const shadow_part *p, const shadow_query *q)
{
    uint32_t best = SHADOW_NONE;
    for (uint32_t i = p->good + p->ill; i < p->good + p->ill + p->always; ++i) {
        uint32_t t = p->order[i];
        if (t < best && triangle_hits(p->triangles + 72u * t, p->vertices, q)) best = t;
    }
    if (p->good_root != SHADOW_NONE) tree_hits(p, p->good_root, 1, q, &best);
    if (p->ill_root != SHADOW_NONE) tree_hits(p, p->ill_root, 0, q, &best);
    return best;
}

static int query_read(uint32_t query, shadow_query *q)
{
    double extent = 0.0;
    int finite = 1;
    for (int a = 0; a < 3; ++a) {
        q->p0[a] = MEMF(query + 4 + 4u * (uint32_t)a);
        q->p1[a] = MEMF(query + 16 + 4u * (uint32_t)a);
        q->dir[a] = MEMF(query + 28 + 4u * (uint32_t)a);
        q->lo[a] = MEMF(query + 84 + 4u * (uint32_t)a);
        q->hi[a] = MEMF(query + 116 + 4u * (uint32_t)a);
        finite &= isfinite(q->p0[a]) && isfinite(q->p1[a]) && isfinite(q->dir[a]) && isfinite(q->lo[a]) &&
                  isfinite(q->hi[a]);
        extent = fmax(extent, fmax(fabs((double)q->p0[a]), fabs((double)q->p1[a])));
    }
    for (int a = 0; a < 4; ++a) {
        q->plane[a] = MEMF(query + 52 + 4u * (uint32_t)a);
        finite &= isfinite(q->plane[a]);
    }
    if (!finite || !(extent <= SHADOW_QUERY_LIMIT)) return 0;
    for (int a = 0; a < 3; ++a) {
        q->origin[a] = q->p0[a];
        q->delta[a] = (double)q->p1[a] - (double)q->p0[a];
        q->inverse[a] = q->delta[a] != 0.0 ? 1.0 / q->delta[a] : 0.0;
    }
    q->margin = SHADOW_U * 6.0 * extent + 1e-9;
    return 1;
}

/* 1: the original sets the hit flag, 0: it does not, -1: not handled here.
 * *iterations: the backward branches the original takes (0x00682CA4,
 * 0x00682CC3 and its hit exit 0x00682CDB). */
static int native_anyhit(uint32_t object, uint32_t query, const shadow_query *query_values, uint64_t *iterations)
{
    *iterations = 0;
    if (!query_values || !void_vm_readable(object + 148, 180) || MEM8(object + 324) == 0) return -1;
    const shadow_query q = *query_values;
    /* 0x006824E4: comiss; ja rejects, so a NaN bound passes. */
    if (q.lo[0] > MEMF(object + 180) || q.lo[2] > MEMF(object + 188) || MEMF(object + 148) > q.hi[0] ||
        MEMF(object + 156) > q.hi[2] || q.lo[1] > MEMF(object + 184) || MEMF(object + 152) > q.hi[1])
        return 0;
    uint32_t flags = MEM32(query + 152), parts, part;
    if (flags == 4) { parts = 1; part = MEM32(object + 284) + 796u * MEM16(object + 310); }
    else { parts = MEM16(object + 280); part = MEM32(object + 284); }
    uint64_t count = 0;
    for (uint32_t i = 0; i < parts; ++i, part += 796u) {
        if (!void_vm_readable(part + 24, 24)) return -1;
        uint32_t f = MEM32(part + 24);
        if (!(f & flags) || !((f & 4) || ((f & 2) && !(f & 0x1E0)))) { ++count; continue; }
        uint32_t triangles = MEM16(part + 38);
        shadow_part *p = part_lookup(part, MEM32(part + 44), MEM32(part + 40), triangles);
        if (!p || !p->usable) return -1;
        uint32_t first = part_first_hit(p, &q);
        if (first != SHADOW_NONE) { *iterations = count + first + 1u; return 1; }
        count += triangles + 1u;
    }
    *iterations = count;
    return 0;
}

static int original_anyhit(uint32_t object, uint32_t query)
{
    uint32_t stack = g_esp;
    MEM32(stack - 4) = query;
    MEM32(stack - 8) = object;
    MEM32(stack - 12) = RECOMP_RETADDR;
    g_esp = stack - 12;
    sub_006824D0();
    g_esp = stack;
    return MEM8(query + 0xA0) != 0;
}

/* The original's loop iterations as RECOMP_BACKEDGE counts them, with the
 * cooperative hand-overs they reach. */
static void charge_iterations(uint64_t n)
{
    while (n) {
        if (!recomp_yield_hook) { g_backedges += (uint32_t)n; return; }
        uint32_t room = g_backedges + 1u >= RECOMP_YIELD_EVERY ? 1u : RECOMP_YIELD_EVERY - g_backedges;
        if (n < room) { g_backedges += (uint32_t)n; return; }
        n -= room;
        g_backedges = 0;
        recomp_yield_hook();
    }
}

/* Called by the pinned shadow walk for each object it would hand to
 * sub_006824D0 with an any-hit query whose flag is still clear. Returns 1
 * when it answered (the hit flag, the loop counter and the hand-overs are the
 * original's), 0 when the caller must run the original. */
/* query_values: the query as query_read() parsed it, NULL when it could not;
 * one world walk parses its query once for all of its objects (the fields
 * it reads do not change during the walk: an any-hit raycast writes only the
 * hit flag, a later one only the metadata after it). */
static int shadow_anyhit(uint32_t object, uint32_t query, const shadow_query *query_values)
{
    ++stat_queries;
    if (!MEM8(query) || MEM8(query + 0xA0)) { ++stat_fallbacks; return 0; }
    uint64_t iterations;
    shadow_busy = 1;
    int native = native_anyhit(object, query, query_values, &iterations);
    shadow_busy = 0;
    if (shadow_reset_pending) { shadow_reset_pending = 0; shadow_free_all(); shadow_peak_bytes = shadow_bytes; }
    if (native < 0) { ++stat_fallbacks; return 0; }
    ++stat_handled;
    if (parity_enabled()) {
        ++parity_queries;
        int original = original_anyhit(object, query);
        if (original != native && parity_mismatches++ < 20)
            void_log("[shadow] parity mismatch object %08X query %08X: native %d after %llu iterations, original %d",
                     object, query, native, (unsigned long long)iterations, original);
        if (original) ++stat_hits;
        return 1;   /* the original's own answer and loop counter stay published */
    }
    if (native) { MEM8(query + 0xA0) = 1; ++stat_hits; }
    charge_iterations(iterations);
    return 1;
}

int crashday_shadow_anyhit(uint32_t object, uint32_t query)
{
    shadow_query q;
    return shadow_anyhit(object, query, query_read(query, &q) ? &q : NULL);
}

/* ---- The world walk --------------------------------------------------------
 * The pinned walk (tools/native_math.py shadow_sector, like 0x00682D70) visits
 * every sector of the world's tree and tests every object's box against the
 * query box: per ray thousands of objects, of which a few dozen overlap. The
 * index records the walk's sector visits and its object slots in preorder with
 * the loop iterations the walk takes before each, and a hierarchy over their
 * boxes finds the overlapping ones. They are handed on in slot order, so the
 * calls, the first hit, the loop counter at every call and the hand-overs are
 * the walk's. A box with a NaN bound passes the walk's test and is always a
 * candidate. Once per bake call every recorded visit (object count, child
 * flag and children), slot pointer and box is compared with memory, which
 * proves the walk unchanged; a tree the walk cannot handle keeps the walk. */
typedef struct { uint32_t node; int16_t objects, child[4]; uint8_t children; } world_visit;
typedef struct { uint32_t object, address, before, box[6]; } world_slot;

typedef struct {
    uint32_t world, sectors, count, epoch;
    int usable;
    uint32_t slots, slot_capacity, visits, visit_capacity, total, always, root, words;
    world_slot *slot;
    world_visit *visit;
    uint32_t *order;
    uint64_t *mark;
    shadow_node *nodes;
    size_t bytes;
} shadow_world;

static shadow_world world_index;
#ifdef CRASHDAY_SHADOW_ORACLE
static int shadow_world_disabled;   /* the oracle compares the plain walk */
#endif

static void world_clear(shadow_world *w)
{
    free(w->slot); free(w->visit); free(w->order); free(w->mark); free(w->nodes);
    shadow_bytes -= w->bytes;
    memset(w, 0, sizeof *w);
}

static void world_free(void) { world_clear(&world_index); }

static void world_box_bits(uint32_t object, uint32_t b[6])
{
    memcpy(b, GPTR(object + 0x94), 12);
    memcpy(b + 3, GPTR(object + 0xB4), 12);
}

static int world_grow(void **array, uint32_t *capacity, uint32_t used, size_t size)
{
    if (used < *capacity) return 1;
    uint32_t grown = *capacity ? 2u * *capacity : 256u;
    if (grown > 1u << 21) return 0;
    void *bigger = realloc(*array, size * grown);
    if (!bigger) return 0;
    *array = bigger;
    *capacity = grown;
    return 1;
}

/* The walk's preorder (shadow_sector): 0 for any input it would leave to 0x00682D70. */
static int world_walk(shadow_world *w, int sector, unsigned depth, uint32_t *counter)
{
    if (sector < 0 || (uint32_t)sector >= w->count || depth == 32) return 0;
    uint32_t node = w->sectors + (uint32_t)sector * 616u;
    if (!void_vm_readable(node + 0x5B, 0x268u - 0x5Bu)) return 0;
    int objects = (int16_t)MEM16(node + 0x64);
    if (objects < 0 || objects > 128) return 0;
    if (!world_grow((void **)&w->visit, &w->visit_capacity, w->visits, sizeof *w->visit)) return 0;
    world_visit *v = &w->visit[w->visits++];
    v->node = node;
    v->objects = (int16_t)objects;
    v->children = MEM8(node + 0x5B);
    for (unsigned i = 0; i < 4; ++i) v->child[i] = v->children ? (int16_t)MEM16(node + 0x5C + i * 2u) : 0;
    int16_t child[4];
    memcpy(child, v->child, sizeof child);
    uint8_t children = v->children;
    for (int i = 0; i < objects; ++i) {
        uint32_t address = node + 0x68 + 4u * (uint32_t)i, object = MEM32(address);
        if (!void_vm_readable(object + 0x94, 0x2C)) return 0;
        if (!world_grow((void **)&w->slot, &w->slot_capacity, w->slots, sizeof *w->slot)) return 0;
        world_slot *s = &w->slot[w->slots++];
        s->object = object;
        s->address = address;
        s->before = *counter;
        world_box_bits(object, s->box);
        ++*counter;   /* the object loop's backward branch */
    }
    if (!children) return 1;
    for (unsigned i = 0; i < 4; ++i) {
        if (i == 3) ++*counter;   /* the tail loop to the fourth child */
        if (child[i] != -1 && !world_walk(w, child[i], depth + 1, counter)) return 0;
    }
    return 1;
}

/* Everything the walk reads is as recorded: it visits the same sectors and slots in the same order. */
static int world_same(const shadow_world *w)
{
    for (uint32_t i = 0; i < w->visits; ++i) {
        const world_visit *v = &w->visit[i];
        if ((int16_t)MEM16(v->node + 0x64) != v->objects || MEM8(v->node + 0x5B) != v->children) return 0;
        if (v->children)
            for (unsigned k = 0; k < 4; ++k)
                if ((int16_t)MEM16(v->node + 0x5C + 2u * k) != v->child[k]) return 0;
    }
    uint32_t differ = 0;
    for (uint32_t i = 0; i < w->slots; ++i) {
        const world_slot *s = &w->slot[i];
        uint32_t b[6];
        if (MEM32(s->address) != s->object) return 0;
        world_box_bits(s->object, b);
        for (int k = 0; k < 6; ++k) differ |= b[k] ^ s->box[k];
    }
    return !differ;
}

static float world_coordinate(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* Split key of a box: its centre, kept finite for infinite bounds. */
static float world_mid(const world_slot *s, int axis)
{
    float mid = world_coordinate(s->box[axis]) * 0.5f + world_coordinate(s->box[3 + axis]) * 0.5f;
    if (!(mid == mid)) return 0.0f;
    return fminf(fmaxf(mid, -1e30f), 1e30f);
}

static uint32_t world_build_node(shadow_world *w, uint32_t first, uint32_t count, uint32_t *used)
{
    uint32_t index = (*used)++;
    shadow_node *n = &w->nodes[index];
    float clo[3] = {INFINITY, INFINITY, INFINITY}, chi[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (int a = 0; a < 3; ++a) { n->lo[a] = INFINITY; n->hi[a] = -INFINITY; }
    for (uint32_t i = first; i < first + count; ++i) {
        const world_slot *s = &w->slot[w->order[i]];
        for (int a = 0; a < 3; ++a) {
            float lo = world_coordinate(s->box[a]), hi = world_coordinate(s->box[3 + a]), mid = world_mid(s, a);
            if (lo < n->lo[a]) n->lo[a] = lo;
            if (hi > n->hi[a]) n->hi[a] = hi;
            if (mid < clo[a]) clo[a] = mid;
            if (mid > chi[a]) chi[a] = mid;
        }
    }
    n->first = first;
    n->count = count;
    if (count <= SHADOW_LEAF) return index;
    int axis = 0;
    for (int a = 1; a < 3; ++a) if (chi[a] - clo[a] > chi[axis] - clo[axis]) axis = a;
    uint32_t half = count / 2;
    uint32_t *o = w->order + first;
    int32_t lo = 0, hi = (int32_t)count - 1, k = (int32_t)half;
    while (lo < hi) {
        float pivot = world_mid(&w->slot[o[(lo + hi) / 2]], axis);
        int32_t i = lo, j = hi;
        while (i <= j) {
            while (world_mid(&w->slot[o[i]], axis) < pivot) ++i;
            while (world_mid(&w->slot[o[j]], axis) > pivot) --j;
            if (i <= j) { uint32_t t = o[i]; o[i] = o[j]; o[j] = t; ++i; --j; }
        }
        if (k <= j) hi = j;
        else if (k >= i) lo = i;
        else break;
    }
    world_build_node(w, first, half, used);
    uint32_t right = world_build_node(w, first + half, count - half, used);
    w->nodes[index].first = right;
    w->nodes[index].count = 0;
    return index;
}

static int slot_has_nan(const world_slot *s)
{
    int nan = 0;
    for (int a = 0; a < 6; ++a) { float f = world_coordinate(s->box[a]); nan |= f != f; }
    return nan;
}

static int world_build(shadow_world *w, uint32_t world, uint32_t sectors, uint32_t count)
{
    world_clear(w);
    w->world = world; w->sectors = sectors; w->count = count; w->epoch = shadow_epoch;
    ++stat_world_builds;
    uint64_t start = shadow_now();
    uint32_t counter = 0;
    if (!world_walk(w, 0, 0, &counter)) { stat_index_ns += shadow_now() - start; return 0; }
    w->total = counter;
    uint32_t n = w->slots;
    w->words = (n + 63u) / 64u;
    w->order = (uint32_t *)malloc(sizeof *w->order * (n ? n : 1u));
    w->mark = (uint64_t *)calloc(w->words ? w->words : 1u, sizeof *w->mark);
    w->nodes = (shadow_node *)malloc(sizeof *w->nodes * (2u * n + 1u));
    if (!w->order || !w->mark || !w->nodes) return 0;
    uint32_t finite = 0, at;
    for (uint32_t s = 0; s < n; ++s)
        if (!slot_has_nan(&w->slot[s])) w->order[finite++] = s;
    at = finite;
    for (uint32_t s = 0; s < n; ++s)
        if (slot_has_nan(&w->slot[s])) w->order[at++] = s;   /* NaN-bounded slots: always candidates */
    w->always = n - finite;
    uint32_t used = 0;
    w->root = finite ? world_build_node(w, 0, finite, &used) : SHADOW_NONE;
    w->bytes = sizeof *w->slot * w->slot_capacity + sizeof *w->visit * w->visit_capacity + sizeof *w->order * n +
               sizeof *w->mark * w->words + sizeof *w->nodes * (2u * n + 1u);
    shadow_bytes += w->bytes;
    if (shadow_bytes > shadow_peak_bytes) shadow_peak_bytes = shadow_bytes;
    w->usable = 1;
    stat_index_ns += shadow_now() - start;
    return 1;
}

static int world_ready(uint32_t world, uint32_t sectors, uint32_t count)
{
    shadow_world *w = &world_index;
    if (w->world == world && w->sectors == sectors && w->count == count) {
        if (w->epoch == shadow_epoch) return w->usable;
        if (w->usable) {
            uint64_t start = shadow_now();
            ++stat_world_checks;
            int same = world_same(w);
            stat_check_ns += shadow_now() - start;
            if (same) { w->epoch = shadow_epoch; return 1; }
        }
    }
    return world_build(w, world, sectors, count);
}

/* Some finite-bounded box in the node may pass the walk's six "greater" rejections. */
static int world_overlaps(const shadow_node *n, const float q[6])
{
    return !(q[0] > n->hi[0] || q[2] > n->hi[2] || n->lo[0] > q[3] || n->lo[2] > q[5] || q[1] > n->hi[1] ||
             n->lo[1] > q[4]);
}

/* The pinned walk from sector 0 for the any-hit query: 1 hit, 0 miss, -1 not handled here (nothing done). */
int crashday_shadow_world_index(uint32_t world, uint32_t sectors, uint32_t count, uint32_t query)
{
#ifdef CRASHDAY_SHADOW_ORACLE
    if (shadow_world_disabled) return -1;
#endif
    shadow_busy = 1;
    int ready = world_ready(world, sectors, count);
    shadow_busy = 0;
    if (shadow_reset_pending) { shadow_reset_pending = 0; shadow_free_all(); shadow_peak_bytes = shadow_bytes; ready = 0; }
    if (!ready) return -1;
    shadow_world *w = &world_index;
    ++stat_world_queries;
    float q[6] = {MEMF(query + 0x54), MEMF(query + 0x58), MEMF(query + 0x5C),
                  MEMF(query + 0x74), MEMF(query + 0x78), MEMF(query + 0x7C)};
    /* Candidates go into a bit set over the slots, which yields them in walk order. */
    uint32_t found = 0, low = w->words, high = 0;
    if (w->root != SHADOW_NONE) {
        uint32_t stack[64], depth = 0;
        stack[depth++] = w->root;
        while (depth) {
            uint32_t index = stack[--depth];
            const shadow_node *n = &w->nodes[index];
            if (!world_overlaps(n, q)) continue;
            if (n->count) {
                for (uint32_t i = n->first; i < n->first + n->count; ++i) {
                    uint32_t s = w->order[i], word = s >> 6;
                    w->mark[word] |= 1ull << (s & 63u);
                    if (word < low) low = word;
                    if (word > high) high = word;
                    ++found;
                }
                continue;
            }
            stack[depth++] = n->first;
            stack[depth++] = index + 1u;
        }
    }
    for (uint32_t i = w->slots - w->always; i < w->slots; ++i) {
        uint32_t s = w->order[i], word = s >> 6;
        w->mark[word] |= 1ull << (s & 63u);
        if (word < low) low = word;
        if (word > high) high = word;
        ++found;
    }
    stat_world_candidates += found;
    /* The calls below may hand the machine over, and a scene change then frees
     * the index: what the rest of the walk needs is copied first. */
    uint32_t total = w->total, exclusion = MEM32(query + 0x9C), charged = 0;
    shadow_query parsed;
    const shadow_query *query_values = query_read(query, &parsed) ? &parsed : NULL;
    uint32_t local[2 * 128], *slots = found <= 128 ? local : (uint32_t *)malloc(sizeof *slots * 2u * found);
    if (!slots) {
        for (uint32_t word = low; word <= high && word < w->words; ++word) w->mark[word] = 0;
        return -1;
    }
    uint32_t taken = 0;
    for (uint32_t word = low; word <= high && word < w->words; ++word) {
        uint64_t bits = w->mark[word];
        w->mark[word] = 0;
        while (bits) {
            uint32_t s = (word << 6) + (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            slots[2u * taken] = w->slot[s].object;
            slots[2u * taken + 1u] = w->slot[s].before;
            ++taken;
        }
    }
    int hit = 0;
    for (uint32_t i = 0; i < taken && !hit; ++i) {
        uint32_t object = slots[2u * i], before = slots[2u * i + 1u];
        if (object == exclusion) continue;
        float b[6] = {MEMF(object + 0x94), MEMF(object + 0x98), MEMF(object + 0x9C),
                      MEMF(object + 0xB4), MEMF(object + 0xB8), MEMF(object + 0xBC)};
        if (q[0] > b[3] || q[2] > b[5] || b[0] > q[3] || b[2] > q[5] || q[1] > b[4] || b[1] > q[4]) continue;
        charge_iterations(before - charged);
        charged = before;
        if (!shadow_anyhit(object, query, query_values)) {
            uint32_t stack = g_esp;
            MEM32(stack - 4) = query;
            MEM32(stack - 8) = object;
            MEM32(stack - 12) = RECOMP_RETADDR;
            g_esp = stack - 12;
            sub_006824D0();
        }
        charge_iterations(1);
        ++charged;
        hit = MEM8(query + 0xA0) != 0;
    }
    if (slots != local) free(slots);
    if (!hit) charge_iterations(total - charged);
    return hit;
}
