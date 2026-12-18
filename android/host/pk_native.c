/* Native bodies for hot lifted library code of Engine.dll (wiki note 19):
 *
 *   MSVC runtime math: __ftol2, floor, ceil, _CIfmod, _CIsqrt, _CIacos,
 *   _CIasin, _CIpow (x87 arguments and results on the runtime's x87 window);
 *   Lua 5.0.2 table lookups: luaH_get, luaH_getstr, luaH_getnum, luaH_getany
 *   (Engine.dll statically links Lua 5.0.2 with lua_Number = double), written
 *   from the 5.0.2 sources over the guest's own data layout, so every other
 *   lifted function keeps working on the same tables;
 *   Havok's broadphase ray query, the hottest lifted function (below).
 *   Convex-hull index cache (pk_convex_cook): memoizes sub_1023FD80's qh_pointid
 *   buffer. Misses still go through pk_hull_build so 24-bit x87 rounding stays.
 *   This cache is not one of the groups below: "off" and "check" leave it alone.
 *   "-hull" disables it and "hullcheck" compares it. "hullcheck" must not arm
 *   the other comparators (the word contains "check").
 *
 * tools/lift_painkiller.py wraps each original function: the wrapper calls the
 * hook first, and the lifted body runs when the hook declines. Switch with
 * debug.pk.native: "off" (every hook declines), "-math", "-lua", "-havok" or
 * "-mp3" (one group off; the MP3 decoder is android/host/pk_mp3.c), "check" (both bodies run, the lifted answer is kept and compared with
 * the native one; mismatches are logged). */
#include "host.h"
#include "pk_hull_cache.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>

enum { GROUP_MATH = 1, GROUP_LUA = 2, GROUP_HAVOK = 4, GROUP_MP3 = 8, GROUP_GC = 16 };
static int groups = -1, checking;

static int enabled_slow(int group);
/* Every native body asks first: the fast path inlines into the wrappers. */
static inline __attribute__((always_inline)) int enabled(int group)
{
    if (__builtin_expect(groups >= 0, 1)) return (groups & group) != 0;
    return enabled_slow(group);
}

static __attribute__((noinline, cold)) int enabled_slow(int group)
{
    if (groups < 0) {
        char v[92] = "";
        __system_property_get("debug.pk.native", v);
        groups = GROUP_MATH | GROUP_LUA | GROUP_HAVOK | GROUP_MP3 | GROUP_GC;
        if (!strcmp(v, "off")) groups = 0;
        if (strstr(v, "-math")) groups &= ~GROUP_MATH;
        if (strstr(v, "-lua")) groups &= ~GROUP_LUA;
        if (strstr(v, "-havok")) groups &= ~GROUP_HAVOK;
        if (strstr(v, "-mp3")) groups &= ~GROUP_MP3;
        if (strstr(v, "-gc")) groups &= ~GROUP_GC;
        /* "hullcheck" and "gccheck" contain "check" but are their own switches. */
        checking = strstr(v, "check") != NULL && !strstr(v, "gccheck") && !strstr(v, "hullcheck");
        void_log("[native] math %s, Lua tables %s, Lua collector %s, Havok broadphase ray %s, MP3 decoder %s%s",
            groups & GROUP_MATH ? "native" : "lifted", groups & GROUP_LUA ? "native" : "lifted",
            groups & GROUP_GC ? "native" : "lifted",
            groups & GROUP_HAVOK ? "native" : "lifted", groups & GROUP_MP3 ? "native (minimp3)" : "lifted",
            checking ? " (checked against the lifted bodies)" : "");
    }
    return (groups & group) != 0;
}

/* For the other native files (pk_mp3.c). */
int pk_native_enabled(int group) { return enabled(group); }
int pk_native_checking(void) { enabled(0); return checking; }

/* ---------------------------------------------------------------- math */
static double arg_double(uint32_t at) { double d; memcpy(&d, GPTR(at), 8); return d; }

/* __ftol2: ST0 -> EDX:EAX truncated toward zero, popped. An exact int64 the
 * slot shadows (fild qword) is returned as is, as the lifted fistp does;
 * out of range and NaN give the x87 integer indefinite. */
static void ftol2_body(void)
{
    int64_t shadow = g_st_i64[0];
    double v = fp_window_pop();
    int64_t r;
    if (v == (double)shadow) r = shadow;
    else if (!(v > -9223372036854775808.0 && v < 9223372036854775808.0)) r = INT64_MIN;
    else r = (int64_t)v;
    g_eax = (uint32_t)r;
    g_edx = (uint32_t)((uint64_t)r >> 32);
}

/* floor/ceil(double), cdecl: the argument on the stack, the result in ST0. */
static void floor_body(void) { fp_window_push(floor(arg_double(g_esp + 4))); }
static void ceil_body(void) { fp_window_push(ceil(arg_double(g_esp + 4))); }

/* _CI* helpers: ST1 op ST0 (the operand pushed last is the second one), the
 * result replaces both in ST0. */
static void set_st0(double v) { g_st[0] = v; g_st_i64[0] = 0; }
static void fmod_body(void) { double y = fp_window_pop(); set_st0(fmod(g_st[0], y)); }
static void pow_body(void) { double y = fp_window_pop(); set_st0(pow(g_st[0], y)); }
static void sqrt_body(void) { set_st0(sqrt(g_st[0])); }
/* MSVC's x87 acos/asin: below 1 in magnitude, fpatan of sqrt((1+x)(1-x))
 * against x (libm's own polynomials differ in the last bit); at and above 1
 * the exact ends (0, pi, +-pi/2) or NaN, which libm gives too. */
static double msvc_root(double x) { return sqrt((1.0 + x) * (1.0 - x)); }
static double msvc_acos(double x) { return fabs(x) < 1.0 ? atan2(msvc_root(x), x) : acos(x); }
static void acos_body(void) { set_st0(msvc_acos(g_st[0])); }
static void asin_body(void) { double x = g_st[0]; set_st0(fabs(x) < 1.0 ? atan2(x, msvc_root(x)) : asin(x)); }

/* Check mode: the native body runs on a snapshot of the x87 window, the
 * snapshot is put back, the lifted body runs and its result stays. */
typedef struct {
    int sp, top; double st[8]; int64_t si[8]; uint32_t esp, eax, edx;
    uint16_t cw, sw, tw; unsigned top_bias; int comparison;
    uint64_t round_mask, store_mask;
} x87_snap;

static void take(x87_snap *s)
{
    s->sp = g_fp_sp; s->top = g_fp_top;
    memcpy(s->st, g_st, sizeof s->st); memcpy(s->si, g_st_i64, sizeof s->si);
    s->esp = g_esp; s->eax = g_eax; s->edx = g_edx;
    s->cw = g_fpu_cw; s->sw = g_fpu_sw; s->tw = g_fpu_tw;
    s->top_bias = g_fpu_top_bias; s->comparison = void_fpu_cmp;
    s->round_mask = g_fp_round_mask; s->store_mask = g_fp_store_mask;
}

static void put(const x87_snap *s)
{
    g_fp_sp = s->sp; g_fp_top = s->top;
    memcpy(g_st, s->st, sizeof s->st); memcpy(g_st_i64, s->si, sizeof s->si);
    g_esp = s->esp; g_eax = s->eax; g_edx = s->edx;
    g_fpu_cw = s->cw; g_fpu_sw = s->sw; g_fpu_tw = s->tw;
    g_fpu_top_bias = s->top_bias; void_fpu_cmp = s->comparison;
    g_fp_round_mask = s->round_mask; g_fp_store_mask = s->store_mask;
}

static int same_double(double a, double b) { return (a != a && b != b) || !memcmp(&a, &b, 8); }

static uint64_t math_checked, math_mismatched;

typedef struct { const char *name; uint64_t calls, bad; } hook_stat;
static hook_stat st_ftol2 = {"__ftol2"}, st_floor = {"floor"}, st_ceil = {"ceil"}, st_fmod = {"_CIfmod"},
    st_pow = {"_CIpow"}, st_sqrt = {"_CIsqrt"}, st_acos = {"_CIacos"}, st_asin = {"_CIasin"};
static hook_stat *const all_stats[] = { &st_ftol2, &st_floor, &st_ceil, &st_fmod, &st_pow, &st_sqrt, &st_acos, &st_asin };

static int run_math(void (*body)(void), void (*lifted)(void), hook_stat *stat, int integer)
{
    const char *what = stat->name;
    if (!enabled(GROUP_MATH)) return 0;
    if (!checking) {
        body();
        g_esp += 4;                                  /* the return address */
        return 1;
    }
    x87_snap before, native;
    take(&before);
    body();
    g_esp += 4;
    take(&native);
    put(&before);
    lifted();
    ++math_checked;
    ++stat->calls;
    int ok = g_fp_top == native.top && g_esp == native.esp &&
        (integer ? g_eax == native.eax && g_edx == native.edx : same_double(g_st[0], native.st[0]));
    if (!ok) ++stat->bad;
    if (!ok && math_mismatched++ < 32)
        void_log("[native] %s(%.17g, %.17g): lifted %.17g %08X:%08X top %d, native %.17g %08X:%08X top %d", what,
            before.st[0], before.st[1], g_st[0], g_edx, g_eax, g_fp_top, native.st[0], native.edx, native.eax, native.top);
    if ((math_checked & ((1u << 20) - 1)) == 0)
    {
        char line[512];
        int n = snprintf(line, sizeof line, "[native] math calls checked: %llu, mismatches %llu;",
            (unsigned long long)math_checked, (unsigned long long)math_mismatched);
        for (size_t i = 0; i < sizeof all_stats / sizeof all_stats[0] && n < (int)sizeof line; ++i)
            n += snprintf(line + n, sizeof line - n, " %s %llu/%llu", all_stats[i]->name,
                (unsigned long long)all_stats[i]->bad, (unsigned long long)all_stats[i]->calls);
        void_log("%s", line);
    }
    return 1;
}

void sub_10286884_lifted(void);
void sub_10286760_lifted(void);
void sub_10287620_lifted(void);
void sub_102872BA_lifted(void);
void sub_10287F70_lifted(void);
void sub_102873C0_lifted(void);
void sub_10287550_lifted(void);
void sub_1028ADA0_lifted(void);

int pk_ftol2(void) { return run_math(ftol2_body, sub_10286884_lifted, &st_ftol2, 1); }
int pk_floor(void) { return run_math(floor_body, sub_10286760_lifted, &st_floor, 0); }
int pk_ceil(void) { return run_math(ceil_body, sub_10287620_lifted, &st_ceil, 0); }
int pk_cifmod(void) { return run_math(fmod_body, sub_102872BA_lifted, &st_fmod, 0); }
int pk_cipow(void) { return run_math(pow_body, sub_10287F70_lifted, &st_pow, 0); }
int pk_cisqrt(void) { return run_math(sqrt_body, sub_102873C0_lifted, &st_sqrt, 0); }
int pk_ciacos(void) { return run_math(acos_body, sub_10287550_lifted, &st_acos, 0); }
int pk_ciasin(void) { return run_math(asin_body, sub_1028ADA0_lifted, &st_asin, 0); }

/* Plain guest loads for the hooks below. MEM32 is a volatile access in host
 * code, so every field would be read again on every step of a hash chain; the
 * hooks run while this thread holds the machine, so nothing changes guest
 * memory under them, and the compiler may keep and combine these loads. */
static inline uint32_t L32(uint32_t va) { uint32_t v; memcpy(&v, GPTR(va), 4); return v; }
static inline uint16_t L16(uint32_t va) { uint16_t v; memcpy(&v, GPTR(va), 2); return v; }
static inline uint8_t L8(uint32_t va) { return *(const uint8_t *)GPTR(va); }

/* ------------------------------------------------------- Lua 5.0.2 tables
 * Guest layout (MSVC, 32-bit): TObject { int tt; pad; Value value } 16 bytes,
 * value at +8 (double, or a 4-byte pointer/boolean). Table: lsizenode u8 +7,
 * array +12, node +16, sizearray +28. Node { TObject i_key, i_val; Node *next }
 * 40 bytes (next at +32). TString hash at +8. luaO_nilobject 0x102C7198. */
#define LUA_NILOBJECT 0x102C7198u
enum { TNIL = 0, TBOOLEAN = 1, TLIGHTUD = 2, TNUMBER = 3, TSTRING = 4 };

static inline uint32_t tt_of(uint32_t o) { return L32(o); }
static inline uint32_t ptr_of(uint32_t o) { return L32(o + 8); }
static inline double num_of(uint32_t o) { double d; memcpy(&d, GPTR(o + 8), 8); return d; }
static inline uint32_t sizenode_mask(uint32_t t) { return (1u << L8(t + 7)) - 1u; }
static inline uint32_t gnode(uint32_t t, uint32_t i) { return L32(t + 16) + 40u * i; }

static uint32_t node_hashmod(uint32_t t, uint32_t n) { return gnode(t, n % (sizenode_mask(t) | 1u)); }

static uint32_t hashnum(uint32_t t, double n)
{
    uint32_t a[2];
    n += 1;                                      /* normalize -0 to 0 */
    memcpy(a, &n, 8);
    return node_hashmod(t, a[0] + a[1]);
}

static uint32_t getstr(uint32_t t, uint32_t ts)
{
    uint32_t n = gnode(t, L32(ts + 8) & sizenode_mask(t));
    do {
        if (tt_of(n) == TSTRING && ptr_of(n) == ts) return n + 16;
        n = L32(n + 32);
    } while (n);
    return LUA_NILOBJECT;
}

static uint32_t getnum(uint32_t t, int32_t key)
{
    if (key >= 1 && (uint32_t)key <= L32(t + 28)) return L32(t + 12) + 16u * (uint32_t)(key - 1);
    double nk = (double)key;
    uint32_t n = hashnum(t, nk);
    do {
        if (tt_of(n) == TNUMBER && num_of(n) == nk) return n + 16;
        n = L32(n + 32);
    } while (n);
    return LUA_NILOBJECT;
}

static uint32_t mainposition(uint32_t t, uint32_t key)
{
    switch (tt_of(key)) {
    case TNUMBER: return hashnum(t, num_of(key));
    case TSTRING: return gnode(t, L32(ptr_of(key) + 8) & sizenode_mask(t));
    case TBOOLEAN: return gnode(t, ptr_of(key) & sizenode_mask(t));
    default: return node_hashmod(t, ptr_of(key));    /* light userdata and collectable objects */
    }
}

static int rawequal(uint32_t a, uint32_t b)
{
    if (tt_of(a) != tt_of(b)) return 0;
    switch (tt_of(a)) {
    case TNIL: return 1;
    case TNUMBER: return num_of(a) == num_of(b);
    default: return ptr_of(a) == ptr_of(b);          /* boolean, pointers, collectable objects */
    }
}

static uint32_t getany(uint32_t t, uint32_t key)
{
    if (tt_of(key) == TNIL) return LUA_NILOBJECT;
    uint32_t n = mainposition(t, key);
    do {
        if (rawequal(n, key)) return n + 16;
        n = L32(n + 32);
    } while (n);
    return LUA_NILOBJECT;
}

static uint32_t get(uint32_t t, uint32_t key)
{
    switch (tt_of(key)) {
    case TSTRING: return getstr(t, ptr_of(key));
    case TNUMBER: {
        double d = num_of(key);
        /* lua_number2int through MSVC's __ftol2: truncation, the low 32 bits */
        int64_t wide = (d > -9223372036854775808.0 && d < 9223372036854775808.0) ? (int64_t)d : INT64_MIN;
        int32_t k = (int32_t)(uint32_t)wide;
        if ((double)k == d) return getnum(t, k);
        return getany(t, key);
    }
    default: return getany(t, key);
    }
}

/* Check mode: the lifted body answers, the native one is compared with it. */
static uint64_t checked, mismatched;

static int finish(uint32_t native, void (*lifted)(void), const char *what, uint32_t a, uint32_t b)
{
    if (!checking) {
        g_eax = native;
        g_esp += 4;
        return 1;
    }
    lifted();                                    /* runs in this frame and returns (pops the return address) */
    ++checked;
    if (g_eax != native && mismatched++ < 32)
        void_log("[native] %s(%08X, %08X): lifted %08X, native %08X", what, a, b, g_eax, native);
    if ((checked & ((1u << 20) - 1)) == 0)
        void_log("[native] Lua lookups checked: %llu, mismatches %llu", (unsigned long long)checked, (unsigned long long)mismatched);
    return 1;
}

void sub_1015A150_lifted(void);
void sub_1015A110_lifted(void);
void sub_1015A080_lifted(void);
void sub_1015A030_lifted(void);

int pk_luaH_get(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t t = L32(g_esp + 4), key = L32(g_esp + 8);
    return finish(get(t, key), sub_1015A150_lifted, "luaH_get", t, key);
}

int pk_luaH_getstr(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t t = L32(g_esp + 4), ts = L32(g_esp + 8);
    return finish(getstr(t, ts), sub_1015A110_lifted, "luaH_getstr", t, ts);
}

int pk_luaH_getnum(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t t = L32(g_esp + 4), key = L32(g_esp + 8);
    return finish(getnum(t, (int32_t)key), sub_1015A080_lifted, "luaH_getnum", t, key);
}

/* luaH_getany: the compiler passed the key in EDI and the table on the stack. */
int pk_luaH_getany(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t t = L32(g_esp + 4), key = g_edi;
    return finish(getany(t, key), sub_1015A030_lifted, "luaH_getany", t, key);
}

/* ------------------------------------------------ Havok broadphase ray
 * sub_1021DBB0, thiscall(this, from[4], to[4], collector), ret 0Ch: the 3-axis
 * sweep-and-prune ray query. Endpoint arrays per axis (this+4Ch+12i: base,
 * +50h+12i: count) hold { u16 value, u16 object }; a byte per object counts the
 * axes whose interval contains the point (1|2|4), 7 = inside on all three. The
 * start point's overlaps are collected, then the ray walks the endpoints in the
 * order it crosses them and offers every object that reaches 7 to the
 * collector (vtable slot 0, thiscall(id), fraction in ST0). Written from the
 * x86: every float store of the original is a float rounding here, and the x87
 * intermediates are doubles, as in the lifted body. The byte array comes from
 * Havok's stack allocator (0x14FEBEDC) as in the original. */
#define HK_THREAD_MEMORY 0x14FEBEDCu

static inline float gf(uint32_t va) { float f; memcpy(&f, GPTR(va), 4); return f; }
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

typedef double (*ray_offer_fn)(uint32_t collector, uint32_t id);

static double offer_guest(uint32_t collector, uint32_t id)
{
    uint32_t arg = id;
    void_call_guest_this(L32(L32(collector)), collector, 1, &arg);
    return fp_window_pop();
}

static uint32_t ray_body(uint32_t self, uint32_t from, uint32_t to, uint32_t collector, ray_offer_fn offer,
    uint8_t *replay_bits)
{
    static const uint8_t axis_bit[3] = { 1, 2, 4 };
    uint32_t count = L32(self + 0x44), size = count + 4, aligned = (size + 15) & ~15u, data = 0;
    uint8_t *bits = replay_bits;
    if (!bits) {
        uint32_t mem = L32(HK_THREAD_MEMORY);
        if ((int32_t)aligned <= (int32_t)L32(mem + 12)) {
            data = L32(mem + 8);
            MEM32(mem + 8) = data + aligned;
            MEM32(mem + 12) -= aligned;
        } else {
            uint32_t arg = aligned;
            data = void_call_guest_this(L32(L32(mem) + 0x24), mem, 1, &arg);
        }
        bits = (uint8_t *)GPTR(data);
    }
    int32_t words = (int32_t)count >> 2;
    if (words >= 0) memset(bits, 0, 4u * (uint32_t)(words + 1));

    /* The start point in 16-bit broadphase units (the w lane is computed and unused). */
    float f0 = gf(from), f1 = gf(from + 4), f2 = gf(from + 8);
    double a0 = (double)f0 + gf(self + 0x10), a1 = (double)f1 + gf(self + 0x14);
    float q2 = (float)((double)f2 + gf(self + 0x18));
    float q0 = (float)(a0 * gf(self + 0x30)), q1 = (float)(a1 * gf(self + 0x34));
    q2 = (float)((double)q2 * gf(self + 0x38));
    if (!(q0 < 65535.0f)) q0 = 65535.0f;
    if (!(q1 < 65535.0f)) q1 = 65535.0f;
    if (!(q2 < 65535.0f)) q2 = 65535.0f;
    if (!(q0 > 0.0f)) q0 = 0.0f;
    if (!(q1 > 0.0f)) q1 = 0.0f;
    if (!(q2 > 0.0f)) q2 = 0.0f;
    uint32_t key[3] = {
        (fbits((float)((double)q0 + 65536.0)) >> 7) & 0xFFFEu,
        (fbits((float)((double)q1 + 65536.0)) >> 7) & 0xFFFEu,
        (fbits((float)((double)q2 + 65536.0)) >> 7) & 0xFFFEu,
    };
    uint32_t cur[3];
    for (int i = 0; i < 3; ++i) {
        uint32_t c = L32(self + 0x4C + 12 * i);
        while (L16(c + 4) <= key[i]) {
            c += 4;
            bits[L16(c + 2)] ^= axis_bit[i];
        }
        cur[i] = c;
    }

    float fraction = 1.0f;
    uint32_t objects = L32(self + 0x40);
    words = (int32_t)L32(self + 0x44) >> 2;
    for (int32_t w = 0; w <= words; ++w) {
        uint32_t dword;
        memcpy(&dword, bits + 4 * w, 4);
        if (!dword) continue;
        for (int k = 0; k < 4; ++k) {
            if (bits[4 * w + k] != 7) continue;
            double r = offer(collector, L32(objects + 16u * (uint32_t)(4 * w + k) + 12));
            if (!(fraction < r)) fraction = (float)r;
        }
    }

    /* The direction, normalised with the float reciprocal except on x. */
    double dx = (double)gf(to) - gf(from);
    float dy = (float)((double)gf(to + 4) - gf(from + 4));
    float dz = (float)((double)gf(to + 8) - gf(from + 8));
    float length = (float)sqrt((dx * dx + (double)dz * dz) + (double)dy * dy);
    double inv = 1.0 / length;
    float invf = (float)inv;
    double x = dx * inv;
    dy = (float)((double)dy * invf);
    dz = (float)((double)dz * invf);
    float inv_dir[3] = {
        x == 0.0 ? 32768.0f : (float)(1.0 / x),
        dy == 0.0f ? 32768.0f : (float)(1.0 / dy),
        dz == 0.0f ? 32768.0f : (float)(1.0 / dz),
    };
    int negative[3] = { x < 0.0, dy < 0.0f, dz < 0.0f };
    float inv_scale[3] = {
        (float)(1.0 / gf(self + 0x30)), (float)(1.0 / gf(self + 0x34)), (float)(1.0 / gf(self + 0x38)),
    };
    int step[3];
    for (int i = 0; i < 3; ++i) {
        if (!negative[i]) cur[i] += 4;
        step[i] = negative[i] ? -4 : 4;
    }
    uint32_t w0 = L16(cur[0]);
    double p0 = (double)w0 * inv_scale[0] - gf(self + 0x10);
    double p1 = (double)L16(cur[1]) * inv_scale[1] - gf(self + 0x14);
    float p2 = (float)((double)L16(cur[2]) * inv_scale[2] - gf(self + 0x18));
    float t[3] = {
        (float)((p0 - gf(from)) * inv_dir[0]),
        (float)((p1 - gf(from + 4)) * inv_dir[1]),
        (float)(((double)p2 - gf(from + 8)) * inv_dir[2]),
    };
    uint16_t last = (uint16_t)(w0 + 1);
    int32_t limit = -1;
    int axis = 0;
    for (;;) {
        if (L16(cur[axis]) != last) {
            if (t[0] < t[1]) axis = t[0] < t[2] ? 0 : 2;
            else axis = t[1] < t[2] ? 1 : 2;
            last = L16(cur[axis]);
            limit = (int32_t)L32(self + 0x50 + 12 * axis);
        }
        uint32_t object = L16(cur[axis] + 2);
        bits[object] ^= axis_bit[axis];
        if (bits[object] == 7) {
            double r = offer(collector, L32(L32(self + 0x40) + 16u * object + 12));
            if (!(fraction < r)) fraction = (float)r;
        }
        double reach = (double)length * fraction;
        uint32_t next = cur[axis] + (uint32_t)step[axis];
        cur[axis] = next;
        int32_t index = (int32_t)(next - L32(self + 0x4C + 12 * axis)) >> 2;
        if (!(reach > t[axis]) || index < 0 || index >= limit) break;
        double p = (double)L16(next) * inv_scale[axis] - gf(self + 0x10 + 4 * axis);
        t[axis] = (float)((p - gf(from + 4 * axis)) * inv_dir[axis]);
    }

    if (replay_bits) return 0;
    uint32_t mem = L32(HK_THREAD_MEMORY), result = aligned;
    if (aligned) {
        uint32_t top = L32(mem + 0x14);
        if (data == top || top == 0) {
            uint32_t args[2] = { data, aligned };
            result = void_call_guest_this(L32(L32(mem) + 0x28), mem, 2, args);
        } else {
            MEM32(mem + 8) -= aligned;
            MEM32(mem + 12) += aligned;
        }
    }
    return result;
}

/* Check mode: the lifted body runs with the collector's vtable swapped for a
 * copy whose slot 0 is a recorder (a dispatch entry that calls the real slot
 * and keeps id and fraction); then the native body runs over the same input
 * with the collector answered from that record, so nothing is offered twice. */
enum { RAY_RECORD = 8192 };
static struct { uint32_t id; double r; } ray_rec[RAY_RECORD];
static int ray_rec_n, ray_replay_pos, ray_replay_bad, ray_depth;
static uint32_t ray_slot0, ray_fake_va, ray_fake_vt;
static uint64_t ray_checked, ray_mismatched, ray_offers;

static void ray_recorder(void)
{
    uint32_t collector = g_ecx, id = L32(g_esp + 4);
    void_call_guest_this(ray_slot0, collector, 1, &id);
    if (ray_rec_n < RAY_RECORD) {
        ray_rec[ray_rec_n].id = id;
        ray_rec[ray_rec_n].r = g_st[0];
    }
    ++ray_rec_n;
    g_esp += 8;                                      /* return address and the argument (thiscall) */
}

static double offer_replay(uint32_t collector, uint32_t id)
{
    (void)collector;
    int i = ray_replay_pos++;
    if (i >= ray_rec_n || i >= RAY_RECORD || ray_rec[i].id != id) {
        ray_replay_bad = 1;
        return 1.0;
    }
    return ray_rec[i].r;
}

void sub_1021DBB0_lifted(void);

int pk_hk_ray(void)
{
    if (!enabled(GROUP_HAVOK)) return 0;
    uint32_t self = g_ecx, from = L32(g_esp + 4), to = L32(g_esp + 8), collector = L32(g_esp + 12);
    if (!checking) {
        g_eax = ray_body(self, from, to, collector, offer_guest, NULL);
        g_esp += 16;                                 /* return address and three arguments (ret 0Ch) */
        return 1;
    }
    if (ray_depth) return 0;                         /* a ray from inside a collector: lifted, unchecked */
    if (!ray_fake_va) {
        ray_fake_va = void_galloc(16);
        ray_fake_vt = void_galloc(65 * 4) + 4;
        void_dispatch_add(ray_fake_va, ray_recorder);
    }
    uint32_t vt = L32(collector);
    memcpy(GPTR(ray_fake_vt - 4), GPTR(vt - 4), 65 * 4);
    MEM32(ray_fake_vt) = ray_fake_va;
    ray_slot0 = L32(vt);
    ray_rec_n = 0;
    ++ray_depth;
    MEM32(collector) = ray_fake_vt;
    sub_1021DBB0_lifted();
    MEM32(collector) = vt;
    --ray_depth;

    static uint8_t *scratch;
    static uint32_t scratch_size;
    uint32_t need = (L32(self + 0x44) + 4 + 15) & ~15u;
    if (need > scratch_size) {
        free(scratch);
        scratch = malloc(need);
        scratch_size = scratch ? need : 0;
        if (!scratch) return 1;
    }
    ray_replay_pos = 0;
    ray_replay_bad = 0;
    ray_body(self, from, to, collector, offer_replay, scratch);
    ++ray_checked;
    ray_offers += (uint64_t)ray_rec_n;
    if ((ray_replay_bad || ray_replay_pos != ray_rec_n) && ray_mismatched++ < 32)
        void_log("[native] Havok ray %08X: lifted offered %d, native %d%s", self, ray_rec_n, ray_replay_pos,
            ray_replay_bad ? " (another object or order)" : "");
    if ((ray_checked & 4095) == 0)
        void_log("[native] Havok rays checked: %llu (%llu offers), mismatches %llu", (unsigned long long)ray_checked,
            (unsigned long long)ray_offers, (unsigned long long)ray_mismatched);
    return 1;
}

/* ------------------------------------------- Lua 5.0.2: more fast paths
 * Each answers the common case natively and leaves the rest (a new key, a new
 * string, a non-number argument and its error) to the lifted body, which then
 * runs from the start as if nothing had happened: the native part changes no
 * state before it is sure it can finish. */
void sub_1015A1D0_lifted(void);
void sub_10157D90_lifted(void);
void sub_10149E90_lifted(void);

static uint64_t fast_checked, fast_mismatched, fast_taken, fast_declined;

static int fast_check(uint32_t native, const char *what, uint32_t a, uint32_t b)
{
    ++fast_checked;
    if (g_eax != native && fast_mismatched++ < 32)
        void_log("[native] %s(%08X, %08X): lifted %08X, native %08X", what, a, b, g_eax, native);
    if ((fast_checked & ((1u << 20) - 1)) == 0)
        void_log("[native] Lua fast paths checked: %llu, mismatches %llu", (unsigned long long)fast_checked,
            (unsigned long long)fast_mismatched);
    return 1;
}

/* luaH_set(L, t, key): an existing key answers with its value slot (and
 * clears the metamethod cache, t->flags); a new key, nil or NaN is lifted. */
int pk_luaH_set(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t t = L32(g_esp + 8), key = L32(g_esp + 12);
    uint32_t slot = get(t, key);
    if (slot == LUA_NILOBJECT) { ++fast_declined; return 0; }
    ++fast_taken;
    if (checking) {
        sub_1015A1D0_lifted();
        return fast_check(slot, "luaH_set", t, key);
    }
    MEM8(t + 6) = 0;
    g_eax = slot;
    g_esp += 4;
    return 1;
}

/* luaS_newlstr(L, str, len): a string already interned is returned; a new one
 * is created by the lifted body. G(L) = L+16; strt = { hash, nuse, size } at G;
 * TString: next +0, len +12, characters +16. */
int pk_luaS_newlstr(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t L = L32(g_esp + 4), str = L32(g_esp + 8), len = L32(g_esp + 12);
    const uint8_t *s = (const uint8_t *)GPTR(str);
    uint32_t h = len, step = (len >> 5) + 1;
    for (uint32_t l1 = len; l1 >= step; l1 -= step) h ^= (h << 5) + (h >> 2) + s[l1 - 1];
    uint32_t g = L32(L + 16);
    uint32_t found = 0;
    for (uint32_t o = L32(L32(g) + 4u * (h & (L32(g + 8) - 1))); o; o = L32(o)) {
        if (L32(o + 12) == len && !memcmp(s, GPTR(o + 16), len)) { found = o; break; }
    }
    if (!found) { ++fast_declined; return 0; }
    ++fast_taken;
    if (checking) {
        sub_10157D90_lifted();
        return fast_check(found, "luaS_newlstr", str, len);
    }
    g_eax = found;
    g_esp += 4;
    return 1;
}

/* luaL_checknumber(L, narg): an argument that is a number is returned in ST0;
 * anything else (a string to convert, a missing argument, the error) is lifted.
 * L->top +8, L->base +12; LUA_REGISTRYINDEX -10000. */
int pk_luaL_checknumber(void)
{
    if (!enabled(GROUP_LUA)) return 0;
    uint32_t L = L32(g_esp + 4);
    int32_t narg = (int32_t)L32(g_esp + 8);
    uint32_t o;
    if (narg > 0) {
        o = L32(L + 12) + 16u * (uint32_t)(narg - 1);
        if (o >= L32(L + 8)) { ++fast_declined; return 0; }
    } else if (narg < 0 && narg > -10000) {
        o = L32(L + 8) + 16u * (uint32_t)narg;
    } else {
        ++fast_declined;
        return 0;
    }
    if (tt_of(o) != TNUMBER) { ++fast_declined; return 0; }
    double v = num_of(o);
    ++fast_taken;
    if (checking) {
        int top = g_fp_top;
        sub_10149E90_lifted();
        ++fast_checked;
        if ((!same_double(g_st[0], v) || g_fp_top != top + 1) && fast_mismatched++ < 32)
            void_log("[native] luaL_checknumber(%d): lifted %.17g top %d, native %.17g top %d", narg, g_st[0],
                g_fp_top, v, top + 1);
        return 1;
    }
    fp_window_push(v);
    g_esp += 4;
    return 1;
}

/* ------------------------------------------- Havok: geometry kernels
 * Pure functions (no calls) written from the x86: the x87 stack values are
 * doubles, every fstp to a float is a float rounding, and the loads and stores
 * keep the original order (an output may alias an input). Check mode: the
 * output region is saved, the lifted body runs, the region is put back, the
 * native body runs, and both results (bytes and EAX) are compared; the lifted
 * result stays. */
static inline double rf(uint32_t va) { return (double)gf(va); }
static inline void wf(uint32_t va, double v) { float f = (float)v; memcpy(GPTR(va), &f, 4); }
static inline void wfs(uint32_t va, float f) { memcpy(GPTR(va), &f, 4); }
static inline void w32(uint32_t va, uint32_t v) { memcpy(GPTR(va), &v, 4); }
static inline void w16(uint32_t va, uint16_t v) { memcpy(GPTR(va), &v, 2); }

/* sub_10261EA0, thiscall(out, m, t), ret 8: out = m^-1 * t for rigid
 * transforms { 3x3 rotation rows of 4 floats, translation at +30h }. */
static void xform_row(uint32_t out, uint32_t m, uint32_t row)
{
    double x = rf(row), y = rf(row + 4), z = rf(row + 8);
    wf(out, (x * rf(m) + z * rf(m + 8)) + y * rf(m + 4));
    wf(out + 4, (z * rf(m + 0x18) + y * rf(m + 0x14)) + x * rf(m + 0x10));
    wf(out + 8, (z * rf(m + 0x28) + y * rf(m + 0x24)) + x * rf(m + 0x20));
    w32(out + 12, 0);
}

static uint32_t hk_mul_inverse(uint32_t out, uint32_t m, uint32_t t)
{
    for (uint32_t r = 0; r < 4; ++r) xform_row(out + 16 * r, m, t + 16 * r);
    double t0 = rf(m + 0x30), t1 = rf(m + 0x34), t2 = rf(m + 0x38);
    float o0 = (float)((t0 * rf(m) + t2 * rf(m + 8)) + t1 * rf(m + 4));
    float o1 = (float)((t2 * rf(m + 0x18) + t1 * rf(m + 0x14)) + t0 * rf(m + 0x10));
    double o2 = (t2 * rf(m + 0x28) + t1 * rf(m + 0x24)) + t0 * rf(m + 0x20);
    wf(out + 0x30, rf(out + 0x30) - (double)o0);
    wf(out + 0x34, rf(out + 0x34) - (double)o1);
    wf(out + 0x38, rf(out + 0x38) - o2);
    uint32_t w = L32(out + 0x3C);
    w32(out + 0x3C, w);
    return w;
}

/* sub_1020FD90, thiscall(triangle, from, to, hit), ret 0Ch: a ray against the
 * triangle at +10h/+20h/+30h. A crossing closer than hit->fraction (+10h),
 * inside all three edges (with a small negative tolerance), writes the
 * fraction, the normal (pointing against the ray) and returns 1. */
#define HK_EDGE_TOLERANCE 0x102C87C0u   /* -0.0001f */

static int below(double s, float eps) { return s < (double)eps || s != s; }

static uint32_t hk_ray_triangle(uint32_t tri, uint32_t from, uint32_t to, uint32_t hit)
{
    double A = rf(tri + 0x20) - rf(tri + 0x10);
    double B = rf(tri + 0x24) - rf(tri + 0x14);
    double C = rf(tri + 0x28) - rf(tri + 0x18);
    float e0 = (float)(rf(tri + 0x30) - rf(tri + 0x10));
    float e1 = (float)(rf(tri + 0x34) - rf(tri + 0x14));
    double D = rf(tri + 0x38) - rf(tri + 0x18);
    float n0 = (float)(D * B - C * e1);
    float n1 = (float)(C * e0 - D * A);
    float n2 = (float)(e1 * A - B * e0);
    double d = ((double)n0 * rf(tri + 0x10) + (double)n1 * rf(tri + 0x14)) + (double)n2 * rf(tri + 0x18);
    float df = (float)((((double)n0 * rf(from) + (double)n1 * rf(from + 4)) + (double)n2 * rf(from + 8)) - d);
    double dt = (((double)n1 * rf(to + 4) + (double)n0 * rf(to)) + (double)n2 * rf(to + 8)) - d;
    double side = (double)df * dt;
    if (!(side < 0.0 || side != side)) return 0;
    float t = (float)((double)df / ((double)df - dt));
    if (!((double)t < rf(hit + 0x10))) return 0;
    float eps = (float)((((double)n2 * n2 + (double)n1 * n1) + (double)n0 * n0) * rf(HK_EDGE_TOLERANCE));
    double u = 1.0 - (double)t;
    float p0 = (float)(u * rf(from) + (double)t * rf(to));
    float p1 = (float)(u * rf(from + 4) + (double)t * rf(to + 4));
    double P2 = u * rf(from + 8) + (double)t * rf(to + 8);
    float a0 = (float)(rf(tri + 0x10) - p0), a1 = (float)(rf(tri + 0x14) - p1), a2 = (float)(rf(tri + 0x18) - P2);
    float b0 = (float)(rf(tri + 0x20) - p0), b1 = (float)(rf(tri + 0x24) - p1);
    double B2 = rf(tri + 0x28) - P2;
    float b2 = (float)B2;
    double X = B2 * a1 - (double)b1 * a2;
    double Y = (double)a2 * b0 - (double)b2 * a0;
    double Z = (double)b1 * a0 - (double)a1 * b0;
    if (below(((double)n2 * Z + Y * n1) + X * n0, eps)) return 0;
    float c0 = (float)(rf(tri + 0x30) - p0), c1 = (float)(rf(tri + 0x34) - p1), c2 = (float)(rf(tri + 0x38) - P2);
    X = (double)c2 * b1 - (double)c1 * b2;
    Y = (double)b2 * c0 - (double)c2 * b0;
    Z = (double)c1 * b0 - (double)b1 * c0;
    if (below(((double)n2 * Z + Y * n1) + X * n0, eps)) return 0;
    X = (double)c1 * a2 - (double)c2 * a1;
    Y = (double)c2 * a0 - (double)a2 * c0;
    Z = (double)a1 * c0 - (double)c1 * a0;
    if (below(((double)n2 * Z + Y * n1) + X * n0, eps)) return 0;
    wfs(hit + 0x10, t);
    w32(hit + 0x0C, 0);
    if ((double)df > 0.0) {
        wfs(hit + 8, n2);
        wfs(hit, n0);
        wfs(hit + 4, n1);
    } else {
        wfs(hit, -n0);
        wfs(hit + 4, -n1);
        wfs(hit + 8, -n2);
    }
    return 1;
}

/* sub_10210A10, thiscall(mesh, key[2], out), ret 8: builds the triangle shape
 * for key = { triangle index, part index } of a mesh (+24h: parts of 28 bytes
 * { vertices, vertex stride, -, indices, 16-bit flag (0 = u16), index stride };
 * +10h: scale; +20h: radius) into out. A null out (the original writes through
 * it anyway) is left to the lifted body. */
#define HK_TRIANGLE_VTABLE 0x102C8C74u
#define HK_TRIANGLE_DEFAULT 0x103E7014u

static uint32_t hk_mesh_triangle(uint32_t mesh, uint32_t key, uint32_t out)
{
    uint32_t tri = L32(key), part_index = L32(key + 4);
    uint32_t part = L32(mesh + 0x24) + 28u * part_index;
    uint32_t at = L32(part + 0x14) * tri + L32(part + 0x0C);
    uint32_t i0, i1, i2;
    if (L8(part + 0x10)) { i0 = L32(at); i1 = L32(at + 4); i2 = L32(at + 8); }
    else { i0 = L16(at); i1 = L16(at + 2); i2 = L16(at + 4); }
    uint32_t stride = L32(part + 4), base = L32(part);
    uint32_t v0 = i0 * stride + base, v1 = i1 * stride + base, v2 = i2 * stride + base;
    double sx = rf(mesh + 0x10), sy = rf(mesh + 0x14), sz = rf(mesh + 0x18);
    double x0 = rf(v0) * sx, y0 = rf(v0 + 4) * sy;
    float z0 = (float)(rf(v0 + 8) * sz);
    float x1 = (float)(sx * rf(v1)), y1 = (float)(rf(v1 + 4) * sy), z1 = (float)(rf(v1 + 8) * sz);
    float x2 = (float)(sx * rf(v2)), y2 = (float)(rf(v2 + 4) * sy), z2 = (float)(rf(v2 + 8) * sz);
    w16(out + 6, 1);
    memcpy(GPTR(out + 0x0C), GPTR(HK_TRIANGLE_DEFAULT), 4);
    w32(out + 8, 0);
    w32(out, HK_TRIANGLE_VTABLE);
    wfs(out + 0x18, z0);
    wf(out + 0x10, x0);
    w32(out + 0x1C, 0);
    wf(out + 0x14, y0);
    wfs(out + 0x20, x1); wfs(out + 0x24, y1); wfs(out + 0x28, z1);
    w32(out + 0x2C, 0);
    wfs(out + 0x30, x2); wfs(out + 0x34, y2);
    w32(out + 0x3C, 0);
    wfs(out + 0x38, z2);
    w32(out + 0x40, tri);
    w32(out + 0x44, part_index);
    w32(out + 0x0C, L32(mesh + 0x20));
    return out;
}

/* sub_1020F0D0, cdecl(q, a, b, out), retn: the point of segment ab closest to
 * q. EAX 8: before a (out = a), 4: past b (out = a + e), 0: between (out =
 * a + e * t / |e|^2). e = b - a and |e|^2 and t are float stores; the
 * differences q - a stay on the x87 stack. A NaN t or |e|^2 takes the "between"
 * branch, as the x87 compares do. Only the triangle kernel below calls it, so
 * out is its own 16-byte local here. */
#define HK_ZERO 0x103A74ACu  /* .rdata 0.0f the original compares with */
#define HK_ONE 0x102AE5A4u   /* .rdata 1.0f */
static uint32_t hk_segment_closest(uint32_t q, uint32_t a, uint32_t b, float out[4])
{
    double d0 = rf(a) - rf(q), d1 = rf(a + 4) - rf(q + 4), d2 = rf(a + 8) - rf(q + 8);
    float e0 = (float)(rf(b) - rf(a)), e1 = (float)(rf(b + 4) - rf(a + 4));
    float e2 = (float)(rf(b + 8) - rf(a + 8)), e3 = (float)(rf(b + 12) - rf(a + 12));
    float len2 = (float)(((double)e2 * e2 + (double)e1 * e1) + (double)e0 * e0);
    float t = (float)-(((double)e2 * d2 + (double)e1 * d1) + (double)e0 * d0);
    if ((double)t <= rf(HK_ZERO)) {
        memcpy(out, GPTR(a), 16);
        return 8;
    }
    if ((double)t >= (double)len2) {
        out[0] = (float)((double)e0 + rf(a));
        out[1] = (float)((double)e1 + rf(a + 4));
        out[2] = (float)((double)e2 + rf(a + 8));
        out[3] = (float)((double)e3 + rf(a + 12));
        return 4;
    }
    double f = (double)t / (double)len2;
    memcpy(out, GPTR(a), 16);
    out[0] = (float)((double)e0 * f + (double)out[0]);
    out[1] = (float)((double)e1 * f + (double)out[1]);
    out[2] = (float)((double)e2 * f + (double)out[2]);
    out[3] = (float)((double)e3 * f + (double)out[3]);
    return 0;
}

/* sub_1020F2E0, cdecl(q, tri, k, out), retn: the point of triangle tri (three
 * vertices of 16 bytes) closest to q. k holds the precomputed { scale, edge
 * products }: the barycentrics u, w and v = 1 - u - w are tested against the
 * tolerances at 0x14FED600 (u), +4 (v), +8 (w), set at run time. Inside: out =
 * u*v0 + v*v1 + w*v2, w component 0, EAX 0. Otherwise the region table
 * 0x102CB648 names a vertex (0..2: the nearer of its two edges) or an edge
 * (-8, -7, -6, and -1 for the impossible all-outside code), EAX 1. The two
 * dot products are float stores, so are the second edge point's z distance;
 * the stored x goes through an fld/fstp (quieted NaNs), y..w are moved as
 * integers. Written from the x86 in the lifted body's double arithmetic. */
#define HK_TRI_TOLERANCE 0x14FED600u
#define HK_TRI_REGION 0x102CB648u
#define HK_TRI_PREV 0x102CB658u
#define HK_TRI_NEXT 0x102CB65Au
#define HK_TRI_EDGE_B 0x102CB660u
#define HK_TRI_EDGE_A 0x102CB662u
static void hk_store_point(uint32_t out, const float p[4])
{
    wf(out, (double)p[0]);
    memcpy(GPTR(out + 4), &p[1], 12);
}

static uint32_t hk_triangle_closest(uint32_t q, uint32_t v, uint32_t k, uint32_t out)
{
    double p0 = rf(v + 0x10) - rf(q), p1 = rf(v + 0x14) - rf(q + 4), p2 = rf(v + 0x18) - rf(q + 8);
    double a0 = rf(v) - rf(v + 0x10), a1 = rf(v + 4) - rf(v + 0x14), a2 = rf(v + 8) - rf(v + 0x18);
    float d1 = (float)((a2 * p2 + a1 * p1) + a0 * p0);
    double b0 = rf(v + 0x20) - rf(v + 0x10), b1 = rf(v + 0x24) - rf(v + 0x14), b2 = rf(v + 0x28) - rf(v + 0x18);
    float d2 = (float)((b2 * p2 + b1 * p1) + b0 * p0);
    double u = ((double)d2 * rf(k + 12) - (double)d1 * rf(k + 8)) * rf(k);
    double w = ((double)d1 * rf(k + 12) - (double)d2 * rf(k + 4)) * rf(k);
    double m = (rf(HK_ONE) - u) - w;
    uint32_t code = (rf(HK_TRI_TOLERANCE) < u ? 8u : 0u) | (rf(HK_TRI_TOLERANCE + 4) < m ? 4u : 0u) |
                    (rf(HK_TRI_TOLERANCE + 8) < w ? 2u : 0u);
    if (code == 14u) {
        wf(out, (w * rf(v + 0x20) + u * rf(v)) + m * rf(v + 0x10));
        wf(out + 4, (m * rf(v + 0x14) + w * rf(v + 0x24)) + u * rf(v + 4));
        wf(out + 8, (m * rf(v + 0x18) + w * rf(v + 0x28)) + u * rf(v + 8));
        w32(out + 12, 0);
        return 0;
    }
    int32_t r = (int8_t)L8(HK_TRI_REGION + code);
    float A[4], B[4];
    if (r < 0) {
        int32_t ib = (int8_t)L8(HK_TRI_EDGE_B + r), ia = (int8_t)L8(HK_TRI_EDGE_A + r);
        hk_segment_closest(q, v + 16u * (uint32_t)ia, v + 16u * (uint32_t)ib, B);
        hk_store_point(out, B);
        return 1;
    }
    uint32_t vr = v + 16u * (uint32_t)r;
    hk_segment_closest(q, vr, v + 16u * (uint32_t)(int8_t)L8(HK_TRI_NEXT + r), A);
    hk_segment_closest(q, v + 16u * (uint32_t)(int8_t)L8(HK_TRI_PREV + r), vr, B);
    double ax = (double)A[0] - rf(q), ay = (double)A[1] - rf(q + 4), az = (double)A[2] - rf(q + 8);
    double bx = (double)B[0] - rf(q), by = (double)B[1] - rf(q + 4);
    float bz = (float)((double)B[2] - rf(q + 8));
    double len_a = (az * az + ay * ay) + ax * ax;
    double len_b = ((double)bz * bz + by * by) + bx * bx;
    hk_store_point(out, len_b > len_a ? A : B);
    return 1;
}

/* The hooks and their check. */
typedef struct { const char *name; uint64_t calls, bad, nan; } kernel_stat;
static kernel_stat ks_inverse = { "hkTransform mul-inverse" }, ks_ray_tri = { "ray-triangle" },
    ks_mesh_tri = { "mesh triangle" }, ks_tri_closest = { "triangle closest point" },
    ks_mat4_mul = { "matrix multiply" }, ks_box_grow = { "box grow" },
    ks_quat_mul = { "quat mul" }, ks_quat_matrix = { "quat matrix" }, ks_quat_slerp = { "quat slerp" },
    ks_bone = { "bone evaluate" };
static kernel_stat *const kernel_stats[] = { &ks_inverse, &ks_ray_tri, &ks_mesh_tri, &ks_tri_closest,
    &ks_mat4_mul, &ks_box_grow, &ks_quat_mul, &ks_quat_matrix, &ks_quat_slerp, &ks_bone };
static uint64_t kernel_checked;

/* Every 2^18 checks: calls/bad per kernel. */
static void kernel_report(void)
{
    if ((++kernel_checked & ((1u << 18) - 1)) != 0) return;
    char line[512];
    int n = snprintf(line, sizeof line, "[native] Havok kernels checked:");
    for (size_t i = 0; i < sizeof kernel_stats / sizeof kernel_stats[0] && n < (int)sizeof line; ++i)
        n += snprintf(line + n, sizeof line - n, kernel_stats[i]->nan ? " %s %llu/%llu (NaN %llu)" : " %s %llu/%llu",
            kernel_stats[i]->name, (unsigned long long)kernel_stats[i]->bad,
            (unsigned long long)kernel_stats[i]->calls, (unsigned long long)kernel_stats[i]->nan);
    void_log("%s", line);
}

static inline int nan_bits(uint32_t w) { return (w & 0x7F800000u) == 0x7F800000u && (w & 0x007FFFFFu) != 0; }

/* The first differing byte of x and y (len when equal), and whether every differing
 * word is a float NaN on both sides. LLVM leaves the sign and payload of a NaN result
 * unspecified (it may commute or negate operands), so the lifted and the native code
 * can disagree there with no arithmetic difference; those count as NaN, not bad. */
static uint32_t diff_at(const uint8_t *x, const uint8_t *y, uint32_t len, int *nan_only)
{
    uint32_t at = len;
    *nan_only = 1;
    for (uint32_t w = 0; w < len; w += 4) {
        uint32_t a = 0, b = 0, k = len - w < 4 ? len - w : 4;
        memcpy(&a, x + w, k);
        memcpy(&b, y + w, k);
        if (a == b) continue;
        if (at == len) { at = w; while (x[at] == y[at]) ++at; }
        if (!(k == 4 && nan_bits(a) && nan_bits(b))) *nan_only = 0;
    }
    return at;
}

static int kernel_check(kernel_stat *st, void (*lifted)(void), uint32_t region, uint32_t len, uint32_t native_eax_dummy,
    uint32_t (*run)(const uint32_t *a), const uint32_t *a)
{
    (void)native_eax_dummy;
    uint8_t before[0x48], after[0x48];
    memcpy(before, GPTR(region), len);
    int top = g_fp_top;
    lifted();
    uint32_t lifted_eax = g_eax;
    memcpy(after, GPTR(region), len);
    memcpy(GPTR(region), before, len);
    int lifted_top = g_fp_top;
    g_fp_top = top;
    uint32_t native_eax = run(a);
    /* The first differing byte is found before the lifted bytes go back. */
    int nan_only;
    uint32_t at = diff_at((const uint8_t *)GPTR(region), after, len, &nan_only), native_word = 0, lifted_word = 0;
    if (at < len) {
        uint32_t w = at & ~3u;
        memcpy(&native_word, (const uint8_t *)GPTR(region) + w, w + 4 <= len ? 4 : len - w);
        memcpy(&lifted_word, after + w, w + 4 <= len ? 4 : len - w);
    }
    int native_top = g_fp_top;
    int same = native_eax == lifted_eax && native_top == lifted_top;
    int ok = same && at == len;
    memcpy(GPTR(region), after, len);
    g_eax = lifted_eax;
    g_fp_top = lifted_top;
    ++st->calls;
    if (same && !ok && nan_only) {
        ok = 1;
        if (st->nan++ < 4)
            void_log("[native] %s: NaN-only difference at +%X (lifted %08X, native %08X)", st->name, at,
                lifted_word, native_word);
    }
    if (!ok && st->bad++ < 16)
        void_log("[native] %s: lifted EAX %08X, native %08X; first differing byte +%X (lifted %08X, native %08X); "
            "x87 top %d -> lifted %d, native %d", st->name, lifted_eax, native_eax, at, lifted_word, native_word,
            top, lifted_top, native_top);
    memcpy(GPTR(region), after, len);
    kernel_report();
    return 1;
}

static uint32_t run_inverse(const uint32_t *a) { return hk_mul_inverse(a[0], a[1], a[2]); }
static uint32_t run_ray_tri(const uint32_t *a) { return hk_ray_triangle(a[0], a[1], a[2], a[3]); }
static uint32_t run_mesh_tri(const uint32_t *a) { return hk_mesh_triangle(a[0], a[1], a[2]); }

void sub_10261EA0_lifted(void);
void sub_1020FD90_lifted(void);
void sub_10210A10_lifted(void);

int pk_hk_mul_inverse(void)
{
    if (!enabled(GROUP_HAVOK)) return 0;
    uint32_t a[3] = { g_ecx, MEM32(g_esp + 4), MEM32(g_esp + 8) };
    if (checking) return kernel_check(&ks_inverse, sub_10261EA0_lifted, a[0], 0x40, 0, run_inverse, a);
    g_eax = run_inverse(a);
    g_esp += 12;
    return 1;
}

int pk_hk_ray_triangle(void)
{
    if (!enabled(GROUP_HAVOK)) return 0;
    uint32_t a[4] = { g_ecx, MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12) };
    if (checking) return kernel_check(&ks_ray_tri, sub_1020FD90_lifted, a[3], 0x14, 0, run_ray_tri, a);
    g_eax = run_ray_tri(a);
    g_esp += 16;
    return 1;
}

int pk_hk_mesh_triangle(void)
{
    if (!enabled(GROUP_HAVOK)) return 0;
    uint32_t a[3] = { g_ecx, MEM32(g_esp + 4), MEM32(g_esp + 8) };
    if (!a[2]) return 0;
    if (checking) return kernel_check(&ks_mesh_tri, sub_10210A10_lifted, a[2], 0x48, 0, run_mesh_tri, a);
    g_eax = run_mesh_tri(a);
    g_esp += 12;
    return 1;
}

/* sub_102182F0, thiscall(list agent, input, a3, a4, a5), ret 10h: the list
 * agent's processCollision over its children. The 32-byte input is copied to
 * the frame's local (entry ESP - 20h, where the original keeps it); for child i
 * the local's +10h becomes shape i of the list (input+10h: the list shape, its
 * +0Ch: the child shapes) and agent i (this+8: the agents, this+0Ch: count)
 * runs slot 1, processCollision(&local, a3, a4, a5), from the original's stack
 * depth. A child whose slot 1 is the empty body 0x1020F5C0 (retn 10h: the null
 * agent and the cast-only AABB agents) is not called; EAX/ECX/EDX are what the
 * call would have left. Corpse piles make these loops ~190k children a frame
 * in combat, most of them null agents. The loop counts its back edges as the
 * lifted loop did, so the other guest threads get the machine as often. */
#define HK_EMPTY_PROCESS 0x1020F5C0u
static uint64_t list_children, list_skipped;

/* The generated code's inlined resolver probe (recomp_types.h void_resolve_inline). */
static inline __attribute__((always_inline)) recomp_func_t resolve_cached(uint32_t va)
{
    const struct void_resolve_entry *e = &void_resolve_cache[(va * 0x9E3779B1u) >> (32 - RECOMP_RESOLVE_CACHE_BITS)];
    if (__builtin_expect(void_resolve_count_thunks == 0 && e->va == va && va, 1)) return (recomp_func_t)e->fn;
    return void_resolve(va);
}

int pk_hk_list_process(void)
{
    if (!enabled(GROUP_HAVOK) || checking) return 0;
    uint32_t self = g_ecx, entry = g_esp;
    uint32_t input = L32(entry + 4), a3 = L32(entry + 8), a4 = L32(entry + 12), a5 = L32(entry + 16);
    uint32_t list = L32(input + 0x10), local = entry - 0x20u;
    int32_t count = (int32_t)L32(self + 0x0C);
    for (uint32_t i = 0; i < 32; i += 4) w32(local + i, L32(input + i));
    uint32_t agents = L32(self + 8), eax = self;
    g_esp = entry - 0x30u;
    for (int32_t i = 0; i < count; ++i) {
        uint32_t shape = L32(L32(list + 0x0C) + 4u * (uint32_t)i);
        uint32_t agent = L32(agents + 4u * (uint32_t)i), vt = L32(agent), target = L32(vt + 4);
        w32(local + 0x10, shape);
        g_ecx = agent;
        g_edx = vt;
        if (target == HK_EMPTY_PROCESS) {
            eax = local;
            ++list_skipped;
        } else {
            recomp_func_t fn = resolve_cached(target);
            PUSH32(g_esp, a5); PUSH32(g_esp, a4); PUSH32(g_esp, a3); PUSH32(g_esp, local);
            PUSH32(g_esp, RECOMP_RETADDR);
            g_eax = local;
            fn();
            eax = g_eax;
        }
        if (++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) {
            g_backedges = 0;
            recomp_yield_hook();
        }
    }
    uint64_t before = list_children;
    list_children += (uint64_t)(count > 0 ? count : 0);
    if ((list_children >> 24) != (before >> 24))
        void_log("[native] Havok list agent: %llu children, %llu null agents not called",
            (unsigned long long)list_children, (unsigned long long)list_skipped);
    if (count <= 0) g_ecx = 0;          /* the x86's rep movsd count, which no child call replaced */
    g_eax = eax;
    g_esp = entry + 0x14u;
    return 1;
}

static uint32_t run_tri_closest(const uint32_t *a) { return hk_triangle_closest(a[0], a[1], a[2], a[3]); }
void sub_1020F2E0_lifted(void);

/* cdecl: the caller pops the four arguments. */
int pk_hk_triangle_closest(void)
{
    if (!enabled(GROUP_HAVOK)) return 0;
    uint32_t a[4] = { MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12), MEM32(g_esp + 16) };
    if (checking) return kernel_check(&ks_tri_closest, sub_1020F2E0_lifted, a[3], 0x10, 0, run_tri_closest, a);
    g_eax = run_tri_closest(a);
    g_esp += 4;
    return 1;
}

/* ---------------------------------------------------------------- engine matrix
 * sub_1000B400, thiscall(dst, m), retn 8: dst = this * m for row-major 4x4 float
 * matrices (the engine's Matrix4 product, 94 callers: views, bones, meshes). Each
 * element is four float*float products, exact in double, summed in double in the
 * original's order (generated from the x87 code, operands in the lifter's order),
 * then one float rounding. The function is outside the 24-bit x87 ranges
 * (tools/x87_precision.py). The original writes the 16 results to a stack temporary
 * and copies them with sub_1000B320, so every input is read before dst is written
 * and dst may alias this or m; the copy leaves the last two words in ECX and EDX. */
static void mat4_mul_f(const float *A, const float *B, float *out)
{
#define P(x, y) ((double)(x) * (double)(y))
#define S(p1, p2, p3, p4) ((float)((((p1) + (p2)) + (p3)) + (p4)))
    const float r[16] = {
        S(P(B[8], A[2]), P(B[4], A[1]), P(B[0], A[0]), P(A[3], B[12])),
        S(P(B[13], A[3]), P(B[5], A[1]), P(B[9], A[2]), P(B[1], A[0])),
        S(P(B[2], A[0]), P(A[3], B[14]), P(B[6], A[1]), P(B[10], A[2])),
        S(P(B[11], A[2]), P(B[3], A[0]), P(B[15], A[3]), P(B[7], A[1])),
        S(P(B[8], A[6]), P(A[7], B[12]), P(B[0], A[4]), P(B[4], A[5])),
        S(P(B[1], A[4]), P(A[5], B[5]), P(A[7], B[13]), P(A[6], B[9])),
        S(P(B[2], A[4]), P(A[7], B[14]), P(A[6], B[10]), P(A[5], B[6])),
        S(P(B[15], A[7]), P(B[11], A[6]), P(A[5], B[7]), P(B[3], A[4])),
        S(P(B[8], A[10]), P(A[11], B[12]), P(B[0], A[8]), P(A[9], B[4])),
        S(P(A[9], B[5]), P(B[1], A[8]), P(A[11], B[13]), P(A[10], B[9])),
        S(P(A[11], B[14]), P(A[10], B[10]), P(B[2], A[8]), P(A[9], B[6])),
        S(P(B[15], A[11]), P(B[11], A[10]), P(A[9], B[7]), P(B[3], A[8])),
        S(P(B[8], A[14]), P(A[15], B[12]), P(B[0], A[12]), P(A[13], B[4])),
        S(P(A[13], B[5]), P(B[1], A[12]), P(A[15], B[13]), P(A[14], B[9])),
        S(P(A[14], B[10]), P(A[15], B[14]), P(B[2], A[12]), P(A[13], B[6])),
        S(P(B[15], A[15]), P(B[11], A[14]), P(A[13], B[7]), P(B[3], A[12])),
    };
#undef P
#undef S
    memcpy(out, r, sizeof r);
}

static uint32_t mat4_mul(uint32_t self, uint32_t dst, uint32_t m)
{
    float A[16], B[16], r[16];
    memcpy(A, GPTR(self), sizeof A);
    memcpy(B, GPTR(m), sizeof B);
    mat4_mul_f(A, B, r);
    memcpy(GPTR(dst), r, sizeof r);
    uint32_t w[16];
    memcpy(w, r, sizeof w);
    g_ecx = w[15];
    g_edx = w[14];
    return dst;
}

/* sub_1000B1D0, thiscall(p), retn 4: grows the box {min[3], max[3]} at this by the
 * point p (56 callers). Per axis, in the original's order and with its re-reads (p
 * may alias the box): min = p when p < min, then max = p when p > max, both ordered
 * x87 compares (a NaN changes nothing); the stores copy the words. EAX = this; EDX
 * is p, or the word of p.z when the last store happened. */
static uint32_t box_grow(uint32_t self, uint32_t p)
{
    for (uint32_t i = 0; i < 12; i += 4)
        if (gf(p + i) < gf(self + i)) w32(self + i, L32(p + i));
    g_edx = p;
    for (uint32_t i = 0; i < 12; i += 4)
        if (gf(p + i) > gf(self + 12 + i)) {
            uint32_t w = L32(p + i);
            w32(self + 12 + i, w);
            if (i == 8) g_edx = w;
        }
    g_ecx = self;
    return self;
}

static uint32_t run_box_grow(const uint32_t *a) { return box_grow(a[0], a[1]); }
void sub_1000B1D0_lifted(void);

int pk_box_grow(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t a[2] = { g_ecx, MEM32(g_esp + 4) };
    if (checking) return kernel_check(&ks_box_grow, sub_1000B1D0_lifted, a[0], 0x18, 0, run_box_grow, a);
    g_eax = run_box_grow(a);
    g_esp += 8;                                    /* retn 4 */
    return 1;
}

static uint32_t run_mat4_mul(const uint32_t *a) { return mat4_mul(a[0], a[1], a[2]); }
void sub_1000B400_lifted(void);

int pk_mat4_mul(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t a[3] = { g_ecx, MEM32(g_esp + 4), MEM32(g_esp + 8) };
    if (checking) return kernel_check(&ks_mat4_mul, sub_1000B400_lifted, a[1], 0x40, 0, run_mat4_mul, a);
    g_eax = run_mat4_mul(a);
    g_esp += 12;                                   /* retn 8 */
    return 1;
}

/* sub_100476F0, thiscall(dst, q), retn 8: dst = this * q, Hamilton product of
 * quaternions stored (w, x, y, z). Each component is one float rounding of a
 * double sum held on the x87 stack, so every input is read before dst is
 * written and dst may alias this or q. Outside the 24-bit x87 ranges. EAX is
 * dst; ECX and EDX are not written. The x87 stack is left as it was found. */
static void quat_mul_f(const float *A, const float *Q, float *out)
{
    double w1 = A[0], x1 = A[1], y1 = A[2], z1 = A[3];
    double w2 = Q[0], x2 = Q[1], y2 = Q[2], z2 = Q[3];
    float o[4];
    o[3] = (float)(((z2 * w1 + x1 * y2) + z1 * w2) - y1 * x2);
    o[2] = (float)(((z1 * x2 + w1 * y2) + y1 * w2) - z2 * x1);
    o[1] = (float)(((x1 * w2 + z2 * y1) + x2 * w1) - z1 * y2);
    o[0] = (float)(((w2 * w1 - x2 * x1) - y1 * y2) - z1 * z2);
    memcpy(out, o, sizeof o);
}

static uint32_t quat_mul(uint32_t self, uint32_t dst, uint32_t q)
{
    float A[4], Q[4], o[4];
    memcpy(A, GPTR(self), sizeof A);
    memcpy(Q, GPTR(q), sizeof Q);
    quat_mul_f(A, Q, o);
    memcpy(GPTR(dst), o, sizeof o);
    return dst;
}

/* sub_1000BB90, thiscall(dst), retn 4: the row-major 4x4 of this quaternion
 * (w, x, y, z), translation 0, m33 = 1. The 2*component products are float
 * stores where the x87 stores them (2*z first, then the products that leave
 * the stack) and stay double where they stay in a register; the nine sums are
 * one float rounding each. Written to a temporary and copied, as sub_1000B320
 * does, so dst may alias this. The copy leaves m33's bits in ECX and m32's in
 * EDX. EAX is dst. The x87 stack is left as it was found. */
static void quat_matrix_f(const float *q, float *out)
{
    double w = q[0], x = q[1], y = q[2], z = q[3];
    double x2 = x + x, y2 = y + y;
    float z2 = (float)(z + z);
    float x2w = (float)(x2 * w), y2w = (float)(y2 * w), z2w = (float)((double)z2 * w);
    float x2x = (float)(x2 * x), y2x = (float)(y2 * x), z2x = (float)((double)z2 * x);
    double y2y = y2 * y, z2y = (double)z2 * y, z2z = (double)z2 * z;
    float m[16];
    m[0] = (float)(1.0 - (z2z + y2y));
    m[1] = (float)((double)y2x - (double)z2w);
    m[2] = (float)((double)z2x + (double)y2w);
    m[3] = 0.0f;
    m[4] = (float)((double)y2x + (double)z2w);
    m[5] = (float)(1.0 - (z2z + (double)x2x));
    m[6] = (float)(z2y - (double)x2w);
    m[7] = 0.0f;
    m[8] = (float)((double)z2x - (double)y2w);
    m[9] = (float)(z2y + (double)x2w);
    m[10] = (float)(1.0 - (y2y + (double)x2x));
    m[11] = 0.0f;
    m[12] = 0.0f;
    m[13] = 0.0f;
    m[14] = 0.0f;
    m[15] = 1.0f;
    memcpy(out, m, sizeof m);
}

static uint32_t quat_matrix(uint32_t self, uint32_t dst)
{
    float q[4], m[16];
    memcpy(q, GPTR(self), sizeof q);
    quat_matrix_f(q, m);
    memcpy(GPTR(dst), m, sizeof m);
    uint32_t wbits[16];
    memcpy(wbits, m, sizeof wbits);
    g_ecx = wbits[15];
    g_edx = wbits[14];
    return dst;
}

/* sub_10047780, cdecl(dst, t, a, b), ret: dst = slerp(a, b, t) of quaternions
 * (w, x, y, z). t is a float by value. The dot is one float rounding; below
 * zero (0x103A74AC) it is negated and b is subtracted, the short arc. Within
 * 0.001 (0x102B0B60) of 1 the weights are 1-t and t, otherwise
 * sin((1-t)*omega)/sin(omega) and sin(t*omega)/sin(omega) with omega = acos
 * of the float dot, acos as pk_ciacos (msvc_acos) and fsin as libm sin, the
 * same replacements the lifted body uses. omega and 1/sin are float stores;
 * the component products are float stores except a.z, which stays double
 * until the final add. EAX is dst; ECX and EDX are not written. The x87 stack
 * is left as it was found. */
static void quat_slerp_f(float *out, float t, const float *A, const float *B)
{
    double aw = A[0], ax = A[1], ay = A[2], az = A[3];
    double bw = B[0], bx = B[1], by = B[2], bz = B[3];
    float dot = (float)(((ay * by + ax * bx) + aw * bw) + bz * az);
    int flip = dot < 0.0f;
    if (flip) dot = -dot;
    double s0, s1;
    if ((1.0 - (double)dot) < (double)0.001f) {
        s0 = 1.0 - (double)t;
        s1 = (double)t;
    } else {
        double omega = msvc_acos((double)dot);
        float omega_f = (float)omega;
        float inv = (float)(1.0 / sin(omega));
        s0 = sin((1.0 - (double)t) * (double)omega_f) * (double)inv;
        s1 = sin((double)omega_f * (double)t) * (double)inv;
    }
    float bw_s = (float)(s1 * bw), bx_s = (float)(s1 * bx), by_s = (float)(s1 * by), bz_s = (float)(s1 * bz);
    float aw_s = (float)(s0 * aw), ax_s = (float)(s0 * ax), ay_s = (float)(s0 * ay);
    double az_s = s0 * az;
    float o[4];
    if (flip) {
        o[0] = (float)((double)aw_s - (double)bw_s);
        o[1] = (float)((double)ax_s - (double)bx_s);
        o[2] = (float)((double)ay_s - (double)by_s);
        o[3] = (float)(az_s - (double)bz_s);
    } else {
        o[0] = (float)((double)aw_s + (double)bw_s);
        o[1] = (float)((double)ax_s + (double)bx_s);
        o[2] = (float)((double)ay_s + (double)by_s);
        o[3] = (float)(az_s + (double)bz_s);
    }
    memcpy(out, o, sizeof o);
}

static uint32_t quat_slerp(uint32_t dst, float t, uint32_t a, uint32_t b)
{
    float A[4], B[4], o[4];
    memcpy(A, GPTR(a), sizeof A);
    memcpy(B, GPTR(b), sizeof B);
    quat_slerp_f(o, t, A, B);
    memcpy(GPTR(dst), o, sizeof o);
    return dst;
}

static uint32_t run_quat_mul(const uint32_t *a) { return quat_mul(a[0], a[1], a[2]); }
static uint32_t run_quat_matrix(const uint32_t *a) { return quat_matrix(a[0], a[1]); }
static uint32_t run_quat_slerp(const uint32_t *a)
{
    float t;
    memcpy(&t, &a[1], 4);
    return quat_slerp(a[0], t, a[2], a[3]);
}
void sub_100476F0_lifted(void);
void sub_1000BB90_lifted(void);
void sub_10047780_lifted(void);

int pk_quat_mul(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t a[3] = { g_ecx, MEM32(g_esp + 4), MEM32(g_esp + 8) };
    if (checking) return kernel_check(&ks_quat_mul, sub_100476F0_lifted, a[1], 0x10, 0, run_quat_mul, a);
    g_eax = run_quat_mul(a);
    g_esp += 12;                                   /* retn 8 */
    return 1;
}

int pk_quat_matrix(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t a[2] = { g_ecx, MEM32(g_esp + 4) };
    if (checking) return kernel_check(&ks_quat_matrix, sub_1000BB90_lifted, a[1], 0x40, 0, run_quat_matrix, a);
    g_eax = run_quat_matrix(a);
    g_esp += 8;                                    /* retn 4 */
    return 1;
}

int pk_quat_slerp(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t a[4] = { MEM32(g_esp + 4), MEM32(g_esp + 8), MEM32(g_esp + 12), MEM32(g_esp + 16) };
    if (checking) return kernel_check(&ks_quat_slerp, sub_10047780_lifted, a[0], 0x10, 0, run_quat_slerp, a);
    g_eax = run_quat_slerp(a);
    g_esp += 4;                                    /* cdecl */
    return 1;
}

/* ---------------------------------------------------------------- skeleton
 * sub_10047FF0, thiscall, retn 58h: one bone of a skeletal pose, then its children in
 * pre-order through vtable slot +0x18 (both instance vtables, 0x102AE944 and
 * 0x102AE960, hold this function there). Stack arguments: the parent's 4x4 matrix by
 * value (16 words), out (-> the matrix array), counter (-> the bone index, one per
 * bone), over (pairs {bone, quat[4]} at +0x7C8, count at +0x7CC), t (float), k0, k1
 * (160-byte keyframes: quat at +0x44, position at +0x54). The bone is *counter; the
 * skeleton's bones are 148 bytes at [[this+0x30]+0x7C], the children count is the
 * signed byte at +0x50. With an animation track (sub_10047AC0): q = slerp(t, key k0,
 * key k1), an override q = over.quat * q, R = matrix(q); the 3x3 part is R * parent,
 * the translation the parent's plus the lerped key position through the parent's
 * rows, words 3, 7, 11, 15 are 0, 0, 0, 1.0f. Without a track: bone matrix (+0x0C) *
 * parent (sub_1000B400). The sums are generated from the x87 code, operands in the
 * lifter's order; outside the 24-bit x87 ranges, and -ffp-contract=off keeps the
 * double products apart. EAX = counter when the bone has no children, else the
 * children count (movsx). Another slot +0x18 is called as guest code. */
#define BONE_EVAL_VA 0x10047FF0u

/* sub_10047AC0, thiscall(key), retn 4: binary search over 28-byte entries at
 * [this+0x34] (count [this+0x38]) by the first word; -1 keys are stepped over by
 * probing mid+1, mid-1, mid+2, ... as the original does. */
static uint32_t bone_track(uint32_t self, int32_t key)
{
    uint32_t base = L32(self + 0x34);
    int32_t hi = (int32_t)L32(self + 0x38) - 1, lo = 0;
#define KEY(i) ((int32_t)L32(base + (uint32_t)(i) * 28u))
    int32_t last = KEY(hi);
    if (last != -1 && key > last) return 0;
    if (hi > 0) {
        do {
            int32_t mid = (lo + hi) / 2, kv = KEY(mid);
            int32_t span = hi - lo - 2, step = 1, sgn = 1;
            if (span > 1) {
                do {
                    if (kv != -1) break;
                    mid += step;
                    step += sgn;
                    kv = KEY(mid);
                    step = -step;
                    sgn = -sgn;
                } while (step < span);
            }
            if (key > kv) lo = mid + 1;
            else if (key == kv) return base + (uint32_t)mid * 28u;
            else hi = mid;
        } while (lo < hi);
    }
#undef KEY
    uint32_t e = base + (uint32_t)lo * 28u;
    return (int32_t)L32(e) == key ? e : 0;
}

#define FP(x, y) ((double)(x) * (double)(y))
static uint32_t bone_eval(uint32_t self, const float *P, uint32_t out, uint32_t counter,
    uint32_t over, uint32_t t_bits, uint32_t k0, uint32_t k1)
{
    uint32_t idx = L32(counter);
    uint32_t track = bone_track(self, (int32_t)idx);
    uint32_t bone = L32(L32(self + 0x30) + 0x7C) + idx * 148u;
    float r[16];
    if (track) {
        uint32_t keys = L32(track + 0x10), p0 = keys + k0 * 160u, p1 = keys + k1 * 160u;
        /* r4r prefetched the next track's keyframes here: removed (round 4, gen 11). bone_eval
         * is 1.6 % inclusive, and ABBA r4q/r4r was even in combat and 3-13 % worse standing. */
        float t, qa[4], qb[4], q[4], R[16];
        memcpy(&t, &t_bits, 4);
        memcpy(qa, GPTR(p0 + 0x44), sizeof qa);
        memcpy(qb, GPTR(p1 + 0x44), sizeof qb);
        quat_slerp_f(q, t, qa, qb);                              /* sub_10047780 */
        int32_t n = (int32_t)L32(over + 0x7CC);
        if (n > 0) {
            uint32_t e = L32(over + 0x7C8);
            for (int32_t j = 0; j < n; ++j, e += 20)
                if (L32(e) == idx) {                             /* sub_100476F0(this = e+4, q) */
                    float ov[4];
                    memcpy(ov, GPTR(e + 4), sizeof ov);
                    quat_mul_f(ov, q, q);
                    break;
                }
        }
        quat_matrix_f(q, R);                                     /* sub_1000BB90 */
        double A = FP(t, gf(p1 + 0x5C)), B = FP(t, gf(p1 + 0x58));
        float C = (float)FP(t, gf(p1 + 0x54));
        double u = (double)gf(0x102AE5A4u) - (double)t;          /* 1.0f - t */
        double D = u * (double)gf(p0 + 0x5C);
        float E = (float)(u * (double)gf(p0 + 0x58));
        float F = (float)(u * (double)gf(p0 + 0x54));
        float Z = (float)(D + A);
        double Y = (double)E + B, X = (double)F + (double)C;
        r[0] = (float)((FP(P[8], R[2]) + FP(P[4], R[1])) + FP(P[0], R[0]));
        r[1] = (float)((FP(P[9], R[2]) + FP(P[5], R[1])) + FP(P[1], R[0]));
        r[2] = (float)((FP(P[10], R[2]) + FP(P[6], R[1])) + FP(P[2], R[0]));
        r[4] = (float)((FP(P[8], R[6]) + FP(P[4], R[5])) + FP(R[4], P[0]));
        r[5] = (float)((FP(P[9], R[6]) + FP(P[5], R[5])) + FP(R[4], P[1]));
        r[6] = (float)((FP(P[10], R[6]) + FP(P[6], R[5])) + FP(R[4], P[2]));
        r[8] = (float)((FP(P[8], R[10]) + FP(R[9], P[4])) + FP(R[8], P[0]));
        r[9] = (float)((FP(P[9], R[10]) + FP(R[9], P[5])) + FP(R[8], P[1]));
        r[10] = (float)((FP(P[10], R[10]) + FP(R[9], P[6])) + FP(R[8], P[2]));
        r[12] = (float)((((double)Z * (double)P[8] + Y * (double)P[4]) + X * (double)P[0]) + (double)P[12]);
        r[13] = (float)((((double)Z * (double)P[9] + Y * (double)P[5]) + X * (double)P[1]) + (double)P[13]);
        r[14] = (float)((((double)Z * (double)P[10] + Y * (double)P[6]) + X * (double)P[2]) + (double)P[14]);
        const uint32_t zero = 0, one = 0x3F800000u;
        memcpy(&r[3], &zero, 4);
        memcpy(&r[7], &zero, 4);
        memcpy(&r[11], &zero, 4);
        memcpy(&r[15], &one, 4);
    } else {
        float M[16];
        memcpy(M, GPTR(bone + 0x0C), sizeof M);
        mat4_mul_f(M, P, r);                                     /* sub_1000B400(this = bone+12, m = parent) */
    }
    uint32_t i2 = L32(counter);
    w32(counter, i2 + 1u);
    memcpy(GPTR(L32(out) + (i2 << 6)), r, sizeof r);
    if ((int8_t)L8(bone + 0x50) <= 0) return counter;
    uint32_t eax;
    int32_t i = 0;
    do {
        uint32_t slot = L32(L32(self) + 0x18);
        if (slot == BONE_EVAL_VA) bone_eval(self, r, out, counter, over, t_bits, k0, k1);
        else {
            uint32_t args[22];
            memcpy(args, r, sizeof r);
            args[16] = out; args[17] = counter; args[18] = over; args[19] = t_bits; args[20] = k0; args[21] = k1;
            void_call_guest_this(slot, self, 22, args);
        }
        eax = (uint32_t)(int32_t)(int8_t)L8(bone + 0x50);
    } while (++i < (int32_t)eax);
    return eax;
}
#undef FP

void sub_10047FF0_lifted(void);

/* Check mode: the lifted function first (its children come through this hook again,
 * so each level is checked), then the native over the same bones, compared byte for
 * byte with the matrices and the counter the lifted one left; the lifted results stay.
 * The bones are written in pre-order, so the subtree is one block of n matrices. */
static int bone_check(uint32_t self, const uint32_t *a)
{
    uint32_t out = a[16], counter = a[17], idx0 = L32(counter);
    int top = g_fp_top;
    sub_10047FF0_lifted();
    uint32_t lifted_eax = g_eax, lifted_esp = g_esp, n = L32(counter) - idx0;
    int lifted_top = g_fp_top;
    uint32_t base = L32(out) + (idx0 << 6);
    if (n > 4096u) { void_log("[native] bone evaluate: %u bones, not checked", n); return 1; }
    size_t len = (size_t)n * 64u;
    uint8_t *after = (uint8_t *)malloc(len ? len : 1);
    if (!after) return 1;
    memcpy(after, GPTR(base), len);
    memset(GPTR(base), 0xCD, len);
    w32(counter, idx0);
    g_fp_top = top;
    float P[16];
    memcpy(P, a, sizeof P);
    uint32_t native_eax = bone_eval(self, P, out, counter, a[18], a[19], a[20], a[21]);
    uint32_t native_n = L32(counter) - idx0;
    int nan_only;
    uint32_t at = diff_at((const uint8_t *)GPTR(base), after, (uint32_t)len, &nan_only);
    int same = native_eax == lifted_eax && native_n == n && g_fp_top == lifted_top;
    int ok = same && at == len;
    ++ks_bone.calls;
    if (same && !ok && nan_only) {
        ok = 1;
        if (ks_bone.nan++ < 4) void_log("[native] bone evaluate: NaN-only difference at +%X, bone %u", at, idx0);
    }
    if (!ok && ks_bone.bad++ < 16)
        void_log("[native] bone evaluate: bone %u, lifted EAX %08X n %u, native EAX %08X n %u, first differing "
            "byte +%X of %X; x87 top %d -> lifted %d, native %d", idx0, lifted_eax, n, native_eax, native_n,
            at, (unsigned)len, top, lifted_top, g_fp_top);
    memcpy(GPTR(base), after, len);
    free(after);
    w32(counter, idx0 + n);
    g_eax = lifted_eax;
    g_esp = lifted_esp;
    g_fp_top = lifted_top;
    kernel_report();
    return 1;
}

int pk_bone_eval(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t self = g_ecx, a[22];
    for (uint32_t i = 0; i < 22; ++i) a[i] = MEM32(g_esp + 4u + 4u * i);
    if (checking) return bone_check(self, a);
    float P[16];
    memcpy(P, a, sizeof P);
    g_eax = bone_eval(self, P, a[16], a[17], a[18], a[19], a[20], a[21]);
    g_esp += 4u + 0x58u;                           /* retn 58h */
    return 1;
}

/* ---------------------------------------------------------------- Lua GC
 * luaC_collectgarbage (0x10150550): Lua 5.0.2's collector is a full, stop-the-world
 * mark and sweep. Painkiller's Game_GC sets the threshold back to 30 MB every frame
 * (collectgarbage(30000)), so a collection runs whenever the script heap grows past
 * it. The scope counts the collections and their time for the bench window
 * (render/pkr_bench.c) and logs the long ones. */
#include <time.h>
void sub_10150550_lifted(void);
void sub_10150480_lifted(void);
static uint64_t gc_count, gc_ns, gc_max_ns, gc_mark_ns, gc_sweep_ns;

static uint64_t gc_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

void pk_lua_gc_flush(void);
void pk_lua_gc_mark(void)
{
    pk_lua_gc_flush();                  /* the previous collection's dead objects, if any are left */
    uint64_t a = gc_now();
    sub_10150480_lifted();
    gc_mark_ns += gc_now() - a;
}



void sub_10150230_lifted(void);
void sub_10150300_lifted(void);
static uint64_t gc_sizes_ns, gc_tm_ns;

void pk_lua_gc_checksizes(void)
{
    uint64_t a = gc_now();
    sub_10150230_lifted();
    gc_sizes_ns += gc_now() - a;
}

void pk_lua_gc_gctm(void)
{
    uint64_t a = gc_now();
    sub_10150300_lifted();
    gc_tm_ns += gc_now() - a;
}

void pk_lua_gc_stats(uint64_t *count, uint64_t *ns, uint64_t *max_ns)
{
    *count = gc_count;
    *ns = gc_ns;
    *max_ns = gc_max_ns;
}

void pk_lua_gc_reset_max(void) { gc_max_ns = 0; }

void pk_lua_gc_queue_stats(uint32_t *queued, uint64_t *flushed, uint64_t *drained, uint64_t *drain_ns);
void pk_lua_gc(void)
{
    struct timespec a, b;
    uint32_t L = MEM32(g_esp + 4);
    uint32_t g = L && void_vm_readable(L + 16, 4) ? MEM32(L + 16) : 0;
    uint32_t before = g && void_vm_readable(g + 32, 8) ? MEM32(g + 36) : 0;   /* nblocks */
    uint64_t mark0 = gc_mark_ns, sweep0 = gc_sweep_ns, sizes0 = gc_sizes_ns, tm0 = gc_tm_ns;
    clock_gettime(CLOCK_MONOTONIC, &a);
    sub_10150550_lifted();
    clock_gettime(CLOCK_MONOTONIC, &b);
    uint64_t ns = (uint64_t)(b.tv_sec - a.tv_sec) * 1000000000ull + (uint64_t)(b.tv_nsec - a.tv_nsec);
    uint32_t after = g && void_vm_readable(g + 32, 8) ? MEM32(g + 36) : 0;
    ++gc_count;
    gc_ns += ns;
    if (ns > gc_max_ns) gc_max_ns = ns;
    static unsigned logged;
    if (logged < 400) {
        ++logged;
        uint32_t queued;
        uint64_t flushed, drained, drain_ns;
        pk_lua_gc_queue_stats(&queued, &flushed, &drained, &drain_ns);
        void_log("[lua] collection %llu: %.1f ms (mark %.1f, sweep %.1f, sizes %.1f, __gc %.1f), %u -> %u KiB; "
                 "%u dead objects queued, %llu freed in frames (%.1f ms), %llu at a collection",
                 (unsigned long long)gc_count, ns / 1e6, (gc_mark_ns - mark0) / 1e6, (gc_sweep_ns - sweep0) / 1e6,
                 (gc_sizes_ns - sizes0) / 1e6, (gc_tm_ns - tm0) / 1e6, before >> 10, after >> 10, queued,
                 (unsigned long long)drained, drain_ns / 1e6, (unsigned long long)flushed);
    }
}

/* ---------------------------------------------------------------- qhull
 * qh_new_qhull (sub_1024B8C0; dim, numpoints, points, ismalloc, command, outfile, errfile):
 * Havok builds the convex hulls of physics meshes with it at level load. The point count
 * and time of each, the long ones logged. */
void sub_1024B8C0_lifted(void);

void pk_hull_build(void)
{
    struct timespec a, b;
    uint32_t points = MEM32(g_esp + 8), coords = MEM32(g_esp + 12);
    clock_gettime(CLOCK_MONOTONIC, &a);
    static unsigned started;
    if (++started <= 4 || (started & 255) == 0 || points > 3000)
        void_log("[hull] #%u: %u points at %08X", started, points, coords);
    /* As on the PC, where Direct3D 9 left the main thread's x87 at 24-bit precision
     * (tools/x87_precision.py rounds qhull's arithmetic by this field). */
    uint16_t saved_cw = g_fpu_cw;
    uint64_t saved_round = g_fp_round_mask, saved_store = g_fp_store_mask;
    fp_cw_masks((uint16_t)(saved_cw & ~0x0300u));
    g_fpu_cw = (uint16_t)(saved_cw & ~0x0300u);
    sub_1024B8C0_lifted();
    g_fpu_cw = saved_cw;
    g_fp_round_mask = saved_round;
    g_fp_store_mask = saved_store;
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6;
    static double total_ms;
    total_ms += ms;
    if (ms > 50.0) void_log("[hull] #%u: %u points took %.1f ms, result %u", started, points, ms, g_eax);
    if ((started & 1023) == 0) void_log("[hull] %u hulls, %.0f ms in qhull so far", started, total_ms);
}

/* ------------------------------------------- convex index cache
 * sub_1023FD80 is the only caller of this qhull command. It returns a fresh
 * flag-6 buffer of qh_pointid integers (count * 12 bytes) and then wipes qhT.
 * The caller frees that buffer. Caching the guest pointer, or the 28-byte
 * shape sub_1023E0F0 builds around it, would use-after-free: both are freed
 * before CreatePhysicsObjectFromMesh returns. The host table stores the
 * integers only. A hit allocates again from the live hkThreadMemory and
 * copies. The shape, its uint16 refcount at +6, the margin pass, and both
 * sub_102366F0 calls still run. The two cooks in one convex build pack the
 * same points (margin is not an input to qhull), so the second is a hit even
 * for a mesh that is otherwise unique. The key also includes the caller's full
 * g_fpu_cw. pk_hull_build forces 24-bit precision and restores that word, so
 * its rounding and exception masks still belong to the cook.
 *
 * Fallback is the lifted body: -hull, a command mismatch, a bad pointer, a
 * re-entrant call, a guest alloc failure, or any cook that does not return
 * a readable count*12 buffer. Failures are not stored. debug.pk.native
 * hullcheck cooks every time and counts mismatches. The table is not flushed
 * on level reload; the key is bytes, and the cap drops old host copies. */
void sub_1023FD80_lifted(void);

#define PK_HULL_COMMAND_VA 0x102CC1E0u
static const char pk_hull_command[24] = "qhull Qt Pp W1e-7 E1e-7";

static pk_hull_cache g_hulls;
static pthread_mutex_t g_hull_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_hull_mode = -1;
static int g_hull_busy;
static uint32_t g_hull_mem;

static void hull_lock(void *ctx) { pthread_mutex_lock((pthread_mutex_t *)ctx); }
static void hull_unlock(void *ctx) { pthread_mutex_unlock((pthread_mutex_t *)ctx); }

static int hull_command_ok(void)
{
    return void_vm_readable(PK_HULL_COMMAND_VA, 24) &&
        memcmp(GPTR(PK_HULL_COMMAND_VA), pk_hull_command, 24) == 0;
}

static int hull_mode(void)
{
    if (g_hull_mode >= 0) return g_hull_mode;
    char v[92] = "";
    __system_property_get("debug.pk.native", v);
    if (strstr(v, "-hull")) g_hull_mode = 0;
    else if (strstr(v, "hullcheck")) g_hull_mode = 2;
    else g_hull_mode = 1;
    pk_hull_cache_init(&g_hulls);
    g_hulls.lock = hull_lock;
    g_hulls.unlock = hull_unlock;
    g_hulls.lock_ctx = &g_hull_mu;
    if (g_hull_mode && !hull_command_ok()) {
        void_log("[hull-cache] off: command at %08X is not the Qt cook", PK_HULL_COMMAND_VA);
        g_hull_mode = 0;
    }
    void_log("[hull-cache] %s", g_hull_mode == 0 ? "off" : g_hull_mode == 2 ? "check" : "on");
    return g_hull_mode;
}

static int hull_alloc(void *ctx, uint32_t nbytes, uint32_t flags, pk_hull_span *out)
{
    uint32_t mem, vt, va, args[2];
    (void)ctx;
    memset(out, 0, sizeof *out);
    mem = MEM32(0x14FEBEDCu);
    if (mem < 0x10000u || !void_vm_readable(mem, 4)) return 0;
    vt = MEM32(mem);
    if (vt < 0x10000u || !void_vm_readable(vt, 8)) return 0;
    args[0] = nbytes;
    args[1] = flags;
    va = void_call_guest_this(MEM32(vt), mem, 2, args);
    if (!va || !void_vm_writable(va, nbytes)) {
        if (va) {
            uint32_t one = va;
            void_call_guest_this(MEM32(vt + 4), mem, 1, &one);
        }
        return 0;
    }
    out->id = va;
    out->bytes = GPTR(va);
    out->size = nbytes;
    return 1;
}

/* Capture out-pointer arguments before the lifted cook reuses a stack slot. */
static int hull_cook(void *ctx, int32_t numpoints, const void *points, uint32_t point_bytes,
    int32_t *count, void **indices, uint32_t *index_bytes, uint32_t *guest_id)
{
    uint32_t count_ptr = MEM32(g_esp + 12), buf_ptr = MEM32(g_esp + 16), buf, nbytes;
    int32_t n;
    (void)ctx;
    (void)numpoints;
    (void)points;
    (void)point_bytes;
    sub_1023FD80_lifted();
    if ((g_eax & 0xFFu) == 0) return 0;
    /* The lifted function reuses its fourth argument slot for qhull's status.
     * The pointees remain live, but that stack slot no longer holds buf_ptr. */
    if (!void_vm_readable(count_ptr, 4) || !void_vm_readable(buf_ptr, 4)) return 0;
    n = (int32_t)MEM32(count_ptr);
    buf = MEM32(buf_ptr);
    if (n <= 0 || (uint32_t)n > (UINT32_MAX / 12u)) return 0;
    nbytes = (uint32_t)n * 12u;
    if (!buf || !void_vm_readable(buf, nbytes)) return 0;
    *count = n;
    *indices = GPTR(buf);
    *index_bytes = nbytes;
    *guest_id = buf;
    return 1;
}

static void hull_log(int force)
{
    pk_hull_cache_stats s;
    uint64_t n;
    pthread_mutex_lock(&g_hull_mu);
    pk_hull_cache_copy_stats(&g_hulls, &s);
    pthread_mutex_unlock(&g_hull_mu);
    n = s.hits + s.misses + s.checks;
    if (!force && (n == 0 || (n & 255u))) return;
    void_log("[hull-cache] hits %llu misses %llu stores %llu fail %llu fallback %llu evict %llu "
             "mismatch %llu reject %llu check %llu compared %llu entries %u bytes %u",
        (unsigned long long)s.hits, (unsigned long long)s.misses, (unsigned long long)s.stores,
        (unsigned long long)s.failures, (unsigned long long)s.fallbacks, (unsigned long long)s.evictions,
        (unsigned long long)s.mismatches, (unsigned long long)s.rejects, (unsigned long long)s.checks,
        (unsigned long long)s.compared,
        s.entries, s.live_bytes);
}

void pk_convex_cache_reset(void)
{
    if (g_hull_mode < 0) hull_mode();
    pthread_mutex_lock(&g_hull_mu);
    if (!g_hulls.ready) pk_hull_cache_init(&g_hulls);
    pk_hull_cache_reset(&g_hulls);
    pthread_mutex_unlock(&g_hull_mu);
    void_log("[hull-cache] reset");
}

void pk_convex_cache_stats(pk_hull_cache_stats *s)
{
    if (!g_hulls.ready) pk_hull_cache_init(&g_hulls);
    pthread_mutex_lock(&g_hull_mu);
    pk_hull_cache_copy_stats(&g_hulls, s);
    pthread_mutex_unlock(&g_hull_mu);
}

void pk_convex_cook(void)
{
    int mode, ran = 0, eax, count = 0;
    uint32_t esp0, points, count_ptr, buf_ptr, point_bytes, guest = 0, mem;
    int32_t num;
    pk_hull_cache_stats before, after;

    if (g_hull_busy) {
        sub_1023FD80_lifted();
        return;
    }
    mode = hull_mode();
    if (mode == 0) {
        sub_1023FD80_lifted();
        return;
    }
    esp0 = g_esp;
    num = (int32_t)MEM32(esp0 + 4);
    points = MEM32(esp0 + 8);
    count_ptr = MEM32(esp0 + 12);
    buf_ptr = MEM32(esp0 + 16);
    if (num < 4 || num > 16384 || (uint32_t)num > (UINT32_MAX / 12u)) {
        sub_1023FD80_lifted();
        return;
    }
    point_bytes = (uint32_t)num * 12u;
    if (!points || !void_vm_readable(points, point_bytes) ||
        !void_vm_writable(count_ptr, 4) || !void_vm_writable(buf_ptr, 4)) {
        sub_1023FD80_lifted();
        return;
    }
    mem = MEM32(0x14FEBEDCu);
    if (g_hull_mem && mem != g_hull_mem)
        void_log("[hull-cache] thread memory %08X (was %08X); index bytes kept", mem, g_hull_mem);
    if (mem >= 0x10000u) g_hull_mem = mem;

    pk_convex_cache_stats(&before);
    g_hull_busy = 1;
    eax = pk_hull_cache_serve(&g_hulls, mode, pk_hull_cache_options(g_fpu_cw), num, GPTR(points), point_bytes,
        hull_cook, NULL, hull_alloc, NULL, &count, &guest, &ran);
    g_hull_busy = 0;
    if (!ran) {
        if (eax && guest) {
            MEM32(count_ptr) = (uint32_t)count;
            MEM32(buf_ptr) = guest;
            g_eax = 1;
        } else {
            MEM32(count_ptr) = 0;
            MEM32(buf_ptr) = 0;
            g_eax = 0;
        }
        g_esp = esp0 + 4u;
    }
    pk_convex_cache_stats(&after);
    if (after.mismatches > before.mismatches)
        void_log("[hull-cache] mismatch on %d points; kept the freshly cooked result", num);
    if (after.hits == 1 && before.hits == 0)
        void_log("[hull-cache] first hit, %d points, %d index records", num, count);
    hull_log(0);
}

/* ------------------------------------------------------------ Lua sweep
 * Lua 5.0.2's sweeplist (0x101501B0; EAX = GCObject **p, EBX = lua_State, [esp+4] = limit,
 * returns the number freed) and sweepstrings (0x101501F0; EAX = lua_State, EDI = limit:
 * sweeplist over every bucket of the string table). The walk is native: a surviving object
 * (most of them) only has its mark cleared; a dead one is unlinked and freed by the lifted
 * freeobj (0x10150110; ECX = lua_State, EAX = object), so every free still goes through the
 * game's own allocator (lgc.c, lua-5.0.2). The string table's buckets no longer cost a
 * lifted call each. */
void sub_10150110(void);

/* Deferred frees. A dead object is unreachable: the sweep unlinks it from its list (the GC
 * list or its string bucket, so luaS_newlstr cannot find a dead string again) and freeing it
 * can wait. The sweep queues it; Present frees the queue in slices of about a millisecond
 * (pk_lua_gc_drain), the next collection frees what is left before it marks, and closing the
 * state (limit 256) frees at once. The freeing itself is the lifted freeobj, as before. The
 * port's Game_GC (Gameplay.lua) follows gcinfo() down while the queue drains.
 * debug.pk.native=-gcdefer frees during the sweep as the game does. */
static uint32_t *gc_dead, gc_dead_n, gc_dead_cap, gc_dead_head, gc_dead_g;
static uint64_t gc_drained, gc_drain_ns, gc_flushed;
static int gc_defer = -1;

static void gc_free_now(uint32_t L, uint32_t o)
{
    g_esp -= 4;
    MEM32(g_esp) = 0xDEAD0000u;                       /* the lifted ret pops it */
    g_ecx = L;
    g_eax = o;
    sub_10150110();
}

static void gc_queue(uint32_t o)
{
    if (gc_dead_n == gc_dead_cap) {
        uint32_t cap = gc_dead_cap ? gc_dead_cap * 2 : 1u << 16;
        uint32_t *grown = (uint32_t *)realloc(gc_dead, (size_t)cap * 4);
        if (!grown) void_fatal("Lua collector: out of memory for the deferred frees");
        gc_dead = grown;
        gc_dead_cap = cap;
    }
    gc_dead[gc_dead_n++] = o;
}

/* Frees queued objects until the budget (0: all of them). Every guest register is kept. */
static uint32_t gc_drain(uint64_t budget_ns)
{
    if (gc_dead_head == gc_dead_n) return 0;
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, esp = g_esp;
    uint32_t L = MEM32(gc_dead_g + 0x60), first = gc_dead_head;   /* global_State.mainthread */
    uint64_t t0 = gc_now();
    while (gc_dead_head < gc_dead_n) {
        gc_free_now(L, gc_dead[gc_dead_head++]);
        if (budget_ns && !(gc_dead_head & 63) && gc_now() - t0 > budget_ns) break;
    }
    gc_drain_ns += gc_now() - t0;
    uint32_t freed = gc_dead_head - first;
    gc_drained += freed;
    if (gc_dead_head == gc_dead_n) gc_dead_head = gc_dead_n = 0;
    g_eax = eax; g_ecx = ecx; g_edx = edx; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp; g_esp = esp;
    return freed;
}

void pk_lua_gc_queue_stats(uint32_t *queued, uint64_t *flushed, uint64_t *drained, uint64_t *drain_ns)
{
    *queued = gc_dead_n - gc_dead_head;
    *flushed = gc_flushed;
    *drained = gc_drained - gc_flushed;
    *drain_ns = gc_drain_ns;
}

/* Present (render/pkr_device.c): one slice of the queue per frame. */
void pk_lua_gc_drain(void)
{
    if (gc_dead_n != gc_dead_head) gc_drain(1000000);
}

void pk_lua_gc_flush(void)
{
    if (gc_dead_n == gc_dead_head) return;
    gc_flushed += gc_dead_n - gc_dead_head;
    gc_drain(0);
}

static uint32_t sweeplist_native(uint32_t p, uint32_t L, int32_t limit)
{
    uint32_t count = 0, curr;
    if (gc_defer < 0) {
        char v[92] = "";
        __system_property_get("debug.pk.native", v);
        gc_defer = !strstr(v, "-gcdefer");
        void_log("[lua] dead objects are freed %s", gc_defer ? "after the collection, a slice per frame" : "by the sweep");
    }
    int defer = gc_defer && limit < 0x100;
    if (defer) gc_dead_g = MEM32(L + 16);
    else pk_lua_gc_flush();
    while ((curr = MEM32(p)) != 0) {
        uint8_t marked = MEM8(curr + 5);
        if ((int32_t)marked > limit) {
            MEM8(curr + 5) = (uint8_t)(marked & 0xFEu);
            p = curr;                                 /* &curr->gch.next */
        } else {
            ++count;
            MEM32(p) = MEM32(curr);
            if (defer) gc_queue(curr);
            else gc_free_now(L, curr);
        }
    }
    return count;
}

int pk_lua_sweeplist(void)
{
    if (!enabled(GROUP_GC)) return 0;
    uint32_t p = g_eax, L = g_ebx;
    int32_t limit = (int32_t)MEM32(g_esp + 4);
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    uint64_t a = gc_now();
    uint32_t n = sweeplist_native(p, L, limit);
    gc_sweep_ns += gc_now() - a;
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_eax = n;
    g_esp += 4;
    return 1;
}

int pk_lua_sweepstrings(void)
{
    if (!enabled(GROUP_GC)) return 0;
    uint32_t L = g_eax;
    int32_t limit = (int32_t)g_edi;
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    uint32_t g = MEM32(L + 16);
    uint64_t a = gc_now();
    for (int32_t i = 0; i < (int32_t)MEM32(g + 8); ++i) {
        uint32_t n = sweeplist_native(MEM32(g) + 4u * (uint32_t)i, L, limit);
        MEM32(g + 4) -= n;
    }
    gc_sweep_ns += gc_now() - a;
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_eax = g;
    g_esp += 4;
    return 1;
}

/* ------------------------------------------------------------- Lua mark
 * propagatemarks (0x1014FF50; EBX = GCState {tmark, wk, wv, wkv, g}): traverse the gray list
 * until it is empty (lgc.c, lua-5.0.2). Tables, closures and prototypes are traversed
 * natively; a thread goes through the lifted traversestack (0x1014FE70; EAX = GCState,
 * EDI = thread), which also shrinks stacks. Painkiller's build counts an object as marked
 * when bit 0 or bit 4 (0x10, set on objects that are never collected) of `marked` is set.
 * Layouts: header next+0 tt+4 marked+5; TObject 16 bytes (tt+0, value+8); Table flags+6
 * lsizenode+7 metatable+8 array+12 node+16 gclist+24 sizearray+28; Node key+0 val+16
 * (40 bytes); Closure isC+6 nupvalues+7 gclist+8, C upvalue[]+16, Lua p+12 g+16 upvals[]+32;
 * UpVal marked+5 value+16; Proto k+8 p+16 locvars+24 upvalues+28 source+32 sizeupvalues+36
 * sizek+40 sizep+52 sizelocvars+56 gclist+64; lua_State gclist+84; Udata metatable+8.
 * debug.pk.native=gccheck: the lifted body runs, checked against a native simulation that
 * does not touch the heap (the set it marks and the weak lists it fills). */
void sub_1014FF50_lifted(void);
void sub_1014FE70(void);

enum { TTABLE = 5, TFUNCTION = 6, TUSERDATA = 7, TTHREAD = 8, TPROTO = 9 };

static inline int gc_unmarked(uint32_t o) { return (MEM8(o + 5) & 0x11u) == 0; }

static void gc_really_mark(uint32_t st, uint32_t o)
{
    for (;;) {
        MEM8(o + 5) |= 1u;
        switch (MEM8(o + 4)) {
        case TTABLE: MEM32(o + 24) = MEM32(st); MEM32(st) = o; return;
        case TFUNCTION: MEM32(o + 8) = MEM32(st); MEM32(st) = o; return;
        case TUSERDATA: o = MEM32(o + 8); if (!gc_unmarked(o)) return; continue;   /* its metatable */
        case TTHREAD: MEM32(o + 84) = MEM32(st); MEM32(st) = o; return;
        case TPROTO: MEM32(o + 64) = MEM32(st); MEM32(st) = o; return;
        default: return;                                                          /* a string */
        }
    }
}

static inline void gc_mark_value(uint32_t st, uint32_t tobj)
{
    if ((int32_t)L32(tobj) >= TSTRING) {
        uint32_t o = L32(tobj + 8);
        if (gc_unmarked(o)) gc_really_mark(st, o);
    }
}

/* luaT_gettm (0x1015B120) for TM_MODE: the cached-absent flag, else the event table's field. */
static uint32_t gc_mode_tm(uint32_t mt, uint32_t g)
{
    if (MEM8(mt + 6) & 8u) return 0;
    uint32_t tm = getstr(mt, L32(g + 156));
    if (tt_of(tm) == TNIL) { MEM8(mt + 6) |= 8u; return 0; }
    return tm;
}

static void gc_traverse_table(uint32_t st, uint32_t h)
{
    uint32_t mt = L32(h + 8);
    if (gc_unmarked(mt)) gc_really_mark(st, mt);
    int weakkey = 0, weakvalue = 0;
    uint32_t mode = gc_mode_tm(L32(h + 8), L32(st + 16));
    if (mode && L32(mode) == TSTRING) {
        const char *s = (const char *)GPTR(L32(mode + 8) + 16);
        weakkey = strchr(s, 'k') != NULL;
        weakvalue = strchr(s, 'v') != NULL;
        if (weakkey || weakvalue) {
            MEM8(h + 5) = (uint8_t)((MEM8(h + 5) & 0xF9u) | (weakkey << 1) | (weakvalue << 2));
            uint32_t list = weakkey ? (weakvalue ? st + 12 : st + 4) : st + 8;
            MEM32(h + 24) = MEM32(list);
            MEM32(list) = h;
        }
    }
    if (!weakvalue) {
        uint32_t array = L32(h + 12);
        for (uint32_t i = L32(h + 28); i-- > 0;) gc_mark_value(st, array + 16u * i);
    }
    uint32_t node = L32(h + 16);
    for (uint32_t i = 1u << MEM8(h + 7); i-- > 0;) {
        uint32_t n = node + 40u * i;
        if (L32(n + 16) == TNIL) continue;
        if (!weakkey) gc_mark_value(st, n);
        if (!weakvalue) gc_mark_value(st, n + 16);
    }
}

static void gc_traverse_closure(uint32_t st, uint32_t cl)
{
    uint32_t nup = MEM8(cl + 7);
    if (MEM8(cl + 6)) {                                   /* C closure */
        for (uint32_t i = 0; i < nup; ++i) gc_mark_value(st, cl + 16 + 16u * i);
        return;
    }
    uint32_t g = L32(cl + 24), p = L32(cl + 12);
    if (gc_unmarked(g)) gc_really_mark(st, g);
    if (gc_unmarked(p)) gc_really_mark(st, p);
    for (uint32_t i = 0; i < nup; ++i) {
        uint32_t u = L32(cl + 32 + 4u * i);
        if (MEM8(u + 5) == 0) {
            gc_mark_value(st, u + 16);
            MEM8(u + 5) = 1;
        } else if (L32(u + 8) != u + 16) {
            /* An open upvalue (created marked, never on rootgc) of a coroutine nothing reaches: its
             * value is in that thread's stack, which the mark does not walk. Lua 5.0 frees it and
             * then closes the upvalue over the freed object; with deferred frees the game could
             * even read it before the drain. Marked here, it stays alive (review by Grok 4.7,
             * 2026-11-25). A reachable thread's slot is marked already. */
            gc_mark_value(st, L32(u + 8));
        }
    }
}

static void gc_traverse_proto(uint32_t st, uint32_t f)
{
    MEM8(L32(f + 32) + 5) |= 1u;                          /* source */
    uint32_t k = L32(f + 8);
    for (int32_t i = 0; i < (int32_t)L32(f + 40); ++i)
        if (L32(k + 16u * (uint32_t)i) == TSTRING) MEM8(L32(k + 16u * (uint32_t)i + 8) + 5) |= 1u;
    uint32_t names = L32(f + 28);
    for (int32_t i = 0; i < (int32_t)L32(f + 36); ++i) MEM8(L32(names + 4u * (uint32_t)i) + 5) |= 1u;
    uint32_t ps = L32(f + 16);
    for (int32_t i = 0; i < (int32_t)L32(f + 52); ++i) {
        uint32_t p = L32(ps + 4u * (uint32_t)i);
        if (gc_unmarked(p)) gc_really_mark(st, p);
    }
    uint32_t locvars = L32(f + 24);
    for (int32_t i = 0; i < (int32_t)L32(f + 56); ++i) MEM8(L32(locvars + 12u * (uint32_t)i) + 5) |= 1u;
}

/* Returns 0 when it met a gray object it does not know (left on the list for the lifted body). */
static int gc_propagate_native(uint32_t st)
{
    uint32_t o;
    while ((o = MEM32(st)) != 0) {
        switch (MEM8(o + 4)) {
        case TTABLE: MEM32(st) = L32(o + 24); gc_traverse_table(st, o); break;
        case TFUNCTION: MEM32(st) = L32(o + 8); gc_traverse_closure(st, o); break;
        case TTHREAD: {
            MEM32(st) = L32(o + 84);
            uint32_t eax = g_eax, edi = g_edi;
            g_esp -= 4;
            MEM32(g_esp) = 0xDEAD0000u;               /* the lifted ret pops it */
            g_eax = st;
            g_edi = o;
            sub_1014FE70();
            g_eax = eax;
            g_edi = edi;
            break;
        }
        case TPROTO: MEM32(st) = L32(o + 64); gc_traverse_proto(st, o); break;
        default:
            void_log("[lua] gray object %08X of type %u: the lifted mark goes on", o, MEM8(o + 4));
            return 0;
        }
    }
    return 1;
}

/* ---- check mode: the native mark as a simulation over a side table, nothing written */
typedef struct { uint32_t *keys; uint32_t cap, count; } gc_set;

static int gc_set_add(gc_set *s, uint32_t k)
{
    if ((s->count + 1) * 2 > s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 1u << 16, *keys = (uint32_t *)calloc(cap, 4);
        for (uint32_t i = 0; i < s->cap; ++i) if (s->keys[i]) {
            uint32_t j = (s->keys[i] * 2654435761u) & (cap - 1);
            while (keys[j]) j = (j + 1) & (cap - 1);
            keys[j] = s->keys[i];
        }
        free(s->keys);
        s->keys = keys;
        s->cap = cap;
    }
    uint32_t j = (k * 2654435761u) & (s->cap - 1);
    while (s->keys[j]) { if (s->keys[j] == k) return 0; j = (j + 1) & (s->cap - 1); }
    s->keys[j] = k;
    ++s->count;
    return 1;
}

static uint64_t gc_checks, gc_check_failures, gc_check_objects, gc_check_max;

typedef struct { uint32_t *v; uint32_t n, cap; } gc_stack;
static void gc_push(gc_stack *s, uint32_t o)
{
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 4096; s->v = (uint32_t *)realloc(s->v, s->cap * 4); }
    s->v[s->n++] = o;
}

static void gc_sim_visit(gc_set *marked, gc_stack *stack, uint32_t o)
{
    if (!gc_unmarked(o) || !gc_set_add(marked, o)) return;
    uint32_t t = MEM8(o + 4);
    if (t == TUSERDATA) { gc_sim_visit(marked, stack, L32(o + 8)); return; }
    if (t == TTABLE || t == TFUNCTION || t == TTHREAD || t == TPROTO) gc_push(stack, o);
}

static void gc_sim_value(gc_set *marked, gc_stack *stack, uint32_t tobj)
{
    if ((int32_t)L32(tobj) >= TSTRING) gc_sim_visit(marked, stack, L32(tobj + 8));
}

/* What the mark reaches from the gray list (a thread's stack excluded: the lifted
 * traversestack's). Prototype strings are set without being "unmarked" first, as the lifted
 * stringmark does; upvalues are keyed with bit 0 set. */
static void gc_simulate(uint32_t st, gc_set *marked, gc_set *weak)
{
    gc_stack stack = {0};
    for (uint32_t o = MEM32(st); o;) {
        gc_push(&stack, o);
        uint32_t t = MEM8(o + 4);
        o = t == TTABLE ? L32(o + 24) : t == TFUNCTION ? L32(o + 8) : t == TTHREAD ? L32(o + 84) : t == TPROTO ? L32(o + 64) : 0;
    }
    while (stack.n) {
        uint32_t o = stack.v[--stack.n];
        switch (MEM8(o + 4)) {
        case TTABLE: {
            uint32_t mt = L32(o + 8);
            gc_sim_visit(marked, &stack, mt);
            int wk = 0, wv = 0;
            uint32_t tm = (MEM8(mt + 6) & 8u) ? 0 : getstr(mt, L32(L32(st + 16) + 156));
            if (tm && tt_of(tm) == TSTRING) {
                const char *s = (const char *)GPTR(L32(tm + 8) + 16);
                wk = strchr(s, 'k') != NULL;
                wv = strchr(s, 'v') != NULL;
                if (wk || wv) gc_set_add(weak, o);
            }
            if (!wv) for (uint32_t i = 0; i < L32(o + 28); ++i) gc_sim_value(marked, &stack, L32(o + 12) + 16u * i);
            uint32_t node = L32(o + 16);
            for (uint32_t i = 0; i < (1u << MEM8(o + 7)); ++i) {
                uint32_t n = node + 40u * i;
                if (L32(n + 16) == TNIL) continue;
                if (!wk) gc_sim_value(marked, &stack, n);
                if (!wv) gc_sim_value(marked, &stack, n + 16);
            }
            break;
        }
        case TFUNCTION:
            if (MEM8(o + 6)) {
                for (uint32_t i = 0; i < MEM8(o + 7); ++i) gc_sim_value(marked, &stack, o + 16 + 16u * i);
            } else {
                gc_sim_visit(marked, &stack, L32(o + 24));
                gc_sim_visit(marked, &stack, L32(o + 12));
                for (uint32_t i = 0; i < MEM8(o + 7); ++i) {
                    uint32_t u = L32(o + 32 + 4u * i);
                    if (MEM8(u + 5) == 0 && gc_set_add(marked, u | 1u)) gc_sim_value(marked, &stack, u + 16);
                }
            }
            break;
        case TPROTO: {
            gc_set_add(marked, L32(o + 32));
            uint32_t k = L32(o + 8);
            for (int32_t i = 0; i < (int32_t)L32(o + 40); ++i)
                if (L32(k + 16u * (uint32_t)i) == TSTRING) gc_set_add(marked, L32(k + 16u * (uint32_t)i + 8));
            for (int32_t i = 0; i < (int32_t)L32(o + 36); ++i) gc_set_add(marked, L32(L32(o + 28) + 4u * (uint32_t)i));
            for (int32_t i = 0; i < (int32_t)L32(o + 52); ++i) gc_sim_visit(marked, &stack, L32(L32(o + 16) + 4u * (uint32_t)i));
            for (int32_t i = 0; i < (int32_t)L32(o + 56); ++i) gc_set_add(marked, L32(L32(o + 24) + 12u * (uint32_t)i));
            break;
        }
        default: break;
        }
    }
    free(stack.v);
}

static int gc_checking(void)
{
    static int value = -1;
    if (value < 0) {
        char v[92] = "";
        __system_property_get("debug.pk.native", v);
        value = strstr(v, "gccheck") != NULL;
        if (value) void_log("[lua] debug.pk.native=gccheck: the lifted mark runs, checked against the native one");
    }
    return value;
}

int pk_lua_propagatemarks(void)
{
    if (!enabled(GROUP_GC)) return 0;
    uint32_t st = g_ebx;
    if (gc_checking()) {
        gc_set marked = {0}, weak = {0};
        gc_simulate(st, &marked, &weak);
        sub_1014FF50_lifted();                       /* pops the return address */
        uint32_t missing = 0, weak_missing = 0;
        for (uint32_t i = 0; i < marked.cap; ++i) {
            uint32_t k = marked.keys[i];
            if (!k) continue;
            if (k & 1u) { if (MEM8((k & ~1u) + 5) == 0) ++missing; }         /* an upvalue */
            else if (!(MEM8(k + 5) & 0x11u)) ++missing;
        }
        for (uint32_t i = 0; i < weak.cap; ++i) {
            uint32_t h = weak.keys[i];
            if (!h) continue;
            int found = 0;
            for (uint32_t l = 1; l <= 3 && !found; ++l)
                for (uint32_t t = L32(st + 4u * l); t && !found; t = L32(t + 24)) found = t == h;
            weak_missing += !found;
        }
        ++gc_checks;
        gc_check_objects += marked.count;
        if (marked.count > gc_check_max) gc_check_max = marked.count;
        if (missing || weak_missing) ++gc_check_failures;
        if (missing || weak_missing || gc_checks <= 4 || !(gc_checks & 15))
            void_log("[lua] mark check %llu: %u objects simulated, %u not marked by the lifted mark, %u weak tables "
                     "missing; failures %llu, %llu objects checked in all, at most %llu in one",
                     (unsigned long long)gc_checks, marked.count, missing, weak_missing,
                     (unsigned long long)gc_check_failures, (unsigned long long)gc_check_objects,
                     (unsigned long long)gc_check_max);
        free(marked.keys);
        free(weak.keys);
        return 1;
    }
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    int done = gc_propagate_native(st);
    g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    if (!done) return 0;                             /* the lifted body finishes the list */
    g_esp += 4;
    return 1;
}

/* ------------------------------------------------------------ box culling
 * The renderer's box-against-convex-volume tests (SceneRender::RecursiveWalkPortals and the
 * zone and object culling call them per box): 0 outside a plane, 1 crossing one, 2 inside all.
 * __thiscall, [esp+4] = box centre (3 floats), [esp+8] = half extents, retn 8.
 *   0x100AF200: ConvexVolume with up to 16 planes inline (n, d at +0, +12; count at +0x100);
 *   0x100549A0: {Plane **planes, int count}.
 * The x87 body in double: |n|.e and n.c - d, summed in its order (the products of two floats
 * are exact in double, so the sums round as the lifted ones do); a NaN counts as inside. */
static inline uint32_t cull_plane(uint32_t p, const float c[3], const float e[3], uint32_t *r)
{
    float nx = gf(p), ny = gf(p + 4), nz = gf(p + 8), d = gf(p + 12);
    double reach = (double)fabsf(ny) * e[1] + (double)fabsf(nz) * e[2];
    reach += (double)fabsf(nx) * e[0];
    double dist = (double)nz * c[2] + (double)ny * c[1];
    dist += (double)nx * c[0];
    dist -= d;
    if (dist > reach) return 0;
    if (dist > -reach) *r = 1;
    return 1;
}

static inline void cull_args(float c[3], float e[3])
{
    uint32_t cp = L32(g_esp + 4), ep = L32(g_esp + 8);
    c[0] = gf(cp); c[1] = gf(cp + 4); c[2] = gf(cp + 8);
    e[0] = gf(ep); e[1] = gf(ep + 4); e[2] = gf(ep + 8);
}

void sub_100AF200_lifted(void);
void sub_100549A0_lifted(void);
static uint64_t cull_checked, cull_mismatches;

/* check mode: the lifted body decides, the native answer is compared with it */
static void cull_check(void (*lifted)(void), uint32_t native)
{
    lifted();
    ++cull_checked;
    if (g_eax != native && ++cull_mismatches <= 8)
        void_log("[native] box cull mismatch: lifted %u, native %u", g_eax, native);
    if (!(cull_checked & ((1u << 20) - 1)))
        void_log("[native] box culls checked: %llu, mismatches %llu", (unsigned long long)cull_checked,
                 (unsigned long long)cull_mismatches);
}

int pk_cull_box_volume(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t vol = g_ecx;
    int32_t n = (int32_t)L32(vol + 0x100), i = 0;
    uint32_t r = 2;
    if (n > 0) {
        float c[3], e[3];
        cull_args(c, e);
        for (; i < n; ++i)
            if (!cull_plane(vol + 16u * (uint32_t)i, c, e, &r)) { r = 0; break; }
        g_ecx = vol + 4 + 16u * (uint32_t)i;
    }
    if (checking) { g_ecx = vol; cull_check(sub_100AF200_lifted, r); return 1; }
    g_edx = (uint32_t)i;
    g_eax = r;
    g_esp += 12;                                   /* retn 8 */
    return 1;
}

int pk_cull_box_planes(void)
{
    if (!enabled(GROUP_MATH)) return 0;
    uint32_t self = g_ecx;
    int32_t n = (int32_t)L32(self + 4), i = 0;
    uint32_t r = 2;
    if (n > 0) {
        float c[3], e[3];
        cull_args(c, e);
        uint32_t planes = L32(self);
        for (; i < n; ++i)
            if (!cull_plane(L32(planes + 4u * (uint32_t)i), c, e, &r)) { r = 0; break; }
        g_ecx = planes + 4u * (uint32_t)i;
    }
    if (checking) { g_ecx = self; cull_check(sub_100549A0_lifted, r); return 1; }
    g_edx = (uint32_t)i;
    g_eax = r;
    g_esp += 12;
    return 1;
}

/* ---------------------------------------------------------------- physics scope */
/* PhysicsWorld::Tick sub_1019BB70 (thiscall, float dt, ret 4): nothing while byte [this+0x14] is set,
 * sub_101B75F0 when [GEngine+0xF4] == 2, otherwise a jump into sub_101B7150 (lifted inline into Tick)
 * with the world [this+0xC], which runs n = floor(PhysicsFPS * dt + acc) fixed steps of 1/PhysicsFPS
 * through sub_101FF370 (hkWorld simulate), at most 15 (more skips the frame's physics). PhysicsFPS is
 * [[GEngine]+0xD4]+0x150 (Lua SetPhysicsFPS, 30..120, default 45). Measured in combat (2026-11-25):
 * every tick runs exactly one step, also at 6-25 fps (the caller's dt is clamped), so the physics runs
 * slower than real time under load and the catch-up never feeds back. Other steps: PhysicsWorld::WarmUp
 * (Lua PHYSICS.WarmUp, seconds * 60 steps of 1/60 s in one frame; Game.lua runs WarmUp(10) after every
 * single-player level load), UpdatePredictionTick (multiplayer). The scope counts ticks, steps and their
 * time for the bench window (render/pkr_bench.c). */
enum { PH_TICKS, PH_STEPS, PH_TICK_NS, PH_STEP_NS, PH_MAX_STEP_NS, PH_IN_TICKS, PH_UNUSED, PH_HIST, PH_FIELDS = PH_HIST + 6 };
void sub_1019BB70_lifted(void);
void sub_101FF370_lifted(void);
static uint64_t phys_v[PH_FIELDS];

/* out[PH_FIELDS]: ticks, steps, tick ns, step ns, max step ns, steps inside ticks, (unused), steps per tick
 * 0 / 1 / 2 / 3 / 4-7 / 8-15. Steps outside ticks (WarmUp) count in steps but in no tick. */
void pk_phys_stats(uint64_t *out) { memcpy(out, phys_v, sizeof phys_v); }
void pk_phys_reset_max(void) { phys_v[PH_MAX_STEP_NS] = 0; }

int pk_phys_step(void)
{
    uint64_t a = gc_now();
    sub_101FF370_lifted();
    uint64_t ns = gc_now() - a;
    ++phys_v[PH_STEPS];
    phys_v[PH_STEP_NS] += ns;
    if (ns > phys_v[PH_MAX_STEP_NS]) phys_v[PH_MAX_STEP_NS] = ns;
    return 1;
}

int pk_phys_tick(void)
{
    uint64_t s0 = phys_v[PH_STEPS], a = gc_now();
    sub_1019BB70_lifted();
    phys_v[PH_TICK_NS] += gc_now() - a;
    ++phys_v[PH_TICKS];
    uint64_t k = phys_v[PH_STEPS] - s0;
    phys_v[PH_IN_TICKS] += k;
    ++phys_v[PH_HIST + (k < 4 ? k : k < 8 ? 4 : 5)];
    return 1;
}

#ifdef PK_NAN_TRACE
/* ---------------------------------------------------------------- NaN trace
 * build_android.py --nan-trace (tools/nan_trace.py): every lifted x87 float store of a
 * NaN calls this. Each guest VA is logged once, in the order of its first NaN store, with
 * the value (as a double) and the number of NaN stores before it; the first lines in time
 * name the producer. */
#include <stdatomic.h>
static _Atomic unsigned nan_seen[8192];
static _Atomic unsigned nan_logged, nan_total;

void pk_nan_report(unsigned va, double v, int size)
{
    unsigned n = atomic_fetch_add_explicit(&nan_total, 1, memory_order_relaxed);
    /* gen 11: the all-ones payload (float FFFFFFFF / 7FFFFFFF widened, or a double one) is its own
     * class, so a VA that stored a garbage-payload NaN at load is logged again for it. */
    uint64_t vb;
    memcpy(&vb, &v, sizeof vb);
    unsigned key = (vb & 0x7FFFFFFFE0000000ull) == 0x7FFFFFFFE0000000ull ? va ^ 0x80000000u : va;
    unsigned h = (key * 2654435761u) >> 19;
    for (unsigned i = 0; i < 8192; i++) {
        unsigned slot = (h + i) & 8191u;
        unsigned cur = atomic_load_explicit(&nan_seen[slot], memory_order_relaxed);
        if (cur == key) return;
        if (cur != 0) continue;
        if (atomic_compare_exchange_strong(&nan_seen[slot], &cur, key)) break;
        if (cur == key) return;
    }
    unsigned k = atomic_fetch_add_explicit(&nan_logged, 1, memory_order_relaxed);
    if (k >= 600) return;
    uint64_t bits;
    memcpy(&bits, &v, sizeof bits);
    void_log("[nan] #%u va %08X %s %016llx after %u NaN stores", k, va, size == 4 ? "float" : "double",
             (unsigned long long)bits, n);
}

#include "pk_wtrace.inc"

/* Probe (tools/nan_trace.py PROBES) at the rigid-body integrator sub_102060D0, before its first
 * use of the body (0x102060E0): log, once per body, which input is NaN. Fields: +0x60..+0x7C
 * two 4-lane vectors (0x70 is updated as +0x70 += f * +0xE0, f = -(arg * +0x7C)), +0xE0..+0xEC
 * inverse inertia xyz + inverse mass, arg = the float argument [ebp+0xC]. */
void pk_nan_probe(unsigned va, unsigned body, unsigned ret, unsigned argp)
{
    static _Atomic unsigned seen[256];
    static _Atomic unsigned logged;
    static const uint16_t offs[] = {0x60, 0x64, 0x68, 0x6C, 0x70, 0x74, 0x78, 0x7C, 0xE0, 0xE4, 0xE8, 0xEC,
                                    0x80, 0x84, 0x88, 0x8C, 0x90, 0x94, 0x98, 0x9C};
    uint32_t mask = 0;
    for (unsigned i = 0; i < sizeof offs / sizeof offs[0]; i++) {
        uint32_t b = L32(body + offs[i]);
        if ((b & 0x7F800000u) == 0x7F800000u && (b & 0x007FFFFFu)) mask |= 1u << i;
    }
    uint32_t ab = L32(argp);
    int arg_nan = (ab & 0x7F800000u) == 0x7F800000u && (ab & 0x007FFFFFu);
    if (!mask && !arg_nan) return;
    unsigned h = (body * 2654435761u) >> 24;
    for (unsigned i = 0; i < 256; i++) {
        unsigned slot = (h + i) & 255u;
        unsigned cur = atomic_load_explicit(&seen[slot], memory_order_relaxed);
        if (cur == body) return;
        if (cur != 0) continue;
        if (atomic_compare_exchange_strong(&seen[slot], &cur, body)) break;
        if (cur == body) return;
    }
    unsigned k = atomic_fetch_add_explicit(&logged, 1, memory_order_relaxed);
    if (k >= 40) return;
    char buf[400];
    int n = snprintf(buf, sizeof buf, "[nanprobe] #%u %08X body %08X ret %08X arg %08X nan", k, va, body, ret, ab);
    for (unsigned i = 0; i < sizeof offs / sizeof offs[0] && n < (int)sizeof buf - 24; i++)
        if (mask & (1u << i)) n += snprintf(buf + n, sizeof buf - n, " +%X=%08X", offs[i], L32(body + offs[i]));
    if (n < (int)sizeof buf - 60)
        snprintf(buf + n, sizeof buf - n, " | +70..7C %08X %08X %08X %08X", L32(body + 0x70), L32(body + 0x74),
                 L32(body + 0x78), L32(body + 0x7C));
    void_log("%s", buf);
}

/* Probe at the velocity updaters (tools/nan_trace.py PROBES): log, once per (function, body), which
 * input is NaN: body +0x40..+0x5C (linear, angular velocity), +0xC0..+0xDC (force, torque
 * accumulators), p1[0] (dt), p2[0..3] (impulse vector, when p2 is a pointer). */
void pk_nan_probe2(unsigned va, unsigned body, unsigned p1, unsigned p2)
{
    static _Atomic unsigned seen[512];
    static _Atomic unsigned logged;
    uint32_t v[25];
    char name[25][8];
    unsigned m = 0;
    for (unsigned o = 0x40; o < 0x60; o += 4) { v[m] = L32(body + o); snprintf(name[m], 8, "+%X", o); m++; }
    for (unsigned o = 0xC0; o < 0xE0; o += 4) { v[m] = L32(body + o); snprintf(name[m], 8, "+%X", o); m++; }
    if (p1 >= 0x10000u) { v[m] = L32(p1); snprintf(name[m], 8, "dt"); m++; }
    if (p2 >= 0x10000u && p2 < 0xF0000000u)
        for (unsigned i = 0; i < 4; i++) { v[m] = L32(p2 + 4 * i); snprintf(name[m], 8, "imp%u", i); m++; }
    uint32_t mask = 0;
    for (unsigned i = 0; i < m; i++)
        if ((v[i] & 0x7F800000u) == 0x7F800000u && (v[i] & 0x007FFFFFu)) mask |= 1u << i;
    if (!mask) return;
    unsigned key = body ^ (va << 20);
    unsigned h = (key * 2654435761u) >> 23;
    for (unsigned i = 0; i < 512; i++) {
        unsigned slot = (h + i) & 511u;
        unsigned cur = atomic_load_explicit(&seen[slot], memory_order_relaxed);
        if (cur == key) return;
        if (cur != 0) continue;
        if (atomic_compare_exchange_strong(&seen[slot], &cur, key)) break;
        if (cur == key) return;
    }
    unsigned k = atomic_fetch_add_explicit(&logged, 1, memory_order_relaxed);
    if (k >= 60) return;
    char buf[480];
    int n = snprintf(buf, sizeof buf, "[nanprobe2] #%u %08X body %08X p1 %08X p2 %08X nan", k, va, body, p1, p2);
    for (unsigned i = 0; i < m && n < (int)sizeof buf - 24; i++)
        if (mask & (1u << i)) n += snprintf(buf + n, sizeof buf - n, " %s=%08X", name[i], v[i]);
    void_log("%s", buf);
}

/* Probe at the velocity setters (round 4, gen 11; tools/nan_trace.py PROBES): setLinearVelocity
 * vt[18] sub_10205080 and setAngularVelocity vt[19] sub_102050A0 copy v[0..3] to body +0x40 / +0x50.
 * When a lane of v[0..2] is NaN, log the vector, where it lives (vp - guest esp), the caller's
 * esi/edi/ebp, and the host return-address chain from the AArch64 frame records (-mframe-pointer=
 * non-leaf), as offsets into libpainkiller.so: they map to the lifted callers (llvm-symbolizer on
 * the --nan-trace --line-tables twin). The guest stack only holds RECOMP_RETADDR dummies. Logged
 * once per (setter, first two return addresses), at most 60 lines. */
void pk_nan_vprobe(unsigned va, unsigned body, unsigned vp, unsigned esp, unsigned esi, unsigned edi,
                   unsigned ebp)
{
    if (vp < 0x10000u) return;
    uint32_t v[4] = {L32(vp), L32(vp + 4), L32(vp + 8), L32(vp + 12)};
    int nan = 0;
    for (unsigned i = 0; i < 3; i++)
        if ((v[i] & 0x7F800000u) == 0x7F800000u && (v[i] & 0x007FFFFFu)) nan = 1;
    if (!nan) return;
    static _Atomic unsigned events;
    unsigned ev = atomic_fetch_add_explicit(&events, 1, memory_order_relaxed);
    uintptr_t lr[8];
    unsigned depth = pk_trace_frames(__builtin_frame_address(0), lr);
    static _Atomic unsigned seen[512];
    static _Atomic unsigned logged;
    unsigned key = (va << 20) ^ (unsigned)(depth > 1 ? lr[1] : 0) ^ (unsigned)((depth > 2 ? lr[2] : 0) << 7);
    if (!key) key = 1;
    unsigned h = (key * 2654435761u) >> 23;
    for (unsigned i = 0; i < 512; i++) {
        unsigned slot = (h + i) & 511u;
        unsigned cur = atomic_load_explicit(&seen[slot], memory_order_relaxed);
        if (cur == key) return;
        if (cur != 0) continue;
        if (atomic_compare_exchange_strong(&seen[slot], &cur, key)) break;
        if (cur == key) return;
    }
    unsigned k = atomic_fetch_add_explicit(&logged, 1, memory_order_relaxed);
    if (k >= 60) return;
    char chain[220], buf[640];
    pk_trace_chain(chain, sizeof chain, lr, depth);
    snprintf(buf, sizeof buf,
             "[nanvprobe] #%u ev %u %08X body %08X v %08X %08X %08X %08X vp %08X (esp%+d) esi %08X edi %08X "
             "ebp %08X lr %s",
             k, ev, va, body, v[0], v[1], v[2], v[3], vp, (int)(vp - esp), esi, edi, ebp, chain);
    void_log("%s", buf);
}
#endif
