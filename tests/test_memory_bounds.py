"""Exercise the real VM search and PE loader functions with failing host operations."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature + "\n{")
    return source[start:source.index("\n}", start) + 2]


PREFIX = r"""
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PAGES 8
#define ST_COMMIT 1
#define PROT_READ 1
static uint8_t guest[PAGES * 4096], page_state[PAGES], page_protect[PAGES];
static int host_prot(int value) { return value; }
#define GPTR(va) (guest + (uint32_t)(va))
static void check(int ok) { if (!ok) exit(77); }
static int checked_memcmp(const void *a, const void *b, size_t n) {
    uintptr_t p = (uintptr_t)a, low = (uintptr_t)guest;
    check(p >= low && p - low < sizeof guest && n <= sizeof guest - (p - low));
    for (size_t i = (size_t)(p - low) / 4096; i <= (p - low + n - 1) / 4096; ++i)
        check(page_state[i] == ST_COMMIT && (page_protect[i] & PROT_READ));
    return memcmp(a, b, n);
}
#define memcmp checked_memcmp
"""

PE_PREFIX = r"""
#undef memcmp
#undef GPTR
#define TEST_BASE 0x10000u
#define GPTR(va) (guest + ((uint32_t)(va) - TEST_BASE))
typedef struct { char key[96]; uint32_t va; } thunk_entry;
typedef struct { const char *name; void (*fn)(void); } void_shim;
static thunk_entry *thunk_map;
static int thunk_map_count, thunk_map_cap, missing_count, fail_realloc;
static uint32_t next_thunk = 0x70000000u;
#define MISSING_STUBS 1
static void (*missing_stubs[1])(void);
static char *missing_names[1];
static uint32_t missing_vas[1];
static void missing_import(void) {}
static int pk_exe_layout_ok(const char *name, const uint8_t *bytes, size_t size) { (void)name; (void)bytes; (void)size; return 1; }
static void void_pe_problem_set(const char *kind, const char *file) { (void)kind; (void)file; }
static const void_shim *void_shim_find(const char *dll, const char *name, uint32_t ordinal) {
    static const void_shim shim = { "test", missing_import };
    (void)dll; (void)name; (void)ordinal; return &shim;
}
static uint32_t void_thunk(void (*fn)(void), const char *name) {
    (void)fn; (void)name; return next_thunk++;
}
static void void_log(const char *fmt, ...) { (void)fmt; }
static void *checked_realloc(void *p, size_t n) { return fail_realloc ? NULL : realloc(p, n); }
static int checked_snprintf(char *dst, size_t n, const char *fmt, ...) {
    if ((uintptr_t)dst < 0x10000u) exit(77);
    va_list ap; va_start(ap, fmt); int result = vsnprintf(dst, n, fmt, ap); va_end(ap); return result;
}
static char *duplicate(const char *s) { size_t n = strlen(s) + 1; char *p = malloc(n); memcpy(p, s, n); return p; }
#define strdup duplicate
#define realloc checked_realloc
#define snprintf checked_snprintf
typedef struct { const char *name; uint32_t base, size, entry; int state, kind; } void_module;
#define MOD_LIFTED_EXE 1
#define MEM16(va) (*(uint16_t *)GPTR(va))
#define ST_MAPPED 1
#define SET_MODULE_STATE(m, s) ((m)->state = (s))
static int claims, releases, claimed, fail_claim, fail_asset;
static uint32_t void_vm_user_top(void) { return 0x7FFE0000u; }
static int void_vm_claim(uint32_t base, uint32_t size, uint32_t prot) {
    check(base == TEST_BASE && size == 0x3000u && prot == 4);
    ++claims; if (fail_claim) return 0; claimed = 1; return 1;
}
static int void_vm_free(uint32_t base, uint32_t size, uint32_t kind) {
    check(base == TEST_BASE && size == 0 && kind == 0x8000u && claimed);
    ++releases; claimed = 0; return 1;
}
static uint8_t *read_file(const char *path, size_t *size) {
    (void)path;
    if (!fail_asset) return NULL;
    *size = 0x80;
    return calloc(1, *size);
}
static uint8_t *void_android_asset_read(const char *path, size_t *size) { (void)path; (void)size; return NULL; }
static void sha256_selftest(void) {}
static void sha256(const void *p, size_t n, uint8_t digest[32]) { (void)p; (void)n; memset(digest, 0, 32); }
static void void_dispatch_image(uint32_t lo, uint32_t hi) { check(lo == TEST_BASE && hi == TEST_BASE + 0x3000); }
static uint32_t dir_rva(uint32_t base, int index) { (void)base; (void)index; return 0; }
static int void_tls_register(uint32_t base, uint32_t tls) { (void)base; (void)tls; return 1; }
"""

SUFFIX = r"""
static void vm_cases(void) {
    uint32_t hits[8]; uint8_t pattern[8192];
    memset(guest, 0, sizeof guest); memset(page_state, 0, sizeof page_state);
    memset(page_protect, PROT_READ, sizeof page_protect);
    page_state[0] = page_state[1] = ST_COMMIT;
    memset(pattern, 0, sizeof pattern); pattern[0] = guest[1] = 'X';
    check(void_vm_find(pattern, sizeof pattern, hits, 8) == 0);
    check(void_vm_find(pattern, UINT32_MAX - 15u, hits, 8) == 0);
    memset(guest, 0, sizeof guest);
    memcpy(guest + 4095, "AB", 2);
    check(void_vm_find((const uint8_t *)"AB", 2, hits, 8) == 1 && hits[0] == 4095);
    memset(guest, 0, sizeof guest); memset(pattern, 'Z', 5000);
    memcpy(guest + 200, pattern, 5000);
    check(void_vm_find(pattern, 5000, hits, 8) == 1 && hits[0] == 200);
    page_state[1] = 0;
    check(void_vm_find(pattern, 5000, hits, 8) == 0);
    check(void_vm_find(pattern, 0, NULL, 8) == 0);
    check(void_vm_find(pattern, 1, NULL, 0) == 0);
}
static void thunk_cases(void) {
    thunk_map_cap = thunk_map_count = 1;
    thunk_map = malloc(sizeof *thunk_map); check(thunk_map != NULL);
    strcpy(thunk_map[0].key, "test!old"); thunk_map[0].va = 0x60000000u;
    thunk_entry *saved = thunk_map;
    fail_realloc = 1;
    uint32_t va = thunk_for("TEST", "new", 0, 0);
    check(va == 0x70000000u && thunk_map == saved && thunk_map_count == 1 && thunk_map_cap == 1);
    check(thunk_for("TEST", "old", 0, 0) == 0x60000000u);
    fail_realloc = 0;
    check(thunk_for("test", "new", 0, 0) == 0x70000001u && thunk_map_count == 2 && thunk_map_cap == 2);
    check(thunk_for("test", "new", 0, 0) == 0x70000001u);
    free(thunk_map);
}
static uint8_t *pe_file(int kind) {
    uint8_t *p = calloc(1, 0x400); check(p != NULL);
    p[0] = 'M'; p[1] = 'Z'; *(uint32_t *)(p + 0x3C) = 0x80;
    memcpy(p + 0x80, "PE\0\0", 4); *(uint16_t *)(p + 0x84) = 0x14C;
    *(uint16_t *)(p + 0x86) = 1; *(uint16_t *)(p + 0x94) = 0xE0;
    *(uint16_t *)(p + 0x98) = 0x10B; *(uint32_t *)(p + 0xB4) = TEST_BASE;
    *(uint32_t *)(p + 0xD0) = 0x3000; *(uint32_t *)(p + 0xD4) = 0x200;
    uint8_t *s = p + 0x178;
    *(uint32_t *)(s + 8) = 0x200; *(uint32_t *)(s + 12) = kind == 1 ? 0x4000 : 0x1000;
    *(uint32_t *)(s + 16) = 0x200; *(uint32_t *)(s + 20) = kind == 2 ? 0x380 : 0x200;
    memset(p + 0x200, 0xA5, 0x200); return p;
}
static void pe_cases(void) {
    for (int kind = 1; kind <= 2; ++kind) {
        void_module m = { "qa", 0, 0, 0, 0 }; claims = releases = claimed = 0;
        check(!map_image(&m, "qa", TEST_BASE, pe_file(kind), 0x400, 0));
        check(claims == 1 && releases == 1 && !claimed);
    }
    void_module m = { "qa", 0, 0, 0, 0 }; claims = releases = claimed = 0;
    check(map_image(&m, "qa", TEST_BASE, pe_file(0), 0x400, 0));
    check(claims == 1 && !releases && claimed && m.state == ST_MAPPED && guest[0x1000] == 0xA5);
    fail_claim = 1; claims = releases = claimed = 0;
    check(!map_image(&m, "qa", TEST_BASE, pe_file(0), 0x400, 0));
    check(claims == 1 && !releases && !claimed);
    fail_asset = 1; claims = releases = claimed = 0;
    check(!map_image(&m, "qa", TEST_BASE, NULL, 0, 0));
    check(!claims && !releases && !claimed);
}
int main(int argc, char **argv) {
    check(argc == 2);
    if (!strcmp(argv[1], "vm")) vm_cases();
    else if (!strcmp(argv[1], "thunk")) thunk_cases();
    else if (!strcmp(argv[1], "pe")) pe_cases();
    else return 2;
    puts("PASS: real VM/PE function bounds and failure handling"); return 0;
}
"""


def compile_harness(work, memory, pe, name):
    source = work / (name + ".c")
    source.write_text(PREFIX + function(memory, "int void_vm_find(const uint8_t *pattern, uint32_t length, uint32_t *hits, int max)")
                      + PE_PREFIX + function(pe, "static uint32_t thunk_for(const char *dll, const char *name, uint32_t ordinal, int create_missing)")
                      + function(pe, "static int map_image(void_module *m, const char *path, uint32_t expected_base, uint8_t *prepared, size_t prepared_size, int overridden)")
                      + SUFFIX, encoding="utf-8")
    exe = work / (name + (".exe" if os.name == "nt" else ""))
    if os.name == "nt":
        sys.path.insert(0, str(ROOT / "tools"))
        from build_shaders import CLANG_CL, host_environment
        env, linker = host_environment()
        obj = work / (name + ".obj")
        subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W3", "/D_CRT_SECURE_NO_WARNINGS", "/c", str(source), "/Fo" + str(obj)],
                       cwd=work, env=env, check=True)
        subprocess.run([str(linker), "/nologo", str(obj), "/OUT:" + str(exe)], cwd=work, env=env, check=True)
    else:
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-D_POSIX_C_SOURCE=200809L", str(source), "-o", str(exe)], check=True)
    return exe


class MemoryBounds(unittest.TestCase):
    def test_real_functions_and_original_failures(self):
        memory = (ROOT / "android/host/memory.c").read_text(encoding="utf-8")
        pe = (ROOT / "android/host/pe.c").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(prefix="pk-memory-") as temporary:
            work = Path(temporary)
            fixed = compile_harness(work, memory, pe, "fixed")
            for case in ("vm", "thunk", "pe"):
                subprocess.run([str(fixed), case], check=True)


if __name__ == "__main__":
    unittest.main()
