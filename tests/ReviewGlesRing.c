#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned GLuint, GLenum;
typedef intptr_t GLintptr, GLsizeiptr;
typedef unsigned GLsync;
#define GL_SYNC_GPU_COMMANDS_COMPLETE 1
#define GL_SYNC_FLUSH_COMMANDS_BIT 2
#define GL_TIMEOUT_EXPIRED 3
#define GL_UNIFORM_BUFFER 4
#define GL_MAP_WRITE_BIT 8
#define GL_MAP_UNSYNCHRONIZED_BIT 16
#define CEN_UBO 0
#define LOGGL(...) ((void)0)
#define GL_ALREADY_SIGNALED 20
#define GL_CONDITION_SATISFIED 21
#define GL_WAIT_FAILED 22
static struct {
    uint32_t ring_chunk, ring_chunks, ring_used, ring_chunk_size, ring_align;
    GLuint ring_name[768]; GLintptr ring_base[768]; uint8_t *ring_map[768]; GLsync ring_fence[768];
    uint64_t ring_frame[768], frame, completed;
    uint8_t ring_deferred[768]; int ring_frame_retirement;
    int sync_failed, ring_limit_logged, uniform_failure_logged;
    uint8_t last_block[4][1024]; uint32_t last_block_size[4]; GLintptr last_block_offset[4];
} G;
static unsigned issued, completed, waits, bound_chunk[4], fence_calls, poll_calls, frame_waits, grows;
static uint8_t memory[768][1024];
static unsigned map_calls, map_fail, unmap_fail, bound_buffer, draws, fail_wait;
static void glDeleteSync(GLsync sync) { (void)sync; }
static GLsync glFenceSync(GLenum kind, unsigned flags) { (void)kind; (void)flags; ++fence_calls; return issued; }
static GLenum glClientWaitSync(GLsync sync, unsigned flags, uint64_t timeout) {
    (void)flags; (void)timeout; ++poll_calls; if (fail_wait) return GL_WAIT_FAILED;
    if (sync > completed) { completed=sync; ++waits; } return GL_ALREADY_SIGNALED;
}
static int sync_complete(GLenum r) { return r==GL_ALREADY_SIGNALED || r==GL_CONDITION_SATISFIED; }
static int sync_wait(GLsync s) { if(!s || !sync_complete(glClientWaitSync(s,0,1))) {G.sync_failed=1;return 0;}return 1; }
static int frames_wait(uint64_t serial) { ++frame_waits;if(fail_wait){G.sync_failed=1;return 0;}G.completed=serial;if(serial>=G.frame)G.frame=serial+1;return 1; }
static uint32_t ring_grow_chunk(void) {
    if(G.ring_chunks==768)return UINT32_MAX;
    uint32_t c=G.ring_chunks++; ++grows;
    G.ring_name[c]=c+1;G.ring_map[c]=memory[c];G.ring_base[c]=0;return c;
}
static void void_blocking_begin(void) { }
static void void_blocking_end(void) { }
static void glBindBuffer(GLenum target, GLuint buffer) { (void)target; bound_buffer=buffer; }
static void *glMapBufferRange(GLenum t, GLintptr a, GLsizeiptr size, unsigned flags) {
    (void)t; (void)size; (void)flags; ++map_calls;
    return map_calls==map_fail ? NULL : memory[bound_buffer-1]+a;
}
static int glUnmapBuffer(GLenum t) { (void)t; return !unmap_fail; }
static void glBindBufferRange(GLenum t, GLuint binding, GLuint name, GLintptr at, uint32_t size) {
    (void)t; (void)at; (void)size; bound_chunk[binding]=name-1;
}
static void census_add(int kind, GLuint name) { (void)kind; (void)name; }
__RING__
__UPLOAD__
int main(void) {
    G.ring_chunks=4; G.ring_chunk_size=1024; G.ring_align=256;
    for (unsigned c=0;c<4;++c) { G.ring_name[c]=c+1; G.ring_map[c]=memory[c]; }
    uint8_t vs[80], ps[80], ff[80], port[64];
    memset(vs,1,sizeof vs); memset(ps,2,sizeof ps); memset(ff,3,sizeof ff); memset(port,4,sizeof port);
    const void *blocks[4]={vs,ps,ff,port}; uint32_t sizes[4]={80,0,0,64};
    G.ring_used=768; issued=10;
    upload_blocks(blocks,sizes);
    assert(G.ring_chunk==1 && bound_chunk[0]==1 && bound_chunk[3]==1);
    assert(G.ring_fence[0]==10); ++issued; /* consuming draw is after the old chunk's fence */
    /* Cached VS is unchanged, but switching chunks must reserve its re-upload too. */
    G.ring_used=768; port[0]=5; upload_blocks(blocks,sizes);
    assert(G.ring_chunk==2 && bound_chunk[0]==2 && bound_chunk[3]==2);
    assert(G.last_block_size[0]==80 && memory[2][0]==1);
    ++issued;
    sizes[1]=80; sizes[2]=80;
    upload_blocks(blocks,sizes);
    for (unsigned i=0;i<4;++i) assert(bound_chunk[i]==3);
    ++issued;
    for (unsigned draw=0;draw<8;++draw) {
        vs[0]++; upload_blocks(blocks,sizes);
        for (unsigned i=0;i<4;++i) assert(bound_chunk[i]==G.ring_chunk);
        ++issued;
    }
    assert(waits>0);
    /* A live multisampled frame must never fence/poll or overwrite a chunk
       still owned by that frame (or an unfinished previous frame). */
    memset(&G,0,sizeof G);memset(memory,0,sizeof memory);
    G.ring_chunks=4;G.ring_chunk_size=1024;G.ring_align=256;
    for(unsigned c=0;c<4;++c){G.ring_name[c]=c+1;G.ring_map[c]=memory[c];memset(memory[c],0xa5,sizeof memory[c]);}
    G.ring_frame_retirement=1;G.frame=7;G.completed=6;G.ring_used=768;
    for(unsigned c=1;c<4;++c){G.ring_frame[c]=7;G.ring_deferred[c]=1;}
    sizes[1]=sizes[2]=0;
    unsigned fences_before=fence_calls,polls_before=poll_calls;
    upload_blocks(blocks,sizes);
    assert(G.ring_chunk==4 && grows==1 && G.ring_frame[0]==7 && G.ring_deferred[0]);
    assert(memory[1][0]==0xa5 && bound_chunk[0]==4 && bound_chunk[3]==4);
    G.frame=8;G.ring_used=768;port[0]++;
    upload_blocks(blocks,sizes);
    assert(G.ring_chunk==5 && grows==2 && memory[0][0]==0xa5);
    G.completed=7;G.ring_used=768;port[0]++;
    upload_blocks(blocks,sizes);
    assert(G.ring_chunk==0 && bound_chunk[0]==0 && !G.ring_deferred[0]);
    assert(fence_calls==fences_before && poll_calls==polls_before && frame_waits==0);
    /* Returning to AA0 must wait for an outstanding deferred frame before
       reusing its storage, then resume normal chunk fencing. */
    G.frame=9;G.ring_frame_retirement=0;G.ring_used=768;port[0]++;
    G.ring_frame[1]=8;G.ring_deferred[1]=1;
    upload_blocks(blocks,sizes);
    assert(G.ring_chunk==1 && G.completed==8 && frame_waits==1);
    assert(fence_calls==fences_before+1 && !G.ring_deferred[1]);
    /* A busy immediate successor must not hide a reusable retired chunk. */
    memset(&G,0,sizeof G);G.ring_chunks=768;G.ring_chunk=767;G.frame=10;G.completed=8;
    for(unsigned c=0;c<768;++c){G.ring_frame[c]=9;G.ring_name[c]=c+1;G.ring_map[c]=memory[c];}
    for(unsigned c=400;c<556;++c)G.ring_frame[c]=8; /* 156 free chunks */
    G.ring_frame_retirement=1;unsigned old_grows=grows,old_waits=frame_waits;
    assert(ring_next_chunk() && G.ring_chunk==400 && grows==old_grows && frame_waits==old_waits);
    /* True exhaustion spills through the controlled old wait, never aborts. */
    for(unsigned c=0;c<768;++c)G.ring_frame[c]=10;
    assert(ring_next_chunk() && G.ring_chunks==768 && frame_waits==old_waits+1 && G.completed==10);
    for(unsigned c=0;c<768;++c)G.ring_frame[c]=G.frame;
    fail_wait=1;uint32_t before_chunk=G.ring_chunk;
    assert(!ring_next_chunk() && G.sync_failed && G.ring_chunk==before_chunk);fail_wait=0;
    /* A partial upload failure must issue no draw with the stale PS binding. */
    memset(&G,0,sizeof G);G.ring_chunks=4;G.ring_chunk_size=1024;G.ring_align=256;
    for(unsigned c=0;c<4;++c)G.ring_name[c]=c+1;
    sizes[1]=80;sizes[2]=0;map_calls=0;map_fail=2;bound_chunk[1]=3;
    if(upload_blocks(blocks,sizes))++draws;
    assert(!draws && bound_chunk[1]==3 && !G.last_block_size[0] && !G.last_block_size[1]);
    map_fail=0;if(upload_blocks(blocks,sizes))++draws;
    assert(draws==1 && bound_chunk[0]==0 && bound_chunk[1]==0 && bound_chunk[3]==0);
    port[0]++;unmap_fail=1;
    if(upload_blocks(blocks,sizes))++draws;
    assert(draws==1 && !G.last_block_size[0]);unmap_fail=0;
    /* Fence creation/wait failure never advances the writable chunk. */
    G.sync_failed=0;issued=0;before_chunk=G.ring_chunk;
    assert(!ring_next_chunk() && G.sync_failed && G.ring_chunk==before_chunk);
    puts("PASS GLES reservation, complete-pool scan, bounded spill, failed map/unmap draw gate and sync failures");
    return 0;
}
