#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pe_sha.inc"
#include "pk_exe_layout.h"
#include "pe_override.inc"

static const char *test_base;
static int strict_checks;
void void_log(const char *format,...)
{
    char line[2048]; va_list args; va_start(args,format); vsnprintf(line,sizeof line,format,args); va_end(args);
    if (strstr(line,"[port] PE identity check:") && strstr(line," reference, size=")) strict_checks++;
}
char *void_path_to_base_host(const char *windows)
{
    const char *name=strrchr(windows,'\\'); assert(name); name++;
    char path[4096]; snprintf(path,sizeof path,"%s/Bin/%s%s",test_base,strstr(windows,"\\Miles\\") ? "Miles/" : "",name);
    return strdup(path);
}
uint8_t *void_android_asset_read(const char *path,size_t *size) { (void)path; (void)size; return NULL; }
int void_android_asset_open(const char *path,int64_t *offset,int64_t *size) { (void)path; (void)offset; (void)size; errno=ENOENT; return -1; }

/* A host CRC32 implementation supplies zlib's checksum primitive to the production loader. */
unsigned long crc32(unsigned long initial,const unsigned char *data,unsigned int size)
{
    uint32_t crc=(uint32_t)initial ^ 0xffffffffu;
    for (unsigned int i=0;i<size;i++) {
        crc^=data[i];
        for (int bit=0;bit<8;bit++) crc=(crc>>1) ^ (0xedb88320u & (0u-(crc&1u)));
    }
    return crc ^ 0xffffffffu;
}
#include "pe_images.c"

static void flip(const char *path,long offset)
{
    FILE *f=fopen(path,"r+b"); assert(f);
    assert(!fseek(f,offset,offset<0 ? SEEK_END : SEEK_SET)); long at=ftell(f); int value=fgetc(f); assert(value!=EOF);
    assert(!fseek(f,at,SEEK_SET)); assert(fputc(value^1,f)!=EOF); assert(!fclose(f));
}
static uint8_t *read_bytes(const char *path,size_t *size)
{
    FILE *f=fopen(path,"rb"); assert(f); assert(!fseek(f,0,SEEK_END)); long n=ftell(f); assert(n>0);
    rewind(f); uint8_t *bytes=malloc((size_t)n); assert(bytes); assert(fread(bytes,1,(size_t)n,f)==(size_t)n); fclose(f); *size=(size_t)n; return bytes;
}
int main(int argc,char **argv)
{
    assert(argc==3); test_base=argv[1]; const char *folder=argv[2];
    const char *names[]={"mss32.dll","mssmp3.asi","msssoft.m3d","binkw32.dll","Engine.dll","D3Dev.dll","Painkiller.exe"};
    const uint32_t bases[]={0x21100000,0x26f00000,0x22400000,0x18000000,0x10000000,0x19000000,0x400000};
    for (int i=0;i<7;i++) {
        size_t size=0; uint8_t *bytes=void_pe_image(names[i],bases[i],i==1 || i==2,&size); assert(bytes && size); free(bytes);
    }
    assert(strict_checks==7);
    strict_checks=0;
    for (int i=0;i<7;i++) {
        char path[4096]; int chosen=prepared_image_path(folder,names[i],path,sizeof path);
        if (i==4) {
            assert(chosen); size_t n; uint8_t *bytes=read_bytes(path,&n); assert(pk_exe_layout_ok(names[i],bytes,n)); free(bytes);
        } else {
            assert(!chosen); size_t size=0; uint8_t *bytes=void_pe_image(names[i],bases[i],i==1 || i==2,&size); assert(bytes); free(bytes);
        }
    }
    assert(strict_checks==6); /* five auxiliary modules plus the unchanged EXE */
    for (int i=0;i<7;i++) if (i!=4 && i!=6) {
        char path[4096]; snprintf(path,sizeof path,"%s/Bin/%s%s",test_base,i==1 || i==2 ? "Miles/" : "",names[i]);
        flip(path,-1); size_t size=0; errno=0;
        uint8_t *bytes=void_pe_image(names[i],bases[i],i==1 || i==2,&size);
        assert(!bytes && errno==EILSEQ && strstr(void_pe_problem(),names[i]));
        flip(path,-1);
    }
    for (int i=4;i<=6;i+=2) {
        char path[4096]; snprintf(path,sizeof path,"%s/Bin/%s",test_base,names[i]); size_t size;
        uint8_t *bytes=read_bytes(path,&size); assert(pk_exe_layout_ok(names[i],bytes,size));
        size_t data=i==4 ? 0x3e8fffu : 0x8ffffu;
        bytes[data]^=1; assert(pk_exe_layout_ok(names[i],bytes,size));
        uint32_t pe=rd32(bytes+0x3c); bytes[pe+0x50]^=1; assert(!pk_exe_layout_ok(names[i],bytes,size));
        bytes[pe+0x50]^=1; bytes[0x1000]^=1; assert(!pk_exe_layout_ok(names[i],bytes,size)); free(bytes);
    }
    puts("PASS native PE checks: seven reference modules, partial overrides, five corrupted auxiliaries refused, C layout gate");
    return 0;
}
