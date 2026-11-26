/* The minimp3 behaviour behind the decode_frame crash (android/host/pk_mp3.c, 2026-11-20):
 * when mp3dec_decode_frame only skips bytes in front of a frame it cannot finish, it sets
 * frame_bytes and leaves layer and channels untouched. A caller whose info was not cleared
 * then reads whatever was there before. The fix zeroes info before every call and requires
 * layer != 0 and channels 1..2 before it uses a frame.
 *
 * First run python tools/dependencies.py, then build for aarch64 and run on a device:
 * clang -O1 -I build/dependencies/minimp3 tests/test_pk_mp3_skip.c */
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void expect(int condition, const char *name)
{
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) ++failures;
}

/* The guard decode_frame now applies after mp3dec_decode_frame. */
static int usable(const mp3dec_frame_info_t *info)
{
    return info->layer && info->channels >= 1 && info->channels <= 2;
}

/* decode_frame's loop over a whole file (all of it in memory): counts frames and the
 * skip-only results; with a stale info every skip would have looked like a frame. */
static void whole_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("SKIP %s: cannot open\n", path); return; }
    static uint8_t data[16 << 20];
    int size = (int)fread(data, 1, sizeof data, f);
    fclose(f);
    static mp3dec_t dec;
    static mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_init(&dec);
    int pos = 0, frames = 0, skips = 0, tail_skip = 0;
    while (pos < size) {
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof info);
        mp3dec_decode_frame(&dec, data + pos, size - pos, pcm, &info);
        if (!info.frame_bytes) break;
        pos += info.frame_bytes;
        if (!usable(&info)) { ++skips; if (pos >= size - 128) tail_skip = 1; continue; }
        ++frames;
    }
    printf("     %s: %d bytes, %d frames, %d skip-only results\n", path, size, frames, skips);
    expect(frames > 0, "the track decodes");
    expect(skips > 0 && tail_skip, "the track's tail (ID3v1 tag) takes the skip-only path");
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) whole_file(argv[i]);
    /* Junk, then the start of an MPEG-1 Layer III header (128 kbit/s, 44.1 kHz, stereo) whose
     * frame (417 bytes) does not fit: minimp3 skips the junk and returns no frame. */
    uint8_t input[64];
    memset(input, 0x55, sizeof input);
    const uint8_t header[4] = { 0xFF, 0xFB, 0x90, 0x00 };
    memcpy(input + 20, header, sizeof header);

    static mp3dec_t dec;
    static mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_init(&dec);

    mp3dec_frame_info_t stale;
    memset(&stale, 0xA5, sizeof stale);          /* what an uninitialised stack slot may hold */
    int samples = mp3dec_decode_frame(&dec, input, (int)sizeof input, pcm, &stale);
    expect(samples == 0, "a frame that does not fit decodes no samples");
    expect(stale.frame_bytes > 0, "minimp3 reports skipped bytes");
    expect(stale.channels == (int)0xA5A5A5A5 && stale.layer == (int)0xA5A5A5A5,
        "minimp3 leaves layer and channels as they were (the crash's cause)");
    expect(usable(&stale) == 0, "the guard rejects the stale fields");

    mp3dec_init(&dec);
    mp3dec_frame_info_t cleared;
    memset(&cleared, 0, sizeof cleared);         /* the fix */
    samples = mp3dec_decode_frame(&dec, input, (int)sizeof input, pcm, &cleared);
    expect(samples == 0 && cleared.frame_bytes > 0, "the same skip with a cleared info");
    expect(cleared.layer == 0 && !usable(&cleared), "a cleared info has layer 0: the frame is skipped");

    printf("%s\n", failures ? "FAILED" : "OK");
    return failures != 0;
}
