/* Native rb FILE* for the guest CRT. GFile::Open/Read/Seek/Tell/GetC and the
 * pack readers call these symbols. A binary read is served here; any other
 * mode, and any FILE* this layer did not create, falls through to the lifted
 * CRT. GetC pokes _ptr/_cnt and calls _filbuf, so the guest object is the
 * MSVC layout and the bytes live in the guest window.
 *
 * Layout (VC6/2003 _iobuf, 32 bytes):
 *   0 ptr, 4 cnt, 8 base, 12 flag, 16 file, 20 charbuf, 24 bufsiz, 28 tmpfname
 * _IOREAD 1, _IOMYBUF 8, _IOEOF 0x10, _IOERR 0x20. charbuf holds the magic.
 */
#include "host.h"

#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define PK_FILE_MAGIC 0x504B4649u
#define PK_FILES 256
#define PK_BUF 32768u
#define PK_IOREAD 0x0001u
#define PK_IOMYBUF 0x0008u
#define PK_IOEOF 0x0010u
#define PK_IOERR 0x0020u

void sub_102888EB_lifted(void);
void sub_1028859B_lifted(void);
void sub_102885F1_lifted(void);
void sub_102886DA_lifted(void);
void sub_10288768_lifted(void);
void sub_10288DA6_lifted(void);
void sub_10289135_lifted(void);
void sub_10289749_lifted(void);
void sub_1028B628_lifted(void);

typedef struct pk_read_marker {
    struct pk_read_marker *next;
    int tid;
} pk_read_marker;

typedef struct {
    int live;
    int64_t asset_base;
    uint64_t generation;
    pk_read_marker *blocking;
    int slot;
    int buf_n;
    int64_t buf_pos;
    int64_t pos;
    uint64_t limit;
    uint32_t file_va;
    uint32_t buf_va;
} pk_file;

static pk_file pk_tab[PK_FILES];
static _Thread_local struct {
    int slot;
    pk_file *file;
    uint64_t generation;
    int64_t absolute;
    uint32_t dst, len;
} last_read;

int pk_stdio_reread(uint32_t source, uint32_t len, void *dst, int64_t *absolute)
{
    uint64_t delta = (uint64_t)source - last_read.dst;
    if (!last_read.file || !last_read.file->live ||
        last_read.file->generation != last_read.generation) return 0;
    if (!len || delta > last_read.len || len > last_read.len - delta) return 0;
    *absolute = last_read.absolute + (int64_t)delta;
    return void_ro_fresh_pread(last_read.slot, dst, len, *absolute) == (int)len;
}

static void pk_concurrent(pk_file *f)
{
    /* The guest lock protects this list; nodes stay on blocked callers' stacks. */
    if (!f->blocking) return;
    int tid = (int)syscall(SYS_gettid);
    for (pk_read_marker *r = f->blocking; r; r = r->next) {
        if (r->tid == tid) continue;
        static unsigned concurrent;
        unsigned n = ++concurrent;
        if (n == 1 || n % 64 == 0)
            void_log("[pk] concurrent fread on one FILE: n=%u", n);
        break;
    }
}

static int pk_pread(pk_file *f, void *dst, size_t n, int64_t pos)
{
    if (n < 16384) return void_ro_pread(f->slot, dst, n, pos);
    pk_read_marker marker = { f->blocking, (int)syscall(SYS_gettid) };
    f->blocking = &marker;
    int got = void_ro_pread(f->slot, dst, n, pos);
    pk_read_marker **link = &f->blocking;
    while (*link && *link != &marker) link = &(*link)->next;
    if (*link) *link = marker.next;
    return got;
}

static int pk_copy(uint32_t va, char *dst, size_t cap)
{
    if (!va || cap < 2) return 0;
    size_t i = 0;
    for (; i + 1 < cap; ++i) {
        if (!void_vm_readable(va + (uint32_t)i, 1)) return 0;
        char c = *(char *)GPTR(va + (uint32_t)i);
        dst[i] = c;
        if (!c) return 1;
    }
    return 0;
}

static pk_file *pk_ours(uint32_t fp)
{
    if (!fp || !void_vm_readable(fp, 32)) return NULL;
    if (MEM32(fp + 0x14) != PK_FILE_MAGIC) return NULL;
    uint32_t idx = MEM32(fp + 0x10);
    if (idx >= PK_FILES) return NULL;
    pk_file *f = &pk_tab[idx];
    if (!f->live || f->file_va != fp) return NULL;
    return f;
}

static void pk_ret(uint32_t eax)
{
    g_eax = eax;
    g_esp += 4u;
}

static int64_t pk_logical(pk_file *f)
{
    if (f->buf_pos < 0) return f->pos;
    uint32_t ptr = MEM32(f->file_va);
    uint32_t base = f->buf_va;
    if (ptr < base || ptr > base + (uint32_t)f->buf_n) {
        f->buf_pos = -1;
        return f->pos;
    }
    return f->buf_pos + (int64_t)(ptr - base);
}

static void pk_publish_empty(pk_file *f, int64_t pos)
{
    f->buf_pos = -1;
    f->buf_n = 0;
    f->pos = pos;
    MEM32(f->file_va) = f->buf_va;
    MEM32(f->file_va + 4) = 0;
    MEM32(f->file_va + 8) = f->buf_va;
}

static int pk_fill(pk_file *f, int64_t pos)
{
    pk_concurrent(f);
    if (pos < 0) pos = 0;
    if ((uint64_t)pos >= f->limit) {
        MEM32(f->file_va + 0xC) |= PK_IOEOF;
        pk_publish_empty(f, pos);
        return 0;
    }
    size_t n = PK_BUF;
    if ((uint64_t)n > f->limit - (uint64_t)pos) n = (size_t)(f->limit - (uint64_t)pos);
    int got = pk_pread(f, GPTR(f->buf_va), n, pos);
    if (got < 0) {
        MEM32(f->file_va + 0xC) |= PK_IOERR;
        pk_publish_empty(f, pos);
        return -1;
    }
    if (got == 0) {
        MEM32(f->file_va + 0xC) |= PK_IOEOF;
        pk_publish_empty(f, pos);
        return 0;
    }
    f->buf_pos = pos;
    f->buf_n = got;
    f->pos = pos;
    MEM32(f->file_va + 8) = f->buf_va;
    MEM32(f->file_va) = f->buf_va;
    MEM32(f->file_va + 4) = (uint32_t)got;
    return got;
}

static int pk_mode_rb(const char *mode)
{
    int binary = 0, read = 0, write = 0, append = 0, plus = 0;
    for (const char *p = mode; *p; ++p) {
        if (*p == 'r') read = 1;
        else if (*p == 'w') write = 1;
        else if (*p == 'a') append = 1;
        else if (*p == '+') plus = 1;
        else if (*p == 'b') binary = 1;
        else if (*p == 't') binary = 0;
    }
    return binary && read && !write && !append && !plus;
}

static int pk_fopen(void)
{
    uint32_t name_va = ARG(0), mode_va = ARG(1);
    char mode[16];
    if (!pk_copy(mode_va, mode, sizeof mode) || !pk_mode_rb(mode)) return 0;
    char *path = void_astr_utf8(name_va);
    if (!path) {
        pk_ret(0);
        return 1;
    }
    int64_t base = -1;
    uint64_t limit = 0;
    uint32_t err = 0;
    int slot = void_ro_acquire(path, &base, &limit, &err);
    free(path);
    if (slot < 0) {
        pk_ret(0);
        return 1;
    }
    int idx = -1;
    for (int i = 0; i < PK_FILES; ++i)
        if (!pk_tab[i].live) { idx = i; break; }
    uint32_t file = idx >= 0 ? void_galloc(32) : 0;
    uint32_t buf = file ? void_galloc(PK_BUF) : 0;
    if (idx < 0 || !file || !buf) {
        if (file) void_gfree(file);
        if (buf) void_gfree(buf);
        void_ro_release(slot);
        pk_ret(0);
        return 1;
    }
    pk_file *f = &pk_tab[idx];
    memset(f, 0, sizeof *f);
    static uint64_t generation;
    f->generation = ++generation;
    f->live = 1;
    f->slot = slot;
    f->asset_base = base < 0 ? 0 : base;
    f->buf_pos = -1;
    f->limit = limit;
    f->file_va = file;
    f->buf_va = buf;
    MEM32(file + 0) = buf;
    MEM32(file + 4) = 0;
    MEM32(file + 8) = buf;
    MEM32(file + 0xC) = PK_IOREAD | PK_IOMYBUF;
    MEM32(file + 0x10) = (uint32_t)idx;
    MEM32(file + 0x14) = PK_FILE_MAGIC;
    MEM32(file + 0x18) = PK_BUF;
    MEM32(file + 0x1C) = 0;
    pk_ret(file);
    return 1;
}

static int pk_fclose(void)
{
    pk_file *f = pk_ours(ARG(0));
    if (!f) return 0;
    if (last_read.len && last_read.slot == f->slot) last_read.len = 0;
    void_ro_release(f->slot);
    uint32_t file = f->file_va, buf = f->buf_va;
    memset(f, 0, sizeof *f);
    void_gfree(buf);
    void_gfree(file);
    pk_ret(0);
    return 1;
}

static int pk_read_into(pk_file *f, uint32_t dst, size_t need, size_t *got_out)
{
    pk_concurrent(f);
    size_t got = 0;
    while (got < need) {
        int64_t pos = pk_logical(f);
        if (f->buf_pos >= 0) {
            uint32_t ptr = MEM32(f->file_va);
            int off = (int)(ptr - f->buf_va);
            int unread = f->buf_n - off;
            if (off >= 0 && unread > 0) {
                size_t n = (size_t)unread;
                if (n > need - got) n = need - got;
                memcpy(GPTR(dst + (uint32_t)got), GPTR(ptr), n);
                MEM32(f->file_va) = ptr + (uint32_t)n;
                MEM32(f->file_va + 4) = (uint32_t)(unread - (int)n);
                got += n;
                continue;
            }
        }
        size_t chunk = need - got;
        if (chunk >= PK_BUF) {
            if ((uint64_t)pos >= f->limit) {
                MEM32(f->file_va + 0xC) |= PK_IOEOF;
                break;
            }
            size_t n = chunk;
            if ((uint64_t)n > f->limit - (uint64_t)pos) n = (size_t)(f->limit - (uint64_t)pos);
            int r = pk_pread(f, GPTR(dst + (uint32_t)got), n, pos);
            pk_publish_empty(f, pos);
            if (r < 0) {
                MEM32(f->file_va + 0xC) |= PK_IOERR;
                *got_out = got;
                return -1;
            }
            if (r == 0) {
                MEM32(f->file_va + 0xC) |= PK_IOEOF;
                break;
            }
            f->pos = pos + r;
            got += (size_t)r;
            if ((size_t)r < n) break;
            continue;
        }
        int filled = pk_fill(f, pos);
        if (filled <= 0) break;
    }
    *got_out = got;
    return 0;
}

static int pk_fread(void)
{
    uint32_t dst = ARG(0);
    uint32_t size = ARG(1);
    uint32_t count = ARG(2);
    pk_file *f = pk_ours(ARG(3));
    if (!f) return 0;
    last_read.len = 0;
    if (!size || !count || (uint64_t)size * count > 0x7FFFFFFFull) {
        pk_ret(0);
        return 1;
    }
    size_t bytes = (size_t)size * (size_t)count;
    if (bytes && !void_vm_writable(dst, (uint32_t)bytes)) {
        MEM32(f->file_va + 0xC) |= PK_IOERR;
        pk_ret(0);
        return 1;
    }
    int slot = f->slot;
    uint64_t generation = f->generation;
    int64_t absolute = f->asset_base + pk_logical(f);
    size_t got = 0;
    pk_read_into(f, dst, bytes, &got);
    last_read.slot = slot;
    last_read.file = f;
    last_read.generation = generation;
    last_read.absolute = absolute;
    last_read.dst = dst;
    last_read.len = (uint32_t)got;
    pk_ret((uint32_t)(got / size));
    return 1;
}

static int pk_seek(pk_file *f, int64_t next)
{
    /* MSVC fseek past the end succeeds; the following read returns EOF. */
    if (next < 0) return -1;
    pk_publish_empty(f, next);
    MEM32(f->file_va + 0xC) &= ~(PK_IOEOF | PK_IOERR);
    return 0;
}

static int pk_fseek(void)
{
    pk_file *f = pk_ours(ARG(0));
    if (!f) return 0;
    int32_t off = (int32_t)ARG(1);
    int origin = (int)ARG(2);
    int64_t cur = pk_logical(f);
    int64_t next;
    if (origin == 0) next = off;
    else if (origin == 1) next = cur + off;
    else if (origin == 2) next = (int64_t)f->limit + off;
    else {
        pk_ret(1);
        return 1;
    }
    if (pk_seek(f, next)) {
        pk_ret(1);
        return 1;
    }
    pk_ret(0);
    return 1;
}

static int pk_ftell(void)
{
    pk_file *f = pk_ours(ARG(0));
    if (!f) return 0;
    int64_t cur = pk_logical(f);
    if (cur < 0 || cur > 0x7FFFFFFF) {
        MEM32(f->file_va + 0xC) |= PK_IOERR;
        pk_ret(0xFFFFFFFFu);
        return 1;
    }
    pk_ret((uint32_t)cur);
    return 1;
}

static int pk_filbuf(void)
{
    pk_file *f = pk_ours(ARG(0));
    if (!f) return 0;
    int64_t pos = pk_logical(f);
    int n = pk_fill(f, pos);
    if (n <= 0) {
        pk_ret(0xFFFFFFFFu);
        return 1;
    }
    MEM32(f->file_va + 4) = (uint32_t)(n - 1);
    MEM32(f->file_va) = f->buf_va + 1u;
    pk_ret(*(uint8_t *)GPTR(f->buf_va));
    return 1;
}

static int pk_fwrite(void)
{
    pk_file *f = pk_ours(ARG(3));
    if (!f) return 0;
    MEM32(f->file_va + 0xC) |= PK_IOERR;
    pk_ret(0);
    return 1;
}

static int pk_fflush(void)
{
    uint32_t fp = ARG(0);
    if (!fp) return 0;
    if (!pk_ours(fp)) return 0;
    pk_ret(0);
    return 1;
}

static int pk_fsetpos(void)
{
    pk_file *f = pk_ours(ARG(0));
    uint32_t posp = ARG(1);
    if (!f) return 0;
    if (!posp || !void_vm_readable(posp, 8)) {
        pk_ret(1);
        return 1;
    }
    uint64_t off = (uint64_t)MEM32(posp) | ((uint64_t)MEM32(posp + 4) << 32);
    if (pk_seek(f, (int64_t)off)) {
        pk_ret(1);
        return 1;
    }
    pk_ret(0);
    return 1;
}

void sub_102888EB(void)
{
    if (!pk_fopen()) sub_102888EB_lifted();
}

void sub_1028859B(void)
{
    if (!pk_fclose()) sub_1028859B_lifted();
}

void sub_102885F1(void)
{
    if (!pk_fread()) sub_102885F1_lifted();
}

void sub_102886DA(void)
{
    if (!pk_fseek()) sub_102886DA_lifted();
}

void sub_10288768(void)
{
    if (!pk_ftell()) sub_10288768_lifted();
}

void sub_10288DA6(void)
{
    if (!pk_fwrite()) sub_10288DA6_lifted();
}

void sub_10289135(void)
{
    if (!pk_filbuf()) sub_10289135_lifted();
}

void sub_10289749(void)
{
    if (!pk_fflush()) sub_10289749_lifted();
}

void sub_1028B628(void)
{
    if (!pk_fsetpos()) sub_1028B628_lifted();
}
