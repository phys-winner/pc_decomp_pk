"""Exercise real CreateThread's failure cleanup with pthread_create fault injection."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


HARNESS = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define STATIC_TLS_MODULES 2
#define GUEST_STACK_DEFAULT 4096
#define HOST_STACK_SIZE (1u << 20)
#define VOID_OBJ_THREAD 1
#define ERROR_NOT_ENOUGH_MEMORY_ 8
#define WINAPI_EXPORT(lib, name, n) uint32_t name##_impl(void)
#define VLOG(...) ((void)0)
typedef struct void_object {
    void *data;
    int refs;
    void (*destroy)(struct void_object *);
} void_object;
typedef struct void_thread {
    struct void_thread *next_thread;
    uint32_t tls_alloc[STATIC_TLS_MODULES], static_tls, stack_lo, stack_hi, tib;
    uint32_t start, param, id;
    int guest_owned, exited, suspended;
    pthread_cond_t cs_cond_self;
    pthread_t pt;
    void_object *object;
} void_thread;
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t handle_lock = PTHREAD_MUTEX_INITIALIZER;
static void_thread *all_threads;
static void_object *current_object;
static int vm_frees, heap_frees, tls_frees, error_code, cond_destroys;
static uint32_t args[6];
#define ARG(i) args[i]
#define MEM32(i) args[0]
static void tracked_free(void *p) { ++heap_frees; free(p); }
#define free(p) tracked_free(p)
static int tracked_cond_destroy(pthread_cond_t *p) { ++cond_destroys; return pthread_cond_destroy(p); }
#define pthread_cond_destroy(p) tracked_cond_destroy(p)
static void void_gfree(uint32_t p) { if (p) ++tls_frees; }
static int void_vm_free(uint32_t p, uint32_t sz, uint32_t type) {
    assert(p && !sz && type == 0x8000u); ++vm_frees; return 1;
}
static void_thread *thread_new(uint32_t sz) {
    (void)sz;
    void_thread *t = calloc(1, sizeof *t);
    assert(t && !pthread_cond_init(&t->cs_cond_self, NULL));
    t->id = 0x104; t->stack_lo = 1; t->stack_hi = 2; t->tib = 3;
    t->static_tls = 4; t->tls_alloc[0] = 5; t->tls_alloc[1] = 6;
    t->next_thread = all_threads; all_threads = t; return t;
}
static void_object *void_object_new(int kind, size_t extra) {
    assert(kind == VOID_OBJ_THREAD && !extra);
    return calloc(1, sizeof(void_object));
}
static uint32_t void_handle_new(void_object *o) { current_object = o; return 0x1004; }
static void void_set_last_error(int e) { error_code = e; }
static void *thread_main(void *p) { return p; }
static int fail_create(pthread_t *a, const pthread_attr_t *b, void *(*c)(void *), void *d) {
    (void)a; (void)b; (void)c; (void)d; return 1;
}
#define pthread_create fail_create
@RELEASE_OBJECT@
static int void_handle_close(uint32_t h) {
    assert(h == 0x1004 && current_object);
    void_object *o = current_object; current_object = NULL; void_object_release(o); return 1;
}
@RELEASE_GUEST@
@DESTROY_OBJECT@
@CREATE_THREAD@
int main(void) {
    assert(CreateThread_impl() == 0);
    assert(error_code == ERROR_NOT_ENOUGH_MEMORY_);
    assert(!all_threads && !current_object);
    assert(vm_frees == 2 && tls_frees == 3);
    assert(cond_destroys == 1 && heap_frees == 2);
    puts("PASS CreateThread failure frees guest stack, TLS and both object references");
    return 0;
}
"""


def main():
    source = (ROOT / "android/host/threads.c").read_text(encoding="utf-8")
    program = HARNESS
    for marker, signature in (
        ("@RELEASE_OBJECT@", "void void_object_release(void_object *o)"),
        ("@RELEASE_GUEST@", "static void thread_release_guest(void_thread *t)"),
        ("@DESTROY_OBJECT@", "static void thread_object_destroy(void_object *o)"),
        ("@CREATE_THREAD@", "WINAPI_EXPORT(K32, CreateThread, 6)"),
    ):
        program = program.replace(marker, function(source, signature))
    zig = shutil.which("zig")
    if not zig:
        raise SystemExit("zig is required")
    with tempfile.TemporaryDirectory(prefix="pk-thread-failure-") as temp:
        c, exe = Path(temp) / "test.c", Path(temp) / "test.exe"
        c.write_text(program, encoding="utf-8")
        subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-std=c11",
                        "-pthread", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
