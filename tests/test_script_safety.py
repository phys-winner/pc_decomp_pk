"""Run actual host adapters and MessageBox policy using small native fixtures."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


MESSAGE_BOX = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
static char *texts[3];
static uint32_t g_cur_func, last_minimized = 1;
typedef struct { int show_state; } window_t;
static window_t window = {2};
static window_t *find_window(uint32_t id) { assert(id == 1); return &window; }
static int show_window(window_t *w, uint32_t command) {
    assert(command == 9); w->show_state = 1; return 0;
}
static char *copy_text(uint32_t id) {
    if (!texts[id]) return NULL;
    size_t n = strlen(texts[id]) + 1;
    char *s = malloc(n); memcpy(s, texts[id], n); return s;
}
#define void_astr_utf8 copy_text
#define void_wstr_utf8 copy_text
static void void_log(const char *fmt, ...) { (void)fmt; }
static jmp_buf stopped;
static uint32_t exit_code;
void void_process_exit(uint32_t code, int detach) {
    assert(!detach); exit_code = code; longjmp(stopped, 1);
}
@MESSAGE_BOX@
int main(void) {
    texts[1] = "Game.lua:700:Tick2\n\n Press Retry to Debug.";
    texts[2] = "Script Error";
    assert(message_box(1, 2, 0x50002, 0) == 5 && window.show_state == 1);
    assert(message_box(1, 2, 0x50002, 1) == 5);
    texts[2] = "Other";
    assert(message_box(1, 2, 2, 0) == 3);
    assert(message_box(1, 2, 0, 0) == 1);
    texts[1] = "Critical error: bad engine version or exe version; the game will not run";
    for (int wide = 0; wide < 2; ++wide) {
        if (!setjmp(stopped)) { message_box(1, 2, 0, wide); abort(); }
        assert(exit_code == 65);
    }
    puts("PASS Script Error Ignore and fatal version dialog stops without detach");
}
'''


def main():
    zig = shutil.which("zig")
    if not zig:
        raise SystemExit("zig is required")
    with tempfile.TemporaryDirectory(prefix="pk-script-safety-") as temp:
        folder = Path(temp)
        source = (ROOT / "android/host/user32.c").read_text(encoding="utf-8")
        message = folder / "message.c"
        message.write_text(MESSAGE_BOX.replace("@MESSAGE_BOX@", function(
            source, "static uint32_t message_box(")), encoding="utf-8")
        for i, c in enumerate([ROOT / "tests/test_script_safety.c", message]):
            exe = folder / f"test{i}.exe"
            subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-std=c11",
                            "-Wall", "-Wextra", str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
