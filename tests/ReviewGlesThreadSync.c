#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
typedef uintptr_t GLsync;
typedef unsigned GLenum,GLbitfield;
typedef uint64_t GLuint64;
enum {GL_ALREADY_SIGNALED=1,GL_CONDITION_SATISFIED,GL_TIMEOUT_EXPIRED,GL_WAIT_FAILED};
enum {GLT_FENCES=8};
static struct {GLsync real_fence[8];uint32_t fence_gen[8];_Atomic uint32_t fence_done[8],fence_failed[8];
    int fence_free[8],fence_free_count,fence_next;} Q;
static int fail_create,in_worker,finish_calls,queued_calls;
static GLenum result=GL_TIMEOUT_EXPIRED;
static GLsync glFenceSync(GLenum c,GLbitfield f){(void)c;(void)f;return fail_create?0:99;}
static void glDeleteSync(GLsync s){(void)s;}
static GLenum glClientWaitSync(GLsync s,GLbitfield f,GLuint64 t){(void)s;(void)f;(void)t;return result;}
static void glFinish(void){assert(in_worker);++finish_calls;}
static int glt_direct(void){return 0;}
static void glt_call(void(*fn)(void*),void*p){++queued_calls;in_worker=1;fn(p);in_worker=0;}
static union {max_align_t align;unsigned char bytes[128];} storage;
static void(*pending)(void*);
static void *glt_alloc(void(*fn)(void*),unsigned size){assert(size<=sizeof storage);pending=fn;return storage.bytes;}
static void glt_publish(void){void(*fn)(void*)=pending;pending=0;if(fn)glt_call(fn,storage.bytes);}
#define GLT_COMMIT() glt_publish()
#define void_log(...) ((void)0)
__THREAD_FENCES__
int main(void){
    fail_create=1;GLsync h=glt_glFenceSync(0,0);assert(h);
    uint32_t gen;int slot=glt_fence_slot(h,&gen);
    assert(glt_glClientWaitSync(h,0,0)==GL_WAIT_FAILED&&!Q.fence_done[slot]);
    glt_wait_call missing={slot,gen,0,1,0};glt_wait_s(&missing);assert(missing.r==GL_WAIT_FAILED);
    glt_glDeleteSync(h);fail_create=0;h=glt_glFenceSync(0,0);slot=glt_fence_slot(h,&gen);
    result=GL_WAIT_FAILED;assert(glt_glClientWaitSync(h,0,1)==GL_WAIT_FAILED);
    assert(Q.fence_failed[slot]==gen&&!Q.fence_done[slot]);
    glt_glDeleteSync(h);h=glt_glFenceSync(0,0);slot=glt_fence_slot(h,&gen);
    result=GL_CONDITION_SATISFIED;assert(glt_glClientWaitSync(h,0,1)==GL_CONDITION_SATISFIED);
    assert(Q.fence_done[slot]==gen&&!Q.fence_failed[slot]);
    int calls=queued_calls;glt_glFinish();assert(queued_calls==calls+1&&finish_calls==1);
    puts("PASS GL thread failed creation/wait never signalled; finish executes on context worker");
    return 0;
}
