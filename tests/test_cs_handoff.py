"""Critical-section ownership handoff, compiled from android/host/threads.c.

The fixture extracts cs_enter, cs_leave, TryEnterCriticalSection and
DeleteCriticalSection and links them with a stub pthread. A Windows fiber
scheduler runs those functions. It never sleeps. The old leave cleared the
owner and woke every waiter, so the releaser, still holding the guest
machine, took the section back; TryEnter then returns 1 and the hammer
Enter returns before any waiter runs. Those checks fail that path in one
pass. A correct leave names the oldest waiter, signals only that waiter, and
TryEnter keeps failing until that assignment is released.
"""
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_shaders import CLANG_CL, host_environment  # noqa: E402

OUT = ROOT / "build" / "tests" / "cs-handoff"


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def snippet(source, start_mark, end_mark):
    start = source.index(start_mark)
    end = source.index(end_mark, start)
    return source[start:end]


HARNESS = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "CHECK failed line %d: %s\n", __LINE__, #cond); dump_actors(); exit(1); } } while (0)

typedef int pthread_mutex_t;
typedef int pthread_cond_t;
#define PTHREAD_MUTEX_INITIALIZER 0
#define PTHREAD_COND_INITIALIZER 0
#define WINAPI_EXPORT(dll, name, nargs) static uint32_t name##_impl(void)
#define ARG(i) MEM32(g_esp + 4u + 4u * (uint32_t)(i))

static unsigned trace_writes;
static unsigned host_stores[4];
#ifdef PK_NAN_TRACE
#define PK_WTRACE_HOST_WRITE(addr, size, ...) do { \
    uint32_t _wt_addr = (uint32_t)(addr); \
    (void)(size); \
    ++trace_writes; \
    __VA_ARGS__; \
} while (0)
#endif
#define PK_HOST_STORE(site, addr) do { (void)(addr); if ((unsigned)(site) < 4u) ++host_stores[site]; } while (0)

_Alignas(8) static uint8_t guest[2048];
#define MEM32(a) (*(uint32_t *)(guest + (uint32_t)(a)))
static uint32_t g_esp;
static uint32_t g_cur_func;

enum {
    CS_A = 0x40,
    CS_B = 0x80,
    TID_OWNER = 0x104,
    TID_OLDEST = 0x108,
    TID_NEWER = 0x10C,
    TID_UNRELATED = 0x110,
    TID_THIEF = 0x114
};

static unsigned lock_depth, lock_entries, signal_count, broadcast_count;
static unsigned blocks_begun, blocks_ended;
static pthread_cond_t *signaled_ptr[8];
static int cooperative, lost_signal, b_released;
static void *scheduler_fiber;

typedef struct void_thread { pthread_cond_t cs_cond_self; } void_thread;
typedef struct actor actor;
struct actor {
    void *fiber;
    void (*proc)(void);
    const char *name;
    void_thread thread;
    uint32_t tid;
    int started, done, at_block, in_wait, signaled, yield_only;
    int progress;
    unsigned waits;
};
static actor *active;
static actor *actors[8];
static int nactors;
static actor *machine_holder;
static actor *start_q[8];
static int start_n;
static actor *mw_q[8];
static int mw_n;
static actor solo;
static actor *owner, *oldest, *newer, *unrelated, *thief;
static void (*on_wait)(pthread_cond_t *cond);

@CS_STATE@

static void dump_actors(void);
static void cs_leave(uint32_t cs);

static void pthread_mutex_lock(pthread_mutex_t *lock)
{
    CHECK(lock == &cs_lock && lock_depth == 0);
    lock_depth = 1;
    ++lock_entries;
}
static void pthread_mutex_unlock(pthread_mutex_t *lock)
{
    CHECK(lock == &cs_lock && lock_depth == 1);
    lock_depth = 0;
}
static void pthread_cond_signal(pthread_cond_t *cond)
{
    CHECK(lock_depth == 1 && signal_count < 8);
    signaled_ptr[signal_count++] = cond;
    for (int i = 0; i < nactors; i++) {
        if (&actors[i]->thread.cs_cond_self == cond) actors[i]->signaled = 1;
    }
    if (active && &active->thread.cs_cond_self == cond) active->signaled = 1;
}
static void pthread_cond_broadcast(pthread_cond_t *cond)
{
    (void)cond;
    ++broadcast_count;
    fprintf(stderr, "broadcast wakes every section; that is the starvation path\n");
    exit(1);
}
static int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    CHECK(mutex == &cs_lock && lock_depth == 1);
    CHECK(active && cond == &active->thread.cs_cond_self);
    lock_depth = 0;
    if (!cooperative) {
        CHECK(on_wait != NULL);
        on_wait(cond);
        CHECK(lock_depth == 0);
        lock_depth = 1;
        return 0;
    }
    ++active->waits;
    active->in_wait = 1;
    active->signaled = 0;
    SwitchToFiber(scheduler_fiber);
    CHECK(active->signaled);
    active->in_wait = 0;
    active->signaled = 0;
    lock_depth = 1;
    return 0;
}
static uint32_t void_thread_id(void) { return active->tid; }
static void_thread *void_thread_self(void) { return &active->thread; }
static void void_log(const char *fmt, ...) { (void)fmt; }
static void void_blocking_begin(void)
{
    ++blocks_begun;
    if (!cooperative) return;
    CHECK(machine_holder == active);
    machine_holder = NULL;
    active->at_block = 1;
    SwitchToFiber(scheduler_fiber);
    active->at_block = 0;
}
static void void_blocking_end(void)
{
    ++blocks_ended;
    if (!cooperative) return;
    if (machine_holder) {
        CHECK(start_n < 8 && mw_n < 8);
        mw_q[mw_n++] = active;
        SwitchToFiber(scheduler_fiber);
    }
    CHECK(machine_holder == NULL);
    machine_holder = active;
}

@CS_ENTER@
@CS_LEAVE@
@CS_TRY@
@CS_DELETE@

static uint32_t try_enter(uint32_t cs)
{
    MEM32(g_esp + 4) = cs;
    return TryEnterCriticalSection_impl();
}
static void delete_cs(uint32_t cs)
{
    MEM32(g_esp + 4) = cs;
    (void)DeleteCriticalSection_impl();
}
static void finish_switch(void)
{
    active->done = 1;
    if (machine_holder == active) machine_holder = NULL;
    SwitchToFiber(scheduler_fiber);
}
static void yield_machine(void)
{
    active->yield_only = 1;
    void_blocking_begin();
    void_blocking_end();
    active->yield_only = 0;
}
static void use_solo(uint32_t tid)
{
    memset(&solo, 0, sizeof solo);
    solo.tid = tid;
    solo.name = "solo";
    solo.started = 1;
    active = &solo;
    nactors = 1;
    actors[0] = &solo;
    cooperative = 0;
    on_wait = NULL;
}
static void reset_sync(void)
{
    memset(guest, 0, sizeof guest);
    memset(host_stores, 0, sizeof host_stores);
    memset(signaled_ptr, 0, sizeof signaled_ptr);
    cs_waiter_list = NULL;
    cs_waiters = 0;
    lock_depth = lock_entries = signal_count = broadcast_count = 0;
    blocks_begun = blocks_ended = 0;
    trace_writes = 0;
    cooperative = 0;
    lost_signal = 0;
    b_released = 0;
    on_wait = NULL;
    active = NULL;
    machine_holder = NULL;
    nactors = start_n = mw_n = 0;
    g_esp = 0x500;
    g_cur_func = 0xABCDu;
}
static void own(uint32_t cs, uint32_t tid, uint32_t recursion, uint32_t locks)
{
    MEM32(cs + 12) = tid;
    MEM32(cs + 8) = recursion;
    MEM32(cs + 4) = locks;
}
static void park(cs_waiter *waiter, cs_waiter *newer, uint32_t cs, uint32_t tid, pthread_cond_t *cond)
{
    memset(waiter, 0, sizeof *waiter);
    waiter->next = newer;
    waiter->cs = cs;
    waiter->tid = tid;
    waiter->cond = cond;
}
static void wake_by_owner(pthread_cond_t *cond)
{
    (void)cond;
    uint32_t saved = active->tid;
    active->tid = TID_OWNER;
    cs_leave(CS_A);
    active->tid = saved;
    CHECK(cs_waiter_list != NULL);
    CHECK(cs_waiter_list->tid == TID_OLDEST);
    CHECK(cs_waiter_list->released == 2);
    CHECK(cs_waiter_list->next == NULL);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST);
    CHECK(MEM32(CS_A + 8) == 1);
    CHECK(MEM32(CS_A + 4) == 0);
    CHECK(signal_count == 1);
    CHECK(broadcast_count == 0);
}
static void test_direct(void)
{
    pthread_cond_t cond_b, cond_c, cond_z;
    cs_waiter older, newer_w, zero;

    /* Uncontended enter and leave never take cs_lock. */
    reset_sync();
    use_solo(TID_OWNER);
    cs_enter(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_OWNER && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(lock_entries == 0 && blocks_begun == 0);
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == 0 && MEM32(CS_A + 8) == 0 && MEM32(CS_A + 4) == 0xFFFFFFFFu);
    CHECK(lock_entries == 0 && signal_count == 0 && broadcast_count == 0);
#ifdef PK_NAN_TRACE
    CHECK(trace_writes == 1);
#else
    CHECK(trace_writes == 0 && host_stores[2] == 1 && host_stores[3] == 0);
#endif

    /* Address zero is a guest section with the same owner word. No null trap. */
    reset_sync();
    use_solo(TID_OWNER);
    cs_enter(0);
    CHECK(MEM32(12) == TID_OWNER && MEM32(8) == 1 && MEM32(4) == 0);
    cs_leave(0);
    CHECK(MEM32(12) == 0 && MEM32(4) == 0xFFFFFFFFu && lock_entries == 0);

    /* Recursive leave keeps the owner. The final leave hands to the oldest id. */
    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_OWNER, 2, 1);
    park(&older, NULL, CS_A, TID_OLDEST, &cond_b);
    park(&newer_w, &older, CS_A, TID_NEWER, &cond_c);
    cs_waiter_list = &newer_w;
    cs_waiters = 2;
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_OWNER && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(older.released == 0 && newer_w.released == 0);
    CHECK(signal_count == 0 && lock_entries == 0);
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(older.released == 2 && newer_w.released == 0);
    CHECK(signal_count == 1 && signaled_ptr[0] == &cond_b);
    CHECK(try_enter(CS_A) == 0);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && lock_entries == 1);
#ifdef PK_NAN_TRACE
    CHECK(trace_writes == 3); /* recursive decrement, free sentinel, handoff zero */
#else
    CHECK(host_stores[2] == 1 && host_stores[3] == 1);
#endif

    /* A waiter on B is not signaled when A is released. */
    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_OWNER, 1, 0);
    own(CS_B, TID_OWNER, 1, 0);
    park(&older, NULL, CS_A, TID_OLDEST, &cond_b);
    park(&newer_w, &older, CS_B, TID_UNRELATED, &cond_c);
    cs_waiter_list = &newer_w;
    cs_waiters = 2;
    cs_leave(CS_A);
    CHECK(older.released == 2 && newer_w.released == 0);
    CHECK(signal_count == 1 && signaled_ptr[0] == &cond_b);
    CHECK(MEM32(CS_B + 12) == TID_OWNER && MEM32(CS_B + 8) == 1);

    /* Waiters on other sections keep the count nonzero, so the lock is taken,
     * but A stays free and nobody is signaled. */
    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_OWNER, 1, 0);
    park(&newer_w, NULL, CS_B, TID_UNRELATED, &cond_c);
    cs_waiter_list = &newer_w;
    cs_waiters = 1;
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == 0 && MEM32(CS_A + 8) == 0 && MEM32(CS_A + 4) == 0xFFFFFFFFu);
    CHECK(newer_w.released == 0 && signal_count == 0 && lock_entries == 1);

    /* Thread id 0 means free, so it is never installed as the owner.
     * A later real waiter on the same section still receives it. */
    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_OWNER, 1, 0);
    park(&zero, NULL, CS_A, 0, &cond_z);
    cs_waiter_list = &zero;
    cs_waiters = 1;
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == 0 && MEM32(CS_A + 4) == 0xFFFFFFFFu);
    CHECK(zero.released == 0 && signal_count == 0 && cs_waiter_list == &zero);

    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_OWNER, 1, 0);
    park(&older, NULL, CS_A, TID_OLDEST, &cond_b);
    park(&zero, &older, CS_A, 0, &cond_z);
    cs_waiter_list = &zero;
    cs_waiters = 2;
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && older.released == 2 && zero.released == 0);
    CHECK(signal_count == 1 && signaled_ptr[0] == &cond_b);

    /* Non-owner and a free section: leave does not rewrite the words or wake. */
    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_NEWER, 3, 2);
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_NEWER && MEM32(CS_A + 8) == 3 && MEM32(CS_A + 4) == 2);
    CHECK(signal_count == 0 && lock_entries == 0);
    own(CS_B, 0, 0, 0xFFFFFFFFu);
    cs_leave(CS_B);
    CHECK(MEM32(CS_B + 12) == 0 && MEM32(CS_B + 4) == 0xFFFFFFFFu && signal_count == 0);

    /* Delete clears owner and recursion only. It does not wake or take cs_lock. */
    reset_sync();
    use_solo(TID_OWNER);
    own(CS_A, TID_OWNER, 2, 1);
    park(&older, NULL, CS_A, TID_OLDEST, &cond_b);
    cs_waiter_list = &older;
    cs_waiters = 1;
    delete_cs(CS_A);
    CHECK(MEM32(CS_A + 12) == 0 && MEM32(CS_A + 8) == 0 && MEM32(CS_A + 4) == 1);
    CHECK(older.released == 0 && cs_waiter_list == &older && cs_waiters == 1);
    CHECK(signal_count == 0 && lock_entries == 0);

    /* Enter's wait returns on released==2 and does not bump recursion to 2. */
    reset_sync();
    use_solo(TID_OWNER);
    cs_enter(CS_A);
    active->tid = TID_OLDEST;
    on_wait = wake_by_owner;
    cs_enter(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(cs_waiter_list == NULL && cs_waiters == 0);
    CHECK(blocks_begun == 1 && blocks_ended == 1);
    CHECK(signal_count == 1 && broadcast_count == 0);
}

static void owner_proc(void)
{
    unsigned sig, locks;
    cs_enter(CS_A);
    cs_enter(CS_B);
    cs_enter(CS_A);
    CHECK(MEM32(CS_A + 8) == 2 && MEM32(CS_A + 4) == 1);
    CHECK(lock_entries == 0);
    yield_machine();
    CHECK(cs_waiters >= 3);
    sig = signal_count;
    locks = lock_entries;
    cs_leave(CS_A);
    CHECK(signal_count == sig && lock_entries == locks);
    CHECK(MEM32(CS_A + 12) == TID_OWNER && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(oldest->signaled == 0 && newer->signaled == 0 && unrelated->signaled == 0);
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(oldest->signaled == 1 && newer->signaled == 0 && unrelated->signaled == 0);
    CHECK(signal_count == sig + 1 && broadcast_count == 0);
    CHECK(try_enter(CS_A) == 0);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST);
    CHECK(oldest->progress == 0 && newer->progress == 0 && unrelated->progress == 0);
    cs_enter(CS_A);
    owner->progress = 1;
    CHECK(oldest->progress == 1 && newer->progress == 1);
    CHECK(unrelated->progress == 0 && thief->progress == 0);
    CHECK(MEM32(CS_A + 12) == TID_OWNER && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    cs_leave(CS_A);
    CHECK(MEM32(CS_A + 12) == 0 && MEM32(CS_A + 4) == 0xFFFFFFFFu);
    b_released = 1;
    cs_leave(CS_B);
    CHECK(MEM32(CS_B + 12) == TID_UNRELATED && MEM32(CS_B + 8) == 1 && MEM32(CS_B + 4) == 0);
}
static void oldest_proc(void)
{
    cs_enter(CS_A);
    oldest->progress = 1;
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    CHECK(owner->progress == 0);
    CHECK(start_n < 8);
    start_q[start_n++] = thief;
    yield_machine();
    CHECK(thief->progress == 0);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST);
    cs_leave(CS_A);
}
static void newer_proc(void)
{
    cs_enter(CS_A);
    newer->progress = 1;
    CHECK(owner->progress == 0 && unrelated->progress == 0);
    CHECK(MEM32(CS_A + 12) == TID_NEWER && MEM32(CS_A + 8) == 1 && MEM32(CS_A + 4) == 0);
    cs_leave(CS_A);
}
static void unrelated_proc(void)
{
    cs_enter(CS_B);
    unrelated->progress = 1;
    CHECK(b_released == 1);
    CHECK(MEM32(CS_B + 12) == TID_UNRELATED && MEM32(CS_B + 8) == 1 && MEM32(CS_B + 4) == 0);
    cs_leave(CS_B);
    CHECK(MEM32(CS_B + 12) == 0 && MEM32(CS_B + 4) == 0xFFFFFFFFu);
}
static void thief_proc(void)
{
    thief->progress = (int)try_enter(CS_A);
    CHECK(thief->progress == 0);
    CHECK(MEM32(CS_A + 12) == TID_OLDEST && MEM32(CS_A + 8) == 1);
}

static VOID CALLBACK trampoline(PVOID param)
{
    actor *self = (actor *)param;
    active = self;
    self->proc();
    finish_switch();
}
static actor *make_actor(const char *name, uint32_t tid, void (*proc)(void))
{
    actor *self = (actor *)calloc(1, sizeof *self);
    CHECK(self != NULL);
    self->name = name;
    self->tid = tid;
    self->proc = proc;
    self->fiber = CreateFiberEx(0, 0, 0, trampoline, self);
    CHECK(self->fiber != NULL);
    actors[nactors++] = self;
    return self;
}
static int all_done(void)
{
    if (nactors == 0) return 0;
    for (int i = 0; i < nactors; i++) if (!actors[i]->done) return 0;
    return 1;
}
static actor *find_at_block(void)
{
    for (int i = 0; i < nactors; i++) {
        actor *self = actors[i];
        if (!self->done && self->at_block && !self->yield_only) return self;
    }
    return NULL;
}
static actor *find_signaled(void)
{
    for (int i = 0; i < nactors; i++) {
        actor *self = actors[i];
        if (!self->done && self->in_wait && self->signaled) return self;
    }
    return NULL;
}
static actor *pick(void)
{
    actor *self;
    if (!lost_signal) {
        self = find_at_block();
        if (self) return self;
    }
    self = find_signaled();
    if (self) return self;
    if (!machine_holder && start_n) {
        self = start_q[0];
        for (int i = 1; i < start_n; i++) start_q[i - 1] = start_q[i];
        --start_n;
        return self;
    }
    if (!machine_holder && mw_n) {
        self = mw_q[0];
        for (int i = 1; i < mw_n; i++) mw_q[i - 1] = mw_q[i];
        --mw_n;
        return self;
    }
    if (!machine_holder) {
        for (int i = 0; i < nactors; i++) {
            self = actors[i];
            if (!self->done && self->at_block && self->yield_only) return self;
        }
    }
    if (lost_signal) return find_at_block();
    return NULL;
}
static void dump_actors(void)
{
    fprintf(stderr, "machine=%s start=%d mw=%d waiters=%u broadcasts=%u signals=%u lost=%d\n",
        machine_holder && machine_holder->name ? machine_holder->name : "-",
        start_n, mw_n, cs_waiters, broadcast_count, signal_count, lost_signal);
    for (int i = 0; i < nactors; i++) {
        actor *self = actors[i];
        fprintf(stderr, "  %s started=%d done=%d at_block=%d in_wait=%d sig=%d yield=%d waits=%u progress=%d\n",
            self->name, self->started, self->done, self->at_block, self->in_wait, self->signaled,
            self->yield_only, self->waits, self->progress);
    }
}
static void schedule(void)
{
    for (int step = 0; step < 80; step++) {
        actor *self;
        if (all_done()) return;
        self = pick();
        if (!self) {
            fprintf(stderr, "scheduler stopped at step %d\n", step);
            dump_actors();
            exit(1);
        }
        if (!self->started) {
            CHECK(machine_holder == NULL);
            machine_holder = self;
            self->started = 1;
        }
        active = self;
        SwitchToFiber(self->fiber);
    }
    fprintf(stderr, "scheduler exceeded its step bound\n");
    dump_actors();
    exit(1);
}
static void destroy_fibers(void)
{
    for (int i = 0; i < nactors; i++) {
        if (actors[i]->fiber) DeleteFiber(actors[i]->fiber);
        free(actors[i]);
        actors[i] = NULL;
    }
    nactors = 0;
    owner = oldest = newer = unrelated = thief = NULL;
}
static void test_scenario(int lost)
{
    unsigned oldest_waits, newer_waits, unrelated_waits, owner_waits;
    reset_sync();
    lost_signal = lost;
    cooperative = 1;
    scheduler_fiber = ConvertThreadToFiberEx(NULL, 0);
    CHECK(scheduler_fiber != NULL);
    owner = make_actor("owner", TID_OWNER, owner_proc);
    oldest = make_actor("oldest", TID_OLDEST, oldest_proc);
    newer = make_actor("newer", TID_NEWER, newer_proc);
    unrelated = make_actor("unrelated", TID_UNRELATED, unrelated_proc);
    thief = make_actor("thief", TID_THIEF, thief_proc);
    thief->progress = -1;
    start_q[start_n++] = oldest;
    start_q[start_n++] = newer;
    start_q[start_n++] = unrelated;
    machine_holder = owner;
    owner->started = 1;
    active = owner;
    SwitchToFiber(owner->fiber);
    schedule();
    CHECK(all_done());
    CHECK(cs_waiter_list == NULL && cs_waiters == 0 && broadcast_count == 0);
    CHECK(blocks_begun == blocks_ended);
    CHECK(owner->progress == 1 && oldest->progress == 1 && newer->progress == 1);
    CHECK(unrelated->progress == 1 && thief->progress == 0);
    for (int i = 0; i < nactors; i++) {
        CHECK(!actors[i]->in_wait && !actors[i]->at_block);
        CHECK(actors[i]->waits <= 1);
    }
    oldest_waits = oldest->waits;
    newer_waits = newer->waits;
    unrelated_waits = unrelated->waits;
    owner_waits = owner->waits;
    if (!lost) {
        CHECK(oldest_waits == 1 && newer_waits == 1 && unrelated_waits == 1 && owner_waits == 1);
    } else {
        CHECK(oldest_waits == 0 && newer_waits == 0 && unrelated_waits == 0 && owner_waits == 1);
    }
    destroy_fibers();
    CHECK(ConvertFiberToThread());
    cooperative = 0;
}

static void *broadcast_sink;
int main(void)
{
    /* Keep the broadcast stub live. Production must not call it; if a leave
     * does, the stub exits. An unused static would hide that link. */
    broadcast_sink = (void *)pthread_cond_broadcast;
    (void)broadcast_sink;
    test_direct();
    test_scenario(0);
    test_scenario(1);
    printf("PASS critical-section handoff\n");
    return 0;
}
"""


class CriticalSectionHandoffTest(unittest.TestCase):
    def test_extracted_handoff(self):
        source = (ROOT / "android/host/threads.c").read_text(encoding="utf-8")
        source = source.replace("\r\n", "\n").replace("\r", "\n")
        state = snippet(source, "static pthread_mutex_t cs_lock", "static uint32_t cs_effective_spin")
        enter = function(source, "static void cs_enter(uint32_t cs)")
        leave = function(source, "static void cs_leave(uint32_t cs)")
        trial = function(source, "WINAPI_EXPORT(K32, TryEnterCriticalSection, 1)")
        delete = function(source, "WINAPI_EXPORT(K32, DeleteCriticalSection, 1)")
        body = state + enter + leave + trial
        self.assertIn("self.released == 2", enter)
        self.assertIn("pthread_cond_signal(oldest->cond)", leave)
        self.assertNotIn("pthread_cond_broadcast", body)
        self.assertNotIn("cs_generation", body)
        self.assertNotIn("legacy_wake", body)
        self.assertIn("PK_WTRACE_HOST_WRITE(cs + 4, 4, MEM32(_wt_addr) = 0xFFFFFFFFu)", leave)
        self.assertIn("PK_WTRACE_HOST_WRITE(cs + 4, 4, MEM32(_wt_addr) = 0)", leave)
        self.assertIn("MEM32(_wt_addr) -= 1", leave)
        self.assertIn("PK_HOST_STORE(3, cs + 4)", leave)
        program = (HARNESS
                   .replace("@CS_STATE@", state)
                   .replace("@CS_ENTER@", enter)
                   .replace("@CS_LEAVE@", leave)
                   .replace("@CS_TRY@", trial)
                   .replace("@CS_DELETE@", delete))
        env, linker = host_environment()
        OUT.mkdir(parents=True, exist_ok=True)
        for trace in (False, True):
            name = "cs_handoff_trace" if trace else "cs_handoff"
            probe, obj, binary = OUT / f"{name}.c", OUT / f"{name}.obj", OUT / f"{name}.exe"
            probe.write_text(program, encoding="utf-8", newline="\n")
            compile_cmd = [str(CLANG_CL), "/nologo", "/O2", "/W4", "/WX", "/std:c11",
                           "/clang:--target=x86_64-pc-windows-msvc", "/c", str(probe), "/Fo" + str(obj)]
            if trace:
                compile_cmd.append("/DPK_NAN_TRACE")
            for command in (
                compile_cmd,
                [str(linker), "/nologo", str(obj), "/OUT:" + str(binary)],
                [str(binary)],
            ):
                result = subprocess.run(command, env=env, capture_output=True, text=True,
                                        encoding="utf-8", errors="replace", timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + "\n" + result.stderr)
            self.assertIn("PASS critical-section handoff", result.stdout)


if __name__ == "__main__":
    unittest.main()
