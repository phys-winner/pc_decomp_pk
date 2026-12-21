#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifdef _WIN32
static ssize_t test_pread(int fd, void *buffer, size_t count, off_t offset)
{
    if (lseek(fd, offset, SEEK_SET) < 0) return -1;
    return read(fd, buffer, (unsigned)count);
}
#define pread test_pread
#endif
#include "pk_copy_up.h"

/* Execute the production layer-selection function with a deterministic directory backend.
 * The ARM64-only guest runtime cannot be linked into this host executable. */
#define DT_UNKNOWN 0
#define DT_REG 8
#define DT_DIR 4
#define RESOLVE_OVERLAY 1
#define RESOLVE_CACHED_ONLY 2
#define RESOLVE_WRITE 4
#define RESOLVE_BASE 8
typedef struct { const char *win; char host[1024]; } mount_t;
static mount_t mounts[]={{"C:\\Games\\Painkiller Black", "base"}};
static int mount_count=1;
static char game_root[1024]="base", overlay_root[1024]="overlay", mod_root[1024]="mod", mods_root[1024]="fix";
static int have[4]={1,1,1,1};
static unsigned char kind=DT_REG;
static int normalize(const char *input,char *out,size_t cap) { snprintf(out,cap,"%s",input); return 1; }
static int cacheable(const char *root) { (void)root; return 1; }
static void pk_port_command(const char *name) { (void)name; }
typedef struct { const char *host; } workshop_entry;
static int workshop_enabled;
static const workshop_entry *workshop_track(const char *name) { (void)name; static const workshop_entry entry={"workshop"}; return workshop_enabled ? &entry : NULL; }
static int resolve_below(char *host,size_t cap,const char *root,const char *rest,int *parent,unsigned char *out_kind,int cached)
{
    (void)cached;
    int i=!strcmp(root,"overlay") ? 0 : !strcmp(root,"mod") ? 1 : !strcmp(root,"fix") ? 2 : 3;
    snprintf(host,cap,"%s%s",root,rest);
    if (parent) *parent=have[i];
    if (out_kind) *out_kind=kind;
    return have[i];
}
#include "mod_resolve.inc"

static void resolved(const char *path,int flags,const char *root,int exists)
{
    int parent=0,leaf=0;
    char *result=to_host_ex(path,flags,&parent,&leaf,NULL);
    assert(result && !strncmp(result,root,strlen(root)) && leaf==exists);
    free(result);
}

int main(void)
{
    const char *path="C:\\Games\\Painkiller Black\\Data\\file";
    resolved(path,RESOLVE_OVERLAY,"overlay",1);
    have[0]=0; resolved(path,RESOLVE_OVERLAY,"mod",1);
    kind=DT_DIR; resolved(path,RESOLVE_OVERLAY,"mod",1); kind=DT_REG;
    have[1]=0; resolved(path,RESOLVE_OVERLAY,"fix",1);
    have[2]=0; resolved(path,RESOLVE_OVERLAY,"base",1);
    have[0]=have[1]=have[2]=1;
    resolved(path,RESOLVE_BASE,"base",1);
    resolved("C:\\Games\\Painkiller Black\\Bin\\Engine.dll",RESOLVE_BASE,"base",1);
    resolved("C:\\Games\\Painkiller Black\\Bin\\Miles\\msssoft.m3d",RESOLVE_BASE,"base",1);
    have[0]=have[1]=have[2]=have[3]=0; workshop_enabled=1;
    resolved(path,RESOLVE_BASE,"base",0);
    workshop_enabled=0; have[0]=have[1]=have[2]=have[3]=1;
    have[0]=0; resolved(path,RESOLVE_WRITE,"overlay",0);
    resolved("C:\\Games\\Painkiller Black\\SaveGames\\001",RESOLVE_OVERLAY,"overlay",0);
    puts("PASS production native resolver: overlay > mod > fix > game, directories, write redirection, save isolation");

    FILE *source=tmpfile(), *destination=tmpfile(); assert(source && destination);
    unsigned char *original=malloc(200000), *copied=malloc(180000); assert(original && copied);
    for (int i=0;i<200000;i++) original[i]=(unsigned char)(i*13+7);
    assert(fwrite(original,1,200000,source)==200000 && !fflush(source));
    assert(!pk_copy_up_bytes(fileno(source),fileno(destination),17,180000));
    assert(!fseek(destination,0,SEEK_SET) && fread(copied,1,180000,destination)==180000);
    assert(!memcmp(copied,original+17,180000));
    assert(!fseek(destination,0,SEEK_SET) && fputc(99,destination)!=EOF && !fflush(destination));
    assert(!fseek(source,0,SEEK_SET) && fread(copied,1,180000,source)==180000);
    assert(!memcmp(copied,original,180000));
    errno=0; assert(pk_copy_up_bytes(fileno(source),fileno(destination),199990,100)==-1 && errno==EIO);
    fclose(source); fclose(destination); free(original); free(copied);
    puts("PASS copy-up helper: bounded regions, multi-buffer copy, untouched source, short-source failure");
    return 0;
}
