"""Run lifted Lua pcall/throw/upvalue cleanup and real host longjmp on the PC.

Only the Lua function body, allocator, SEH-unwind imports and panic UI are
fixtures. The protected runner, MSVC setjmp/longjmp, pcall and cleanup are the
shipped C bodies, compiled with the shipped local-register macros.
"""
from pathlib import Path
import importlib.util
import shutil
import subprocess
import tempfile

from test_script_safety import function

ROOT = Path(__file__).resolve().parents[1]

WINDOW = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct {
    uint32_t hwnd, style, thread;
    int visible, show_state, restore_maximized, x, y, w, h;
    int normal_x, normal_y, normal_w, normal_h, min_x, min_y;
} window_t;
static __thread unsigned pk_script_reporting;
static uint32_t last_minimized, focus_window;
static unsigned geometry, activations;
#define WM_SHOWWINDOW 0x18
static void save_normal_position(window_t *w) {
    if (w->show_state == 1) {
        w->normal_x = w->x; w->normal_y = w->y; w->normal_w = w->w; w->normal_h = w->h;
    }
}
static void void_input_screen_size(int *w, int *h) { *w = 1280; *h = 720; }
static void send_message(uint32_t h, uint32_t m, uint32_t w, uint32_t l) { (void)h; (void)m; (void)w; (void)l; }
static void notify_geometry(window_t *w) { (void)w; ++geometry; }
static void activate(window_t *w) { (void)w; ++activations; }
static uint32_t top_level_window(uint32_t h) { return h; }
static uint32_t shown_top_level(void) { return 0; }
static window_t *find_window(uint32_t h) { (void)h; return NULL; }
@SHOW_WINDOW@
int main(void) {
    window_t w = {.hwnd=1, .visible=1, .show_state=1, .w=1280, .h=720, .min_x=-1, .min_y=-1};
    window_t before = w;
    pk_script_reporting = 1;
    for (unsigned i = 0; i < 10000; ++i) assert(show_window(&w, 6) == 1);
    assert(!memcmp(&w, &before, sizeof w) && !geometry && !activations && !last_minimized);
    pk_script_reporting = 0;
    assert(show_window(&w, 6) == 1 && w.show_state == 2 && !w.w && !w.h);
    assert(geometry == 1 && last_minimized == 1);
    assert(show_window(&w, 9) == 1 && w.w == 1280 && w.h == 720 && w.show_state == 1);
    assert(geometry == 2 && activations == 1);
    puts("PASS Script Error reporter avoids resize/activation; ordinary minimize/restore retains placement");
}
'''


def main():
    zig = shutil.which("zig")
    if not zig:
        raise SystemExit("zig is required")
    spec = importlib.util.spec_from_file_location("recovery", ROOT / "tools/script_recovery.py")
    recovery = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(recovery)
    for symbol in recovery.ENTRIES:
        sample = b"void " + symbol + b"(void) {}"
        wrapped = recovery.rewrite(sample)
        assert wrapped != sample and recovery.rewrite(wrapped) == wrapped
    runtime = (ROOT / "android/runtime/recomp_types.h").read_text()
    runtime = runtime.replace('#error "This header is the ARM64 runtime model; x86 builds use native/recomp_types.h"', '')
    host = (ROOT / "android/host/host.h").read_text()
    regs = host[host.index("typedef struct void_regs {"):host.index("} void_regs;") + len("} void_regs;")]
    prototypes = "\n".join("void sub_" + name + "(void);" for name in (
        "1014F010", "1014E490", "1014E3C0", "1014EF20", "1014F830", "101505A0",
        "10288344", "102883C0", "1014E450", "101485F0", "10148610", "1014EBE0",
        "1014E5C0", "10157D90", "10287C64", "10286CEC", "10292617", "10286D2E", "10286DC2"))
    common = '''
extern unsigned char test_memory[];
#define VOID_GUEST_BASE ((uintptr_t)test_memory)
#include "runtime.h"
#undef ADDR
#define ADDR(va) ((uintptr_t)(test_memory + ((uint32_t)(va) & 0xFFFFF)))
#define GPTR(va) ((void *)ADDR(va))
''' + regs + '''
extern recomp_ehframe_t *g_eh_frames;
extern uint32_t g_eh_obj, g_eh_info;
void void_log(const char *fmt, ...);
void void_fatal(const char *fmt, ...);
void void_lift_trap(uint32_t va, const char *why);
int void_vm_writable(uint32_t address, uint32_t size);
void void_regs_save(void_regs *r);
void void_regs_load(const void_regs *r);
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int pops);
char *void_path_to_host(const char *path);
''' + prototypes
    lifted = '#define RECOMP_GENERATED_CODE\n#define RECOMP_LOCAL_REGS\n#include "common.h"\n'
    for source, names in (
        ("0047", ("1014F010", "1014E490", "1014E3C0", "1014EF20", "1014F830", "101505A0", "1014E450")),
        ("0090", ("10288344", "102883C0")),
        ("0045", ("10148610",)),
    ):
        text = (ROOT / f"generated/engine/functions_{source}.c").read_text()
        for name in names:
            lifted += function(text, "void sub_" + name + "(void) {") + "\n"
    lifted = recovery.rewrite(lifted.encode()).decode()
    eh = (ROOT / "android/host/eh.c").read_text()
    eh = ("static __thread unsigned guest_jmp_count;\n" +
          eh[eh.index("static __thread guest_jmp_context guest_jmp_contexts"):eh.index('RAW_EXPORT("msvcrt.dll", _setjmp3)')])
    core = (ROOT / "android/host/core.c").read_text()
    globals_ = core[core.index("VOID_HIDDEN recomp_gpr_file"):core.index("int void_verbose;")]
    impl = ('#include "common.h"\n#include <assert.h>\n#include <stdarg.h>\n' + globals_ +
            '\nrecomp_ehframe_t *g_eh_frames;\nuint32_t g_eh_obj, g_eh_info;\n' +
            function(core, "void void_regs_save(") + "\n" + function(core, "void void_regs_load(") +
            '\n#include "' + (ROOT / 'android/host/pk_script_recovery.h').as_posix() + '"\n' + eh)
    threads = (ROOT / "android/host/threads.c").read_text()
    impl += function(threads, "uint32_t void_call_guest(")
    impl += '\n#include "' + (ROOT / 'tests/test_script_recovery.c').as_posix() + '"\n'
    with tempfile.TemporaryDirectory(prefix="pk-lua-recovery-") as temp:
        folder = Path(temp)
        (folder / "instruction_math.h").write_bytes((ROOT / "android/runtime/instruction_math.h").read_bytes())
        for name, text in (("runtime.h", runtime), ("common.h", common), ("lifted.c", lifted), ("fixture.c", impl)):
            (folder / name).write_text(text, encoding="utf-8")
        for opt in ("-O0", "-O2"):
            exe = folder / "recovery.exe"
            subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-std=gnu11", opt,
                            "-DRECOMP_X87_WINDOW", "-fno-strict-aliasing", "-fwrapv", "-Wno-unused-variable", "-Wno-unused-function",
                            str(folder / "lifted.c"), str(folder / "fixture.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
        user32 = (ROOT / "android/host/user32.c").read_text()
        source = folder / "window.c"
        source.write_text(WINDOW.replace("@SHOW_WINDOW@", function(user32, "static uint32_t show_window(")))
        exe = folder / "window.exe"
        subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-std=gnu11", "-O2",
                        str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS lifted recovery at O0 and O2; nested calls retain original path")


if __name__ == "__main__":
    main()
