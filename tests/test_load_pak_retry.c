/* Integration coverage of real fread provenance, fresh open/pread, and inflate. */
#define main stdio_test_main
#include "test_load_stdio.c"
#undef main
#include <zlib.h>
#include "../android/host/pk_zlib.h"

int void_verbose;
static int lifted_zlib;
void sub_10271E20(void);
void sub_10271E20_lifted(void) { ++lifted_zlib; g_eax = 0x51d10u; g_esp += 4u; }

static void *other_thread_reread(void *arg)
{
    uint8_t byte;
    int64_t absolute;
    uint32_t source = *(uint32_t *)arg;
    return (void *)(uintptr_t)pk_stdio_reread(source, 1, &byte, &absolute);
}

int main(void)
{
    if (stdio_test_main()) return 1;
    uint8_t plain[8192], compressed[9000];
    for (unsigned i = 0; i < sizeof plain; ++i) plain[i] = (uint8_t)(i * 13 + (i >> 7));
    uLongf len = sizeof compressed;
    expect(compress(compressed, &len, plain, sizeof plain) == Z_OK, "retry fixture compress");
    const char *path = "/data/local/tmp/pk-stdio-root/Data/retry.bin";
    FILE *disk = fopen(path, "wb");
    if (!disk) return 1;
    uint8_t prefix[23] = {0};
    expect(fwrite(prefix, 1, sizeof prefix, disk) == sizeof prefix, "retry fixture prefix");
    expect(fwrite(compressed, 1, len, disk) == len, "retry fixture write");
    fclose(disk);
    put_str(path_va, "C:\\Games\\Painkiller Black\\Data\\retry.bin");
    put_str(mode_va, "rb");
    call_fn(sub_102888EB, path_va, mode_va, 0, 0);
    uint32_t fp = g_eax;
    expect(fp != 0, "retry fixture guest open");
    call_fn(sub_102886DA, fp, 16, 0, 0);
    call_fn(sub_102885F1, raw_va, 1, (uint32_t)len + 7, fp);
    expect(g_eax == len + 7, "retry fixture guest fread");
    uint32_t source = raw_va + 7;
    uint8_t fresh[9000];
    int64_t absolute = -1;
    expect(pk_stdio_reread(source, (uint32_t)len, fresh, &absolute) && absolute == 23 &&
           !memcmp(fresh, compressed, len), "contained source maps to absolute offset");
    expect(!pk_stdio_reread(raw_va - 1, 1, fresh, &absolute) &&
           !pk_stdio_reread(source, (uint32_t)len + 1, fresh, &absolute), "outside fread range rejected");
    pthread_t thread;
    int started = pthread_create(&thread, NULL, other_thread_reread, &source) == 0;
    void *thread_result = (void *)1;
    if (started) pthread_join(thread, &thread_result);
    expect(started && thread_result == NULL, "read provenance is thread local");
    uint32_t out = void_galloc(sizeof plain), cap = void_galloc(4);
    for (int mode = 0; mode < 4; ++mode) {
        memcpy(GPTR(source), compressed, len);
        if (mode != 0) MEM8(source) ^= 0xff;
        if (mode == 2) {
            disk = fopen(path, "r+b");
            if (!disk) return 1;
            fseek(disk, 23, SEEK_SET);
            fputc(compressed[0] ^ 0xff, disk);
            fclose(disk);
        }
        if (mode == 3) call_fn(sub_1028859B, fp, 0, 0, 0);
        MEM32(cap) = sizeof plain;
        int before = lifted_zlib;
        call_fn(sub_10271E20, out, cap, source, (uint32_t)len);
        if (mode < 2) {
            expect(g_eax == Z_OK && before == lifted_zlib && MEM32(cap) == sizeof plain &&
                   !memcmp(GPTR(out), plain, sizeof plain), mode ? "fresh disk retry succeeds" : "normal path unchanged");
            expect(!memcmp(GPTR(source), compressed, len), "guest source repaired or intact");
        } else {
            expect(g_eax == 0x51d10u && lifted_zlib == before + 1,
                   mode == 2 ? "corrupt disk falls through" : "no provenance falls through");
        }
    }
    expect(pk_z_slots_live() == 0, "retry releases zlib slots");
    printf("%s pak retry integration\n", failures ? "FAIL" : "PASS");
    return failures != 0;
}
