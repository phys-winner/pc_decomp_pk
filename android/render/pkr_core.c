/* The Direct3D 9 level state the native slots write, and the draw packet the
 * backends consume. Only what Painkiller's D3Dev touches is modelled. */
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "../host/host.h"
#include <math.h>
#include <stdlib.h>

static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* D3D9's documented defaults, then what D3Dev's restore (sub_190053F0) sets. */
void pkr_state_reset(pkr_device *d)
{
    pkr_state *s = &d->st;
    memset(s->rs, 0, sizeof s->rs);
    s->rs[7] = 1;               /* ZENABLE */
    s->rs[8] = 3;               /* FILLMODE solid */
    s->rs[9] = 2;               /* SHADEMODE gouraud */
    s->rs[14] = 1;              /* ZWRITEENABLE */
    s->rs[16] = 1;              /* LASTPIXEL */
    s->rs[19] = 2;              /* SRCBLEND one */
    s->rs[20] = 1;              /* DESTBLEND zero */
    s->rs[22] = 3;              /* CULLMODE ccw */
    s->rs[23] = 4;              /* ZFUNC lessequal */
    s->rs[25] = 8;              /* ALPHAFUNC always */
    s->rs[37] = fbits(1.0f);    /* FOGEND */
    s->rs[38] = fbits(1.0f);    /* FOGDENSITY */
    s->rs[53] = s->rs[54] = s->rs[55] = 1;   /* stencil ops keep */
    s->rs[56] = 8;              /* STENCILFUNC always */
    s->rs[58] = s->rs[59] = 0xFFFFFFFFu;
    s->rs[60] = 0xFFFFFFFFu;    /* TEXTUREFACTOR */
    s->rs[136] = 1;             /* CLIPPING */
    s->rs[137] = 0;             /* LIGHTING (D3Dev turns it off) */
    s->rs[139] = 0xFF000000u;   /* AMBIENT */
    s->rs[141] = 1;             /* COLORVERTEX */
    s->rs[142] = 1;             /* LOCALVIEWER */
    s->rs[143] = 1;             /* NORMALIZENORMALS */
    s->rs[145] = 1;             /* DIFFUSEMATERIALSOURCE color1 */
    s->rs[146] = 2;             /* SPECULARMATERIALSOURCE color2 */
    s->rs[154] = fbits(1.0f);   /* POINTSIZE */
    s->rs[155] = fbits(1.0f);   /* POINTSIZE_MIN */
    s->rs[161] = 1;             /* MULTISAMPLEANTIALIAS */
    s->rs[162] = 0xFFFFFFFFu;   /* MULTISAMPLEMASK */
    s->rs[166] = fbits(64.0f);  /* POINTSIZE_MAX */
    s->rs[168] = 15;            /* COLORWRITEENABLE */
    s->rs[171] = 1;             /* BLENDOP add */
    s->rs[190] = s->rs[191] = s->rs[192] = 15;   /* COLORWRITEENABLE1..3 */
    s->rs[207] = 2;             /* SRCBLENDALPHA one */
    s->rs[208] = 1;             /* DESTBLENDALPHA zero */
    s->rs[209] = 1;             /* BLENDOPALPHA add */
    memset(s->tss, 0, sizeof s->tss);
    for (uint32_t i = 0; i < PKR_STAGES; ++i) {
        uint32_t *t = s->tss[i];
        t[1] = i ? 1 : 4;       /* COLOROP */
        t[2] = 2;               /* COLORARG1 texture */
        t[3] = i ? 1 : 0;       /* COLORARG2: current, stage 0 diffuse */
        t[4] = i ? 1 : 4;       /* ALPHAOP */
        t[5] = 2;
        t[6] = i ? 1 : 0;
        t[7] = fbits(0.1f); t[8] = 0; t[9] = 0; t[10] = fbits(0.1f);   /* BUMPENVMAT */
        t[11] = i;              /* TEXCOORDINDEX */
        t[24] = 0;              /* TEXTURETRANSFORMFLAGS */
        t[26] = t[27] = t[28] = 1;   /* COLORARG0, ALPHAARG0, RESULTARG: current */
    }
    memset(s->ss, 0, sizeof s->ss);
    for (uint32_t i = 0; i < PKR_SAMPLERS; ++i) {
        uint32_t *p = s->ss[i];
        p[1] = p[2] = p[3] = 1; /* wrap */
        p[5] = 2;               /* MAGFILTER linear */
        p[6] = 2;               /* MINFILTER linear */
        p[7] = i ? 1 : 2;       /* MIPFILTER: point, stage 0 linear */
        p[8] = i ? 0 : fbits(-0.4f);   /* MIPMAPLODBIAS */
        p[10] = 1;              /* MAXANISOTROPY */
    }
    memcpy(s->world, identity, sizeof identity);
    memcpy(s->view, identity, sizeof identity);
    memcpy(s->proj, identity, sizeof identity);
    for (int i = 0; i < PKR_STAGES; ++i) memcpy(s->texm[i], identity, sizeof identity);
    memset(&s->material, 0, sizeof s->material);
    for (int i = 0; i < 4; ++i) s->material.diffuse[i] = s->material.ambient[i] = s->material.specular[i] = 1.0f;
    memset(s->lights, 0, sizeof s->lights);
    memset(s->light_enable, 0, sizeof s->light_enable);
    memset(s->textures, 0, sizeof s->textures);
    memset(s->streams, 0, sizeof s->streams);
    s->indices = NULL;
    memset(&s->decl, 0, sizeof s->decl);
    s->fvf = 0;
    s->vs = s->ps = NULL;
    memset(s->vs_f, 0, sizeof s->vs_f);
    memset(s->ps_f, 0, sizeof s->ps_f);
    memset(s->vs_i, 0, sizeof s->vs_i); memset(s->vs_b, 0, sizeof s->vs_b);
    memset(s->ps_i, 0, sizeof s->ps_i); memset(s->ps_b, 0, sizeof s->ps_b);
    s->vs_f_dirty_lo = 0; s->vs_f_dirty_hi = 256; s->ps_f_dirty = 32;
    s->viewport.x = s->viewport.y = 0;
    s->viewport.w = (int32_t)d->bb_width; s->viewport.h = (int32_t)d->bb_height;
    s->viewport.minz = 0.0f; s->viewport.maxz = 1.0f;
    s->scissor.l = s->scissor.t = 0; s->scissor.r = (int32_t)d->bb_width; s->scissor.b = (int32_t)d->bb_height;
    memset(&s->color, 0, sizeof s->color);
    memset(&s->depth, 0, sizeof s->depth);
    ++s->generation;

    /* The engine-level caches as the reset leaves them. */
    uint8_t *c = d->mat_cache;
    memset(c, 0, sizeof d->mat_cache);
    c[0] = 0x0F; c[1] = 1; c[2] = 3; c[3] = 7; c[4] = 0; c[5] = 7; c[6] = 0; c[7] = 0xFF;
    c[8] = c[9] = c[10] = 0; c[11] = 0; c[12] = 1; c[13] = 0;
    d->mat_tfactor = 0xFFFFFFFFu;
    d->mat_ambient = 0;
    d->mat_fog_color = 0;
    d->fog_color_saved = 0;
    memset(d->stage_cache, 0, sizeof d->stage_cache);
    for (int i = 0; i < PKR_STAGES; ++i) d->stage_texture[i] = -1;
}

void pkr_set_rs(pkr_device *d, uint32_t state, uint32_t value)
{
    if (state >= 256) return;
    if (d->st.rs[state] != value) { d->st.rs[state] = value; ++d->st.generation; }
}

void pkr_set_tss(pkr_device *d, uint32_t stage, uint32_t type, uint32_t value)
{
    if (stage >= PKR_STAGES || type >= 33) return;
    if (d->st.tss[stage][type] != value) { d->st.tss[stage][type] = value; ++d->st.generation; }
}

void pkr_set_ss(pkr_device *d, uint32_t sampler, uint32_t type, uint32_t value)
{
    if (sampler >= PKR_SAMPLERS || type >= 14) return;
    if (d->st.ss[sampler][type] != value) { d->st.ss[sampler][type] = value; ++d->st.generation; }
}

void pkr_set_transform(pkr_device *d, uint32_t which, const float *m)
{
    float *dst = which == 256 ? d->st.world : which == 2 ? d->st.view : which == 3 ? d->st.proj :
                 which >= 16 && which < 16 + PKR_STAGES ? d->st.texm[which - 16] : NULL;
    if (!dst) return;
    memcpy(dst, m, 64);
    ++d->st.generation;
}

void pkr_set_texture(pkr_device *d, uint32_t stage, pkr_texture *t)
{
    if (stage >= PKR_SAMPLERS) return;
    if (d->st.textures[stage] != t) { d->st.textures[stage] = t; ++d->st.generation; }
}

void pkr_decl_hash(pkr_decl *decl)
{
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)decl->el;
    for (size_t i = 0; i < sizeof decl->el[0] * (size_t)decl->count; ++i) h = (h ^ p[i]) * 16777619u;
    decl->hash = h ^ (uint32_t)decl->count;
}

/* D3DFVF -> elements, as d3d9.dll builds the implicit declaration. */
int pkr_fvf_to_decl(uint32_t fvf, pkr_decl *out)
{
    memset(out, 0, sizeof *out);
    uint16_t offset = 0;
#define EL(type_, usage_, index_, size_) do { pkr_element *e = &out->el[out->count++]; e->stream = 0; e->offset = offset; \
        e->type = (type_); e->method = 0; e->usage = (usage_); e->usage_index = (index_); offset = (uint16_t)(offset + (size_)); } while (0)
    uint32_t pos = fvf & 0x400Eu;
    switch (pos) {
    case 0x002: EL(2, 0, 0, 12); break;                         /* XYZ */
    case 0x004: EL(3, 9, 0, 16); break;                         /* XYZRHW -> POSITIONT */
    case 0x006: case 0x008: case 0x00A: case 0x00C: case 0x00E: {   /* XYZB1..B5 */
        uint32_t betas = (pos - 4) / 2;
        int last_ubyte4 = (fvf & 0x1000u) != 0, last_color = (fvf & 0x8000u) != 0;
        EL(2, 0, 0, 12);
        uint32_t weights = betas - ((last_ubyte4 || last_color) ? 1 : 0);
        if (weights) EL((uint8_t)(weights - 1), 1, 0, 4 * weights);
        if (last_ubyte4) EL(5, 2, 0, 4);
        else if (last_color) EL(4, 2, 0, 4);
        break;
    }
    case 0x4002: EL(3, 0, 0, 16); break;                        /* XYZW */
    default: break;
    }
    if (fvf & 0x010u) EL(2, 3, 0, 12);                          /* NORMAL */
    if (fvf & 0x020u) EL(0, 4, 0, 4);                           /* PSIZE */
    if (fvf & 0x040u) EL(4, 10, 0, 4);                          /* DIFFUSE */
    if (fvf & 0x080u) EL(4, 10, 1, 4);                          /* SPECULAR */
    uint32_t texcoords = (fvf >> 8) & 15u;
    for (uint32_t i = 0; i < texcoords && i < 8; ++i) {
        uint32_t format = (fvf >> (16 + 2 * i)) & 3u;           /* 0: 2, 1: 3, 2: 4, 3: 1 floats */
        static const uint8_t types[4] = {1, 2, 3, 0}, sizes[4] = {8, 12, 16, 4};
        EL(types[format], 5, (uint8_t)i, sizes[format]);
    }
#undef EL
    pkr_decl_hash(out);
    return out->count;
}

void pkr_set_fvf(pkr_device *d, uint32_t fvf)
{
    if (d->st.fvf == fvf && d->st.decl.count) return;
    d->st.fvf = fvf;
    pkr_fvf_to_decl(fvf, &d->st.decl);
    ++d->st.generation;
}

void pkr_set_decl(pkr_device *d, const pkr_decl *decl)
{
    if (!d->st.fvf && d->st.decl.hash == decl->hash && d->st.decl.count == decl->count) return;
    d->st.decl = *decl;
    d->st.fvf = 0;
    ++d->st.generation;
}

void pkr_set_vs(pkr_device *d, pkr_shader *s)
{
    if (d->st.vs != s) { d->st.vs = s; ++d->st.generation; }
}

void pkr_set_ps(pkr_device *d, pkr_shader *s)
{
    if (d->st.ps != s) { d->st.ps = s; ++d->st.generation; }
}

void pkr_set_vs_f(pkr_device *d, uint32_t start, const float *data, uint32_t count)
{
    if (start >= 256) return;
    if (count > 256 - start) count = 256 - start;
    memcpy(d->st.vs_f[start], data, 16u * count);
    if (start < d->st.vs_f_dirty_lo || d->st.vs_f_dirty_hi <= d->st.vs_f_dirty_lo) d->st.vs_f_dirty_lo = start;
    if (start + count > d->st.vs_f_dirty_hi) d->st.vs_f_dirty_hi = start + count;
}

void pkr_set_ps_f(pkr_device *d, uint32_t start, const float *data, uint32_t count)
{
    if (start >= 32) return;
    if (count > 32 - start) count = 32 - start;
    memcpy(d->st.ps_f[start], data, 16u * count);
    if (start + count > d->st.ps_f_dirty) d->st.ps_f_dirty = start + count;
}

void pkr_set_vs_b(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count)
{
    for (uint32_t i = 0; i < count && start + i < 16; ++i) d->st.vs_b[start + i] = data[i] != 0;
}

void pkr_set_ps_b(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count)
{
    for (uint32_t i = 0; i < count && start + i < 16; ++i) d->st.ps_b[start + i] = data[i] != 0;
}

void pkr_set_vs_i(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count)
{
    for (uint32_t i = 0; i < count && start + i < 16; ++i) memcpy(d->st.vs_i[start + i], data + 4 * i, 16);
}

void pkr_set_ps_i(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count)
{
    for (uint32_t i = 0; i < count && start + i < 16; ++i) memcpy(d->st.ps_i[start + i], data + 4 * i, 16);
}

uint32_t pkr_prim_vertices(uint32_t type, uint32_t prims)
{
    switch (type) {
    case 1: return prims;               /* points */
    case 2: return prims * 2;           /* line list */
    case 3: return prims + 1;           /* line strip */
    case 4: return prims * 3;           /* triangle list */
    case 5: case 6: return prims + 2;   /* strip, fan */
    default: return 0;
    }
}

/* debug.pk.trace=N (a new N each time): the draws of the next frame. */
#include <sys/system_properties.h>
int pkr_trace_frame;
static uint32_t trace_seen_frame = 0xFFFFFFFFu;
static char trace_last[92];

void pkr_trace_poll(pkr_device *d)
{
    if (d->frame == trace_seen_frame) return;
    trace_seen_frame = d->frame;
    pkr_trace_frame = 0;
    if (d->frame % 30) return;
    char v[92] = "";
    __system_property_get("debug.pk.trace", v);
    if (v[0] && strcmp(v, trace_last)) {
        strcpy(trace_last, v);
        pkr_trace_frame = 1;
        PKR_LOG("trace: frame %u", d->frame);
    }
}

static void trace_draw(const pkr_device *d, const pkr_draw *dr)
{
    const pkr_state *s = &d->st;
    char decl[256];
    int n = 0;
    for (int i = 0; i < s->decl.count && n < 200; ++i)
        n += snprintf(decl + n, sizeof decl - (size_t)n, " %u:%u/%u/%u@%u", s->decl.el[i].stream, s->decl.el[i].usage,
            s->decl.el[i].usage_index, s->decl.el[i].type, s->decl.el[i].offset);
    PKR_LOG("draw prim %u count %u idx %d base %d | vs %u ps %u fvf %X decl[%s ] | rt %s %ux%u depth %s | vp %d,%d %dx%d | "
        "tex0 %p %ux%u fmt %u tex1 %p | op0 %u/%u/%u a %u/%u/%u op1 %u | blend %u %u/%u/%u z %u/%u/%u cull %u | fog %u/%u lit %u | atest %d",
        dr->primitive, dr->count, dr->indexed, dr->base_vertex, dr->vs ? dr->vs->id : 0, dr->ps ? dr->ps->id : 0, s->fvf, decl,
        s->color.tex ? "tex" : s->color.none ? "none" : "bb", s->color.tex ? s->color.tex->width : d->bb_width,
        s->color.tex ? s->color.tex->height : d->bb_height, s->depth.tex ? "tex" : s->depth.none ? "none" : "bb",
        s->viewport.x, s->viewport.y, s->viewport.w, s->viewport.h,
        (void *)s->textures[0], s->textures[0] ? s->textures[0]->width : 0, s->textures[0] ? s->textures[0]->height : 0,
        s->textures[0] ? s->textures[0]->d3dfmt : 0, (void *)s->textures[1],
        s->tss[0][1], s->tss[0][2], s->tss[0][3], s->tss[0][4], s->tss[0][5], s->tss[0][6], s->tss[1][1],
        s->rs[27], s->rs[171], s->rs[19], s->rs[20], s->rs[7], s->rs[14], s->rs[23], s->rs[22], s->rs[28], s->rs[140], s->rs[137],
        dr->alpha_func);
    if (dr->ps) {
        /* Every sampler the pixel shader reads, and each shader's GLSL once per trace. */
        for (uint32_t i = 0; i < 16; ++i) {
            if (!(dr->ps->samplers & (1u << i))) continue;
            const pkr_texture *t = s->textures[i];
            PKR_LOG("  sampler %u (type %u): %p %ux%u fmt %u kind %d rt %d levels %u swizzle %u%u%u%u", i,
                (dr->ps->sampler_types >> (2 * i)) & 3u, (void *)t, t ? t->width : 0, t ? t->height : 0, t ? t->d3dfmt : 0,
                t ? (int)t->kind : -1, t ? t->render_target : -1, t ? t->levels : 0,
                t ? t->swizzle[0] : 0, t ? t->swizzle[1] : 0, t ? t->swizzle[2] : 0, t ? t->swizzle[3] : 0);
        }
    }
    static uint32_t dumped[64];
    static uint32_t dumped_frame;
    if (dumped_frame != d->frame) { memset(dumped, 0, sizeof dumped); dumped_frame = d->frame; }
    const pkr_shader *halves[2] = { dr->vs, dr->ps };
    for (int h = 0; h < 2; ++h) {
        const pkr_shader *sh = halves[h];
        if (!sh) continue;
        int seen = 0, slot = -1;
        for (int i = 0; i < 64; ++i) {
            if (dumped[i] == sh->id) { seen = 1; break; }
            if (!dumped[i] && slot < 0) slot = i;
        }
        if (seen || slot < 0) continue;
        dumped[slot] = sh->id;
        PKR_LOG("  %s shader %u (%u.%u, %s) GLSL:\n%s", sh->pixel ? "pixel" : "vertex", sh->id, sh->major, sh->minor,
            sh->lib->name, pkr_shader_text(sh));
    }
}

void pkr_draw_primitive(pkr_device *d, uint32_t type, uint32_t start, uint32_t prims, int indexed,
    int32_t base_vertex, uint32_t min_index, uint32_t vertices)
{
    if (!prims || !d->st.decl.count) return;
    if (d->st.color.none && d->st.depth.none) return;
    extern int pk_port_menu_cursor(void);
    if (d->st.textures[0] && d->st.textures[0]->menu_cursor && !pk_port_menu_cursor()) return;
    extern float pk_weapon_fov_clip_scale(void);
    pkr_draw draw;
    memset(&draw, 0, sizeof draw);
    draw.primitive = type;
    draw.indexed = indexed && d->st.indices;
    draw.start = start;
    draw.count = pkr_prim_vertices(type, prims);
    draw.base_vertex = base_vertex;
    draw.min_index = min_index;
    draw.vertex_count = vertices;
    draw.vs = d->st.vs;
    draw.ps = pkr_shader_for_textures(d->st.ps, &d->st);
    draw.clip_scale = pk_weapon_fov_clip_scale();
    const uint32_t *rs = d->st.rs;
    uint32_t func = rs[25], ref = rs[24] & 255u;
    /* Clamped 8-bit alpha makes GEQUAL 0 and LEQUAL 255 pass for every output. */
    if (rs[15] && func != 8 && !(func == 7 && ref == 0) && !(func == 4 && ref == 255) && func >= 1 && func <= 7) {
        draw.alpha_func = (int)func;
        draw.alpha_ref = (float)ref;
    }
    /* Vertex fog reaches a pre-3.0 pixel stage through the vertex half's oFog;
     * a vertex shader without oFog leaves nothing to blend (and nothing to link). */
    extern int pkr_shader_writes_fog(const pkr_shader *vs);
    draw.fog = rs[28] != 0 && (!draw.ps || draw.ps->major < 3) && pkr_shader_writes_fog(draw.vs);
    if (!draw.vs || !draw.ps) pkr_ff_key_build(d, &draw, &draw.ff, !draw.vs, !draw.ps);
    if (pkr_trace_frame) trace_draw(d, &draw);
    if (d->ui_split && !d->ui_promoted && !d->st.color.tex && !d->st.color.none && d->be->ui_promote) {
        int pretransformed = 0;
        for (int i = 0; i < d->st.decl.count; ++i)
            if (d->st.decl.el[i].usage == 9 && d->st.decl.el[i].usage_index == 0) pretransformed = 1;
        if (pretransformed) {
            d->be->ui_promote(d);
            d->ui_promoted = 1;
            static int logged;
            if (!logged++) {
                uint32_t w, h;
                pkr_scene_dimensions(d, &w, &h);
                PKR_LOG("world %ux%u -> interface %ux%u, FSR1 %s", w, h,
                    d->bb_width, d->bb_height, pkr_fsr_world() ? "on" : "off");
            }
        }
    }
    d->be->draw(d, &draw);
    d->st.vs_f_dirty_lo = 256; d->st.vs_f_dirty_hi = 0; d->st.ps_f_dirty = 0;
}

int pkr_backend_copy_slice(pkr_device *d, pkr_texture *src, pkr_texture *dst, uint32_t z)
{
    return d->be->tex_copy_slice ? d->be->tex_copy_slice(d, src, dst, z) : 0;
}

/* Quarter resolution, capped along the long axis to bound the filter cost on tablets. */
void pkr_hit_blur_size(uint32_t src_w, uint32_t src_h, uint32_t *width, uint32_t *height)
{
    const uint32_t cap = 448;
    uint32_t span = src_w > src_h ? src_w : src_h;
    if (span < 4 * cap) span = 4 * cap;
    *width = (uint32_t)(((uint64_t)src_w * cap + span - 1) / span);
    *height = (uint32_t)(((uint64_t)src_h * cap + span - 1) / span);
}

/* View fields set by WORLD.SetRenderTarget (Engine.dll 0x10120580).
 * TPlayerHit provides three weights: alpha/2, alpha/2, 1-alpha. */
float pkr_hit_blur_strength(uint32_t view)
{
    if (!pkr_dev || !pkr_dev->be->hit_blur || MEM32(view + 0xA86C) != 3) return -1.0f;
    float weights[3];
    memcpy(weights, GPTR(view + 0xA87C), sizeof weights);
    float strength = weights[0] + weights[1];
    if (!(strength >= 0.0f && strength <= 1.0f) || weights[0] != weights[1] ||
            !(fabsf(strength + weights[2] - 1.0f) <= 0.00001f)) return -1.0f;
    return strength;
}

/* Called after the normal world draw and before View::Render's remaining post effects and HUD. */
void pkr_hit_blur_view(uint32_t view, float strength)
{
    pkr_device *d = pkr_dev;
    if (!d->in_frame || d->st.color.none || d->st.color.tex || strength <= 0.0f) {
        d->hit_blur.view = 0;
        return;
    }
    int same_view = d->hit_blur.view == view && d->hit_blur.ui == d->ui_promoted;
    if (same_view && d->hit_blur.frame == d->frame) return;
    /* A renewed hit restarts the Lua fade and gets a fresh history. */
    int consecutive = same_view && d->frame - d->hit_blur.frame == 1 && strength <= d->hit_blur.strength;
    unsigned slot = d->hit_blur.next;
    /* Equal halves in the reduced pass give the prior image strength / 2 after compositing. */
    if (!d->be->hit_blur(d, slot, consecutive ? 0.5f : 0.0f, strength)) {
        d->hit_blur.view = 0;
        return;
    }
    d->hit_blur.view = view;
    d->hit_blur.frame = d->frame;
    d->hit_blur.ui = d->ui_promoted;
    d->hit_blur.strength = strength;
    d->hit_blur.next = slot ^ 1u;
}
