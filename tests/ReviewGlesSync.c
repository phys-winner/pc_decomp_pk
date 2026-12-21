#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLenum,GLsync;
enum {GL_ALREADY_SIGNALED=1,GL_CONDITION_SATISFIED,GL_TIMEOUT_EXPIRED,GL_WAIT_FAILED,
      GL_SYNC_FLUSH_COMMANDS_BIT,GL_SYNC_GPU_COMMANDS_COMPLETE};
#define LOGGL(...) ((void)0)
static struct {
    int sync_failed,sync_failure_logged;uint64_t completed,frame;
    uint32_t ring_chunks,buf_waits;GLsync ring_fence[4],frame_fence[8];
    uint64_t frame_fence_serial[8];uint32_t last_block_size[4];
} G;
static int boundary,finishes,create_fail;
static GLenum poll_result=GL_TIMEOUT_EXPIRED,wait_result=GL_ALREADY_SIGNALED;
static GLsync next_fence=50;
static void glFinish(void){assert(boundary);++finishes;}
static void glDeleteSync(GLsync s){assert(s);}
static GLsync glFenceSync(GLenum t,unsigned flags){(void)t;(void)flags;return create_fail?0:++next_fence;}
static GLenum glClientWaitSync(GLsync s,unsigned flags,uint64_t timeout){assert(s);(void)flags;return timeout?wait_result:poll_result;}
static void void_blocking_begin(void){}
static void void_blocking_end(void){}
__FRAMES__
static void reset(void){memset(&G,0,sizeof G);G.frame=10;G.completed=3;G.ring_chunks=4;
    boundary=0;finishes=0;create_fail=0;poll_result=GL_TIMEOUT_EXPIRED;wait_result=GL_ALREADY_SIGNALED;}
static void recover(void){boundary=1;frames_recover();boundary=0;}
int main(void){
    reset();assert(!frames_wait(7)&&G.sync_failed&&G.completed==3&&!finishes);
    recover();assert(G.completed==9&&!G.sync_failed&&finishes==1);
    reset();assert(!frames_wait(11)&&G.sync_failed&&G.completed==3&&!finishes);recover();
    reset();create_fail=1;
    assert(!frames_wait(10)&&G.completed==3&&G.sync_failed&&!finishes);recover();
    reset();wait_result=GL_WAIT_FAILED;
    assert(!frames_wait(10)&&G.completed==3&&G.sync_failed&&!finishes);recover();
    reset();G.frame_fence[0]=1;G.frame_fence_serial[0]=7;wait_result=GL_WAIT_FAILED;
    assert(!frames_wait(7)&&G.completed==3&&G.sync_failed&&!finishes);recover();
    reset();G.frame_fence[0]=1;G.frame_fence_serial[0]=7;poll_result=GL_WAIT_FAILED;
    frames_poll();assert(G.completed==3&&G.sync_failed&&!finishes);recover();
    reset();G.frame_fence[0]=1;G.frame_fence_serial[0]=7;poll_result=GL_CONDITION_SATISFIED;
    frames_poll();assert(G.completed==7&&!G.frame_fence[0]&&!G.sync_failed&&!finishes);
    reset();G.frame_fence[0]=1;G.frame_fence_serial[0]=7;
    assert(frames_wait(7)&&G.completed==7&&!finishes);
    reset();create_fail=1;boundary=1;frames_close();boundary=0;
    assert(G.completed==10&&G.frame==11&&!G.sync_failed&&finishes==1);
    reset();for(int i=0;i<8;++i){G.frame_fence[i]=i+1;G.frame_fence_serial[i]=i+1;}
    wait_result=GL_WAIT_FAILED;boundary=1;frames_close();boundary=0;
    assert(!G.sync_failed&&finishes==1&&G.completed==9);
    puts("PASS GLES failed/missing sync is unfinished; glFinish recovery only at frame boundary");
    return 0;
}
