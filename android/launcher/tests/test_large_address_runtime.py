"""Execute a port's production VM/PE/Win32 memory bodies on a Windows host.

The Windows adapter reserves 4 GiB of virtual space and commits only test pages.
It exercises both 4/16-KiB host-page branches; it is not an Android device test.
Usage: python -B tests/test_large_address_runtime.py --project ../homm5
"""
import argparse
import os
from pathlib import Path
import re
import subprocess


def body(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end] + "\n"


HARNESS = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __thread __declspec(thread)
#define VOID_GUEST_BASE 0x2000000000ull
#define VOID_GUEST_SPAN 0x100000000ull
#define GUEST_PAGE 0x1000u
#define GUEST_GRANULARITY 0x10000u
#define GUEST_USER_TOP 0x7FFE0000u
#define GUEST_THUNK_BASE 0x7FF00000u
#define GUEST_THUNK_LIMIT 0x7FFD0000u
#undef GPTR
#define GPTR(a) ((uint8_t *)(uintptr_t)(VOID_GUEST_BASE + (uint32_t)(a)))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM16(a) (*(uint16_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define ERROR_INVALID_PARAMETER_ 87u
#define ERROR_INVALID_ADDRESS_ 487u
#define ERROR_NOT_ENOUGH_MEMORY_ 8u
#define ERROR_ACCESS_DENIED_ 5u
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 1
#define MAP_ANONYMOUS 2
#define MAP_NORESERVE 4
#define MAP_FIXED 8
#define MAP_SHARED 16
#define MAP_FAILED ((void *)-1)
#define MADV_DONTNEED 4
#define _SC_PAGESIZE 1
#define _SC_NPROCESSORS_ONLN 2
#define _SC_NPROCESSORS_CONF 2
#define off_t int64_t
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
static unsigned lock_depth, last_error, fake_page_size, fail_commit;
static int pthread_mutex_lock(pthread_mutex_t *p) { (void)p; assert(!lock_depth++); return 0; }
static int pthread_mutex_unlock(pthread_mutex_t *p) { (void)p; assert(!--lock_depth); return 0; }
static long sysconf(int name) { return name == _SC_PAGESIZE ? fake_page_size : 4; }
static uint32_t void_guest_cpu_count(void) { return 4; }
static uint32_t void_guest_cpu_system_mask(void) { return 15; }
static void void_set_last_error(uint32_t value) { last_error = value; }
static void void_log(const char *format, ...) { (void)format; }
static _Noreturn void void_fatal(const char *format, ...) { fprintf(stderr, "%s\n", format); abort(); }
static void *mmap(void *where, size_t length, int prot, int flags, int fd, int64_t offset) {
    (void)prot; (void)fd; (void)offset;
    if (flags & MAP_FIXED) { assert(VirtualFree(where, length, MEM_DECOMMIT)); return where; }
    void *result = VirtualAlloc(where, length, MEM_RESERVE, PAGE_NOACCESS);
    return result ? result : MAP_FAILED;
}
static int munmap(void *where, size_t length) { (void)length; return !VirtualFree(where, 0, MEM_RELEASE); }
static int mprotect(void *where, size_t length, int prot) {
    if (fail_commit && prot) { fail_commit = 0; errno = ENOMEM; return -1; }
    if (!prot) return !VirtualFree(where, length, MEM_DECOMMIT);
    if (!VirtualAlloc(where, length, MEM_COMMIT, PAGE_READWRITE)) return -1;
    DWORD previous;
    return !VirtualProtect(where, length, prot & PROT_WRITE ? PAGE_READWRITE : PAGE_READONLY, &previous);
}
static int madvise(void *where, size_t length, int advice) { (void)advice; return !VirtualFree(where, length, MEM_DECOMMIT); }
int void_vm_free(uint32_t address, uint32_t size, uint32_t type);
int void_vm_writable(uint32_t address, uint32_t size);
/* PRODUCTION_VM */
static uint32_t args[4];
#define ARG(i) args[i]
#define WINAPI_EXPORT(dll, name, nargs) uint32_t name##_impl(void)
/* PRODUCTION_MEMORY_INFO */
enum { MOD_LIFTED_EXE, MOD_LIFTED_DLL, MOD_PSEUDO, ST_MAPPED };
typedef struct { uint32_t base, size, entry, state; int kind; } void_module;
static uint8_t fixture[512];
static uint8_t *read_file(const char *path, size_t *size) {
    (void)path; *size = sizeof fixture;
    uint8_t *copy = malloc(*size); assert(copy); memcpy(copy, fixture, *size); return copy;
}
static uint8_t *void_android_asset_read(const char *path, size_t *size) { return read_file(path, size); }
static uint32_t dir_rva(uint32_t base, int index) { (void)base; (void)index; return 0; }
static void void_dispatch_image(uint32_t first, uint32_t end) { assert(first < end); }
static int void_tls_register(uint32_t base, uint32_t directory) { (void)base; (void)directory; return 1; }
/* PRODUCTION_MAP_IMAGE */
static void check_image(int kind, uint16_t original, int enabled) {
    memset(fixture, 0, sizeof fixture);
    uint32_t image_base = kind == MOD_LIFTED_EXE ? 0x400000u : 0x500000u;
    fixture[0] = 'M'; fixture[1] = 'Z';
    *(uint32_t *)(fixture + 0x3C) = 0x80;
    *(uint32_t *)(fixture + 0x80) = 0x00004550;
    *(uint16_t *)(fixture + 0x84) = 0x14C;
    *(uint16_t *)(fixture + 0x94) = 0xE0;
    *(uint16_t *)(fixture + 0x96) = original;
    *(uint16_t *)(fixture + 0x98) = 0x10B;
    *(uint32_t *)(fixture + 0xB4) = image_base;
    *(uint32_t *)(fixture + 0xD0) = 0x10000;
    *(uint32_t *)(fixture + 0xD4) = sizeof fixture;
    uint8_t before[sizeof fixture]; memcpy(before, fixture, sizeof fixture);
    void_module module = {0}; module.kind = kind;
    assert(/* MAP_CALL */);
    uint16_t expected = kind == MOD_LIFTED_EXE ? (original & ~0x20u) | (enabled ? 0x20u : 0) : original;
    assert(MEM16(image_base + 0x96) == expected);
    assert(!memcmp(before, fixture, sizeof fixture));
    assert(void_vm_free(image_base, 0, MEM_RELEASE_));
}
static void check_thunk_hole(uint32_t info, uint32_t top) {
    if (top <= GUEST_THUNK_BASE) return;
    uint32_t end = top < GUEST_THUNK_LIMIT ? top : GUEST_THUNK_LIMIT;
    unsigned queries = 0;
    if (void_vm_query(GUEST_THUNK_BASE - 4096, info) == 28 &&
        MEM32(info) == GUEST_THUNK_BASE - 4096 && MEM32(info + 4) == 0 &&
        MEM32(info + 8) == 0 && MEM32(info + 12) == 4096 &&
        MEM32(info + 16) == 0x10000u && MEM32(info + 20) == 0 && MEM32(info + 24) == 0) queries |= 1;
    uint32_t inside[] = {GUEST_THUNK_BASE, GUEST_THUNK_BASE + 0x1234, end - 1};
    int reserved = 1;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t page = inside[i] & ~4095u;
        reserved &= void_vm_query(inside[i], info) == 28 && MEM32(info) == page &&
            MEM32(info + 4) == GUEST_THUNK_BASE && MEM32(info + 8) == PAGE_NOACCESS_ &&
            MEM32(info + 12) == end - page && MEM32(info + 16) == MEM_RESERVE_ &&
            MEM32(info + 20) == 0 && MEM32(info + 24) == MEM_PRIVATE_;
    }
    if (reserved) queries |= 2;
    if (end == top || (void_vm_query(end, info) == 28 && MEM32(info) == end &&
        MEM32(info + 4) == 0 && MEM32(info + 8) == 0 && MEM32(info + 12) == top - end &&
        MEM32(info + 16) == 0x10000u && MEM32(info + 20) == 0 && MEM32(info + 24) == 0)) queries |= 4;
    if (queries != 7) fprintf(stderr, "thunk query mask=%u (below=1, inside=2, after=4)\n", queries);
    assert(queries == 7);
    uint32_t available = void_vm_available();
    for (unsigned i = 0; i < 3; ++i) {
        assert(!void_vm_alloc(inside[i], 1, MEM_COMMIT_, PAGE_READWRITE_));
        assert(!void_vm_free(inside[i], 1, MEM_DECOMMIT_));
        assert(!void_vm_free(inside[i] & ~4095u, 0, MEM_RELEASE_));
        assert(!void_vm_protect(inside[i], 1, PAGE_READWRITE_, NULL));
        assert(!void_vm_readable(inside[i], 1) && !void_vm_writable(inside[i], 1));
        assert(void_vm_query(inside[i], info) == 28 && MEM32(info + 16) == MEM_RESERVE_);
    }
    assert(void_vm_alloc(GUEST_THUNK_BASE - 0x10000, 0x10000, MEM_RESERVE_, PAGE_READWRITE_) == GUEST_THUNK_BASE - 0x10000);
    assert(void_vm_free(GUEST_THUNK_BASE - 0x10000, 0, MEM_RELEASE_));
    if (end < top) {
        assert(void_vm_alloc(end, 0x10000, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_) == end);
        assert(void_vm_query(end, info) == 28 && MEM32(info + 16) == MEM_COMMIT_);
        assert(void_vm_free(end, 0, MEM_RELEASE_));
    }
    assert(void_vm_available() == available);
}
int main(int argc, char **argv) {
    assert(argc == 3);
    int enabled = atoi(argv[1]); fake_page_size = (unsigned)atoi(argv[2]);
    assert(!_putenv_s("PORT_OPTION_LARGE_ADDRESS_AWARE", enabled ? "1" : "0"));
    assert(void_guest_reserve());
    uint32_t top = enabled ? 0xFFFE0000u : 0x7FFE0000u;
    assert(void_vm_user_top() == top);
    uint32_t initial = void_vm_available();
    assert(void_vm_alloc(0x10000, 0x10000, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_) == 0x10000);
    assert(void_vm_available() == initial - 0x10000);
    args[0] = 0x10000; assert(GlobalMemoryStatus_impl() == 0);
    assert(MEM32(0x10018) == top - 0x10000 && MEM32(0x1001C) == void_vm_available());
    assert(GetSystemInfo_impl() == 0 && MEM32(0x1000C) == top - 1);
    check_thunk_hole(0x10000, top);
    assert(!void_vm_alloc(GUEST_THUNK_BASE, 0x10000, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_));
    assert(!void_vm_alloc(top, 1, MEM_RESERVE_, PAGE_READWRITE_));
    assert(!void_vm_alloc(0, UINT32_MAX, MEM_RESERVE_, PAGE_READWRITE_));
    assert(!void_vm_alloc(0xFFFFF000u, 0x2000, MEM_COMMIT_, PAGE_READWRITE_));
    assert(!void_vm_claim(0xFFFF0000u, UINT32_MAX, PAGE_READWRITE_));
    assert(!void_vm_claim(0x300000, 0, PAGE_READWRITE_));
    assert(!void_vm_map_file(-1, 0, UINT32_MAX, 1, 0));
    assert(!void_vm_protect(0xFFFFF000u, 0x2000, PAGE_READONLY_, NULL));
    assert(!void_vm_free(0xFFFFF000u, 0x2000, MEM_DECOMMIT_));
    assert(!void_vm_query(top, 0x10000));
    assert(!void_vm_query(0x10000, UINT32_MAX - 12));
    uint32_t high = void_vm_alloc(0x80010000u, 0x10000, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_);
    assert(high == (enabled ? 0x80010000u : 0));
    if (high) {
        MEM32(high) = 0x12345678; MEM32(high + 4096) = 0x87654321;
        assert(void_vm_query(high, 0x10000) == 28 && MEM32(0x10004) == high);
        assert(void_vm_free(high, 4096, MEM_DECOMMIT_));
        assert(!void_vm_writable(high, 4) && void_vm_writable(high + 4096, 4));
        assert(MEM32(high + 4096) == 0x87654321);
        assert(void_vm_alloc(high, 4096, MEM_COMMIT_, PAGE_READWRITE_) == high && !MEM32(high));
        uint32_t previous;
        assert(void_vm_protect(high, 4096, PAGE_READONLY_, &previous) && previous == PAGE_READWRITE_);
        assert(void_vm_readable(high, 4) && !void_vm_writable(high, 4));
        assert(void_vm_free(high, 0, MEM_RELEASE_));
    }
    uint32_t down = void_vm_alloc(0, 0x10000, MEM_RESERVE_ | MEM_COMMIT_ | MEM_TOP_DOWN_, PAGE_READWRITE_);
    assert(down == top - 0x10000); MEM32(down) = 123; assert(MEM32(down) == 123);
    assert(void_vm_query(down, 0x10000) == 28 && MEM32(0x1000C) == 0x10000);
    assert(void_vm_free(down, 0, MEM_RELEASE_));
    assert(void_vm_query(top - 4096, 0x10000) == 28 && MEM32(0x1000C) == 4096);
    uint32_t available = void_vm_available();
    fail_commit = 1; assert(!void_vm_alloc(0x300000, 0x10000, MEM_RESERVE_ | MEM_COMMIT_, PAGE_READWRITE_));
    assert(void_vm_available() == available);
    fail_commit = 1; assert(!void_vm_claim(0x300000, 0x10000, PAGE_READWRITE_));
    assert(void_vm_available() == available);
    check_image(MOD_LIFTED_EXE, 0x0102, enabled);
    check_image(MOD_LIFTED_EXE, 0x0122, enabled);
    check_image(MOD_LIFTED_DLL, 0x0122, enabled);
    assert(void_vm_free(0x10000, 0, MEM_RELEASE_) && void_vm_available() == initial);
    assert(!lock_depth);
    assert(!munmap((void *)(uintptr_t)VOID_GUEST_BASE, VOID_GUEST_SPAN));
    printf("PASS production VM/PE/Win32 metadata: LAA=%d host-page=%u; high VAs, thunk/upper guards, overflow, rollback, source immutability\n", enabled, fake_page_size);
    return 0;
}
'''


def compile_and_run(project, memory_source=None):
    host = project / ("app/native/host" if project.name == "grief_syndrome" else "android/host")
    vm = (memory_source or host / "memory.c").read_text(encoding="utf-8")
    start = vm.index("#define PAGES")
    end = re.search(r"/\*\s*-+\s*heaps\s*\*/", vm).start()
    vm = re.sub(r"^#include .*\n", "", vm[start:end], flags=re.M)
    kernel = (host / "kernel32.c").read_text(encoding="utf-8")
    metadata = body(kernel, "WINAPI_EXPORT(K32, GlobalMemoryStatus,") + body(kernel, "WINAPI_EXPORT(K32, GetSystemInfo,")
    pe = body((host / "pe.c").read_text(encoding="utf-8"), "static int map_image(")
    call = 'map_image(&module, "synthetic fixture", image_base)'
    if "uint8_t *file" in pe[:pe.index("{")]:
        call = 'map_image(&module, "synthetic fixture", read_file("fixture", &(size_t){0}), sizeof fixture, image_base)'
    source = HARNESS.replace("/* PRODUCTION_VM */", vm).replace("/* PRODUCTION_MEMORY_INFO */", metadata)
    source = source.replace("/* PRODUCTION_MAP_IMAGE */", pe).replace("/* MAP_CALL */", call)
    out = project / "build/tests/large-address-runtime"
    out.mkdir(parents=True, exist_ok=True)
    (out / "probe.c").write_text(source, encoding="utf-8")
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    installation = Path(subprocess.check_output([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"], text=True).strip())
    msvc = sorted((installation / "VC/Tools/MSVC").iterdir())[-1]
    sdk = Path(r"C:\Program Files (x86)\Windows Kits\10")
    version = sorted((sdk / "Lib").iterdir())[-1].name
    compiler = msvc / "bin/Hostx64/x64/cl.exe"
    env = os.environ.copy()
    env["PATH"] = str(compiler.parent) + os.pathsep + env["PATH"]
    env["INCLUDE"] = ";".join(map(str, [msvc / "include", sdk / f"Include/{version}/ucrt", sdk / f"Include/{version}/shared", sdk / f"Include/{version}/um"]))
    env["LIB"] = ";".join(map(str, [msvc / "lib/x64", sdk / f"Lib/{version}/ucrt/x64", sdk / f"Lib/{version}/um/x64"]))
    compiled = subprocess.run([str(compiler), "/nologo", "/W3", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "probe.c", "/Fe:probe.exe"], cwd=out, env=env, capture_output=True, text=True)
    assert compiled.returncode == 0, compiled.stdout + compiled.stderr
    for enabled in (0, 1):
        for page_size in (4096, 16384):
            tested = subprocess.run([str(out / "probe.exe"), str(enabled), str(page_size)], cwd=out, capture_output=True, text=True, timeout=30)
            assert tested.returncode == 0, f"mode={enabled}, page={page_size}, exit={tested.returncode}\n" + tested.stdout + tested.stderr
            print(project.name + ": " + tested.stdout.strip())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--memory-source", type=Path, help="Read a saved production VM for negative controls; never replace the project source")
    args = parser.parse_args()
    compile_and_run(args.project.resolve(), args.memory_source)
