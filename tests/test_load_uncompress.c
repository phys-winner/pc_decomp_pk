/* Drives the shipped Engine.dll uncompress, sub_10271E20, in android/host/pk_zlib.c.
 * A zlib-wrapped buffer must come back identical to zlib's own uncompress,
 * while a short buffer and a truncated stream must invoke the lifted fallback.
 */
#include "../android/host/host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

recomp_gpr_file g_gpr;
VOID_HIDDEN uint32_t g_cur_func;
int void_verbose;

static int failures;
static int lifted;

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
const char *void_root_dir(void) { return NULL; }

_Noreturn void void_fatal(const char *fmt, ...)
{
    (void)fmt;
    fprintf(stderr, "FAIL void_fatal\n");
    _exit(2);
}

int pk_stdio_reread(uint32_t source, uint32_t len, void *dst, int64_t *absolute)
{ (void)source; (void)len; (void)dst; (void)absolute; return 0; }

void sub_10271E20(void);
void sub_10271E20_lifted(void) { ++lifted; g_eax = 0x51d10u; g_esp += 4u; }

static uint32_t stack_va, src_va, dst_va, len_va;

static void call_uncompress(uint32_t dest, uint32_t dest_len_va, uint32_t source, uint32_t source_len)
{
    g_esp = stack_va + 256u;
    g_ebx = 0xB0B0B0B0u;
    g_esi = 0x51515151u;
    g_edi = 0xD1D1D1D1u;
    g_ebp = 0xEBEBEBEBu;
    MEM32(g_esp) = 0;
    MEM32(g_esp + 4) = dest;
    MEM32(g_esp + 8) = dest_len_va;
    MEM32(g_esp + 12) = source;
    MEM32(g_esp + 16) = source_len;
    sub_10271E20();
}

static int run_case(const uint8_t *plain, uint32_t n, uint32_t cap, int chop, const char *name)
{
    uLongf bound = compressBound(n ? n : 1);
    uint8_t *comp = (uint8_t *)malloc(bound);
    if (!comp || compress(comp, &bound, plain, n) != Z_OK) {
        free(comp);
        expect(0, name);
        return 0;
    }
    uint32_t use = (uint32_t)bound;
    if (chop) use = use > 8 ? use / 2 : use - 1;
    uint8_t *ref = (uint8_t *)malloc(cap ? cap : 1);
    uLongf rlen = cap;
    int expect_rc = uncompress(ref, &rlen, comp, use);
    memcpy(GPTR(src_va), comp, use);
    memset(GPTR(dst_va), 0xA5, cap ? cap : 1);
    MEM32(len_va) = cap;
    int before = lifted;
    call_uncompress(dst_va, len_va, src_va, use);
    int regs = g_ebx == 0xB0B0B0B0u && g_esi == 0x51515151u && g_edi == 0xD1D1D1D1u && g_ebp == 0xEBEBEBEBu;
    int esp_ok = g_esp == stack_va + 260u;
    int code_ok = expect_rc == Z_OK
        ? (int32_t)g_eax == expect_rc && lifted == before
        : g_eax == 0x51d10u && lifted == before + 1;
    int data_ok = 1;
    if (expect_rc == Z_OK)
        data_ok = MEM32(len_va) == (uint32_t)rlen && !memcmp(GPTR(dst_va), ref, (size_t)rlen);
    expect(regs && esp_ok && code_ok && data_ok, name);
    free(comp);
    free(ref);
    return regs && esp_ok && code_ok && data_ok;
}

int main(void)
{
    enum { N = 100000, CAP = 120000 };
    if (!void_guest_reserve()) {
        printf("FAIL guest reserve\n");
        return 1;
    }
    stack_va = void_galloc(4096);
    src_va = void_galloc(CAP);
    dst_va = void_galloc(CAP);
    len_va = void_galloc(16);
    if (!stack_va || !src_va || !dst_va || !len_va) {
        printf("FAIL galloc\n");
        return 1;
    }
    uint8_t *plain = (uint8_t *)malloc(N);
    if (!plain) return 1;
    for (uint32_t i = 0; i < N; ++i) plain[i] = (uint8_t)(i * 17u + (i >> 8));

    uint8_t tiny[64];
    for (int i = 0; i < 64; ++i) tiny[i] = (uint8_t)(i * 3 + 1);
    run_case(tiny, 64, 64, 0, "small buffer matches uncompress");
    run_case(plain, N, N, 0, "100000-byte buffer matches uncompress");
    run_case(plain, 1000, 8, 0, "short destination matches uncompress");
    run_case(plain, 1000, N, 1, "truncated stream matches uncompress");
    int reuse = 1;
    for (int i = 0; i < 20; ++i)
        reuse = run_case(plain + i * 100, 4096, 4096, 0, "slot reuse matches uncompress") && reuse;
    expect(reuse && lifted == 2, "valid members native; failed members lifted");
    free(plain);
    if (failures) {
        printf("FAIL sub_10271E20 %d\n", failures);
        return 1;
    }
    printf("PASS sub_10271E20 uncompress matches zlib\n");
    return 0;
}
