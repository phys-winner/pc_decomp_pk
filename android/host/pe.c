/* Module manager: maps the lifted PE images at their (pre-based) addresses,
 * binds imports to lifted exports or host shims, runs the lifted DllMain on
 * LoadLibrary/FreeLibrary with Windows' reference counting, and answers the
 * module APIs. System DLLs are pseudo-modules: a header page and a name, with
 * GetProcAddress resolving to host shims. */
#define _GNU_SOURCE
#include "host.h"

uint32_t void_vm_user_top(void);
#include <ctype.h>
#include <stdatomic.h>
#include <errno.h>
#include <strings.h>
#include <unistd.h>

#define DLL_PROCESS_DETACH_ 0
#define DLL_PROCESS_ATTACH_ 1

enum { MOD_LIFTED_EXE, MOD_LIFTED_DLL, MOD_PSEUDO };
enum { ST_UNMAPPED, ST_MAPPED, ST_INITIALIZING, ST_READY, ST_DETACHING, ST_DETACHED };

struct void_module {
    char name[64];            /* file name as Windows reports it */
    char win_path[260];       /* GetModuleFileName result */
    int kind;
    int state;
    uint32_t base, size, entry;
    uint32_t refs;
    uint32_t attach_events, detach_events;
    uint8_t *pristine;        /* image bytes after binding, for reload after detach */
    int deps[128];             /* lifted modules this one imports statically */
    int dep_count;
    int holds_deps;
};

#define MAX_MODULES 128
static void_module modules[MAX_MODULES];
static int module_count;
static pthread_mutex_t loader_lock = PTHREAD_MUTEX_INITIALIZER;
/* Every module state change advances the epoch; void_module_prepare_call
 * rescans the table only after a change. */
static _Atomic uint32_t module_epoch = 1;
#define SET_MODULE_STATE(m, s) ((m)->state = (s), atomic_fetch_add_explicit(&module_epoch, 1u, memory_order_relaxed))

/* Lifted images, in the Windows build's order and bases. The Windows module
 * name is what the guest asks for; the file is the pre-based private copy. */
typedef struct { const char *name; const char *file; uint32_t base; int exe; int optional; } lifted_spec;
/* modules.inc is the whole table. A new provider is a change to this file too:
 * the Android build stamps objects from each .c, not from headers it includes. */
static const lifted_spec lifted[] = {
#include "modules.inc"
};

static const char *pseudo_names[] = {
    "kernel32.dll", "ntdll.dll", "kernelbase.dll", "user32.dll", "gdi32.dll", "advapi32.dll",
    "shell32.dll", "shlwapi.dll", "ole32.dll", "oleaut32.dll", "winmm.dll", "dbghelp.dll",
    "d3d9.dll", "d3dx9_36.dll", "d3dx9_35.dll", "d3dx9_31.dll", "d3dx9_25.dll", "d3d10.dll", "d3dx10_35.dll", "dxgi.dll", "dinput8.dll", "dsound.dll", "physxloader.dll", "msacm32.dll",
    "ws2_32.dll", "wsock32.dll", "setupapi.dll", "iphlpapi.dll", "version.dll", "imm32.dll",
    "comctl32.dll", "comdlg32.dll", "uxtheme.dll", "dwmapi.dll", "xinput1_3.dll", "xinput1_4.dll",
    "rpcrt4.dll", "wininet.dll", "oleacc.dll", "winspool.drv", "powrprof.dll", "openal32.dll",
    "steam_api.dll",
};

#define VIRTUAL_BIN "C:\\Games\\Painkiller Black\\Bin"
static uint32_t exe_base;

/* ------------------------------------------------------------ PE helpers */
static uint32_t nt_header(uint32_t base) { return base + MEM32(base + 0x3C); }
static uint32_t dir_rva(uint32_t base, int index) { return MEM32(nt_header(base) + 0x78 + 8 * (uint32_t)index); }
static uint32_t dir_size(uint32_t base, int index) { return MEM32(nt_header(base) + 0x7C + 8 * (uint32_t)index); }

static int name_matches(const char *want, const char *module_name)
{
    const char *file = want;
    for (const char *p = want; *p; ++p) if (*p == '\\' || *p == '/') file = p + 1;
    if (!strcasecmp(file, module_name)) return 1;
    /* "Engine" matches "Engine.dll": Windows appends .dll to a bare name. */
    size_t stem = strlen(module_name);
    const char *dot = strrchr(module_name, '.');
    if (dot && !strcasecmp(dot, ".dll")) stem = (size_t)(dot - module_name);
    return strlen(file) == stem && !strncasecmp(file, module_name, stem) && !strchr(file, '.');
}

static void_module *find_by_name(const char *name)
{
    for (int i = 0; i < module_count; ++i) if (name_matches(name, modules[i].name)) return &modules[i];
    return NULL;
}

static void_module *find_by_handle(uint32_t handle)
{
    for (int i = 0; i < module_count; ++i) if (modules[i].base == handle) return &modules[i];
    return NULL;
}

uint32_t void_module_exe_base(void) { return exe_base; }

/* -------------------------------------------------------------- exports */
static uint32_t thunk_for(const char *dll, const char *name, uint32_t ordinal, int create_missing);
static uint32_t export_lookup(uint32_t base, uint32_t name_or_ordinal)
{
    uint32_t rva = dir_rva(base, 0), size = dir_size(base, 0);
    if (!rva || !size) return 0;
    uint32_t dir = base + rva;
    uint32_t ordinal_base = MEM32(dir + 16), functions = MEM32(dir + 20), names = MEM32(dir + 24);
    uint32_t address_table = base + MEM32(dir + 28), name_table = base + MEM32(dir + 32);
    uint32_t ordinal_table = base + MEM32(dir + 36);
    uint32_t index = 0xFFFFFFFFu;
    if (name_or_ordinal < 0x10000u) {
        if (name_or_ordinal >= ordinal_base && name_or_ordinal - ordinal_base < functions)
            index = name_or_ordinal - ordinal_base;
    } else {
        const char *want = (const char *)GPTR(name_or_ordinal);
        for (uint32_t i = 0; i < names; ++i) {
            if (!strcmp((const char *)GPTR(base + MEM32(name_table + 4 * i)), want)) {
                index = MEM16(ordinal_table + 2 * i);
                break;
            }
        }
    }
    if (index == 0xFFFFFFFFu || index >= functions) return 0;
    uint32_t function = MEM32(address_table + 4 * index);
    if (!function) return 0;
    if (function >= rva && function < rva + size) {
        void_log("[void] forwarded export %s ignored", (const char *)GPTR(base + function));
        return 0;
    }
    uint32_t address = base + function;
    if (address == 0x1505AF90u) return thunk_for("msvcrt.dll", "_setjmp3", 0, 0);
    if (address == 0x1505D970u) return thunk_for("msvcrt.dll", "longjmp", 0, 0);
    if (address == 0x10034293u) return thunk_for("msvcr120.dll", "exit", 0, 0);
    if (address == 0x1007BBB8u) return thunk_for("msvcr120.dll", "_exit", 0, 0);
    if (address == 0x150685F0u) return thunk_for("msvcrt.dll", "exit", 0, 0);
    if (address == 0x15067FB0u) return thunk_for("msvcrt.dll", "_exit", 0, 0);
    return address;
}

/* ---------------------------------------------------------------- shims */
extern const void_shim __start_void_shims[], __stop_void_shims[];

const void_shim *void_shim_find(const char *dll, const char *name, uint32_t ordinal)
{
    for (const void_shim *s = __start_void_shims; s < __stop_void_shims; ++s) {
        if (strcasecmp(s->dll, dll)) continue;
        if (name && s->name && !strcmp(s->name, name)) return s;
        if (!name && ordinal && s->ordinal == ordinal) return s;
    }
    /* UT3 imports these version-independent signatures from August 2007.
     * Keep this allowlist narrow: other D3DX exports still need an explicit
     * implementation, and CheckVersion is registered for its exact SDK. */
    if ((!strcasecmp(dll, "d3dx9_35.dll") || !strcasecmp(dll, "d3dx9_31.dll")) && name &&
        (!strcmp(name, "D3DXCompileShader") || !strcmp(name, "D3DXDisassembleShader")))
        return void_shim_find("d3dx9_25.dll", name, ordinal);
    if (name && !strcmp(name, "D3DXMatrixInverse") &&
        (!strcasecmp(dll, "d3dx9_35.dll") || !strcasecmp(dll, "d3dx10_35.dll")))
        return void_shim_find("d3dx9_25.dll", name, ordinal);
    if (!strcasecmp(dll, "advapi32.dll") && name && !strcmp(name, "SystemFunction036"))
        return void_shim_find(dll, NULL, 36);
    if (name && (!strncasecmp(dll, "api-ms-win-", 11) || !strcasecmp(dll, "kernelbase.dll") ||
                 !strcasecmp(dll, "ntdll.dll")))
        return void_shim_find("kernel32.dll", name, ordinal);
    return NULL;
}

typedef struct { char key[96]; uint32_t va; } thunk_entry;
static thunk_entry *thunk_map;
static int thunk_map_count, thunk_map_cap;

static int missing_count;

/* Production builds keep no indirect-call trace, so each missing import gets
 * its own stub: the stub's index names the import in the trap. */
#define MISSING_STUBS 250
static const char *missing_names[MISSING_STUBS];
static uint32_t missing_vas[MISSING_STUBS];

static void missing_import_called(unsigned index)
{
    const char *name = index < MISSING_STUBS ? missing_names[index] : NULL;
    void_log("[void] unimplemented import %s called", name ? name : "?");
    void_lift_trap(index < MISSING_STUBS ? missing_vas[index] : 0, "unimplemented import");
}

#define MISSING_STUB(i) static void missing_stub_##i(void) { missing_import_called(i); }
#define MISSING_STUB10(r) MISSING_STUB(r##0) MISSING_STUB(r##1) MISSING_STUB(r##2) MISSING_STUB(r##3) \
    MISSING_STUB(r##4) MISSING_STUB(r##5) MISSING_STUB(r##6) MISSING_STUB(r##7) MISSING_STUB(r##8) MISSING_STUB(r##9)
MISSING_STUB(0) MISSING_STUB(1) MISSING_STUB(2) MISSING_STUB(3) MISSING_STUB(4)
MISSING_STUB(5) MISSING_STUB(6) MISSING_STUB(7) MISSING_STUB(8) MISSING_STUB(9)
MISSING_STUB10(1) MISSING_STUB10(2) MISSING_STUB10(3) MISSING_STUB10(4) MISSING_STUB10(5) MISSING_STUB10(6)
MISSING_STUB10(7) MISSING_STUB10(8) MISSING_STUB10(9) MISSING_STUB10(10) MISSING_STUB10(11) MISSING_STUB10(12)
MISSING_STUB10(13) MISSING_STUB10(14) MISSING_STUB10(15) MISSING_STUB10(16) MISSING_STUB10(17) MISSING_STUB10(18)
MISSING_STUB10(19) MISSING_STUB10(20) MISSING_STUB10(21) MISSING_STUB10(22) MISSING_STUB10(23) MISSING_STUB10(24)

#define MISSING_REF(i) missing_stub_##i,
#define MISSING_REF10(r) MISSING_REF(r##0) MISSING_REF(r##1) MISSING_REF(r##2) MISSING_REF(r##3) MISSING_REF(r##4) \
    MISSING_REF(r##5) MISSING_REF(r##6) MISSING_REF(r##7) MISSING_REF(r##8) MISSING_REF(r##9)
static void (*const missing_stubs[MISSING_STUBS])(void) = {
    MISSING_REF(0) MISSING_REF(1) MISSING_REF(2) MISSING_REF(3) MISSING_REF(4)
    MISSING_REF(5) MISSING_REF(6) MISSING_REF(7) MISSING_REF(8) MISSING_REF(9)
    MISSING_REF10(1) MISSING_REF10(2) MISSING_REF10(3) MISSING_REF10(4) MISSING_REF10(5) MISSING_REF10(6)
    MISSING_REF10(7) MISSING_REF10(8) MISSING_REF10(9) MISSING_REF10(10) MISSING_REF10(11) MISSING_REF10(12)
    MISSING_REF10(13) MISSING_REF10(14) MISSING_REF10(15) MISSING_REF10(16) MISSING_REF10(17) MISSING_REF10(18)
    MISSING_REF10(19) MISSING_REF10(20) MISSING_REF10(21) MISSING_REF10(22) MISSING_REF10(23) MISSING_REF10(24)
};

/* Beyond the named stubs the last indirect-call record (diagnostic builds) names it. */
static void missing_import(void)
{
    uint32_t va = g_icall_trace[(g_icall_trace_idx - 1) & (ICALL_TRACE_SIZE - 1)];
    const char *name = void_thunk_name(va);
    void_log("[void] unimplemented import %s called from %08X", name ? name : "?", g_cur_func);
    void_lift_trap(va, "unimplemented import");
}

static uint32_t thunk_for(const char *dll, const char *name, uint32_t ordinal, int create_missing)
{
    char key[96];
    if (name) snprintf(key, sizeof key, "%s!%s", dll, name);
    else snprintf(key, sizeof key, "%s!#%u", dll, ordinal);
    for (char *p = key; *p && *p != '!'; ++p) *p = (char)tolower((unsigned char)*p);
    const void_shim *shim = void_shim_find(dll, name, ordinal);
    /* Feature detection must not mistake an earlier static-import trap for an API. */
    if (!create_missing && !shim) return 0;
    for (int i = 0; i < thunk_map_count; ++i) if (!strcmp(thunk_map[i].key, key)) return thunk_map[i].va;
    uint32_t va = 0;
    if (shim) {
        va = void_thunk(shim->fn, shim->name ? shim->name : key);
    } else if (create_missing) {
        char *name = strdup(key);
        if (missing_count < MISSING_STUBS) {
            va = void_thunk(missing_stubs[missing_count], name);
            missing_names[missing_count] = name;
            missing_vas[missing_count] = va;
        } else {
            va = void_thunk(missing_import, name);
        }
        ++missing_count;
        void_log("[void] import %s has no host implementation (traps if called)", key);
    } else {
        return 0;
    }
    if (thunk_map_count == thunk_map_cap) {
        if (thunk_map_cap > (1 << 19)) {
            void_log("[void] thunk map at %d entries; %s is not cached", thunk_map_cap, key);
            return va;
        }
        int next = thunk_map_cap ? thunk_map_cap * 2 : 256;
        /* realloc failure returns NULL and leaves the old block allocated.
         * Assigning that NULL dropped the map and the next line crashed. */
        thunk_entry *grown = (thunk_entry *)realloc(thunk_map, (size_t)next * sizeof *thunk_map);
        if (!grown) {
            void_log("[void] thunk map realloc failed; %s is not cached", key);
            return va;
        }
        thunk_map = grown;
        thunk_map_cap = next;
    }
    snprintf(thunk_map[thunk_map_count].key, sizeof thunk_map[0].key, "%s", key);
    thunk_map[thunk_map_count++].va = va;
    return va;
}

/* --------------------------------------------------------------- mapping */
static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return void_android_asset_read(path, size);
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *data = (uint8_t *)malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return NULL; }
    fclose(f);
    *size = (size_t)n;
    return data;
}

static uint32_t sha_rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(uint32_t h[8], const uint8_t block[64])
{
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | block[i * 4 + 3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = sha_rotr(w[i - 15], 7) ^ sha_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha_rotr(w[i - 2], 17) ^ sha_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + s1 + ch + k[i] + w[i];
        uint32_t s0 = sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + s0 + maj;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    size_t off = 0;
    while (len - off >= 64) {
        sha256_block(h, data + off);
        off += 64;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof tail);
    size_t rem = len - off;
    if (rem) memcpy(tail, data + off, rem);
    tail[rem] = 0x80;
    size_t tail_len = rem + 1 <= 56 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; ++i) tail[tail_len - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha256_block(h, tail);
    if (tail_len == 128) sha256_block(h, tail + 64);
    for (int i = 0; i < 8; ++i) {
        out[i * 4] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)h[i];
    }
}

static void sha256_selftest(void)
{
    static int done;
    if (done) return;
    done = 1;
    uint8_t out[32];
    static const uint8_t empty[32] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55
    };
    static const uint8_t abc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };
    sha256((const uint8_t *)"", 0, out);
    if (memcmp(out, empty, 32)) void_fatal("sha256 empty selftest failed");
    sha256((const uint8_t *)"abc", 3, out);
    if (memcmp(out, abc, 32)) void_fatal("sha256 abc selftest failed");
}

#include "pk_exe_layout.h"

/* pe_images.c: a checked image from the base game's Bin folder. */
uint8_t *void_pe_image(const char *file, uint32_t base, int optional, size_t *size);
void void_pe_problem_set(const char *kind,const char *file);

/* Maps the image file at `path`, or the bytes `prepared` already made of it (owned: freed here). */
static int map_image(void_module *m, const char *path, uint32_t expected_base, uint8_t *prepared, size_t prepared_size, int overridden)
{
    size_t file_size = prepared_size;
    uint8_t *file = prepared ? prepared : read_file(path, &file_size);
    if (!file) { void_log("[void] cannot read image %s: %s", path, strerror(errno)); return 0; }
    uint32_t lfanew = file_size > 0x40 ? *(uint32_t *)(file + 0x3C) : 0;
    if (!prepared && (file_size < 0x40 || file[0] != 'M' || file[1] != 'Z' || (uint64_t)lfanew + 0xF8 > file_size ||
        memcmp(file + lfanew, "PE\0\0", 4) || *(uint16_t *)(file + lfanew + 4) != 0x14C ||
        *(uint16_t *)(file + lfanew + 0x18) != 0x10B)) {
        free(file);
        file = void_android_asset_read(path, &file_size);
        lfanew = file && file_size > 0x40 ? *(uint32_t *)(file + 0x3C) : 0;
    }
    if (!file) { void_log("[void] cannot read image %s: %s", path, strerror(errno)); return 0; }
    if (file_size < 0x40 || file[0] != 'M' || file[1] != 'Z' || (uint64_t)lfanew + 0xF8 > file_size ||
        memcmp(file + lfanew, "PE\0\0", 4) || *(uint16_t *)(file + lfanew + 4) != 0x14C ||
        *(uint16_t *)(file + lfanew + 0x18) != 0x10B) {
        void_log("[void] %s is not a PE32 i386 image", path);
        free(file);
        return 0;
    }
    if (overridden) {
        if (!pk_exe_layout_ok(m->name,file,file_size)) {
            void_log("[port] PE layout refused: %s",m->name);
            void_pe_problem_set("mismatch",m->name);
            free(file); return 0;
        }
        void_log("[port] PE identity check: %s reference layout, changed writable data accepted",m->name);
    }
    uint32_t image_base = *(uint32_t *)(file + lfanew + 0x34);
    uint32_t image_size = *(uint32_t *)(file + lfanew + 0x50);
    uint32_t headers = *(uint32_t *)(file + lfanew + 0x54);
    uint32_t entry_rva = *(uint32_t *)(file + lfanew + 0x28);
    uint16_t sections = *(uint16_t *)(file + lfanew + 6);
    uint16_t optional = *(uint16_t *)(file + lfanew + 0x14);
    uint64_t table_end = (uint64_t)lfanew + 0x18 + optional + 40u * sections;
    if (optional < 0xE0 || table_end > file_size || headers > file_size || headers > image_size ||
        !image_size || (uint64_t)image_base + image_size > void_vm_user_top() || entry_rva >= image_size) {
        void_log("[ut3] malformed PE headers in %s", path);
        free(file);
        return 0;
    }
    if (image_base != expected_base) {
        void_log("[void] %s prefers %08X, expected pre-based %08X", path, image_base, expected_base);
        free(file);
        return 0;
    }
    if (!void_vm_claim(image_base, image_size, 0x04u)) {
        void_log("[void] cannot claim %08X+%08X for %s", image_base, image_size, path);
        free(file);
        return 0;
    }
    memcpy(GPTR(image_base), file, headers < file_size ? headers : file_size);
    uint32_t table = lfanew + 0x18 + optional;
    for (uint16_t i = 0; i < sections; ++i) {
        uint8_t *s = file + table + 40u * i;
        uint32_t va = *(uint32_t *)(s + 12), raw_size = *(uint32_t *)(s + 16), raw = *(uint32_t *)(s + 20);
        uint32_t virtual_size = *(uint32_t *)(s + 8);
        uint32_t copy = raw_size;
        if ((uint64_t)va + virtual_size > image_size) {
            void_log("[ut3] %s: section %u virtual span out of bounds", path, i);
            free(file);
            void_vm_free(image_base, 0, 0x8000u); /* MEM_RELEASE: claim already succeeded */
            return 0;
        }
        if (raw && copy) {
            if ((uint64_t)raw + copy > file_size || (uint64_t)va + copy > image_size) {
                void_log("[void] %s: section %u out of bounds", path, i);
                free(file);
                void_vm_free(image_base, 0, 0x8000u);
                return 0;
            }
            memcpy(GPTR(image_base + va), file + raw, copy);
        }
    }
    if (m->kind == MOD_LIFTED_EXE) {
        uint16_t characteristics = MEM16(image_base + lfanew + 0x16);
        MEM16(image_base + lfanew + 0x16) = void_vm_user_top() > 0x80000000u
            ? characteristics | 0x20u : characteristics & (uint16_t)~0x20u;
    }
    sha256_selftest();
    uint8_t dig[32];
    sha256(file, file_size, dig);
    char hex[65];
    static const char *nybble = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        hex[i * 2] = nybble[dig[i] >> 4];
        hex[i * 2 + 1] = nybble[dig[i] & 15];
    }
    hex[64] = 0;
    void_log("[void] image %s sha256 %s bytes %zu", m->name, hex, file_size);
    free(file);
    m->base = image_base;
    m->size = image_size;
    m->entry = entry_rva ? image_base + entry_rva : 0;
    SET_MODULE_STATE(m, ST_MAPPED);
    void_dispatch_image(image_base, image_base + image_size);
    uint32_t tls = dir_rva(image_base, 9);
    if (tls && !void_tls_register(image_base, image_base + tls)) return 0;
    return 1;
}

static int image_range(const void_module *m, uint32_t va, uint32_t size)
{
    return va >= m->base && va - m->base <= m->size && size <= m->size - (va - m->base);
}

static int image_string(const void_module *m, uint32_t va)
{
    return image_range(m, va, 1) && memchr(GPTR(va), 0, m->size - (va - m->base)) != NULL;
}

uint32_t void_original_export(uint32_t base, const char *name)
{
    uint32_t guest = void_gstrdup(name);
    uint32_t result = export_lookup(base, guest);
    void_gfree(guest);
    return result;
}

static int d3dx43_texture_name(const char *dll, const char *name)
{
    if (!dll || !name || strcasecmp(dll, "d3dx9_43.dll")) return 0;
    return !strcmp(name, "D3DXCreateTextureFromFileExA") || !strcmp(name, "D3DXCreateTextureFromFileExW") ||
        !strcmp(name, "D3DXCreateTextureFromFileInMemoryEx") || !strcmp(name, "D3DXCreateCubeTextureFromFileExA") ||
        !strcmp(name, "D3DXCreateCubeTextureFromFileExW") || !strcmp(name, "D3DXCreateCubeTextureFromFileInMemoryEx");
}

static int bind_table(void_module *m, uint32_t dll_va, uint32_t names, uint32_t slots,
                      int names_are_rva, int delayed)
{
    if (!image_string(m, dll_va) || !MEM8(dll_va) || !names || !slots) return 0;
    const char *dll = (const char *)GPTR(dll_va);
    void_module *target = find_by_name(dll);
    if (!delayed && target && target->kind != MOD_PSEUDO) {
        int index = (int)(target - modules), known = 0;
        for (int i = 0; i < m->dep_count; ++i) known |= m->deps[i] == index;
        if (!known) {
            if (m->dep_count == 128) return 0;
            m->deps[m->dep_count++] = index;
        }
    }
    for (uint32_t i = 0; i < m->size / 4; ++i) {
        if (i > (UINT32_MAX - names) / 4 || i > (UINT32_MAX - slots) / 4 ||
            !image_range(m, names + 4 * i, 4) || !image_range(m, slots + 4 * i, 4)) return 0;
        uint32_t entry = MEM32(names + 4 * i);
        if (!entry) return 1;
        uint32_t name = 0;
        if (!(entry & 0x80000000u)) {
            uint64_t full = (names_are_rva ? (uint64_t)m->base : 0) + entry + 2u;
            if (full > UINT32_MAX || !image_string(m, (uint32_t)full) || !MEM8((uint32_t)full)) return 0;
            name = (uint32_t)full;
        }
        uint32_t value;
        if (target && target->kind != MOD_PSEUDO) {
            if (name && !strcasecmp(target->name, "D3DCompiler_43.dll") && !strcmp((const char *)GPTR(name), "D3DCompile"))
                value = thunk_for(target->name, (const char *)GPTR(name), 0, 0);
            else if (!name && !strcasecmp(target->name, "D3DCompiler_43.dll") && (entry & 0xFFFFu) == 3)
                value = thunk_for(target->name, "D3DCompile", 0, 0);
            else if (name && d3dx43_texture_name(target->name, (const char *)GPTR(name)))
                value = thunk_for(target->name, (const char *)GPTR(name), 0, 0);
            else value = export_lookup(target->base, name ? name : entry & 0xFFFFu);
            if (!value) {
                void_log("[ut3] %s: unresolved lifted import %s!%s", m->name, dll,
                         name ? (const char *)GPTR(name) : "#ordinal");
                return 0;
            }
        } else {
            value = thunk_for(dll, name ? (const char *)GPTR(name) : NULL,
                              name ? 0 : entry & 0xFFFFu, 1);
        }
        MEM32(slots + 4 * i) = value;
    }
    return 0;
}

static int bind_imports(void_module *m)
{
    uint32_t rva = dir_rva(m->base, 1), size = dir_size(m->base, 1);
    if (rva) {
        if ((uint64_t)rva + size > m->size) return 0;
        int terminated = 0;
        for (uint32_t offset = 0; offset + 20 <= size; offset += 20) {
            uint32_t d = m->base + rva + offset;
            if (!MEM32(d + 12)) { terminated = 1; break; }
            uint32_t names_rva = MEM32(d) ? MEM32(d) : MEM32(d + 16);
            if (MEM32(d + 12) >= m->size || names_rva >= m->size || MEM32(d + 16) >= m->size ||
                !bind_table(m, m->base + MEM32(d + 12), m->base + names_rva,
                            m->base + MEM32(d + 16), 1, 0)) return 0;
        }
        if (!terminated) return 0;
    }
    rva = dir_rva(m->base, 13);
    size = dir_size(m->base, 13);
    if (!rva) return 1;
    if ((uint64_t)rva + size > m->size) return 0;
    for (uint32_t offset = 0; offset + 32 <= size; offset += 32) {
        uint32_t d = m->base + rva + offset, attrs = MEM32(d);
        if (!MEM32(d + 4)) return 1;
        if (attrs & ~1u) return 0;
        uint32_t field[4];
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t raw = MEM32(d + 4 + 4 * i);
            uint64_t va = (attrs & 1u) && raw ? (uint64_t)m->base + raw : raw;
            if (va > UINT32_MAX) return 0;
            field[i] = (uint32_t)va;
        }
        /* Bind the IAT now; lifted delay DLLs attach only at their first resolved call. */
        if (!bind_table(m, field[0], field[3], field[2], (attrs & 1u) != 0, 1)) return 0;
        if (field[1]) {
            if (!image_range(m, field[1], 4)) return 0;
            void_module *target = find_by_name((const char *)GPTR(field[0]));
            MEM32(field[1]) = target ? target->base : 0;
        }
    }
    return 0;
}

static void add_pseudo(const char *name)
{
    if (module_count >= MAX_MODULES) void_fatal("module table full");
    void_module *m = &modules[module_count++];
    memset(m, 0, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name);
    snprintf(m->win_path, sizeof m->win_path, "C:\\Windows\\system32\\%s", name);
    m->kind = MOD_PSEUDO;
    SET_MODULE_STATE(m, ST_READY);
    m->refs = 1;
    m->size = 0x1000;
    m->base = void_vm_alloc(0, 0x1000, 0x3000u, 0x04u);
    if (!m->base) void_fatal("pseudo module allocation failed");
    /* A minimal MZ/PE header so code that inspects a module handle sees one. */
    MEM16(m->base) = 0x5A4D;
    MEM32(m->base + 0x3C) = 0x80;
    MEM32(m->base + 0x80) = 0x00004550;
    MEM16(m->base + 0x84) = 0x14C;
    MEM16(m->base + 0x94) = 0xE0;
    MEM16(m->base + 0x98) = 0x10B;
    MEM32(m->base + 0x98 + 0x1C) = m->base;
    MEM32(m->base + 0x98 + 0x38) = 0x1000;
}

static int is_lifted_name(const char *name)
{
    for (size_t i = 0; i < sizeof lifted / sizeof lifted[0]; ++i)
        if (name_matches(name, lifted[i].name)) return 1;
    return 0;
}

static void add_system_pseudos(void)
{
    for (size_t i = 0; i < sizeof pseudo_names / sizeof pseudo_names[0]; ++i)
        if (!is_lifted_name(pseudo_names[i])) add_pseudo(pseudo_names[i]);
}

static int prepared_image_path(const char *folder,const char *file,char *path,size_t capacity)
{
    if (!folder || !*folder || (strcmp(file,"Engine.dll") && strcmp(file,"Painkiller.exe"))) return 0;
    int n=snprintf(path,capacity,"%s/%s",folder,file);
    return n>=0 && (size_t)n<capacity && !access(path,F_OK);
}

/* Partial overrides: only Engine.dll/Painkiller.exe can replace checked base images.
 * Explicit tool folders cannot bypass auxiliary-module identity or reference layout validation. */
int void_modules_init(const char *image_dir)
{
    add_system_pseudos();
    int from_folder = image_dir && *image_dir;
    void_log("[void] PE images from checked base%s%s",from_folder ? "; optional Engine.dll/Painkiller.exe overrides: " : "",from_folder ? image_dir : "");
    for (size_t i = 0; i < sizeof lifted / sizeof lifted[0]; ++i) {
        if (module_count >= MAX_MODULES) void_fatal("module table full");
        void_module *m = &modules[module_count++];
        memset(m, 0, sizeof *m);
        snprintf(m->name, sizeof m->name, "%s", lifted[i].name);
        snprintf(m->win_path, sizeof m->win_path, "%s\\%s", VIRTUAL_BIN, lifted[i].name);
        m->kind = lifted[i].exe ? MOD_LIFTED_EXE : MOD_LIFTED_DLL;
        char path[1024];
        uint8_t *prepared = NULL;
        size_t prepared_size = 0;
        int overridden=0;
        overridden=prepared_image_path(image_dir,lifted[i].file,path,sizeof path);
        if (!overridden) {
            snprintf(path, sizeof path, "%s", lifted[i].file);
            prepared = void_pe_image(lifted[i].file, lifted[i].base, lifted[i].optional, &prepared_size);
            if (!prepared && lifted[i].optional && errno == ENOENT) {
                void_log("[void] optional module %s not installed", lifted[i].name);
                --module_count;
                continue;
            }
            if (!prepared) return 0;
        }
        if (!prepared && lifted[i].optional && access(path, F_OK)) {
            void_log("[void] optional module %s not installed", lifted[i].name);
            --module_count;
            continue;
        }
        if (!map_image(m, path, lifted[i].base, prepared, prepared_size, overridden)) return 0;
        if (lifted[i].exe) { exe_base = m->base; SET_MODULE_STATE(m, ST_READY); m->refs = 1; }
        void_log("[void] mapped %s at %08X size %08X entry %08X", m->name, m->base, m->size, m->entry);
        extern void pk_port_image_mapped(const char *name, uint32_t base, uint32_t size);
        pk_port_image_mapped(m->name, m->base, m->size);
    }
    int ok = 1;
    for (int i = 0; i < module_count; ++i) if (modules[i].kind != MOD_PSEUDO) ok &= bind_imports(&modules[i]);
    if (!ok) return 0;
    for (int i = 0; i < module_count; ++i) {
        void_module *m = &modules[i];
        if (m->kind != MOD_LIFTED_DLL) continue;
        m->pristine = (uint8_t *)malloc(m->size);
        memcpy(m->pristine, GPTR(m->base), m->size);
    }
    void_log("[void] %d modules ready, %d host import gaps", module_count, missing_count);
    /* VOID_DEBUG_IAT=<hex VA>: what an import slot was bound to. */
    const char *iat = getenv("VOID_DEBUG_IAT");
    if (iat && *iat) {
        uint32_t slot = (uint32_t)strtoul(iat, NULL, 16), target = MEM32(slot);
        const char *name = void_thunk_name(target);
        void_log("[void] import slot %08X -> %08X (%s)", slot, target, name ? name : "not a host thunk");
    }
    return 1;
}

/* ------------------------------------------------------------ lifecycle */
static uint32_t dll_event(void_module *m, uint32_t reason, uint32_t reserved)
{
    void_tls_callbacks(m->base, reason);
    if (!m->entry) return 1;
    uint32_t args[3] = { m->base, reason, reserved };
    uint32_t seh = MEM32(g_fs_base);
    uint32_t result = void_call_guest(m->entry, 3, args, 1);
    if (MEM32(g_fs_base) != seh) void_lift_trap(m->entry, "DLL entry did not restore its SEH chain");
    return result;
}

static int module_release(void_module *m, uint32_t reserved, int release_reference);
static uint32_t module_acquire(void_module *m);

void void_module_prepare_call(uint32_t va)
{
    /* Every indirect-call resolution miss comes here, and the scan of the whole
     * module table cost ~1% of the game thread in a race (Huawei POT-LX1). A
     * lifted DLL the game never calls stays mapped but unattached for the whole
     * run, so the modules that may need an attach are listed again only after a
     * state change; module ranges are disjoint, as in the full scan. */
    static uint32_t scanned_epoch;
    static int pending[MAX_MODULES], pending_count;
    uint32_t epoch = atomic_load_explicit(&module_epoch, memory_order_relaxed);
    if (scanned_epoch != epoch) {
        pending_count = 0;
        for (int i = 0; i < module_count; ++i)
            if (modules[i].kind == MOD_LIFTED_DLL && (modules[i].state == ST_MAPPED || modules[i].state == ST_DETACHED))
                pending[pending_count++] = i;
        scanned_epoch = epoch;
    }
    for (int k = 0; k < pending_count; ++k) {
        void_module *m = &modules[pending[k]];
        if (va < m->base || va - m->base >= m->size || (m->state != ST_MAPPED && m->state != ST_DETACHED)) continue;
        void_regs saved;
        void_regs_save(&saved);
        uint32_t result = module_acquire(m);
        void_regs_load(&saved);
        if (!result) void_fatal("delay DLL %s failed to initialize before %08X", m->name, va);
    }
}


static uint32_t module_acquire(void_module *m)
{
    if (m->kind == MOD_PSEUDO) return m->base;
    if (m->kind == MOD_LIFTED_EXE) return m->base;
    if (m->state == ST_INITIALIZING) { ++m->refs; return m->base; }
    if (m->state == ST_DETACHED && m->pristine && !m->refs) {
        /* Final detach finished its CRT cleanup: restore the bound image so
         * the next attach starts from the original static state. */
        memcpy(GPTR(m->base), m->pristine, m->size);
        SET_MODULE_STATE(m, ST_MAPPED);
        void_log("[void] %s image restored for reload", m->name);
    }
    if (m->state == ST_MAPPED) {
        SET_MODULE_STATE(m, ST_INITIALIZING);
        /* Static imports are attached first and stay attached until this
         * module's final detach, as the Windows loader does. */
        for (int i = 0; i < m->dep_count; ++i) {
            if (!module_acquire(&modules[m->deps[i]])) {
                for (int k = 0; k < i; ++k) module_release(&modules[m->deps[k]], 0, 1);
                SET_MODULE_STATE(m, ST_MAPPED);
                return 0;
            }
        }
        m->holds_deps = 1;
        ++m->attach_events;
        uint32_t result = dll_event(m, DLL_PROCESS_ATTACH_, 0);
        void_log("[void] lifted %s attach #%u result=%08X", m->name, m->attach_events, result);
        if (!result) {
            SET_MODULE_STATE(m, ST_DETACHED);
            for (int i = 0; i < m->dep_count; ++i) module_release(&modules[m->deps[i]], 0, 1);
            m->holds_deps = 0;
            return 0;
        }
        SET_MODULE_STATE(m, ST_READY);
    }
    if (m->state != ST_READY) return 0;
    ++m->refs;
    return m->base;
}

int void_modules_start(void)
{
    void_module *exe = find_by_handle(exe_base);
    if (!exe) return 0;
    for (int i = 0; i < exe->dep_count; ++i)
        if (!module_acquire(&modules[exe->deps[i]])) return 0;
    void_tls_callbacks(exe->base, DLL_PROCESS_ATTACH_);
    return 1;
}

static int module_release(void_module *m, uint32_t reserved, int release_reference)
{
    if (m->kind != MOD_LIFTED_DLL) return 1;
    if (m->state != ST_READY || (release_reference && !m->refs)) return 0;
    if (release_reference && --m->refs) return 1;
    SET_MODULE_STATE(m, ST_DETACHING);
    ++m->detach_events;
    uint32_t result = dll_event(m, DLL_PROCESS_DETACH_, reserved);
    SET_MODULE_STATE(m, ST_DETACHED);
    m->refs = 0;
    void_log("[void] lifted %s detach #%u result=%08X reserved=%08X", m->name, m->detach_events, result, reserved);
    if (m->holds_deps) {
        m->holds_deps = 0;
        for (int i = 0; i < m->dep_count; ++i) module_release(&modules[m->deps[i]], reserved, 1);
    }
    return 1;
}

uint32_t void_module_load(const char *name)
{
    pthread_mutex_lock(&loader_lock);
    void_module *m = find_by_name(name);
    uint32_t handle = 0;
    if (m) {
        pthread_mutex_unlock(&loader_lock);
        handle = module_acquire(m);
        if (!handle) void_set_last_error(ERROR_DLL_INIT_FAILED_);
        return handle;
    }
    pthread_mutex_unlock(&loader_lock);
    void_log("[void] LoadLibrary(%s): no such module (caller %08X)", name, g_cur_func);
    void_set_last_error(ERROR_MOD_NOT_FOUND_);
    return 0;
}

uint32_t void_module_handle(const char *name)
{
    if (!name) return exe_base;
    void_module *m = find_by_name(name);
    if (!m) { void_set_last_error(ERROR_MOD_NOT_FOUND_); return 0; }
    if (m->kind == MOD_LIFTED_DLL && !(m->state >= ST_INITIALIZING && m->state <= ST_DETACHING)) {
        void_set_last_error(ERROR_MOD_NOT_FOUND_);
        return 0;
    }
    return m->base;
}

uint32_t void_module_proc(uint32_t handle, uint32_t name_or_ordinal)
{
    void_module *m = handle ? find_by_handle(handle) : find_by_handle(exe_base);
    if (!m) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    uint32_t address = 0;
    if (m->kind == MOD_PSEUDO) {
        if (name_or_ordinal >= 0x10000u) {
            const char *name = (const char *)GPTR(name_or_ordinal);
            address = thunk_for(m->name, name, 0, 0);
            VLOG("[void] GetProcAddress(%s, %s) = %08X", m->name, name, address);
        } else {
            address = thunk_for(m->name, NULL, name_or_ordinal, 0);
        }
    } else {
        if (m->kind == MOD_LIFTED_DLL && !(m->state >= ST_INITIALIZING && m->state <= ST_DETACHING)) {
            void_set_last_error(ERROR_INVALID_HANDLE_);
            return 0;
        }
        if (name_or_ordinal >= 0x10000u) {
            const char *name = (const char *)GPTR(name_or_ordinal);
            if (!strcmp(name, "D3DCompile")) VLOG("[d3dx] D3DCompile lookup module=%s base=%08X", m->name, m->base);
            if (!strcasecmp(m->name, "D3DCompiler_43.dll") && !strcmp(name, "D3DCompile"))
                address = thunk_for(m->name, name, 0, 0);
            else if (d3dx43_texture_name(m->name, name)) address = thunk_for(m->name, name, 0, 0);
            else address = export_lookup(m->base, name_or_ordinal);
        } else if (!strcasecmp(m->name, "D3DCompiler_43.dll") && name_or_ordinal == 3) {
            address = thunk_for(m->name, "D3DCompile", 0, 0);
        } else address = export_lookup(m->base, name_or_ordinal);
    }
    if (!address) void_set_last_error(ERROR_PROC_NOT_FOUND_);
    return address;
}

int void_module_free(uint32_t handle)
{
    void_module *m = find_by_handle(handle);
    if (!m) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (m->kind != MOD_LIFTED_DLL) return 1;
    return module_release(m, 0, 1);
}

const char *void_module_path(uint32_t handle)
{
    void_module *m = handle ? find_by_handle(handle) : find_by_handle(exe_base);
    if (!m) return NULL;
    if (m->kind == MOD_LIFTED_DLL && !(m->state >= ST_INITIALIZING && m->state <= ST_DETACHING)) return NULL;
    return m->win_path;
}

void void_modules_detach_all(uint32_t reserved)
{
    /* GameModule's cleanup may still call Engine: detach in load order. */
    for (int i = 0; i < module_count; ++i) (void)module_release(&modules[i], reserved, 0);
}

WINAPI_EXPORT("D3DCompiler_43.dll", D3DCompile, 11)
{
    uint32_t module = void_module_load("D3DCompiler_43.dll");
    uint32_t args[11];
    for (unsigned i = 0; i < 11; ++i) args[i] = ARG(i);
    char *profile = void_astr_utf8(ARG(6));
    void_log("[d3dx] D3DCompile wrapper target=%s flags=%08X", profile ? profile : "(null)", args[7]);
    int legacy = profile && !strncmp(profile, "ps_1_", 5);
    if (legacy) args[7] |= 0x1000u;
    free(profile);
    uint32_t name = void_gstrdup("D3DCompile");
    uint32_t proc = module && name ? export_lookup(module, name) : 0;
    void_gfree(name);
    if (!proc) return E_FAIL_;
    uint32_t result = void_call_guest(proc, 11, args, 1);
    if (legacy) void_log("[d3dx] D3DCompile ps_1_x compatibility result=%08X", result);
    return result;
}

/* ------------------------------------------------------- kernel32 exports */
#define K32 "kernel32.dll"

WINAPI_EXPORT(K32, LoadLibraryA, 1)
{
    char *name = void_astr_utf8(ARG(0));
    uint32_t h = name ? void_module_load(name) : 0;
    free(name);
    return h;
}

WINAPI_EXPORT(K32, LoadLibraryW, 1)
{
    char *name = void_wstr_utf8(ARG(0));
    uint32_t h = name ? void_module_load(name) : 0;
    free(name);
    return h;
}

WINAPI_EXPORT(K32, LoadLibraryExA, 3)
{
    char *name = void_astr_utf8(ARG(0));
    uint32_t h = name ? void_module_load(name) : 0;
    free(name);
    return h;
}

WINAPI_EXPORT(K32, LoadLibraryExW, 3)
{
    char *name = void_wstr_utf8(ARG(0));
    uint32_t h = name ? void_module_load(name) : 0;
    free(name);
    return h;
}

WINAPI_EXPORT(K32, FreeLibrary, 1) { return (uint32_t)void_module_free(ARG(0)); }

WINAPI_EXPORT(K32, GetModuleHandleA, 1)
{
    char *name = void_astr_utf8(ARG(0));
    uint32_t h = void_module_handle(name);
    free(name);
    return h;
}

WINAPI_EXPORT(K32, GetModuleHandleW, 1)
{
    char *name = void_wstr_utf8(ARG(0));
    uint32_t h = void_module_handle(name);
    free(name);
    return h;
}

WINAPI_EXPORT(K32, GetModuleHandleExW, 3)
{
    void_module *module = NULL;
    if (ARG(0) & 4u) {
        uint32_t address = ARG(1);
        for (int i = 0; i < module_count; ++i) {
            void_module *candidate = &modules[i];
            if (candidate->kind != MOD_PSEUDO && address >= candidate->base &&
                address - candidate->base < candidate->size) { module = candidate; break; }
        }
    } else {
        char *name = void_wstr_utf8(ARG(1));
        if (name) module = find_by_name(name);
        free(name);
    }
    if (!module) { void_set_last_error(ERROR_MOD_NOT_FOUND_); return 0; }
    uint32_t handle = module->base;
    if (!(ARG(0) & 2u) && module->kind == MOD_LIFTED_DLL) handle = module_acquire(module);
    if (!handle) { void_set_last_error(ERROR_DLL_INIT_FAILED_); return 0; }
    MEM32(ARG(2)) = handle;
    return 1;
}

WINAPI_EXPORT(K32, GetProcAddress, 2) { return void_module_proc(ARG(0), ARG(1)); }

static uint32_t module_file_name(uint32_t handle, uint32_t buffer, uint32_t capacity, int wide)
{
    const char *path = void_module_path(handle);
    if (!path) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (!capacity) { void_set_last_error(ERROR_INSUFFICIENT_BUFFER_); return 0; }
    size_t length = strlen(path);   /* ASCII paths: units == bytes */
    size_t copy = length < capacity ? length : capacity - 1;
    for (size_t i = 0; i < copy; ++i) {
        if (wide) MEM16(buffer + 2 * (uint32_t)i) = (uint8_t)path[i];
        else MEM8(buffer + (uint32_t)i) = (uint8_t)path[i];
    }
    if (wide) MEM16(buffer + 2 * (uint32_t)copy) = 0; else MEM8(buffer + (uint32_t)copy) = 0;
    if (length >= capacity) { void_set_last_error(ERROR_INSUFFICIENT_BUFFER_); return capacity; }
    return (uint32_t)length;
}

WINAPI_EXPORT(K32, GetModuleFileNameA, 3) { return module_file_name(ARG(0), ARG(1), ARG(2), 0); }
WINAPI_EXPORT(K32, GetModuleFileNameW, 3) { return module_file_name(ARG(0), ARG(1), ARG(2), 1); }
WINAPI_EXPORT(K32, DisableThreadLibraryCalls, 1) { return 1; }
