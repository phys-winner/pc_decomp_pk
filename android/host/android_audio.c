#include "host.h"
#include "port_policy.h"
#include <aaudio/AAudio.h>
#include <dlfcn.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void audio_close(void);

static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t audio_cond = PTHREAD_COND_INITIALIZER;
static AAudioStream *audio_stream;
static int audio_paused;
static unsigned audio_behind;
enum { AUDIO_TAIL = 1024 };
static int16_t audio_tail[AUDIO_TAIL * 2];
static uint32_t audio_tail_frames;
static int audio_failures;
static uint64_t audio_retry_ns;
static uint32_t audio_log_lines;
static uint64_t audio_log_window_ms;

static uint64_t audio_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void audio_note_failure(aaudio_result_t code, const char *what)
{
    if (pk_audio_log_ok(&audio_log_lines, &audio_log_window_ms, audio_now_ns() / 1000000ull))
        void_log("[audio] %s: %s", what, AAudio_convertResultToText(code));
    if (audio_failures < 30) ++audio_failures;
    audio_retry_ns = audio_now_ns() + (uint64_t)pk_audio_retry_ms(audio_failures) * 1000000ull;
}

/* Frames accepted before the stream died. The caller keeps the rest. */
static uint32_t audio_write_some(const int16_t *frames, uint32_t count)
{
    uint32_t done = 0;
    while (count) {
        aaudio_result_t written = AAudioStream_write(audio_stream, frames, count, 100000000LL);
        if (written <= 0) {
            audio_note_failure(written, "write");
            audio_close();
            return done;
        }
        frames += (uint32_t)written * 2;
        count -= (uint32_t)written;
        done += (uint32_t)written;
    }
    return done;
}

static void audio_keep_tail(const int16_t *frames, uint32_t count)
{
    if (!count) { audio_tail_frames = 0; return; }
    if (count > AUDIO_TAIL) {
        frames += (count - AUDIO_TAIL) * 2;
        count = AUDIO_TAIL;
    }
    memcpy(audio_tail, frames, (size_t)count * 4);
    audio_tail_frames = count;
}

/* Newest frames win when a dead route is still holding a tail. */
static void audio_append_tail(const int16_t *frames, uint32_t count)
{
    if (!count) return;
    if (!audio_tail_frames || count >= AUDIO_TAIL) {
        audio_keep_tail(frames, count);
        return;
    }
    uint32_t have = audio_tail_frames;
    if (have + count > AUDIO_TAIL) {
        uint32_t drop = have + count - AUDIO_TAIL;
        memmove(audio_tail, audio_tail + drop * 2, (size_t)(have - drop) * 4);
        have -= drop;
    }
    memcpy(audio_tail + have * 2, frames, (size_t)count * 4);
    audio_tail_frames = have + count;
}

static void audio_close(void)
{
    if (!audio_stream) return;
    AAudioStream_close(audio_stream);
    audio_stream = NULL;
    audio_behind = 0;
    void_log("[audio] AAudio stream closed");
}

static void audio_open(void)
{
    AAudioStreamBuilder *builder = NULL;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result == AAUDIO_OK) {
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
        /* A server-mixed stream tolerates game-thread stalls and route changes
         * better than the shared low-latency MMAP path on the measured devices. */
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_NONE);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setChannelCount(builder, 2);
        AAudioStreamBuilder_setSampleRate(builder, 48000);
        AAudioStreamBuilder_setBufferCapacityInFrames(builder, 4800);
        /* API 28. The .so is built for API 26, so the declarations are not linked. */
        typedef void (*aaudio_set_i32_fn)(AAudioStreamBuilder *, int32_t);
        aaudio_set_i32_fn set_usage = (aaudio_set_i32_fn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setUsage");
        aaudio_set_i32_fn set_content = (aaudio_set_i32_fn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setContentType");
        if (set_usage) set_usage(builder, 14);     /* AAUDIO_USAGE_GAME */
        if (set_content) set_content(builder, 2);  /* AAUDIO_CONTENT_TYPE_MUSIC */
        void_log("[audio] stream usage %s, content %s", set_usage ? "game" : "default",
            set_content ? "music" : "default");
        result = AAudioStreamBuilder_openStream(builder, &audio_stream);
        AAudioStreamBuilder_delete(builder);
    }
    if (result != AAUDIO_OK) {
        void_log("[audio] AAudio open failed: %s", AAudio_convertResultToText(result));
        audio_stream = NULL;
        return;
    }
    int32_t capacity = AAudioStream_getBufferCapacityInFrames(audio_stream);
    if (capacity > 0) AAudioStream_setBufferSizeInFrames(audio_stream, capacity < 2880 ? capacity : 2880);
    result = AAudioStream_requestStart(audio_stream);
    if (result != AAUDIO_OK) {
        void_log("[audio] AAudio start failed: %s", AAudio_convertResultToText(result));
        AAudioStream_close(audio_stream);
        audio_stream = NULL;
        return;
    }
    void_log("[audio] AAudio 48000 Hz stereo PCM16 started: buffer=%d capacity=%d burst=%d",
        AAudioStream_getBufferSizeInFrames(audio_stream), capacity, AAudioStream_getFramesPerBurst(audio_stream));
}

void void_audio_lifecycle_changed(void)
{
    pthread_mutex_lock(&audio_lock);
    if ((void_audio_pause_state() & 1u) && audio_stream && !audio_paused) {
        AAudioStream_requestPause(audio_stream);
        audio_paused = 1;
    }
    pthread_cond_broadcast(&audio_cond);
    pthread_mutex_unlock(&audio_lock);
}

int void_audio_output(const int16_t *frames, uint32_t count)
{
    pthread_mutex_lock(&audio_lock);
    while (void_audio_pause_state() & 1u) {
        if (audio_stream && !audio_paused) {
            AAudioStream_requestPause(audio_stream);
            audio_paused = 1;
        }
        pthread_cond_wait(&audio_cond, &audio_lock);
    }
    if (audio_paused) {
        audio_close();
        audio_paused = 0;
        audio_open();
    }
    if (!audio_stream) {
        if (audio_now_ns() < audio_retry_ns) {
            audio_append_tail(frames, count);
            pthread_mutex_unlock(&audio_lock);
            return 0;
        }
        int failed = audio_failures;
        audio_open();
        if (!audio_stream) {
            audio_note_failure(AAUDIO_ERROR_DISCONNECTED, "reopen");
            audio_append_tail(frames, count);
            pthread_mutex_unlock(&audio_lock);
            return 0;
        }
        if (failed) void_log("[audio] route reopened after %d failed opens", failed);
        audio_failures = 0;
        audio_retry_ns = 0;
    }
    if (audio_tail_frames) {
        uint32_t done = audio_write_some(audio_tail, audio_tail_frames);
        if (done < audio_tail_frames) {
            memmove(audio_tail, audio_tail + done * 2, (size_t)(audio_tail_frames - done) * 4);
            audio_tail_frames -= done;
            audio_append_tail(frames, count);
            pthread_mutex_unlock(&audio_lock);
            return 0;
        }
        audio_tail_frames = 0;
        if (!audio_stream) {
            audio_keep_tail(frames, count);
            pthread_mutex_unlock(&audio_lock);
            return 0;
        }
    }
    static int pcm_logged;
    if (!pcm_logged && count) {
        int peak = 0;
        for (uint32_t i = 0; i < count * 2; ++i) {
            int sample = frames[i] < 0 ? -(int)frames[i] : (int)frames[i];
            if (sample > peak) peak = sample;
        }
        if (peak) {
            pcm_logged = 1;
            void_log("[audio] first non-silent PCM block: %u frames, peak=%d", count, peak);
        }
    }
    if (!audio_stream) {
        audio_keep_tail(frames, count);
        pthread_mutex_unlock(&audio_lock);
        return 0;
    }
    {
        uint32_t done = audio_write_some(frames, count);
        if (done < count) {
            audio_keep_tail(frames + done * 2, count - done);
            pthread_mutex_unlock(&audio_lock);
            return 0;
        }
    }
    int64_t queued = AAudioStream_getFramesWritten(audio_stream) - AAudioStream_getFramesRead(audio_stream);
    /* A shared MMAP reader can overtake its writer without returning a write error. */
    audio_behind = queued < -AAudioStream_getFramesPerBurst(audio_stream) ? audio_behind + 1 : 0;
    if (audio_behind >= 3) {
        void_log("[audio] AAudio reader overtook writer: queued=%lld; reopening", (long long)queued);
        audio_close();
        pthread_mutex_unlock(&audio_lock);
        return 0;
    }
    static unsigned blocks;
    if (++blocks == 500) {
        int64_t position = 0, timestamp = 0;
        int rate = AAudioStream_getSampleRate(audio_stream);
        aaudio_result_t rc = AAudioStream_getTimestamp(audio_stream, CLOCK_MONOTONIC, &position, &timestamp);
        double latency_ms = -1;
        if (rc == AAUDIO_OK && rate > 0) {
            latency_ms = (double)(AAudioStream_getFramesWritten(audio_stream) - position) * 1000.0 / rate
                - (double)((int64_t)audio_now_ns() - timestamp) / 1e6;
        }
        void_log("[audio] output 5s: xruns=%d queued=%lld latency_ms=%.2f timestamp_rc=%d rate=%d",
            AAudioStream_getXRunCount(audio_stream), (long long)queued, latency_ms, (int)rc, rate);
        blocks = 0;
    }
    pthread_mutex_unlock(&audio_lock);
    return 1;
}
