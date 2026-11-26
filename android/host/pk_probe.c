/* Solver-step probe (development, tools/build_android.py --probe -> build/android-probe/).
 *
 * Enable these helpers with PK_SOLVER_PROBE. Add PK_PROBE call sites to NAN_GUARDS in
 * tools/lift_painkiller.py when instrumenting the lifted engine.
 *
 * Buffer layout of one step (guest scratch at *(dword_14FEFEF0)+8, 0x4000 bytes, plus a second
 * block when the step does not fit):
 *   A  body records, 128 bytes each, type byte 2, ended by type 3 (base ebp)
 *   B  constraint runtime / jacobian rows (starts at ebp + [ebx+14h] + 0x90, [ebx+0Ch] bytes)
 *   C  impulse accumulators, [ebx+18h] floats (+8 bytes)
 *   D  schema stream, [ebx+10h] bytes + the 0x400 terminator
 * ebx = arg_10 of sub_1020BE00 (the island sizes).
 *
 * pk_probe_fit    0x1020BE9D (after cmp eax, esi): eax = needed end, esi = buffer end
 * pk_probe_built  0x1020C099 (terminator store): cursors of B and D, records and rows before the solve
 * pk_probe_solved 0x1020C0D4 (after sub_1022E1F0): records and accumulators after the solve
 */
#ifdef PK_SOLVER_PROBE
#include "host.h"
#ifndef RECOMP_ENTER_SIZE
#define RECOMP_ENTER_SIZE 1024
#endif

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t pr_steps, pr_nofit, pr_split_b, pr_split_c, pr_restart;
static uint64_t pr_pre_bad, pr_rows_bad, pr_post_bad, pr_acc_bad, pr_over;
static unsigned pr_log_fit, pr_log_pre, pr_log_rows, pr_log_post, pr_log_over;
static int pr_step_split;     /* how the current step was laid out: 0 fit, 1 B split, 2 C split, 3 restart */
static int pr_step_prebad;    /* records or rows already non-finite before this step's solve */
static uint64_t pr_t0;

static double pr_secs(void)
{
    uint64_t now = void_monotonic_ns();
    if (!pr_t0) pr_t0 = now;
    return (double)(now - pr_t0) / 1e9;
}

static int nonfinite(uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u; }

static uint32_t rd(uint32_t va) { return MEM32(va); }

static void summary(void)
{
    void_log("[probe] steps %llu nofit %llu (B split %llu, C split %llu, restart %llu) "
        "pre-bad %llu rows-bad %llu post-bad %llu acc-bad %llu overrun %llu",
        (unsigned long long)pr_steps, (unsigned long long)pr_nofit, (unsigned long long)pr_split_b,
        (unsigned long long)pr_split_c, (unsigned long long)pr_restart, (unsigned long long)pr_pre_bad,
        (unsigned long long)pr_rows_bad, (unsigned long long)pr_post_bad, (unsigned long long)pr_acc_bad,
        (unsigned long long)pr_over);
}

void pk_probe_fit(uint32_t need_end, uint32_t end, uint32_t isl, uint32_t sp)
{
    if (need_end <= end) return;
    uint32_t base = rd(sp + 0x28);  /* var_1C: scratch base of this pass */
    uint32_t a_end = rd(sp + 0x14); /* var_30 */
    uint32_t b_end = rd(sp + 0x10); /* var_34 */
    int path = a_end >= end ? 3 : b_end < end ? 2 : 1;
    ++pr_nofit;
    if (path == 1) ++pr_split_b; else if (path == 2) ++pr_split_c; else ++pr_restart;
    pr_step_split = path;
    if (pr_log_fit < 24 || (pr_nofit & 1023u) == 0) {
        ++pr_log_fit;
        void_log("[probe] t=%.3f step %llu nofit path %d need %u cap %u: R %u B %u D %u A %u C %u",
            pr_secs(), (unsigned long long)pr_steps, path, need_end - base, end - base,
            rd(isl + 8), rd(isl + 0xC), rd(isl + 0x10), rd(isl + 0x14), rd(isl + 0x18));
    }
}

static int pr_step_recbad_get(void);
/* Records of region A: +0x10..+0x7C as floats, except what is known to be integer. */
static int scan_records(uint32_t a, const char *when, unsigned *budget, uint64_t *count)
{
    int bad = 0;
    for (unsigned n = 0; n < 8192; ++n) {
        uint8_t t = *(uint8_t *)GPTR(a);
        if (t != 2) break;
        for (unsigned off = 0x10; off < 0x80; off += 4) {
            uint32_t v = rd(a + off);
            if (!nonfinite(v)) continue;
            ++bad;
            ++*count;
            if (*budget < 40) {
                ++*budget;
                char lanes[160];
                int k = 0;
                for (unsigned o = 0x10; o < 0x60 && k < (int)sizeof lanes - 10; o += 4)
                    k += snprintf(lanes + k, sizeof lanes - k, "%08X ", rd(a + o));
                void_log("[probe] t=%.3f step %llu %s record %u +%02X = %08X split %d prebad %d lanes %s",
                    pr_secs(), (unsigned long long)pr_steps, when, n, off, v, pr_step_split,
                    pr_step_prebad, lanes);
                if (*budget <= 40) void_log("[probe]   recbad at the record loop %d", pr_step_recbad_get());
            }
            break;
        }
        a += 128;
    }
    return bad;
}

/* Probe 8: at 0x1020C01A (the record terminator store, after every body's builder vt+0x0C and before
 * the constraint builders) each entity of the island list (esp+0x5C, count esp+0x60) is checked: its
 * motion (+0x30 quaternion, +0x70 centre of mass) and its record (base + motion+8: +0x10 velocity,
 * +0x20 angular velocity, +0x30 inertia, +0x40 centre of mass). pk_probe_built then reports records
 * that went bad between here and the end of the constraint build. */
static int bad_lanes(uint32_t va, unsigned n);
static void log_floats(const char *tag, uint32_t va, unsigned n);
static void log_motion(uint32_t m);
static unsigned pr_recs_log;
static uint64_t pr_recs_bad_m, pr_recs_bad_r;
static int pr_step_recbad;
static void p7_track(uint32_t m);

void pk_probe_recs(uint32_t base, uint32_t end, uint32_t sp)
{
    uint32_t list = rd(sp + 0x5C), n = rd(sp + 0x60);
    pr_step_recbad = 0;
    for (uint32_t i = 0; i < n && i < 65536u; ++i) {
        uint32_t e = rd(list + 4 * i), m = e ? rd(e + 8) : 0;
        if (!m) continue;
        uint32_t off = rd(m + 8), rec = base + off;
        int mb = bad_lanes(m + 0x70, 3) | bad_lanes(m + 0x30, 4) << 4;
        int rb = rec + 0x80 <= end ? bad_lanes(rec + 0x10, 15) & 0x7777 : -1;
        if (!mb && !bad_lanes(m + 0x60, 3) && void_vm_readable(m, 0x100)) p7_track(m);
        if (!mb && !rb) continue;
        if (mb) ++pr_recs_bad_m;
        if (rb) ++pr_recs_bad_r;
        pr_step_recbad |= (mb ? 1 : 0) | (rb ? 2 : 0);
        if (pr_recs_log >= 30) continue;
        ++pr_recs_log;
        void_log("[probe8] t=%.3f step %llu entity %u/%u %08X motion %08X vt %08X record %u (+%X) motion bad %X "
            "record bad %X split(prev) %d", pr_secs(), (unsigned long long)pr_steps + 1, i, n, e, m, rd(m),
            off / 128u, off, mb, rb, pr_step_split);
        if (pr_recs_log <= 12) {
            log_motion(m);
            if (rb) log_floats("rec+10", rec + 0x10, 16);
        }
    }
}

void pk_probe_built(uint32_t sp, uint32_t base, uint32_t isl)
{
    ++pr_steps;
    if ((pr_steps & 16383u) == 0) summary();
    uint32_t b_start = base + rd(isl + 0x14) + 0x90;
    uint32_t b_cur = rd(sp + 0x14);   /* var_30 */
    uint32_t b_lim = rd(sp + 0x1C);   /* var_28: end of B in the scratch, or -1 after the switch */
    uint32_t c_start = rd(sp + 0x24); /* var_20 */
    uint32_t d_start = rd(sp + 0x2C); /* var_18 */
    uint32_t d_cur = rd(sp + 0x18);   /* var_2C, where the 0x400 terminator goes */
    uint32_t d_end = d_start + rd(isl + 0x10);
    uint32_t b_room = b_lim != 0xFFFFFFFFu ? b_lim : c_start;
    int over = 0;
    if (d_cur > d_end) over |= 1;
    if (b_lim != 0xFFFFFFFFu && b_cur > b_lim) over |= 2;
    if (b_lim == 0xFFFFFFFFu && b_cur > c_start) over |= 4;
    if (over) {
        ++pr_over;
        if (pr_log_over < 24) {
            ++pr_log_over;
            void_log("[probe] t=%.3f step %llu overrun %d: B cur %+d (room %+d) D cur %+d end %+d split %d",
                pr_secs(), (unsigned long long)pr_steps, over, (int)(b_cur - b_start), (int)(b_room - b_start),
                (int)(d_cur - d_start), (int)(d_end - d_start), pr_step_split);
        }
    }
    pr_step_prebad = scan_records(base, "pre", &pr_log_pre, &pr_pre_bad) ? 1 : 0;
    /* Raw dwords of B written this step; skipped when B was split over two blocks. */
    uint32_t b_last = b_lim != 0xFFFFFFFFu ? (b_cur < b_lim ? b_cur : b_lim) : b_start;
    unsigned hits = 0;
    for (uint32_t va = b_start; va + 4 <= b_last && va - b_start < 0x100000u; va += 4) {
        uint32_t v = rd(va);
        if (!nonfinite(v)) continue;
        ++hits;
        if (pr_log_rows < 40) {
            ++pr_log_rows;
            void_log("[probe] t=%.3f step %llu row dword B+%u = %08X split %d",
                pr_secs(), (unsigned long long)pr_steps, va - b_start, v, pr_step_split);
        }
    }
    if (hits) { ++pr_rows_bad; pr_step_prebad |= 2; }
}

static int pr_step_recbad_get(void) { return pr_step_recbad; }

void pk_probe_solved(uint32_t sp, uint32_t isl)
{
    uint32_t a3 = rd(sp + 8), a4 = rd(sp + 12);
    int bad = scan_records(a3, "post", &pr_log_post, &pr_post_bad);
    uint32_t n = rd(isl + 0x18);
    for (uint32_t i = 0; i < n && i < 65536u; ++i) {
        uint32_t v = rd(a4 + i * 4u);
        if (!nonfinite(v)) continue;
        ++pr_acc_bad;
        if (pr_log_post < 40) {
            ++pr_log_post;
            void_log("[probe] t=%.3f step %llu acc[%u] = %08X of %u split %d prebad %d",
                pr_secs(), (unsigned long long)pr_steps, i, v, n, pr_step_split, pr_step_prebad);
        }
        break;
    }
    if (bad && pr_log_post < 41) summary();
    pr_step_split = 0;
}

/* Probe 2: writers of a motion's world centre of mass (+0x70), which the solver copies into its
 * body records. Sites (tools/lift_painkiller.py NAN_GUARDS, all at function entry unless noted):
 *   0 sub_10204EC0 setCenterOfMass   a = vec
 *   1 sub_10204F20 setPosition       a = vec (-> +0xB0)
 *   2 sub_10205010 setPosAndRot      a = pos, b = quat
 *   3 sub_10205170 setTransform      a = 4x4 floats (rotation 0..10, translation 12..14)
 *   4 sub_10261A50 out = M * c + t   m = out, a = M, b = c (entry)
 *   5 sub_10261A50                   the same at its ret: out lanes
 *   6 sub_10205CE0, 7 sub_10206B10   updaters (pos += dt * vel), m = motion: its +0x70 on entry
 * Each site logs its first non-finite inputs with the last guest function entries (needs
 * -DRECOMP_TRACE, which --probe adds). */
extern VOID_HIDDEN uint32_t g_enter_trace[RECOMP_ENTER_SIZE];
extern VOID_HIDDEN uint32_t g_enter_idx;

static uint64_t pr_pos_bad[16], pr_pos_calls[16];
static unsigned pr_pos_log[16];
static void hw_on_bad(int site, uint32_t m);

static int bad_lanes(uint32_t va, unsigned n)
{
    int mask = 0;
    for (unsigned i = 0; i < n; ++i)
        if (nonfinite(rd(va + 4 * i))) mask |= 1 << i;
    return mask;
}

static void log_ring(int site)
{
    char line[600];
    int k = snprintf(line, sizeof line, "[probe2] site %d ring:", site);
    uint32_t end = g_enter_idx, count = end < 48 ? end : 48;
    for (uint32_t i = end - count; i != end && k < (int)sizeof line - 10; ++i)
        k += snprintf(line + k, sizeof line - k, " %08X", g_enter_trace[i & (RECOMP_ENTER_SIZE - 1)]);
    void_log("%s", line);
}

static void log_floats(const char *tag, uint32_t va, unsigned n)
{
    char line[400];
    int k = snprintf(line, sizeof line, "[probe2]   %s @%08X:", tag, va);
    for (unsigned i = 0; i < n && k < (int)sizeof line - 10; ++i)
        k += snprintf(line + k, sizeof line - k, " %08X", rd(va + 4 * i));
    void_log("%s", line);
}

static void log_motion(uint32_t m)
{
    if (!m) return;
    log_floats("m+20 com/quat", m + 0x20, 8);
    log_floats("m+40 vel", m + 0x40, 8);
    log_floats("m+60 com0/com", m + 0x60, 8);
    log_floats("m+80 rot", m + 0x80, 12);
    log_floats("m+B0 pos", m + 0xB0, 4);
}

void pk_probe_pos(int site, uint32_t m, uint32_t a, uint32_t b)
{
    ++pr_pos_calls[site];
    int bad = 0;
    switch (site) {
    case 0: case 1: bad = bad_lanes(a, 3); break;
    case 2: bad = bad_lanes(a, 3) | bad_lanes(b, 4) << 4; break;
    case 3: bad = bad_lanes(a, 15) & 0x7777; break;
    case 4: bad = (bad_lanes(a, 15) & 0x7777) | bad_lanes(b, 3) << 16; break;
    case 5: bad = bad_lanes(m, 3); break;
    case 11: bad = bad_lanes(a, 4); break;
    case 12: bad = bad_lanes(m + 0x30, 20); break;
    case 13: bad = a ? bad_lanes(a + 0x30, 20) : 0; break;
    case 14: bad = bad_lanes(m + 0xE0, 8); break;   /* sub_102060D0 (vt+0x74) reads +0xE0..+0xFC */
    case 15: bad = bad_lanes(m + 0xC0, 8); break;   /* sub_10207EA0 (vt+0x74) reads +0xC0..+0xDC */
    default: bad = bad_lanes(m + 0x70, 3); break;
    }
    if (!bad) return;
    if (site >= 6 && site <= 10) hw_on_bad(site, m);
    ++pr_pos_bad[site];
    if (pr_pos_log[site] >= 6 && (pr_pos_bad[site] & 4095u) != 0) return;
    ++pr_pos_log[site];
    int in_bad = site == 5 ? (bad_lanes(a, 15) & 0x7777) | bad_lanes(b, 3) << 16 : -1;
    void_log("[probe2] t=%.3f site %d bad %05X (inputs %05X) m %08X a %08X b %08X calls %llu bad %llu",
        pr_secs(), site, bad, in_bad, m, a, b, (unsigned long long)pr_pos_calls[site],
        (unsigned long long)pr_pos_bad[site]);
    if ((site <= 2 || site == 11) && a) log_floats("a", a, 4);
    if (site == 12 && rd(m + 0xC0)) { log_floats("inner", rd(m + 0xC0), 4); log_motion(rd(m + 0xC0)); }
    if (site == 13 && a) log_motion(a);
    if (site == 2 && b) log_floats("b", b, 4);
    if ((site == 3 || site == 4 || site == 5) && a) log_floats("M", a, 16);
    if ((site == 4 || site == 5) && b) log_floats("c", b, 4);
    if (site == 5) log_floats("out", m, 4);
    if (site <= 3 || site >= 6) log_motion(m);
    if (pr_pos_log[site] <= 3) log_ring(site);
}

/* Probe 2, site 8: hkRigidBody ctor sub_101FBFB0(cinfo) entry, position at cinfo+0x10. Logs the
 * cinfo, the enter ring and the guest return addresses found on the stack (a call before them). */
static unsigned pr_ctor_log;
static uint64_t pr_ctor_calls, pr_ctor_bad;

static int is_ret_addr(uint32_t v)
{
    if (v < 0x10001000u || v >= 0x30000000u || !void_vm_readable(v - 8, 8)) return 0;
    const uint8_t *p = (const uint8_t *)GPTR(v);
    return p[-5] == 0xE8 || (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10) ||
        (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10) || (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10) ||
        (p[-7] == 0xFF && (p[-6] & 0x38) == 0x10);
}

void pk_probe_ctor(uint32_t sp, uint32_t cinfo)
{
    ++pr_ctor_calls;
    int bad = bad_lanes(cinfo + 0x10, 3);
    if (!bad) return;
    ++pr_ctor_bad;
    if (pr_ctor_log >= 8 && (pr_ctor_bad & 255u) != 0) return;
    ++pr_ctor_log;
    void_log("[probe2] t=%.3f site 8 ctor bad %X cinfo %08X calls %llu bad %llu", pr_secs(), bad, cinfo,
        (unsigned long long)pr_ctor_calls, (unsigned long long)pr_ctor_bad);
    log_floats("cinfo+00", cinfo, 12);
    log_floats("cinfo+30", cinfo + 0x30, 12);
    log_floats("cinfo+60", cinfo + 0x60, 13);
    if (pr_ctor_log > 4) return;
    char line[700];
    int k = snprintf(line, sizeof line, "[probe2] site 8 stack:");
    for (uint32_t off = 0; off < 0x1000u && k < (int)sizeof line - 24; off += 4) {
        uint32_t v = rd(sp + off);
        if (is_ret_addr(v)) k += snprintf(line + k, sizeof line - k, " +%X:%08X", off, v);
    }
    void_log("%s", line);
    uint32_t end = g_enter_idx, count = end < 160 ? end : 160;
    for (uint32_t i = end - count; i != end;) {
        k = snprintf(line, sizeof line, "[probe2] site 8 ring -%u:", end - i);
        for (int j = 0; j < 40 && i != end; ++j, ++i)
            k += snprintf(line + k, sizeof line - k, " %08X", g_enter_trace[i & (RECOMP_ENTER_SIZE - 1)]);
        void_log("%s", line);
    }
}

/* Probe 6: hardware watchpoints on fresh motions (perf_event_open breakpoints, Linux arm64: 4
 * watchpoint registers). The ctor's ret (0x101FC145, eax = hkRigidBody, motion at +8) arms a slot
 * on the motion: two slots follow the newest 120 kg proxies (inverse mass 3C088889), two the
 * newest gibs (3FC7FFFE). Mode (debug.pk.hwmode): z4 (default) watches +0x78..+0x7F (com z, w) of
 * 4 motions, xyz2 watches +0x70 and +0x78 of 2 motions, off disables. Each slot samples every
 * write (sample_period 1) into an overwrite ring (write_backward, read-only mapping): ip, tid, time,
 * user callchain, user registers x0..x30/sp/pc, taken before the store executes. The integrator
 * entries (sites 6, 7, 10) find a motion's +0x70 lanes non-finite; for a watched motion the newest
 * samples name the store that wrote them (offsets into libpainkiller.so: llvm-symbolizer). */
#include <dlfcn.h>
#include <errno.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#ifndef PERF_EVENT_IOC_MODIFY_ATTRIBUTES
#define PERF_EVENT_IOC_MODIFY_ATTRIBUTES _IOW('$', 11, struct perf_event_attr *)
#endif

/* Probe 9: finds the writer that corrupts an island motion between solver steps. pk_probe_recs
 * (0x1020C01A) and pk_probe_ctor_done add motions (p7_track) to an open-addressing set of P9_CAP VAs
 * with the vtable seen; every P9_EVERY+1 RECOMP_ENTERs on the game thread pk_watch_slow scans all of
 * them: quaternion +0x30..+0x3C, previous centre of mass +0x60..+0x68, centre of mass +0x70..+0x78. A
 * motion whose vtable changed is dropped. A bad motion is logged with the unique guest functions
 * entered since the last clean scan (with counts), the last 64 raw entries and the host backtrace
 * (L+offset: llvm-symbolizer), then dropped. */
#include <pthread.h>
#include <unwind.h>

#define P9_CAP 8192u
#define P9_EVERY 4095u
#define P9_TOMB 1u
VOID_HIDDEN uint32_t g_pk_watch_n;   /* 1 once probe 9 tracks a motion */
static uint32_t p9_m[P9_CAP], p9_vt[P9_CAP];
static unsigned p9_live, p9_tombs, p9_rep, p9_full_log;
static uint32_t p9_clean_idx;
static uint64_t p9_scans, p9_added, p9_dropped, p9_bad, p9_full;
static pthread_t p9_thread;

static unsigned p9_hash(uint32_t m) { return (unsigned)((m >> 3) * 2654435761u) >> 19; }

static void p9_put(uint32_t m, uint32_t vt)
{
    unsigned h = p9_hash(m), tomb = P9_CAP, empty = P9_CAP;
    for (unsigned n = 0; n < P9_CAP; ++n, h = (h + 1) & (P9_CAP - 1)) {
        uint32_t v = p9_m[h];
        if (v == m) { p9_vt[h] = vt; return; }
        if (v == P9_TOMB) { if (tomb == P9_CAP) tomb = h; continue; }
        if (v == 0) { empty = h; break; }
    }
    unsigned slot = tomb != P9_CAP ? tomb : empty;
    if (slot == P9_CAP) return;
    if (slot == tomb) --p9_tombs;
    p9_m[slot] = m;
    p9_vt[slot] = vt;
    ++p9_live;
    ++p9_added;
}

static void p9_rehash(void)
{
    static uint32_t tm[P9_CAP], tv[P9_CAP];
    unsigned n = 0;
    for (unsigned i = 0; i < P9_CAP; ++i)
        if (p9_m[i] > P9_TOMB) { tm[n] = p9_m[i]; tv[n] = p9_vt[i]; ++n; }
    memset(p9_m, 0, sizeof p9_m);
    p9_live = p9_tombs = 0;
    uint64_t added = p9_added;
    for (unsigned i = 0; i < n; ++i) p9_put(tm[i], tv[i]);
    p9_added = added;
}

static void p7_track(uint32_t m)
{
    if (!g_pk_watch_n) {
        p9_thread = pthread_self();
        g_pk_watch_n = 1;
        void_log("[probe7] t=%.3f probe9: tracking up to %u island motions, scan every %u entries, ring %u",
            pr_secs(), P9_CAP, P9_EVERY + 1, (unsigned)RECOMP_ENTER_SIZE);
    }
    if (!pthread_equal(pthread_self(), p9_thread)) return;
    if (p9_live + p9_tombs >= P9_CAP * 3 / 4) {
        if (p9_tombs > P9_CAP / 8) p9_rehash();
        if (p9_live + p9_tombs >= P9_CAP * 3 / 4) {
            ++p9_full;
            if (p9_full_log++ < 4)
                void_log("[probe7] t=%.3f set full: live %u tombs %u", pr_secs(), p9_live, p9_tombs);
            return;
        }
    }
    p9_put(m, rd(m));
}

struct p7_bt { char *line; int k, cap, n; uintptr_t base; };

static _Unwind_Reason_Code p7_bt_cb(struct _Unwind_Context *ctx, void *arg)
{
    struct p7_bt *b = arg;
    uintptr_t ip = _Unwind_GetIP(ctx);
    if (!ip || b->n >= 28 || b->k > b->cap - 24) return _URC_END_OF_STACK;
    b->k += snprintf(b->line + b->k, b->cap - b->k, " L+%lx", (unsigned long)(ip - b->base));
    ++b->n;
    return _URC_NO_REASON;
}

#define P9_UNIQ 1024u
static void p7_report(unsigned i, uint32_t lanes, uint32_t now)
{
    uint32_t m = p9_m[i];
    void_log("[probe7] t=%.3f scan %llu motion %08X vt %08X im %08X bad lanes %03X (quat 0-3, com0 4-6, "
        "com 8-10), clean scan %u entries ago, cur %08X, live %u added %llu dropped %llu bad %llu",
        pr_secs(), (unsigned long long)p9_scans, m, p9_vt[i], rd(m + 0x2C), lanes, now - p9_clean_idx,
        g_cur_func, p9_live, (unsigned long long)p9_added, (unsigned long long)p9_dropped,
        (unsigned long long)p9_bad);
    log_motion(m);
    log_floats("m+C0", m + 0xC0, 16);
    /* unique function VAs of the window, in first-entry order */
    static uint32_t uv[P9_UNIQ], uc[P9_UNIQ];
    unsigned nu = 0, over = 0;
    uint32_t span = now - p9_clean_idx;
    if (span > RECOMP_ENTER_SIZE - 64u) span = RECOMP_ENTER_SIZE - 64u;
    uint32_t from = now - span;
    for (uint32_t j = from; j != now; ++j) {
        uint32_t v = g_enter_trace[j & (RECOMP_ENTER_SIZE - 1)];
        unsigned u = 0;
        while (u < nu && uv[u] != v) ++u;
        if (u < nu) { ++uc[u]; continue; }
        if (nu == P9_UNIQ) { ++over; continue; }
        uv[nu] = v;
        uc[nu++] = 1;
    }
    char line[1200];
    int k = 0;
    unsigned part = 0;
    for (unsigned u = 0; u < nu; ++u) {
        if (k == 0)
            k = snprintf(line, sizeof line, "[probe7]   uniq %u/%u (window %u, over %u):", part, nu, span, over);
        k += snprintf(line + k, sizeof line - k, " %08X:%u", uv[u], uc[u]);
        if (k > (int)sizeof line - 24) { void_log("%s", line); k = 0; ++part; }
    }
    if (k) void_log("%s", line);
    k = snprintf(line, sizeof line, "[probe7]   last 64:");
    for (uint32_t j = now - 64u; j != now; ++j)
        k += snprintf(line + k, sizeof line - k, " %08X", g_enter_trace[j & (RECOMP_ENTER_SIZE - 1)]);
    void_log("%s", line);
    Dl_info di;
    struct p7_bt b = { line, 0, (int)sizeof line, 0, 0 };
    if (dladdr((void *)p7_report, &di)) b.base = (uintptr_t)di.dli_fbase;
    b.k = snprintf(line, sizeof line, "[probe7]   host bt:");
    _Unwind_Backtrace(p7_bt_cb, &b);
    void_log("%s", line);
}

void pk_watch_slow(uint32_t va)
{
    (void)va;
    uint32_t now = g_enter_idx;
    if (now & P9_EVERY) return;
    if (!pthread_equal(pthread_self(), p9_thread)) return;
    ++p9_scans;
    for (unsigned i = 0; i < P9_CAP; ++i) {
        uint32_t m = p9_m[i];
        if (m <= P9_TOMB) continue;
        if (!void_vm_readable(m, 0x100) || rd(m) != p9_vt[i]) {
            p9_m[i] = P9_TOMB; --p9_live; ++p9_tombs; ++p9_dropped;
            continue;
        }
        uint32_t lanes = 0;
        for (unsigned l = 0; l < 4; ++l) if (nonfinite(rd(m + 0x30 + 4 * l))) lanes |= 1u << l;
        for (unsigned l = 0; l < 3; ++l) if (nonfinite(rd(m + 0x60 + 4 * l))) lanes |= 1u << (4 + l);
        for (unsigned l = 0; l < 3; ++l) if (nonfinite(rd(m + 0x70 + 4 * l))) lanes |= 1u << (8 + l);
        if (!lanes) continue;
        ++p9_bad;
        if (p9_rep++ < 8) p7_report(i, lanes, now);
        p9_m[i] = P9_TOMB; --p9_live; ++p9_tombs;
    }
    if ((p9_scans & 0x3FFFu) == 0)
        void_log("[probe7] t=%.3f scans %llu live %u tombs %u added %llu dropped %llu bad %llu full %llu",
            pr_secs(), (unsigned long long)p9_scans, p9_live, p9_tombs, (unsigned long long)p9_added,
            (unsigned long long)p9_dropped, (unsigned long long)p9_bad, (unsigned long long)p9_full);
    if ((p9_scans & 0x3FFFu) == 0)
        void_log("[probe7] t=%.3f vt74 calls %llu/%llu bad %llu/%llu", pr_secs(),
            (unsigned long long)pr_pos_calls[14], (unsigned long long)pr_pos_calls[15],
            (unsigned long long)pr_pos_bad[14], (unsigned long long)pr_pos_bad[15]);
    p9_clean_idx = now;
}

#define HW_SLOTS 4
#define HW_RING_PAGES 64
#define HW_NREGS 33
struct hw_slot {
    int fd;
    uint8_t *map, *data;
    uint64_t data_size, map_len, addr, t_armed;
    uint32_t m, off, armed, reported;
};
static struct hw_slot hw[HW_SLOTS];
static uint64_t hw_dummy[HW_SLOTS] __attribute__((aligned(16)));
static int hw_state, hw_xyz2, hw_tid;
static unsigned hw_rr[2], hw_unwatched_log, hw_reports, hw_modify_fail;
static uint64_t hw_arms, hw_bad_watched, hw_bad_unwatched;
static uintptr_t hw_base;

static uint64_t hw_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static void hw_attr(struct perf_event_attr *a, uint64_t addr)
{
    memset(a, 0, sizeof *a);
    a->type = PERF_TYPE_BREAKPOINT;
    a->size = sizeof *a;
    a->bp_type = HW_BREAKPOINT_W;
    a->bp_addr = addr;
    a->bp_len = HW_BREAKPOINT_LEN_8;
    a->sample_period = 1;
    a->sample_type = PERF_SAMPLE_IP | PERF_SAMPLE_TID | PERF_SAMPLE_TIME | PERF_SAMPLE_ADDR |
        PERF_SAMPLE_CALLCHAIN | PERF_SAMPLE_REGS_USER;
    a->sample_regs_user = (1ull << HW_NREGS) - 1;
    a->sample_max_stack = 24;
    a->exclude_kernel = 1;
    a->exclude_hv = 1;
    a->exclude_callchain_kernel = 1;
    a->write_backward = 1;
    a->use_clockid = 1;
    a->clockid = CLOCK_MONOTONIC;
}

static int hw_open(struct hw_slot *s, uint64_t addr)
{
    struct perf_event_attr a;
    hw_attr(&a, addr);
    int fd = (int)syscall(__NR_perf_event_open, &a, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
    if (fd < 0) return -errno;
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t len = page * (1 + HW_RING_PAGES);
    void *p = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { int e = errno; close(fd); return -e - 1000; }
    struct perf_event_mmap_page *mp = (struct perf_event_mmap_page *)p;
    s->fd = fd;
    s->map = (uint8_t *)p;
    s->map_len = len;
    s->data = s->map + (mp->data_offset ? mp->data_offset : page);
    s->data_size = mp->data_size ? mp->data_size : page * HW_RING_PAGES;
    s->addr = addr;
    return 0;
}

static void hw_init(void)
{
    hw_state = -1;
    char v[92] = "";
    __system_property_get("debug.pk.hwmode", v);
    if (!strcmp(v, "off")) { void_log("[probe6] hardware watch off (debug.pk.hwmode)"); return; }
    hw_xyz2 = !strcmp(v, "xyz2");
    hw_tid = (int)gettid();
    Dl_info di;
    if (dladdr((void *)&hw_init, &di) && di.dli_fbase) hw_base = (uintptr_t)di.dli_fbase;
    for (int i = 0; i < HW_SLOTS; ++i) {
        int rc = hw_open(&hw[i], (uint64_t)(uintptr_t)&hw_dummy[i]);
        if (rc) {
            void_log("[probe6] perf_event_open slot %d failed: %d (%s)", i, rc,
                strerror(rc <= -1000 ? -rc - 1000 : -rc));
            for (int j = 0; j < i; ++j) { munmap(hw[j].map, hw[j].map_len); close(hw[j].fd); }
            return;
        }
    }
    hw_state = 1;
    void_log("[probe6] hardware watch ready: %d slots, mode %s, ring %u pages, tid %d, lib base %p", HW_SLOTS,
        hw_xyz2 ? "xyz2 (+0x70, +0x78 of 2 motions)" : "z4 (+0x78 of 4 motions)", HW_RING_PAGES, hw_tid,
        (void *)hw_base);
}

static void hw_report(int i, const char *why);

static int hw_set(int i, uint32_t m, uint32_t off)
{
    struct hw_slot *s = &hw[i];
    if (s->m && !s->reported && void_vm_readable(s->m + 0x70, 16) && bad_lanes(s->m + 0x70, 3))
        hw_report(i, "evicted");
    uint64_t addr = (uint64_t)(uintptr_t)GPTR(m + off);
    struct perf_event_attr a;
    hw_attr(&a, addr);
    if (ioctl(s->fd, PERF_EVENT_IOC_MODIFY_ATTRIBUTES, &a) != 0) {
        if (hw_modify_fail++ < 3) void_log("[probe6] modify slot %d failed: %s; reopening", i, strerror(errno));
        munmap(s->map, s->map_len);
        close(s->fd);
        int rc = hw_open(s, addr);
        if (rc) {
            void_log("[probe6] reopen slot %d failed: %d; hardware watch stops", i, rc);
            hw_state = -1;
            return -1;
        }
    }
    s->addr = addr;
    s->m = m;
    s->off = off;
    s->armed = g_enter_idx;
    s->t_armed = hw_now();
    s->reported = 0;
    return 0;
}

static void hw_arm(uint32_t m, int cls)
{
    if (!hw_state) hw_init();
    if (hw_state < 0) return;
    if ((int)gettid() != hw_tid) return;   /* the breakpoints belong to the first ctor's thread */
    ++hw_arms;
    if (hw_xyz2) {
        if (!hw_set(cls * 2, m, 0x70)) hw_set(cls * 2 + 1, m, 0x78);
    } else {
        hw_set(cls * 2 + (int)(hw_rr[cls]++ & 1u), m, 0x78);
    }
}

static void hw_copy(const struct hw_slot *s, uint64_t pos, void *dst, size_t n)
{
    for (size_t k = 0; k < n; ++k) ((uint8_t *)dst)[k] = s->data[(pos + k) & (s->data_size - 1)];
}

static void hw_frame(char *line, int *k, size_t cap, uint64_t ip)
{
    if (ip >= hw_base && hw_base && ip - hw_base < 0x40000000u) {
        *k += snprintf(line + *k, cap - *k, " L+%llx", (unsigned long long)(ip - hw_base));
        return;
    }
    Dl_info di;
    if (dladdr((void *)(uintptr_t)ip, &di) && di.dli_fname) {
        const char *b = strrchr(di.dli_fname, '/');
        *k += snprintf(line + *k, cap - *k, " %s+%llx", b ? b + 1 : di.dli_fname,
            (unsigned long long)(ip - (uintptr_t)di.dli_fbase));
    } else {
        *k += snprintf(line + *k, cap - *k, " %llx", (unsigned long long)ip);
    }
}

static void hw_report(int i, const char *why)
{
    struct hw_slot *s = &hw[i];
    s->reported = 1;
    if (hw_reports >= 24) return;
    ++hw_reports;
    uint64_t now = hw_now();
    void_log("[probe6] t=%.3f REPORT (%s) slot %d motion %08X +%X host %llx, armed %u entries / %.1f ms ago, "
        "tid %d (watch tid %d)", pr_secs(), why, i, s->m, s->off, (unsigned long long)s->addr,
        g_enter_idx - s->armed, (double)(now - s->t_armed) / 1e6, (int)gettid(), hw_tid);
    log_motion(s->m);
    uint32_t bad_bits[4];
    for (int l = 0; l < 4; ++l) bad_bits[l] = rd(s->m + 0x70 + 4 * l);
    struct perf_event_mmap_page *mp = (struct perf_event_mmap_page *)s->map;
    uint64_t head = __atomic_load_n(&mp->data_head, __ATOMIC_ACQUIRE);
    uint64_t pos = head, done = 0;
    unsigned shown = 0, total = 0;
    static uint64_t rec[640];
    char line[1400];
    while (done + sizeof(struct perf_event_header) <= s->data_size && shown < 12) {
        struct perf_event_header h;
        hw_copy(s, pos, &h, sizeof h);
        if (!h.size || done + h.size > s->data_size) break;
        if (h.type == PERF_RECORD_SAMPLE && h.size <= sizeof rec) {
            hw_copy(s, pos, rec, h.size);
            const uint64_t *p = rec + 1, *end = rec + h.size / 8;
            uint64_t ip = *p++;
            uint32_t tid = (uint32_t)(*p++ >> 32);
            uint64_t t = *p++;
            uint64_t addr = *p++;
            uint64_t nr = p < end ? *p++ : 0;
            const uint64_t *ips = p;
            p += nr;
            ++total;
            if (addr == s->addr && p <= end) {
                int k = snprintf(line, sizeof line, "[probe6]  #%u -%.3f ms tid %u ip", shown,
                    (double)(int64_t)(now - t) / 1e6, tid);
                hw_frame(line, &k, sizeof line, ip);
                k += snprintf(line + k, sizeof line - k, " insn %08X chain:", (hw_base && ip - hw_base < 0x40000000u) ? *(const uint32_t *)(uintptr_t)ip : 0u);
                for (uint64_t c = 0; c < nr && k < (int)sizeof line - 40; ++c)
                    if (ips[c] < (uint64_t)-4096) hw_frame(line, &k, sizeof line, ips[c]);
                void_log("%s", line);
                uint64_t abi = p < end ? *p++ : 0;
                if (abi && p + HW_NREGS <= end && shown < 4) {
                    k = snprintf(line, sizeof line, "[probe6]  #%u regs:", shown);
                    for (int r = 0; r < HW_NREGS && k < (int)sizeof line - 24; ++r)
                        k += snprintf(line + k, sizeof line - k, " %d=%llx", r, (unsigned long long)p[r]);
                    void_log("%s", line);
                    for (int r = 0; r < 31; ++r)
                        for (int l = 0; l < 4; ++l)
                            if (nonfinite(bad_bits[l]) && ((uint32_t)p[r] == bad_bits[l] ||
                                    (uint32_t)(p[r] >> 32) == bad_bits[l]))
                                void_log("[probe6]  #%u x%d holds lane %d bits %08X", shown, r, l, bad_bits[l]);
                }
                ++shown;
            }
        }
        pos += h.size;
        done += h.size;
    }
    void_log("[probe6]  ring: %u samples read, %u shown for this address (head %llx)", total, shown,
        (unsigned long long)head);
    log_ring(9);
}

static void hw_on_bad(int site, uint32_t m)
{
    if (hw_state <= 0) return;
    for (int i = 0; i < HW_SLOTS; ++i)
        if (hw[i].m == m) {
            ++hw_bad_watched;
            if (!hw[i].reported) {
                char why[32];
                snprintf(why, sizeof why, "site %d", site);
                hw_report(i, why);
            }
            return;
        }
    ++hw_bad_unwatched;
    if (hw_unwatched_log < 8 || (hw_bad_unwatched & 1023u) == 0) {
        ++hw_unwatched_log;
        void_log("[probe6] t=%.3f site %d bad motion %08X (im %08X) not watched; watched %08X %08X %08X %08X, "
            "arms %llu, bad watched %llu unwatched %llu", pr_secs(), site, m, rd(m + 0x2C), hw[0].m, hw[1].m,
            hw[2].m, hw[3].m, (unsigned long long)hw_arms, (unsigned long long)hw_bad_watched,
            (unsigned long long)hw_bad_unwatched);
    }
}

void pk_probe_ctor_done(uint32_t body, uint32_t cinfo, uint32_t ret)
{
    (void)cinfo; (void)ret;
    uint32_t m = rd(body + 8);
    if (!m || !void_vm_readable(m, 0x100)) return;
    int bad = bad_lanes(m + 0x70, 3) | bad_lanes(m + 0xB0, 3) << 4;
    if (bad) {
        void_log("[probe6] t=%.3f ctor exit already bad %X motion %08X", pr_secs(), bad, m);
        return;
    }
    p7_track(m);
    uint32_t im = rd(m + 0x2C);
    if (im == 0x3C088889u) hw_arm(m, 0);
    else if (im == 0x3FC7FFFEu || im == 0x3FC80000u) hw_arm(m, 1);
    if (hw_arms && (hw_arms & 1023u) == 0)
        void_log("[probe6] t=%.3f arms %llu, bad watched %llu unwatched %llu, reports %u", pr_secs(),
            (unsigned long long)hw_arms, (unsigned long long)hw_bad_watched, (unsigned long long)hw_bad_unwatched,
            hw_reports);
}

#endif /* PK_SOLVER_PROBE */
