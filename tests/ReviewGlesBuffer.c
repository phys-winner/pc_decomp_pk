#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint,GLbitfield,GLenum;typedef int pkr_device;
enum {GL_COPY_WRITE_BUFFER,GL_MAP_WRITE_BIT=1,GL_MAP_PERSISTENT_BIT_EXT=2,GL_MAP_COHERENT_BIT_EXT=4,
      GL_MAP_UNSYNCHRONIZED_BIT=8,GL_DYNAMIC_DRAW};
enum {GL_BUF_VERSIONS=8,GL_BUF_AA_VERSIONS=64,GL_BUF_AA_EXTRA_BYTES=64u<<20};
__BUFFER_TYPES__
typedef struct {void *backend;int dynamic;} pkr_buffer;
static struct {int ring_frame_retirement,sync_failed,buf_limit_logged;uint64_t frame,completed,buf_extra_bytes;
    gl_buf *buffers;unsigned buf_renames;struct {GLuint buf;int set;} vb[8];GLuint cur_ebo;int buffer_storage;} G;
static struct {unsigned inframe_waits,inframe_max;} PT;
static uint8_t bytes[128][16];static GLuint names=8,bound;static unsigned waits,deletes;static int boundary;
#define LOGGL(...) ((void)0)
static void glGenBuffers(int n,GLuint*p){(void)n;*p=++names;}
static void glBindBuffer(int t,GLuint n){(void)t;bound=n;}
static void glt_buffer_storage(int fn,int t,unsigned size,const void*p,GLbitfield f){(void)fn;(void)t;(void)size;(void)p;(void)f;}
static void *glMapBufferRange(int t,unsigned off,unsigned size,GLbitfield f){(void)t;(void)size;(void)f;return bytes[bound]+off;}
static int glUnmapBuffer(int t){(void)t;assert(boundary);return 1;}
static void glDeleteBuffers(int n,GLuint*p){(void)n;(void)p;assert(boundary);++deletes;}
static void glBufferData(int t,unsigned s,const void*p,int usage){(void)t;(void)s;(void)p;(void)usage;}
static void glBufferSubData(int t,unsigned o,unsigned s,const void*p){(void)t;(void)o;(void)s;(void)p;}
static void frames_poll(void){}
static int frames_wait(uint64_t f){++waits;G.completed=f;return 1;}
__BUFFER_NEW__
__BUFFER_RETIRE__
__BUFFER_UPDATE__
static void setup(gl_buf*g){memset(g,0,sizeof *g);memset(&G,0,sizeof G);g->size=16;g->persistent=1;g->count=8;G.buffers=g;G.frame=2;G.completed=1;
    for(int i=0;i<8;++i){g->v[i].used=2;g->v[i].name=i+1;g->v[i].map=bytes[i+1];}g->name=1;}
int main(void){
    gl_buf g;setup(&g);pkr_buffer b={&g,1};uint8_t data[16];memset(data,0x55,16);G.ring_frame_retirement=1;
    for(int i=8;i<64;++i){gl_buf_update(0,&b,0,16,data,1);assert(!g.invalid&&g.count==i+1);g.v[g.cur].used=G.frame;}
    assert(!waits&&G.buf_extra_bytes==56*16);GLuint old=g.name;data[0]=0xaa;
    gl_buf_update(0,&b,0,16,data,1);assert(g.invalid&&g.name==old&&!waits&&bytes[old][0]==0x55);
    gl_buf_update(0,&b,0,16,data,0);assert(g.invalid&&g.name==old&&!waits&&bytes[old][0]==0x55);
    G.completed=2;G.frame=3;boundary=1;buf_retire_extra();boundary=0;
    assert(g.count==9&&deletes==55&&G.buf_extra_bytes==16&&g.name==g.v[g.cur].name);
    gl_buf_update(0,&b,0,16,data,1);assert(!g.invalid&&bytes[g.name][0]==0xaa&&!waits);
    setup(&g);G.ring_frame_retirement=1;G.buf_extra_bytes=GL_BUF_AA_EXTRA_BYTES;
    gl_buf_update(0,&b,0,16,data,1);assert(g.invalid&&g.count==8&&!waits);
    setup(&g);gl_buf_update(0,&b,0,16,data,1);assert(!g.invalid&&g.count==8&&waits==1);
    puts("PASS AA dynamic versions grow without scene wait, cap without overwrite, retire after completion; AA0 old wait");
    return 0;
}
