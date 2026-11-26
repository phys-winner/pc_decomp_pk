#include "../native/replacements/crc32_ieee.h"
#include "../native/replacements/aaudio_output.h"
#include "../native/replacements/crash_marker.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include <lua.h>
#include <lauxlib.h>
#include <lzma.h>

int port_lua_chunk(lua_State *, const char *, size_t, const char *);
int port_inflate_zlib(const Bytef *, uInt, Bytef *, uInt);
lzma_ret port_lzma_alone(const uint8_t *, size_t, uint8_t *, size_t, uint64_t);

static int32_t silent_mix(void *user, int16_t *pcm, int32_t frames)
{
    (void)pcm;
    atomic_fetch_add((atomic_int *)user, frames);
    return 0;
}

int main(int argc, char **argv)
{
    const unsigned char input[] = "123456789";
    unsigned char out[16], compressed[64];
    uLongf size = sizeof compressed;
    assert(port_crc32_ieee(0, input, 9) == UINT32_C(0xcbf43926));
    assert(port_crc32_ieee(port_crc32_ieee(0, input, 1), input + 1, 8) == UINT32_C(0xcbf43926));
    assert(port_crc32_ieee(17, NULL, 0) == 17);
    assert(compress(compressed, &size, input, 9) == Z_OK);
    assert(port_inflate_zlib(compressed, size, out, 9) == Z_OK && !memcmp(input, out, 9));
    assert(port_inflate_zlib(compressed, size - 1, out, 9) != Z_OK);
    assert(port_inflate_zlib(compressed, size, out, 8) != Z_OK);
    const uint8_t alone[] = {0x5d,0x00,0x00,0x80,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0x00,0x18,0x8c,0x82,0xb6,0xc4,0x11,0x34,0x5c,0x4e,0xe7,0x10,0x7d,0xe0,0xff,0xfd,0x14,0x80,0x00};
    assert(port_lzma_alone(alone, sizeof alone, out, 9, 16u << 20) == LZMA_OK && !memcmp(input, out, 9));
    assert(port_lzma_alone(alone, sizeof alone - 1, out, 9, 16u << 20) != LZMA_OK);
    assert(port_lzma_alone(alone, sizeof alone, out, 8, 16u << 20) != LZMA_OK);
    lua_State *L = luaL_newstate();
    assert(L && !port_lua_chunk(L, "return 6*7", 10, "check") && lua_tointeger(L, -1) == 42);
    assert(port_lua_chunk(L, "return +", 8, "bad") != 0);
    lua_close(L);
    port_audio_output audio = {0};
    assert(port_audio_open(&audio, 48000, NULL, NULL) == AAUDIO_ERROR_ILLEGAL_ARGUMENT);
    if (argc == 2 && !strcmp(argv[1], "--silent-stream")) {
        atomic_int frames = 0;
        assert(port_audio_open(&audio, 48000, silent_mix, &frames) == AAUDIO_OK);
        for (int i = 0; i < 200 && !atomic_load(&frames); ++i) usleep(10000);
        assert(atomic_load(&frames) > 0);
    }
    port_audio_close(&audio);
    if (getenv("PORT_CRASH_JOURNAL")) {
        int fd = port_crash_marker_open();
        assert(fd >= 0);
        port_crash_marker_signal(fd, 11);
        close(fd);
        fd = open(getenv("PORT_CRASH_JOURNAL"), O_RDONLY);
        uint8_t marker[5];
        assert(fd >= 0 && read(fd, marker, sizeof marker) == sizeof marker);
        uint32_t pid;
        memcpy(&pid, marker + 1, sizeof pid);
        assert(marker[0] == 11 && pid == (uint32_t)getpid());
        close(fd);
    }
    return 0;
}
