/* The shader library file of the APK (assets/shaders/pkr_shaderlib.bin).
 *
 * tools/build_shaders.py writes it on the PC and tools/build_apk.py packs it;
 * the renderer reads it once, before the device is created; the library is
 * not compiled into libpainkiller.so. What it lacks (a mod's shaders and
 * effects) is translated on the device by the same translator (below). The file is a header
 * (magic, format, the SHA-256 of the Shaders.pak it came from) and twelve
 * sections of packed little-endian records; the record layouts are the
 * struct formats in build_shaders.py. Every offset and range is checked here,
 * so a damaged or foreign file is refused with a log line, not read past. */
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "../host/host.h"
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#define LIB_ASSET "shaders/pkr_shaderlib.bin"
#define LIB_FORMAT 5u

extern uint8_t *void_android_asset_load(const char *name, size_t *size);

enum { S_SHADERS, S_MAPS, S_TEXT, S_SPV, S_BUILTINS, S_VALUES, S_ANNOS, S_PARAMS, S_CONSTS, S_PASSES, S_TECHS, S_EFFECTS,
       S_COUNT };
static const uint32_t record_size[S_COUNT] = { 115, 6, 1, 4, 16, 4, 8, 22, 8, 28, 12, 24 };

pkr_lib pkr_shader_library;

static pthread_once_t load_once = PTHREAD_ONCE_INIT;
static int loaded;

/* ------------------------------------------------------------ reading */
typedef struct reader { const uint8_t *p; } reader;
static uint8_t r8(reader *r) { return *r->p++; }
static uint16_t r16(reader *r) { uint16_t v = (uint16_t)(r->p[0] | r->p[1] << 8); r->p += 2; return v; }
static uint32_t r32(reader *r) { uint32_t v = (uint32_t)r->p[0] | (uint32_t)r->p[1] << 8 | (uint32_t)r->p[2] << 16 | (uint32_t)r->p[3] << 24; r->p += 4; return v; }
static uint64_t r64(reader *r) { uint64_t lo = r32(r); return lo | (uint64_t)r32(r) << 32; }

typedef struct lib_file {
    const uint8_t *data;
    size_t size;
    uint32_t offset[S_COUNT], count[S_COUNT];
    uint32_t text_size;
    const char *text;
    int bad;
} lib_file;

/* A string of the text pool; NULL for the "none" offset, "" (and bad) when out of range. */
static const char *text_at(lib_file *f, uint32_t at, int allow_none)
{
    if (at == 0xFFFFFFFFu && allow_none) return NULL;
    if (at >= f->text_size) { f->bad = 1; return ""; }
    return f->text + at;
}

static int parse(lib_file *f, pkr_lib *lib)
{
    if (f->size < 48 + 12 * S_COUNT || memcmp(f->data, "PKSHLIB", 8)) { PKR_LOG("shader library: not a library file"); return 0; }
    reader h = { f->data + 8 };
    uint32_t format = r32(&h), sections = r32(&h);
    if (format != LIB_FORMAT || sections != S_COUNT) {
        PKR_LOG("shader library: format %u with %u sections, this build reads format %u", format, sections, LIB_FORMAT);
        return 0;
    }
    char pak[17];
    for (int i = 0; i < 8; ++i) snprintf(pak + 2 * i, 3, "%02x", f->data[16 + i]);
    h.p = f->data + 48;
    for (int s = 0; s < S_COUNT; ++s) {
        uint32_t offset = r32(&h), count = r32(&h), bytes = r32(&h);
        if ((uint64_t)offset + bytes > f->size || (uint64_t)count * record_size[s] != bytes || (offset & 3)) {
            PKR_LOG("shader library: section %d is damaged", s);
            return 0;
        }
        f->offset[s] = offset;
        f->count[s] = count;
    }
    f->text = (const char *)f->data + f->offset[S_TEXT];
    f->text_size = f->count[S_TEXT];
    if (!f->text_size || f->text[f->text_size - 1]) { PKR_LOG("shader library: the text pool is damaged"); return 0; }
    uint32_t words = f->count[S_SPV], maps = f->count[S_MAPS], values = f->count[S_VALUES];
    uint32_t annos = f->count[S_ANNOS], params = f->count[S_PARAMS], consts = f->count[S_CONSTS];
    uint32_t passes = f->count[S_PASSES], techs = f->count[S_TECHS], shaders = f->count[S_SHADERS];

    pkr_lib_shader *sh = (pkr_lib_shader *)calloc(shaders + 1, sizeof *sh);
    reader r = { f->data + f->offset[S_SHADERS] };
    for (uint32_t i = 0; i < shaders; ++i) {
        pkr_lib_shader *s = &sh[i];
        s->hash = r64(&r); s->size = r32(&r);
        s->pixel = r8(&r); s->major = r8(&r); s->minor = r8(&r); s->writes_fog = r8(&r);
        s->glsl = r32(&r); s->spv = r32(&r); s->spv_words = r32(&r);
        s->attr_count = r8(&r);
        memcpy(s->attr_usage, r.p, 16); r.p += 16;
        memcpy(s->attr_index, r.p, 16); r.p += 16;
        s->input_mask = r16(&r); s->samplers = r16(&r); s->sampler_types = r32(&r);
        s->ps_colors = r8(&r); s->ps_tex = r8(&r); s->ps_fog = r8(&r);
        s->f_total = r16(&r); s->i_total = r16(&r); s->b_total = r16(&r);
        s->map_first = r16(&r); s->fmap_count = r16(&r); s->imap_count = r16(&r); s->bmap_count = r16(&r);
        s->texbem_count = r8(&r);
        memcpy(s->texbem_stage, r.p, 8); r.p += 8;
        for (int k = 0; k < 8; ++k) s->texbem_dst[k] = r16(&r);
        s->name = text_at(f, r32(&r), 0);
        if (s->glsl >= f->text_size || (uint64_t)s->spv + s->spv_words > words || s->attr_count > 16 || s->texbem_count > 8 ||
            (uint32_t)s->map_first + s->fmap_count + s->imap_count + s->bmap_count > maps) f->bad = 1;
    }
    pkr_lib_map *mp = (pkr_lib_map *)calloc(maps + 1, sizeof *mp);
    r.p = f->data + f->offset[S_MAPS];
    for (uint32_t i = 0; i < maps; ++i) { mp[i].dst = r16(&r); mp[i].reg = r16(&r); mp[i].count = r16(&r); }
    pkr_lib_builtin *bi = (pkr_lib_builtin *)calloc(PKR_BUILTIN_COUNT, sizeof *bi);
    if (f->count[S_BUILTINS] != PKR_BUILTIN_COUNT) f->bad = 1;
    r.p = f->data + f->offset[S_BUILTINS];
    for (uint32_t i = 0; i < f->count[S_BUILTINS] && i < PKR_BUILTIN_COUNT; ++i) {
        bi[i].name = text_at(f, r32(&r), 0);
        bi[i].gles = r32(&r); bi[i].spv = r32(&r); bi[i].spv_words = r32(&r);
        if ((bi[i].gles != 0xFFFFFFFFu && bi[i].gles >= f->text_size) || (uint64_t)bi[i].spv + bi[i].spv_words > words) f->bad = 1;
    }
    pkr_lib_anno *an = (pkr_lib_anno *)calloc(annos + 1, sizeof *an);
    r.p = f->data + f->offset[S_ANNOS];
    for (uint32_t i = 0; i < annos; ++i) { an[i].name = text_at(f, r32(&r), 0); an[i].string = text_at(f, r32(&r), 1); }
    pkr_lib_param *pa = (pkr_lib_param *)calloc(params + 1, sizeof *pa);
    r.p = f->data + f->offset[S_PARAMS];
    for (uint32_t i = 0; i < params; ++i) {
        pkr_lib_param *p = &pa[i];
        p->name = text_at(f, r32(&r), 0);
        p->cls = r8(&r); p->type = r8(&r); p->rows = r8(&r); p->columns = r8(&r);
        p->elements = r16(&r); p->bytes = r32(&r); p->value = r32(&r);
        p->anno_first = r16(&r); p->anno_count = r16(&r);
        if ((p->cls <= 3 && (uint64_t)p->value + p->bytes / 4 > values) || (uint32_t)p->anno_first + p->anno_count > annos) f->bad = 1;
    }
    pkr_lib_const *co = (pkr_lib_const *)calloc(consts + 1, sizeof *co);
    r.p = f->data + f->offset[S_CONSTS];
    for (uint32_t i = 0; i < consts; ++i) {
        co[i].param = r16(&r); co[i].set = r8(&r); co[i].cls = r8(&r); co[i].index = r16(&r); co[i].count = r16(&r);
    }
    pkr_lib_pass *ps = (pkr_lib_pass *)calloc(passes + 1, sizeof *ps);
    r.p = f->data + f->offset[S_PASSES];
    for (uint32_t i = 0; i < passes; ++i) {
        pkr_lib_pass *p = &ps[i];
        p->name = text_at(f, r32(&r), 0);
        p->vs = (int16_t)r16(&r); p->ps = (int16_t)r16(&r);
        p->vs_off = r32(&r); p->ps_off = r32(&r);
        p->vs_first = r16(&r); p->vs_count = r16(&r); p->ps_first = r16(&r); p->ps_count = r16(&r);
        p->anno_first = r16(&r); p->anno_count = r16(&r);
        if (p->vs >= (int)shaders || p->ps >= (int)shaders || (uint32_t)p->vs_first + p->vs_count > consts ||
            (uint32_t)p->ps_first + p->ps_count > consts || (uint32_t)p->anno_first + p->anno_count > annos) f->bad = 1;
    }
    pkr_lib_technique *te = (pkr_lib_technique *)calloc(techs + 1, sizeof *te);
    r.p = f->data + f->offset[S_TECHS];
    for (uint32_t i = 0; i < techs; ++i) {
        pkr_lib_technique *t = &te[i];
        t->name = text_at(f, r32(&r), 0);
        t->pass_first = r16(&r); t->pass_count = r16(&r); t->anno_first = r16(&r); t->anno_count = r16(&r);
        if ((uint32_t)t->pass_first + t->pass_count > passes || (uint32_t)t->anno_first + t->anno_count > annos) f->bad = 1;
    }
    pkr_lib_effect *ef = (pkr_lib_effect *)calloc(f->count[S_EFFECTS] + 1, sizeof *ef);
    r.p = f->data + f->offset[S_EFFECTS];
    for (uint32_t i = 0; i < f->count[S_EFFECTS]; ++i) {
        pkr_lib_effect *e = &ef[i];
        e->hash = r64(&r); e->size = r32(&r); e->file = text_at(f, r32(&r), 0);
        e->param_first = r16(&r); e->param_count = r16(&r); e->tech_first = r16(&r); e->tech_count = r16(&r);
        if ((uint32_t)e->param_first + e->param_count > params || (uint32_t)e->tech_first + e->tech_count > techs) f->bad = 1;
    }
    for (uint32_t i = 0; i < consts; ++i) if (co[i].param >= params) f->bad = 1;
    if (f->bad) { PKR_LOG("shader library: a record points outside the file"); return 0; }
    lib->shaders = sh; lib->shader_count = shaders;
    lib->maps = mp;
    lib->text = f->text;
    lib->spv = (const uint32_t *)(f->data + f->offset[S_SPV]);
    lib->builtins = bi;
    lib->values = (const uint32_t *)(f->data + f->offset[S_VALUES]);
    lib->annos = an; lib->params = pa; lib->consts = co; lib->passes = ps; lib->techniques = te;
    lib->effects = ef; lib->effect_count = f->count[S_EFFECTS];
    for (uint32_t i = 0; i < shaders; ++i) {
        sh[i].text = f->text + sh[i].glsl;
        sh[i].maps = mp + sh[i].map_first;
        sh[i].spirv = lib->spv + sh[i].spv;
    }
    PKR_LOG("shader library %s from the APK: %u bytes, %u shaders, %u effects, %u techniques, built from Shaders.pak %s...",
        LIB_ASSET, (unsigned)f->size, shaders, f->count[S_EFFECTS], techs, pak);
    return 1;
}

static void load(void)
{
    lib_file f;
    memset(&f, 0, sizeof f);
    uint8_t *data = void_android_asset_load(LIB_ASSET, &f.size);
    if (!data) { PKR_LOG("shader library %s is missing from the APK", LIB_ASSET); return; }
    f.data = data;
    /* The text pool and the SPIR-V stay in this buffer for the process's lifetime. */
    if (parse(&f, &pkr_shader_library)) loaded = 1;
    else free(data);
}

int pkr_lib_load(void)
{
    pthread_once(&load_once, load);
    return loaded;
}

uint64_t pkr_fnv64(const void *data, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* ------------------------------------------------- run-time translation
 * A shader or effect the library does not have (a mod, another edition) is
 * translated here, on the device, by the same code the build uses
 * (pkr_translate.c). OpenGL ES compiles the text as it does the library's;
 * Vulkan compiles it to SPIR-V on first use (pkr_vulkan.c, glslang, cached on
 * disk). Entries are kept for the process's lifetime, found by hash. */
#include "pkr_translate.h"
#include <sys/system_properties.h>

typedef struct rt_shader {
    pkr_lib_shader lib;                /* first: the entry callers see */
    uint32_t targets;
    pkr_translation_symbol *symbols;   /* the CTAB, for effects */
    int symbol_count;
    struct rt_shader *next;
} rt_shader;

static rt_shader *rt_shaders;
static pthread_mutex_t rt_lock = PTHREAD_MUTEX_INITIALIZER;

/* debug.pk.shaderlib=runtime: translate every game shader and effect on the
 * device, as for a mod (checks the run-time path against the library). */
static int runtime_only(void)
{
    static int value = -1;
    if (value < 0) {
        char v[92] = "";
        __system_property_get("debug.pk.shaderlib", v);
        value = !strcmp(v, "runtime");
        if (value) PKR_LOG("debug.pk.shaderlib=runtime: the library's game shaders and effects are translated on the device");
    }
    return value;
}

static const pkr_lib_shader *library_entry(int pixel, uint64_t h, uint32_t size)
{
    for (uint32_t i = 0; i < pkr_shader_library.shader_count; ++i) {
        const pkr_lib_shader *s = &pkr_shader_library.shaders[i];
        if (s->hash == h && s->size == size && s->pixel == (pixel != 0)) return s;
    }
    return NULL;
}

static rt_shader *runtime_entry(int pixel, const uint8_t *code, uint32_t size, uint64_t h,
                                uint32_t targets, const char *origin)
{
    pthread_mutex_lock(&rt_lock);
    for (rt_shader *r = rt_shaders; r; r = r->next)
        if (r->lib.hash == h && r->lib.size == size && r->lib.pixel == (pixel != 0) && r->targets == targets) {
            pthread_mutex_unlock(&rt_lock);
            return r;
        }
    pthread_mutex_unlock(&rt_lock);
    uint64_t start = pkr_now_ns();
    pkr_translation t;
    char error[512];
    int ok = targets ? pkr_translate_sampler_variant(code, size, targets, &t, error, sizeof error)
                     : pkr_translate(pixel, code, size, &t, error, sizeof error);
    if (!ok) {
        PKR_LOG("%s shader %016llx (%u bytes) cannot be translated: %s", pixel ? "pixel" : "vertex", (unsigned long long)h, size, error);
        return NULL;
    }
    rt_shader *r = (rt_shader *)calloc(1, sizeof *r);
    r->targets = targets;
    pkr_lib_shader *s = &r->lib;
    s->hash = h; s->size = size; s->pixel = (uint8_t)(pixel != 0);
    s->major = (uint8_t)t.major; s->minor = (uint8_t)t.minor; s->writes_fog = (uint8_t)t.writes_fog;
    s->attr_count = (uint8_t)t.attribute_count;
    for (int a = 0; a < t.attribute_count; ++a) { s->attr_usage[a] = (uint8_t)t.attributes[a][0]; s->attr_index[a] = (uint8_t)t.attributes[a][1]; }
    s->input_mask = (uint16_t)t.input_mask;
    for (int k = 0; k < t.sampler_count; ++k) {
        int reg = t.samplers[k][0];
        if (reg < 0 || reg >= 16) continue;
        s->samplers |= (uint16_t)(1u << reg);
        s->sampler_types |= (uint32_t)t.samplers[k][1] << (2 * reg);
    }
    s->ps_colors = (uint8_t)t.ps_colors; s->ps_tex = (uint8_t)t.ps_tex; s->ps_fog = (uint8_t)t.ps_fog;
    s->f_total = (uint16_t)t.f_total; s->i_total = (uint16_t)t.i_total; s->b_total = (uint16_t)t.b_total;
    s->fmap_count = (uint16_t)t.map_count[0]; s->imap_count = (uint16_t)t.map_count[1]; s->bmap_count = (uint16_t)t.map_count[2];
    pkr_lib_map *maps = (pkr_lib_map *)calloc((size_t)(t.map_count[0] + t.map_count[1] + t.map_count[2]) + 1, sizeof *maps);
    int n = 0;
    for (int set = 0; set < 3; ++set)
        for (int k = 0; k < t.map_count[set]; ++k, ++n) {
            maps[n].dst = (uint16_t)t.map[set][k][0]; maps[n].reg = (uint16_t)t.map[set][k][1]; maps[n].count = (uint16_t)t.map[set][k][2];
        }
    s->maps = maps;
    s->texbem_count = (uint8_t)t.texbem_count;
    for (int k = 0; k < t.texbem_count; ++k) { s->texbem_stage[k] = (uint8_t)t.texbem[k][0]; s->texbem_dst[k] = (uint16_t)t.texbem[k][1]; }
    char *name = (char *)malloc(96);
    snprintf(name, 96, "%s (run time)", origin);
    s->name = name;
    s->text = t.glsl;                  /* kept */
    s->runtime = 1;
    r->symbols = t.symbols;
    r->symbol_count = t.symbol_count;
    t.glsl = NULL; t.symbols = NULL; t.symbol_count = 0;
    pkr_translation_free(&t);
    pthread_mutex_lock(&rt_lock);
    r->next = rt_shaders;
    rt_shaders = r;
    pthread_mutex_unlock(&rt_lock);
    PKR_LOG("%s shader %016llx (%s, %u.%u) translated on the device in %.1f ms", pixel ? "pixel" : "vertex",
        (unsigned long long)h, origin, s->major, s->minor, (double)(pkr_now_ns() - start) / 1e6);
    return r;
}

const pkr_lib_shader *pkr_lib_shader_for(int pixel, const uint8_t *code, uint32_t size)
{
    if (!pkr_lib_load()) return NULL;
    uint64_t h = pkr_fnv64(code, size);
    const pkr_lib_shader *s = runtime_only() ? NULL : library_entry(pixel, h, size);
    if (s) return s;
    rt_shader *r = runtime_entry(pixel, code, size, h, 0, "not in the library");
    return r ? &r->lib : NULL;
}

const pkr_lib_shader *pkr_lib_sampler_variant(const pkr_lib_shader *base, const uint8_t *code, uint32_t targets)
{
    rt_shader *r = runtime_entry(1, code, base->size, base->hash, targets, base->name);
    return r ? &r->lib : NULL;
}

/* ----------------------------------------------------- run-time effects */
typedef struct fx_reader {
    const uint8_t *data;
    uint32_t size, ptr, va;
    int bad;
} fx_reader;

static uint32_t fx_u32(fx_reader *r, uint32_t at)
{
    if ((uint64_t)at + 4 > r->size) { r->bad = 1; return 0; }
    const uint8_t *p = r->data + at;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t fx_take(fx_reader *r) { uint32_t v = fx_u32(r, r->ptr); r->ptr += 4; return v; }

/* A NUL-terminated copy of a length-prefixed string at base + offset. */
static char *fx_string(fx_reader *r, uint32_t offset)
{
    uint32_t n = fx_u32(r, 8 + offset);
    if (r->bad || (uint64_t)8 + offset + 4 + n > r->size) { r->bad = 1; return strdup(""); }
    char *s = (char *)malloc(n + 1);
    memcpy(s, r->data + 8 + offset + 4, n);
    s[n] = 0;
    return s;
}

typedef struct fx_value {
    uint32_t type, cls, elements, rows, columns;
    char *name;
    uint32_t value_at, value_count;    /* numeric values: words at base + valoffset */
    uint32_t object;                   /* first object index (strings, shaders) */
} fx_value;

static void fx_read_value(fx_reader *r, uint32_t typeoffset, uint32_t valoffset, fx_value *v)
{
    uint32_t t = 8 + typeoffset;
    memset(v, 0, sizeof *v);
    v->type = fx_u32(r, t); v->cls = fx_u32(r, t + 4);
    v->name = fx_string(r, fx_u32(r, t + 8));
    v->elements = fx_u32(r, t + 16);
    if (v->cls <= 3) {
        v->columns = fx_u32(r, t + 20); v->rows = fx_u32(r, t + 24);
        v->value_count = v->rows * v->columns * (v->elements ? v->elements : 1);
        v->value_at = 8 + valoffset;
        if ((uint64_t)v->value_at + 4ull * v->value_count > r->size) r->bad = 1;
    } else if (v->cls == 4) {
        if (!(v->type >= 10 && v->type <= 14)) v->object = fx_u32(r, 8 + valoffset);
    } else r->bad = 1;                 /* structs: not handled */
}

typedef struct fx_state { uint32_t type; fx_value value; } fx_state;
typedef struct fx_pass { char *name; fx_value *annos; uint32_t anno_count; fx_state *states; uint32_t state_count; } fx_pass;
typedef struct fx_tech { char *name; fx_value *annos; uint32_t anno_count; fx_pass *passes; uint32_t pass_count; } fx_tech;
typedef struct fx_param { fx_value value; fx_value *annos; uint32_t anno_count; } fx_param;

static fx_value *fx_annos(fx_reader *r, uint32_t count)
{
    if (count > 256) { r->bad = 1; return NULL; }
    fx_value *a = (fx_value *)calloc(count + 1, sizeof *a);
    for (uint32_t i = 0; i < count && !r->bad; ++i) {
        uint32_t typeoffset = fx_take(r), valoffset = fx_take(r);
        fx_read_value(r, typeoffset, valoffset, &a[i]);
    }
    return a;
}

/* Builds an effect definition of the .fxo at guest `va`, its shaders
 * translated on the device. Memory of a definition is kept (effects load once). */
static pkr_effect_def *runtime_effect(uint32_t va, uint32_t size)
{
    fx_reader rd = { (const uint8_t *)GPTR(va), size, 0, va, 0 };
    fx_reader *r = &rd;
    if (fx_u32(r, 0) != 0xFEFF0901u) return NULL;
    r->ptr = 8 + fx_u32(r, 4);
    uint32_t nparams = fx_take(r), ntechs = fx_take(r);
    fx_take(r);
    uint32_t nobjects = fx_take(r);
    if (nparams > 4096 || ntechs > 1024 || nobjects > 65536 || r->bad) return NULL;
    fx_param *params = (fx_param *)calloc(nparams + 1, sizeof *params);
    for (uint32_t i = 0; i < nparams && !r->bad; ++i) {
        uint32_t typeoffset = fx_take(r), valoffset = fx_take(r);
        fx_take(r);
        uint32_t nannos = fx_take(r);
        params[i].annos = fx_annos(r, nannos);
        params[i].anno_count = nannos;
        fx_read_value(r, typeoffset, valoffset, &params[i].value);
    }
    fx_tech *techs = (fx_tech *)calloc(ntechs + 1, sizeof *techs);
    for (uint32_t t = 0; t < ntechs && !r->bad; ++t) {
        techs[t].name = fx_string(r, fx_take(r));
        uint32_t nannos = fx_take(r), npasses = fx_take(r);
        if (npasses > 64) { r->bad = 1; break; }
        techs[t].annos = fx_annos(r, nannos); techs[t].anno_count = nannos;
        techs[t].passes = (fx_pass *)calloc(npasses + 1, sizeof(fx_pass));
        techs[t].pass_count = npasses;
        for (uint32_t p = 0; p < npasses && !r->bad; ++p) {
            fx_pass *ps = &techs[t].passes[p];
            ps->name = fx_string(r, fx_take(r));
            uint32_t pannos = fx_take(r), nstates = fx_take(r);
            if (nstates > 256) { r->bad = 1; break; }
            ps->annos = fx_annos(r, pannos); ps->anno_count = pannos;
            ps->states = (fx_state *)calloc(nstates + 1, sizeof(fx_state));
            ps->state_count = nstates;
            for (uint32_t k = 0; k < nstates && !r->bad; ++k) {
                ps->states[k].type = fx_take(r);
                fx_take(r);
                uint32_t typeoffset = fx_take(r), valoffset = fx_take(r);
                fx_read_value(r, typeoffset, valoffset, &ps->states[k].value);
            }
        }
    }
    uint32_t *obj_at = (uint32_t *)calloc(nobjects + 1, sizeof *obj_at), *obj_len = (uint32_t *)calloc(nobjects + 1, sizeof *obj_len);
    uint32_t nsmall = fx_take(r), nlarge = fx_take(r);
    for (uint32_t i = 0; i < nsmall && !r->bad; ++i) {
        uint32_t index = fx_take(r), length = fx_take(r);
        if (index < nobjects) { obj_at[index] = r->ptr; obj_len[index] = length; }
        r->ptr += (length + 3) & ~3u;
    }
    for (uint32_t i = 0; i < nlarge && !r->bad; ++i) {
        uint32_t tech = fx_take(r), index = fx_take(r);
        fx_take(r);
        uint32_t state = fx_take(r), otype = fx_take(r), length = fx_take(r);
        if (otype == 2 || tech >= ntechs || index >= techs[tech].pass_count || state >= techs[tech].passes[index].state_count) {
            r->bad = 1;                /* standalone preshaders, sampler-state objects: not handled */
            break;
        }
        uint32_t obj = techs[tech].passes[index].states[state].value.object;
        if (obj < nobjects) { obj_at[obj] = r->ptr; obj_len[obj] = length; }
        r->ptr += (length + 3) & ~3u;
    }
    if (r->bad || r->ptr > size) {
        PKR_LOG("effect of %u bytes: the fx_2_0 container could not be read", size);
        return NULL;                   /* the parse arrays are left: a damaged mod file, once */
    }
    /* ---- the definition: the same records the build writes */
    pkr_effect_def *def = (pkr_effect_def *)calloc(1, sizeof *def);
    uint32_t total_annos = 0, total_passes = 0, total_values = 0;
    for (uint32_t i = 0; i < nparams; ++i) { total_annos += params[i].anno_count; total_values += params[i].value.value_count; }
    for (uint32_t t = 0; t < ntechs; ++t) {
        total_annos += techs[t].anno_count;
        total_passes += techs[t].pass_count;
        for (uint32_t p = 0; p < techs[t].pass_count; ++p) total_annos += techs[t].passes[p].anno_count;
    }
    pkr_lib_anno *annos = (pkr_lib_anno *)calloc(total_annos + 1, sizeof *annos);
    pkr_lib_param *lparams = (pkr_lib_param *)calloc(nparams + 1, sizeof *lparams);
    pkr_lib_technique *ltechs = (pkr_lib_technique *)calloc(ntechs + 1, sizeof *ltechs);
    pkr_lib_pass *lpasses = (pkr_lib_pass *)calloc(total_passes + 1, sizeof *lpasses);
    uint32_t *values = (uint32_t *)calloc(total_values + 1, 4);
    const pkr_lib_shader **shaders = (const pkr_lib_shader **)calloc(2 * total_passes + 1, sizeof *shaders);
    uint32_t const_cap = 64, const_count = 0, anno_n = 0, value_n = 0, shader_n = 0;
    pkr_lib_const *consts = (pkr_lib_const *)calloc(const_cap, sizeof *consts);
#define ADD_ANNOS(list, count, first_out) do { (first_out) = (uint16_t)anno_n; \
        for (uint32_t a_ = 0; a_ < (count); ++a_, ++anno_n) { annos[anno_n].name = (list)[a_].name; \
            annos[anno_n].string = NULL; \
            if ((list)[a_].cls == 4 && (list)[a_].type == 4 && (list)[a_].object < nobjects && obj_len[(list)[a_].object]) \
                annos[anno_n].string = strndup((const char *)rd.data + obj_at[(list)[a_].object], obj_len[(list)[a_].object]); } } while (0)
    for (uint32_t i = 0; i < nparams; ++i) {
        pkr_lib_param *p = &lparams[i];
        const fx_value *v = &params[i].value;
        p->name = v->name; p->cls = (uint8_t)v->cls; p->type = (uint8_t)v->type; p->rows = (uint8_t)v->rows;
        p->columns = (uint8_t)v->columns; p->elements = (uint16_t)v->elements;
        p->bytes = v->cls <= 3 ? 4 * v->value_count : 4 * (v->elements ? v->elements : 1);
        p->value = value_n;
        for (uint32_t k = 0; k < v->value_count; ++k) values[value_n++] = fx_u32(r, v->value_at + 4 * k);
        ADD_ANNOS(params[i].annos, params[i].anno_count, p->anno_first);
        p->anno_count = (uint16_t)params[i].anno_count;
    }
    uint32_t pass_n = 0;
    for (uint32_t t = 0; t < ntechs; ++t) {
        pkr_lib_technique *lt = &ltechs[t];
        lt->name = techs[t].name;
        lt->pass_first = (uint16_t)pass_n;
        lt->pass_count = (uint16_t)techs[t].pass_count;
        ADD_ANNOS(techs[t].annos, techs[t].anno_count, lt->anno_first);
        lt->anno_count = (uint16_t)techs[t].anno_count;
        for (uint32_t p = 0; p < techs[t].pass_count; ++p, ++pass_n) {
            fx_pass *ps = &techs[t].passes[p];
            pkr_lib_pass *lp = &lpasses[pass_n];
            lp->name = ps->name;
            lp->vs = lp->ps = -1;
            ADD_ANNOS(ps->annos, ps->anno_count, lp->anno_first);
            lp->anno_count = (uint16_t)ps->anno_count;
            for (int stage = 0; stage < 2; ++stage) {
                uint32_t want = stage ? 147u : 146u;
                uint16_t first = (uint16_t)const_count;
                for (uint32_t k = 0; k < ps->state_count; ++k) {
                    if (ps->states[k].type != want) continue;
                    uint32_t obj = ps->states[k].value.object;
                    if (obj >= nobjects || !obj_len[obj]) continue;
                    uint32_t code = va + obj_at[obj];
                    uint32_t bytes = pkr_bytecode_size(code);
                    if (!bytes) continue;
                    char origin[80];
                    snprintf(origin, sizeof origin, "effect technique %s", techs[t].name);
                    rt_shader *rs = runtime_entry(stage, (const uint8_t *)GPTR(code), bytes, pkr_fnv64(GPTR(code), bytes), 0, origin);
                    if (!rs) continue;
                    shaders[shader_n] = &rs->lib;
                    if (stage) { lp->ps = (int16_t)shader_n; lp->ps_off = obj_at[obj]; }
                    else { lp->vs = (int16_t)shader_n; lp->vs_off = obj_at[obj]; }
                    ++shader_n;
                    for (int c = 0; c < rs->symbol_count; ++c) {
                        const pkr_translation_symbol *sym = &rs->symbols[c];
                        if (sym->set == 3) continue;        /* samplers: textures come from the engine's stages */
                        uint32_t pi = 0;
                        while (pi < nparams && strcmp(lparams[pi].name, sym->name)) ++pi;
                        if (pi == nparams) { PKR_LOG("effect technique %s: constant %s has no parameter", techs[t].name, sym->name); continue; }
                        if (const_count == const_cap) { const_cap *= 2; consts = (pkr_lib_const *)realloc(consts, const_cap * sizeof *consts); }
                        pkr_lib_const *lc = &consts[const_count++];
                        lc->param = (uint16_t)pi; lc->set = (uint8_t)sym->set; lc->cls = (uint8_t)sym->cls;
                        lc->index = (uint16_t)sym->index; lc->count = (uint16_t)sym->count;
                    }
                }
                if (stage) { lp->ps_first = first; lp->ps_count = (uint16_t)(const_count - first); }
                else { lp->vs_first = first; lp->vs_count = (uint16_t)(const_count - first); }
            }
        }
    }
#undef ADD_ANNOS
    def->runtime = 1;
    def->file = "(run time)";
    def->param_count = nparams; def->tech_count = ntechs;
    def->params = lparams; def->techs = ltechs; def->passes = lpasses; def->consts = consts;
    def->annos = annos; def->values = values; def->shaders = shaders; def->shader_count = shader_n;
    free(obj_at);
    free(obj_len);
    return def;
}

typedef struct def_entry { uint64_t hash; uint32_t size; pkr_effect_def *def; struct def_entry *next; } def_entry;
static def_entry *defs;

const pkr_effect_def *pkr_lib_effect_for(uint32_t data, uint32_t size)
{
    if (!pkr_lib_load() || !data || !size || !void_vm_readable(data, size)) return NULL;
    uint64_t h = pkr_fnv64(GPTR(data), size);
    pthread_mutex_lock(&rt_lock);
    for (def_entry *d = defs; d; d = d->next)
        if (d->hash == h && d->size == size) { pthread_mutex_unlock(&rt_lock); return d->def; }
    pthread_mutex_unlock(&rt_lock);
    pkr_effect_def *def = NULL;
    const pkr_lib *L = &pkr_shader_library;
    for (uint32_t i = 0; i < L->effect_count && !runtime_only(); ++i) {
        const pkr_lib_effect *e = &L->effects[i];
        if (e->hash != h || e->size != size) continue;
        static const pkr_lib_shader **all;
        if (!all) {
            all = (const pkr_lib_shader **)calloc(L->shader_count + 1, sizeof *all);
            for (uint32_t k = 0; k < L->shader_count; ++k) all[k] = &L->shaders[k];
        }
        def = (pkr_effect_def *)calloc(1, sizeof *def);
        def->file = e->file;
        def->param_count = e->param_count; def->tech_count = e->tech_count;
        def->params = L->params + e->param_first; def->techs = L->techniques + e->tech_first;
        def->passes = L->passes; def->consts = L->consts; def->annos = L->annos; def->values = L->values;
        def->shaders = all; def->shader_count = L->shader_count;
        break;
    }
    if (!def) {
        uint64_t start = pkr_now_ns();
        def = runtime_effect(data, size);
        if (def) PKR_LOG("effect %016llx (%u bytes, %u techniques) is not in the library: read and translated on the device in %.1f ms",
            (unsigned long long)h, size, def->tech_count, (double)(pkr_now_ns() - start) / 1e6);
    }
    if (!def) return NULL;
    def_entry *d = (def_entry *)calloc(1, sizeof *d);
    d->hash = h; d->size = size; d->def = def;
    pthread_mutex_lock(&rt_lock);
    d->next = defs;
    defs = d;
    pthread_mutex_unlock(&rt_lock);
    return def;
}

void pkr_lib_forget_modules(void)
{
    pkr_lib_shader *lib = (pkr_lib_shader *)pkr_shader_library.shaders;
    for (uint32_t i = 0; lib && i < pkr_shader_library.shader_count; ++i) lib[i].backend_module = 0;
    pthread_mutex_lock(&rt_lock);
    for (rt_shader *r = rt_shaders; r; r = r->next) r->lib.backend_module = 0;
    pthread_mutex_unlock(&rt_lock);
}
