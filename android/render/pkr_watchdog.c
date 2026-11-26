/* A diagnostic for hangs of the render thread: when the device slots make no
 * progress for PK_WATCHDOG seconds (debug.pk.watchdog, 0 = off), the thread
 * that last called a slot gets SIGUSR2 and logs its own native backtrace and
 * the lifted function it is in. */
#define _GNU_SOURCE
#include "pkr_internal.h"
#include "../host/host.h"
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <unwind.h>

static volatile uint64_t progress;
static volatile pid_t render_tid;
static pthread_t watchdog;
static int started;

void pkr_watchdog_tick(void)
{
    ++progress;
    if (!render_tid) render_tid = gettid();
}

typedef struct { int n; } trace_ctx;
static _Unwind_Reason_Code frame(struct _Unwind_Context *uc, void *arg)
{
    trace_ctx *c = (trace_ctx *)arg;
    uintptr_t pc = _Unwind_GetIP(uc);
    if (!pc || c->n >= 48) return _URC_END_OF_STACK;
    Dl_info info;
    if (dladdr((void *)pc, &info) && info.dli_fname) {
        const char *lib = strrchr(info.dli_fname, '/');
        void_log("[pkr] hang #%02d %s+0x%lx (%s)", c->n, lib ? lib + 1 : info.dli_fname,
            (unsigned long)(pc - (uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "?");
    } else void_log("[pkr] hang #%02d %p", c->n, (void *)pc);
    ++c->n;
    return _URC_NO_REASON;
}

static void on_signal(int sig)
{
    (void)sig;
    void_log("[pkr] hang: render thread %d in lifted %08X, guest esp %08X", (int)gettid(), g_cur_func, g_esp);
    trace_ctx c = {0};
    _Unwind_Backtrace(frame, &c);
}

static void *watch(void *unused)
{
    (void)unused;
    uint64_t last = progress;
    int idle = 0, limit = 0;
    for (;;) {
        sleep(1);
        char v[92] = "";
        __system_property_get("debug.pk.watchdog", v);
        limit = v[0] ? atoi(v) : pkr_env_int("PK_WATCHDOG", 0, 0, 3600);
        if (limit <= 0) { idle = 0; last = progress; continue; }
        if (progress != last) { last = progress; idle = 0; continue; }
        if (++idle == limit && render_tid) {
            void_log("[pkr] watchdog: no renderer call for %d s, sampling thread %d", limit, (int)render_tid);
            syscall(__NR_tgkill, getpid(), render_tid, SIGUSR2);
        }
    }
    return NULL;
}

void pkr_watchdog_start(void)
{
    if (started) return;
    started = 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR2, &sa, NULL);
    pthread_create(&watchdog, NULL, watch, NULL);
}
