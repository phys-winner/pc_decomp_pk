"""Exercise the GLES history allocator with one transient FBO failure."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def source_block(source, start, end):
    first = source.index(start)
    last = source.index(end, first) + len(end)
    return source[first:last]


def run(source):
    history = source_block(source, "typedef struct gl_hit_history {", "} gl_hit_history;")
    destroy = source_block(source, "static void gl_hit_history_destroy(", "\n}")
    prepare = source_block(source, "static int gl_hit_history_prepare(", "\n}")
    harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef unsigned GLuint;
typedef int GLsizei;
enum { GL_TEXTURE_2D, GL_RGBA8, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_COMPLETE };
static struct { GLuint cur_fbo; } G;
static GLuint last_name;
static int checked, deleted_fbos, deleted_images;

static void gen_names(int count, GLuint *names)
{
    for (int i = 0; i < count; ++i) names[i] = ++last_name;
}

static int check_fbo(void)
{
    ++checked;
    return checked == 2 ? 0 : GL_FRAMEBUFFER_COMPLETE;
}

#define glGenTextures gen_names
#define glGenFramebuffers gen_names
#define glCheckFramebufferStatus(target) check_fbo()
#define glDeleteFramebuffers(count, names) (deleted_fbos += (count))
#define glDeleteTextures(count, names) (deleted_images += (count))
#define glTexStorage2D(...) ((void)0)
#define bind_unit_texture(...) ((void)0)
#define glBindFramebuffer(...) ((void)0)
#define glFramebufferTexture2D(...) ((void)0)
#define forget_texture(...) ((void)0)
#define LOGGL(...) ((void)0)
'''
    checks = r'''
int main(void)
{
    gl_hit_history history = {0};
    assert(!gl_hit_history_prepare(&history, 320, 180));
    assert(checked == 2 && deleted_fbos == 2 && deleted_images == 2);
    assert(!history.fbo[0] && !history.fbo[1] && !history.image[0] && !history.image[1]);
    assert(G.cur_fbo == (GLuint)-1);

    assert(gl_hit_history_prepare(&history, 320, 180));
    assert(history.w == 320 && history.h == 180 && history.fbo[0] && history.fbo[1]);
    assert(checked == 4 && last_name == 8);
    assert(gl_hit_history_prepare(&history, 320, 180));
    assert(checked == 4 && last_name == 8);
    puts("PASS: GLES history retries failed FBO setup at the same size and caches successful setup");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="pk-gles-hit-history-") as temporary:
        work = Path(temporary)
        c_file = work / "test_gles_hit_history.c"
        c_file.write_text("\n".join((harness, history, destroy, prepare, checks)), encoding="utf-8")
        if os.name == "nt":
            sys.path.insert(0, str(ROOT))
            from tools.build_shaders import CLANG_CL, host_environment

            env, linker = host_environment()
            obj = work / "test_gles_hit_history.obj"
            exe = work / "test_gles_hit_history.exe"
            subprocess.run([str(CLANG_CL), "/nologo", "/std:c11", "/W4", "/WX", "/c", str(c_file),
                            "/Fo" + str(obj)], cwd=work, env=env, check=True)
            subprocess.run([str(linker), "/nologo", str(obj), "/OUT:" + str(exe)], cwd=work, env=env, check=True)
        else:
            exe = work / "test_gles_hit_history"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", str(c_file),
                            "-o", str(exe)], cwd=work, check=True)
        subprocess.run([str(exe)], cwd=work, check=True)


if __name__ == "__main__":
    run((ROOT / "android/render/pkr_gles.c").read_text(encoding="utf-8"))
