/* QA benchmark window (development only, nothing runs until asked).
 *
 * The port command "__port__/bench/<seconds>[/<label>]" (Lua io.open, e.g. through
 * debug.pk.lua) records the interval of every present during the next <seconds> and
 * then logs one summary; "bench/0" ends an active window at the next present:
 *   [bench] <label>: <n> frames in <s> s, avg <fps> fps, 1% low <fps>, 0.1% low <fps>;
 *           frame ms p50/p99/p99.9/max; frames over 25 / 34 ms; game thread CPU per
 *           frame; process CPU; draws per frame; GPU loading and clock when readable
 *   [bench] <label> threads: the threads that used the most CPU in the window
 * Lows are the average frame time of the slowest 1 % / 0.1 % of the window's frames,
 * as frames per second (the "1% low average" of CapFrameX/OCAT). The window is
 * measured on the thread that presents (the game thread), so a frame interval is
 * present-to-present, the cadence the display receives. */
#include "pkr_internal.h"
#include "../host/host.h"
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { BENCH_THREADS = 160, BENCH_MAX_FRAMES = 1000 * 600 };

typedef struct { int tid; char name[20]; uint64_t ticks; } bench_thread;

static int read_small(const char *path, char *buf, size_t cap);
static pthread_mutex_t bench_lock = PTHREAD_MUTEX_INITIALIZER;
static int bench_pending_s;
static int bench_stop;
static char bench_pending_label[64];

static struct {
    int active;
    char label[64];
    uint64_t start_ns, end_ns, last_ns;
    uint64_t game_cpu_ns, proc_cpu_ns, draws;
    uint32_t *intervals_us;
    uint32_t *cpu_us;             /* the presenting thread's CPU time in each interval */
    uint64_t last_cpu_ns;
    uint32_t count;
    bench_thread threads[BENCH_THREADS];
    int thread_count;
    uint64_t gpu_load_sum, gpu_freq_sum, gpu_samples, gpu_next_ns;
    uint64_t gpu_time_ns, gpu_time_max, gpu_frames;
    uint64_t gc_count, gc_ns;
    uint64_t phys[13];
    uint64_t sched_run_ns, sched_wait_ns, sched_slices;
} B;

/* /proc/thread-self/schedstat: time on the CPU, time runnable but waiting, timeslices. */
static int read_schedstat(uint64_t *run, uint64_t *wait, uint64_t *slices)
{
    char text[128];
    if (!read_small("/proc/thread-self/schedstat", text, sizeof text)) return 0;
    unsigned long long a = 0, b = 0, c = 0;
    if (sscanf(text, "%llu %llu %llu", &a, &b, &c) != 3) return 0;
    *run = a; *wait = b; *slices = c;
    return 1;
}

extern void pk_lua_gc_stats(uint64_t *count, uint64_t *ns, uint64_t *max_ns);
extern void pk_lua_gc_reset_max(void);
extern void pk_phys_stats(uint64_t *out);   /* host/pk_native.c physics scope, 13 counters */
extern void pk_phys_reset_max(void);

int pkr_bench_wants_gpu(void) { return B.active; }

void pkr_bench_gpu_frame(uint64_t gpu_ns)
{
    if (!B.active || gpu_ns > 2000000000ull) return;
    B.gpu_time_ns += gpu_ns;
    if (gpu_ns > B.gpu_time_max) B.gpu_time_max = gpu_ns;
    ++B.gpu_frames;
}

void pkr_bench_request(int seconds, const char *label)
{
    if (seconds < 0 || seconds > 600) return;
    if (!seconds) { __atomic_store_n(&bench_stop, 1, __ATOMIC_RELEASE); return; }
    pthread_mutex_lock(&bench_lock);
    bench_pending_s = seconds;
    snprintf(bench_pending_label, sizeof bench_pending_label, "%s", label && *label ? label : "window");
    pthread_mutex_unlock(&bench_lock);
}

static uint64_t clock_ns(clockid_t id)
{
    struct timespec ts;
    clock_gettime(id, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* utime + stime of /proc/self/task/<tid>/stat, and the thread's name. */
static int read_task(int tid, char *name, size_t name_cap, uint64_t *ticks)
{
    char path[64], text[512];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0) return 0;
    text[n] = 0;
    char *open_paren = strchr(text, '('), *close_paren = strrchr(text, ')');
    if (!open_paren || !close_paren || close_paren < open_paren) return 0;
    size_t len = (size_t)(close_paren - open_paren - 1);
    if (len >= name_cap) len = name_cap - 1;
    memcpy(name, open_paren + 1, len);
    name[len] = 0;
    /* fields after ")": state(3) ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime(14) stime(15) */
    char *p = close_paren + 2;
    unsigned long long utime = 0, stime = 0;
    if (sscanf(p, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2) return 0;
    *ticks = utime + stime;
    return 1;
}

static int snapshot_threads(bench_thread *out, int cap)
{
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dir)) && n < cap) {
        int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        if (read_task(tid, out[n].name, sizeof out[n].name, &out[n].ticks)) { out[n].tid = tid; ++n; }
    }
    closedir(dir);
    return n;
}

/* MediaTek: the GPU's current OPP clock, when the app may read it (GED's loading reads 0 without root). */
static int read_small(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    return 1;
}

static void sample_gpu(uint64_t now)
{
    if (now < B.gpu_next_ns) return;
    B.gpu_next_ns = now + 100000000ull;
    char text[256];
    long freq = 0;
    if (!read_small("/proc/gpufreq/gpufreq_var_dump", text, sizeof text)) return;
    const char *f = strstr(text, "g_cur_opp_freq = ");
    if (!f) return;
    freq = strtol(f + 17, NULL, 10);
    B.gpu_freq_sum += (uint64_t)(freq < 0 ? 0 : freq);
    ++B.gpu_samples;
}

static int cmp_desc(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? 1 : x > y ? -1 : 0;
}

static double low_fps(const uint32_t *desc, uint32_t n, double fraction)
{
    uint32_t k = (uint32_t)((double)n * fraction + 0.999999);
    if (k < 1) k = 1;
    if (k > n) k = n;
    double sum = 0;
    for (uint32_t i = 0; i < k; ++i) sum += desc[i];
    return sum > 0 ? 1e6 * k / sum : 0;
}

static double percentile_ms(const uint32_t *desc, uint32_t n, double q)
{
    /* desc is sorted slowest first: the q-quantile of the ascending order */
    uint32_t i = (uint32_t)((1.0 - q) * (double)(n - 1) + 0.5);
    if (i >= n) i = n - 1;
    return desc[i] / 1000.0;
}

#ifdef PK_PGO_GEN
/* Instrumented builds (tools/build_android.py --pgo-gen, development only): the counters of
 * each window, and of the level load before it, go to a file of their own and start again
 * from zero, so the files add up without double counts (llvm-profdata merge on the host). */
#include <sys/stat.h>
extern int __llvm_profile_write_file(void);
extern void __llvm_profile_set_filename(const char *name);
extern void __llvm_profile_reset_counters(void);
static void pgo_dump(const char *label)
{
    static int serial;
    char path[256];
    (void)mkdir("/sdcard/Painkiller/userdata/pgo", 0775);
    snprintf(path, sizeof path, "/sdcard/Painkiller/userdata/pgo/pk-%d-%d.profraw", (int)getpid(), serial++);
    uint64_t t0 = clock_ns(CLOCK_MONOTONIC);
    __llvm_profile_set_filename(path);
    int rc = __llvm_profile_write_file();
    __llvm_profile_reset_counters();
    void_log("[bench] %s: PGO profile %s rc=%d (%.0f ms)", label, path, rc,
             (double)(clock_ns(CLOCK_MONOTONIC) - t0) / 1e6);
}
#endif

static void finish(pkr_device *d, uint64_t now)
{
    uint32_t n = B.count;
    double wall = (double)(now - B.start_ns) / 1e9;
    uint64_t game_cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID) - B.game_cpu_ns;
    uint64_t proc_cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID) - B.proc_cpu_ns;
    uint64_t draws = d->total_draws - B.draws;
    if (n < 2 || wall <= 0) { void_log("[bench] %s: too few frames (%u)", B.label, n); goto done; }
    {
        /* The slowest frames with the CPU the game thread spent in them: work (CPU close to
         * the interval) or a wait (the thread slept: swap, GPU, preemption). */
        char slow[640];
        int su = snprintf(slow, sizeof slow, "[bench] %s slowest (ms wall/cpu):", B.label);
        uint8_t *taken = (uint8_t *)calloc(n, 1);
        for (int k = 0; k < 10 && taken; ++k) {
            uint32_t best = 0, at = 0;
            for (uint32_t i = 0; i < n; ++i) if (!taken[i] && B.intervals_us[i] >= best) { best = B.intervals_us[i]; at = i; }
            taken[at] = 1;
            if (su < (int)sizeof slow - 32)
                su += snprintf(slow + su, sizeof slow - (size_t)su, " %.1f/%.1f@%u", best / 1000.0, B.cpu_us[at] / 1000.0, at);
        }
        free(taken);
        void_log("%s", slow);
    }
    qsort(B.intervals_us, n, sizeof *B.intervals_us, cmp_desc);
    uint32_t over25 = 0, over34 = 0;
    for (uint32_t i = 0; i < n; ++i) { over25 += B.intervals_us[i] > 25000; over34 += B.intervals_us[i] > 34000; }
    long cores = sysconf(_SC_NPROCESSORS_CONF);
    if (cores <= 0) cores = 1;
    char gpu[160] = "gpu n/a";
    int gu = 0;
    if (B.gpu_frames)
        gu = snprintf(gpu, sizeof gpu, "gpu %.2f ms/frame (%.1f%% busy, max %.2f ms, %llu frames)",
                      (double)B.gpu_time_ns / 1e6 / (double)B.gpu_frames,
                      100.0 * (double)B.gpu_time_ns / (double)B.gpu_frames * (double)n / 1e9 / wall,
                      (double)B.gpu_time_max / 1e6, (unsigned long long)B.gpu_frames);
    if (B.gpu_samples && gu >= 0 && gu < (int)sizeof gpu - 40)
        snprintf(gpu + gu, sizeof gpu - (size_t)gu, "%sclock %.0f MHz", gu ? ", " : "",
                 (double)B.gpu_freq_sum / B.gpu_samples / 1000.0);
    void_log("[bench] %s: %u frames in %.2f s, avg %.2f fps, 1%% low %.2f fps, 0.1%% low %.2f fps; "
             "frame ms p50 %.2f p99 %.2f p99.9 %.2f max %.2f; over 25 ms %u, over 34 ms %u; "
             "game thread %.2f ms cpu/frame (%.1f%%); process cpu %.1f%% of a core (%.1f%% of %ld); "
             "%.0f draws/frame; %s",
             B.label, n, wall, n / wall, low_fps(B.intervals_us, n, 0.01), low_fps(B.intervals_us, n, 0.001),
             percentile_ms(B.intervals_us, n, 0.5), percentile_ms(B.intervals_us, n, 0.99),
             percentile_ms(B.intervals_us, n, 0.999), B.intervals_us[0] / 1000.0, over25, over34,
             (double)game_cpu / 1e6 / n, 100.0 * (double)game_cpu / 1e9 / wall,
             100.0 * (double)proc_cpu / 1e9 / wall, 100.0 * (double)proc_cpu / 1e9 / wall / (double)cores, cores,
             (double)draws / n, gpu);
    {
        uint64_t gc_count, gc_ns, gc_max;
        pk_lua_gc_stats(&gc_count, &gc_ns, &gc_max);
        gc_count -= B.gc_count;
        gc_ns -= B.gc_ns;
        void_log("[bench] %s lua gc: %llu collections, %.2f ms each, max %.2f ms, %.2f ms/s", B.label,
                 (unsigned long long)gc_count, gc_count ? gc_ns / 1e6 / (double)gc_count : 0.0, gc_max / 1e6,
                 gc_ns / 1e6 / wall);
    }
    {
        uint64_t p[13];
        pk_phys_stats(p);
        for (int i = 0; i < 13; ++i)
            if (i != 4) p[i] -= B.phys[i];
        void_log("[bench] %s physics: %llu ticks, %llu steps (%.2f/tick), %.2f ms/step, max %.1f ms, "
                 "steps %.1f ms/s, tick %.1f ms/s; steps per tick 0:%llu 1:%llu 2:%llu 3:%llu 4-7:%llu 8-15:%llu; "
                 "outside ticks %lld", B.label, (unsigned long long)p[0], (unsigned long long)p[1],
                 p[0] ? (double)p[1] / (double)p[0] : 0.0, p[1] ? p[3] / 1e6 / (double)p[1] : 0.0, p[4] / 1e6,
                 p[3] / 1e6 / wall, p[2] / 1e6 / wall, (unsigned long long)p[7], (unsigned long long)p[8],
                 (unsigned long long)p[9], (unsigned long long)p[10], (unsigned long long)p[11],
                 (unsigned long long)p[12], (long long)(p[1] - p[5]));
    }
    {
        uint64_t run = 0, wait = 0, slices = 0;
        if (read_schedstat(&run, &wait, &slices))
            void_log("[bench] %s game thread sched: running %.1f%%, runnable waiting %.1f%%, %.1f slices/frame", B.label,
                     100.0 * (double)(run - B.sched_run_ns) / 1e9 / wall, 100.0 * (double)(wait - B.sched_wait_ns) / 1e9 / wall,
                     (double)(slices - B.sched_slices) / n);
    }
    /* Threads: the CPU each used in the window, the busiest first. */
    static bench_thread end[BENCH_THREADS];
    int end_count = snapshot_threads(end, BENCH_THREADS);
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    typedef struct { int tid; const char *name; double pct; } row;
    row rows[BENCH_THREADS];
    int rn = 0;
    for (int i = 0; i < end_count; ++i) {
        uint64_t before = 0;
        for (int j = 0; j < B.thread_count; ++j) if (B.threads[j].tid == end[i].tid) { before = B.threads[j].ticks; break; }
        double pct = 100.0 * (double)(end[i].ticks - before) / (double)hz / wall;
        if (pct >= 0.5) rows[rn++] = (row){ end[i].tid, end[i].name, pct };
    }
    for (int i = 1; i < rn; ++i)
        for (int j = i; j > 0 && rows[j].pct > rows[j - 1].pct; --j) { row t = rows[j]; rows[j] = rows[j - 1]; rows[j - 1] = t; }
    char line[1024];
    int used = snprintf(line, sizeof line, "[bench] %s threads:", B.label);
    for (int i = 0; i < rn && i < 12 && used < (int)sizeof line - 48; ++i)
        used += snprintf(line + used, sizeof line - (size_t)used, " %s/%d %.1f%%;", rows[i].name, rows[i].tid, rows[i].pct);
    void_log("%s", line);
done:
#ifdef PK_PGO_GEN
    pgo_dump(B.label);
#endif
    free(B.intervals_us);
    free(B.cpu_us);
    B.intervals_us = NULL;
    B.cpu_us = NULL;
    B.active = 0;
}

/* Every present (pkr_present.c), on the presenting thread. */
void pkr_bench_frame(pkr_device *d, uint64_t now)
{
    if (B.active) {
        if (B.count < BENCH_MAX_FRAMES) {
            uint64_t us = (now - B.last_ns) / 1000, cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
            B.cpu_us[B.count] = (uint32_t)((cpu - B.last_cpu_ns) / 1000);
            B.last_cpu_ns = cpu;
            B.intervals_us[B.count++] = us > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)us;
        }
        B.last_ns = now;
        sample_gpu(now);
        if (now >= B.end_ns || __atomic_exchange_n(&bench_stop, 0, __ATOMIC_ACQ_REL)) finish(d, now);
        return;
    }
    int seconds = __atomic_load_n(&bench_pending_s, __ATOMIC_ACQUIRE);
    if (!seconds) return;
    __atomic_store_n(&bench_stop, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&bench_lock);
    seconds = bench_pending_s;
    bench_pending_s = 0;
    memcpy(B.label, bench_pending_label, sizeof B.label);
    pthread_mutex_unlock(&bench_lock);
    if (!seconds) return;
    B.intervals_us = (uint32_t *)malloc(sizeof *B.intervals_us * BENCH_MAX_FRAMES);
    B.cpu_us = (uint32_t *)malloc(sizeof *B.cpu_us * BENCH_MAX_FRAMES);
    if (!B.intervals_us || !B.cpu_us) { free(B.intervals_us); free(B.cpu_us); B.intervals_us = B.cpu_us = NULL; return; }
    B.count = 0;
    B.gpu_load_sum = B.gpu_freq_sum = B.gpu_samples = 0;
    B.gpu_time_ns = B.gpu_time_max = B.gpu_frames = 0;
    B.gpu_next_ns = 0;
    B.thread_count = snapshot_threads(B.threads, BENCH_THREADS);
    B.start_ns = B.last_ns = now;
    B.end_ns = now + (uint64_t)seconds * 1000000000ull;
    B.game_cpu_ns = B.last_cpu_ns = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    B.proc_cpu_ns = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
    B.draws = d->total_draws;
    read_schedstat(&B.sched_run_ns, &B.sched_wait_ns, &B.sched_slices);
    {
        uint64_t max;
        pk_lua_gc_stats(&B.gc_count, &B.gc_ns, &max);
        pk_lua_gc_reset_max();
    }
    pk_phys_stats(B.phys);
    pk_phys_reset_max();
    B.active = 1;
    void_log("[bench] %s: window of %d s started at frame %u", B.label, seconds, d->frame);
}
