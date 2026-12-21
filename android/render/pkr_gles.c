/* OpenGL ES 3.1+ backend of the native renderer. GL runs on the game's render
 * thread (the thread that calls the device slots); the context is created at
 * SetMode on the current Android window and follows window changes at present.
 * The back buffer is a texture rendered top-down like every target (pkr_internal.h);
 * the present blit flips it once into the window with the aspect kept. */
#define _GNU_SOURCE   /* cpu_set_t for the GL thread (pkr_glthread.h) */
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "../host/host.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <android/native_window.h>
#include <stdlib.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include "pkr_glthread.h"

extern void *void_android_window_acquire(uint32_t *serial, int wait);
extern void void_android_window_release(void *snapshot);
extern void *void_android_window_current(uint32_t *serial, int wait);
extern void void_android_window_ack(uint32_t serial);
uint32_t pkr_shader_pack_constants(const pkr_shader *s, const pkr_state *st, uint8_t *out, uint32_t cap);
int pkr_shader_attribute(const pkr_shader *vs, int index, int *usage, int *usage_index);
int pkr_shader_attribute_count(const pkr_shader *vs);

/* A 2D render target the game clears and redraws every frame (the 28 shadow maps of a
 * max-preset level, bloom) keeps up to GL_RT_VERSIONS textures: a clear of the whole target
 * starts the frame's drawing on a copy the GPU no longer reads. With one texture, Mali's
 * driver blocked glClear until the previous frame's passes sampling it had run (half of the
 * GL thread's time on Oriental Castle at max, CPU and GPU in turn instead of overlapped). */
enum { GL_RT_VERSIONS = 3 };
typedef struct gl_tex {
    GLuint name, rb;              /* texture, or a renderbuffer for depth surfaces */
    GLenum target, internal, format, type;
    int compressed;
    int rt;                       /* a 2D colour render target: may take versions */
    GLsizei w, h;
    GLint swizzle[4];
    GLuint ver[GL_RT_VERSIONS];   /* ver[0] is the first name; 0: not made yet */
    uint64_t ver_used[GL_RT_VERSIONS];
    uint64_t renamed;             /* frame serial of the last switch */
    uint8_t cur;
} gl_tex;

/* A dynamic buffer keeps up to GL_BUF_VERSIONS persistently mapped copies (as the
 * Vulkan backend does): a no-overwrite lock writes in place, a discard of a copy the
 * GPU may still read moves to one it no longer reads. glBufferSubData into a buffer
 * in flight made Mali drivers copy the whole buffer per call (thousands per frame
 * in text-heavy menus: 1.2 fps on a Mali-G715). */
enum { GL_BUF_VERSIONS = 8, GL_BUF_AA_VERSIONS = 64, GL_BUF_AA_EXTRA_BYTES = 64u << 20 };
typedef struct gl_buf_version { GLuint name; uint8_t *map; uint64_t used; } gl_buf_version;
typedef struct gl_buf {
    GLuint name;                  /* the current version's buffer */
    GLenum target;
    uint32_t size;
    int persistent, cur, count, invalid;
    uint32_t pass_id, pass_uses;  /* draws' uses of a persistent buffer since the last flush (see dyn_use) */
    gl_buf_version v[GL_BUF_AA_VERSIONS];
    struct gl_buf *next;
} gl_buf;

typedef struct gl_stage {
    int pixel;
    uint32_t shader_id;           /* game shader id; 0: the fixed-function shader with `ff` */
    uint64_t variant;             /* the variant constants (input decoding, alpha test, fog) */
    uint8_t ff[96];
    uint32_t ff_hash;             /* pkr_ff_key's hash of `ff` (fixed function only) */
    GLuint name;
    uint32_t uid;
    pkr_shader *shader;
    struct gl_stage *next;        /* every stage (destruction) */
    struct gl_stage *hnext;       /* the stage's lookup bucket */
} gl_stage;
#define GL_STAGE_BUCKETS 1024u

typedef struct gl_program {
    uint32_t vs_uid, ps_uid;
    GLuint name;
    int attr_count;
    int8_t attr_loc[16];
    uint8_t attr_usage[16], attr_index[16];
    const pkr_shader *vs, *ps;    /* shader halves (NULL: generated) */
    uint32_t ps_samplers;          /* sampler registers the pixel half reads */
    struct gl_program *next;
} gl_program;

typedef struct gl_query { GLuint name; } gl_query;

typedef struct gl_hit_history {
    GLuint image[2], fbo[2];
    uint32_t w, h;
} gl_hit_history;

enum { GL_GAMMA_LUT_UNIT = 27 };
enum { GL_HIT_IMAGE_UNIT = 28, GL_HIT_PREVIOUS_UNIT = 29 };

enum { RING_CHUNKS = 16, RING_CHUNK = 1u << 20, RING_SPLIT = 256, RING_MAX = 768 };

typedef struct gl_state {
    EGLDisplay display;
    EGLContext context;
    EGLSurface surface, pbuffer;
    EGLConfig config;
    ANativeWindow *window;
    uint32_t window_serial;
    int gles_minor;
    int has_base_vertex, has_copy_image, has_msrtt, has_aniso;
    PFNGLCOPYIMAGESUBDATAEXTPROC copy_image;   /* core (3.2) or GL_EXT_copy_image (3.1) */
    float max_aniso;
    PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC fb_tex_ms;
    PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC rb_ms;
    PFNEGLPRESENTATIONTIMEANDROIDPROC presentation_time;
    uint64_t present_target_ns;
    int swap_applied;
    /* back buffer */
    GLuint bb_tex, bb_depth;
    uint32_t bb_w, bb_h;          /* physical size (logical * render scale) */
    GLuint ui_tex, ui_depth;      /* the interface buffer at the logical size (render scale < 100%) */
    struct {
        gl_hit_history history[2];   /* scene and promoted interface target */
        GLuint program[2], sampler, vao;
        GLint params[2];
        int ready;
    } hit;
    /* FSR1: programs, uniform locations, intermediates (world EASU, interface EASU, interface RCAS) */
    GLuint fsr_prog[2];
    GLint fsr_loc[2][5];
    int fsr_ready;
    GLuint fsr_tex[3];
    uint32_t fsr_w[3], fsr_h[3];
    GLuint gamma_program, gamma_vao, gamma_tex, gamma_sampler[2];
    uint32_t gamma_generation;
    int gamma_ready;
    GLuint present_read_fbo;
    /* caches */
    gl_stage *stages;
    gl_stage *stage_buckets[GL_STAGE_BUCKETS];
    gl_program *programs[256];
    uint32_t next_uid;
    struct { uint64_t key; GLuint name; } samplers[256];
    int sampler_count;
    struct { GLuint color; uint32_t face; GLuint depth_tex, depth_rb; GLuint fbo; uint32_t samples; uint64_t stamp; } fbos[192];
    uint64_t fbo_clock;
    int fbo_count;
    /* uniform ring: written through a persistent mapping (or unsynchronized
     * maps); a fence per chunk keeps the CPU off data the GPU still reads */
    GLuint ring;
    uint32_t ring_size, ring_used, ring_align;   /* ring_used: offset inside the current chunk */
    uint8_t *ring_ptr;
    uint32_t ring_chunk;           /* the chunk being written */
    uint32_t ring_chunks, ring_chunk_size;
    /* Every chunk is its own buffer object: Mali's driver keeps a list per buffer object
     * that grows by an entry per draw reading it until the next flush and walks it on
     * every draw; one 16 MiB ring made the 1900th draw of a pass cost 10 us instead of 4
     * (Redmi Note 8 Pro, Mali-G76 r26p0, 2026-11-25). QA: debug.pk.glexp bit 4 = one buffer. */
    GLuint ring_name[RING_MAX];
    GLintptr ring_base[RING_MAX];
    uint8_t *ring_map[RING_MAX];
    GLsync ring_fence[RING_MAX];
    uint64_t ring_frame[RING_MAX]; /* last frame that retired each chunk */
    uint8_t ring_deferred[RING_MAX];
    int ring_frame_retirement;
    /* frame fences: serial `frame` is being recorded; `completed` is the newest finished */
    PFNGLBUFFERSTORAGEEXTPROC buffer_storage;
    uint64_t frame, completed;
    int sync_failed, sync_failure_logged, ring_limit_logged, uniform_failure_logged;
    GLsync frame_fence[8];
    uint64_t frame_fence_serial[8];
    uint32_t buf_renames, buf_waits, rt_renames, rt_waits;
    gl_buf *buffers;
    uint64_t buf_extra_bytes;
    int buf_limit_logged;
    /* the raster state last applied (valid while raster_valid) */
    uint32_t raster_cache[40];
    uint8_t last_block[4][4096];
    uint32_t last_block_size[4];
    GLintptr last_block_offset[4];
    /* current GL state */
    GLuint cur_program, cur_fbo, cur_ebo;
    int cur_fb_samples;
    /* dynamic buffers read by many draws of a pass: a flush every flush_uses uses (see dyn_use) */
    int is_mali, flush_pending;
    uint32_t pass_id, flush_uses;
    GLuint flush_fbo;
    uint64_t dyn_flushes;
    uint32_t enabled_attribs;
    /* vertex input (GLES 3.1 attribute formats and bindings): per attribute its format and binding
     * (= the stream), per stream the buffer bound to it; valid while its `set` is 1 */
    struct { GLint size; GLenum type; GLboolean norm; GLuint relative, binding; int set; } attr[16];
    struct { GLuint buf; GLintptr offset; GLsizei stride; int set; } vb[8];
    GLuint tex_unit[32]; GLenum tex_target[32]; GLuint sampler_unit[32];
    GLuint active_unit;           /* glActiveTexture's unit (GL's initial one is 0) */
    GLuint vao;
    uint64_t raster_key;
    int raster_valid;
    int dummy_ready;
    GLuint dummy[3];               /* 2D, cube, 3D black (0,0,0,1) */
    uint32_t target_w, target_h;  /* the bound target, logical */
    float target_scale;           /* physical / logical (back buffer only) */
    int target_is_bb;
} gl_state;

static gl_state G;

#define LOGGL(...) void_log("[pkr-gl] " __VA_ARGS__)

/* QA bloom-chain probe (debug.pk.bloomlog=1, read once at init): per-frame luma of the bloom source copy and of the
 * last 512x512 target, state of the composite draw, a ring of the draws from CopyBackBuffer to present. Off: one branch. */
typedef struct { uint8_t kind; GLuint prog, tgt, tex; uint32_t ps_hash, vs_hash, tw, th, blend, bsrc, bdst; float c[4][4]; } bl_draw;
static struct {
    int on;
    GLuint fbo, tex;
    uint64_t frame;
    int src_valid; float src_mean, src_max;
    int t1_valid; float t1_mean, t1_max;
    uint32_t passes;
    GLuint last_rt;
    int comp_valid; uint32_t comp_n;
    char comp[256];
    float prev_src, prev_t1; int prev_valid;
    float s_min[2], s_sum[2], s_max[2]; uint32_t s_n;   /* [0] src, [1] t1 */
    bl_draw ring[64]; uint32_t ring_n;
    uint64_t jump_t0; uint32_t jump_n;
    uint32_t first_frames;
} BL;

static void gl_check(const char *where)
{
    if (!glt_direct()) { glt_check(where); return; }
    GLenum e = glGetError();
    if (e) {
        static int n;
        if (n++ < 40) LOGGL("GL error %04X at %s", e, where);
    }
}

static void gl_hit_release_targets(void);

/* ------------------------------------------------------------- EGL */
static int make_surface(void)
{
    uint32_t serial = 0;
    ANativeWindow *window = (ANativeWindow *)void_android_window_current(&serial, 0);
    if (G.surface != EGL_NO_SURFACE) {
        eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
        eglDestroySurface(G.display, G.surface);
        G.surface = EGL_NO_SURFACE;
    }
    if (G.window) { void_android_window_release(G.window); G.window = NULL; }
    G.window_serial = serial;
    if (window) {
        ANativeWindow_acquire(window);
        G.window = window;
        G.surface = eglCreateWindowSurface(G.display, G.config, (EGLNativeWindowType)window, NULL);
        if (G.surface == EGL_NO_SURFACE || !eglMakeCurrent(G.display, G.surface, G.surface, G.context)) {
            EGLint error = eglGetError();
            if (error == EGL_CONTEXT_LOST) pkr_renderer_lost("eglMakeCurrent: EGL_CONTEXT_LOST (0x300E)");
            LOGGL("window surface failed %04X", error);
            pkr_fail_note("OpenGL ES: %s failed (EGL error 0x%04X)", G.surface == EGL_NO_SURFACE ? "eglCreateWindowSurface" : "eglMakeCurrent",
                error);
            if (G.surface != EGL_NO_SURFACE) eglDestroySurface(G.display, G.surface);
            G.surface = EGL_NO_SURFACE;
            eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
        } else LOGGL("presenting into window %ux%u (serial %u)", ANativeWindow_getWidth(window), ANativeWindow_getHeight(window), serial);
        G.swap_applied = -1;
    } else eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
    void_android_window_ack(serial);
    G.cur_fbo = (GLuint)-1;
    atomic_store(&Q.surf_w, 0);      /* the GL thread's size answer belonged to the old surface */
    atomic_store(&Q.surf_h, 0);
    return G.surface != EGL_NO_SURFACE;
}

/* The window make_surface took is still the activity's (a surface that failed for a window already replaced or
   gone is no renderer failure: the next one is taken up). */
static int window_still_current(void)
{
    uint32_t serial = 0;
    void *current = void_android_window_current(&serial, 0);
    return current && G.window && serial == G.window_serial;
}

static void follow_window(void)
{
    uint32_t serial = 0;
    (void)void_android_window_current(&serial, 0);
    if (serial != G.window_serial) make_surface();
}

static int has_ext(const char *name)
{
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && !strcmp(e, name)) return 1;
    }
    return 0;
}

static int gl_init(pkr_device *d)
{
    memset(&G, 0, sizeof G);
    glt_start();
    G.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (G.display == EGL_NO_DISPLAY || !eglInitialize(G.display, NULL, NULL)) {
        LOGGL("eglInitialize failed");
        pkr_fail_note("OpenGL ES: %s failed (EGL error 0x%04X)", G.display == EGL_NO_DISPLAY ? "eglGetDisplay" : "eglInitialize", eglGetError());
        return 0;
    }
    const EGLint attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_NONE };
    EGLint n = 0;
    if (!eglChooseConfig(G.display, attrs, &G.config, 1, &n) || n < 1) {
        LOGGL("no EGL config");
        pkr_fail_note("OpenGL ES: no OpenGL ES 3 window config (eglChooseConfig)");
        return 0;
    }
    /* OpenGL ES 3.2 where the driver has it, else 3.1: the port's minimum (programs are GLSL ES 3.10,
     * base vertex and image copies have 3.1 paths). debug.pk.gles=3.1 asks for 3.1 only and takes the
     * 3.1 paths on a 3.2 device, a check of the minimum. */
    char gles_prop[PROP_VALUE_MAX] = "";
    __system_property_get("debug.pk.gles", gles_prop);
    int top_minor = !strcmp(gles_prop, "3.1") ? 1 : 2;
    if (top_minor == 1) LOGGL("debug.pk.gles=3.1: OpenGL ES 3.1 paths");
    for (int minor = top_minor; minor >= 1 && !G.context; --minor) {
        const EGLint ctx[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE };
        G.context = eglCreateContext(G.display, G.config, EGL_NO_CONTEXT, ctx);
        if (G.context) G.gles_minor = minor;
    }
    if (!G.context) {
        EGLint error = eglGetError();
        LOGGL("OpenGL ES 3.1 context failed %04X", error);
        pkr_fail_note("OpenGL ES: eglCreateContext for OpenGL ES 3.1 failed (EGL error 0x%04X)", error);
        return 0;
    }
    const EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    G.pbuffer = eglCreatePbufferSurface(G.display, G.config, pb);
    G.surface = EGL_NO_SURFACE;
    eglMakeCurrent(G.display, G.pbuffer, G.pbuffer, G.context);
    uint32_t serial = 0;
    void *w = void_android_window_acquire(&serial, 1);   /* waits for the first window */
    void_android_window_release(w);
    /* The first window's surface: without it nothing can be shown (a window gone again meanwhile is no failure). */
    if (!make_surface() && window_still_current()) return 0;
    LOGGL("%s / %s / %s", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    G.has_base_vertex = G.gles_minor >= 2;
    {
        const char *renderer = (const char *)glGetString(GL_RENDERER);
        G.is_mali = renderer && strstr(renderer, "Mali") != NULL;
        char v[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.glflush", v);   /* uses of one dynamic buffer between flushes, 0 = never */
        G.flush_uses = v[0] ? (uint32_t)strtoul(v, NULL, 0) : G.is_mali ? 512u : 0u;
        char bv[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.bloomlog", bv);
        BL.on = bv[0] && bv[0] != '0';
        if (BL.on) LOGGL("QA: debug.pk.bloomlog on");
        if (G.flush_uses) LOGGL("a flush every %u uses of one dynamic buffer in a pass%s", G.flush_uses, v[0] ? " (debug.pk.glflush)" : " (Mali)");
    }
    /* glCopyImageSubData is core in 3.2; a 3.1 context takes the extension's own entry point (the
     * core name of libGLESv3 need not dispatch on a 3.1 driver). */
    G.copy_image = G.gles_minor >= 2 ? (PFNGLCOPYIMAGESUBDATAEXTPROC)glCopyImageSubData :
        has_ext("GL_EXT_copy_image") ? (PFNGLCOPYIMAGESUBDATAEXTPROC)eglGetProcAddress("glCopyImageSubDataEXT") : NULL;
    G.has_copy_image = G.copy_image != NULL;
    G.has_msrtt = has_ext("GL_EXT_multisampled_render_to_texture");
    if (G.has_msrtt) {
        G.fb_tex_ms = (PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
        G.rb_ms = (PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
        G.has_msrtt = G.fb_tex_ms && G.rb_ms;
    }
    /* Each DXT format on its own: some drivers expose DXT1 only (GL_EXT_texture_compression_dxt1,
     * e.g. PowerVR), so DXT1 stays original there while DXT3/5 take the cache or the decoder. */
    int s3tc = has_ext("GL_EXT_texture_compression_s3tc");
    d->bc_formats = (s3tc || has_ext("GL_EXT_texture_compression_dxt1") ? PKR_BC1 : 0) |
        (s3tc || has_ext("GL_ANGLE_texture_compression_dxt3") ? PKR_BC2 : 0) |
        (s3tc || has_ext("GL_ANGLE_texture_compression_dxt5") ? PKR_BC3 : 0);
    /* ETC2 and EAC are core in OpenGL ES 3.0; ASTC LDR is an extension (core only with the 3.2 extension pack). */
    d->cache_etc2 = 1;
    d->cache_astc = has_ext("GL_KHR_texture_compression_astc_ldr") || has_ext("GL_OES_texture_compression_astc");
    G.has_aniso = has_ext("GL_EXT_texture_filter_anisotropic");
    G.max_aniso = 1;
    if (G.has_aniso) glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &G.max_aniso);
    d->max_anisotropy = G.max_aniso >= 16 ? 16 : (uint32_t)G.max_aniso;
    const char *egl_ext = eglQueryString(G.display, EGL_EXTENSIONS);
    if (egl_ext && strstr(egl_ext, "EGL_ANDROID_presentation_time"))
        G.presentation_time = (PFNEGLPRESENTATIONTIMEANDROIDPROC)eglGetProcAddress("eglPresentationTimeANDROID");
    GLint align = 256;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
    G.ring_align = align > 0 ? (uint32_t)align : 256;
    PFNGLBUFFERSTORAGEEXTPROC buffer_storage = has_ext("GL_EXT_buffer_storage") ?
        (PFNGLBUFFERSTORAGEEXTPROC)eglGetProcAddress("glBufferStorageEXT") : NULL;
    G.buffer_storage = buffer_storage;
    G.frame = 1;
    int split = !(Q.exp & 4);
    G.ring_chunks = split ? RING_SPLIT : RING_CHUNKS;
    G.ring_chunk_size = split ? (RING_CHUNKS * RING_CHUNK) / RING_SPLIT : RING_CHUNK;
    G.ring_size = split ? G.ring_chunk_size : RING_CHUNKS * RING_CHUNK;   /* the size of one buffer object */
    for (uint32_t c = 0; c < (split ? G.ring_chunks : 1u); ++c) {
        GLuint name = 0;
        uint8_t *ptr = NULL;
        glGenBuffers(1, &name);
        glBindBuffer(GL_UNIFORM_BUFFER, name);
        if (buffer_storage) {
            const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
            glt_buffer_storage(buffer_storage, GL_UNIFORM_BUFFER, G.ring_size, NULL, flags);
            ptr = (uint8_t *)glMapBufferRange(GL_UNIFORM_BUFFER, 0, G.ring_size, flags);
            if (!ptr) {
                glDeleteBuffers(1, &name);
                glGenBuffers(1, &name);
                glBindBuffer(GL_UNIFORM_BUFFER, name);
            }
        }
        if (!ptr) glBufferData(GL_UNIFORM_BUFFER, G.ring_size, NULL, GL_DYNAMIC_DRAW);
        if (c == 0) { G.ring = name; G.ring_ptr = ptr; }
        G.ring_name[c] = name; G.ring_base[c] = 0; G.ring_map[c] = ptr;
    }
    if (!split)
        for (uint32_t c = 0; c < G.ring_chunks; ++c) {
            G.ring_name[c] = G.ring;
            G.ring_base[c] = (GLintptr)c * G.ring_chunk_size;
            G.ring_map[c] = G.ring_ptr ? G.ring_ptr + G.ring_base[c] : NULL;
        }
    LOGGL("uniform ring: %u buffer object%s of %u KiB%s", split ? G.ring_chunks : 1u, split ? "s" : "",
          (split ? G.ring_chunk_size : G.ring_size) >> 10, split ? "" : " (QA: debug.pk.glexp bit 4)");
    glGenVertexArrays(1, &G.vao);
    glBindVertexArray(G.vao);
    G.cur_fbo = (GLuint)-1;
    G.swap_applied = -1;
    LOGGL("GLES 3.%d, DXT1 %d DXT3 %d DXT5 %d (a missing one: converted cache or decoded), ETC2 1, ASTC %d, base vertex %d, "
        "copy image %d, MSAA-to-texture %d, anisotropy %.0f, UBO align %u, uniform ring %s, dynamic buffers %s", G.gles_minor,
        !!(d->bc_formats & PKR_BC1), !!(d->bc_formats & PKR_BC2), !!(d->bc_formats & PKR_BC3), d->cache_astc, G.has_base_vertex,
        G.has_copy_image, G.has_msrtt, G.max_aniso, G.ring_align, G.ring_ptr ? "persistent" : "mapped per block",
        G.buffer_storage ? "persistent, versioned" : "mapped unsynchronized");
    gl_check("init");
    glt_driver_threads_off_guest();
    return 1;
}

static void gl_shutdown(pkr_device *d)
{
    (void)d;
    if (G.display == EGL_NO_DISPLAY) return;
    gl_hit_release_targets();
    for (uint32_t i = 0; i < G.ring_chunks; ++i) if (G.ring_fence[i]) glDeleteSync(G.ring_fence[i]);
    for (int i = 0; i < 8; ++i) if (G.frame_fence[i]) glDeleteSync(G.frame_fence[i]);
    for (uint32_t i = 0; i < G.ring_chunks; ++i)
        if (G.ring_map[i] && (i == 0 || G.ring_name[i] != G.ring_name[i - 1])) {
            glBindBuffer(GL_UNIFORM_BUFFER, G.ring_name[i]);
            glUnmapBuffer(GL_UNIFORM_BUFFER);
        }
    eglMakeCurrent(G.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (G.surface != EGL_NO_SURFACE) eglDestroySurface(G.display, G.surface);
    if (G.pbuffer != EGL_NO_SURFACE) eglDestroySurface(G.display, G.pbuffer);
    if (G.context != EGL_NO_CONTEXT) eglDestroyContext(G.display, G.context);
    if (G.window) void_android_window_release(G.window);
    memset(&G, 0, sizeof G);
    glt_stop();
}

/* ------------------------------------------------------------- formats */
static void gl_format(uint8_t gpu, GLenum *internal, GLenum *format, GLenum *type, int *compressed)
{
    *compressed = 0;
    switch (gpu) {
    case PKR_GPU_RGBA8: *internal = GL_RGBA8; *format = GL_RGBA; *type = GL_UNSIGNED_BYTE; break;
    case PKR_GPU_RG8: *internal = GL_RG8; *format = GL_RG; *type = GL_UNSIGNED_BYTE; break;
    case PKR_GPU_R8: *internal = GL_R8; *format = GL_RED; *type = GL_UNSIGNED_BYTE; break;
    case PKR_GPU_RG8_SNORM: *internal = GL_RG8_SNORM; *format = GL_RG; *type = GL_BYTE; break;
    case PKR_GPU_RGBA8_SNORM: *internal = GL_RGBA8_SNORM; *format = GL_RGBA; *type = GL_BYTE; break;
    case PKR_GPU_RGB565: *internal = GL_RGB565; *format = GL_RGB; *type = GL_UNSIGNED_SHORT_5_6_5; break;
    case PKR_GPU_RGB5A1: *internal = GL_RGB5_A1; *format = GL_RGBA; *type = GL_UNSIGNED_SHORT_5_5_5_1; break;
    case PKR_GPU_BC1: *internal = 0x83F1; *format = 0; *type = 0; *compressed = 1; break;
    case PKR_GPU_BC2: *internal = 0x83F2; *format = 0; *type = 0; *compressed = 1; break;
    case PKR_GPU_BC3: *internal = 0x83F3; *format = 0; *type = 0; *compressed = 1; break;
    case PKR_GPU_ETC2_RGB: *internal = 0x9274; *format = 0; *type = 0; *compressed = 2; break;    /* COMPRESSED_RGB8_ETC2 */
    case PKR_GPU_ETC2_RGBA: *internal = 0x9278; *format = 0; *type = 0; *compressed = 2; break;   /* COMPRESSED_RGBA8_ETC2_EAC */
    case PKR_GPU_ASTC_4x4: *internal = 0x93B0; *format = 0; *type = 0; *compressed = 3; break;    /* COMPRESSED_RGBA_ASTC_4x4_KHR */
    case PKR_GPU_R16F: *internal = GL_R16F; *format = GL_RED; *type = GL_HALF_FLOAT; break;
    case PKR_GPU_RG16F: *internal = GL_RG16F; *format = GL_RG; *type = GL_HALF_FLOAT; break;
    case PKR_GPU_RGBA16F: *internal = GL_RGBA16F; *format = GL_RGBA; *type = GL_HALF_FLOAT; break;
    case PKR_GPU_R32F: *internal = GL_R32F; *format = GL_RED; *type = GL_FLOAT; break;
    case PKR_GPU_RGBA32F: *internal = GL_RGBA32F; *format = GL_RGBA; *type = GL_FLOAT; break;
    case PKR_GPU_D24S8: *internal = GL_DEPTH24_STENCIL8; *format = GL_DEPTH_STENCIL; *type = GL_UNSIGNED_INT_24_8; break;
    default: *internal = GL_RGBA8; *format = GL_RGBA; *type = GL_UNSIGNED_BYTE; break;
    }
}

static GLint gl_swizzle(uint8_t s)
{
    static const GLint map[6] = { GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA, GL_ZERO, GL_ONE };
    return s < 6 ? map[s] : GL_ZERO;
}

static void bind_unit_texture(GLuint unit, GLenum target, GLuint name)
{
    if (G.tex_unit[unit] == name && G.tex_target[unit] == target) return;
    if (G.active_unit != unit) { glActiveTexture(GL_TEXTURE0 + unit); G.active_unit = unit; }
    if (G.tex_target[unit] && G.tex_target[unit] != target && G.tex_unit[unit]) glBindTexture(G.tex_target[unit], 0);
    glBindTexture(target, name);
    G.tex_unit[unit] = name;
    G.tex_target[unit] = target;
}

/* Unit 31 is scratch for uploads. */
static void bind_scratch(const gl_tex *t) { bind_unit_texture(31, t->target, t->name); }

static void *gl_tex_create(pkr_device *d, const pkr_tex_desc *desc)
{
    (void)d;
    gl_tex *t = (gl_tex *)calloc(1, sizeof *t);
    gl_format(desc->fmt->gpu, &t->internal, &t->format, &t->type, &t->compressed);
    if (desc->depth) {
        glGenRenderbuffers(1, &t->rb);
        glBindRenderbuffer(GL_RENDERBUFFER, t->rb);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, (GLsizei)desc->width, (GLsizei)desc->height);
        gl_check("depth surface");
        return t;
    }
    int bc_bit = desc->fmt->gpu == PKR_GPU_BC1 ? PKR_BC1 : desc->fmt->gpu == PKR_GPU_BC2 ? PKR_BC2 : PKR_BC3;
    if ((t->compressed == 1 && !(d->bc_formats & bc_bit)) || (t->compressed == 2 && !d->cache_etc2) ||
        (t->compressed == 3 && !d->cache_astc)) { free(t); return NULL; }
    t->target = desc->kind == PKR_TEX_CUBE ? GL_TEXTURE_CUBE_MAP : desc->kind == PKR_TEX_3D ? GL_TEXTURE_3D : GL_TEXTURE_2D;
    glGenTextures(1, &t->name);
    bind_scratch(t);
    GLsizei levels = (GLsizei)(desc->levels ? desc->levels : 1);
    if (t->target == GL_TEXTURE_3D)
        glTexStorage3D(t->target, levels, t->internal, (GLsizei)desc->width, (GLsizei)desc->height, (GLsizei)desc->depth_or_layers);
    else glTexStorage2D(t->target, levels, t->internal, (GLsizei)desc->width, (GLsizei)desc->height);
    for (int i = 0; i < 4; ++i) t->swizzle[i] = gl_swizzle(desc->swizzle[i]);
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_R, t->swizzle[0]);
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_G, t->swizzle[1]);
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_B, t->swizzle[2]);
    glTexParameteri(t->target, GL_TEXTURE_SWIZZLE_A, t->swizzle[3]);
    glTexParameteri(t->target, GL_TEXTURE_MAX_LEVEL, levels - 1);
    t->rt = desc->render_target && t->target == GL_TEXTURE_2D && levels == 1 && !t->compressed;
    t->w = (GLsizei)desc->width; t->h = (GLsizei)desc->height;
    t->ver[0] = t->name;
    gl_check("texture storage");
    return t;
}

static void gl_tex_upload(pkr_device *d, pkr_texture *pt, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t z, uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    (void)d; (void)slice;
    gl_tex *t = (gl_tex *)pt->backend;
    if (!t || !t->name) return;
    bind_scratch(t);
    GLenum target = t->target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : t->target;
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (t->compressed) {
        uint32_t size = pkr_format_level_size(pt->fmt, w, h);
        glCompressedTexSubImage2D(target, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, t->internal, (GLsizei)size, data);
    } else {
        uint32_t bpp = pt->fmt->bytes ? pt->fmt->bytes : 4;
        glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch && pitch != w * bpp ? (GLint)(pitch / bpp) : 0);
        if (t->target == GL_TEXTURE_3D)
            glTexSubImage3D(target, (GLint)level, (GLint)x, (GLint)y, (GLint)z, (GLsizei)w, (GLsizei)h, (GLsizei)depth, t->format, t->type, data);
        else glTexSubImage2D(target, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, t->format, t->type, data);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }
    gl_check("texture upload");
}

static void gl_tex_mips(pkr_device *d, pkr_texture *pt)
{
    (void)d;
    gl_tex *t = (gl_tex *)pt->backend;
    if (!t || !t->name || t->compressed) return;
    bind_scratch(t);
    glGenerateMipmap(t->target);
    gl_check("mipmap");
}

static GLuint fbo_for(GLuint color, uint32_t face, GLuint depth_tex, GLuint depth_rb, GLenum color_target, uint32_t samples);

static int gl_copy_slice(pkr_device *d, pkr_texture *src, pkr_texture *dst, uint32_t z)
{
    (void)d;
    gl_tex *s = (gl_tex *)src->backend, *t = (gl_tex *)dst->backend;
    if (!s || !t || !s->name || !t->name || !G.has_copy_image) return 0;
    uint32_t w = src->width < dst->width ? src->width : dst->width, h = src->height < dst->height ? src->height : dst->height;
    glt_copy_image(G.copy_image, s->name, s->target, 0, 0, 0, 0, t->name, t->target, 0, 0, 0, (GLint)z, (GLsizei)w, (GLsizei)h, 1);
    gl_check("copy slice");
    return 1;
}

static int gl_tex_read(pkr_device *d, pkr_texture *pt, void *out, uint32_t pitch)
{
    (void)d;
    gl_tex *t = (gl_tex *)pt->backend;
    if (!t || !t->name || t->compressed || t->target != GL_TEXTURE_2D || t->internal != GL_RGBA8) return 0;
    /* The lock buffer holds 4-byte texels at this pitch; anything else would overflow it. */
    if (!pt->fmt || pt->fmt->bytes != 4 || pt->fmt->block != 1 || pitch < pt->width * 4u) return 0;
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->name, 0);
    int ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(pitch / 4));
        glReadPixels(0, 0, (GLsizei)pt->width, (GLsizei)pt->height, GL_RGBA, GL_UNSIGNED_BYTE, out);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    G.cur_fbo = (GLuint)-1;
    gl_check("texture read");
    return ok;
}

static void forget_texture(GLuint name, GLuint rb)
{
    for (int i = 0; i < G.fbo_count; ++i) {
        if ((name && (G.fbos[i].color == name || G.fbos[i].depth_tex == name)) || (rb && G.fbos[i].depth_rb == rb)) {
            if (G.cur_fbo == G.fbos[i].fbo) { glBindFramebuffer(GL_FRAMEBUFFER, 0); G.cur_fbo = (GLuint)-1; }
            glDeleteFramebuffers(1, &G.fbos[i].fbo);
            G.fbos[i] = G.fbos[--G.fbo_count];
            --i;
        }
    }
    for (int u = 0; u < 32; ++u) if (name && G.tex_unit[u] == name) { G.tex_unit[u] = 0; }
}

static void gl_hit_history_destroy(gl_hit_history *history)
{
    if (history->fbo[0] || history->fbo[1]) {
        if (G.cur_fbo == history->fbo[0] || G.cur_fbo == history->fbo[1]) G.cur_fbo = (GLuint)-1;
        glDeleteFramebuffers(2, history->fbo);
    }
    if (history->image[0] || history->image[1]) {
        for (int i = 0; i < 2; ++i) forget_texture(history->image[i], 0);
        glDeleteTextures(2, history->image);
    }
    memset(history, 0, sizeof *history);
}

static void gl_hit_release_targets(void)
{
    for (int i = 0; i < 2; ++i) gl_hit_history_destroy(&G.hit.history[i]);
}

static void gl_tex_destroy(pkr_device *d, pkr_texture *pt)
{
    (void)d;
    gl_tex *t = (gl_tex *)pt->backend;
    if (!t) return;
    if (t->rt) {
        for (int i = 0; i < GL_RT_VERSIONS; ++i)
            if (t->ver[i]) { forget_texture(t->ver[i], 0); glDeleteTextures(1, &t->ver[i]); }
    } else {
        forget_texture(t->name, t->rb);
        if (t->name) glDeleteTextures(1, &t->name);
    }
    if (t->rb) glDeleteRenderbuffers(1, &t->rb);
    free(t);
    pt->backend = NULL;
}

/* ------------------------------------------------------------- frame fences */
/* The newest frame serial the GPU has finished (polled, never waits). */
static int sync_complete(GLenum result)
{
    return result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED;
}

static int sync_wait(GLsync fence)
{
    if (!fence) { G.sync_failed = 1; return 0; }
    GLenum result;
    void_blocking_begin();
    do result = glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull);
    while (result == GL_TIMEOUT_EXPIRED);
    void_blocking_end();
    if (!sync_complete(result)) { G.sync_failed = 1; return 0; }
    return 1;
}

/* Only called before a scene or after its resolve. A failed fence/wait cannot
 * authorize storage reuse; finish the queue at this boundary instead. */
static void frames_recover(void)
{
    if (!G.sync_failed) return;
    if (!G.sync_failure_logged++) LOGGL("sync failure: completing queued work at frame boundary");
    glFinish();
    for (int i = 0; i < 8; ++i) {
        if (G.frame_fence[i]) glDeleteSync(G.frame_fence[i]);
        G.frame_fence[i] = 0;
    }
    for (uint32_t c = 0; c < G.ring_chunks; ++c) {
        if (G.ring_fence[c]) glDeleteSync(G.ring_fence[c]);
        G.ring_fence[c] = 0;
    }
    G.completed = G.frame - 1;
    G.sync_failed = 0;
    memset(G.last_block_size, 0, sizeof G.last_block_size);
}

static void frames_poll(void)
{
    if (G.sync_failed) return;
    for (int i = 0; i < 8; ++i) {
        if (!G.frame_fence[i]) continue;
        GLenum r = glClientWaitSync(G.frame_fence[i], 0, 0);
        if (sync_complete(r)) {
            if (G.frame_fence_serial[i] > G.completed) G.completed = G.frame_fence_serial[i];
            glDeleteSync(G.frame_fence[i]);
            G.frame_fence[i] = 0;
        } else if (r == GL_WAIT_FAILED) { G.sync_failed = 1; return; }
    }
}

/* Waits until frame `serial` has finished on the GPU. */
static int frames_wait(uint64_t serial)
{
    frames_poll();
    if (G.sync_failed) return 0;
    if (serial <= G.completed) return 1;
    if (serial > G.frame) { G.sync_failed = 1; return 0; }
    if (serial == G.frame) {
        /* The frame being recorded: wait for everything submitted so far, then go on
         * under a new serial, so later reads in this frame count as not finished. */
        GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!sync_wait(s)) { if (s) glDeleteSync(s); return 0; }
        glDeleteSync(s);
        for (int i = 0; i < 8; ++i) if (G.frame_fence[i]) { glDeleteSync(G.frame_fence[i]); G.frame_fence[i] = 0; }
        G.completed = G.frame++;
        ++G.buf_waits;
        return 1;
    }
    for (int i = 0; i < 8; ++i) {
        if (!G.frame_fence[i] || G.frame_fence_serial[i] < serial) continue;
        if (!sync_wait(G.frame_fence[i])) return 0;
        ++G.buf_waits;
        if (G.frame_fence_serial[i] > G.completed) G.completed = G.frame_fence_serial[i];
        frames_poll();
        return !G.sync_failed;
    }
    G.sync_failed = 1; /* No fence covers this serial: completion is unknown. */
    return 0;
}

/* Closes the frame being recorded (at present). */
static void frames_close(void)
{
    frames_poll();
    frames_recover();
    int slot = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < 8; ++i) {
        if (!G.frame_fence[i]) { slot = i; break; }
        if (G.frame_fence_serial[i] < oldest) { oldest = G.frame_fence_serial[i]; slot = i; }
    }
    if (G.frame_fence[slot]) {   /* eight frames in flight: wait for the oldest */
        if (!sync_wait(G.frame_fence[slot])) frames_recover();
        else {
            if (G.frame_fence_serial[slot] > G.completed) G.completed = G.frame_fence_serial[slot];
            glDeleteSync(G.frame_fence[slot]);
        }
    }
    G.frame_fence[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!G.frame_fence[slot]) G.sync_failed = 1;
    G.frame_fence_serial[slot] = G.frame;
    ++G.frame;
    frames_recover();
}

/* QA (debug.pk.census): the render passes of one frame in 300 - target, draws, clears - as a tiler
 * sees them: every switch of the framebuffer stores the tiles of the previous one. */
extern int pkr_pass_trace, pkr_trace_frame;
static struct {
    GLuint fbo;
    uint32_t w, h, is_bb, draws, clears, count, frame, inframe_waits, inframe_max, waits0, renames0, rt0;
    char line[1536];
    int n;
} PT;

/* ------------------------------------------------------------- buffers */
static int buf_version_new(gl_buf *g)
{
    int limit = G.ring_frame_retirement ? GL_BUF_AA_VERSIONS : GL_BUF_VERSIONS;
    if (g->count >= limit) return -1;
    if (g->count >= GL_BUF_VERSIONS && G.buf_extra_bytes + g->size > GL_BUF_AA_EXTRA_BYTES) return -1;
    gl_buf_version *v = &g->v[g->count];
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
    glGenBuffers(1, &v->name);
    glBindBuffer(GL_COPY_WRITE_BUFFER, v->name);
    glt_buffer_storage(G.buffer_storage, GL_COPY_WRITE_BUFFER, g->size, NULL, flags);
    v->map = (uint8_t *)glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, g->size, flags);
    if (!v->map) {
        glDeleteBuffers(1, &v->name);
        v->name = 0;
        return -1;
    }
    v->used = 0;
    if (g->count >= GL_BUF_VERSIONS) G.buf_extra_bytes += g->size;
    return g->count++;
}

/* Extra AA versions are temporary spills. Reclaim only completed, non-current
 * versions at the next frame boundary; NOOVERWRITE may still need the current one. */
static void buf_retire_extra(void)
{
    for (gl_buf *g = G.buffers; g; g = g->next) {
        for (int i = GL_BUF_VERSIONS; i < g->count;) {
            if (i == g->cur || g->v[i].used > G.completed) { ++i; continue; }
            GLuint name = g->v[i].name;
            glBindBuffer(GL_COPY_WRITE_BUFFER, name);
            glUnmapBuffer(GL_COPY_WRITE_BUFFER);
            glDeleteBuffers(1, &name);
            for (int k = 0; k < 8; ++k) if (G.vb[k].buf == name) G.vb[k].set = 0;
            if (G.cur_ebo == name) G.cur_ebo = (GLuint)-1;
            --g->count;
            g->v[i] = g->v[g->count];
            if (g->cur == g->count) g->cur = i;
            G.buf_extra_bytes -= g->size;
        }
    }
}

static void *gl_buf_create(pkr_device *d, pkr_buffer *b, const void *data)
{
    (void)d;
    gl_buf *g = (gl_buf *)calloc(1, sizeof *g);
    g->next = G.buffers; G.buffers = g;
    g->target = b->type == PKR_BUF_INDEX ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
    g->size = b->size;
    if (b->dynamic && G.buffer_storage && buf_version_new(g) == 0) {
        g->persistent = 1;
        g->name = g->v[0].name;
        if (data) memcpy(g->v[0].map, data, b->size);
        gl_check("buffer create");
        return g;
    }
    glGenBuffers(1, &g->name);
    glBindBuffer(GL_COPY_WRITE_BUFFER, g->name);
    glBufferData(GL_COPY_WRITE_BUFFER, b->size, data, b->dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
    b->gl_name = g->name;
    gl_check("buffer create");
    return g;
}

/* A draw read the buffer's current version in the frame being recorded. */
static void buf_mark_used(const pkr_buffer *b)
{
    gl_buf *g = b ? (gl_buf *)b->backend : NULL;
    if (g && g->persistent) g->v[g->cur].used = G.frame;
}

/* Mali's per-buffer list (see the uniform ring) also grows for a game's dynamic vertex
 * buffer: Shadowland draws ~400 times a pass from one, 1360 attribute uses, and its late
 * draws cost 9.5 us instead of 4. Such a buffer cannot be split (the game writes through
 * the mapping, D3D's NOOVERWRITE draws read older parts too), so the draw after every
 * flush_uses-th use of one buffer in a pass flushes. Not on multisampled framebuffers:
 * a flush resolves EXT_multisampled_render_to_texture's samples and drops them. */
static void dyn_use(gl_buf *g)
{
    if (G.flush_fbo != G.cur_fbo) { G.flush_fbo = G.cur_fbo; ++G.pass_id; }
    if (g->pass_id != G.pass_id) { g->pass_id = G.pass_id; g->pass_uses = 0; }
    if (++g->pass_uses >= G.flush_uses && G.cur_fb_samples <= 1) G.flush_pending = 1;
}

static void gl_buf_update(pkr_device *d, pkr_buffer *b, uint32_t offset, uint32_t size, const void *data, int discard)
{
    (void)d;
    gl_buf *g = (gl_buf *)b->backend;
    if (!g || offset >= g->size) return;
    if (offset + size > g->size) size = g->size - offset;
    if (g->persistent && (G.sync_failed || (g->invalid && !discard && (offset || size != g->size)))) { g->invalid = 1; return; }
    if (g->invalid && !offset && size == g->size) discard = 1; /* A full recovery upload must rename in-flight storage. */
    if (g->persistent) {
        gl_buf_version *c = &g->v[g->cur];
        if (discard && c->used) {
            if (c->used > G.completed) frames_poll();
            if (G.sync_failed) { g->invalid = 1; return; }
            if (c->used > G.completed) {
                int pick = -1;
                for (int i = 0; i < g->count; ++i)
                    if (i != g->cur && g->v[i].used <= G.completed) { pick = i; break; }
                if (pick < 0) pick = buf_version_new(g);
                if (pick < 0) {
                    if (G.ring_frame_retirement) {
                        if (!G.buf_limit_logged++) LOGGL("AA dynamic-buffer spill limit/allocation failure; skipping affected draws until a fresh upload");
                        g->invalid = 1;
                        return;
                    }
                    uint64_t oldest = UINT64_MAX;
                    for (int i = 0; i < g->count; ++i)
                        if (i != g->cur && g->v[i].used < oldest) { oldest = g->v[i].used; pick = i; }
                    if (oldest >= G.frame) { ++PT.inframe_waits; if (g->size > PT.inframe_max) PT.inframe_max = g->size; }
                    if (!frames_wait(oldest)) { g->invalid = 1; return; }
                }
                g->cur = pick;
                g->name = g->v[pick].name;
                c = &g->v[pick];
                ++G.buf_renames;
            }
        }
        /* A no-overwrite write goes in place: Direct3D promises the GPU does not read that range. */
        memcpy(c->map + offset, data, size);
        g->invalid = 0;
        return;
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER, g->name);
    if (discard) glBufferData(GL_COPY_WRITE_BUFFER, g->size, NULL, GL_DYNAMIC_DRAW);   /* orphan */
    if (b->dynamic) {
        /* No GL_MAP_INVALIDATE_RANGE_BIT: with it Qualcomm's driver garbles bytes outside the range that queued draws still read (The Sims 2, Adreno 650/735, 2026-11-22; wiki note 23). */
        void *dst = glMapBufferRange(GL_COPY_WRITE_BUFFER, offset, size,
            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
        if (dst) { memcpy(dst, data, size); glUnmapBuffer(GL_COPY_WRITE_BUFFER); g->invalid = 0; return; }
    }
    glBufferSubData(GL_COPY_WRITE_BUFFER, offset, size, data);
    g->invalid = 0;
}

static void gl_buf_destroy(pkr_device *d, pkr_buffer *b)
{
    (void)d;
    gl_buf *g = (gl_buf *)b->backend;
    if (!g) return;
    gl_buf **link = &G.buffers;
    while (*link && *link != g) link = &(*link)->next;
    if (*link) *link = g->next;
    int n = g->persistent ? g->count : 1;
    for (int k = 0; k < n; ++k) {
        GLuint name = g->persistent ? g->v[k].name : g->name;
        for (int i = 0; i < 8; ++i) if (G.vb[i].buf == name) G.vb[i].set = 0;
        if (G.cur_ebo == name) G.cur_ebo = (GLuint)-1;
        if (g->persistent) {
            if (k >= GL_BUF_VERSIONS) G.buf_extra_bytes -= g->size;
            glBindBuffer(GL_COPY_WRITE_BUFFER, name);
            glUnmapBuffer(GL_COPY_WRITE_BUFFER);
        }
        glDeleteBuffers(1, &name);
    }
    free(g);
    b->backend = NULL;
    b->gl_name = 0;
}

/* ------------------------------------------------------------- targets */
/* A multisampled-to-texture colour attachment (EXT_multisampled_render_to_texture) makes the
 * framebuffer a multisampled one: it is drawn into, never read from. glBlitFramebuffer from it
 * may neither scale nor flip and glReadPixels refuses it (GL_INVALID_OPERATION: the black
 * picture of 4x MSAA on Mali, 2026-11-25); reads take the texture through a single-sample
 * framebuffer instead, after the implicit resolve. samples is part of the key. */
static GLuint fbo_for(GLuint color, uint32_t face, GLuint depth_tex, GLuint depth_rb, GLenum color_target, uint32_t samples)
{
    if (samples <= 1 || !G.has_msrtt) samples = 0;
    ++G.fbo_clock;
    for (int i = 0; i < G.fbo_count; ++i)
        if (G.fbos[i].color == color && G.fbos[i].face == face && G.fbos[i].depth_tex == depth_tex &&
            G.fbos[i].depth_rb == depth_rb && G.fbos[i].samples == samples) {
            G.fbos[i].stamp = G.fbo_clock;
            return G.fbos[i].fbo;
        }
    if (G.fbo_count == 192) {
        /* the least recently used one, never the back buffer's or the bound one (deleting the
         * multisampled back buffer's framebuffer would drop its sample buffer mid-frame) */
        int victim = -1;
        for (int i = 0; i < G.fbo_count; ++i) {
            if (G.fbos[i].fbo == G.cur_fbo || (G.fbos[i].color && (G.fbos[i].color == G.bb_tex || G.fbos[i].color == G.ui_tex)))
                continue;
            if (victim < 0 || G.fbos[i].stamp < G.fbos[victim].stamp) victim = i;
        }
        if (victim < 0) victim = 0;
        if (G.fbos[victim].fbo == G.cur_fbo) { glBindFramebuffer(GL_FRAMEBUFFER, 0); G.cur_fbo = (GLuint)-1; }
        glDeleteFramebuffers(1, &G.fbos[victim].fbo);
        G.fbos[victim] = G.fbos[--G.fbo_count];
    }
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (color) {
        GLenum target = color_target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
        if (samples > 1 && G.has_msrtt) glt_fb_tex_ms(G.fb_tex_ms, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, color, 0, (GLsizei)samples);
        else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, color, 0);
    }
    if (depth_rb) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth_rb);
    GLenum draw = color ? GL_COLOR_ATTACHMENT0 : GL_NONE;
    glDrawBuffers(1, &draw);
    if (!glt_fbcheck_async(color, face, depth_rb)) {
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) LOGGL("framebuffer incomplete %04X (color %u face %u depth %u)", status, color, face, depth_rb);
    }
    G.fbos[G.fbo_count].color = color; G.fbos[G.fbo_count].face = face;
    G.fbos[G.fbo_count].depth_tex = depth_tex; G.fbos[G.fbo_count].depth_rb = depth_rb;
    G.fbos[G.fbo_count].fbo = fbo;
    G.fbos[G.fbo_count].samples = samples;
    G.fbos[G.fbo_count].stamp = G.fbo_clock;
    ++G.fbo_count;
    G.cur_fbo = fbo;
    return fbo;
}


static void pass_trace_flush(void)
{
    if (PT.fbo && (PT.draws || PT.clears) && PT.n < (int)sizeof PT.line - 48)
        PT.n += snprintf(PT.line + PT.n, sizeof PT.line - (size_t)PT.n, " %s%ux%u:%u%s", PT.is_bb ? "BB " : "", PT.w,
            PT.h, PT.draws, PT.clears ? "c" : "");
    if (PT.draws || PT.clears) ++PT.count;
    PT.draws = PT.clears = 0;
}

static void pass_trace_switch(GLuint fbo, uint32_t w, uint32_t h, int is_bb)
{
    pass_trace_flush();
    PT.fbo = fbo; PT.w = w; PT.h = h; PT.is_bb = (uint32_t)is_bb;
}

static void pass_trace_frame(void)
{
    if (!pkr_pass_trace) return;
    pass_trace_flush();
    if (PT.frame % 300 == 150)
        LOGGL("frame passes (%u), buffer renames %u, waits %u (in this frame %u, largest buffer %u bytes), render target "
            "copies switched %u, waits %u in all:%s", PT.count, G.buf_renames - PT.renames0, G.buf_waits - PT.waits0,
            PT.inframe_waits, PT.inframe_max, G.rt_renames - PT.rt0, G.rt_waits, PT.line);
    PT.rt0 = G.rt_renames;
    PT.renames0 = G.buf_renames; PT.waits0 = G.buf_waits; PT.inframe_waits = PT.inframe_max = 0;
    ++PT.frame;
    PT.n = 0; PT.count = 0; PT.line[0] = 0; PT.fbo = 0;
}

static void bind_targets(pkr_device *d)
{
    const pkr_state *s = &d->st;
    int ui = d->ui_promoted && G.ui_tex;
    GLuint color = 0, depth_rb = 0;
    GLenum target = GL_TEXTURE_2D;
    uint32_t face = 0, w, h, samples = 0;
    int is_bb = 0;
    if (s->color.tex) {
        gl_tex *t = (gl_tex *)s->color.tex->backend;
        color = t ? t->name : 0;
        target = t ? t->target : GL_TEXTURE_2D;
        face = s->color.face;
        w = s->color.tex->width; h = s->color.tex->height;
    } else if (!s->color.none) {
        color = ui ? G.ui_tex : G.bb_tex; w = d->bb_width; h = d->bb_height; is_bb = 1; samples = ui ? 0 : d->samples;
    } else { w = d->bb_width; h = d->bb_height; }
    if (s->depth.tex) { gl_tex *t = (gl_tex *)s->depth.tex->backend; depth_rb = t ? t->rb : 0; }
    else if (!s->depth.none) depth_rb = ui ? G.ui_depth : G.bb_depth;
    if (!color && !depth_rb) { color = ui ? G.ui_tex : G.bb_tex; is_bb = 1; }
    GLuint fbo = fbo_for(color, face, 0, depth_rb, target, is_bb ? samples : 0);
    if (pkr_pass_trace && fbo != PT.fbo) pass_trace_switch(fbo, w, h, is_bb);
    if (G.cur_fbo != fbo) { glBindFramebuffer(GL_FRAMEBUFFER, fbo); G.cur_fbo = fbo; G.raster_valid = 0; }
    G.cur_fb_samples = is_bb ? (int)samples : 0;
    G.target_w = w; G.target_h = h;
    G.target_is_bb = is_bb;
    G.target_scale = is_bb && !ui ? (float)G.bb_w / (float)(d->view_w ? d->view_w : d->bb_width ? d->bb_width : 1) : 1.0f;
}

static int gl_set_mode(pkr_device *d)
{
    gl_hit_release_targets();
    if (G.bb_tex) {
        forget_texture(G.bb_tex, G.bb_depth);
        glDeleteTextures(1, &G.bb_tex);
        glDeleteRenderbuffers(1, &G.bb_depth);
        G.bb_tex = G.bb_depth = 0;
    }
    if (G.ui_tex) {
        forget_texture(G.ui_tex, G.ui_depth);
        glDeleteTextures(1, &G.ui_tex);
        glDeleteRenderbuffers(1, &G.ui_depth);
        G.ui_tex = G.ui_depth = 0;
    }
    pkr_scene_dimensions(d, &G.bb_w, &G.bb_h);
    if (G.bb_w < 8) G.bb_w = 8;
    if (G.bb_h < 8) G.bb_h = 8;
    if (d->samples > 1 && !G.has_msrtt) d->samples = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        glt_allocation_error();
        glGenTextures(1, &G.bb_tex);
        glActiveTexture(GL_TEXTURE31); G.active_unit = 31;
        glBindTexture(GL_TEXTURE_2D, G.bb_tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, (GLsizei)G.bb_w, (GLsizei)G.bb_h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        G.tex_unit[31] = G.bb_tex; G.tex_target[31] = GL_TEXTURE_2D;
        glGenRenderbuffers(1, &G.bb_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, G.bb_depth);
        if (d->samples > 1) glt_rb_ms(G.rb_ms, GL_RENDERBUFFER, (GLsizei)d->samples, GL_DEPTH24_STENCIL8, (GLsizei)G.bb_w, (GLsizei)G.bb_h);
        else glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, (GLsizei)G.bb_w, (GLsizei)G.bb_h);
        GLuint resolve = fbo_for(G.bb_tex, 0, 0, G.bb_depth, GL_TEXTURE_2D, d->samples);
        glBindFramebuffer(GL_FRAMEBUFFER, resolve);
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        GLenum error = glt_allocation_error();
        if (resolve && status == GL_FRAMEBUFFER_COMPLETE && error == GL_NO_ERROR) break;
        LOGGL("scene framebuffer failed %04X/%04X; recreating single-sample storage", status, error);
        forget_texture(G.bb_tex, G.bb_depth);
        glDeleteTextures(1, &G.bb_tex);
        glDeleteRenderbuffers(1, &G.bb_depth);
        G.bb_tex = G.bb_depth = 0;
        d->samples = 0;
        G.ring_frame_retirement = 0;
        if (attempt) return 0;
    }
    G.ring_frame_retirement = d->samples > 1;
    d->ui_split = G.bb_w < d->bb_width && G.bb_h < d->bb_height;
    if (d->ui_split) {
        glGenTextures(1, &G.ui_tex);
        glActiveTexture(GL_TEXTURE31); G.active_unit = 31;
        glBindTexture(GL_TEXTURE_2D, G.ui_tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, (GLsizei)d->bb_width, (GLsizei)d->bb_height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        G.tex_unit[31] = G.ui_tex; G.tex_target[31] = GL_TEXTURE_2D;
        glGenRenderbuffers(1, &G.ui_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, G.ui_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, (GLsizei)d->bb_width, (GLsizei)d->bb_height);
    }
    gl_check("back buffer");
    LOGGL("back buffer %ux%u (interface %ux%u%s), %u samples", G.bb_w, G.bb_h, d->bb_width, d->bb_height,
        d->ui_split ? ", separate" : "", d->samples);
    G.cur_fbo = (GLuint)-1;
    return 1;
}

/* ------------------------------------------------------------- programs */
static GLuint compile(GLenum type, const char *src)
{
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    void_blocking_begin();
    glCompileShader(sh);
    GLint ok = 0;
    if (!glt_direct()) { glt_status_async(sh, 0); ok = 1; }   /* checked and logged on the GL thread */
    else glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    void_blocking_end();
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(sh, sizeof log, NULL, log);
        LOGGL("GLSL compile failed: %s", log);
        LOGGL("source:\n%s", src);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

/* A compiled half: the library's GLSL ES with its variant constants as
 * #define lines (a game shader), or the fixed-function shader with its state. */
static uint32_t stage_bucket(int pixel, uint32_t id, uint64_t variant, uint32_t ff_hash)
{
    uint64_t h = (uint64_t)id * 0x9E3779B97F4A7C15ull ^ variant * 0xC2B2AE3D27D4EB4Full ^
                 (uint64_t)ff_hash * 0x165667B19E3779F9ull ^ (uint64_t)pixel;
    h ^= h >> 29;
    return (uint32_t)(h * 0xBF58476D1CE4E5B9ull >> 40) & (GL_STAGE_BUCKETS - 1u);
}

/* A draw looks its two halves up in a hash of (half, shader, variant, fixed-function key)
 * instead of walking every compiled stage (a game frame has hundreds of draws). */
static gl_stage *stage_get(int pixel, pkr_shader *shader, uint64_t variant, const uint8_t *ff, size_t ff_size,
    uint32_t ff_hash, const pkr_draw *draw, const uint8_t modes[16])
{
    uint32_t id = shader ? shader->id : 0;
    if (id) ff_hash = 0;
    uint32_t bucket = stage_bucket(pixel, id, variant, ff_hash);
    for (gl_stage *s = G.stage_buckets[bucket]; s; s = s->hnext) {
        if (s->pixel != pixel || s->shader_id != id || s->variant != variant || s->ff_hash != ff_hash) continue;
        if (!id && memcmp(s->ff, ff, ff_size)) continue;
        return s;
    }
    static char defines[8192];
    const char *body;
    if (shader) {
        body = pkr_shader_text(shader);
        pkr_shader_defines(defines, sizeof defines, pixel, modes, draw->alpha_func, draw->fog);
    } else {
        if (!pkr_ff_valid(&draw->ff, pixel)) return NULL;
        const pkr_lib_builtin *b = &pkr_shader_library.builtins[pixel ? PKR_BUILTIN_FF_PS : PKR_BUILTIN_FF_VS];
        body = pkr_shader_library.text + b->gles;
        pkr_ff_defines(&draw->ff, pixel, defines, sizeof defines);
        if (!pixel) {
            size_t n = strlen(defines);
            pkr_shader_defines(defines + n, sizeof defines - n, 0, modes, 0, 0);
        }
    }
    char *src = pkr_gles_program_text(body, defines);
    extern int pkr_trace_frame;
    if (pkr_trace_frame) LOGGL("%s %s source:\n%s", shader ? "shader" : "fixed-function", pixel ? "pixel" : "vertex", src);
    GLuint name = compile(pixel ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, src);
    free(src);
    if (!name) return NULL;
    gl_stage *s = (gl_stage *)calloc(1, sizeof *s);
    s->pixel = pixel; s->shader_id = id; s->variant = variant; s->shader = shader;
    if (!id) memcpy(s->ff, ff, ff_size);
    s->ff_hash = ff_hash;
    s->name = name;
    s->uid = ++G.next_uid;
    s->next = G.stages;
    G.stages = s;
    s->hnext = G.stage_buckets[bucket];
    G.stage_buckets[bucket] = s;
    return s;
}

static void fill_ff_attributes(gl_program *p, const pkr_draw *draw)
{
    (void)draw;
    p->attr_count = 0;
    static const uint8_t usage[12] = {0, 3, 10, 10, 5, 5, 5, 5, 5, 5, 5, 5};
    static const uint8_t index[12] = {0, 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7};
    static const int8_t loc[12] = {0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
    for (int i = 0; i < 12; ++i) {
        p->attr_loc[p->attr_count] = loc[i];
        p->attr_usage[p->attr_count] = usage[i];
        p->attr_index[p->attr_count] = index[i];
        ++p->attr_count;
    }
}

static gl_program *program_get(pkr_device *d, const pkr_draw *draw)
{
    uint8_t modes[16];
    uint64_t decode = pkr_decode_modes(&d->st.decl, draw->vs, 0, modes);
    gl_stage *vs = draw->vs ? stage_get(0, draw->vs, decode, NULL, 0, 0, draw, modes)
                            : stage_get(0, NULL, decode, draw->ff.vs, sizeof draw->ff.vs, draw->ff.vs_hash, draw, modes);
    uint64_t ps_variant = draw->ps ? (uint64_t)draw->alpha_func | ((uint64_t)draw->fog << 4) : 0;
    gl_stage *ps = draw->ps ? stage_get(1, draw->ps, ps_variant, NULL, 0, 0, draw, NULL)
                            : stage_get(1, NULL, 0, draw->ff.ps, sizeof draw->ff.ps, draw->ff.ps_hash, draw, NULL);
    if (!vs || !ps) return NULL;
    unsigned slot = (vs->uid * 31u + ps->uid) & 255u;
    for (gl_program *p = G.programs[slot]; p; p = p->next)
        if (p->vs_uid == vs->uid && p->ps_uid == ps->uid) return p->name ? p : NULL;
    gl_program *p = (gl_program *)calloc(1, sizeof *p);
    p->vs_uid = vs->uid; p->ps_uid = ps->uid;
    p->vs = draw->vs; p->ps = draw->ps;
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs->name);
    glAttachShader(prog, ps->name);
    void_blocking_begin();
    glLinkProgram(prog);
    GLint ok = 0;
    if (!glt_direct()) { glt_status_async(prog, 1); ok = 1; }   /* checked and logged on the GL thread */
    else glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    void_blocking_end();
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(prog, sizeof log, NULL, log);
        LOGGL("link failed (vs %u ps %u): %s", vs->shader_id, ps->shader_id, log);
        glDeleteProgram(prog);
        prog = 0;
    }
    p->name = prog;
    if (draw->vs) {
        int n = pkr_shader_attribute_count(draw->vs);
        for (int i = 0; i < n && i < 16; ++i) {
            int u, ui;
            if (!pkr_shader_attribute(draw->vs, i, &u, &ui)) continue;
            p->attr_loc[p->attr_count] = (int8_t)i;
            p->attr_usage[p->attr_count] = (uint8_t)u;
            p->attr_index[p->attr_count] = (uint8_t)ui;
            ++p->attr_count;
        }
    } else fill_ff_attributes(p, draw);
    p->ps_samplers = draw->ps ? draw->ps->samplers : 0xFFu;
    p->next = G.programs[slot];
    G.programs[slot] = p;
    return prog ? p : NULL;
}

static void gl_shader_destroy(pkr_device *d, pkr_shader *s)
{
    (void)d;
    gl_stage **link = &G.stages;
    while (*link) {
        gl_stage *st = *link;
        if (st->shader_id == s->id) {
            for (int slot = 0; slot < 256; ++slot) {
                gl_program **pl = &G.programs[slot];
                while (*pl) {
                    gl_program *p = *pl;
                    if (p->vs_uid == st->uid || p->ps_uid == st->uid) {
                        if (G.cur_program == p->name) { glUseProgram(0); G.cur_program = 0; }
                        if (p->name) glDeleteProgram(p->name);
                        *pl = p->next;
                        free(p);
                    } else pl = &p->next;
                }
            }
            glDeleteShader(st->name);
            *link = st->next;
            for (uint32_t b = 0; b < GL_STAGE_BUCKETS; ++b)
                for (gl_stage **h = &G.stage_buckets[b]; *h; h = &(*h)->hnext)
                    if (*h == st) { *h = st->hnext; break; }
            free(st);
        } else link = &st->next;
    }
}

/* ------------------------------------------------------------- uniforms */
/* A full frame can outgrow the initial pool. Allocate a separate chunk rather
 * than synchronising a live multisampled-to-texture attachment. */
static uint32_t ring_grow_chunk(void)
{
    if (G.ring_chunks == RING_MAX) return UINT32_MAX;
    const uint32_t c = G.ring_chunks;
    GLuint name = 0;
    uint8_t *ptr = NULL;
    glGenBuffers(1, &name);
    glBindBuffer(GL_UNIFORM_BUFFER, name);
    if (G.buffer_storage) {
        const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
        glt_buffer_storage(G.buffer_storage, GL_UNIFORM_BUFFER, G.ring_chunk_size, NULL, flags);
        ptr = (uint8_t *)glMapBufferRange(GL_UNIFORM_BUFFER, 0, G.ring_chunk_size, flags);
        if (!ptr) { glDeleteBuffers(1, &name); glGenBuffers(1, &name); glBindBuffer(GL_UNIFORM_BUFFER, name); }
    }
    if (!ptr) glBufferData(GL_UNIFORM_BUFFER, G.ring_chunk_size, NULL, GL_DYNAMIC_DRAW);
    G.ring_name[c] = name; G.ring_base[c] = 0; G.ring_map[c] = ptr;
    ++G.ring_chunks;
    return c;
}

/* A fence splitting an EXT MSAA pass can discard its per-sample data.
 * Retire AA chunks against the existing fence placed after scene resolve instead.
 * A chunk used by an unfinished frame is replaced, never waited on mid-scene.
 * Single-sample rendering retains the original per-chunk fence path. */
static int ring_next_chunk(void)
{
    uint32_t chunk = G.ring_chunk, next = (chunk + 1) % G.ring_chunks;
    G.ring_frame[chunk] = G.frame;
    if (G.ring_frame_retirement) {
        G.ring_deferred[chunk] = 1;
        uint32_t step;
        for (step = 1; step < G.ring_chunks; ++step) {
            next = (chunk + step) % G.ring_chunks;
            if (G.ring_frame[next] <= G.completed) break;
        }
        if (step == G.ring_chunks) {
            next = ring_grow_chunk();
            if (next == UINT32_MAX) {
                if (!G.ring_limit_logged++) LOGGL("AA uniform pool at limit; flushing oldest chunk once storage is exhausted");
                next = (chunk + 1) % G.ring_chunks;
                for (uint32_t c = 0; c < G.ring_chunks; ++c)
                    if (G.ring_frame[c] < G.ring_frame[next]) next = c;
                if (!frames_wait(G.ring_frame[next])) return 0;
            }
        }
    } else {
        G.ring_deferred[chunk] = 0;
        if (G.ring_fence[chunk]) glDeleteSync(G.ring_fence[chunk]);
        G.ring_fence[chunk] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!G.ring_fence[chunk]) { G.sync_failed = 1; return 0; }
        /* A mode change may leave a chunk owned by a prior multisampled frame. */
        if (G.ring_deferred[next] && !frames_wait(G.ring_frame[next])) return 0;
        if (G.ring_fence[next]) {
            GLenum r = glClientWaitSync(G.ring_fence[next], GL_SYNC_FLUSH_COMMANDS_BIT, 0);
            if (r == GL_TIMEOUT_EXPIRED) {
                if (!sync_wait(G.ring_fence[next])) return 0;
            } else if (!sync_complete(r)) {
                G.sync_failed = 1;
                return 0;
            }
            glDeleteSync(G.ring_fence[next]);
            G.ring_fence[next] = 0;
        }
    }
    G.ring_frame[next] = 0;
    G.ring_deferred[next] = 0;
    G.ring_chunk = next;
    G.ring_used = 0;
    /* A binding whose data sat in a chunk written again must upload anew. */
    memset(G.last_block_size, 0, sizeof G.last_block_size);
    return 1;
}

/* QA (debug.pk.glexp bit 8): how many uses the most used object of each kind collects
 * inside one pass (a pass: between framebuffer binds). Mali's per-draw cost grows with
 * such a count for the uniform ring (2026-11-25); this finds which other object does. */
enum { CEN_VB, CEN_IB, CEN_TEX, CEN_UBO, CEN_ATTRIB, CEN_DVB, CEN_DIB, CEN_KINDS, CEN_SLOTS = 2048 };
static struct {
    GLuint fbo;
    uint32_t used;
    uint64_t key[CEN_SLOTS];
    uint32_t n[CEN_SLOTS];
    uint32_t pass_max[CEN_KINDS], frame_max[CEN_KINDS], frame_passes;
    uint64_t sum_max[CEN_KINDS], sum_calls[CEN_KINDS], sum_passes, frames;
} C = { .fbo = (GLuint)-2 };
static void census_end_pass(void)
{
    if (!C.used) return;
    for (int k = 0; k < CEN_KINDS; ++k)
        if (C.pass_max[k] > C.frame_max[k]) C.frame_max[k] = C.pass_max[k];
    memset(C.key, 0, sizeof C.key);
    memset(C.n, 0, sizeof C.n);
    memset(C.pass_max, 0, sizeof C.pass_max);
    C.used = 0;
    ++C.frame_passes;
}
/* Five calls a draw with the census off (debug.pk.exp bit 8 clear): only the
 * test is inlined. */
static __attribute__((noinline, cold)) void census_add_on(int kind, GLuint name)
{
    if (G.cur_fbo != C.fbo) { census_end_pass(); C.fbo = G.cur_fbo; }
    ++C.sum_calls[kind];
    if (C.used >= CEN_SLOTS * 3 / 4) return;
    uint64_t key = ((uint64_t)(kind + 1) << 32) | name;
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 53) & (CEN_SLOTS - 1);
    while (C.key[h] && C.key[h] != key) h = (h + 1) & (CEN_SLOTS - 1);
    if (!C.key[h]) { C.key[h] = key; ++C.used; }
    uint32_t v = ++C.n[h];
    if (v > C.pass_max[kind]) C.pass_max[kind] = v;
}
static inline __attribute__((always_inline)) void census_add(int kind, GLuint name)
{
    if (__builtin_expect((Q.exp & 8) != 0, 0)) census_add_on(kind, name);
}
static void census_frame(void)
{
    static uint64_t frames, flushes0;
    if (G.flush_uses && ++frames % 600 == 0) {
        LOGGL("flushes for dynamic buffers: %.2f/frame", (double)(G.dyn_flushes - flushes0) / 600.0);
        flushes0 = G.dyn_flushes;
    }
    if (!(Q.exp & 8)) return;
    census_end_pass();
    C.fbo = (GLuint)-2;
    for (int k = 0; k < CEN_KINDS; ++k) { C.sum_max[k] += C.frame_max[k]; C.frame_max[k] = 0; }
    C.sum_passes += C.frame_passes; C.frame_passes = 0;
    if (++C.frames % 600) return;
    LOGGL("QA uses of the most used object in a pass (frame max, avg): VB %.0f IB %.0f texture %.0f UBO %.0f "
          "attrib pointer %.0f dynamic VB %.0f dynamic IB %.0f; per frame: VB %.0f IB %.0f texture %.0f UBO %.0f attrib pointer %.0f, passes %.1f",
          C.sum_max[CEN_VB] / 600.0, C.sum_max[CEN_IB] / 600.0, C.sum_max[CEN_TEX] / 600.0, C.sum_max[CEN_UBO] / 600.0,
          C.sum_max[CEN_ATTRIB] / 600.0, C.sum_max[CEN_DVB] / 600.0, C.sum_max[CEN_DIB] / 600.0, C.sum_calls[CEN_VB] / 600.0, C.sum_calls[CEN_IB] / 600.0,
          C.sum_calls[CEN_TEX] / 600.0, C.sum_calls[CEN_UBO] / 600.0, C.sum_calls[CEN_ATTRIB] / 600.0, C.sum_passes / 600.0);
    memset(C.sum_max, 0, sizeof C.sum_max);
    memset(C.sum_calls, 0, sizeof C.sum_calls);
    C.sum_passes = 0;
}

static int upload_block(int binding, const void *data, uint32_t size)
{
    if (!size) return 1;
    if (size <= sizeof G.last_block[0] && size == G.last_block_size[binding] && !memcmp(G.last_block[binding], data, size)) return 1;
    uint32_t aligned = (size + G.ring_align - 1) / G.ring_align * G.ring_align;
    if (aligned > G.ring_chunk_size) return 0;
    if (G.ring_used + aligned > G.ring_chunk_size) abort(); /* upload_blocks reserved the draw */
    const uint32_t c = G.ring_chunk;
    const GLintptr at = G.ring_base[c] + (GLintptr)G.ring_used;
    if (G.ring_map[c]) memcpy(G.ring_map[c] + G.ring_used, data, size);
    else {
        glBindBuffer(GL_UNIFORM_BUFFER, G.ring_name[c]);
        /* No GL_MAP_INVALIDATE_RANGE_BIT: with it Qualcomm's driver garbles bytes outside the range that queued draws still read (The Sims 2, Adreno 650/735, 2026-11-22; wiki note 23). */
        void *dst = glMapBufferRange(GL_UNIFORM_BUFFER, at, (GLsizeiptr)size,
            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
        if (!dst) return 0;
        memcpy(dst, data, size);
        if (!glUnmapBuffer(GL_UNIFORM_BUFFER)) return 0;
    }
    glBindBufferRange(GL_UNIFORM_BUFFER, (GLuint)binding, G.ring_name[c], at, size);
    census_add(CEN_UBO, G.ring_name[c]);
    G.last_block_offset[binding] = at;
    G.ring_used += aligned;
    if (size <= sizeof G.last_block[0]) { memcpy(G.last_block[binding], data, size); G.last_block_size[binding] = size; }
    else G.last_block_size[binding] = 0;
    return 1;
}

/* Reserve the worst case before any upload. A chunk switch invalidates cached
 * bindings, so the reservation must include their re-uploads as well. */
static int upload_blocks(const void *const data[4], const uint32_t sizes[4])
{
    if (G.sync_failed) return 0;
    uint32_t bytes = 0;
    for (unsigned i = 0; i < 4; ++i)
        bytes += (sizes[i] + G.ring_align - 1) / G.ring_align * G.ring_align;
    if (bytes > G.ring_chunk_size) abort();
    if (G.ring_used + bytes > G.ring_chunk_size && !ring_next_chunk()) return 0;
    for (unsigned i = 0; i < 4; ++i) if (!upload_block((int)i, data[i], sizes[i])) {
        memset(G.last_block_size, 0, sizeof G.last_block_size);
        if (!G.uniform_failure_logged++) LOGGL("uniform upload failed; skipping draw until all bindings upload successfully");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------- vertex input */
static int gl_vertex_format(uint8_t type, GLint *size, GLenum *gltype, GLboolean *norm)
{
    switch (type) {
    case 0: *size = 1; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 1: *size = 2; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 2: *size = 3; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 3: *size = 4; *gltype = GL_FLOAT; *norm = GL_FALSE; return 1;
    case 4: *size = 4; *gltype = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return 1;
    case 5: *size = 4; *gltype = GL_UNSIGNED_BYTE; *norm = GL_FALSE; return 1;
    case 6: *size = 2; *gltype = GL_SHORT; *norm = GL_FALSE; return 1;
    case 7: *size = 4; *gltype = GL_SHORT; *norm = GL_FALSE; return 1;
    case 8: *size = 4; *gltype = GL_UNSIGNED_BYTE; *norm = GL_TRUE; return 1;
    case 9: *size = 2; *gltype = GL_SHORT; *norm = GL_TRUE; return 1;
    case 10: *size = 4; *gltype = GL_SHORT; *norm = GL_TRUE; return 1;
    case 11: *size = 2; *gltype = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return 1;
    case 12: *size = 4; *gltype = GL_UNSIGNED_SHORT; *norm = GL_TRUE; return 1;
    case 13: *size = 4; *gltype = GL_UNSIGNED_INT_2_10_10_10_REV; *norm = GL_FALSE; return 1;
    case 14: *size = 4; *gltype = GL_INT_2_10_10_10_REV; *norm = GL_TRUE; return 1;
    case 15: *size = 2; *gltype = GL_HALF_FLOAT; *norm = GL_FALSE; return 1;
    case 16: *size = 4; *gltype = GL_HALF_FLOAT; *norm = GL_FALSE; return 1;
    default: return 0;
    }
}

static int setup_vertices(pkr_device *d, const gl_program *p, int32_t base_vertex)
{
    const pkr_decl *decl = &d->st.decl;
    uint32_t wanted = 0;
    for (int a = 0; a < p->attr_count; ++a) {
        int loc = p->attr_loc[a];
        const pkr_element *e = NULL;
        for (int i = 0; i < decl->count; ++i) {
            const pkr_element *c = &decl->el[i];
            int usage = c->usage;
            if (!p->vs && usage == 9) usage = 0;   /* POSITIONT feeds the generated half's position */
            if (usage == p->attr_usage[a] && c->usage_index == p->attr_index[a]) { e = c; break; }
        }
        if (!e || e->stream >= 8 || !d->st.streams[e->stream].buf) continue;
        const pkr_buffer *b = d->st.streams[e->stream].buf;
        /* a buffer that keeps its name is not looked up (a cache miss per stream and draw) */
        GLuint name = b->gl_name;
        gl_buf *g = name ? NULL : (gl_buf *)b->backend;
        if (g) { if (g->invalid) return 0; name = g->name; }
        GLint size; GLenum type; GLboolean norm;
        if (!name || !gl_vertex_format(e->type, &size, &type, &norm)) continue;
        if (g) {
            buf_mark_used(b);
            if (g->persistent && G.flush_uses) dyn_use(g);
        }
        census_add(g && g->persistent ? CEN_DVB : CEN_VB, name);
        /* GLES 3.1 vertex attribute binding: the format (with the element's offset in the vertex)
         * changes with the declaration, the buffer per stream: one glBindVertexBuffer per stream
         * that moved instead of a glBindBuffer + glVertexAttribPointer per attribute (with the index
         * buffer binds 2.9 of the 6.3 recorded GL calls per draw, C1L5 Enclave, 2026-11-25). Needs the
         * VAO bound at start (BindVertexBuffer is an error on the default one). */
        const GLuint s = e->stream;
        const GLsizei stride = (GLsizei)d->st.streams[s].stride;
        const GLintptr offset = (GLintptr)d->st.streams[s].offset + (GLintptr)((int64_t)base_vertex * stride);
        wanted |= 1u << loc;
        if (base_vertex < 0) {
            /* A negative base vertex emulated on GLES 3.1: BindVertexBuffer refuses a negative offset
             * (GL_INVALID_VALUE), the attribute pointer takes the wrapped byte offset as before. It also
             * sets binding `loc`, so every cached format and binding is unknown afterwards (found by
             * Grok 4.7's review, 2026-11-25). */
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glVertexAttribPointer((GLuint)loc, size, type, norm, stride, (const void *)(uintptr_t)(offset + (GLintptr)e->offset));
            for (int i = 0; i < 16; ++i) G.attr[i].set = 0;
            for (int i = 0; i < 8; ++i) G.vb[i].set = 0;
            continue;
        }
        if (!G.attr[loc].set || G.attr[loc].size != size || G.attr[loc].type != type || G.attr[loc].norm != norm ||
            G.attr[loc].relative != e->offset) {
            glVertexAttribFormat((GLuint)loc, size, type, norm, e->offset);
            G.attr[loc].size = size; G.attr[loc].type = type; G.attr[loc].norm = norm; G.attr[loc].relative = e->offset;
        }
        if (!G.attr[loc].set || G.attr[loc].binding != s) { glVertexAttribBinding((GLuint)loc, s); G.attr[loc].binding = s; }
        G.attr[loc].set = 1;
        if (!G.vb[s].set || G.vb[s].buf != name || G.vb[s].offset != offset || G.vb[s].stride != stride) {
            glBindVertexBuffer(s, name, offset, stride);
            census_add(CEN_ATTRIB, name);
            G.vb[s].buf = name; G.vb[s].offset = offset; G.vb[s].stride = stride; G.vb[s].set = 1;
        }
    }
    uint32_t change = wanted ^ G.enabled_attribs;
    for (int loc = 0; loc < 16; ++loc) {
        if (!(change & (1u << loc))) continue;
        if (wanted & (1u << loc)) glEnableVertexAttribArray((GLuint)loc);
        else { glDisableVertexAttribArray((GLuint)loc); glVertexAttrib4f((GLuint)loc, 0, 0, 0, 1); }
    }
    G.enabled_attribs = wanted;
    return (wanted & 1u) != 0 || p->vs != NULL;
}

/* ------------------------------------------------------------- samplers */
static GLenum gl_cmp(uint32_t f) { return f >= 1 && f <= 8 ? GL_NEVER + f - 1 : GL_ALWAYS; }

static GLuint sampler_for(const uint32_t *ss, int has_mips)
{
    uint32_t mag = ss[5], min = ss[6], mip = has_mips ? ss[7] : 0;
    uint32_t au = ss[1], av = ss[2], aw = ss[3];
    uint32_t aniso = min == 3 ? (ss[10] ? ss[10] : 1) : 1;
    uint64_t key = (uint64_t)mag | (uint64_t)min << 4 | (uint64_t)mip << 8 | (uint64_t)au << 12 | (uint64_t)av << 16 |
                   (uint64_t)aw << 20 | (uint64_t)aniso << 24;
    for (int i = 0; i < G.sampler_count; ++i) if (G.samplers[i].key == key) return G.samplers[i].name;
    GLuint s;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, mag == 1 ? GL_NEAREST : GL_LINEAR);
    GLenum minf;
    int lin = min != 1;
    if (mip == 0) minf = lin ? GL_LINEAR : GL_NEAREST;
    else if (mip == 1) minf = lin ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
    else minf = lin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, (GLint)minf);
    static const GLint wraps[6] = { GL_REPEAT, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_MIRRORED_REPEAT };
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wraps[au < 6 ? au : 1]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wraps[av < 6 ? av : 1]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_R, wraps[aw < 6 ? aw : 1]);
    if (G.has_aniso && aniso > 1) glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY_EXT, (float)(aniso < G.max_aniso ? aniso : G.max_aniso));
    if (G.sampler_count < 256) { G.samplers[G.sampler_count].key = key; G.samplers[G.sampler_count].name = s; ++G.sampler_count; }
    return s;
}

static void ensure_dummies(void)
{
    if (G.dummy_ready) return;
    static const uint8_t black[4] = {0, 0, 0, 255};
    glGenTextures(3, G.dummy);
    glActiveTexture(GL_TEXTURE31); G.active_unit = 31;
    glBindTexture(GL_TEXTURE_2D, G.dummy[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glBindTexture(GL_TEXTURE_CUBE_MAP, G.dummy[1]);
    glTexStorage2D(GL_TEXTURE_CUBE_MAP, 1, GL_RGBA8, 1, 1);
    for (int f = 0; f < 6; ++f) glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black);
    glBindTexture(GL_TEXTURE_3D, G.dummy[2]);
    glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA8, 1, 1, 1);
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, black);
    G.tex_unit[31] = G.dummy[2]; G.tex_target[31] = GL_TEXTURE_3D;
    G.dummy_ready = 1;
}

static void bind_textures(pkr_device *d, const gl_program *p, const pkr_draw *draw)
{
    uint32_t mask = p->ps_samplers;
    for (uint32_t s = 0; s < (draw->ps ? 16u : 8u); ++s) {
        if (!(mask & (1u << s))) continue;
        const pkr_texture *t = d->st.textures[s];
        gl_tex *g = t ? (gl_tex *)t->backend : NULL;
        GLuint unit = 4 + s;
        uint32_t want_kind = draw->ps ? (draw->ps->sampler_types >> (2 * s)) & 3u : (t ? (uint32_t)t->kind : 0u);
        GLenum want = want_kind == 1 ? GL_TEXTURE_CUBE_MAP : want_kind == 2 ? GL_TEXTURE_3D : GL_TEXTURE_2D;
        if (!g || !g->name || g->target != want) {
            ensure_dummies();
            bind_unit_texture(unit, want, G.dummy[want_kind > 2 ? 0 : want_kind]);
            continue;
        }
        bind_unit_texture(unit, g->target, g->name);
        census_add(CEN_TEX, g->name);
        GLuint sampler = sampler_for(d->st.ss[s], t->levels > 1);
        if (G.sampler_unit[unit] != sampler) { glBindSampler(unit, sampler); G.sampler_unit[unit] = sampler; }
    }
}

/* ------------------------------------------------------------- raster state */
static GLenum gl_blend(uint32_t b)
{
    switch (b) {
    case 1: return GL_ZERO; case 2: return GL_ONE; case 3: return GL_SRC_COLOR; case 4: return GL_ONE_MINUS_SRC_COLOR;
    case 5: return GL_SRC_ALPHA; case 6: return GL_ONE_MINUS_SRC_ALPHA; case 7: return GL_DST_ALPHA;
    case 8: return GL_ONE_MINUS_DST_ALPHA; case 9: return GL_DST_COLOR; case 10: return GL_ONE_MINUS_DST_COLOR;
    case 11: return GL_SRC_ALPHA_SATURATE; case 14: return GL_CONSTANT_COLOR; case 15: return GL_ONE_MINUS_CONSTANT_COLOR;
    default: return GL_ONE;
    }
}

static GLenum gl_stencil_op(uint32_t op)
{
    static const GLenum ops[9] = { GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP };
    return op < 9 ? ops[op] : GL_KEEP;
}

/* The raster state last set by apply_raster (valid while G.raster_valid is 1). */
static struct {
    GLboolean depth_test, depth_mask, stencil_test, blend, cull, scissor_test;
    GLenum depth_func, st_func, st_op[3], blend_src, blend_dst, blend_eq, cull_face;
    GLint st_ref;
    GLuint st_rmask, st_wmask;
    uint32_t color_mask, depth_range[2];
    GLint vp[4], sc[4];
    uint32_t stale;               /* 1 stencil function/ops/mask, 2 blend function/equation, 4 cull face, 8 scissor box */
} RS;

static void apply_raster(pkr_device *d)
{
    const uint32_t *rs = d->st.rs;
    int depth_ok = !d->st.depth.none;
    /* Skip the whole state when nothing it reads changed since the last draw. */
    uint32_t key[40];
    static const uint16_t fields[] = { 7, 23, 14, 52, 53, 54, 55, 56, 57, 58, 59, 27, 19, 20, 171, 168, 22, 174 };
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof fields / sizeof fields[0]; ++i) key[n++] = rs[fields[i]];
    key[n++] = (uint32_t)depth_ok;
    key[n++] = (uint32_t)d->st.viewport.x; key[n++] = (uint32_t)d->st.viewport.y;
    key[n++] = (uint32_t)d->st.viewport.w; key[n++] = (uint32_t)d->st.viewport.h;
    memcpy(&key[n++], &d->st.viewport.minz, 4); memcpy(&key[n++], &d->st.viewport.maxz, 4);
    memcpy(&key[n++], &G.target_scale, 4);
    key[n++] = (uint32_t)d->st.scissor.l; key[n++] = (uint32_t)d->st.scissor.t;
    key[n++] = (uint32_t)d->st.scissor.r; key[n++] = (uint32_t)d->st.scissor.b;
    if (G.raster_valid && !memcmp(key, G.raster_cache, n * 4)) return;
    memcpy(G.raster_cache, key, n * 4);
    /* Only the GL states that differ from the last ones set are called; all of them after
     * anything else touched the state (raster_valid 0). The parameters of a test that is off
     * then stay unknown (RS.stale) until it is on again. */
    const int full = !G.raster_valid;
    G.raster_valid = 1;
    if (full) RS.stale = 15u;
#define RS_SET(force, field, value) ((force) || RS.field != (value) ? (RS.field = (value), 1) : 0)
#define RS_CHANGED(field, value) RS_SET(full, field, value)
    /* depth */
    const GLboolean ztest = depth_ok && rs[7] != 0;
    if (RS_CHANGED(depth_test, ztest)) { if (ztest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); }
    const GLenum zfunc = gl_cmp(rs[23]);
    if (RS_CHANGED(depth_func, zfunc)) glDepthFunc(zfunc);
    const GLboolean zwrite = depth_ok && rs[14] ? GL_TRUE : GL_FALSE;
    if (RS_CHANGED(depth_mask, zwrite)) glDepthMask(zwrite);
    /* stencil */
    const GLboolean stencil = depth_ok && rs[52];
    if (RS_CHANGED(stencil_test, stencil)) { if (stencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST); }
    if (stencil) {
        const int f = (RS.stale & 1u) != 0;
        RS.stale &= ~1u;
        const GLenum sf = gl_cmp(rs[56]);
        const GLint sref = (GLint)(rs[57] & 0xFF);
        if (RS_SET(f, st_func, sf) | RS_SET(f, st_ref, sref) | RS_SET(f, st_rmask, rs[58])) glStencilFunc(sf, sref, rs[58]);
        const GLenum o0 = gl_stencil_op(rs[53]), o1 = gl_stencil_op(rs[54]), o2 = gl_stencil_op(rs[55]);
        if (RS_SET(f, st_op[0], o0) | RS_SET(f, st_op[1], o1) | RS_SET(f, st_op[2], o2)) glStencilOp(o0, o1, o2);
        if (RS_SET(f, st_wmask, rs[59])) glStencilMask(rs[59]);
    }
    /* blend */
    const GLboolean blend = rs[27] != 0;
    if (RS_CHANGED(blend, blend)) { if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND); }
    if (blend) {
        const int f = (RS.stale & 2u) != 0;
        RS.stale &= ~2u;
        const GLenum bs = gl_blend(rs[19]), bd = gl_blend(rs[20]);
        if (RS_SET(f, blend_src, bs) | RS_SET(f, blend_dst, bd)) glBlendFunc(bs, bd);
        static const GLenum ops[6] = { GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX };
        const GLenum be = ops[rs[171] < 6 ? rs[171] : 1];
        if (RS_SET(f, blend_eq, be)) glBlendEquation(be);
    }
    const uint32_t cw = rs[168] & 15u;
    if (RS_CHANGED(color_mask, cw)) glColorMask((cw & 1) != 0, (cw & 2) != 0, (cw & 4) != 0, (cw & 8) != 0);
    /* cull: targets are stored top-down, so D3D's clockwise front is GL's CCW. */
    const GLboolean cull = rs[22] != 1;
    if (RS_CHANGED(cull, cull)) { if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE); }
    if (full) glFrontFace(GL_CCW);
    if (cull) {
        const int f = (RS.stale & 4u) != 0;
        RS.stale &= ~4u;
        const GLenum face = rs[22] == 2 ? GL_FRONT : GL_BACK;
        if (RS_SET(f, cull_face, face)) glCullFace(face);
    }
    /* viewport and scissor, scaled to the physical back buffer */
    float k = G.target_scale;
    const GLint vx = (GLint)((float)d->st.viewport.x * k), vy = (GLint)((float)d->st.viewport.y * k);
    const GLsizei vw = (GLsizei)((float)d->st.viewport.w * k), vh = (GLsizei)((float)d->st.viewport.h * k);
    if (RS_CHANGED(vp[0], vx) | RS_CHANGED(vp[1], vy) | RS_CHANGED(vp[2], vw) | RS_CHANGED(vp[3], vh)) glViewport(vx, vy, vw, vh);
    uint32_t zr0, zr1;
    memcpy(&zr0, &d->st.viewport.minz, 4); memcpy(&zr1, &d->st.viewport.maxz, 4);
    if (RS_CHANGED(depth_range[0], zr0) | RS_CHANGED(depth_range[1], zr1)) glDepthRangef(d->st.viewport.minz, d->st.viewport.maxz);
    const GLboolean scissor = rs[174] != 0;
    if (RS_CHANGED(scissor_test, scissor)) { if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST); }
    if (scissor) {
        int32_t l = d->st.scissor.l, t = d->st.scissor.t, r = d->st.scissor.r, b = d->st.scissor.b;
        if (r < l) r = l;
        if (b < t) b = t;
        const GLint sx = (GLint)((float)l * k), sy = (GLint)((float)t * k);
        const GLsizei sw = (GLsizei)((float)(r - l) * k), sh = (GLsizei)((float)(b - t) * k);
        const int f = (RS.stale & 8u) != 0;
        RS.stale &= ~8u;
        if (RS_SET(f, sc[0], sx) | RS_SET(f, sc[1], sy) | RS_SET(f, sc[2], sw) | RS_SET(f, sc[3], sh)) glScissor(sx, sy, sw, sh);
    }
#undef RS_CHANGED
#undef RS_SET
}

/* ------------------------------------------------------------- frame */
static void gl_begin_frame(pkr_device *d)
{
    follow_window();
    frames_recover();
    G.ring_frame_retirement = d->samples > 1;
    if (G.ring_frame_retirement) {
        /* The preceding present left the scene unbound. Poll and delete old
         * single-sample-mode fences here, before any multisampled draw. */
        frames_poll();
        frames_recover();
        for (uint32_t c = 0; c < G.ring_chunks; ++c) {
            if (G.ring_fence[c] && G.ring_frame[c] <= G.completed) {
                glDeleteSync(G.ring_fence[c]);
                G.ring_fence[c] = 0;
            }
        }
    }
    if (G.buf_extra_bytes) { frames_poll(); frames_recover(); buf_retire_extra(); }
}

/* A render target cleared whole starts the frame on a copy the GPU is done with (gl_tex). */
static void rt_next_version(gl_tex *t)
{
    if (t->renamed == G.frame) return;
    t->ver_used[t->cur] = G.frame;
    uint8_t next = (uint8_t)((t->cur + 1) % GL_RT_VERSIONS);
    if (!t->ver[next]) {
        glGenTextures(1, &t->ver[next]);
        bind_unit_texture(31, GL_TEXTURE_2D, t->ver[next]);
        glTexStorage2D(GL_TEXTURE_2D, 1, t->internal, t->w, t->h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, t->swizzle[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, t->swizzle[1]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, t->swizzle[2]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, t->swizzle[3]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        gl_check("render target version");
    } else if (t->ver_used[next] > G.completed) {
        frames_poll();
        if (t->ver_used[next] > G.completed) { ++G.rt_waits; if (!frames_wait(t->ver_used[next])) return; }
    }
    t->cur = next;
    t->name = t->ver[next];
    t->renamed = G.frame;
    ++G.rt_renames;
}

static void rt_clear_rename(pkr_device *d, uint32_t flags)
{
    const pkr_state *s = &d->st;
    if (!(flags & 1) || !s->color.tex || s->color.face || s->rs[174]) return;
    gl_tex *t = (gl_tex *)s->color.tex->backend;
    if (!t || !t->rt) return;
    if (s->viewport.x > 0 || s->viewport.y > 0 || (int64_t)s->viewport.x + s->viewport.w < t->w ||
        (int64_t)s->viewport.y + s->viewport.h < t->h) return;
    rt_next_version(t);
}

static void gl_clear(pkr_device *d, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    rt_clear_rename(d, flags);
    if (G.sync_failed) return;
    bind_targets(d);
    ++PT.clears;
    G.raster_valid = 0;
    float k = G.target_scale;
    int32_t x0 = d->st.viewport.x, y0 = d->st.viewport.y, x1 = x0 + d->st.viewport.w, y1 = y0 + d->st.viewport.h;
    if (d->st.rs[174]) {
        if (d->st.scissor.l > x0) x0 = d->st.scissor.l;
        if (d->st.scissor.t > y0) y0 = d->st.scissor.t;
        if (d->st.scissor.r < x1) x1 = d->st.scissor.r;
        if (d->st.scissor.b < y1) y1 = d->st.scissor.b;
    }
    if (x1 <= x0 || y1 <= y0) return;
    int full = x0 <= 0 && y0 <= 0 && (uint32_t)x1 >= G.target_w && (uint32_t)y1 >= G.target_h;
    if (full) glDisable(GL_SCISSOR_TEST);
    else {
        glEnable(GL_SCISSOR_TEST);
        glScissor((GLint)((float)x0 * k), (GLint)((float)y0 * k), (GLsizei)((float)(x1 - x0) * k), (GLsizei)((float)(y1 - y0) * k));
    }
    GLbitfield bits = 0;
    if (flags & 1) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor((float)((color >> 16) & 255) / 255.0f, (float)((color >> 8) & 255) / 255.0f,
            (float)(color & 255) / 255.0f, (float)(color >> 24) / 255.0f);
        bits |= GL_COLOR_BUFFER_BIT;
    }
    if (!d->st.depth.none) {
        if (flags & 2) { glDepthMask(GL_TRUE); glClearDepthf(z); bits |= GL_DEPTH_BUFFER_BIT; }
        if (flags & 4) { glStencilMask(0xFF); glClearStencil((GLint)stencil); bits |= GL_STENCIL_BUFFER_BIT; }
    }
    if (bits) glClear(bits);
    gl_check("clear");
}

static GLenum gl_prim(uint32_t type)
{
    switch (type) {
    case 1: return GL_POINTS; case 2: return GL_LINES; case 3: return GL_LINE_STRIP;
    case 5: return GL_TRIANGLE_STRIP; case 6: return GL_TRIANGLE_FAN; default: return GL_TRIANGLES;
    }
}

/* ---- QA bloom probe (debug.pk.bloomlog) */
static int bl_luma(GLuint tex, float *mean, float *mx)
{
    if (!tex) return 0;
    if (!BL.fbo) {
        glGenTextures(1, &BL.tex);
        bind_unit_texture(31, GL_TEXTURE_2D, BL.tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
        glGenFramebuffers(1, &BL.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, BL.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, BL.tex, 0);
    }
    GLuint src_fbo = fbo_for(tex, 0, 0, 0, GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, BL.fbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, 512, 512, 0, 0, 16, 16, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    uint8_t px[16 * 16 * 4];
    glBindFramebuffer(GL_FRAMEBUFFER, BL.fbo);
    glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    float sum = 0, m = 0;
    for (int i = 0; i < 256; ++i) {
        float l = 0.3f * px[i * 4] + 0.59f * px[i * 4 + 1] + 0.11f * px[i * 4 + 2];
        sum += l;
        if (l > m) m = l;
    }
    *mean = sum / 256.0f; *mx = m;
    return 1;
}

static int bl_is512(const pkr_texture *t) { return t && t->width == 512 && t->height == 512; }

/* after gl_copy_backbuffer: the source of the chain; starts the draw ring */
static void bl_after_copy(pkr_texture *dst)
{
    gl_tex *t = (gl_tex *)dst->backend;
    BL.ring_n = 0;
    BL.src_valid = 0;
    if (!bl_is512(dst) || !t) return;
    BL.src_valid = bl_luma(t->name, &BL.src_mean, &BL.src_max);
}

/* top of gl_draw (before bind_targets): the composite reads the last 512x512 target */
static void bl_pre_draw(pkr_device *d, const pkr_draw *draw)
{
    const pkr_state *s = &d->st;
    (void)draw;
    if (s->color.tex || s->color.none) return;                       /* back buffer draws only */
    const pkr_texture *t0 = s->textures[0];
    if (!bl_is512(t0) || !t0->render_target) return;
    gl_tex *g = (gl_tex *)t0->backend;
    if (!g || !g->name) return;
    ++BL.comp_n;
    if (BL.comp_valid) return;
    BL.comp_valid = 1;
    BL.t1_valid = bl_luma(g->name, &BL.t1_mean, &BL.t1_max);
    BL.last_rt = 0;
    const uint32_t *ss = s->ss[0];
    snprintf(BL.comp, sizeof BL.comp, "blend=%u/%u/%u mask=%x vp=%d,%d,%d,%d sc=%u:%d,%d,%d,%d fog=%u filt=mag%u/min%u/mip%u wrap=%u/%u",
        s->rs[27], s->rs[19], s->rs[20], s->rs[168] & 15u, s->viewport.x, s->viewport.y, s->viewport.w, s->viewport.h,
        s->rs[174], s->scissor.l, s->scissor.t, s->scissor.r, s->scissor.b, s->rs[28], ss[5], ss[6], ss[7], ss[1], ss[2]);
}

/* after the program is bound: record bloom passes and back buffer draws that sample a 512x512 texture */
static void bl_record_draw(pkr_device *d, const pkr_draw *draw, const gl_program *p)
{
    const pkr_state *s = &d->st;
    int rt512 = s->color.tex && bl_is512(s->color.tex);
    if (rt512) {
        ++BL.passes;
        gl_tex *g = (gl_tex *)s->color.tex->backend;
        if (g && g->name) BL.last_rt = g->name;
    }
    const pkr_texture *t0 = s->textures[0];
    int bb = !s->color.tex && !s->color.none;
    int samples512 = 0;
    for (int i = 0; i < 4; ++i) if (bl_is512(s->textures[i])) samples512 = 1;
    if (!rt512 && !(bb && samples512)) return;
    if (BL.ring_n >= 64) return;
    bl_draw *r = &BL.ring[BL.ring_n++];
    memset(r, 0, sizeof *r);
    r->kind = rt512 ? 1 : 2;
    r->prog = p->name;
    r->ps_hash = draw->ps ? draw->ps->hash : 0;
    r->vs_hash = draw->vs ? draw->vs->hash : 0;
    r->blend = s->rs[27]; r->bsrc = s->rs[19]; r->bdst = s->rs[20];
    memcpy(r->c, s->ps_f, sizeof r->c);
    if (rt512) { gl_tex *g = (gl_tex *)s->color.tex->backend; r->tgt = g ? g->name : 0; }
    if (t0) { gl_tex *g = (gl_tex *)t0->backend; r->tex = g ? g->name : 0; r->tw = t0->width; r->th = t0->height; }
}

static void bl_dump(const char *why)
{
    for (uint32_t i = 0; i < BL.ring_n && i < 64; ++i) {
        const bl_draw *r = &BL.ring[i];
        void_log("[bloomlog] %s f=%llu d%u %s tgt=%u prog=%u ps=%08x vs=%08x blend=%u/%u/%u tex0=%u %ux%u c0=%g,%g,%g,%g c1=%g,%g,%g,%g c2=%g,%g,%g,%g c3=%g,%g,%g,%g",
            why, (unsigned long long)BL.frame, i, r->kind == 1 ? "RT512" : "BB", r->tgt, r->prog, r->ps_hash, r->vs_hash, r->blend, r->bsrc, r->bdst,
            r->tex, r->tw, r->th, r->c[0][0], r->c[0][1], r->c[0][2], r->c[0][3], r->c[1][0], r->c[1][1], r->c[1][2], r->c[1][3],
            r->c[2][0], r->c[2][1], r->c[2][2], r->c[2][3], r->c[3][0], r->c[3][1], r->c[3][2], r->c[3][3]);
    }
}

/* start of gl_present */
static void bl_frame(pkr_device *d)
{
    ++BL.frame;
    if (!BL.comp_valid && BL.last_rt) BL.t1_valid = bl_luma(BL.last_rt, &BL.t1_mean, &BL.t1_max);
    int jump = 0;
    if (BL.t1_valid && BL.t1_mean > 80.0f) jump = 1;
    if (BL.prev_valid) {
        if (BL.t1_valid && fabsf(BL.t1_mean - BL.prev_t1) > 12.0f) jump = 1;
        if (BL.src_valid && fabsf(BL.src_mean - BL.prev_src) > 12.0f) jump = 1;
    }
    if (jump) {
        uint64_t now = pkr_now_ns();
        if (!BL.jump_t0 || now - BL.jump_t0 > 60000000000ull) { BL.jump_t0 = now; BL.jump_n = 0; }
        if (BL.jump_n++ >= 20) jump = 0;
    }
    if (jump) {
        void_log("[bloomlog] JUMP f=%llu src=%.1f/%.1f t1=%.1f/%.1f prev=%.1f/%.1f passes=%u scale=%.3f bb=%ux%u ui=%d comps=%u %s draws=%u",
            (unsigned long long)BL.frame, BL.src_valid ? BL.src_mean : -1.0f, BL.src_valid ? BL.src_max : -1.0f,
            BL.t1_valid ? BL.t1_mean : -1.0f, BL.t1_valid ? BL.t1_max : -1.0f, BL.prev_src, BL.prev_t1, BL.passes,
            G.target_scale, G.bb_w, G.bb_h, d->ui_promoted, BL.comp_n, BL.comp_valid ? BL.comp : "no-composite", BL.ring_n);
        bl_dump("JUMPDRAW");
    } else if (BL.first_frames < 3) {
        void_log("[bloomlog] f=%llu src=%.1f/%.1f t1=%.1f/%.1f passes=%u scale=%.3f bb=%ux%u ui=%d comps=%u %s",
            (unsigned long long)BL.frame, BL.src_valid ? BL.src_mean : -1.0f, BL.src_valid ? BL.src_max : -1.0f,
            BL.t1_valid ? BL.t1_mean : -1.0f, BL.t1_valid ? BL.t1_max : -1.0f, BL.passes, G.target_scale, G.bb_w, G.bb_h,
            d->ui_promoted, BL.comp_n, BL.comp_valid ? BL.comp : "no-composite");
    }
    if (BL.first_frames < 3 && BL.ring_n && BL.src_valid) { bl_dump("FIRST"); ++BL.first_frames; }
    float v[2] = { BL.src_mean, BL.t1_mean };
    int ok[2] = { BL.src_valid, BL.t1_valid };
    for (int i = 0; i < 2; ++i) {
        if (!ok[i]) continue;
        if (!BL.s_n || v[i] < BL.s_min[i]) BL.s_min[i] = v[i];
        if (!BL.s_n || v[i] > BL.s_max[i]) BL.s_max[i] = v[i];
        BL.s_sum[i] += v[i];
    }
    if (BL.src_valid || BL.t1_valid) ++BL.s_n;
    if ((BL.frame % 120) == 0) {
        float n = BL.s_n ? (float)BL.s_n : 1.0f;
        void_log("[bloomlog] f=%llu src mean min/avg/max %.1f/%.1f/%.1f t1 mean min/avg/max %.1f/%.1f/%.1f over %u frames",
            (unsigned long long)BL.frame, BL.s_min[0], BL.s_sum[0] / n, BL.s_max[0], BL.s_min[1], BL.s_sum[1] / n, BL.s_max[1], BL.s_n);
        memset(BL.s_min, 0, sizeof BL.s_min); memset(BL.s_sum, 0, sizeof BL.s_sum); memset(BL.s_max, 0, sizeof BL.s_max);
        BL.s_n = 0;
    }
    if (BL.src_valid) BL.prev_src = BL.src_mean;
    if (BL.t1_valid) BL.prev_t1 = BL.t1_mean;
    if (BL.src_valid || BL.t1_valid) BL.prev_valid = 1;
    BL.src_valid = BL.t1_valid = 0;
    BL.passes = 0; BL.last_rt = 0; BL.comp_valid = 0; BL.comp_n = 0; BL.ring_n = 0;
}

static void gl_draw(pkr_device *d, const pkr_draw *draw)
{
    if (G.sync_failed) return;
    if (__builtin_expect(BL.on, 0)) bl_pre_draw(d, draw);
    bind_targets(d);
    ++PT.draws;
    gl_program *p = program_get(d, draw);
    if (!p) return;
    if (G.cur_program != p->name) { glUseProgram(p->name); G.cur_program = p->name; }
    if (__builtin_expect(BL.on, 0)) bl_record_draw(d, draw, p);
    int32_t emulate_base = draw->indexed && !G.has_base_vertex ? draw->base_vertex : 0;
    if (!setup_vertices(d, p, emulate_base)) return;
    /* uniform blocks */
    static uint8_t constants[2][256 * 16 + 64 * 16];
    static pkr_ff_uniforms ff;
    uint32_t sizes[4] = {0, 0, 0, 64};
    if (draw->vs) sizes[0] = pkr_shader_pack_constants(draw->vs, &d->st, constants[0], sizeof constants[0]);
    if (draw->ps) sizes[1] = pkr_shader_pack_constants(draw->ps, &d->st, constants[1], sizeof constants[1]);
    if (!draw->vs || !draw->ps) { pkr_ff_uniforms_fill(d, &ff); sizes[2] = sizeof ff; }
    float port[16] = {0};
    float vw = (float)(d->st.viewport.w ? d->st.viewport.w : 1) * G.target_scale;
    float vh = (float)(d->st.viewport.h ? d->st.viewport.h : 1) * G.target_scale;
    /* D3D9 pixel centres sit on integer coordinates: half a pixel right and down. */
    port[0] = -1.0f; port[1] = 1.0f / vw; port[2] = 1.0f / vh;
    port[3] = draw->clip_scale;
    port[4] = draw->alpha_ref;
    port[5] = pkr_ps1_projection(&d->st, draw);
    uint32_t fc = d->st.rs[34];
    port[8] = (float)((fc >> 16) & 255) / 255.0f; port[9] = (float)((fc >> 8) & 255) / 255.0f;
    port[10] = (float)(fc & 255) / 255.0f; port[11] = 1.0f;
    port[12] = 1.0f; port[13] = 0.0f;
    const void *blocks[4] = { constants[0], constants[1], &ff, port };
    if (!upload_blocks(blocks, sizes)) return;
    bind_textures(d, p, draw);
    apply_raster(d);
    GLenum prim = gl_prim(draw->primitive);
    if (draw->indexed) {
        const pkr_buffer *ib = d->st.indices;
        if (!ib) return;
        GLuint name = ib->gl_name;
        gl_buf *g = name ? NULL : (gl_buf *)ib->backend;
        if (g) {
            if (g->invalid) return;
            name = g->name;
            buf_mark_used(ib);
            if (g->persistent && G.flush_uses) dyn_use(g);
        }
        if (!name) return;
        census_add(g && g->persistent ? CEN_DIB : CEN_IB, name);
        if (G.cur_ebo != name) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, name); G.cur_ebo = name; }
        GLenum type = ib->index32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
        uintptr_t offset = (uintptr_t)draw->start * (ib->index32 ? 4u : 2u);
        GLint base = G.has_base_vertex ? draw->base_vertex : 0;
        /* QA (debug.pk.glexp bit 2): the range Direct3D gave (MinVertexIndex, NumVertices) */
        GLuint first = 1, last = 0;
        if ((Q.exp & 2) && draw->vertex_count) { first = draw->min_index; last = draw->min_index + draw->vertex_count - 1; }
        glt_draw_elements(prim, (GLsizei)draw->count, type, (const void *)offset, base, first, last);
    } else glDrawArrays(prim, (GLint)draw->start, (GLsizei)draw->count);
    if (G.flush_pending) { glFlush(); G.flush_pending = 0; ++G.pass_id; ++G.dyn_flushes; }
    /* GL errors stay set until read: every 64th draw reads them (a glGetError on the GL thread per
     * draw was 1 of the 6.3 recorded calls per draw, C1L5 Enclave) */
    static uint32_t draw_count;
    if (!(++draw_count & 63)) gl_check("draw");
}

static int gl_copy_backbuffer(pkr_device *d, pkr_texture *dst)
{
    gl_tex *t = (gl_tex *)dst->backend;
    if (!t || !t->name || t->target != GL_TEXTURE_2D) return 0;
    if (pkr_trace_frame) LOGGL("trace interruption: CopyBackBuffer after %u pass draws", PT.draws);
    int ui = d->ui_promoted && G.ui_tex;
    uint32_t sw = ui ? d->bb_width : G.bb_w, sh = ui ? d->bb_height : G.bb_h;
    GLuint src_fbo = fbo_for(ui ? G.ui_tex : G.bb_tex, 0, 0, 0, GL_TEXTURE_2D, 0);   /* the resolved scene */
    GLuint dst_fbo = fbo_for(t->name, 0, 0, 0, GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
    glDisable(GL_SCISSOR_TEST);
    /* Unfiltered like the original's StretchRect(..., D3DTEXF_NONE) into the bloom source (point
     * sampling when the sizes differ): a linear blit averaged neighbours the original never mixes. */
    glBlitFramebuffer(0, 0, (GLint)sw, (GLint)sh, 0, 0, (GLint)dst->width, (GLint)dst->height, GL_COLOR_BUFFER_BIT,
        GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("copy back buffer");
    if (__builtin_expect(BL.on, 0)) bl_after_copy(dst);
    return 1;
}

static int gl_copy_depth(pkr_device *d, pkr_texture *dst)
{
    gl_tex *t = (gl_tex *)dst->backend;
    if (!t || !t->rb) return 0;
    GLuint src_rb = d->st.depth.tex ? ((gl_tex *)d->st.depth.tex->backend)->rb : G.bb_depth;
    /* a multisampled depth may only be resolved 1:1 (GL_INVALID_OPERATION otherwise) */
    if (src_rb == G.bb_depth && d->samples > 1 && (dst->width != G.bb_w || dst->height != G.bb_h)) return 0;
    if (pkr_trace_frame) LOGGL("trace interruption: CopyDepth after %u pass draws", PT.draws);
    GLuint src_fbo = fbo_for(0, 0, 0, src_rb, GL_TEXTURE_2D, 0);
    GLuint dst_fbo = fbo_for(0, 0, 0, t->rb, GL_TEXTURE_2D, 0);
    uint32_t sw = d->st.depth.tex ? d->st.depth.tex->width : G.bb_w, sh = d->st.depth.tex ? d->st.depth.tex->height : G.bb_h;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, (GLint)sw, (GLint)sh, 0, 0, (GLint)dst->width, (GLint)dst->height,
        GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("copy depth");
    return 1;
}

/* ------------------------------------------------------------- hit blur */
GLT_V5(glUniform4f, GLint, GLfloat, GLfloat, GLfloat, GLfloat)

static int gl_hit_init(void)
{
    if (G.hit.ready) return G.hit.ready > 0;
    G.hit.ready = -1;
    const pkr_lib_builtin *library = pkr_shader_library.builtins;
    const char *text = pkr_shader_library.text;
    GLuint vs = compile(GL_VERTEX_SHADER, text + library[PKR_BUILTIN_HIT_VS].gles);
    if (!vs) return 0;

    static const int fragments[2] = { PKR_BUILTIN_HIT_REDUCE_PS, PKR_BUILTIN_HIT_BLEND_PS };
    for (int i = 0; i < 2; ++i) {
        GLuint ps = compile(GL_FRAGMENT_SHADER, text + library[fragments[i]].gles);
        if (!ps) break;
        GLuint program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, ps);
        glLinkProgram(program);
        glDeleteShader(ps);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[1024] = "";
            glGetProgramInfoLog(program, sizeof log, NULL, log);
            LOGGL("hit blur program %d failed to link: %s", i, log);
            glDeleteProgram(program);
            break;
        }
        G.hit.program[i] = program;
        G.hit.params[i] = glGetUniformLocation(program, "blurParams");
        glUseProgram(program);
        G.cur_program = program;
        glUniform1i(glGetUniformLocation(program, "image"), GL_HIT_IMAGE_UNIT);
        if (!i) glUniform1i(glGetUniformLocation(program, "previousImage"), GL_HIT_PREVIOUS_UNIT);
    }
    glDeleteShader(vs);
    if (!G.hit.program[1]) {
        if (G.hit.program[0]) {
            glUseProgram(0);
            G.cur_program = 0;
            glDeleteProgram(G.hit.program[0]);
            G.hit.program[0] = 0;
        }
        return 0;
    }
    static const uint32_t linear_clamp[14] = { [1] = 3, [2] = 3, [3] = 3, [5] = 2, [6] = 2 };
    G.hit.sampler = sampler_for(linear_clamp, 0);
    glGenVertexArrays(1, &G.hit.vao);
    G.hit.ready = 1;
    LOGGL("hit blur programs linked (GLSL ES 3.10)");
    return 1;
}

static int gl_hit_history_prepare(gl_hit_history *history, uint32_t w, uint32_t h)
{
    if (history->w == w && history->h == h) return history->fbo[0] != 0;
    gl_hit_history_destroy(history);
    glGenTextures(2, history->image);
    glGenFramebuffers(2, history->fbo);
    int complete = history->image[0] && history->image[1] && history->fbo[0] && history->fbo[1];
    for (int i = 0; complete && i < 2; ++i) {
        bind_unit_texture(31, GL_TEXTURE_2D, history->image[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, (GLsizei)w, (GLsizei)h);
        glBindFramebuffer(GL_FRAMEBUFFER, history->fbo[i]);
        G.cur_fbo = history->fbo[i];
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, history->image[i], 0);
        complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }
    if (!complete) {
        LOGGL("hit blur framebuffer allocation failed (%ux%u)", w, h);
        gl_hit_history_destroy(history);
        return 0;
    }
    history->w = w;
    history->h = h;
    return 1;
}

static void gl_hit_bind_image(GLuint unit, GLuint image)
{
    if (G.sampler_unit[unit] != G.hit.sampler) {
        glBindSampler(unit, G.hit.sampler);
        G.sampler_unit[unit] = G.hit.sampler;
    }
    bind_unit_texture(unit, GL_TEXTURE_2D, image);
}

static int gl_hit_blur(pkr_device *d, unsigned slot, float history_weight, float strength)
{
    int ui = d->ui_promoted && G.ui_tex;
    GLuint source = ui ? G.ui_tex : G.bb_tex;
    uint32_t sw = ui ? d->bb_width : G.bb_w, sh = ui ? d->bb_height : G.bb_h;
    if (!source || !sw || !sh || d->st.color.tex || d->st.color.none || !gl_hit_init()) return 0;
    gl_hit_history *history = &G.hit.history[ui];
    uint32_t w, h;
    pkr_hit_blur_size(sw, sh, &w, &h);
    if (history->w != w || history->h != h) history_weight = 0.0f;
    if (!gl_hit_history_prepare(history, w, h)) return 0;
    if (pkr_trace_frame) LOGGL("trace interruption: hit blur after %u pass draws", PT.draws);

    /* Leaving the scene FBO makes its resolved color available as a texture even with MSAA.
     * Draw back through the same color/depth attachment pair after reading it. */
    GLuint reduced = history->fbo[slot];
    if (pkr_pass_trace && reduced != PT.fbo) pass_trace_switch(reduced, w, h, 0);
    if (G.cur_fbo != reduced) {
        glBindFramebuffer(GL_FRAMEBUFFER, reduced);
        G.cur_fbo = reduced;
    }
    const GLenum discard = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discard);
    glBindVertexArray(G.hit.vao);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, (GLsizei)w, (GLsizei)h);
    glUseProgram(G.hit.program[0]);
    glt_glUniform4f(G.hit.params[0], 0.25f / (float)w, 0.25f / (float)h, history_weight, strength);
    gl_hit_bind_image(GL_HIT_IMAGE_UNIT, source);
    gl_hit_bind_image(GL_HIT_PREVIOUS_UNIT, history_weight > 0.0f ? history->image[slot ^ 1u] : source);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    ++PT.draws;

    gl_hit_bind_image(GL_HIT_IMAGE_UNIT, history->image[slot]);
    bind_targets(d);
    glViewport(0, 0, (GLsizei)sw, (GLsizei)sh);
    glUseProgram(G.hit.program[1]);
    glt_glUniform4f(G.hit.params[1], 0.0f, 0.0f, 0.0f, strength);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    ++PT.draws;
    glBindVertexArray(G.vao);
    G.cur_program = G.hit.program[1];
    G.raster_valid = 0;
    return 1;
}

/* ------------------------------------------------------------- FSR1 */
static int gl_fsr_init(void)
{
    if (G.fsr_ready) return G.fsr_ready > 0;
    G.fsr_ready = -1;
    GLuint vs = compile(GL_VERTEX_SHADER, pkr_fsr_vertex_source(0));
    if (!vs) return 0;
    for (int i = 0; i < 2; ++i) {
        char *src = pkr_fsr_source(i, 0);
        GLuint ps = src ? compile(GL_FRAGMENT_SHADER, src) : 0;
        free(src);
        if (!ps) { glDeleteShader(vs); return 0; }
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, ps);
        glLinkProgram(prog);
        glDeleteShader(ps);
        GLint ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) { LOGGL("FSR1 link failed"); glDeleteProgram(prog); glDeleteShader(vs); return 0; }
        G.fsr_prog[i] = prog;
        static const char *names[5] = { "image", "con0", "con1", "con2", "con3" };
        for (int k = 0; k < 5; ++k) G.fsr_loc[i][k] = glGetUniformLocation(prog, names[k]);
    }
    glDeleteShader(vs);
    G.fsr_ready = 1;
    pkr_fsr_note(1);
    LOGGL("FSR1 EASU + RCAS ready, world %s, interface %s", pkr_fsr_world() ? "on" : "off", pkr_fsr_ui() ? "on" : "off");
    return 1;
}

static GLuint fsr_target(int slot, uint32_t w, uint32_t h)
{
    if (G.fsr_tex[slot] && G.fsr_w[slot] == w && G.fsr_h[slot] == h) return G.fsr_tex[slot];
    if (G.fsr_tex[slot]) { forget_texture(G.fsr_tex[slot], 0); glDeleteTextures(1, &G.fsr_tex[slot]); }
    glGenTextures(1, &G.fsr_tex[slot]);
    bind_unit_texture(31, GL_TEXTURE_2D, G.fsr_tex[slot]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, (GLsizei)w, (GLsizei)h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    G.fsr_w[slot] = w; G.fsr_h[slot] = h;
    return G.fsr_tex[slot];
}

/* EASU from `src` into an intermediate of the output size, RCAS into `dst`. */
static int gl_fsr(GLuint src, uint32_t sw, uint32_t sh, GLuint dst, uint32_t dw, uint32_t dh, int mid_slot)
{
    if (!gl_fsr_init() || !src || !dst || !sw || !sh || !dw || !dh) return 0;
    GLuint mid = fsr_target(mid_slot, dw, dh);
    uint32_t easu[16], rcas[4];
    pkr_fsr_constants(sw, sh, dw, dh, easu, rcas);
    for (int loc = 0; loc < 16; ++loc) if (G.enabled_attribs & (1u << loc)) glDisableVertexAttribArray((GLuint)loc);
    G.enabled_attribs = 0;
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);
    glViewport(0, 0, (GLsizei)dw, (GLsizei)dh);
    if (G.sampler_unit[30]) { glBindSampler(30, 0); G.sampler_unit[30] = 0; }
    for (int i = 0; i < 2; ++i) {
        glUseProgram(G.fsr_prog[i]);
        glUniform1i(G.fsr_loc[i][0], 30);
        if (!i) for (int c = 0; c < 4; ++c) glUniform4uiv(G.fsr_loc[0][1 + c], 1, easu + 4 * c);
        else glUniform4uiv(G.fsr_loc[1][1], 1, rcas);
        bind_unit_texture(30, GL_TEXTURE_2D, i ? mid : src);
        GLuint fbo = fbo_for(i ? dst : mid, 0, 0, 0, GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    G.cur_program = 0;
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("FSR1");
    return 1;
}

/* The first pre-transformed draw of a frame: the scene goes up into the interface buffer. */
static void gl_ui_promote(pkr_device *d)
{
    if (!G.ui_tex) return;
    if (!(pkr_fsr_world() && !d->samples && gl_fsr(G.bb_tex, G.bb_w, G.bb_h, G.ui_tex, d->bb_width, d->bb_height, 0))) {
        GLuint src = fbo_for(G.bb_tex, 0, 0, 0, GL_TEXTURE_2D, 0);
        GLuint dst = fbo_for(G.ui_tex, 0, 0, 0, GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, (GLint)G.bb_w, (GLint)G.bb_h, 0, 0, (GLint)d->bb_width, (GLint)d->bb_height,
            GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    /* the HUD may still test against the scene's depth (a multisampled one cannot scale) */
    if (d->samples <= 1) {
        GLuint src = fbo_for(0, 0, 0, G.bb_depth, GL_TEXTURE_2D, 0);
        GLuint dst = fbo_for(0, 0, 0, G.ui_depth, GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(0, 0, (GLint)G.bb_w, (GLint)G.bb_h, 0, 0, (GLint)d->bb_width, (GLint)d->bb_height,
            GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("interface promotion");
}

/* QA: the GPU time of whole frames while a bench window runs (pkr_bench.c), from
 * GL_EXT_disjoint_timer_query: one TIME_ELAPSED query from one swap to the next, read
 * back without waiting a few frames later; a disjoint result is dropped. */
#define PKR_GL_TIME_ELAPSED 0x88BF
#define PKR_GL_GPU_DISJOINT 0x8FBB
typedef void (GL_APIENTRYP pkr_get_query_u64)(GLuint id, GLenum pname, GLuint64 *params);
static struct { int state; pkr_get_query_u64 get64; GLuint q[6]; uint8_t busy[6]; int active, next; } T;

static void gpu_timer_end(void)
{
    if (!T.active) return;
    glEndQuery(PKR_GL_TIME_ELAPSED);
    T.active = 0;
}

static void gpu_timer_poll_begin(void)
{
    if (T.state < 0) return;
    int want = pkr_bench_wants_gpu();
    if (!T.state) {
        if (!want) return;
        T.get64 = has_ext("GL_EXT_disjoint_timer_query")
            ? (pkr_get_query_u64)eglGetProcAddress("glGetQueryObjectui64vEXT") : NULL;
        if (!T.get64) { T.state = -1; LOGGL("GPU frame timer: no GL_EXT_disjoint_timer_query"); return; }
        glGenQueries(6, T.q);
        T.state = 1;
        LOGGL("GPU frame timer: GL_EXT_disjoint_timer_query");
    }
    for (int i = 0; i < 6; ++i) {
        if (!T.busy[i]) continue;
        if (!glt_direct()) {
            /* the worker reads the result when it is ready (no disjoint check on this path) */
            uint64_t ns = 0;
            if (!glt_query_published(T.q[i], &ns)) continue;
            T.busy[i] = 0;
            pkr_bench_gpu_frame(ns);
            continue;
        }
        GLuint ready = 0;
        glGetQueryObjectuiv(T.q[i], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) continue;
        GLuint64 ns = 0;
        T.get64(T.q[i], GL_QUERY_RESULT, &ns);
        GLint disjoint = 0;
        glGetIntegerv(PKR_GL_GPU_DISJOINT, &disjoint);
        T.busy[i] = 0;
        if (!disjoint) pkr_bench_gpu_frame((uint64_t)ns);
    }
    if (!want || T.busy[T.next]) return;
    glBeginQuery(PKR_GL_TIME_ELAPSED, T.q[T.next]);
    T.busy[T.next] = 1;
    T.active = 1;
    T.next = (T.next + 1) % 6;
}

static int gl_gamma_init(void)
{
    if (G.gamma_ready) return G.gamma_ready > 0;
    G.gamma_ready = -1;
    static const char vertex[] =
        "#version 300 es\n"
        "out vec2 uv;\n"
        "void main() {\n"
        "    vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
        "    uv = vec2(p.x, 1.0 - p.y);\n"
        "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
        "}\n";
    const pkr_lib_builtin *shader = &pkr_shader_library.builtins[PKR_BUILTIN_PRESENT_GAMMA_PS];
    GLuint vs = compile(GL_VERTEX_SHADER, vertex);
    GLuint fs = compile(GL_FRAGMENT_SHADER, pkr_shader_library.text + shader->gles);
    GLuint program = 0;
    if (vs && fs) {
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!program) return 0;
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = "";
        glGetProgramInfoLog(program, sizeof log, NULL, log);
        LOGGL("gamma present program failed to link: %s", log);
        glDeleteProgram(program);
        return 0;
    }
    G.gamma_program = program;
    glUseProgram(program);
    G.cur_program = 0;
    glUniform1i(glGetUniformLocation(program, "bb"), 30);
    glUniform1i(glGetUniformLocation(program, "gammaRamp"), GL_GAMMA_LUT_UNIT);
    static const uint32_t nearest_clamp[14] = { [1] = 3, [2] = 3, [3] = 3, [5] = 1, [6] = 1 };
    static const uint32_t linear_clamp[14] = { [1] = 3, [2] = 3, [3] = 3, [5] = 2, [6] = 2 };
    G.gamma_sampler[0] = sampler_for(nearest_clamp, 0);
    G.gamma_sampler[1] = sampler_for(linear_clamp, 0);
    glGenVertexArrays(1, &G.gamma_vao);
    glGenTextures(1, &G.gamma_tex);
    bind_unit_texture(GL_GAMMA_LUT_UNIT, GL_TEXTURE_2D, G.gamma_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8, PKR_GAMMA_ENTRIES, 1);
    glBindSampler(GL_GAMMA_LUT_UNIT, G.gamma_sampler[0]);
    G.sampler_unit[GL_GAMMA_LUT_UNIT] = G.gamma_sampler[0];
    G.gamma_ready = 1;
    return 1;
}

static void gl_gamma_present(const pkr_device *d, GLuint show, int x, int y, int w, int h, int linear)
{
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glViewport(x, y, w, h);
    bind_unit_texture(30, GL_TEXTURE_2D, show);
    GLuint sampler = G.gamma_sampler[linear];
    if (G.sampler_unit[30] != sampler) {
        glBindSampler(30, sampler);
        G.sampler_unit[30] = sampler;
    }
    if (G.gamma_generation != d->gamma_generation) {
        uint8_t codes[PKR_GAMMA_ENTRIES];
        pkr_gamma_pack_display(d->gamma_ramp, codes);
        if (G.active_unit != GL_GAMMA_LUT_UNIT) {
            glActiveTexture(GL_TEXTURE0 + GL_GAMMA_LUT_UNIT);
            G.active_unit = GL_GAMMA_LUT_UNIT;
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, PKR_GAMMA_ENTRIES, 1, GL_RED, GL_UNSIGNED_BYTE, codes);
        G.gamma_generation = d->gamma_generation;
    }
    glUseProgram(G.gamma_program);
    glBindVertexArray(G.gamma_vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(G.vao);
    G.cur_program = G.gamma_program;
}

static void gl_present(pkr_device *d)
{
    census_frame();
    if (__builtin_expect(BL.on, 0)) bl_frame(d);
    follow_window();
    if (G.surface == EGL_NO_SURFACE) {
        /* End the scene pass even while suspended: boundary recovery may finish
         * the queue, and must not run with a live MSAA attachment bound. */
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        G.cur_fbo = (GLuint)-1;
        G.raster_valid = 0;
        frames_close();
        glFlush();
        void_blocking_begin();
        usleep(16000);
        void_blocking_end();
        return;
    }
    EGLint sw = 0, sh = 0;
    if (!glt_direct() && Q.async_swap) glt_surface_size(G.display, G.surface, &sw, &sh);
    else {
        eglQuerySurface(G.display, G.surface, EGL_WIDTH, &sw);
        eglQuerySurface(G.display, G.surface, EGL_HEIGHT, &sh);
    }
    if (d->ui_split && G.ui_tex && !d->ui_promoted) { gl_ui_promote(d); d->ui_promoted = 1; }
    int ui = d->ui_promoted && G.ui_tex;
    GLuint show = ui ? G.ui_tex : G.bb_tex;
    uint32_t show_w = ui ? d->bb_width : G.bb_w, show_h = ui ? d->bb_height : G.bb_h;
    GLuint drawn = fbo_for(show, 0, 0, ui ? G.ui_depth : G.bb_depth, GL_TEXTURE_2D, ui ? 0 : d->samples);
    /* Depth is not needed after the frame: tilers skip writing it back. */
    glBindFramebuffer(GL_FRAMEBUFFER, drawn);
    const GLenum discard = GL_DEPTH_STENCIL_ATTACHMENT;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discard);
    int32_t x, y, w, h;
    pkr_fit(show_w, show_h, (uint32_t)sw, (uint32_t)sh, &x, &y, &w, &h);
    /* the interface hop: FSR1 to the size shown, then a 1:1 copy */
    if (pkr_fsr_ui() && (w > (int32_t)show_w || h > (int32_t)show_h) && !(!ui && d->samples > 1)) {
        GLuint out = fsr_target(2, (uint32_t)w, (uint32_t)h);
        if (gl_fsr(show, show_w, show_h, out, (uint32_t)w, (uint32_t)h, 1)) {
            show = out;
            show_w = (uint32_t)w; show_h = (uint32_t)h;
        }
    }
    const int gamma = !d->gamma_identity && gl_gamma_init();
    if (gamma) {
        /* Unbind the scene FBO to resolve MSAA before sampling its color texture. */
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    } else {
        GLuint src = fbo_for(show, 0, 0, 0, GL_TEXTURE_2D, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    int linear = (uint32_t)w != show_w || (uint32_t)h != show_h;
    if (gamma)
        gl_gamma_present(d, show, x, y, w, h, linear);
    else
        glBlitFramebuffer(0, 0, (GLint)show_w, (GLint)show_h, x, y + h, x + w, y, GL_COLOR_BUFFER_BIT,
            linear ? GL_LINEAR : GL_NEAREST);
    int swap = pkr_pace_swap_interval();
    if (swap != G.swap_applied) { eglSwapInterval(G.display, swap); G.swap_applied = swap; }
    unsigned cadence = G.presentation_time && swap ? pkr_presentation_cadence() : 0;
    if (cadence) {
        uint64_t period = (uint64_t)(1e9 / (double)pkr_pace_limit()), now = pkr_now_ns();
        uint64_t target = G.present_target_ns + period;
        if (!G.present_target_ns || target < now + period / 4 || target > now + 3 * period) target = now + period;
        if (glt_presentation_time_async(G.presentation_time, G.display, G.surface, (EGLnsecsANDROID)target)) G.present_target_ns = target;
    } else G.present_target_ns = 0;
    frames_close();
    pass_trace_frame();
    gpu_timer_end();
    pkr_pace_frame();
    void_blocking_begin();
    EGLBoolean presented = !glt_direct() && Q.async_swap ? glt_swap_async(G.display, G.surface)
                                                         : eglSwapBuffers(G.display, G.surface);
    void_blocking_end();
    gpu_timer_poll_begin();
    glt_stats_frame();
    if (presented) pkr_record_present();
    else {
        EGLint error = eglGetError();
        /* a lost context cannot draw again: the launcher's renderer failure (renderer_failure.h) */
        if (error == EGL_CONTEXT_LOST) pkr_renderer_lost("eglSwapBuffers: EGL_CONTEXT_LOST (0x300E)");
        static int logged;
        if (logged++ < 8) LOGGL("eglSwapBuffers failed %04X", error);
    }
    G.cur_fbo = (GLuint)-1;
    G.raster_valid = 0;
    gl_check("present");
}

/* ------------------------------------------------------------- queries */
static void *gl_query_create(pkr_device *d) { (void)d; gl_query *q = (gl_query *)calloc(1, sizeof *q); glGenQueries(1, &q->name); return q; }
static void gl_query_begin(pkr_device *d, pkr_query *q) { (void)d; glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, ((gl_query *)q->backend)->name); }
static void gl_query_end(pkr_device *d, pkr_query *q) { (void)d; (void)q; glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE); }
static int gl_query_result(pkr_device *d, pkr_query *q, int *visible)
{
    (void)d;
    GLuint name = ((gl_query *)q->backend)->name, ready = 0, value = 0;
    glGetQueryObjectuiv(name, GL_QUERY_RESULT_AVAILABLE, &ready);
    if (!ready) return 0;
    glGetQueryObjectuiv(name, GL_QUERY_RESULT, &value);
    *visible = value != 0;
    return 1;
}
static void gl_query_destroy(pkr_device *d, pkr_query *q) { (void)d; gl_query *g = (gl_query *)q->backend; if (g) { glDeleteQueries(1, &g->name); free(g); } q->backend = NULL; }

static uint8_t *gl_read_backbuffer(pkr_device *d, uint32_t *w, uint32_t *h)
{
    if (pkr_trace_frame) LOGGL("trace interruption: readback after %u pass draws", PT.draws);
    int ui = d->ui_promoted && G.ui_tex;
    uint32_t rw = ui ? d->bb_width : G.bb_w, rh = ui ? d->bb_height : G.bb_h;
    GLuint fbo = fbo_for(ui ? G.ui_tex : G.bb_tex, 0, 0, 0, GL_TEXTURE_2D, 0);
    /* both bindings: leaving the multisampled draw framebuffer is what resolves it (review by Grok 4.7) */
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    uint8_t *px = (uint8_t *)malloc((size_t)rw * rh * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, (GLsizei)rw, (GLsizei)rh, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    G.cur_fbo = (GLuint)-1;
    *w = rw; *h = rh;
    return px;
}

const pkr_backend pkr_gles_backend = {
    "gles", gl_init, gl_shutdown, gl_set_mode, gl_tex_create, gl_tex_upload, gl_tex_mips, gl_tex_read, gl_copy_slice, gl_tex_destroy,
    gl_buf_create, gl_buf_update, gl_buf_destroy, gl_begin_frame, gl_clear, gl_draw, gl_copy_backbuffer, gl_copy_depth,
    gl_present, gl_query_create, gl_query_begin, gl_query_end, gl_query_result, gl_query_destroy, gl_read_backbuffer,
    gl_shader_destroy, gl_ui_promote, gl_hit_blur,
};
