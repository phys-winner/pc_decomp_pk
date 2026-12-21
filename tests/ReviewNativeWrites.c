#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#define GENERIC_WRITE_ 0x40000000u
#define GENERIC_READ_ 0x80000000u
#define FILE_WRITE_DATA_ 2u
#define FILE_APPEND_DATA_ 4u
#define CREATE_NEW_ 1
#define CREATE_ALWAYS_ 2
#define OPEN_EXISTING_ 3
#define OPEN_ALWAYS_ 4
#define TRUNCATE_EXISTING_ 5
#define FILE_FLAG_DELETE_ON_CLOSE_ 0x4000000u
#define ERROR_FILE_NOT_FOUND_ 2
#define ERROR_PATH_NOT_FOUND_ 3
#define ERROR_FILE_EXISTS_ 80
#define ERROR_INVALID_PARAMETER_ 87
#define ERROR_ACCESS_DENIED_ 5
#define WIN_INVALID_HANDLE 0xffffffffu
#define RESOLVE_WRITE 4
#define RESOLVE_OVERLAY 1
#define O_CLOEXEC 0
#define void_log(...) ((void)0)
static const char *overlay_root="overlay";
static int copied, parents, lower_present=1, overlay_present, probe_plain_read, probe_flags, probe_leaf, probe_existed;
static void note_media_file(const char *p, const char *h, int ok) { (void)p; (void)h; (void)ok; }
static int under(const char *path, const char *root) { return !strncmp(path,root,strlen(root)); }
static int workshop_under(const char *path) { (void)path; return 0; }
static uint32_t void_errno_to_win32(int e) { return (unsigned)e; }
static int copy_up(const char *from, const char *to) { assert(under(from,"mod") && under(to,"overlay")); ++copied; return 0; }
static void archive_changed(const char *p) { (void)p; }
static void ro_forget(const char *p, int value) { (void)p; (void)value; }
static void prepare_write_parent(const char *p) { assert(under(p,"overlay")); ++parents; }
static char *to_host_ex(const char *path,int flags,int *parent,int *leaf,void *kind) {
    (void)path; (void)kind;
    int exists=(flags==RESOLVE_WRITE || overlay_present) ? overlay_present : lower_present;
    const char *result=(flags==RESOLVE_WRITE || overlay_present) ? "overlay/file" : "mod/file";
    if(parent) *parent=exists;
    if(leaf) *leaf=exists;
    return strdup(result);
}
__CREATE__
static uint64_t void_tick_ms(void) { return 100; }
static int test_open(const char *path,int flags,int permissions) {
    (void)permissions; assert(under(path,"overlay") && (flags&O_EXCL) && parents>0); return 42;
}
static void listing_forget_parent(const char *path,int value) { (void)path; (void)value; }
static int test_close(int fd) { assert(fd==42); return 0; }
#define open test_open
#define close test_close
__TEMP__
int main(void) {
    uint32_t error;
    assert(!create_file("Data/file",0x100u,OPEN_EXISTING_,0,&error));
    assert(copied==1 && parents==1 && probe_leaf==1 && !probe_plain_read); /* attributes copy up lower file */
    copied=parents=0;
    assert(!create_file("Data/file",GENERIC_WRITE_,CREATE_ALWAYS_,0,&error));
    assert(!copied && parents==1 && (probe_flags&O_CREAT) && (probe_flags&O_TRUNC) && probe_existed);
    parents=0;
    assert(!create_file("Data/file",GENERIC_WRITE_,TRUNCATE_EXISTING_,0,&error));
    assert(!copied && parents==1 && (probe_flags&O_CREAT) && probe_existed);
    assert(create_file("Data/file",GENERIC_WRITE_,CREATE_NEW_,0,&error)==WIN_INVALID_HANDLE && error==ERROR_FILE_EXISTS_);
    lower_present=0;
    assert(!create_file("Data/file",GENERIC_WRITE_,TRUNCATE_EXISTING_,0,&error));
    assert(!(probe_flags&O_CREAT) && !probe_leaf && !probe_existed); /* OS open will report missing */
    char name[256]; parents=0;
    assert(temp_file_name("C:\\Game\\Data","pk",0,name,sizeof name) && parents==1);
    puts("PASS native write attributes copy-up, empty truncation, existence checks, overlay temp files");
    return 0;
}
