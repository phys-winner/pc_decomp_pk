/* The engine's D3DX effects, run natively.
 *
 * D3Dev's CreateEffect (slot 39) called the statically linked D3DXCreateEffect
 * and wrapped the result in an 8-byte object whose 14 small methods (vtable
 * 0x190ED224, kept lifted) call 13 methods of ID3DXEffect. The slot is native
 * now and wraps an effect of this file: the library's description of the .fxo
 * (tools/build_shaders.py read the fx_2_0 container on the PC), and the
 * ID3DXEffect is a COM object of this file. No D3DX code runs, no Direct3D 9
 * device exists, and the passes' shaders are library programs.
 *
 * The semantics are D3DX's where the engine can see them: handles are guest
 * pointers (a name works where D3DX takes one), SetValue copies the
 * parameter's bytes, BeginPass sets the pass's shaders and uploads every
 * constant of their tables from the parameters: matrices transposed when the
 * constant's class (column-major in Painkiller's shaders) differs from the
 * parameter's (row-major), only the components a parameter has written. */
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "../host/host.h"
#include "../host/com.h"
#include <stdlib.h>

#define S_OK_ 0u
#define S_FALSE_ 1u
#define E_FAIL_ 0x80004005u
#define D3DERR_INVALIDCALL_ 0x8876086Cu

typedef struct fx_effect {
    void_com_object com;
    const pkr_effect_def *lib;       /* NULL: an effect that cannot be read, without techniques */
    uint32_t data;                   /* guest copy of the .fxo (the passes' shader functions point into it) */
    uint32_t handles;                /* guest block: params, techniques, passes, annotations */
    uint32_t nparams, ntechs, npasses, anno_base, nannos;
    uint32_t pass_base;              /* index of the effect's first pass in lib->passes */
    uint32_t *values;                /* parameter bytes, per parameter at value_at[] */
    uint32_t *value_at;
    uint32_t *names;                 /* guest strings: techniques, passes, annotation strings */
    pkr_shader **shaders;            /* library shader -> this effect's native shader */
    int tech;                        /* current technique, -1 none */
} fx_effect;

/* --------------------------------------------------------------- handles */
enum { H_NONE, H_PARAM, H_TECH, H_PASS, H_ANNO };

static uint32_t handle(const fx_effect *e, int kind, uint32_t index)
{
    uint32_t at = index;
    if (kind >= H_TECH) at += e->nparams;
    if (kind >= H_PASS) at += e->ntechs;
    if (kind >= H_ANNO) at += e->npasses;
    return e->handles + 4u * at;
}

static int handle_kind(const fx_effect *e, uint32_t h, uint32_t *index)
{
    uint32_t total = e->nparams + e->ntechs + e->npasses + e->nannos;
    if (!e->handles || h < e->handles || h >= e->handles + 4u * total || (h - e->handles) % 4) return H_NONE;
    uint32_t i = (h - e->handles) / 4;
    if (i < e->nparams) { *index = i; return H_PARAM; }
    i -= e->nparams;
    if (i < e->ntechs) { *index = i; return H_TECH; }
    i -= e->ntechs;
    if (i < e->npasses) { *index = i; return H_PASS; }
    *index = i - e->npasses;
    return H_ANNO;
}

static const char *guest_string(uint32_t va, char *buf, size_t cap)
{
    size_t n = 0;
    if (!va) return NULL;
    while (n + 1 < cap && void_vm_readable(va + (uint32_t)n, 1) && MEM8(va + (uint32_t)n)) { buf[n] = (char)MEM8(va + (uint32_t)n); ++n; }
    buf[n] = 0;
    return buf;
}

/* A parameter handle, or (as D3DX allows) a parameter name. */
static int param_of(const fx_effect *e, uint32_t h)
{
    uint32_t i;
    if (handle_kind(e, h, &i) == H_PARAM) return (int)i;
    char name[256];
    if (!e->lib || !guest_string(h, name, sizeof name)) return -1;
    for (uint32_t p = 0; p < e->nparams; ++p)
        if (!strcmp(e->lib->params[p].name, name)) return (int)p;
    return -1;
}

static const pkr_lib_param *param_desc(const fx_effect *e, uint32_t p) { return &e->lib->params[p]; }
static const pkr_lib_technique *tech_desc(const fx_effect *e, uint32_t t) { return &e->lib->techs[t]; }
static const pkr_lib_pass *pass_desc(const fx_effect *e, uint32_t p) { return &e->lib->passes[e->pass_base + p]; }

/* ------------------------------------------------------------- constants */
static pkr_shader *shader_of(fx_effect *e, int lib_index, uint32_t offset)
{
    if (!e->lib || lib_index < 0 || (uint32_t)lib_index >= e->lib->shader_count) return NULL;
    if (!e->shaders) e->shaders = (pkr_shader **)calloc(e->lib->shader_count, sizeof *e->shaders);
    if (!e->shaders[lib_index]) {
        const pkr_lib_shader *lib = e->lib->shaders[lib_index];
        uint32_t va = e->data + offset;
        const uint8_t *code = offset && va >= e->data && void_vm_readable(va, lib->size)
                            ? (const uint8_t *)GPTR(va) : NULL;
        e->shaders[lib_index] = pkr_shader_from_library(lib, code);
    }
    return e->shaders[lib_index];
}

static float word_float(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }

/* The registers of one constant from its parameter, as D3DX sets them. */
static void upload_constant(fx_effect *e, int pixel, const pkr_lib_const *c)
{
    if (!pkr_dev || c->param >= e->nparams) return;
    const pkr_lib_param *p = param_desc(e, c->param);
    if (p->cls > 3) return;
    const uint32_t *data = e->values + e->value_at[c->param];
    uint32_t rows = p->rows ? p->rows : 1, cols = p->columns ? p->columns : 1;
    uint32_t elements = p->elements ? p->elements : 1;
    int matrix = p->cls == 2 || p->cls == 3;
    int transpose = matrix && c->cls != p->cls;
    uint32_t per_element = !matrix ? 1 : transpose ? cols : rows;
    uint32_t limit = pixel ? 32u : 256u;
    if (c->set == 2) {                                     /* FLOAT4 */
        float regs[256][4];
        uint32_t n = 0;
        for (uint32_t el = 0; el < elements && n < c->count; ++el) {
            const uint32_t *m = data + el * rows * cols;
            for (uint32_t r = 0; r < per_element && n < c->count; ++r, ++n) {
                uint32_t reg = c->index + n;
                if (reg >= limit) return;
                memcpy(regs[n], pixel ? pkr_dev->st.ps_f[reg] : pkr_dev->st.vs_f[reg], 16);
                for (uint32_t k = 0; k < 4; ++k) {
                    uint32_t w;
                    if (!matrix) { if (k >= cols) break; w = m[k]; }
                    else if (transpose) { if (k >= rows) break; w = m[k * cols + r]; }
                    else { if (k >= cols) break; w = m[r * cols + k]; }
                    regs[n][k] = p->type == 3 ? word_float(w) : (float)(int32_t)w;
                }
            }
        }
        if (n) { if (pixel) pkr_set_ps_f(pkr_dev, c->index, regs[0], n); else pkr_set_vs_f(pkr_dev, c->index, regs[0], n); }
    } else if (c->set == 1 && c->index < 16) {             /* INT4 */
        int32_t regs[16][4];
        uint32_t n = 0;
        for (uint32_t el = 0; el < elements && n < c->count && c->index + n < 16; ++el, ++n) {
            memset(regs[n], 0, 16);
            for (uint32_t k = 0; k < 4 && k < cols; ++k) {
                uint32_t w = data[el * rows * cols + k];
                regs[n][k] = p->type == 3 ? (int32_t)word_float(w) : (int32_t)w;
            }
        }
        if (n) { if (pixel) pkr_set_ps_i(pkr_dev, c->index, regs[0], n); else pkr_set_vs_i(pkr_dev, c->index, regs[0], n); }
    } else if (c->set == 0 && c->index < 16) {             /* BOOL */
        int32_t regs[16];
        uint32_t n = 0;
        for (; n < c->count && n < elements * rows * cols && c->index + n < 16; ++n)
            regs[n] = p->type == 3 ? word_float(data[n]) != 0.0f : data[n] != 0;
        if (n) { if (pixel) pkr_set_ps_b(pkr_dev, c->index, regs, n); else pkr_set_vs_b(pkr_dev, c->index, regs, n); }
    }
}

static void apply_pass(fx_effect *e, const pkr_lib_pass *pass)
{
    if (!pkr_dev) return;
    if (pass->vs >= 0) pkr_set_vs(pkr_dev, shader_of(e, pass->vs, pass->vs_off));
    if (pass->ps >= 0) pkr_set_ps(pkr_dev, shader_of(e, pass->ps, pass->ps_off));
    for (uint32_t i = 0; i < pass->vs_count; ++i) upload_constant(e, 0, &e->lib->consts[pass->vs_first + i]);
    for (uint32_t i = 0; i < pass->ps_count; ++i) upload_constant(e, 1, &e->lib->consts[pass->ps_first + i]);
}

/* ------------------------------------------------------------- ID3DXEffect */
#define FX ((fx_effect *)void_com_host(THIS_))

static void effect_destroy(void_com_object *o)
{
    fx_effect *e = (fx_effect *)o;
    for (uint32_t i = 0; e->shaders && i < e->lib->shader_count; ++i) {
        if (!e->shaders[i]) continue;
        if (pkr_dev && pkr_dev->st.vs == e->shaders[i]) pkr_set_vs(pkr_dev, NULL);
        if (pkr_dev && pkr_dev->st.ps == e->shaders[i]) pkr_set_ps(pkr_dev, NULL);
        pkr_shader_release(pkr_dev, e->shaders[i]);
    }
    uint32_t strings = e->ntechs + e->npasses + e->nannos;
    for (uint32_t i = 0; e->names && i < strings; ++i) if (e->names[i]) void_gfree(e->names[i]);
    if (e->data) void_gfree(e->data);
    if (e->handles) void_gfree(e->handles);
    free(e->shaders);
    free(e->names);
    free(e->values);
    free(e->value_at);
    free(e);
}

static void method_missing(int slot)
{
    void_log("[pkr] native effect: ID3DXEffect method %d is not implemented (return address %08X)", slot, MEM32(g_esp));
    void_lift_trap(MEM32(g_esp), "native renderer: unimplemented effect method");
}

COM_METHOD(fx, QueryInterface, 3) { MEM32(ARG(2)) = 0; return 0x80004002u; }
COM_METHOD(fx, AddRef, 1) { return void_com_addref((void_com_object *)FX); }
COM_METHOD(fx, Release, 1) { return void_com_release((void_com_object *)FX); }

/* 5: GetTechniqueDesc(technique, D3DXTECHNIQUE_DESC *) */
COM_METHOD(fx, GetTechniqueDesc, 3)
{
    fx_effect *e = FX;
    uint32_t t;
    if (handle_kind(e, ARG(1), &t) != H_TECH || !ARG(2)) return D3DERR_INVALIDCALL_;
    const pkr_lib_technique *td = tech_desc(e, t);
    MEM32(ARG(2)) = e->names[t];
    MEM32(ARG(2) + 4) = td->pass_count;
    MEM32(ARG(2) + 8) = td->anno_count;
    return S_OK_;
}

/* 6: GetPassDesc(pass, D3DXPASS_DESC *) */
COM_METHOD(fx, GetPassDesc, 3)
{
    fx_effect *e = FX;
    uint32_t p;
    if (handle_kind(e, ARG(1), &p) != H_PASS || !ARG(2)) return D3DERR_INVALIDCALL_;
    const pkr_lib_pass *pd = pass_desc(e, p);
    MEM32(ARG(2)) = e->names[e->ntechs + p];
    MEM32(ARG(2) + 4) = pd->anno_count;
    MEM32(ARG(2) + 8) = pd->vs >= 0 ? e->data + pd->vs_off : 0;
    MEM32(ARG(2) + 12) = pd->ps >= 0 ? e->data + pd->ps_off : 0;
    return S_OK_;
}

/* 9: GetParameterByName(parent, name) */
COM_METHOD(fx, GetParameterByName, 3)
{
    fx_effect *e = FX;
    char name[256];
    if (ARG(1) || !e->lib || !guest_string(ARG(2), name, sizeof name)) return 0;
    for (uint32_t p = 0; p < e->nparams; ++p)
        if (!strcmp(param_desc(e, p)->name, name)) return handle(e, H_PARAM, p);
    return 0;
}

/* 14: GetPass(technique, index) */
COM_METHOD(fx, GetPass, 3)
{
    fx_effect *e = FX;
    uint32_t t;
    if (handle_kind(e, ARG(1), &t) != H_TECH) return 0;
    const pkr_lib_technique *td = tech_desc(e, t);
    if (ARG(2) >= td->pass_count) return 0;
    return handle(e, H_PASS, td->pass_first - e->pass_base + ARG(2));
}

/* 19: GetAnnotationByName(object, name) */
COM_METHOD(fx, GetAnnotationByName, 3)
{
    fx_effect *e = FX;
    uint32_t i, first = 0, count = 0;
    char name[256];
    if (!e->lib || !guest_string(ARG(2), name, sizeof name)) return 0;
    int kind = handle_kind(e, ARG(1), &i);
    if (kind == H_NONE) { int p = param_of(e, ARG(1)); if (p < 0) return 0; kind = H_PARAM; i = (uint32_t)p; }
    if (kind == H_PARAM) { first = param_desc(e, i)->anno_first; count = param_desc(e, i)->anno_count; }
    else if (kind == H_TECH) { first = tech_desc(e, i)->anno_first; count = tech_desc(e, i)->anno_count; }
    else if (kind == H_PASS) { first = pass_desc(e, i)->anno_first; count = pass_desc(e, i)->anno_count; }
    else return 0;
    for (uint32_t a = first; a < first + count; ++a)
        if (!strcmp(e->lib->annos[a].name, name)) return handle(e, H_ANNO, a - e->anno_base);
    return 0;
}

/* 20: SetValue(parameter, data, bytes) */
COM_METHOD(fx, SetValue, 4)
{
    fx_effect *e = FX;
    int p = param_of(e, ARG(1));
    if (p < 0) return D3DERR_INVALIDCALL_;
    const pkr_lib_param *pd = param_desc(e, (uint32_t)p);
    if (pd->cls == 4) return E_FAIL_;
    if (!ARG(2) || ARG(3) < pd->bytes) return D3DERR_INVALIDCALL_;
    memcpy(e->values + e->value_at[p], GPTR(ARG(2)), pd->bytes);
    return S_OK_;
}

/* 51: GetString(annotation or string parameter, LPCSTR *) */
COM_METHOD(fx, GetString, 3)
{
    fx_effect *e = FX;
    uint32_t a;
    if (handle_kind(e, ARG(1), &a) != H_ANNO || !ARG(2)) return D3DERR_INVALIDCALL_;
    uint32_t s = e->names[e->ntechs + e->npasses + a];
    if (!s) return D3DERR_INVALIDCALL_;
    MEM32(ARG(2)) = s;
    return S_OK_;
}

/* 60: SetTechnique(technique) */
COM_METHOD(fx, SetTechnique, 2)
{
    fx_effect *e = FX;
    uint32_t t;
    if (handle_kind(e, ARG(1), &t) != H_TECH) return D3DERR_INVALIDCALL_;
    e->tech = (int)t;
    return S_OK_;
}

/* 63: FindNextValidTechnique(technique, next *): every technique runs here. */
COM_METHOD(fx, FindNextValidTechnique, 3)
{
    fx_effect *e = FX;
    uint32_t t = 0, next = 0;
    if (ARG(1)) { if (handle_kind(e, ARG(1), &t) != H_TECH) return D3DERR_INVALIDCALL_; next = t + 1; }
    if (ARG(2)) MEM32(ARG(2)) = next < e->ntechs ? handle(e, H_TECH, next) : 0;
    return next < e->ntechs ? S_OK_ : S_FALSE_;
}

/* 65: Begin(passes *, flags): nothing is saved (the engine passes 7). */
COM_METHOD(fx, Begin, 3)
{
    fx_effect *e = FX;
    if (e->tech < 0) return D3DERR_INVALIDCALL_;
    if (ARG(1)) MEM32(ARG(1)) = tech_desc(e, (uint32_t)e->tech)->pass_count;
    return S_OK_;
}

/* 66: BeginPass(pass) */
COM_METHOD(fx, BeginPass, 2)
{
    fx_effect *e = FX;
    if (e->tech < 0) return D3DERR_INVALIDCALL_;
    const pkr_lib_technique *td = tech_desc(e, (uint32_t)e->tech);
    if (ARG(1) >= td->pass_count) return D3DERR_INVALIDCALL_;
    apply_pass(e, &e->lib->passes[td->pass_first + ARG(1)]);
    return S_OK_;
}

COM_METHOD(fx, EndPass, 1) { return S_OK_; }
COM_METHOD(fx, End, 1) { return S_OK_; }

#define MISSING(n) static void fx_missing_##n(void) { method_missing(n); }
MISSING(3) MISSING(4) MISSING(7) MISSING(8) MISSING(10) MISSING(11) MISSING(12) MISSING(13) MISSING(15) MISSING(16)
MISSING(17) MISSING(18) MISSING(21) MISSING(22) MISSING(23) MISSING(24) MISSING(25) MISSING(26) MISSING(27) MISSING(28)
MISSING(29) MISSING(30) MISSING(31) MISSING(32) MISSING(33) MISSING(34) MISSING(35) MISSING(36) MISSING(37) MISSING(38)
MISSING(39) MISSING(40) MISSING(41) MISSING(42) MISSING(43) MISSING(44) MISSING(45) MISSING(46) MISSING(47) MISSING(48)
MISSING(49) MISSING(50) MISSING(52) MISSING(53) MISSING(54) MISSING(55) MISSING(56) MISSING(57) MISSING(58) MISSING(59)
MISSING(61) MISSING(62) MISSING(64) MISSING(67) MISSING(70) MISSING(71) MISSING(72) MISSING(73) MISSING(74) MISSING(75)

static const void_fn fx_methods[76] = {
    fx_QueryInterface, fx_AddRef, fx_Release, fx_missing_3, fx_missing_4, fx_GetTechniqueDesc, fx_GetPassDesc,
    fx_missing_7, fx_missing_8, fx_GetParameterByName, fx_missing_10, fx_missing_11, fx_missing_12, fx_missing_13,
    fx_GetPass, fx_missing_15, fx_missing_16, fx_missing_17, fx_missing_18, fx_GetAnnotationByName, fx_SetValue,
    fx_missing_21, fx_missing_22, fx_missing_23, fx_missing_24, fx_missing_25, fx_missing_26, fx_missing_27,
    fx_missing_28, fx_missing_29, fx_missing_30, fx_missing_31, fx_missing_32, fx_missing_33, fx_missing_34,
    fx_missing_35, fx_missing_36, fx_missing_37, fx_missing_38, fx_missing_39, fx_missing_40, fx_missing_41,
    fx_missing_42, fx_missing_43, fx_missing_44, fx_missing_45, fx_missing_46, fx_missing_47, fx_missing_48,
    fx_missing_49, fx_missing_50, fx_GetString, fx_missing_52, fx_missing_53, fx_missing_54, fx_missing_55,
    fx_missing_56, fx_missing_57, fx_missing_58, fx_missing_59, fx_SetTechnique, fx_missing_61, fx_missing_62,
    fx_FindNextValidTechnique, fx_missing_64, fx_Begin, fx_BeginPass, fx_missing_67, fx_EndPass, fx_End,
    fx_missing_70, fx_missing_71, fx_missing_72, fx_missing_73, fx_missing_74, fx_missing_75,
};
static void_com_class fx_class = { "pkr ID3DXEffect (native)", 76, fx_methods, 0 };

/* --------------------------------------------------------- D3DXCreateEffect */
static fx_effect *effect_new(const pkr_effect_def *lib, uint32_t data, uint32_t size)
{
    fx_effect *e = (fx_effect *)calloc(1, sizeof *e);
    e->lib = lib;
    e->tech = -1;
    if (!lib) return e;
    e->nparams = lib->param_count;
    e->ntechs = lib->tech_count;
    e->pass_base = lib->tech_count ? lib->techs[0].pass_first : 0;
    uint32_t anno_lo = 0xFFFFFFFFu, anno_hi = 0;
#define SPAN(f, c) do { if ((c) && (f) < anno_lo) anno_lo = (f); if ((c) && (f) + (c) > anno_hi) anno_hi = (f) + (c); } while (0)
    for (uint32_t p = 0; p < e->nparams; ++p) SPAN(param_desc(e, p)->anno_first, param_desc(e, p)->anno_count);
    for (uint32_t t = 0; t < e->ntechs; ++t) {
        const pkr_lib_technique *td = tech_desc(e, t);
        SPAN(td->anno_first, td->anno_count);
        e->npasses = td->pass_first + td->pass_count - e->pass_base;
        for (uint32_t i = 0; i < td->pass_count; ++i) SPAN(lib->passes[td->pass_first + i].anno_first, lib->passes[td->pass_first + i].anno_count);
    }
#undef SPAN
    e->anno_base = anno_lo == 0xFFFFFFFFu ? 0 : anno_lo;
    e->nannos = anno_lo == 0xFFFFFFFFu ? 0 : anno_hi - anno_lo;
    e->data = void_galloc(size);
    memcpy(GPTR(e->data), GPTR(data), size);
    e->handles = void_galloc(4u * (e->nparams + e->ntechs + e->npasses + e->nannos) + 4u);
    memset(GPTR(e->handles), 0, 4u * (e->nparams + e->ntechs + e->npasses + e->nannos) + 4u);
    /* parameter values from their defaults */
    uint32_t words = 0;
    e->value_at = (uint32_t *)calloc(e->nparams + 1, sizeof *e->value_at);
    for (uint32_t p = 0; p < e->nparams; ++p) { e->value_at[p] = words; words += (param_desc(e, p)->bytes + 3) / 4; }
    e->values = (uint32_t *)calloc(words + 1, 4);
    for (uint32_t p = 0; p < e->nparams; ++p) {
        const pkr_lib_param *pd = param_desc(e, p);
        if (pd->cls <= 3) memcpy(e->values + e->value_at[p], lib->values + pd->value, pd->bytes);
    }
    /* guest strings the descriptions and GetString hand out */
    e->names = (uint32_t *)calloc(e->ntechs + e->npasses + e->nannos + 1, sizeof *e->names);
    for (uint32_t t = 0; t < e->ntechs; ++t) e->names[t] = void_gstrdup(tech_desc(e, t)->name);
    for (uint32_t p = 0; p < e->npasses; ++p) e->names[e->ntechs + p] = void_gstrdup(pass_desc(e, p)->name);
    for (uint32_t a = 0; a < e->nannos; ++a) {
        const char *s = lib->annos[e->anno_base + a].string;
        e->names[e->ntechs + e->npasses + a] = s ? void_gstrdup(s) : 0;
    }
    return e;
}

/* Slot 39: CreateEffect(0, data, size), thiscall. The original called the
 * statically linked D3DXCreateEffect and wrapped the effect in an 8-byte
 * object (vtable 0x190ED224, the lifted wrapper methods; its destructor
 * releases +4 and frees with D3Dev's CRT): the same wrapper around the native
 * effect, allocated by D3Dev's operator new. */
#define D3DEV_OPERATOR_NEW 0x190DBC35u
#define D3DEV_EFFECT_VTABLE 0x190ED224u

void pkr_slot_create_effect(void)
{
    uint32_t data = ARG(1), size = ARG(2);
    /* The library's tables, or (a mod) the .fxo read and its shaders translated on the device */
    const pkr_effect_def *lib = pkr_lib_effect_for(data, size);
    if (!lib) {
        uint64_t h = data && size && void_vm_readable(data, size) ? pkr_fnv64(GPTR(data), size) : 0;
        PKR_LOG("effect %016llx (%u bytes) cannot be read: it gets no techniques", (unsigned long long)h, size);
    }
    fx_effect *e = effect_new(lib, data, size);
    e->com.destroy = effect_destroy;
    uint32_t effect = void_com_wrap(&e->com, &fx_class, 0);
    uint32_t args[1] = { 8 };
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    uint32_t wrapper = void_call_guest(D3DEV_OPERATOR_NEW, 1, args, 0);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    if (!wrapper) { void_com_release(&e->com); g_eax = 0; g_esp += 4u + 12u; return; }
    MEM32(wrapper) = D3DEV_EFFECT_VTABLE;
    MEM32(wrapper + 4) = effect;
    static int logged;
    if (lib && logged++ < 16) PKR_LOG("effect %s: %u techniques, %u parameters (native)", lib->file, e->ntechs, e->nparams);
    g_eax = wrapper;
    g_esp += 4u + 12u;
}
