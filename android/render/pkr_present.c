/* Frame pacing, statistics and the first-frame signal shared by both backends.
 * The limiter keeps the former Direct3D 9 layer's behaviour: the limit
 * comes from CRASHDAY_FPS_LIMIT, which android_main.c updates whenever the
 * player changes the cap; FIFO paces when the limit is at or below the panel.
 * A limit of 1000 (PK_FPS_UNLIMITED) is no limit: nothing waits. */
#include "pkr_internal.h"
#include "../host/host.h"
#include "../launcher/native/frame_times.h"
#include "../launcher/native/replacements/renderer_failure.h"
#include <errno.h>
#include <jni.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

extern uint32_t void_android_refresh_rate(int index) __attribute__((weak));
extern void void_android_frame_presented(void);
extern void pk_note_scene(double draws, double fps);
/* port_launcher.c: GameActivity.onRendererFailed opens the launcher and ends the process. */
extern void void_android_renderer_failed(const char *reason, int device_lost, int recorded) __attribute__((weak));

static float limit_cache = 60.0f;
static uint32_t limit_checked;
static uint64_t deadline_ns, period_ns;
static PortFrameTimes frame_times = PORT_FRAME_TIMES_INIT;

extern void void_crash_marker_present(void);   /* host/core.c: the launcher's crash journal */
extern void void_watchdog_beat(void);          /* host/core.c: hang watchdog (debug.pk.watchdog) */

/* ------------------------------------------------------- renderer failure */
static char fail_reason[PORT_RENDERER_FAILURE_REASON_MAX];
static int presented_frames;
static int qa_failure;                 /* debug.pk.renderer_fail: 0 off, 1 start, 2 device lost at the first frame */
static char qa_value[PROP_VALUE_MAX];

void pkr_fail_note(const char *format, ...)
{
    if (fail_reason[0]) return;        /* the first cause: later notes follow from it */
    va_list args;
    va_start(args, format);
    vsnprintf(fail_reason, sizeof fail_reason, format, args);
    va_end(args);
}

const char *pkr_fail_reason(void) { return fail_reason; }

void pkr_renderer_failed(const char *reason, int device_lost)
{
    static int reporting;
    if (__atomic_exchange_n(&reporting, 1, __ATOMIC_ACQ_REL)) for (;;) pause();   /* another thread reports and ends the process */
    PKR_LOG("renderer failure (%s): %s", device_lost ? "GPU device lost" : "did not start", reason);
    void_log_flush();
    /* The launcher's record, with the time since the first frame this side presented (the activity learns of
       that frame a status poll later); then GameActivity opens the launcher, which offers its next renderer,
       and ends the process (Launch.rendererFailed writes the record itself only when this one failed). */
    int recorded = port_renderer_failed(reason, device_lost) == 0;
    if (void_android_renderer_failed) void_android_renderer_failed(reason, device_lost, recorded);
    _exit(1);
}

void pkr_renderer_lost(const char *reason) { pkr_renderer_failed(reason, 1); }

int pkr_renderer_has_presented(void) { return __atomic_load_n(&presented_frames, __ATOMIC_RELAXED) != 0; }

/* debug.pk.renderer_fail=<renderer>[:lost] (QA; unset by default): the launcher's renderer of that id (gles, vulkan,
   vulkan-turnip, vulkan-panvk, the older turnip/panvk; "all" any) reports a start failure when its device is made,
   with ":lost" a GPU device loss at its first presented frame, through the same path as a real failure. The id is
   the launcher's choice (PORT_RENDERER), not a debug.pk.renderer override. */
void pkr_renderer_qa_start(void)
{
    port_renderer_failure_init();      /* the record's path and PORT_RENDERER, read on this normal thread */
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("debug.pk.renderer_fail", v);
    if (!v[0]) return;
    snprintf(qa_value, sizeof qa_value, "%s", v);
    char *colon = strchr(v, ':');
    int lost = colon && !strcmp(colon + 1, "lost");
    if (colon) *colon = 0;
    const char *mode = getenv("PORT_RENDERER");
    if (!mode) mode = "";
    if (!strcmp(mode, "turnip")) mode = "vulkan-turnip";
    if (!strcmp(mode, "panvk")) mode = "vulkan-panvk";
    if (!strcmp(v, "turnip")) snprintf(v, sizeof v, "vulkan-turnip");
    if (!strcmp(v, "panvk")) snprintf(v, sizeof v, "vulkan-panvk");
    if (strcmp(v, "all") && strcmp(v, mode)) {
        PKR_LOG("QA switch debug.pk.renderer_fail=%s: not this renderer (%s)", qa_value, mode[0] ? mode : "none");
        return;
    }
    if (!lost) {
        char reason[160];
        snprintf(reason, sizeof reason, "QA switch debug.pk.renderer_fail=%s: start failure simulated", qa_value);
        pkr_renderer_failed(reason, 0);
    }
    qa_failure = 2;
    PKR_LOG("QA switch debug.pk.renderer_fail=%s: %s will report a GPU device loss at its first frame", qa_value, mode);
}

void pkr_record_present(void)
{
    port_frame_presented(&frame_times, pkr_now_ns());
    void_crash_marker_present();
    void_watchdog_beat();
    if (!__atomic_fetch_add(&presented_frames, 1, __ATOMIC_RELAXED)) {
        port_renderer_presented();
        if (qa_failure == 2) {
            char reason[160];
            snprintf(reason, sizeof reason, "QA switch debug.pk.renderer_fail=%s: GPU device loss simulated at the first frame", qa_value);
            pkr_renderer_lost(reason);
        }
    }
}

JNIEXPORT jlong JNICALL Java_org_painkiller_port_GameActivity_nativeFrameTimes(JNIEnv *env, jclass type, jintArray out)
{
    (void)type;
    jint intervals[PORT_FRAME_TIMES];
    jsize length = (*env)->GetArrayLength(env, out);
    if (length > PORT_FRAME_TIMES) length = PORT_FRAME_TIMES;
    uint64_t count = port_frame_times(&frame_times, intervals, length);
    (*env)->SetIntArrayRegion(env, out, 0, length, intervals);
    return (jlong)count;
}

uint32_t pkr_display_refresh(void) { return void_android_refresh_rate ? void_android_refresh_rate(-1) : 0; }

float pkr_pace_limit(void)
{
    if (limit_checked++ % 30 == 0) {
        const char *text = getenv("CRASHDAY_FPS_LIMIT");
        float v = text && *text ? strtof(text, NULL) : 60.0f;
        if (!(v >= 0.0f) || v > 1000.0f) v = 60.0f;
        if (v != limit_cache) { limit_cache = v; deadline_ns = 0; }
    }
    return limit_cache;
}

void pkr_pace_set_limit(float fps)
{
    if (!(fps >= 0.0f) || fps > 1000.0f) return;
    limit_cache = fps;
    limit_checked = 1;
    deadline_ns = 0;
}

static int paces_display(float fps, uint32_t refresh) { return fps > 0.0f && refresh > 0 && fps <= (float)refresh + 0.5f; }

int pkr_pace_unlimited(void) { return pkr_pace_limit() >= 999.5f; }

int pkr_pace_swap_interval(void) { return paces_display(pkr_pace_limit(), pkr_display_refresh()) ? 1 : 0; }

unsigned pkr_presentation_cadence(void)
{
    float fps = pkr_pace_limit();
    uint32_t refresh = pkr_display_refresh();
    if (!(fps > 0.0f) || !refresh) return 0;
    double ratio = (double)refresh / (double)fps;
    unsigned k = (unsigned)lround(ratio);
    return k >= 2 && k <= 8 && fabs(ratio - k) < 0.005 * k ? k : 0;
}

void pkr_pace_frame(void)
{
    float fps = pkr_pace_limit();
    if (fps <= 0.0f || fps >= 999.5f) { deadline_ns = 0; return; }
    uint32_t refresh = pkr_display_refresh();
    double seconds = 1.0 / (double)fps;
    if (paces_display(fps, refresh) && fps >= (float)refresh - 0.5f) seconds *= 1.001;
    uint64_t period = (uint64_t)(1e9 * seconds), now = pkr_now_ns();
    if (period != period_ns || !deadline_ns || now >= deadline_ns + period) { deadline_ns = now; period_ns = period; }
    if (now < deadline_ns) {
        struct timespec t = { (time_t)(deadline_ns / 1000000000ull), (long)(deadline_ns % 1000000000ull) };
        void_blocking_begin();
        int error;
        do { error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL); } while (error == EINTR);
        void_blocking_end();
        now = pkr_now_ns();
    }
    deadline_ns = now >= deadline_ns + period ? now + period : deadline_ns + period;
}

void pkr_fit(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    float scale = fminf((float)dw / (float)(sw ? sw : 1), (float)dh / (float)(sh ? sh : 1));
    *w = (int32_t)((float)sw * scale);
    *h = (int32_t)((float)sh * scale);
    *x = ((int32_t)dw - *w) / 2;
    *y = ((int32_t)dh - *h) / 2;
}

/* Every present: the launcher's first-frame signal, perf frame marks and,
 * every 600 frames or 5 s, the statistics line the measurement tools read. */
void pkr_frame_presented(pkr_device *d, const char *backend, double present_ms)
{
    static uint64_t start_ns, cpu_start_ns, draws_start;
    static uint32_t frame_start;
    static double present_acc;
    present_acc += present_ms;
    void_android_frame_presented();
    void_perf_frame_end(d->frame);
    uint64_t now = pkr_now_ns();
    pkr_bench_frame(d, now);
    struct timespec cpu;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu);
    uint64_t cpu_ns = (uint64_t)cpu.tv_sec * 1000000000ull + (uint64_t)cpu.tv_nsec;
    uint32_t frames = d->frame - frame_start;
    if (!start_ns) { start_ns = now; cpu_start_ns = cpu_ns; frame_start = d->frame; draws_start = d->total_draws; present_acc = 0; return; }
    if (frames >= 600 || (frames && now - start_ns >= 5000000000ull)) {
        double dt = (double)(now - start_ns) / 1e9;
        double fps = frames / dt;
        double draws = (double)(d->total_draws - draws_start) / frames;
        void_log("[gl] frame %u: %.1f fps; per frame %.1f ms wall, %.1f ms cpu, %.0f draws, %.1f ms present (%s native)",
            d->frame, fps, 1000.0 * dt / frames, (double)(cpu_ns - cpu_start_ns) / 1e6 / frames, draws,
            present_acc / frames, backend);
        pk_note_scene(draws, fps);
        extern void void_mem_summary(char *out, size_t cap);
        char mem[256];
        void_mem_summary(mem, sizeof mem);
        void_log("[mem] frame %u: %s", d->frame, mem);
        start_ns = now; cpu_start_ns = cpu_ns; frame_start = d->frame; draws_start = d->total_draws; present_acc = 0;
    }
}
