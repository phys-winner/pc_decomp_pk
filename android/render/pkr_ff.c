/* Direct3D 9 fixed function for the native renderer: the device state as the
 * constants of two port-written shaders (shaders/ff.vert, shaders/ff.frag).
 * No GLSL is generated: the build compiles both once (SPIR-V for Vulkan,
 * whose specialization constants take these values; GLSL ES text that
 * OpenGL ES compiles with them as #define lines), and the driver folds the
 * branches. The halves pair with the game's shaders through the standard
 * varyings (io_<usage>_<index> at fixed locations) that every vertex half
 * writes, so a pixel half reads Direct3D's defaults where nothing was written.
 *
 * The semantics follow D3D9: point and spot lights with the engine's
 * attenuation, material colour sources, vertex fog (and the specular-alpha fog
 * of pre-transformed vertices), texture coordinate generation and transforms,
 * the texture stage operations, the fog blend and the alpha test. */
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "pkr_spec.h"
#include "../host/host.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct ff_vkey {
    uint8_t valid, post, normal, lighting;
    uint8_t color[2], specular, localviewer;
    uint8_t tex_dims[8];
    uint8_t mat_src[4];           /* diffuse, specular, ambient, emissive: 0 material, 1 colour 0, 2 colour 1 */
    uint8_t light_type[8];        /* 0 off, 1 point, 2 spot, 3 directional */
    uint8_t fog_mode, range_fog, out_tex_mask, pad;
    uint8_t tc_set[8], tc_mode[8], tc_count[8];
} ff_vkey;

typedef struct ff_pstage {
    uint8_t colorop, carg1, carg2, alphaop, aarg1, aarg2, sampler, project, has_tex, result_temp;
} ff_pstage;

typedef struct ff_pkey {
    uint8_t valid, stages, specular, fog, alpha_func, pad[3];
    ff_pstage st[8];
} ff_pkey;

_Static_assert(sizeof(ff_vkey) <= sizeof(((pkr_ff_key *)0)->vs), "vertex key size");
_Static_assert(sizeof(ff_pkey) <= sizeof(((pkr_ff_key *)0)->ps), "pixel key size");

/* Eight bytes a step: the keys are 56 and 88 bytes, and a byte-wise FNV-1a was a
 * serial chain of 88 multiplies on every fixed-function draw (0.8 % of the game
 * thread on Ruins). The caches compare the whole key, so the hash only spreads. */
static uint32_t hash_bytes(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        __builtin_memcpy(&w, b + i, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    for (; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ull;
    uint32_t r = (uint32_t)(h ^ (h >> 29));
    return r ? r : 1;
}

int pkr_ff_input_location(uint8_t usage, uint8_t usage_index)
{
    switch (usage) {
    case 0: case 9: return usage_index == 0 ? 0 : -1;       /* POSITION, POSITIONT */
    case 3: return usage_index == 0 ? 3 : -1;               /* NORMAL */
    case 10: return usage_index < 2 ? 4 + usage_index : -1; /* COLOR */
    case 5: return usage_index < 8 ? 6 + usage_index : -1;  /* TEXCOORD */
    default: return -1;
    }
}

static uint8_t decl_dims(uint8_t type)
{
    switch (type) {
    case 0: return 1;
    case 1: case 6: case 9: case 11: case 15: return 2;
    case 2: return 3;
    default: return 4;
    }
}

static uint8_t material_source(const pkr_device *d, uint32_t rs, const ff_vkey *k)
{
    if (!d->st.rs[141]) return 0;                 /* COLORVERTEX off */
    uint32_t src = d->st.rs[rs];
    if (src == 1 && k->color[0]) return 1;
    if (src == 2 && k->color[1]) return 2;
    return 0;
}

/* `out_fog`: the pixel half blends fog; `out_tex`: the texture coordinates it reads. */
static int vertex_key(const pkr_device *d, ff_vkey *k, int out_fog, uint32_t out_tex)
{
    memset(k, 0, sizeof *k);
    const pkr_decl *decl = &d->st.decl;
    int pos = 0;
    for (int i = 0; i < decl->count; ++i) {
        const pkr_element *e = &decl->el[i];
        if (e->type > 16) continue;
        switch (e->usage) {
        case 0: if (!e->usage_index) pos = 1; break;
        case 9: if (!e->usage_index) { pos = 1; k->post = 1; } break;
        case 3: if (!e->usage_index) k->normal = 1; break;
        case 10: if (e->usage_index < 2) k->color[e->usage_index] = 1; break;
        case 5: if (e->usage_index < 8) k->tex_dims[e->usage_index] = decl_dims(e->type); break;
        default: break;
        }
    }
    if (!pos) return 0;
    if (k->post) k->normal = 0;
    const uint32_t *rs = d->st.rs;
    k->lighting = rs[137] && !k->post;
    if (k->lighting) {
        k->specular = rs[29] != 0;
        k->localviewer = rs[142] != 0;
        k->mat_src[0] = material_source(d, 145, k);
        k->mat_src[1] = material_source(d, 146, k);
        k->mat_src[2] = material_source(d, 147, k);
        k->mat_src[3] = material_source(d, 148, k);
        for (int i = 0; i < 8; ++i)
            if (d->st.light_enable[i]) k->light_type[i] = (uint8_t)(d->st.lights[i].type <= 3 ? d->st.lights[i].type : 0);
    }
    if (out_fog && rs[28]) {
        if (k->post) k->fog_mode = 4;
        else if (rs[35] == 0 && rs[140] >= 1 && rs[140] <= 3) { k->fog_mode = (uint8_t)rs[140]; k->range_fog = rs[48] != 0; }
    }
    k->out_tex_mask = (uint8_t)out_tex;
    for (uint32_t n = 0; n < 8; ++n) {
        if (!(out_tex & (1u << n))) continue;
        uint32_t tci = d->st.tss[n][11], flags = d->st.tss[n][24];
        k->tc_set[n] = (uint8_t)(tci & 7u);
        uint32_t mode = k->post ? 0 : (tci >> 16) & 15u;
        if (mode > 4) mode = 0;
        if (mode && mode != 2 && !k->normal) mode = 0;
        k->tc_mode[n] = (uint8_t)mode;
        uint32_t count = flags & 0xFFu;
        k->tc_count[n] = (uint8_t)((k->post || count < 2 || count > 4) ? 0 : count);
    }
    k->valid = 1;
    return 1;
}

static void pixel_key(const pkr_device *d, ff_pkey *k, int vertex_shader, int alpha_func, int fog)
{
    memset(k, 0, sizeof *k);
    k->specular = d->st.rs[29] != 0;
    k->fog = (uint8_t)(fog != 0);
    k->alpha_func = (uint8_t)alpha_func;
    for (uint32_t s = 0; s < 8; ++s) {
        const uint32_t *t = d->st.tss[s];
        if (t[1] == 1) break;
        ff_pstage *st = &k->st[s];
        st->colorop = (uint8_t)t[1]; st->carg1 = (uint8_t)t[2]; st->carg2 = (uint8_t)t[3];
        st->alphaop = (uint8_t)t[4]; st->aarg1 = (uint8_t)t[5]; st->aarg2 = (uint8_t)t[6];
        st->result_temp = t[28] == 5;
        const pkr_texture *tex = d->st.textures[s];
        st->has_tex = tex != NULL;
        st->sampler = (uint8_t)(!tex ? 0 : tex->kind == PKR_TEX_CUBE ? 1 : tex->kind == PKR_TEX_3D ? 2 : 0);
        uint32_t flags = t[24], count = flags & 0xFFu;
        if ((flags & 0x100u) && count >= 2 && count <= 4) st->project = (uint8_t)count;
        else if ((flags & 0x100u) && vertex_shader) st->project = 4;
        k->stages = (uint8_t)(s + 1);
    }
    k->valid = 1;
}

void pkr_ff_key_build(const pkr_device *d, const pkr_draw *draw, pkr_ff_key *key, int need_vs, int need_ps)
{
    memset(key, 0, sizeof *key);
    ff_vkey *vk = (ff_vkey *)key->vs;
    ff_pkey *pk = (ff_pkey *)key->ps;
    if (need_vs && need_ps) {
        /* Both halves fixed: the pixel half decides which coordinates it reads. */
        ff_pkey probe;
        pixel_key(d, &probe, 0, draw->alpha_func, draw->fog);
        uint32_t tex = probe.stages ? (1u << probe.stages) - 1u : 0;
        if (!vertex_key(d, vk, draw->fog, tex)) { vk->valid = 0; return; }
        pixel_key(d, pk, 0, draw->alpha_func, draw->fog && vk->fog_mode != 0);
    } else if (need_vs) {
        const pkr_lib_shader *ps = draw->ps->lib;
        if (!vertex_key(d, vk, ps->ps_fog || draw->fog, ps->ps_tex)) { vk->valid = 0; return; }
    } else if (need_ps) {
        /* draw->fog already says whether the vertex shader writes oFog */
        pixel_key(d, pk, 1, draw->alpha_func, draw->fog);
    }
    if (need_vs) key->vs_hash = hash_bytes(key->vs, sizeof(ff_vkey));
    if (need_ps) key->ps_hash = hash_bytes(key->ps, sizeof(ff_pkey));
}

int pkr_ff_valid(const pkr_ff_key *key, int pixel)
{
    return pixel ? ((const ff_pkey *)key->ps)->valid : ((const ff_vkey *)key->vs)->valid;
}

/* ------------------------------------------------------------ constants */
typedef struct spec_name { uint16_t id; const char *name; } spec_name;
#define SPEC_ENTRY(id, name) { id, #name },
static const spec_name vs_names[] = { PKR_SPEC_FF_VS(SPEC_ENTRY) };
static const spec_name ps_names[] = { PKR_SPEC_FF_PS(SPEC_ENTRY) };
#undef SPEC_ENTRY

static void vs_values(const ff_vkey *k, int32_t v[128])
{
    memset(v, 0, 128 * sizeof *v);
    v[32] = k->post; v[33] = k->normal; v[34] = k->color[0]; v[35] = k->color[1];
    for (int n = 0; n < 8; ++n) v[36 + n] = k->tex_dims[n];
    v[44] = k->lighting; v[45] = k->specular; v[46] = k->localviewer;
    for (int n = 0; n < 4; ++n) v[47 + n] = k->mat_src[n];
    for (int n = 0; n < 8; ++n) v[51 + n] = k->light_type[n];
    v[59] = k->fog_mode; v[60] = k->range_fog; v[61] = k->out_tex_mask;
    for (int n = 0; n < 8; ++n) { v[62 + n] = k->tc_set[n]; v[70 + n] = k->tc_mode[n]; v[78 + n] = k->tc_count[n]; }
}

static void ps_values(const ff_pkey *k, int32_t v[128])
{
    memset(v, 0, 128 * sizeof *v);
    v[32] = k->stages; v[33] = k->specular; v[34] = k->fog; v[35] = k->alpha_func;
    for (int s = 0; s < 8 && s < k->stages; ++s) {
        const ff_pstage *st = &k->st[s];
        int32_t *p = &v[40 + 10 * s];
        p[0] = st->colorop; p[1] = st->carg1; p[2] = st->carg2; p[3] = st->alphaop; p[4] = st->aarg1;
        p[5] = st->aarg2; p[6] = st->sampler; p[7] = st->project; p[8] = st->has_tex; p[9] = st->result_temp;
    }
}

int pkr_ff_spec(const pkr_ff_key *key, int pixel, uint32_t *ids, int32_t *values, int cap)
{
    int32_t v[128];
    const spec_name *names = pixel ? ps_names : vs_names;
    int count = pixel ? (int)(sizeof ps_names / sizeof ps_names[0]) : (int)(sizeof vs_names / sizeof vs_names[0]);
    if (pixel) ps_values((const ff_pkey *)key->ps, v); else vs_values((const ff_vkey *)key->vs, v);
    int n = 0;
    for (int i = 0; i < count && n < cap; ++i, ++n) { ids[n] = names[i].id; values[n] = v[names[i].id]; }
    return n;
}

void pkr_ff_defines(const pkr_ff_key *key, int pixel, char *out, size_t cap)
{
    int32_t v[128];
    const spec_name *names = pixel ? ps_names : vs_names;
    int count = pixel ? (int)(sizeof ps_names / sizeof ps_names[0]) : (int)(sizeof vs_names / sizeof vs_names[0]);
    if (pixel) ps_values((const ff_pkey *)key->ps, v); else vs_values((const ff_vkey *)key->vs, v);
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < count && n < cap; ++i)
        n += (size_t)snprintf(out + n, cap - n, "#define %s %d\n", names[i].name, (int)v[names[i].id]);
}

/* ------------------------------------------------------------ uniforms */
static void mul44(const float *a, const float *b, float *r)
{
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a[i * 4 + k] * b[k * 4 + j];
            r[i * 4 + j] = s;
        }
}

static void argb(uint32_t c, float out[4])
{
    out[0] = (float)((c >> 16) & 255) / 255.0f;
    out[1] = (float)((c >> 8) & 255) / 255.0f;
    out[2] = (float)(c & 255) / 255.0f;
    out[3] = (float)(c >> 24) / 255.0f;
}

static float fl(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* The engine's own screens (menus, the level map, the tarot board, the loading card)
 * are laid out in 1024x768 units under an orthographic projection and were stretched
 * over the whole width. Their draws go into a centred column of the 4:3 width instead
 * (the projection's x scaled about the centre), except a draw that covers the full
 * width (a background, a movie). The touch layer maps the finger back the same way
 * (android_main.c nativePointer). Returns the factor, 1 for no change. `wvp` maps a
 * row vector to clip space (world * view * projection, D3D order). */
/* world_view times the projection is formed only for the orthographic
 * untextured draws that reach the vertex scan (mul44 was twice per draw). */
static float ui_squeeze(const pkr_device *d, const pkr_draw *draw, const float *world_view)
{
    extern float pk_port_ui_squeeze(uint32_t width, uint32_t height);
    const pkr_state *s = &d->st;
    if (draw->vs || d->st.color.tex || draw->ff.vs[1]) return 1;
    /* orthographic: no perspective divide */
    if (fabsf(s->proj[3]) > 1e-6f || fabsf(s->proj[7]) > 1e-6f || fabsf(s->proj[11]) > 1e-6f || fabsf(s->proj[15] - 1) > 1e-6f)
        return 1;
    float k = pk_port_ui_squeeze(d->bb_width, d->bb_height);
    if (k >= 0.999f) return 1;
    const pkr_decl *decl = &s->decl;
    const pkr_element *pos = NULL;
    for (int i = 0; i < decl->count; ++i) if (decl->el[i].usage == 0 && !decl->el[i].usage_index) pos = &decl->el[i];
    if (!pos || pos->stream >= 8 || pos->type < 1 || pos->type > 3) return k;
    const pkr_buffer *b = s->streams[pos->stream].buf;
    uint32_t base = b ? (b->static_data ? b->static_data : b->staging) : 0;
    uint32_t stride = s->streams[pos->stream].stride;
    if (!base || !stride) return k;
    uint32_t first, count;
    if (draw->indexed) { first = (uint32_t)((int32_t)draw->min_index + draw->base_vertex); count = draw->vertex_count; }
    else { first = draw->start; count = draw->count; }
    if (count > 4096) count = 4096;
    uint32_t at = base + s->streams[pos->stream].offset + pos->offset;
    float wvp[16];
    mul44(world_view, s->proj, wvp);
    float lo = 1e30f, hi = -1e30f;
    for (uint32_t v = 0; v < count; ++v) {
        uint32_t va = at + (first + v) * stride;
        if ((uint64_t)va + 12 > (uint64_t)base + b->size) break;
        float x = MEMF(va), y = MEMF(va + 4), z = pos->type >= 2 ? MEMF(va + 8) : 0;
        float cx = x * wvp[0] + y * wvp[4] + z * wvp[8] + wvp[12];
        if (cx < lo) lo = cx;
        if (cx > hi) hi = cx;
    }
    extern int pk_port_ui_squeeze_all(void);
    if (lo <= -0.98f && hi >= 0.98f && !pk_port_ui_squeeze_all()) return 1;   /* full width: a menu background */
    return k;
}

void pkr_ff_uniforms_fill(const pkr_device *d, const pkr_draw *draw, pkr_ff_uniforms *u)
{
    const pkr_state *s = &d->st;
    mul44(s->world, s->view, u->world_view);
    memcpy(u->proj, s->proj, 64);
    {
        float k = ui_squeeze(d, draw, u->world_view);
        /* x_clip' = x_clip * k: the column of the projection that makes x */
        if (k < 1) { u->proj[0] *= k; u->proj[4] *= k; u->proj[8] *= k; u->proj[12] *= k; }
    }
    /* Inverse transpose of the world-view 3x3, as GLSL columns: D3D rows of
     * the inverse are the columns of the normal matrix applied as M * n. */
    const float *m = u->world_view;
    float a = m[0], b = m[1], c = m[2], dd = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    float det = a * (e * i - f * h) - b * (dd * i - f * g) + c * (dd * h - e * g);
    float inv = fabsf(det) > 1e-20f ? 1.0f / det : 0.0f;
    float r[9] = {
        (e * i - f * h) * inv, (c * h - b * i) * inv, (b * f - c * e) * inv,
        (f * g - dd * i) * inv, (a * i - c * g) * inv, (c * dd - a * f) * inv,
        (dd * h - e * g) * inv, (b * g - a * h) * inv, (a * e - b * dd) * inv,
    };
    /* n' = n * WV (row vector) uses inverse(WV)^T: as a GLSL column-major mat3
     * fed with columns k = row k of inverse(WV)^T = column k of inverse(WV). */
    for (int col = 0; col < 3; ++col) {
        u->normal[col * 4 + 0] = r[0 * 3 + col];
        u->normal[col * 4 + 1] = r[1 * 3 + col];
        u->normal[col * 4 + 2] = r[2 * 3 + col];
        u->normal[col * 4 + 3] = 0;
    }
    memcpy(u->view, s->view, 64);
    for (int k = 0; k < PKR_STAGES; ++k) memcpy(u->texm[k], s->texm[k], 64);
    u->viewport[0] = (float)s->viewport.x;
    u->viewport[1] = (float)s->viewport.y;
    u->viewport[2] = s->viewport.w ? (float)s->viewport.w : 1.0f;
    u->viewport[3] = s->viewport.h ? (float)s->viewport.h : 1.0f;

    memcpy(u->material_diffuse, s->material.diffuse, 16);
    memcpy(u->material_ambient, s->material.ambient, 16);
    memcpy(u->material_specular, s->material.specular, 16);
    memcpy(u->material_emissive, s->material.emissive, 16);
    u->material_power[0] = s->material.power; u->material_power[1] = u->material_power[2] = u->material_power[3] = 0;
    argb(s->rs[139], u->global_ambient);
    /* The eight lights in view space change with the lights or the view only, not per draw:
     * they are kept with the state they came from (16 cosf and 16 transforms per draw before). */
    static struct { int valid; pkr_light lights[8]; float view[16]; pkr_ff_uniforms out; } lit;
    if (lit.valid && !memcmp(lit.lights, s->lights, sizeof lit.lights) && !memcmp(lit.view, s->view, sizeof lit.view)) {
        memcpy(u->light_diffuse, lit.out.light_diffuse, sizeof u->light_diffuse);
        memcpy(u->light_specular, lit.out.light_specular, sizeof u->light_specular);
        memcpy(u->light_ambient, lit.out.light_ambient, sizeof u->light_ambient);
        memcpy(u->light_position, lit.out.light_position, sizeof u->light_position);
        memcpy(u->light_direction, lit.out.light_direction, sizeof u->light_direction);
        memcpy(u->light_atten, lit.out.light_atten, sizeof u->light_atten);
        memcpy(u->light_spot, lit.out.light_spot, sizeof u->light_spot);
    } else for (int l = 0; l < 8; ++l) {
        const pkr_light *lt = &s->lights[l];
        memcpy(u->light_diffuse[l], lt->diffuse, 16);
        memcpy(u->light_specular[l], lt->specular, 16);
        memcpy(u->light_ambient[l], lt->ambient, 16);
        float p[4] = {lt->position[0], lt->position[1], lt->position[2], 1.0f}, q[4] = {0};
        float dir[4] = {lt->direction[0], lt->direction[1], lt->direction[2], 0.0f}, v[4] = {0};
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) { q[col] += p[row] * s->view[row * 4 + col]; v[col] += dir[row] * s->view[row * 4 + col]; }
        float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        for (int k = 0; k < 3; ++k) { u->light_position[l][k] = q[k]; u->light_direction[l][k] = len > 0 ? v[k] / len : 0; }
        u->light_position[l][3] = 1; u->light_direction[l][3] = 0;
        u->light_atten[l][0] = lt->att0; u->light_atten[l][1] = lt->att1; u->light_atten[l][2] = lt->att2;
        u->light_atten[l][3] = lt->range > 0 ? lt->range : 1e30f;
        u->light_spot[l][0] = cosf(lt->theta * 0.5f); u->light_spot[l][1] = cosf(lt->phi * 0.5f);
        u->light_spot[l][2] = lt->falloff; u->light_spot[l][3] = (float)lt->type;
        if (l == 7) {
            memcpy(lit.lights, s->lights, sizeof lit.lights);
            memcpy(lit.view, s->view, sizeof lit.view);
            memcpy(lit.out.light_diffuse, u->light_diffuse, sizeof u->light_diffuse);
            memcpy(lit.out.light_specular, u->light_specular, sizeof u->light_specular);
            memcpy(lit.out.light_ambient, u->light_ambient, sizeof u->light_ambient);
            memcpy(lit.out.light_position, u->light_position, sizeof u->light_position);
            memcpy(lit.out.light_direction, u->light_direction, sizeof u->light_direction);
            memcpy(lit.out.light_atten, u->light_atten, sizeof u->light_atten);
            memcpy(lit.out.light_spot, u->light_spot, sizeof u->light_spot);
            lit.valid = 1;
        }
    }
    float start = fl(s->rs[36]), end = fl(s->rs[37]);
    u->fog[0] = start; u->fog[1] = end; u->fog[2] = fl(s->rs[38]);
    u->fog[3] = end != start ? 1.0f / (end - start) : 0.0f;
    argb(s->rs[34], u->fog_color);
    argb(s->rs[60], u->tfactor);
    for (int k = 0; k < PKR_STAGES; ++k) {
        memcpy(&u->bumpenv[k][0], &s->tss[k][7], 4); memcpy(&u->bumpenv[k][1], &s->tss[k][8], 4);
        memcpy(&u->bumpenv[k][2], &s->tss[k][9], 4); memcpy(&u->bumpenv[k][3], &s->tss[k][10], 4);
    }
    u->alpha_ref[0] = (float)(s->rs[24] & 255u); u->alpha_ref[1] = u->alpha_ref[2] = u->alpha_ref[3] = 0;
}
