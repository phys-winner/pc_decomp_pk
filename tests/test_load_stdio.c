/* Drives the shipped guest fopen/fread/fseek/ftell/fclose/_filbuf in
 * android/host/pk_stdio.c. The file bytes, the cursor, and a second open of
 * the same path must match a direct read of the host file. Text mode falls
 * through to the lifted CRT; that body is a stub here and must not run for "rb".
 */
#include "../android/host/host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

recomp_gpr_file g_gpr;
VOID_HIDDEN uint32_t g_cur_func;

static int failures;
static int lifted_fopen;
static int lifted_other;

static void expect(int condition, const char *name)
{
    if (condition) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    ++failures;
}

void void_log(const char *fmt, ...) { (void)fmt; }
void void_set_last_error(uint32_t error) { (void)error; }
void pk_port_command(const char *name) { (void)name; }
void void_blocking_begin(void) {}
void void_blocking_end(void) {}
int void_android_asset_list(const char *path, void (*add)(const char *, unsigned char, void *), void *opaque)
{
    (void)path; (void)add; (void)opaque;
    return 0;
}
int void_android_asset_open(const char *path, int64_t *offset, int64_t *size)
{
    (void)path; (void)offset; (void)size;
    errno = ENOENT;
    return -1;
}

_Noreturn void void_fatal(const char *fmt, ...)
{
    (void)fmt;
    fprintf(stderr, "FAIL void_fatal\n");
    _exit(2);
}

void sub_102888EB(void);
void sub_1028859B(void);
void sub_102885F1(void);
void sub_102886DA(void);
void sub_10288768(void);
void sub_10289135(void);

void sub_102888EB_lifted(void) { ++lifted_fopen; g_eax = 0x51d10u; g_esp += 4u; }
void sub_1028859B_lifted(void) { ++lifted_other; g_eax = 0; g_esp += 4u; }
void sub_102885F1_lifted(void) { ++lifted_other; g_eax = 0; g_esp += 4u; }
void sub_102886DA_lifted(void) { ++lifted_other; g_eax = 1; g_esp += 4u; }
void sub_10288768_lifted(void) { ++lifted_other; g_eax = 0xffffffffu; g_esp += 4u; }
void sub_10288DA6_lifted(void) { ++lifted_other; g_eax = 0; g_esp += 4u; }
void sub_10289135_lifted(void) { ++lifted_other; g_eax = 0xffffffffu; g_esp += 4u; }
void sub_10289749_lifted(void) { ++lifted_other; g_eax = 0; g_esp += 4u; }
void sub_1028B628_lifted(void) { ++lifted_other; g_eax = 1; g_esp += 4u; }

enum { N = 100000 };

static uint8_t pattern[N];
static uint32_t stack_va, path_va, mode_va, raw_va;

static void put_str(uint32_t va, const char *s)
{
    memcpy(GPTR(va), s, strlen(s) + 1);
}

static void call_fn(void (*fn)(void), uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    g_esp = stack_va + 256u;
    MEM32(g_esp) = 0;
    MEM32(g_esp + 4) = a0;
    MEM32(g_esp + 8) = a1;
    MEM32(g_esp + 12) = a2;
    MEM32(g_esp + 16) = a3;
    fn();
}

static int write_file(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t n = fwrite(pattern, 1, N, f);
    fclose(f);
    return n == N;
}

int main(void)
{
    for (uint32_t i = 0; i < N; ++i) pattern[i] = (uint8_t)(i * 17u + (i >> 8));
    char root[] = "/data/local/tmp/pk-stdio-root";
    char data[] = "/data/local/tmp/pk-stdio-data";
    char file[256];
    snprintf(file, sizeof file, "%s/Data/probe.bin", root);
    if (mkdir(root, 0775) && errno != EEXIST) {
        printf("FAIL mkdir root %s\n", strerror(errno));
        return 1;
    }
    if (mkdir(data, 0775) && errno != EEXIST) {
        printf("FAIL mkdir data %s\n", strerror(errno));
        return 1;
    }
    char data_dir[256];
    snprintf(data_dir, sizeof data_dir, "%s/Data", root);
    if (mkdir(data_dir, 0775) && errno != EEXIST) {
        printf("FAIL mkdir Data %s\n", strerror(errno));
        return 1;
    }
    if (!write_file(file)) {
        printf("FAIL write probe\n");
        return 1;
    }
    if (!void_guest_reserve()) {
        printf("FAIL guest reserve\n");
        return 1;
    }
    if (!void_files_init(root, data)) {
        printf("FAIL files init\n");
        return 1;
    }
    stack_va = void_galloc(4096);
    path_va = void_galloc(256);
    mode_va = void_galloc(16);
    raw_va = void_galloc(N);
    if (!stack_va || !path_va || !mode_va || !raw_va) {
        printf("FAIL galloc\n");
        return 1;
    }
    put_str(path_va, "C:\\Games\\Painkiller Black\\Data\\probe.bin");
    put_str(mode_va, "rt");
    int before = lifted_fopen;
    call_fn(sub_102888EB, path_va, mode_va, 0, 0);
    expect(lifted_fopen == before + 1 && g_eax == 0x51d10u, "text mode uses lifted fopen");

    put_str(mode_va, "rb");
    before = lifted_fopen;
    call_fn(sub_102888EB, path_va, mode_va, 0, 0);
    uint32_t fp = g_eax;
    expect(lifted_fopen == before && fp != 0, "rb fopen");
    uint64_t hits = 0, neg = 0, miss = 0;
    void_files_ro_delta(&hits, &neg, &miss);
    expect(miss == 1 && hits == 0, "first open is a real open");

    /* GetC's miss path: cnt is 0, so the decrement would call _filbuf. */
    call_fn(sub_10289135, fp, 0, 0, 0);
    expect(g_eax == pattern[0] && lifted_other == 0, "filbuf first byte");
    call_fn(sub_102885F1, raw_va, 1, 99, fp);
    int head = g_eax == 99 && !memcmp(GPTR(raw_va), pattern + 1, 99);
    expect(head, "fread follows filbuf");

    call_fn(sub_102886DA, fp, 0, 0, 0);
    expect(g_eax == 0, "fseek set");
    call_fn(sub_10288768, fp, 0, 0, 0);
    expect(g_eax == 0, "ftell at start");

    uint32_t got = 0;
    int match = 1;
    while (got < N) {
        uint32_t chunk = 1000;
        if (got + chunk > N) chunk = N - got;
        call_fn(sub_102885F1, raw_va + got, 1, chunk, fp);
        if (g_eax != chunk) { match = 0; break; }
        got += chunk;
    }
    expect(match && got == N && !memcmp(GPTR(raw_va), pattern, N), "fread whole file");
    call_fn(sub_10288768, fp, 0, 0, 0);
    expect(g_eax == N, "ftell at end");
    call_fn(sub_102886DA, fp, 0, 2, 0);
    call_fn(sub_10288768, fp, 0, 0, 0);
    expect(g_eax == N, "ftell seek end");
    call_fn(sub_102886DA, fp, (uint32_t)(int32_t)-10, 1, 0);
    call_fn(sub_10288768, fp, 0, 0, 0);
    expect(g_eax == N - 10, "ftell seek cur");
    call_fn(sub_102885F1, raw_va, 1, 10, fp);
    expect(g_eax == 10 && !memcmp(GPTR(raw_va), pattern + N - 10, 10), "tail bytes");

    call_fn(sub_102888EB, path_va, mode_va, 0, 0);
    uint32_t fp2 = g_eax;
    void_files_ro_delta(&hits, &neg, &miss);
    expect(fp2 != 0 && hits == 1 && miss == 1, "second open reuses the fd");
    call_fn(sub_102885F1, raw_va, 1, 8, fp2);
    int second = g_eax == 8 && !memcmp(GPTR(raw_va), pattern, 8);
    call_fn(sub_10288768, fp, 0, 0, 0);
    expect(second && g_eax == N, "second cursor does not move the first");

    call_fn(sub_1028859B, fp, 0, 0, 0);
    call_fn(sub_1028859B, fp2, 0, 0, 0);
    expect(g_eax == 0, "fclose");

    put_str(path_va, "C:\\Games\\Painkiller Black\\Data\\missing.bin");
    void_files_ro_delta(&hits, &neg, &miss);
    uint64_t miss_before = miss;
    call_fn(sub_102888EB, path_va, mode_va, 0, 0);
    expect(g_eax == 0, "missing fopen");
    void_files_ro_delta(&hits, &neg, &miss);
    uint64_t miss_once = miss;
    call_fn(sub_102888EB, path_va, mode_va, 0, 0);
    void_files_ro_delta(&hits, &neg, &miss);
    expect(g_eax == 0 && miss == miss_once && miss_once <= miss_before + 1, "second missing fopen does no syscall");

    expect(lifted_fopen == 1 && lifted_other == 0, "rb path did not enter the lifted crt");
    if (failures) {
        printf("FAIL %d checks\n", failures);
        return 1;
    }
    printf("PASS sub_102888EB rb matches the file\n");
    return 0;
}
