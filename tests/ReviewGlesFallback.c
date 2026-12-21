#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint,GLenum;
typedef int GLsizei;
#define GL_TEXTURE31 31
#define GL_TEXTURE_2D 2
#define GL_RGBA8 3
#define GL_TEXTURE_MIN_FILTER 4
#define GL_TEXTURE_MAG_FILTER 5
#define GL_LINEAR 6
#define GL_RENDERBUFFER 7
#define GL_DEPTH24_STENCIL8 8
#define GL_FRAMEBUFFER 9
#define GL_FRAMEBUFFER_COMPLETE 10
#define GL_NO_ERROR 0
#define LOGGL(...) ((void)0)
typedef struct { uint32_t samples,bb_width,bb_height,ui_split; } pkr_device;
static struct {
    GLuint bb_tex,bb_depth,ui_tex,ui_depth,cur_fbo; int has_msrtt,rb_ms,ring_frame_retirement;
    uint32_t bb_w,bb_h,active_unit; GLuint tex_unit[32],tex_target[32];
} G;
static unsigned next_name,fail_texture,permanent,evictions,storage_count,bound,cached_color,cached_fbo;
static void gl_hit_release_targets(void) { }
static void forget_texture(GLuint color,GLuint depth) {
    (void)depth; ++evictions;
    if (cached_color==color) cached_color=cached_fbo=0;
}
static void glDeleteTextures(int n,GLuint *name) { (void)n; (void)name; }
static void glDeleteRenderbuffers(int n,GLuint *name) { (void)n; (void)name; }
static void pkr_scene_dimensions(pkr_device *d,uint32_t *w,uint32_t *h) { *w=d->bb_width; *h=d->bb_height; }
static GLenum glt_allocation_error(void) { return GL_NO_ERROR; }
static void glGenTextures(int n,GLuint *name) { (void)n; *name=++next_name; }
static void glActiveTexture(GLenum t) { (void)t; }
static void glBindTexture(GLenum t,GLuint name) { (void)t; (void)name; }
static void glTexStorage2D(GLenum t,int levels,GLenum format,GLsizei w,GLsizei h) {
    (void)t; (void)levels; (void)format; (void)w; (void)h; ++storage_count;
}
static void glTexParameteri(GLenum t,GLenum p,GLenum value) { (void)t; (void)p; (void)value; }
static void glGenRenderbuffers(int n,GLuint *name) { (void)n; *name=++next_name; }
static void glBindRenderbuffer(GLenum t,GLuint name) { (void)t; (void)name; }
static void glRenderbufferStorage(GLenum t,GLenum format,GLsizei w,GLsizei h) { (void)t; (void)format; (void)w; (void)h; }
static GLuint fbo_for(GLuint color,uint32_t face,GLuint depth_tex,GLuint depth_rb,GLenum target,uint32_t samples) {
    (void)samples;
    (void)face; (void)depth_tex; (void)depth_rb; (void)target;
    if (cached_color==color) return cached_fbo;
    cached_color=color; return cached_fbo=++next_name;
}
static void glBindFramebuffer(GLenum target,GLuint fbo) { (void)target; bound=fbo; }
static GLenum glCheckFramebufferStatus(GLenum target) {
    (void)target; assert(bound==cached_fbo);
    return permanent || cached_color==fail_texture ? 0 : GL_FRAMEBUFFER_COMPLETE;
}
static void glt_rb_ms(int fn,GLenum t,GLsizei samples,GLenum format,GLsizei w,GLsizei h) {
    (void)fn; (void)samples; glRenderbufferStorage(t,format,w,h);
}
static void gl_check(const char *text) { (void)text; }
__MODE__
int main(void) {
    pkr_device d={4,800,600,0}; G.has_msrtt=1; fail_texture=1;
    assert(gl_set_mode(&d));
    assert(storage_count==2 && evictions==1 && G.bb_tex!=fail_texture && !d.samples);
    assert(cached_color==G.bb_tex && glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
    assert(!G.ring_frame_retirement);
    /* SetMode must choose retirement before any BeginFrame, including AA0. */
    fail_texture=0;d.samples=4;assert(gl_set_mode(&d));assert(G.ring_frame_retirement);
    d.samples=0;assert(gl_set_mode(&d));assert(!G.ring_frame_retirement);
    /* Persistent allocation failure must refuse SetMode instead of dropping draws. */
    permanent=1;
    assert(!gl_set_mode(&d));
    assert(!G.bb_tex && !G.bb_depth);
    puts("PASS GLES failed EXT framebuffer: evict/recreate attachments, usable fallback, persistent failure refuses mode");
    return 0;
}
