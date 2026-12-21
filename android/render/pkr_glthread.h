/* OpenGL ES on a thread of its own (included once, by pkr_gles.c, after the GL headers).
 *
 * The backend's logic stays on the game thread: it resolves the engine's state, keeps its
 * caches and decides every GL call as before. Only the calls themselves move: each GL and
 * EGL function the backend uses is redirected (the #define block at the end) to a wrapper
 * that records the call into a ring, and a worker thread, which owns the EGL context,
 * executes the ring in order. The driver's own time (a third of the game thread on
 * Mali's OpenGL ES: per-draw validation, the command stream, its kernel calls) then
 * runs beside the game instead of inside its frame (wiki note 13, PF7).
 *
 *   - Calls with value arguments are recorded and return at once.
 *   - Calls that read memory (uploads, arrays) copy what they read into the command.
 *   - Calls that return something or write through a pointer wait for the worker
 *     (creation, compilation, reads: outside the frame's hot path).
 *   - The frequent ones with an answer are answered without a wait: glGetError is
 *     checked and logged on the worker; fences are handles the worker maps to real
 *     ones and publishes as signalled; query results are published per query name.
 *
 * debug.pk.glthread=0 (read at device creation) keeps every call on the game thread. */
#include <dirent.h>
#include <dlfcn.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <sys/syscall.h>

enum { GLT_RING = 8u << 20, GLT_FENCES = 1024, GLT_QUERIES = 8192 };

typedef void (*glt_fn)(void *payload);
typedef struct glt_cmd { glt_fn fn; uint32_t size, pad; } glt_cmd;   /* 16 bytes, the payload follows */

/* Cache lines: the words both threads touch on every command sit on lines of their own. In one
 * line with the producer's fields, the worker's tail store per command took the line away from
 * the producer at every GL call, and the producer's publish (a store-release of head and the
 * load-acquire of worker_sleeping after it) waited for that line each time: ~45 % of gl_draw and
 * upload_block on the game thread (simpleperf by address, C3L5 Ruins, Mali-G76, 2026-11-25). */
#define GLT_LINE _Alignas(64)
static struct {
    /* read-mostly once the worker runs */
    int on;                       /* calls go through the ring */
    pthread_t worker;
    pid_t worker_tid;
    void *worker_tp;              /* the worker's thread pointer (glt_direct) */
    uint8_t *ring;
    int stop;
    /* QA: debug.pk.glexp bits (1 glFlush every glexp_n draws of a pass, 2 glDrawRangeElements,
     * 4 the uniform ring as one buffer object (pkr_gles.c), 8 the census of uses per object in a
     * pass (pkr_gles.c), 0x10 recorded commands by function, 0x100 the driver's time per draw by
     * its index in the pass and in the frame) */
    int exp, exp_n;
    /* the producer's own */
    GLT_LINE uint64_t head_local; /* written, not yet published */
    uint64_t head_pub;            /* the head it published last */
    uint64_t tail_seen;           /* the tail it read last (Q.tail is read again only when that is short of room) */
    uint64_t commands, syncs, waits;
    /* pixel store state the producer set (sizes of copied uploads) */
    GLint unpack_row_length, unpack_alignment, unpack_image_height;
    GLT_LINE _Atomic uint64_t head;      /* published by the producer */
    GLT_LINE _Atomic uint64_t tail;      /* consumed by the worker */
    GLT_LINE _Atomic uint32_t wake;      /* futex: the worker sleeps on it */
    _Atomic uint32_t worker_sleeping;
    GLT_LINE _Atomic uint32_t progress;  /* futex: the producer waits on it */
    _Atomic uint32_t producer_waiting;
    _Atomic uint64_t wake_at;     /* the tail at which a waiting producer is woken (see glt_wait_progress) */
    GLT_LINE char line_end;
    /* fences: handle = generation << 12 | (slot + 1) */
    GLsync real_fence[GLT_FENCES];             /* worker */
    uint32_t fence_gen[GLT_FENCES];            /* producer */
    _Atomic uint32_t fence_done[GLT_FENCES];   /* worker publishes the generation that signalled */
    _Atomic uint32_t fence_failed[GLT_FENCES]; /* failure is never affirmative completion */
    int fence_free[GLT_FENCES], fence_free_count, fence_next;
    /* queries by name */
    uint32_t query_gen[GLT_QUERIES];           /* producer: bumped at every begin */
    GLenum query_target[GLT_QUERIES];
    _Atomic uint32_t query_done[GLT_QUERIES];  /* worker: generation whose result is published */
    uint64_t query_value[GLT_QUERIES];
    void (*get_query_u64)(GLuint, GLenum, GLuint64 *);
    /* asynchronous swap: at most one frame between the game and the worker */
    int async_swap;
    uint64_t swaps_issued;
    _Atomic uint64_t swaps_done;
    _Atomic int32_t surf_w, surf_h;          /* the window surface's size after the last swap */
    _Atomic uint32_t swap_failed;            /* the worker saw a swap fail (EGL error) */
    int worker_cpu, split_cores;
    cpu_set_t guest_cpus;
} Q = { .unpack_alignment = 4 };

/* The GPU driver's own threads (Mali's command backend and helpers, MediaTek's GED) are born
 * on the GL thread or the game's: they may run anywhere but on the game's core(s). */
static void glt_driver_threads_off_guest(void)
{
    if (!Q.split_cores) return;
    cpu_set_t mask;
    CPU_ZERO(&mask);
    long cpus = sysconf(_SC_NPROCESSORS_CONF);
    for (long i = 0; i < cpus && i < CPU_SETSIZE; ++i) if (!CPU_ISSET(i, &Q.guest_cpus)) CPU_SET(i, &mask);
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return;
    struct dirent *e;
    int moved = 0;
    while ((e = readdir(dir))) {
        int tid = atoi(e->d_name);
        if (tid <= 0 || tid == Q.worker_tid) continue;
        char path[64], name[32] = "";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0;
        fclose(f);
        if (strncmp(name, "mali-", 5) && strncmp(name, "ged-", 4)) continue;
        if (!sched_setaffinity(tid, sizeof mask, &mask)) ++moved;
    }
    closedir(dir);
    void_log("[pkr-gl] thread: %d GPU driver threads kept off the game's cores", moved);
}

static long glt_futex(_Atomic uint32_t *addr, int op, uint32_t value)
{
    return syscall(SYS_futex, (uint32_t *)addr, op, value, NULL, NULL, 0);
}

/* The worker is told apart by its thread pointer (TPIDR_EL0): a __thread flag went through
 * __emutls_get_address on every GL call (API 26 target: emulated TLS). */
static inline int glt_direct(void)
{
    return !Q.on || __builtin_thread_pointer() == __atomic_load_n(&Q.worker_tp, __ATOMIC_RELAXED);
}

/* ------------------------------------------------------------------ the ring */
static void glt_publish(void)
{
    Q.head_pub = Q.head_local;
    atomic_store(&Q.head, Q.head_local);              /* seq_cst: pairs with the worker's sleep check */
    if (atomic_load(&Q.worker_sleeping)) {
        atomic_fetch_add_explicit(&Q.wake, 1, memory_order_release);
        glt_futex(&Q.wake, FUTEX_WAKE_PRIVATE, 1);
    }
}

/* Recorded commands are published in batches of GLT_BATCH bytes (~5 draws): the publish costs a
 * cache line handed to the worker. Everything that waits for the worker or polls an answer it
 * gives publishes at once (glt_call, room and swap waits, fence and query polls, the swap). */
enum { GLT_BATCH = 2048u };
#define GLT_COMMIT() do { if (Q.head_local - Q.head_pub >= GLT_BATCH) glt_publish(); } while (0)

/* The producer waits until `pred` holds, sleeping on the worker's progress. */
static inline void glt_relax(void) { __asm__ volatile("yield" ::: "memory"); }

/* wake_at: the tail at which the worker wakes the producer (UINT64_MAX: only a finished swap
 * wakes it). Without it the worker woke the producer after every command while the producer
 * waited a frame for the previous swap: a futex wake per command, 8 % of the worker on Mali
 * (C1L5 Enclave, 2026-11-25). */
static void glt_wait_progress(int (*pred)(void *), void *arg, uint64_t wake_at)
{
    ++Q.waits;
    atomic_store(&Q.wake_at, wake_at);
    for (int spin = 0; spin < 20000; ++spin) {
        if (pred(arg)) return;
        glt_relax();
    }
    while (!pred(arg)) {
        uint32_t seen = atomic_load_explicit(&Q.progress, memory_order_acquire);
        atomic_store(&Q.producer_waiting, 1);        /* seq_cst: pairs with the worker's tail store */
        if (pred(arg)) break;
        glt_futex(&Q.progress, FUTEX_WAIT_PRIVATE, seen);
    }
    atomic_store_explicit(&Q.producer_waiting, 0, memory_order_release);
}

static int glt_room_pred(void *arg)
{
    uint64_t need_end = *(uint64_t *)arg;
    Q.tail_seen = atomic_load(&Q.tail);
    return need_end - Q.tail_seen <= GLT_RING;
}
/* without reading the worker's line: the tail only grows, so room seen once stays */
static inline int glt_room(uint64_t need_end) { return need_end - Q.tail_seen <= GLT_RING || glt_room_pred(&need_end); }

/* Room for a command ending at need_end: woken once an eighth of the ring is free beyond it,
 * never later than what was published (which the worker always reaches). */
static uint64_t glt_room_wake(uint64_t need_end)
{
    uint64_t want = need_end - GLT_RING + GLT_RING / 8u, published = atomic_load(&Q.head);
    return want < published ? want : published;
}

/* QA (debug.pk.glexp bit 0x10): recorded commands by function, logged every 600 frames */
static struct { glt_fn fn; uint64_t n; } glt_fn_census[128];
static void glt_census_fn(glt_fn fn)
{
    uint32_t h = (uint32_t)(((uintptr_t)fn >> 2) * 2654435761u) & 127u;
    for (int probe = 0; probe < 128; ++probe, h = (h + 1) & 127u) {
        if (glt_fn_census[h].fn == fn) { ++glt_fn_census[h].n; return; }
        if (!glt_fn_census[h].fn) { glt_fn_census[h].fn = fn; glt_fn_census[h].n = 1; return; }
    }
}

static void *glt_alloc(glt_fn fn, uint32_t payload)
{
    if (Q.exp & 0x10) glt_census_fn(fn);
    uint32_t need = (uint32_t)((sizeof(glt_cmd) + payload + 15u) & ~15u);
    uint32_t off = (uint32_t)(Q.head_local & (GLT_RING - 1u));
    if (off + need > GLT_RING) {
        /* no room before the end: a pad to the end, the command at the start */
        uint32_t pad = GLT_RING - off;
        uint64_t end = Q.head_local + pad;
        if (!glt_room(end)) { glt_publish(); glt_wait_progress(glt_room_pred, &end, glt_room_wake(end)); }
        glt_cmd *p = (glt_cmd *)(Q.ring + off);
        p->fn = NULL;
        p->size = pad;
        Q.head_local += pad;
        off = 0;
    }
    uint64_t end = Q.head_local + need;
    if (!glt_room(end)) { glt_publish(); glt_wait_progress(glt_room_pred, &end, glt_room_wake(end)); }
    glt_cmd *c = (glt_cmd *)(Q.ring + off);
    c->fn = fn;
    c->size = need;
    Q.head_local += need;
    ++Q.commands;
    return c + 1;
}

static void glt_fences_poll_all(void);

static void *glt_worker_main(void *arg)
{
    (void)arg;
    __atomic_store_n(&Q.worker_tp, __builtin_thread_pointer(), __ATOMIC_RELAXED);
    Q.worker_tid = (pid_t)syscall(SYS_gettid);
    pthread_setname_np(pthread_self(), "pk-gl");
    uint64_t tail = 0, since_poll = 0;
    for (;;) {
        uint64_t head = atomic_load_explicit(&Q.head, memory_order_acquire);
        if (tail == head) {
            int got = 0;
            for (int spin = 0; spin < 4000 && !got; ++spin) {
                head = atomic_load_explicit(&Q.head, memory_order_acquire);
                got = head != tail;
                if (!got) glt_relax();
            }
            if (!got) {
                uint32_t seen = atomic_load_explicit(&Q.wake, memory_order_acquire);
                atomic_store(&Q.worker_sleeping, 1);
                head = atomic_load(&Q.head);
                if (head == tail) glt_futex(&Q.wake, FUTEX_WAIT_PRIVATE, seen);
                atomic_store_explicit(&Q.worker_sleeping, 0, memory_order_release);
                continue;
            }
        }
        while (tail != head) {
            glt_cmd *c = (glt_cmd *)(Q.ring + (tail & (GLT_RING - 1u)));
            uint32_t size = c->size;
            if (c->fn) c->fn(c + 1);
            tail += size;
            atomic_store(&Q.tail, tail);
            if (atomic_load(&Q.producer_waiting) && tail >= atomic_load(&Q.wake_at)) {
                atomic_fetch_add_explicit(&Q.progress, 1, memory_order_release);
                glt_futex(&Q.progress, FUTEX_WAKE_PRIVATE, 1);
            }
            if (++since_poll >= 512) { since_poll = 0; glt_fences_poll_all(); }
            if (Q.stop) return NULL;
        }
    }
}

/* ------------------------------------------------------------- synchronous calls */
typedef struct glt_sync { void (*fn)(void *); void *arg; _Atomic uint32_t done; } glt_sync;

static void glt_sync_exec(void *payload)
{
    glt_sync *s = *(glt_sync **)payload;
    s->fn(s->arg);
    atomic_store_explicit(&s->done, 1, memory_order_release);
    glt_futex(&s->done, FUTEX_WAKE_PRIVATE, 1);
}

static int glt_sync_pred(void *arg) { return atomic_load_explicit(&((glt_sync *)arg)->done, memory_order_acquire) != 0; }

/* Runs fn(arg) on the worker after everything recorded before it, and waits. */
static struct { void *fn, *caller; uint32_t n; } glt_sync_hist[32];

static void glt_call(void (*fn)(void *), void *arg)
{
    if (glt_direct()) { fn(arg); return; }
    {
        /* which waited calls the game makes, and from where (logged with the statistics) */
        void *caller = __builtin_return_address(0);
        int i = 0;
        for (; i < 32 && glt_sync_hist[i].fn && (glt_sync_hist[i].fn != (void *)fn || glt_sync_hist[i].caller != caller); ++i) {}
        if (i < 32) { glt_sync_hist[i].fn = (void *)fn; glt_sync_hist[i].caller = caller; ++glt_sync_hist[i].n; }
    }
    glt_sync s = { fn, arg, 0 };
    *(glt_sync **)glt_alloc(glt_sync_exec, sizeof(glt_sync *)) = &s;
    glt_publish();
    ++Q.syncs;
    for (int spin = 0; spin < 20000; ++spin) {
        if (glt_sync_pred(&s)) return;
        glt_relax();
    }
    while (!glt_sync_pred(&s)) glt_futex(&s.done, FUTEX_WAIT_PRIVATE, 0);
}

/* ------------------------------------------------------------- wrappers
 * GLT_V<n>: a void call with n value arguments, recorded. GLT_R<n>: a call with a result
 * or written-through pointers, waited for (pointers stay valid while the producer waits). */
#define GLT_STRUCT(name, ...) typedef struct { __VA_ARGS__ } name##_a;
#define GLT_V0(name) \
    static void name##_x(void *p) { (void)p; name(); } \
    static void glt_##name(void) { if (glt_direct()) { name(); return; } glt_alloc(name##_x, 0); GLT_COMMIT(); }
#define GLT_V1(name, T1) \
    typedef struct { T1 a; } name##_a; \
    static void name##_x(void *p) { name##_a *v = p; name(v->a); } \
    static void glt_##name(T1 a) { if (glt_direct()) { name(a); return; } \
        name##_a *v = glt_alloc(name##_x, sizeof *v); v->a = a; GLT_COMMIT(); }
#define GLT_V2(name, T1, T2) \
    typedef struct { T1 a; T2 b; } name##_a; \
    static void name##_x(void *p) { name##_a *v = p; name(v->a, v->b); } \
    static void glt_##name(T1 a, T2 b) { if (glt_direct()) { name(a, b); return; } \
        name##_a *v = glt_alloc(name##_x, sizeof *v); v->a = a; v->b = b; GLT_COMMIT(); }
#define GLT_V3(name, T1, T2, T3) \
    typedef struct { T1 a; T2 b; T3 c; } name##_a; \
    static void name##_x(void *p) { name##_a *v = p; name(v->a, v->b, v->c); } \
    static void glt_##name(T1 a, T2 b, T3 c) { if (glt_direct()) { name(a, b, c); return; } \
        name##_a *v = glt_alloc(name##_x, sizeof *v); v->a = a; v->b = b; v->c = c; GLT_COMMIT(); }
#define GLT_V4(name, T1, T2, T3, T4) \
    typedef struct { T1 a; T2 b; T3 c; T4 d; } name##_a; \
    static void name##_x(void *p) { name##_a *v = p; name(v->a, v->b, v->c, v->d); } \
    static void glt_##name(T1 a, T2 b, T3 c, T4 d) { if (glt_direct()) { name(a, b, c, d); return; } \
        name##_a *v = glt_alloc(name##_x, sizeof *v); v->a = a; v->b = b; v->c = c; v->d = d; GLT_COMMIT(); }
#define GLT_V5(name, T1, T2, T3, T4, T5) \
    typedef struct { T1 a; T2 b; T3 c; T4 d; T5 e; } name##_a; \
    static void name##_x(void *p) { name##_a *v = p; name(v->a, v->b, v->c, v->d, v->e); } \
    static void glt_##name(T1 a, T2 b, T3 c, T4 d, T5 e) { if (glt_direct()) { name(a, b, c, d, e); return; } \
        name##_a *v = glt_alloc(name##_x, sizeof *v); v->a = a; v->b = b; v->c = c; v->d = d; v->e = e; GLT_COMMIT(); }
#define GLT_V6(name, T1, T2, T3, T4, T5, T6) \
    typedef struct { T1 a; T2 b; T3 c; T4 d; T5 e; T6 f; } name##_a; \
    static void name##_x(void *p) { name##_a *v = p; name(v->a, v->b, v->c, v->d, v->e, v->f); } \
    static void glt_##name(T1 a, T2 b, T3 c, T4 d, T5 e, T6 f) { if (glt_direct()) { name(a, b, c, d, e, f); return; } \
        name##_a *v = glt_alloc(name##_x, sizeof *v); v->a = a; v->b = b; v->c = c; v->d = d; v->e = e; v->f = f; GLT_COMMIT(); }

GLT_V1(glActiveTexture, GLenum)
GLT_V2(glAttachShader, GLuint, GLuint)
GLT_V2(glBindBuffer, GLenum, GLuint)
GLT_V5(glBindBufferRange, GLenum, GLuint, GLuint, GLintptr, GLsizeiptr)
GLT_V2(glBindRenderbuffer, GLenum, GLuint)
GLT_V2(glBindSampler, GLuint, GLuint)
GLT_V2(glBindTexture, GLenum, GLuint)
GLT_V1(glBindVertexArray, GLuint)
GLT_V1(glBlendEquation, GLenum)
GLT_V2(glBlendFunc, GLenum, GLenum)
GLT_V1(glClear, GLbitfield)
GLT_V4(glClearColor, GLfloat, GLfloat, GLfloat, GLfloat)
GLT_V1(glClearDepthf, GLfloat)
GLT_V1(glClearStencil, GLint)
GLT_V4(glColorMask, GLboolean, GLboolean, GLboolean, GLboolean)
GLT_V1(glCompileShader, GLuint)
GLT_V1(glCullFace, GLenum)
GLT_V1(glDeleteProgram, GLuint)
GLT_V1(glDeleteShader, GLuint)
GLT_V1(glDepthFunc, GLenum)
GLT_V1(glDepthMask, GLboolean)
GLT_V2(glDepthRangef, GLfloat, GLfloat)
GLT_V1(glDisable, GLenum)
GLT_V1(glDisableVertexAttribArray, GLuint)
GLT_V1(glEnable, GLenum)
GLT_V1(glEnableVertexAttribArray, GLuint)
GLT_V1(glEndQuery, GLenum)
GLT_V0(glFlush)
GLT_V4(glFramebufferRenderbuffer, GLenum, GLenum, GLenum, GLuint)
GLT_V5(glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint)
GLT_V1(glFrontFace, GLenum)
GLT_V1(glGenerateMipmap, GLenum)
GLT_V1(glLinkProgram, GLuint)
GLT_V4(glRenderbufferStorage, GLenum, GLenum, GLsizei, GLsizei)
GLT_V3(glSamplerParameteri, GLuint, GLenum, GLint)
GLT_V3(glSamplerParameterf, GLuint, GLenum, GLfloat)
GLT_V4(glScissor, GLint, GLint, GLsizei, GLsizei)
GLT_V3(glStencilFunc, GLenum, GLint, GLuint)
GLT_V1(glStencilMask, GLuint)
GLT_V3(glStencilOp, GLenum, GLenum, GLenum)
GLT_V3(glTexParameteri, GLenum, GLenum, GLint)
GLT_V5(glTexStorage2D, GLenum, GLsizei, GLenum, GLsizei, GLsizei)
GLT_V6(glTexStorage3D, GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei)
GLT_V2(glUniform1i, GLint, GLint)
GLT_V1(glUseProgram, GLuint)
GLT_V5(glVertexAttrib4f, GLuint, GLfloat, GLfloat, GLfloat, GLfloat)
GLT_V6(glVertexAttribPointer, GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)
GLT_V5(glVertexAttribFormat, GLuint, GLint, GLenum, GLboolean, GLuint)
GLT_V2(glVertexAttribBinding, GLuint, GLuint)
GLT_V4(glBindVertexBuffer, GLuint, GLuint, GLintptr, GLsizei)
GLT_V4(glViewport, GLint, GLint, GLsizei, GLsizei)

/* ---- draws and framebuffer binds, with the worker's QA counters (debug.pk.glexp) */
static struct {
    uint32_t pass_draws, frame_draws;
    uint64_t pass_ns[5], pass_n[5], frame_ns[5], frame_n[5], flushes;
} W;
static inline uint64_t glt_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static inline uint64_t glt_draw_begin(void) { return Q.exp & 0x100 ? glt_now_ns() : 0; }
static inline void glt_draw_end(uint64_t t0)
{
    if (Q.exp & 0x100) {
        uint64_t ns = glt_now_ns() - t0;
        uint32_t i = W.pass_draws, f = W.frame_draws;
        int b = i < 16 ? 0 : i < 64 ? 1 : i < 256 ? 2 : i < 1024 ? 3 : 4;
        int c = f < 128 ? 0 : f < 512 ? 1 : f < 1024 ? 2 : f < 2048 ? 3 : 4;
        W.pass_ns[b] += ns; ++W.pass_n[b];
        W.frame_ns[c] += ns; ++W.frame_n[c];
    }
    ++W.pass_draws; ++W.frame_draws;
    if ((Q.exp & 1) && Q.exp_n > 0 && W.pass_draws % (uint32_t)Q.exp_n == 0) { glFlush(); ++W.flushes; }
}

typedef struct { GLenum a; GLuint b; } glBindFramebuffer_a;
static void glBindFramebuffer_x(void *p) { glBindFramebuffer_a *v = p; glBindFramebuffer(v->a, v->b); W.pass_draws = 0; }
static void glt_glBindFramebuffer(GLenum a, GLuint b)
{
    if (glt_direct()) { glBindFramebuffer(a, b); return; }
    glBindFramebuffer_a *v = glt_alloc(glBindFramebuffer_x, sizeof *v); v->a = a; v->b = b; GLT_COMMIT();
}
typedef struct { GLenum mode; GLint first; GLsizei count; } glDrawArrays_a;
static void glDrawArrays_x(void *p)
{
    glDrawArrays_a *v = p;
    uint64_t t0 = glt_draw_begin();
    glDrawArrays(v->mode, v->first, v->count);
    glt_draw_end(t0);
}
static void glt_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (glt_direct()) { glDrawArrays(mode, first, count); return; }
    glDrawArrays_a *v = glt_alloc(glDrawArrays_x, sizeof *v); v->mode = mode; v->first = first; v->count = count; GLT_COMMIT();
}
/* Indexed draws: base vertex optional, a range when end >= start. */
typedef struct { GLenum mode, type; GLsizei count; const void *offset; GLint base; GLuint start, end; } glt_draw_a;
static void glt_draw_elements_now(const glt_draw_a *v)
{
    if (v->end >= v->start) {
        if (v->base) glDrawRangeElementsBaseVertex(v->mode, v->start, v->end, v->count, v->type, v->offset, v->base);
        else glDrawRangeElements(v->mode, v->start, v->end, v->count, v->type, v->offset);
    } else if (v->base) glDrawElementsBaseVertex(v->mode, v->count, v->type, v->offset, v->base);
    else glDrawElements(v->mode, v->count, v->type, v->offset);
}
static void glt_draw_x(void *p)
{
    uint64_t t0 = glt_draw_begin();
    glt_draw_elements_now((const glt_draw_a *)p);
    glt_draw_end(t0);
}
static void glt_draw_elements(GLenum mode, GLsizei count, GLenum type, const void *offset, GLint base, GLuint start, GLuint end)
{
    glt_draw_a a = { mode, type, count, offset, base, start, end };
    if (glt_direct()) { glt_draw_elements_now(&a); return; }
    *(glt_draw_a *)glt_alloc(glt_draw_x, sizeof a) = a;
    GLT_COMMIT();
}
static void glt_draw_stats(void)
{
    if (!(Q.exp & 0x100)) return;
    static const char *pass_names[5] = { "0-15", "16-63", "64-255", "256-1023", "1024+" };
    static const char *frame_names[5] = { "0-127", "128-511", "512-1023", "1024-2047", "2048+" };
    char line[640];
    int used = snprintf(line, sizeof line, "[pkr-gl] QA driver us/draw by index in pass:");
    for (int b = 0; b < 5; ++b) {
        if (W.pass_n[b] && used < (int)sizeof line - 64)
            used += snprintf(line + used, sizeof line - (size_t)used, " %s %.2f (%.0f/frame);", pass_names[b],
                             (double)W.pass_ns[b] / 1000.0 / (double)W.pass_n[b], (double)W.pass_n[b] / 600.0);
        W.pass_ns[b] = W.pass_n[b] = 0;
    }
    used += snprintf(line + used, sizeof line - (size_t)used, " in frame:");
    for (int b = 0; b < 5; ++b) {
        if (W.frame_n[b] && used < (int)sizeof line - 48)
            used += snprintf(line + used, sizeof line - (size_t)used, " %s %.2f;", frame_names[b],
                             (double)W.frame_ns[b] / 1000.0 / (double)W.frame_n[b]);
        W.frame_ns[b] = W.frame_n[b] = 0;
    }
    void_log("%s flushes %.1f/frame", line, (double)W.flushes / 600.0);
    W.flushes = 0;
}

/* glBlitFramebuffer: ten values */
typedef struct { GLint s0, s1, s2, s3, d0, d1, d2, d3; GLbitfield mask; GLenum filter; } glBlitFramebuffer_a;
static void glBlitFramebuffer_x(void *p)
{
    glBlitFramebuffer_a *v = p;
    glBlitFramebuffer(v->s0, v->s1, v->s2, v->s3, v->d0, v->d1, v->d2, v->d3, v->mask, v->filter);
}
static void glt_glBlitFramebuffer(GLint s0, GLint s1, GLint s2, GLint s3, GLint d0, GLint d1, GLint d2, GLint d3,
    GLbitfield mask, GLenum filter)
{
    if (glt_direct()) { glBlitFramebuffer(s0, s1, s2, s3, d0, d1, d2, d3, mask, filter); return; }
    glBlitFramebuffer_a *v = glt_alloc(glBlitFramebuffer_x, sizeof *v);
    *v = (glBlitFramebuffer_a){ s0, s1, s2, s3, d0, d1, d2, d3, mask, filter };
    GLT_COMMIT();
}

/* glPixelStorei: recorded, and the unpack state kept for the sizes of copied uploads. */
GLT_V2(glPixelStorei, GLenum, GLint)
static void glt_pixel_store(GLenum pname, GLint value)
{
    if (pname == GL_UNPACK_ROW_LENGTH) Q.unpack_row_length = value;
    else if (pname == GL_UNPACK_ALIGNMENT) Q.unpack_alignment = value;
    else if (pname == GL_UNPACK_IMAGE_HEIGHT) Q.unpack_image_height = value;
    glt_glPixelStorei(pname, value);
}

/* ---- calls that read an array: the array is copied into the command */
#define GLT_NAMES(name) \
    static void name##_x(void *p) { GLsizei n = *(GLsizei *)p; name(n, (const GLuint *)((uint8_t *)p + 8)); } \
    static void glt_##name(GLsizei n, const GLuint *names) { \
        if (glt_direct() || n <= 0 || n > 4096) { if (!glt_direct()) glt_call_names(name, n, names); else name(n, names); return; } \
        uint8_t *v = glt_alloc(name##_x, 8u + 4u * (uint32_t)n); *(GLsizei *)v = n; memcpy(v + 8, names, 4u * (size_t)n); GLT_COMMIT(); }
typedef struct { void (*fn)(GLsizei, const GLuint *); GLsizei n; const GLuint *names; } glt_names_call;
static void glt_names_exec(void *arg) { glt_names_call *c = arg; c->fn(c->n, c->names); }
static void glt_call_names(void (*fn)(GLsizei, const GLuint *), GLsizei n, const GLuint *names)
{
    glt_names_call c = { fn, n, names };
    glt_call(glt_names_exec, &c);
}
GLT_NAMES(glDeleteBuffers)
GLT_NAMES(glDeleteFramebuffers)
GLT_NAMES(glDeleteRenderbuffers)
GLT_NAMES(glDeleteTextures)
GLT_NAMES(glDeleteQueries)

typedef struct { GLenum target; GLsizei n; GLenum list[8]; } glInvalidateFramebuffer_a;
static void glInvalidateFramebuffer_x(void *p) { glInvalidateFramebuffer_a *v = p; glInvalidateFramebuffer(v->target, v->n, v->list); }
static void glt_glInvalidateFramebuffer(GLenum target, GLsizei n, const GLenum *list)
{
    if (glt_direct() || n > 8) { glInvalidateFramebuffer(target, n, list); return; }
    glInvalidateFramebuffer_a *v = glt_alloc(glInvalidateFramebuffer_x, sizeof *v);
    v->target = target; v->n = n;
    memcpy(v->list, list, sizeof(GLenum) * (size_t)n);
    GLT_COMMIT();
}

typedef struct { GLsizei n; GLenum list[8]; } glDrawBuffers_a;
static void glDrawBuffers_x(void *p) { glDrawBuffers_a *v = p; glDrawBuffers(v->n, v->list); }
static void glt_glDrawBuffers(GLsizei n, const GLenum *list)
{
    if (glt_direct() || n > 8) { glDrawBuffers(n, list); return; }
    glDrawBuffers_a *v = glt_alloc(glDrawBuffers_x, sizeof *v);
    v->n = n;
    memcpy(v->list, list, sizeof(GLenum) * (size_t)n);
    GLT_COMMIT();
}

typedef struct { GLint loc; GLsizei count; GLuint v[]; } glUniform4uiv_a;
static void glUniform4uiv_x(void *p) { glUniform4uiv_a *v = p; glUniform4uiv(v->loc, v->count, v->v); }
static void glt_glUniform4uiv(GLint loc, GLsizei count, const GLuint *values)
{
    if (glt_direct()) { glUniform4uiv(loc, count, values); return; }
    glUniform4uiv_a *v = glt_alloc(glUniform4uiv_x, sizeof *v + 16u * (uint32_t)count);
    v->loc = loc; v->count = count;
    memcpy(v->v, values, 16u * (size_t)count);
    GLT_COMMIT();
}

/* Buffer data: copied (NULL stays NULL: storage only). */
typedef struct { GLenum target; GLsizeiptr size; GLenum usage; int has; uint8_t data[]; } glBufferData_a;
static void glBufferData_x(void *p) { glBufferData_a *v = p; glBufferData(v->target, v->size, v->has ? v->data : NULL, v->usage); }
static void glt_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    if (glt_direct()) { glBufferData(target, size, data, usage); return; }
    glBufferData_a *v = glt_alloc(glBufferData_x, sizeof *v + (data ? (uint32_t)size : 0u));
    v->target = target; v->size = size; v->usage = usage; v->has = data != NULL;
    if (data) memcpy(v->data, data, (size_t)size);
    GLT_COMMIT();
}

typedef struct { GLenum target; GLintptr offset; GLsizeiptr size; uint8_t data[]; } glBufferSubData_a;
static void glBufferSubData_x(void *p) { glBufferSubData_a *v = p; glBufferSubData(v->target, v->offset, v->size, v->data); }
static void glt_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data)
{
    if (glt_direct()) { glBufferSubData(target, offset, size, data); return; }
    glBufferSubData_a *v = glt_alloc(glBufferSubData_x, sizeof *v + (uint32_t)size);
    v->target = target; v->offset = offset; v->size = size;
    memcpy(v->data, data, (size_t)size);
    GLT_COMMIT();
}

/* Texture uploads: the bytes GL reads under the recorded unpack state. Larger than a
 * quarter of the ring, or of a format not sized here: the call waits instead. */
static uint32_t glt_texel_bytes(GLenum format, GLenum type)
{
    uint32_t comps = format == GL_RGBA || format == GL_RGBA_INTEGER ? 4 : format == GL_RGB ? 3 :
                     format == GL_RG ? 2 : format == GL_RED || format == GL_ALPHA || format == GL_LUMINANCE ? 1 :
                     format == GL_DEPTH_STENCIL ? 1 : 0;
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return comps;
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1: return 2;
    case GL_HALF_FLOAT: return 2 * comps;
    case GL_FLOAT: return 4 * comps;
    case GL_UNSIGNED_INT_24_8: return 4;
    default: return 0;
    }
}

static size_t glt_upload_bytes(GLsizei w, GLsizei h, GLsizei depth, GLenum format, GLenum type)
{
    uint32_t bpp = glt_texel_bytes(format, type);
    if (!bpp || w <= 0 || h <= 0 || depth <= 0) return 0;
    size_t row_texels = Q.unpack_row_length > 0 ? (size_t)Q.unpack_row_length : (size_t)w;
    size_t align = Q.unpack_alignment > 0 ? (size_t)Q.unpack_alignment : 4;
    size_t row = (row_texels * bpp + align - 1) / align * align;
    size_t image_rows = Q.unpack_image_height > 0 ? (size_t)Q.unpack_image_height : (size_t)h;
    return row * (image_rows * (size_t)(depth - 1) + (size_t)(h - 1)) + (size_t)w * bpp;
}

typedef struct { GLenum target; GLint level, x, y; GLsizei w, h; GLenum format, type; uint8_t data[]; } glTexSubImage2D_a;
static void glTexSubImage2D_x(void *p)
{
    glTexSubImage2D_a *v = p;
    glTexSubImage2D(v->target, v->level, v->x, v->y, v->w, v->h, v->format, v->type, v->data);
}
typedef struct { GLenum target; GLint level, x, y; GLsizei w, h; GLenum format, type; const void *data; } glt_tex2d_call;
static void glt_tex2d_exec(void *arg)
{
    glt_tex2d_call *c = arg;
    glTexSubImage2D(c->target, c->level, c->x, c->y, c->w, c->h, c->format, c->type, c->data);
}
static void glt_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
    GLenum type, const void *data)
{
    if (glt_direct()) { glTexSubImage2D(target, level, x, y, w, h, format, type, data); return; }
    size_t bytes = data ? glt_upload_bytes(w, h, 1, format, type) : 0;
    if (data && (!bytes || bytes > GLT_RING / 4)) {
        glt_tex2d_call c = { target, level, x, y, w, h, format, type, data };
        glt_call(glt_tex2d_exec, &c);
        return;
    }
    glTexSubImage2D_a *v = glt_alloc(glTexSubImage2D_x, sizeof *v + (uint32_t)bytes);
    *v = (glTexSubImage2D_a){ target, level, x, y, w, h, format, type };
    if (bytes) memcpy(v->data, data, bytes);
    GLT_COMMIT();
}

typedef struct { GLenum target; GLint level, x, y, z; GLsizei w, h, depth; GLenum format, type; const void *data; } glt_tex3d_call;
static void glt_tex3d_exec(void *arg)
{
    glt_tex3d_call *c = arg;
    glTexSubImage3D(c->target, c->level, c->x, c->y, c->z, c->w, c->h, c->depth, c->format, c->type, c->data);
}
static void glt_glTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei depth,
    GLenum format, GLenum type, const void *data)
{
    glt_tex3d_call c = { target, level, x, y, z, w, h, depth, format, type, data };
    glt_call(glt_tex3d_exec, &c);
}

typedef struct { GLenum target; GLint level, x, y; GLsizei w, h; GLenum format; GLsizei size; uint8_t data[]; } glCompressedTexSubImage2D_a;
static void glCompressedTexSubImage2D_x(void *p)
{
    glCompressedTexSubImage2D_a *v = p;
    glCompressedTexSubImage2D(v->target, v->level, v->x, v->y, v->w, v->h, v->format, v->size, v->data);
}
typedef struct { GLenum target; GLint level, x, y; GLsizei w, h; GLenum format; GLsizei size; const void *data; } glt_ctex_call;
static void glt_ctex_exec(void *arg)
{
    glt_ctex_call *c = arg;
    glCompressedTexSubImage2D(c->target, c->level, c->x, c->y, c->w, c->h, c->format, c->size, c->data);
}
static void glt_glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
    GLsizei size, const void *data)
{
    if (glt_direct()) { glCompressedTexSubImage2D(target, level, x, y, w, h, format, size, data); return; }
    if (size <= 0 || (size_t)size > GLT_RING / 4) {
        glt_ctex_call c = { target, level, x, y, w, h, format, size, data };
        glt_call(glt_ctex_exec, &c);
        return;
    }
    glCompressedTexSubImage2D_a *v = glt_alloc(glCompressedTexSubImage2D_x, sizeof *v + (uint32_t)size);
    *v = (glCompressedTexSubImage2D_a){ target, level, x, y, w, h, format, size };
    memcpy(v->data, data, (size_t)size);
    GLT_COMMIT();
}

/* ---- waited-for calls: results and written-through pointers */
/* glGen*: names come from a pool the worker fills 32 at a time, so creating an object in
 * the middle of a frame does not wait for the frame recorded so far. */
#define GLT_R_GEN(name) \
    typedef struct { GLsizei n; GLuint *out; } name##_c; \
    static void name##_s(void *arg) { name##_c *c = arg; name(c->n, c->out); } \
    static struct { GLuint names[32]; int count; } name##_pool; \
    static void glt_##name(GLsizei n, GLuint *out) { \
        if (glt_direct() || n > 32) { name##_c c = { n, out }; glt_call(name##_s, &c); return; } \
        for (GLsizei i = 0; i < n; ++i) { \
            if (!name##_pool.count) { name##_c c = { 32, name##_pool.names }; glt_call(name##_s, &c); name##_pool.count = 32; } \
            out[i] = name##_pool.names[--name##_pool.count]; \
        } }
GLT_R_GEN(glGenBuffers)
GLT_R_GEN(glGenFramebuffers)
GLT_R_GEN(glGenQueries)
GLT_R_GEN(glGenRenderbuffers)
GLT_R_GEN(glGenSamplers)
GLT_R_GEN(glGenTextures)
GLT_R_GEN(glGenVertexArrays)

#define GLT_R_GETV(name, T) \
    typedef struct { GLenum pname; T *out; } name##_c; \
    static void name##_s(void *arg) { name##_c *c = arg; name(c->pname, c->out); } \
    static void glt_##name(GLenum pname, T *out) { name##_c c = { pname, out }; glt_call(name##_s, &c); }
GLT_R_GETV(glGetIntegerv, GLint)
GLT_R_GETV(glGetFloatv, GLfloat)

/* Allocation failure must reach the producer even when hot-path error checks are asynchronous. */
static void glt_allocation_error_s(void *arg) { *(GLenum *)arg = glGetError(); }
static GLenum glt_allocation_error(void)
{
    GLenum error = GL_NO_ERROR;
    glt_call(glt_allocation_error_s, &error);
    return error;
}

typedef struct { GLuint obj; GLenum pname; GLint *out; } glt_objiv_call;
static void glGetProgramiv_s(void *arg) { glt_objiv_call *c = arg; glGetProgramiv(c->obj, c->pname, c->out); }
static void glGetShaderiv_s(void *arg) { glt_objiv_call *c = arg; glGetShaderiv(c->obj, c->pname, c->out); }
static void glt_glGetProgramiv(GLuint obj, GLenum pname, GLint *out) { glt_objiv_call c = { obj, pname, out }; glt_call(glGetProgramiv_s, &c); }
static void glt_glGetShaderiv(GLuint obj, GLenum pname, GLint *out) { glt_objiv_call c = { obj, pname, out }; glt_call(glGetShaderiv_s, &c); }

typedef struct { GLuint obj; GLsizei cap; GLsizei *len; GLchar *out; } glt_log_call;
static void glGetProgramInfoLog_s(void *arg) { glt_log_call *c = arg; glGetProgramInfoLog(c->obj, c->cap, c->len, c->out); }
static void glGetShaderInfoLog_s(void *arg) { glt_log_call *c = arg; glGetShaderInfoLog(c->obj, c->cap, c->len, c->out); }
static void glt_glGetProgramInfoLog(GLuint obj, GLsizei cap, GLsizei *len, GLchar *out)
{ glt_log_call c = { obj, cap, len, out }; glt_call(glGetProgramInfoLog_s, &c); }
static void glt_glGetShaderInfoLog(GLuint obj, GLsizei cap, GLsizei *len, GLchar *out)
{ glt_log_call c = { obj, cap, len, out }; glt_call(glGetShaderInfoLog_s, &c); }

typedef struct { GLuint sh; GLsizei count; const GLchar *const *src; const GLint *len; } glt_source_call;
static void glShaderSource_s(void *arg) { glt_source_call *c = arg; glShaderSource(c->sh, c->count, c->src, c->len); }
typedef struct { GLuint sh; char text[]; } glt_source_a;
static void glt_source_x(void *p) { glt_source_a *v = p; const GLchar *t = v->text; glShaderSource(v->sh, 1, &t, NULL); }
static void glt_glShaderSource(GLuint sh, GLsizei count, const GLchar *const *src, const GLint *len)
{
    if (!glt_direct() && count == 1 && !len && src[0] && strlen(src[0]) < GLT_RING / 8) {
        size_t n = strlen(src[0]) + 1;
        glt_source_a *v = glt_alloc(glt_source_x, sizeof *v + (uint32_t)n);
        v->sh = sh;
        memcpy(v->text, src[0], n);
        GLT_COMMIT();
        return;
    }
    glt_source_call c = { sh, count, src, len };
    glt_call(glShaderSource_s, &c);
}

/* Compile and link status, checked on the worker and logged there: the game's programs come
 * from the build-time library, checked on the PC; a failure leaves the draw without a
 * program, as the waited path did. */
typedef struct { GLuint obj; int program; } glt_status_a;
static void glt_status_x(void *p)
{
    glt_status_a *v = p;
    GLint ok = 0;
    if (v->program) glGetProgramiv(v->obj, GL_LINK_STATUS, &ok); else glGetShaderiv(v->obj, GL_COMPILE_STATUS, &ok);
    if (ok) return;
    char log[1024] = "";
    if (v->program) glGetProgramInfoLog(v->obj, sizeof log, NULL, log); else glGetShaderInfoLog(v->obj, sizeof log, NULL, log);
    void_log("[pkr-gl] %s %u failed (GL thread): %s", v->program ? "link" : "compile", v->obj, log);
}
static int glt_status_async(GLuint obj, int program)
{
    if (glt_direct()) return 0;
    glt_status_a *v = glt_alloc(glt_status_x, sizeof *v);
    *v = (glt_status_a){ obj, program };
    GLT_COMMIT();
    return 1;
}

typedef struct { GLuint color, face, depth; } glt_fbcheck_a;
static void glt_fbcheck_x(void *p)
{
    glt_fbcheck_a *v = p;
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
        void_log("[pkr-gl] framebuffer incomplete %04X (color %u face %u depth %u)", status, v->color, v->face, v->depth);
}
static int glt_fbcheck_async(GLuint color, uint32_t face, GLuint depth)
{
    if (glt_direct()) return 0;
    glt_fbcheck_a *v = glt_alloc(glt_fbcheck_x, sizeof *v);
    *v = (glt_fbcheck_a){ color, face, depth };
    GLT_COMMIT();
    return 1;
}

typedef struct { GLenum a; GLuint r; } glt_u_call;
static void glCreateShader_s(void *arg) { glt_u_call *c = arg; c->r = glCreateShader(c->a); }
static void glCreateProgram_s(void *arg) { glt_u_call *c = arg; c->r = glCreateProgram(); }
static void glCheckFramebufferStatus_s(void *arg) { glt_u_call *c = arg; c->r = glCheckFramebufferStatus(c->a); }
typedef struct { GLenum type; int n; GLuint *out; } glt_create_call;
static void glt_create_many_s(void *arg)
{
    glt_create_call *c = arg;
    for (int i = 0; i < c->n; ++i) c->out[i] = c->type ? glCreateShader(c->type) : glCreateProgram();
}
static struct { GLuint names[16]; int count; } glt_vs_pool, glt_fs_pool, glt_prog_pool;
static GLuint glt_create_pooled(GLenum type, GLuint *names, int *count)
{
    if (!*count) { glt_create_call c = { type, 16, names }; glt_call(glt_create_many_s, &c); *count = 16; }
    return names[--*count];
}
static GLuint glt_glCreateShader(GLenum type)
{
    if (!glt_direct() && type == GL_VERTEX_SHADER) return glt_create_pooled(type, glt_vs_pool.names, &glt_vs_pool.count);
    if (!glt_direct() && type == GL_FRAGMENT_SHADER) return glt_create_pooled(type, glt_fs_pool.names, &glt_fs_pool.count);
    glt_u_call c = { type, 0 }; glt_call(glCreateShader_s, &c); return c.r;
}
static GLuint glt_glCreateProgram(void)
{
    if (!glt_direct()) return glt_create_pooled(0, glt_prog_pool.names, &glt_prog_pool.count);
    glt_u_call c = { 0, 0 }; glt_call(glCreateProgram_s, &c); return c.r;
}
static GLenum glt_glCheckFramebufferStatus(GLenum target) { glt_u_call c = { target, 0 }; glt_call(glCheckFramebufferStatus_s, &c); return c.r; }

typedef struct { GLuint prog; const GLchar *name; GLint r; } glt_loc_call;
static void glGetUniformLocation_s(void *arg) { glt_loc_call *c = arg; c->r = glGetUniformLocation(c->prog, c->name); }
static GLint glt_glGetUniformLocation(GLuint prog, const GLchar *name) { glt_loc_call c = { prog, name, -1 }; glt_call(glGetUniformLocation_s, &c); return c.r; }

typedef struct { GLenum name; GLuint index; const GLubyte *r; } glt_str_call;
static void glGetString_s(void *arg) { glt_str_call *c = arg; c->r = glGetString(c->name); }
static void glGetStringi_s(void *arg) { glt_str_call *c = arg; c->r = glGetStringi(c->name, c->index); }
static const GLubyte *glt_glGetString(GLenum name) { glt_str_call c = { name, 0, NULL }; glt_call(glGetString_s, &c); return c.r; }
static const GLubyte *glt_glGetStringi(GLenum name, GLuint index) { glt_str_call c = { name, index, NULL }; glt_call(glGetStringi_s, &c); return c.r; }

typedef struct { GLenum target; GLintptr offset; GLsizeiptr length; GLbitfield access; void *r; } glt_map_call;
static void glMapBufferRange_s(void *arg) { glt_map_call *c = arg; c->r = glMapBufferRange(c->target, c->offset, c->length, c->access); }
static void *glt_glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{ glt_map_call c = { target, offset, length, access, NULL }; glt_call(glMapBufferRange_s, &c); return c.r; }
static void glUnmapBuffer_s(void *arg) { glt_u_call *c = arg; c->r = glUnmapBuffer(c->a); }
static GLboolean glt_glUnmapBuffer(GLenum target) { glt_u_call c = { target, 0 }; glt_call(glUnmapBuffer_s, &c); return (GLboolean)c.r; }

typedef struct { GLint x, y; GLsizei w, h; GLenum format, type; void *out; } glt_read_call;
static void glReadPixels_s(void *arg) { glt_read_call *c = arg; glReadPixels(c->x, c->y, c->w, c->h, c->format, c->type, c->out); }
static void glt_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *out)
{ glt_read_call c = { x, y, w, h, format, type, out }; glt_call(glReadPixels_s, &c); }

/* ---- glGetError: checked on the worker, in order, and logged there */
static void glt_check_x(void *p)
{
    const char *where = *(const char **)p;
    GLenum e = glGetError();
    if (e) {
        static int n;
        if (n++ < 40) void_log("[pkr-gl] GL error %04X at %s", e, where);
    }
}
static void glt_check(const char *where)
{
    *(const char **)glt_alloc(glt_check_x, sizeof(const char *)) = where;
    GLT_COMMIT();
}
static void glGetError_s(void *arg) { *(GLenum *)arg = glGetError(); }
static GLenum glt_glGetError(void) { GLenum e = 0; glt_call(glGetError_s, &e); return e; }

/* ---- fences: handles the worker maps to real ones */
static int glt_fence_slot(GLsync h, uint32_t *gen)
{
    uintptr_t v = (uintptr_t)h;
    uint32_t slot = (uint32_t)(v & 0xFFFu);
    if (!slot || slot > GLT_FENCES) return -1;
    *gen = (uint32_t)(v >> 12);
    return (int)slot - 1;
}

typedef struct { int slot; uint32_t gen; GLenum cond; GLbitfield flags; } glt_fence_a;
static void glt_fence_create_x(void *p)
{
    glt_fence_a *v = p;
    Q.real_fence[v->slot] = glFenceSync(v->cond, v->flags);
    if (!Q.real_fence[v->slot]) atomic_store_explicit(&Q.fence_failed[v->slot], v->gen, memory_order_release);
}
static void glt_fence_delete_x(void *p)
{
    glt_fence_a *v = p;
    if (Q.real_fence[v->slot]) glDeleteSync(Q.real_fence[v->slot]);
    Q.real_fence[v->slot] = 0;
}
/* Worker: every live fence that signalled is published with its generation. */
static uint32_t glt_live_gen[GLT_FENCES];      /* worker: the generation real_fence[slot] belongs to */
static void glt_fences_poll_all(void)
{
    int live = __atomic_load_n(&Q.fence_next, __ATOMIC_RELAXED);
    for (int i = 0; i < live && i < GLT_FENCES; ++i) {
        GLsync f = Q.real_fence[i];
        if (!f || atomic_load_explicit(&Q.fence_done[i], memory_order_relaxed) == glt_live_gen[i]) continue;
        GLenum r = glClientWaitSync(f, 0, 0);
        if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED)
            atomic_store_explicit(&Q.fence_done[i], glt_live_gen[i], memory_order_release);
        else if (r == GL_WAIT_FAILED)
            atomic_store_explicit(&Q.fence_failed[i], glt_live_gen[i], memory_order_release);
    }
}
static void glt_fence_create_gen_x(void *p)
{
    glt_fence_a *v = p;
    glt_fence_create_x(p);
    glt_live_gen[v->slot] = v->gen;
}
static void glt_fences_poll_x(void *p) { (void)p; glt_fences_poll_all(); }

static GLsync glt_glFenceSync(GLenum cond, GLbitfield flags)
{
    if (glt_direct()) return glFenceSync(cond, flags);
    int slot;
    if (Q.fence_free_count) slot = Q.fence_free[--Q.fence_free_count];
    else if (Q.fence_next < GLT_FENCES) slot = Q.fence_next++;
    else { void_log("[pkr-gl] thread: out of fence handles"); return 0; }
    uint32_t gen = (Q.fence_gen[slot] + 1u) & 0xFFFFFu;
    if (!gen) gen = 1;
    Q.fence_gen[slot] = gen;
    atomic_store_explicit(&Q.fence_done[slot], 0, memory_order_relaxed);
    atomic_store_explicit(&Q.fence_failed[slot], 0, memory_order_relaxed);
    glt_fence_a *v = glt_alloc(glt_fence_create_gen_x, sizeof *v);
    *v = (glt_fence_a){ slot, gen, cond, flags };
    GLT_COMMIT();
    return (GLsync)(uintptr_t)(((uintptr_t)gen << 12) | (uintptr_t)(slot + 1));
}

static void glt_glDeleteSync(GLsync h)
{
    if (glt_direct()) { glDeleteSync(h); return; }
    uint32_t gen;
    int slot = glt_fence_slot(h, &gen);
    if (slot < 0 || Q.fence_gen[slot] != gen) return;
    glt_fence_a *v = glt_alloc(glt_fence_delete_x, sizeof *v);
    *v = (glt_fence_a){ slot, gen, 0, 0 };
    GLT_COMMIT();
    Q.fence_gen[slot] = (gen + 1u) & 0xFFFFFu;     /* the handle is dead; the slot goes back */
    Q.fence_free[Q.fence_free_count++] = slot;
}

typedef struct { int slot; uint32_t gen; GLbitfield flags; GLuint64 timeout; GLenum r; } glt_wait_call;
static void glt_wait_s(void *arg)
{
    glt_wait_call *c = arg;
    GLsync f = Q.real_fence[c->slot];
    if (!f || glt_live_gen[c->slot] != c->gen) { c->r = GL_WAIT_FAILED; return; }
    c->r = glClientWaitSync(f, c->flags, c->timeout);
    if (c->r == GL_ALREADY_SIGNALED || c->r == GL_CONDITION_SATISFIED)
        atomic_store_explicit(&Q.fence_done[c->slot], c->gen, memory_order_release);
    else if (c->r == GL_WAIT_FAILED)
        atomic_store_explicit(&Q.fence_failed[c->slot], c->gen, memory_order_release);
}

static GLenum glt_glClientWaitSync(GLsync h, GLbitfield flags, GLuint64 timeout)
{
    if (glt_direct()) return glClientWaitSync(h, flags, timeout);
    uint32_t gen;
    int slot = glt_fence_slot(h, &gen);
    if (slot < 0) return GL_WAIT_FAILED;
    if (Q.fence_gen[slot] != gen || atomic_load_explicit(&Q.fence_failed[slot], memory_order_acquire) == gen) return GL_WAIT_FAILED;
    if (atomic_load_explicit(&Q.fence_done[slot], memory_order_acquire) == gen) return GL_ALREADY_SIGNALED;
    if (!timeout) {
        /* a poll: the worker looks again soon; the answer meanwhile is "not yet" */
        glt_alloc(glt_fences_poll_x, 0);
        glt_publish();
        return GL_TIMEOUT_EXPIRED;
    }
    glt_wait_call c = { slot, gen, flags, timeout, GL_WAIT_FAILED };
    glt_call(glt_wait_s, &c);
    return c.r;
}

static void glt_finish_x(void *p) { (void)p; glFinish(); }
static void glt_glFinish(void)
{
    if (glt_direct()) glFinish();
    else glt_call(glt_finish_x, NULL);
}

/* ---- queries: results published per name */
typedef struct { GLenum target; GLuint name; uint32_t gen; } glt_query_a;
static void glt_begin_query_x(void *p) { glt_query_a *v = p; glBeginQuery(v->target, v->name); }
static void glt_glBeginQuery(GLenum target, GLuint name)
{
    if (glt_direct()) { glBeginQuery(target, name); return; }
    if (name < GLT_QUERIES) { ++Q.query_gen[name]; Q.query_target[name] = target; }
    glt_query_a *v = glt_alloc(glt_begin_query_x, sizeof *v);
    *v = (glt_query_a){ target, name, 0 };
    GLT_COMMIT();
}
static void glt_query_poll_x(void *p)
{
    glt_query_a *v = p;
    if (atomic_load_explicit(&Q.query_done[v->name], memory_order_relaxed) == v->gen) return;
    GLuint ready = 0;
    glGetQueryObjectuiv(v->name, GL_QUERY_RESULT_AVAILABLE, &ready);
    if (!ready) return;
    uint64_t value = 0;
    if (v->target == 0x88BF /* TIME_ELAPSED */ && Q.get_query_u64) {
        GLuint64 ns = 0;
        Q.get_query_u64(v->name, GL_QUERY_RESULT, &ns);
        value = ns;
    } else {
        GLuint r = 0;
        glGetQueryObjectuiv(v->name, GL_QUERY_RESULT, &r);
        value = r;
    }
    Q.query_value[v->name] = value;
    atomic_store_explicit(&Q.query_done[v->name], v->gen, memory_order_release);
}
typedef struct { GLuint name; GLenum pname; GLuint *out; } glt_queryv_call;
static void glt_queryv_s(void *arg) { glt_queryv_call *c = arg; glGetQueryObjectuiv(c->name, c->pname, c->out); }
/* AVAILABLE answers from the published result (and asks the worker to look again);
 * RESULT gives the published value. */
static int glt_query_published(GLuint name, uint64_t *value)
{
    if (name >= GLT_QUERIES) return 0;
    uint32_t gen = Q.query_gen[name];
    if (atomic_load_explicit(&Q.query_done[name], memory_order_acquire) == gen) { *value = Q.query_value[name]; return 1; }
    glt_query_a *v = glt_alloc(glt_query_poll_x, sizeof *v);
    *v = (glt_query_a){ Q.query_target[name], name, gen };
    glt_publish();
    return 0;
}
static void glt_glGetQueryObjectuiv(GLuint name, GLenum pname, GLuint *out)
{
    if (glt_direct()) { glGetQueryObjectuiv(name, pname, out); return; }
    if (name < GLT_QUERIES && (pname == GL_QUERY_RESULT_AVAILABLE || pname == GL_QUERY_RESULT)) {
        uint64_t value = 0;
        int ready = glt_query_published(name, &value);
        if (pname == GL_QUERY_RESULT_AVAILABLE) { *out = (GLuint)ready; return; }
        if (ready) { *out = (GLuint)value; return; }
    }
    glt_queryv_call c = { name, pname, out };
    glt_call(glt_queryv_s, &c);
}

/* ---- the backend's extension entry points, called through pointers */
typedef struct { PFNGLCOPYIMAGESUBDATAEXTPROC fn; GLuint s; GLenum st; GLint sl, sx, sy, sz; GLuint d; GLenum dt; GLint dl, dx, dy, dz;
    GLsizei w, h, depth; } glt_copy_image_a;
static void glt_copy_image_x(void *p)
{
    glt_copy_image_a *v = p;
    v->fn(v->s, v->st, v->sl, v->sx, v->sy, v->sz, v->d, v->dt, v->dl, v->dx, v->dy, v->dz, v->w, v->h, v->depth);
}
static void glt_copy_image(PFNGLCOPYIMAGESUBDATAEXTPROC fn, GLuint s, GLenum st, GLint sl, GLint sx, GLint sy, GLint sz,
    GLuint d, GLenum dt, GLint dl, GLint dx, GLint dy, GLint dz, GLsizei w, GLsizei h, GLsizei depth)
{
    if (glt_direct()) { fn(s, st, sl, sx, sy, sz, d, dt, dl, dx, dy, dz, w, h, depth); return; }
    glt_copy_image_a *v = glt_alloc(glt_copy_image_x, sizeof *v);
    *v = (glt_copy_image_a){ fn, s, st, sl, sx, sy, sz, d, dt, dl, dx, dy, dz, w, h, depth };
    GLT_COMMIT();
}

typedef struct { PFNGLBUFFERSTORAGEEXTPROC fn; GLenum target; GLsizeiptr size; const void *data; GLbitfield flags; } glt_storage_call;
static void glt_storage_s(void *arg) { glt_storage_call *c = arg; c->fn(c->target, c->size, c->data, c->flags); }
static void glt_buffer_storage(PFNGLBUFFERSTORAGEEXTPROC fn, GLenum target, GLsizeiptr size, const void *data, GLbitfield flags)
{ glt_storage_call c = { fn, target, size, data, flags }; glt_call(glt_storage_s, &c); }

typedef struct { PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC fn; GLenum target, attachment, textarget; GLuint texture; GLint level; GLsizei samples; } glt_fbms_a;
static void glt_fbms_x(void *p) { glt_fbms_a *v = p; v->fn(v->target, v->attachment, v->textarget, v->texture, v->level, v->samples); }
static void glt_fb_tex_ms(PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC fn, GLenum target, GLenum attachment, GLenum textarget,
    GLuint texture, GLint level, GLsizei samples)
{
    if (glt_direct()) { fn(target, attachment, textarget, texture, level, samples); return; }
    glt_fbms_a *v = glt_alloc(glt_fbms_x, sizeof *v);
    *v = (glt_fbms_a){ fn, target, attachment, textarget, texture, level, samples };
    GLT_COMMIT();
}

typedef struct { PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC fn; GLenum target; GLsizei samples; GLenum format; GLsizei w, h; } glt_rbms_a;
static void glt_rbms_x(void *p) { glt_rbms_a *v = p; v->fn(v->target, v->samples, v->format, v->w, v->h); }
static void glt_rb_ms(PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC fn, GLenum target, GLsizei samples, GLenum format, GLsizei w, GLsizei h)
{
    if (glt_direct()) { fn(target, samples, format, w, h); return; }
    glt_rbms_a *v = glt_alloc(glt_rbms_x, sizeof *v);
    *v = (glt_rbms_a){ fn, target, samples, format, w, h };
    GLT_COMMIT();
}

/* ---- EGL: every call waits (context, surfaces, swap) */
typedef struct { int op; EGLDisplay dpy; EGLSurface draw, read; EGLContext ctx; EGLConfig cfg; EGLint i; EGLint *out;
    const EGLint *attrs; EGLConfig *cfgs; EGLNativeWindowType win; EGLnsecsANDROID ns; PFNEGLPRESENTATIONTIMEANDROIDPROC pt;
    intptr_t r; } glt_egl_call;
enum { E_GETDISPLAY, E_INIT, E_CHOOSE, E_CTX, E_PBUF, E_WINSURF, E_MAKECURRENT, E_DESTROYSURF, E_DESTROYCTX, E_GETERROR,
       E_QUERYSTRING, E_QUERYSURF, E_SWAP, E_INTERVAL, E_PRESENTTIME };
static void glt_egl_s(void *arg)
{
    glt_egl_call *c = arg;
    switch (c->op) {
    case E_GETDISPLAY: c->r = (intptr_t)eglGetDisplay((EGLNativeDisplayType)c->win); break;
    case E_INIT: c->r = eglInitialize(c->dpy, NULL, NULL); break;
    case E_CHOOSE: c->r = eglChooseConfig(c->dpy, c->attrs, c->cfgs, c->i, c->out); break;
    case E_CTX: c->r = (intptr_t)eglCreateContext(c->dpy, c->cfg, c->ctx, c->attrs); break;
    case E_PBUF: c->r = (intptr_t)eglCreatePbufferSurface(c->dpy, c->cfg, c->attrs); break;
    case E_WINSURF: c->r = (intptr_t)eglCreateWindowSurface(c->dpy, c->cfg, c->win, c->attrs); break;
    case E_MAKECURRENT: c->r = eglMakeCurrent(c->dpy, c->draw, c->read, c->ctx); break;
    case E_DESTROYSURF: c->r = eglDestroySurface(c->dpy, c->draw); break;
    case E_DESTROYCTX: c->r = eglDestroyContext(c->dpy, c->ctx); break;
    case E_GETERROR: c->r = eglGetError(); break;
    case E_QUERYSTRING: c->r = (intptr_t)eglQueryString(c->dpy, c->i); break;
    case E_QUERYSURF: c->r = eglQuerySurface(c->dpy, c->draw, c->i, c->out); break;
    case E_SWAP: c->r = eglSwapBuffers(c->dpy, c->draw); glt_fences_poll_all(); break;
    case E_INTERVAL: c->r = eglSwapInterval(c->dpy, c->i); break;
    case E_PRESENTTIME: c->r = c->pt(c->dpy, c->draw, c->ns); break;
    }
}
#define GLT_EGL(...) ({ glt_egl_call _c = { __VA_ARGS__ }; glt_call(glt_egl_s, &_c); _c.r; })
static EGLDisplay glt_eglGetDisplay(EGLNativeDisplayType id) { return (EGLDisplay)GLT_EGL(.op = E_GETDISPLAY, .win = (EGLNativeWindowType)id); }
static EGLBoolean glt_eglInitialize(EGLDisplay d, EGLint *a, EGLint *b) { (void)a; (void)b; return (EGLBoolean)GLT_EGL(.op = E_INIT, .dpy = d); }
static EGLBoolean glt_eglChooseConfig(EGLDisplay d, const EGLint *attrs, EGLConfig *cfgs, EGLint size, EGLint *n)
{ return (EGLBoolean)GLT_EGL(.op = E_CHOOSE, .dpy = d, .attrs = attrs, .cfgs = cfgs, .i = size, .out = n); }
static EGLContext glt_eglCreateContext(EGLDisplay d, EGLConfig cfg, EGLContext share, const EGLint *attrs)
{ return (EGLContext)GLT_EGL(.op = E_CTX, .dpy = d, .cfg = cfg, .ctx = share, .attrs = attrs); }
static EGLSurface glt_eglCreatePbufferSurface(EGLDisplay d, EGLConfig cfg, const EGLint *attrs)
{ return (EGLSurface)GLT_EGL(.op = E_PBUF, .dpy = d, .cfg = cfg, .attrs = attrs); }
static EGLSurface glt_eglCreateWindowSurface(EGLDisplay d, EGLConfig cfg, EGLNativeWindowType w, const EGLint *attrs)
{ return (EGLSurface)GLT_EGL(.op = E_WINSURF, .dpy = d, .cfg = cfg, .win = w, .attrs = attrs); }
static EGLBoolean glt_eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext ctx)
{ return (EGLBoolean)GLT_EGL(.op = E_MAKECURRENT, .dpy = d, .draw = draw, .read = read, .ctx = ctx); }
static EGLBoolean glt_eglDestroySurface(EGLDisplay d, EGLSurface s) { return (EGLBoolean)GLT_EGL(.op = E_DESTROYSURF, .dpy = d, .draw = s); }
static EGLBoolean glt_eglDestroyContext(EGLDisplay d, EGLContext c) { return (EGLBoolean)GLT_EGL(.op = E_DESTROYCTX, .dpy = d, .ctx = c); }
static EGLint glt_eglGetError(void) { return (EGLint)GLT_EGL(.op = E_GETERROR); }
static const char *glt_eglQueryString(EGLDisplay d, EGLint name) { return (const char *)GLT_EGL(.op = E_QUERYSTRING, .dpy = d, .i = name); }
static EGLBoolean glt_eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint attr, EGLint *out)
{ return (EGLBoolean)GLT_EGL(.op = E_QUERYSURF, .dpy = d, .draw = s, .i = attr, .out = out); }
static EGLBoolean glt_eglSwapBuffers(EGLDisplay d, EGLSurface s) { return (EGLBoolean)GLT_EGL(.op = E_SWAP, .dpy = d, .draw = s); }
static EGLBoolean glt_eglSwapInterval(EGLDisplay d, EGLint i) { return (EGLBoolean)GLT_EGL(.op = E_INTERVAL, .dpy = d, .i = i); }
static EGLBoolean glt_presentation_time(PFNEGLPRESENTATIONTIMEANDROIDPROC fn, EGLDisplay d, EGLSurface s, EGLnsecsANDROID ns)
{ return (EGLBoolean)GLT_EGL(.op = E_PRESENTTIME, .dpy = d, .draw = s, .ns = ns, .pt = fn); }

/* ---- the swap without a wait: the worker swaps, publishes the surface size and any
 * failure; the game goes on with the next frame while the worker finishes this one. */
typedef struct { EGLDisplay dpy; EGLSurface surface; } glt_swap_a;
static void glt_swap_x(void *p)
{
    glt_swap_a *v = p;
    W.frame_draws = 0;
    EGLBoolean ok = eglSwapBuffers(v->dpy, v->surface);
    if (!ok) {
        EGLint error = eglGetError();
        atomic_store_explicit(&Q.swap_failed, (uint32_t)error, memory_order_release);
        if (error == EGL_CONTEXT_LOST) pkr_renderer_lost("eglSwapBuffers: EGL_CONTEXT_LOST (0x300E)");
        static int logged;
        if (logged++ < 8) void_log("[pkr-gl] eglSwapBuffers failed %04X (GL thread)", error);
    }
    EGLint w = 0, h = 0;
    eglQuerySurface(v->dpy, v->surface, EGL_WIDTH, &w);
    eglQuerySurface(v->dpy, v->surface, EGL_HEIGHT, &h);
    atomic_store_explicit(&Q.surf_w, w, memory_order_relaxed);
    atomic_store_explicit(&Q.surf_h, h, memory_order_relaxed);
    glt_fences_poll_all();
    atomic_fetch_add(&Q.swaps_done, 1);                 /* seq_cst: pairs with the producer's wait */
    if (atomic_load(&Q.producer_waiting)) {
        atomic_fetch_add_explicit(&Q.progress, 1, memory_order_release);
        glt_futex(&Q.progress, FUTEX_WAKE_PRIVATE, 1);
    }
}
static int glt_swap_pred(void *arg)
{
    return atomic_load(&Q.swaps_done) + 1 >= *(uint64_t *)arg;
}
static EGLBoolean glt_swap_async(EGLDisplay dpy, EGLSurface surface)
{
    /* the previous frame's swap must be done before this one is queued */
    uint64_t want = Q.swaps_issued;
    if (!glt_swap_pred(&want)) { glt_publish(); glt_wait_progress(glt_swap_pred, &want, UINT64_MAX); }
    glt_swap_a *v = glt_alloc(glt_swap_x, sizeof *v);
    *v = (glt_swap_a){ dpy, surface };
    ++Q.swaps_issued;
    glt_publish();
    return EGL_TRUE;
}
/* The window surface's size: the worker's last answer, asked for once when there is none. */
static void glt_surface_size(EGLDisplay dpy, EGLSurface surface, EGLint *w, EGLint *h)
{
    *w = atomic_load_explicit(&Q.surf_w, memory_order_relaxed);
    *h = atomic_load_explicit(&Q.surf_h, memory_order_relaxed);
    if (*w > 0 && *h > 0) return;
    glt_eglQuerySurface(dpy, surface, EGL_WIDTH, w);
    glt_eglQuerySurface(dpy, surface, EGL_HEIGHT, h);
}
typedef struct { EGLDisplay dpy; EGLSurface surface; PFNEGLPRESENTATIONTIMEANDROIDPROC fn; EGLnsecsANDROID ns; } glt_ptime_a;
static void glt_ptime_x(void *p) { glt_ptime_a *v = p; v->fn(v->dpy, v->surface, v->ns); }
static EGLBoolean glt_presentation_time_async(PFNEGLPRESENTATIONTIMEANDROIDPROC fn, EGLDisplay dpy, EGLSurface s, EGLnsecsANDROID ns)
{
    if (glt_direct() || !Q.async_swap) return glt_presentation_time(fn, dpy, s, ns);
    glt_ptime_a *v = glt_alloc(glt_ptime_x, sizeof *v);
    *v = (glt_ptime_a){ dpy, s, fn, ns };
    GLT_COMMIT();
    return EGL_TRUE;
}

/* Every 600 swaps: what the game thread recorded and how often it waited. */
static void glt_stats_frame(void)
{
    static uint64_t frames, commands0, syncs0, waits0;
    if (!Q.on || ++frames % 600) return;
    void_log("[pkr-gl] thread: %.0f calls/frame, %.2f waited calls/frame, %.2f ring or swap waits/frame",
             (double)(Q.commands - commands0) / 600.0, (double)(Q.syncs - syncs0) / 600.0, (double)(Q.waits - waits0) / 600.0);
    commands0 = Q.commands; syncs0 = Q.syncs; waits0 = Q.waits;
    glt_draw_stats();
    Dl_info self;
    uintptr_t base = dladdr((void *)glt_stats_frame, &self) ? (uintptr_t)self.dli_fbase : 0;
    char line[512];
    int used = snprintf(line, sizeof line, "[pkr-gl] thread waits by call (fn@caller, offsets):");
    for (int i = 0; i < 32 && glt_sync_hist[i].fn; ++i) {
        if (glt_sync_hist[i].n && used < (int)sizeof line - 40)
            used += snprintf(line + used, sizeof line - (size_t)used, " %lx@%lx x%u;",
                             (unsigned long)((uintptr_t)glt_sync_hist[i].fn - base),
                             (unsigned long)((uintptr_t)glt_sync_hist[i].caller - base), glt_sync_hist[i].n);
        glt_sync_hist[i].n = 0;
    }
    void_log("%s", line);
    if (Q.exp & 0x10) {
        used = snprintf(line, sizeof line, "[pkr-gl] QA commands per frame by function (offset xN):");
        for (int k = 0; k < 24; ++k) {
            int best = -1;
            for (int i = 0; i < 128; ++i) if (glt_fn_census[i].n && (best < 0 || glt_fn_census[i].n > glt_fn_census[best].n)) best = i;
            if (best < 0 || used > (int)sizeof line - 40) break;
            used += snprintf(line + used, sizeof line - (size_t)used, " %lx x%.1f;",
                             (unsigned long)((uintptr_t)glt_fn_census[best].fn - base), (double)glt_fn_census[best].n / 600.0);
            glt_fn_census[best].n = 0;
        }
        for (int i = 0; i < 128; ++i) glt_fn_census[i].n = 0;
        void_log("%s", line);
    }
}

/* ------------------------------------------------------------- start and stop */
static void glt_start(void)
{
    if (Q.on) return;
    char value[PROP_VALUE_MAX] = "";
    __system_property_get("debug.pk.glthread", value);
    if (value[0] == '0') { void_log("[pkr-gl] debug.pk.glthread=0: GL calls on the game thread"); return; }
    Q.async_swap = value[0] != '1';          /* 1: the thread, but every swap waits (no frame in flight) */
    {
        char e[PROP_VALUE_MAX] = "", n[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.glexp", e);
        __system_property_get("debug.pk.glexp_n", n);
        Q.exp = (int)strtol(e, NULL, 0);
        Q.exp_n = n[0] ? atoi(n) : 64;
        if (Q.exp) void_log("[pkr-gl] QA: debug.pk.glexp=0x%x glexp_n=%d", Q.exp, Q.exp_n);
    }
    Q.swaps_issued = 0;
    atomic_store(&Q.swaps_done, 0);
    atomic_store(&Q.surf_w, 0);
    atomic_store(&Q.surf_h, 0);
    void *ring = NULL;
    if (posix_memalign(&ring, 64, GLT_RING)) return;
    Q.ring = (uint8_t *)ring;
    Q.head_local = Q.head_pub = Q.tail_seen = 0;
    Q.worker_tid = 0;
    Q.worker_tp = NULL;
    atomic_store(&Q.head, 0);
    atomic_store(&Q.tail, 0);
    Q.stop = 0;
    Q.get_query_u64 = (void (*)(GLuint, GLenum, GLuint64 *))eglGetProcAddress("glGetQueryObjectui64vEXT");
    /* the worker runs where the game's guest threads may run (the big cores) */
    cpu_set_t mask;
    int have_mask = sched_getaffinity(0, sizeof mask, &mask) == 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    if (pthread_create(&Q.worker, &attr, glt_worker_main, NULL)) {
        pthread_attr_destroy(&attr);
        free(Q.ring);
        Q.ring = NULL;
        void_log("[pkr-gl] thread: pthread_create failed, GL calls on the game thread");
        return;
    }
    pthread_attr_destroy(&attr);
    while (!Q.worker_tid) sched_yield();
    /* The worker gets a big core of its own; guest threads keep the rest (threads.c). */
    extern int void_guest_reserve_big_core(cpu_set_t *guest_out);
    cpu_set_t guest;
    Q.worker_cpu = void_guest_reserve_big_core(&guest);
    if (Q.worker_cpu >= 0) {
        cpu_set_t own;
        CPU_ZERO(&own);
        CPU_SET(Q.worker_cpu, &own);
        sched_setaffinity(Q.worker_tid, sizeof own, &own);
        Q.guest_cpus = guest;
        Q.split_cores = 1;
    } else if (have_mask) sched_setaffinity(Q.worker_tid, sizeof mask, &mask);
    Q.on = 1;
    void_log("[pkr-gl] thread: GL calls on their own thread (tid %d), ring %u MiB, swap %s", (int)Q.worker_tid,
             GLT_RING >> 20, Q.async_swap ? "without a wait (one frame in flight)" : "waited for");
}

static void glt_stop_s(void *arg) { (void)arg; Q.stop = 1; }
static void glt_stop(void)
{
    if (!Q.on) return;
    glt_call(glt_stop_s, NULL);
    pthread_join(Q.worker, NULL);
    Q.on = 0;
    free(Q.ring);
    Q.ring = NULL;
    void_log("[pkr-gl] thread stopped: %llu calls recorded, %llu waited for", (unsigned long long)Q.commands,
             (unsigned long long)Q.syncs);
}

/* ------------------------------------------------------------- the redirection */
#define glActiveTexture glt_glActiveTexture
#define glAttachShader glt_glAttachShader
#define glBeginQuery glt_glBeginQuery
#define glBindBuffer glt_glBindBuffer
#define glBindBufferRange glt_glBindBufferRange
#define glBindFramebuffer glt_glBindFramebuffer
#define glBindRenderbuffer glt_glBindRenderbuffer
#define glBindSampler glt_glBindSampler
#define glBindTexture glt_glBindTexture
#define glBindVertexArray glt_glBindVertexArray
#define glBlendEquation glt_glBlendEquation
#define glBlendFunc glt_glBlendFunc
#define glBlitFramebuffer glt_glBlitFramebuffer
#define glBufferData glt_glBufferData
#define glBufferSubData glt_glBufferSubData
#define glCheckFramebufferStatus glt_glCheckFramebufferStatus
#define glClear glt_glClear
#define glClearColor glt_glClearColor
#define glClearDepthf glt_glClearDepthf
#define glClearStencil glt_glClearStencil
#define glClientWaitSync glt_glClientWaitSync
#define glColorMask glt_glColorMask
#define glCompileShader glt_glCompileShader
#define glCompressedTexSubImage2D glt_glCompressedTexSubImage2D
#define glCreateProgram glt_glCreateProgram
#define glCreateShader glt_glCreateShader
#define glCullFace glt_glCullFace
#define glDeleteBuffers glt_glDeleteBuffers
#define glDeleteFramebuffers glt_glDeleteFramebuffers
#define glDeleteProgram glt_glDeleteProgram
#define glDeleteQueries glt_glDeleteQueries
#define glDeleteRenderbuffers glt_glDeleteRenderbuffers
#define glDeleteShader glt_glDeleteShader
#define glDeleteSync glt_glDeleteSync
#define glDeleteTextures glt_glDeleteTextures
#define glDepthFunc glt_glDepthFunc
#define glDepthMask glt_glDepthMask
#define glDepthRangef glt_glDepthRangef
#define glDisable glt_glDisable
#define glDisableVertexAttribArray glt_glDisableVertexAttribArray
#define glDrawArrays glt_glDrawArrays
#define glDrawBuffers glt_glDrawBuffers
#define glEnable glt_glEnable
#define glEnableVertexAttribArray glt_glEnableVertexAttribArray
#define glEndQuery glt_glEndQuery
#define glFenceSync glt_glFenceSync
#define glFinish glt_glFinish
#define glFlush glt_glFlush
#define glFramebufferRenderbuffer glt_glFramebufferRenderbuffer
#define glFramebufferTexture2D glt_glFramebufferTexture2D
#define glFrontFace glt_glFrontFace
#define glGenBuffers glt_glGenBuffers
#define glGenFramebuffers glt_glGenFramebuffers
#define glGenQueries glt_glGenQueries
#define glGenRenderbuffers glt_glGenRenderbuffers
#define glGenSamplers glt_glGenSamplers
#define glGenTextures glt_glGenTextures
#define glGenVertexArrays glt_glGenVertexArrays
#define glGenerateMipmap glt_glGenerateMipmap
#define glGetError glt_glGetError
#define glGetFloatv glt_glGetFloatv
#define glGetIntegerv glt_glGetIntegerv
#define glGetProgramInfoLog glt_glGetProgramInfoLog
#define glGetProgramiv glt_glGetProgramiv
#define glGetQueryObjectuiv glt_glGetQueryObjectuiv
#define glGetShaderInfoLog glt_glGetShaderInfoLog
#define glGetShaderiv glt_glGetShaderiv
#define glGetString glt_glGetString
#define glGetStringi glt_glGetStringi
#define glGetUniformLocation glt_glGetUniformLocation
#define glInvalidateFramebuffer glt_glInvalidateFramebuffer
#define glLinkProgram glt_glLinkProgram
#define glMapBufferRange glt_glMapBufferRange
#define glPixelStorei glt_pixel_store
#define glReadPixels glt_glReadPixels
#define glRenderbufferStorage glt_glRenderbufferStorage
#define glSamplerParameterf glt_glSamplerParameterf
#define glSamplerParameteri glt_glSamplerParameteri
#define glScissor glt_glScissor
#define glShaderSource glt_glShaderSource
#define glStencilFunc glt_glStencilFunc
#define glStencilMask glt_glStencilMask
#define glStencilOp glt_glStencilOp
#define glTexParameteri glt_glTexParameteri
#define glTexStorage2D glt_glTexStorage2D
#define glTexStorage3D glt_glTexStorage3D
#define glTexSubImage2D glt_glTexSubImage2D
#define glTexSubImage3D glt_glTexSubImage3D
#define glUniform1i glt_glUniform1i
#define glUniform4uiv glt_glUniform4uiv
#define glUnmapBuffer glt_glUnmapBuffer
#define glUseProgram glt_glUseProgram
#define glVertexAttrib4f glt_glVertexAttrib4f
#define glVertexAttribFormat glt_glVertexAttribFormat
#define glVertexAttribBinding glt_glVertexAttribBinding
#define glBindVertexBuffer glt_glBindVertexBuffer
#define glVertexAttribPointer glt_glVertexAttribPointer
#define glViewport glt_glViewport
#define eglChooseConfig glt_eglChooseConfig
#define eglCreateContext glt_eglCreateContext
#define eglCreatePbufferSurface glt_eglCreatePbufferSurface
#define eglCreateWindowSurface glt_eglCreateWindowSurface
#define eglDestroyContext glt_eglDestroyContext
#define eglDestroySurface glt_eglDestroySurface
#define eglGetDisplay glt_eglGetDisplay
#define eglGetError glt_eglGetError
#define eglInitialize glt_eglInitialize
#define eglMakeCurrent glt_eglMakeCurrent
#define eglQueryString glt_eglQueryString
#define eglQuerySurface glt_eglQuerySurface
#define eglSwapBuffers glt_eglSwapBuffers
#define eglSwapInterval glt_eglSwapInterval
