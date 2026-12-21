"""Failure-injected host tests of the production GL/frame synchronization code."""
from pathlib import Path
from test_review_fixes import compile_c

ROOT=Path(__file__).resolve().parents[1]

def test_gles_frame_sync_failures():
    source=(ROOT/'android/render/pkr_gles.c').read_text(encoding='utf-8')
    span=source[source.index('static int sync_complete('):source.index('/* QA (debug.pk.census):')]
    template=(ROOT/'tests/ReviewGlesSync.c').read_text(encoding='utf-8')
    compile_c(template.replace('__FRAMES__',span),'gles-sync-failure')
    suspended=source[source.index('if (G.surface == EGL_NO_SURFACE) {',source.index('static void gl_present(')):]
    assert suspended.index('glBindFramebuffer(GL_FRAMEBUFFER, 0)') < suspended.index('frames_close()')

def test_gles_thread_sync_failures():
    source=(ROOT/'android/render/pkr_glthread.h').read_text(encoding='utf-8')
    span=source[source.index('static int glt_fence_slot('):source.index('/* ---- queries:')]
    template=(ROOT/'tests/ReviewGlesThreadSync.c').read_text(encoding='utf-8')
    compile_c(template.replace('__THREAD_FENCES__',span),'gles-thread-sync-failure')

def block(source, marker):
    start=source.index(marker)
    return source[start:source.index('\n}',start)+2]

def test_gles_dynamic_aa_versions():
    source=(ROOT/'android/render/pkr_gles.c').read_text(encoding='utf-8')
    types=source[source.index('typedef struct gl_buf_version'):source.index('typedef struct gl_stage')]
    template=(ROOT/'tests/ReviewGlesBuffer.c').read_text(encoding='utf-8')
    for name,value in [('__BUFFER_TYPES__',types),('__BUFFER_NEW__',block(source,'static int buf_version_new(')),
                       ('__BUFFER_RETIRE__',block(source,'static void buf_retire_extra(')),
                       ('__BUFFER_UPDATE__',block(source,'static void gl_buf_update('))]:
        template=template.replace(name,value)
    compile_c(template,'gles-aa-buffer-versions')
    draw=block(source,'static void gl_draw(')
    assert 'if (!upload_blocks(blocks, sizes)) return;' in draw
    assert 'if (g->invalid) return;' in draw
    assert 'if (g->invalid) return 0;' in block(source,'static int setup_vertices(')
