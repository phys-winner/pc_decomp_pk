/* Native MP3 decoding for Miles: the "ASI stream" interface of mssmp3.asi
 * (MSS MPEG Layer 3 Audio Decoder) over minimp3 (reference/minimp3, CC0).
 *
 * mss32 reaches the provider only through the function pointers mssmp3's
 * RIB_Main registers, so the six stream entries are wrapped in the generated
 * mssmp3 code (tools/lift_painkiller.py) and answered here; RIB_Main, ASI_error
 * and the rest stay lifted. Semantics follow the lifted provider:
 *
 *   open(user, fetch, total)  checks the first frame, then starts again at 0;
 *                             fails with mssmp3's own error text
 *   process(s, dst, bytes)    16-bit PCM; at the end the rest is zeroed and
 *                             the bytes produced are returned
 *   attribute(s, token)       tokens 4..19 as registered by RIB_Main
 *   seek(s, offset)           -1 / -2: continue with the following input,
 *                             otherwise read again from that input offset
 *   set_preference, close
 *
 * fetch is the stream's stdcall(user, dest, bytes, offset) reader (offset -1:
 * sequential). "Position" is the input offset after the last decoded frame.
 *
 * debug.pk.native: "-mp3" keeps the lifted decoder; "check" keeps it audible and
 * decodes the same input natively beside it (its reads are mirrored), comparing
 * the PCM per stream (signal-to-noise ratio and the largest difference). */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "../../build/dependencies/minimp3/minimp3.h"

#include "host.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int pk_native_enabled(int group);
int pk_native_checking(void);
enum { GROUP_MP3 = 8 };

#define MSSMP3_ERROR_TEXT 0x26F29D50u            /* the lifted ASI_error returns this buffer */
#define FETCH_CHUNK 4096

typedef struct asi_stream {
    uint32_t handle, user, fetch, total;
    uint32_t pref[3];                            /* tokens 17..19, -1 until set */
    uint32_t scratch;                            /* guest buffer the reader fills */
    mp3dec_t dec;
    mp3dec_frame_info_t info;
    int have_info, eof;
    int32_t next_fetch;                          /* -1: sequential */
    uint32_t in_offset;                          /* input offset of in[0] */
    int in_len, in_pos;
    uint8_t in[16384];
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int pcm_bytes, pcm_pos;
    uint32_t position;
    /* check mode: the shadow of a lifted stream */
    uint32_t lifted, real_fetch;
    double signal, noise;
    int max_diff;
    uint64_t compared, unaligned, next_report;
    struct asi_stream *next;
} asi_stream;

static asi_stream *streams;

static asi_stream *find_handle(uint32_t handle)
{
    for (asi_stream *s = streams; s; s = s->next)
        if (s->handle == handle) return s;
    return NULL;
}

static void reset_decoder(asi_stream *s)
{
    mp3dec_init(&s->dec);
    s->pcm_bytes = s->pcm_pos = 0;
}

static void restart_at(asi_stream *s, int32_t offset)
{
    reset_decoder(s);
    s->in_len = s->in_pos = 0;
    s->in_offset = (uint32_t)offset;
    s->next_fetch = offset;
    s->position = (uint32_t)offset;
    s->eof = 0;
}

static void compact(asi_stream *s)
{
    if (!s->in_pos) return;
    memmove(s->in, s->in + s->in_pos, (size_t)(s->in_len - s->in_pos));
    s->in_len -= s->in_pos;
    s->in_offset += (uint32_t)s->in_pos;
    s->in_pos = 0;
}

/* One read through the stream's reader; 0 at the end of the input. */
static int fetch_more(asi_stream *s)
{
    if (s->eof || s->lifted) return 0;           /* a shadow gets its input mirrored */
    compact(s);
    int want = (int)sizeof s->in - s->in_len;
    if (want > FETCH_CHUNK) want = FETCH_CHUNK;
    if (want <= 0) return 0;
    uint32_t args[4] = { s->user, s->scratch, (uint32_t)want, (uint32_t)s->next_fetch };
    int32_t got = (int32_t)void_call_guest(s->fetch, 4, args, 1);
    s->next_fetch = -1;
    if (got < 1) { s->eof = 1; return 0; }
    if (got > want) got = want;
    memcpy(s->in + s->in_len, GPTR(s->scratch), (size_t)got);
    s->in_len += got;
    return 1;
}

static int frame_samples(const mp3dec_frame_info_t *info)
{
    if (info->layer == 1) return 384;
    if (info->layer == 3 && info->hz < 32000) return 576;
    return 1152;
}

/* The next frame into pcm[]; 0 when the input has no more frames. A frame
 * minimp3 cannot decode yet (its bit reservoir lies before the start) gives
 * silence of the frame's length, as a decoder that starts there does. */
static int decode_frame(asi_stream *s)
{
    for (;;) {
        int avail = s->in_len - s->in_pos;
        if (avail < 2 * 1441 + 4 && fetch_more(s)) continue;
        if (avail <= 0) return 0;
        if (s->lifted && avail < 2 * 1441 + 4) {
            /* A shadow decodes only frames the lifted decoder has read whole. */
            const uint8_t *h = s->in + s->in_pos;
            if (avail < 4 || !hdr_valid(h)) return 0;
            int bytes = hdr_frame_bytes(h, 0) + hdr_padding(h);
            if (bytes <= 0 || bytes > avail) return 0;
        }
        /* Zeroed: when minimp3 only skips bytes before a frame (a tag, junk, a resync) it sets
         * frame_bytes alone and leaves layer and channels as they were. Stack garbage there
         * passed the layer check below and sized the silence memset past pcm[] (a SIGSEGV in
         * decode_frame, seen on the BOOX Galileo 3 on 2026-11-20). */
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof info);
        int samples = mp3dec_decode_frame(&s->dec, s->in + s->in_pos, avail, s->pcm, &info);
        if (!info.frame_bytes) {
            if (fetch_more(s)) continue;
            if (!s->lifted) s->in_pos = s->in_len;
            return 0;
        }
        s->in_pos += info.frame_bytes;
        s->position = s->in_offset + (uint32_t)s->in_pos;
        if (!info.layer || info.channels < 1 || info.channels > 2) {
            static unsigned logged;
            if (logged < 8) { ++logged; void_log("[mp3] %d bytes without a frame at %u (a tag or junk): skipped",
                info.frame_bytes, (unsigned)(s->position - (uint32_t)info.frame_bytes)); }
            continue;
        }
        s->info = info;
        s->have_info = 1;
        if (!samples) {
            samples = frame_samples(&info);
            memset(s->pcm, 0, (size_t)samples * (size_t)info.channels * 2);
        }
        s->pcm_bytes = samples * info.channels * 2;
        s->pcm_pos = 0;
        return 1;
    }
}

static int32_t produce(asi_stream *s, uint8_t *dst, int32_t want)
{
    int32_t done = 0;
    while (done < want) {
        if (s->pcm_pos < s->pcm_bytes) {
            int32_t n = s->pcm_bytes - s->pcm_pos;
            if (n > want - done) n = want - done;
            memcpy(dst + done, (uint8_t *)s->pcm + s->pcm_pos, (size_t)n);
            s->pcm_pos += n;
            done += n;
        } else if (!decode_frame(s)) {
            break;
        }
    }
    return done;
}

static void set_error(const char *text)
{
    strcpy((char *)GPTR(MSSMP3_ERROR_TEXT), text);
}

static asi_stream *new_stream(uint32_t user, uint32_t fetch, uint32_t total)
{
    asi_stream *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->user = user;
    s->fetch = fetch;
    s->total = total;
    s->pref[0] = s->pref[1] = s->pref[2] = 0xFFFFFFFFu;
    s->next_fetch = -1;
    reset_decoder(s);
    s->next = streams;
    streams = s;
    return s;
}

static void free_stream(asi_stream *s)
{
    for (asi_stream **p = &streams; *p; p = &(*p)->next)
        if (*p == s) { *p = s->next; break; }
    if (s->scratch) void_gfree(s->scratch);
    if (s->handle) void_gfree(s->handle);
    free(s);
}

static int32_t attribute(asi_stream *s, uint32_t token)
{
    int hz = s->info.hz, ch = s->info.channels, bitrate = s->info.bitrate_kbps * 1000;
    switch (token) {
    case 4: return bitrate;
    case 5: case 9: return hz;
    case 6: {
        int ratio = bitrate ? 16 * ch * hz / bitrate : 0;
        return 16 / (ratio >= 1 ? ratio : 1);
    }
    case 7: case 11: return ch;
    case 8: return 16 * ch * hz;
    case 10: return 16;
    case 12: return (int32_t)s->position;
    case 13: {
        float percent = s->position && s->total ? (float)((double)s->position * 100.0 / (double)s->total) : 0.0f;
        int32_t bits;
        if (!s->position || !s->total) return 0;
        memcpy(&bits, &percent, 4);
        return bits;
    }
    case 14: return 4096;
    case 15: return hz >= 32000 ? 1 : 2;
    case 16: return s->info.layer;
    case 17: case 18: case 19: return (int32_t)s->pref[token - 17];
    default: return -1;
    }
}

/* ------------------------------------------------------------- check mode */
static uint32_t mirror_va;

static void shadow_report(asi_stream *s, const char *when)
{
    if (!s->compared) return;
    double snr = s->noise > 0 ? 10.0 * log10(s->signal / s->noise) : 999.0;
    void_log("[native] MP3 %s: %llu samples compared (%llu not aligned), SNR %.1f dB, largest difference %d", when,
        (unsigned long long)s->compared, (unsigned long long)s->unaligned, snr, s->max_diff);
}

/* The lifted stream's reader, swapped for this one: the real reader runs and
 * the bytes it returned are appended to the shadow's input. */
static void mirror_fetch(void)
{
    uint32_t user = MEM32(g_esp + 4), dest = MEM32(g_esp + 8), want = MEM32(g_esp + 12), offset = MEM32(g_esp + 16);
    asi_stream *s = NULL;
    for (asi_stream *p = streams; p; p = p->next)
        if (p->lifted && p->user == user) { s = p; break; }
    if (!s) { void_lift_trap(mirror_va, "MP3 check: reader of an unknown stream"); return; }
    uint32_t args[4] = { user, dest, want, offset };
    int32_t got = (int32_t)void_call_guest(s->real_fetch, 4, args, 1);
    if ((int32_t)offset != -1) {
        reset_decoder(s);
        s->in_len = s->in_pos = 0;
        s->in_offset = offset;
    }
    if (got > 0) {
        compact(s);
        if (s->in_len + got > (int)sizeof s->in) {
            /* The shadow fell behind (no PCM asked for): keep the newest bytes. */
            int drop = s->in_len + got - (int)sizeof s->in;
            if (drop > s->in_len) drop = s->in_len;
            memmove(s->in, s->in + drop, (size_t)(s->in_len - drop));
            s->in_len -= drop;
            s->in_offset += (uint32_t)drop;
            reset_decoder(s);
        }
        int n = got < (int)sizeof s->in ? got : (int)sizeof s->in;
        memcpy(s->in + s->in_len, GPTR(dest + (uint32_t)(got - n)), (size_t)n);
        s->in_len += n;
    }
    g_eax = (uint32_t)got;
    g_esp += 20;                                     /* return address and four arguments (stdcall) */
}

static void shadow_compare(asi_stream *s, uint32_t dst, int32_t bytes)
{
    const int16_t *lifted = (const int16_t *)GPTR(dst);
    int32_t samples = bytes / 2, i = 0;
    while (i < samples) {
        if (s->pcm_pos >= s->pcm_bytes && !decode_frame(s)) {
            s->unaligned += (uint64_t)(samples - i);
            return;
        }
        const int16_t *native = (const int16_t *)((const uint8_t *)s->pcm + s->pcm_pos);
        int32_t n = (s->pcm_bytes - s->pcm_pos) / 2;
        if (n > samples - i) n = samples - i;
        for (int32_t k = 0; k < n; ++k) {
            int d = (int)lifted[i + k] - (int)native[k];
            s->signal += (double)lifted[i + k] * lifted[i + k];
            s->noise += (double)d * d;
            if (d < 0) d = -d;
            if (d > s->max_diff) s->max_diff = d;
        }
        s->compared += (uint64_t)n;
        s->pcm_pos += n * 2;
        i += n;
    }
    if (s->compared >= s->next_report) {
        shadow_report(s, "stream open");
        s->next_report = s->compared + (1u << 22);
    }
}

/* ------------------------------------------------------------- the entries */
void sub_26F07A90_lifted(void);
void sub_26F07C00_lifted(void);
void sub_26F07D50_lifted(void);
void sub_26F07CF0_lifted(void);
void sub_26F07BD0_lifted(void);

int pk_asi_open(void)
{
    if (!pk_native_enabled(GROUP_MP3)) return 0;
    uint32_t user = MEM32(g_esp + 4), fetch = MEM32(g_esp + 8), total = MEM32(g_esp + 12);
    if (pk_native_checking()) {
        sub_26F07A90_lifted();
        uint32_t lifted = g_eax;
        if (!lifted) return 1;
        asi_stream *s = new_stream(user, fetch, total);
        if (!s) return 1;
        if (!mirror_va) {
            mirror_va = void_galloc(16);
            void_dispatch_add(mirror_va, mirror_fetch);
        }
        s->lifted = lifted;
        s->next_report = 1u << 20;
        s->handle = 0;
        s->real_fetch = MEM32(lifted + 8980);
        MEM32(lifted + 8980) = mirror_va;
        /* The lifted open read the first frame through the real reader; the
         * first process starts again at offset 0 through the mirror. */
        g_eax = lifted;
        return 1;
    }
    asi_stream *s = new_stream(user, fetch, total);
    uint32_t result = 0;
    if (s) {
        s->scratch = void_galloc(FETCH_CHUNK);
        s->handle = void_galloc(16);
        restart_at(s, 0);
        if (decode_frame(s) && s->info.layer == 3) {
            restart_at(s, 0);
            result = s->handle;
        } else {
            set_error(s->have_info && s->info.layer == 2 ? "MPEG Layer 2 files not supported"
                : s->have_info && s->info.layer == 1 ? "MPEG Layer 1 files not supported"
                : "MPEG audio header not found or is badly formatted");
            free_stream(s);
        }
    } else {
        set_error("Out of memory");
    }
    g_eax = result;
    g_esp += 16;
    return 1;
}

static asi_stream *shadow_of(uint32_t lifted)
{
    for (asi_stream *s = streams; s; s = s->next)
        if (s->lifted == lifted) return s;
    return NULL;
}

int pk_asi_process(void)
{
    if (!pk_native_enabled(GROUP_MP3)) return 0;
    uint32_t handle = MEM32(g_esp + 4), dst = MEM32(g_esp + 8), want = MEM32(g_esp + 12);
    if (pk_native_checking()) {
        sub_26F07C00_lifted();
        asi_stream *s = shadow_of(handle);
        if (s && (int32_t)g_eax > 0) shadow_compare(s, dst, (int32_t)g_eax);
        return 1;
    }
    asi_stream *s = find_handle(handle);
    if (!s) return 0;
    int32_t done = (int32_t)want > 0 ? produce(s, (uint8_t *)GPTR(dst), (int32_t)want) : 0;
    if (done < (int32_t)want) memset(GPTR(dst + (uint32_t)done), 0, (size_t)((int32_t)want - done));
    g_eax = (uint32_t)done;
    g_esp += 16;
    return 1;
}

int pk_asi_attribute(void)
{
    if (!pk_native_enabled(GROUP_MP3) || pk_native_checking()) return 0;
    asi_stream *s = find_handle(MEM32(g_esp + 4));
    if (!s) return 0;
    g_eax = (uint32_t)attribute(s, MEM32(g_esp + 8));
    g_esp += 12;
    return 1;
}

int pk_asi_seek(void)
{
    if (!pk_native_enabled(GROUP_MP3)) return 0;
    uint32_t handle = MEM32(g_esp + 4);
    int32_t offset = (int32_t)MEM32(g_esp + 8);
    if (pk_native_checking()) {
        sub_26F07CF0_lifted();
        asi_stream *s = shadow_of(handle);
        if (s) reset_decoder(s);
        return 1;
    }
    asi_stream *s = find_handle(handle);
    if (!s) return 0;
    if (offset == -1 || offset == -2) reset_decoder(s);   /* the following input stays */
    else restart_at(s, offset);
    g_eax = 0;
    g_esp += 12;
    return 1;
}

int pk_asi_set_preference(void)
{
    if (!pk_native_enabled(GROUP_MP3) || pk_native_checking()) return 0;
    asi_stream *s = find_handle(MEM32(g_esp + 4));
    if (!s) return 0;
    uint32_t token = MEM32(g_esp + 8), value = MEM32(g_esp + 12), result = 0xFFFFFFFFu;
    if (token >= 17 && token <= 19) {
        result = s->pref[token - 17];
        s->pref[token - 17] = MEM32(value);
    }
    g_eax = result;
    g_esp += 16;
    return 1;
}

int pk_asi_close(void)
{
    if (!pk_native_enabled(GROUP_MP3)) return 0;
    uint32_t handle = MEM32(g_esp + 4);
    if (pk_native_checking()) {
        asi_stream *s = shadow_of(handle);
        if (s) {
            shadow_report(s, "stream closed");
            MEM32(handle + 8980) = s->real_fetch;
            free_stream(s);
        }
        sub_26F07BD0_lifted();
        return 1;
    }
    asi_stream *s = find_handle(handle);
    if (!s) return 0;
    free_stream(s);
    g_eax = 0;
    g_esp += 8;
    return 1;
}
