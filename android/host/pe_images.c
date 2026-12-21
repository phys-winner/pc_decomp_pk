/* The PE images the lifted code was generated from (generated/input) are made here at load time from the
 * game's own Bin folder: the launcher's game part, C:\Games\Painkiller Black for the guest (files.c resolves
 * it case-insensitively). Each image moves to the port's private base (config/modules.json) as
 * tools/pe_rebase.py prepared it: HIGHLOW relocations plus the ImageBase field, nothing else; of the
 * GOG Black Edition 1.64 files only D3Dev.dll moves, the others already sit at their own bases. Every
 * image must then have the prepared copy's size and CRC-32, so another game version or a damaged copy
 * stops the start here, with the file named, instead of running the lifted code over the wrong bytes.
 * Only layout-validated Engine.dll/Painkiller.exe can come from a partial prepared folder (pe.c). */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

void void_log(const char *fmt, ...);
char *void_path_to_base_host(const char *windows_path);   /* files.c: ignores mod and Fix Compilation layers */
uint8_t *void_android_asset_read(const char *path, size_t *size);
int void_android_asset_open(const char *path, int64_t *offset, int64_t *size);

/* modules.inc's files: their place in the installation, and the size and CRC-32 of generated/input's copy
 * (tools/pe_rebase.py's output for the GOG files). Painkiller Black Edition 1.64 from GOG. */
static const struct { const char *file, *path; uint32_t size, crc; } images[] = {
    {"mss32.dll", "Bin/mss32.dll", 372736u, 0x8D123F27u},
    {"mssmp3.asi", "Bin/Miles/mssmp3.asi", 149504u, 0x55D2D8FAu},
    {"msssoft.m3d", "Bin/Miles/msssoft.m3d", 79360u, 0x1A5963C7u},
    {"binkw32.dll", "Bin/binkw32.dll", 338944u, 0x20FDDA69u},
    {"Engine.dll", "Bin/Engine.dll", 4440064u, 0xA0EB95B2u},
    {"D3Dev.dll", "Bin/D3Dev.dll", 1277952u, 0x566210F5u},
    {"Painkiller.exe", "Bin/Painkiller.exe", 1474560u, 0xDEFB25BFu},
};

/* Why the last start could not make an image: "missing" or "mismatch", a tab, the installation path. */
static char problem[96];

const char *void_pe_problem(void) { return problem; }
void void_pe_problem_set(const char *kind,const char *file) { snprintf(problem,sizeof problem,"%s\tBin/%s",kind,file); }

static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* The file offset of [rva, rva + length) when one section's raw data holds all of it; 0 if none does. */
static uint32_t raw_offset(const uint8_t *file, size_t size, uint32_t table, uint32_t sections,
                           uint32_t rva, uint32_t length)
{
    for (uint32_t i = 0; i < sections; ++i) {
        const uint8_t *s = file + table + 40u * i;
        uint32_t va = rd32(s + 12), raw_size = rd32(s + 16), raw = rd32(s + 20);
        if (rva >= va && (uint64_t)rva + length <= (uint64_t)va + raw_size && (uint64_t)raw + raw_size <= size)
            return raw + (rva - va);
    }
    return 0;
}

/* pe_rebase.rebase_image in place; 0 if the file cannot be relocated that way. */
static int rebase(uint8_t *file, size_t size, uint32_t base)
{
    uint32_t pe = size >= 0x40 ? rd32(file + 0x3C) : 0;
    if (!pe || (uint64_t)pe + 0xF8 > size || memcmp(file + pe, "PE\0\0", 4) || rd16(file + pe + 4) != 0x14C ||
        rd16(file + pe + 0x18) != 0x10B) return 0;
    uint32_t delta = base - rd32(file + pe + 0x34);
    if (!delta) return 1;
    uint32_t sections = rd16(file + pe + 6), table = pe + 0x18 + rd16(file + pe + 0x14);
    if ((uint64_t)table + 40u * sections > size) return 0;
    uint32_t length = rd32(file + pe + 0xA4);
    uint32_t at = raw_offset(file, size, table, sections, rd32(file + pe + 0xA0), length);
    if (!length || !at) return 0;
    for (uint32_t end = at + length; end - at >= 8;) {
        uint32_t page = rd32(file + at), block = rd32(file + at + 4);
        if (!block) break;                          /* pefile stops at an empty block */
        if (block < 8 || block > end - at) return 0;
        for (uint32_t k = at + 8; k + 2 <= at + block; k += 2) {
            uint16_t entry = rd16(file + k);
            if (!(entry >> 12)) continue;           /* IMAGE_REL_BASED_ABSOLUTE: padding */
            /* Only IMAGE_REL_BASED_HIGHLOW, on four bytes of raw section data. */
            uint32_t site = entry >> 12 == 3 ? raw_offset(file, size, table, sections, page + (entry & 0xFFFu), 4) : 0;
            if (!site) return 0;
            uint32_t value = rd32(file + site) + delta;
            memcpy(file + site, &value, 4);
        }
        at += block;
    }
    memcpy(file + pe + 0x34, &base, 4);
    return 1;
}

static uint8_t *read_all(const char *host, size_t *size)
{
    FILE *f = host ? fopen(host, "rb") : NULL;
    if (!f) {
        int64_t offset, length;
        int fd = host ? void_android_asset_open(host, &offset, &length) : -1;
        if (fd < 0) return NULL;
        close(fd);
        if (length < 0 || length > (64L << 20)) { errno = EFBIG; return NULL; }
        return void_android_asset_read(host, size);
    }
    uint8_t *data = NULL;
    long length = -1;
    int error = EIO;
    if (!fseek(f, 0, SEEK_END)) length = ftell(f);
    if (length >= 0 && length <= (64L << 20) && !fseek(f, 0, SEEK_SET) &&
        (data = (uint8_t *)malloc(length ? (size_t)length : 1)) && fread(data, 1, (size_t)length, f) == (size_t)length) {
        *size = (size_t)length;
    } else {
        free(data);
        data = NULL;
        if (length > (64L << 20)) error = EFBIG;
    }
    fclose(f);
    if (!data) errno = error;
    return data;
}

/* The prepared image of a lifted module (modules.inc's file name) at its private base: a malloc'd copy of
 * *size bytes, or NULL with errno ENOENT (no such file) or EILSEQ (not the file the port was built from).
 * A missing optional module is no problem of the start. */
uint8_t *void_pe_image(const char *file, uint32_t base, int optional, size_t *size)
{
    size_t i = 0, count = sizeof images / sizeof images[0];
    while (i < count && strcmp(images[i].file, file)) ++i;
    if (i == count) {
        void_log("[void] no source for image %s", file);
        snprintf(problem, sizeof problem, "missing\t%s", file);
        errno = ENOENT;
        return NULL;
    }
    char windows[128];
    snprintf(windows, sizeof windows, "C:\\Games\\Painkiller Black\\%s", images[i].path);
    for (char *p = windows; *p; ++p) if (*p == '/') *p = '\\';
    char *host = void_path_to_base_host(windows);
    size_t n = 0;
    errno = ENOENT;
    uint8_t *data = read_all(host, &n);
    if (!data) {
        int error = errno;
        void_log("[void] cannot read image %s from %s: %s", file, host ? host : images[i].path, strerror(error));
        if (!(optional && error == ENOENT)) snprintf(problem, sizeof problem, "missing\t%s", images[i].path);
        void_log("[port] PE identity check: %s %s",file,optional && error==ENOENT ? "absent (optional)" : "unreadable/refused");
        free(host);
        errno = error;
        return NULL;
    }
    int moved = n == images[i].size && rebase(data, n, base);
    uint32_t crc = (uint32_t)crc32(0, data, (uInt)n);
    if (!moved || crc != images[i].crc) {
        void_log("[port] PE identity check: %s mismatch/refused",file);
        void_log("[void] %s (%s) is not the file the port was built from: %zu bytes, CRC-32 %08X "
                 "(expected %u bytes, %08X: Painkiller Black Edition 1.64, GOG)",
                 images[i].path, host, n, crc, images[i].size, images[i].crc);
        snprintf(problem, sizeof problem, "mismatch\t%s", images[i].path);
        free(data);
        free(host);
        errno = EILSEQ;
        return NULL;
    }
    void_log("[void] image %s from %s at %08X, CRC-32 %08X", file, host, base, crc);
    void_log("[port] PE identity check: %s reference, size=%zu CRC-32=%08X",file,n,crc);
    free(host);
    *size = n;
    return data;
}
