/* The engine's shaders as native programs.
 *
 * tools/build_shaders.py translated every shader of the game on the PC
 * (pkr_shaderlib.h); a shader the engine creates is looked up by the hash of
 * its bytecode (one the library lacks, from a mod, is translated on the
 * device by the same translator) and carries the library entry: GLSL
 * ES for OpenGL ES, SPIR-V for Vulkan, inputs, samplers, the packing of its
 * constant registers. Variants are constants of the same program (pkr_spec.h):
 * vertex input decoding, alpha test and fog for pixel halves. */
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "pkr_spec.h"
#include "../host/host.h"
#include <stdio.h>
#include <stdlib.h>

/* ----------------------------------------------------- bytecode size */
/* Operand counts from MojoShader's instruction table; SM1 has no length field.
 * tools/build_shaders.py walks the same way, so both hash the same bytes. */
static const int8_t sm1_operands[] = {
     0,  2,  3,  3,  4,  3,  2,  2,  3,  3,  3,  3,  3,  3,  2,  2,
     2,  3,  4,  2,  3,  3,  3,  3,  3,  1,  2,  2,  0,  0,  1,  2,
     3,  3,  4,  2,  2,  4,  1,  0,  1,  2,  0,  0,  0,  2,  2,  2,
     5, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
     1,  1,  1,  2,  2,  2,  2,  2,  2,  2,  2, -1,  3,  2,  2,  2,
     4,  5,  2,  2,  2,  2,  2,  1,  4,  3,  4,  2,  2,  5,  3,  3,
     1,
};

uint32_t pkr_bytecode_size(uint32_t va)
{
    if (!va || (va & 3) || !void_vm_readable(va, 4)) return 0;
    uint32_t version = MEM32(va), type = version >> 16;
    uint32_t major = (version >> 8) & 255, minor = version & 255;
    if ((type != 0xFFFF && type != 0xFFFE) || major < 1 || major > 3 || (major == 1 && minor > 4)) return 0;
    const uint32_t limit = 1u << 20;
    for (uint32_t offset = 1; offset < limit;) {
        uint64_t address = (uint64_t)va + 4ull * offset;
        if (address + 4 > 0x100000000ull || !void_vm_readable((uint32_t)address, 4)) return 0;
        uint32_t token = MEM32((uint32_t)address);
        if (token == 0x0000FFFFu) return 4 * (offset + 1);
        if (token & 0x80000000u) return 0;
        uint32_t opcode = token & 0xFFFF, operands;
        if (opcode == 0xFFFE) operands = (token >> 16) & 0x7FFF;
        else if (token == 0x0000FFFDu) {
            if (type != 0xFFFF || major != 1 || minor != 4) return 0;
            operands = 0;
        } else {
            if (opcode >= sizeof sm1_operands / sizeof sm1_operands[0] || sm1_operands[opcode] < 0) return 0;
            uint32_t minimum = (uint32_t)sm1_operands[opcode];
            if (major == 1) {
                if (token & 0x1F000000u) return 0;
                operands = ((opcode == 64 || opcode == 66) && type == 0xFFFF && minor == 4) ? 2 : minimum;
            } else {
                if (opcode == 64) minimum = 2;
                if (opcode == 66) minimum = 3;
                if (opcode == 37 && major >= 3) minimum = 2;
                if (token & 0x10000000u) { if (major < 3) return 0; ++minimum; }
                operands = (token >> 24) & 15;
                if (operands < minimum) return 0;
            }
        }
        uint32_t words = 1 + operands;
        if (words > limit - offset || address + 4ull * words > 0x100000000ull ||
            !void_vm_readable((uint32_t)address, 4 * words)) return 0;
        offset += words;
    }
    return 0;
}

/* ---------------------------------------------------------- shaders */
static uint32_t shader_ids;

pkr_shader *pkr_shader_create(pkr_device *d, int pixel, const uint8_t *bytecode, uint32_t size)
{
    (void)d;
    const pkr_lib_shader *lib = pkr_lib_shader_for(pixel, bytecode, size);
    if (!lib) return NULL;
    return pkr_shader_from_library(lib, bytecode);
}

pkr_shader *pkr_shader_from_library(const pkr_lib_shader *lib, const uint8_t *bytecode)
{
    pkr_shader *s = (pkr_shader *)calloc(1, sizeof *s);
    s->lib = lib;
    s->pixel = lib->pixel;
    s->major = lib->major;
    s->minor = lib->minor;
    s->hash = (uint32_t)lib->hash;
    s->samplers = lib->samplers;
    s->sampler_types = lib->sampler_types;
    s->id = ++shader_ids;
    if (bytecode && s->pixel && s->major == 1 && s->samplers) {
        s->bytecode = malloc(lib->size);
        memcpy(s->bytecode, bytecode, lib->size);
    }
    return s;
}

pkr_shader *pkr_shader_for_textures(pkr_shader *s, const pkr_state *st)
{
    if (!s || !s->bytecode) return s;
    uint32_t targets = 0;
    for (uint32_t stage = 0, used = s->samplers; used && stage < PKR_STAGES; ++stage, used >>= 1) {
        const pkr_texture *tex = st->textures[stage];
        if ((used & 1u) && tex && (uint32_t)tex->kind != ((s->sampler_types >> (2 * stage)) & 3u))
            targets |= ((uint32_t)tex->kind + 1) << (2 * stage);
    }
    if (!targets) return s;
    for (pkr_shader *v = s->next_variant; v; v = v->next_variant)
        if (v->targets == targets) return v;
    const pkr_lib_shader *lib = pkr_lib_sampler_variant(s->lib, s->bytecode, targets);
    if (!lib) return s;
    pkr_shader *v = pkr_shader_from_library(lib, NULL);
    v->targets = targets;
    v->next_variant = s->next_variant;
    s->next_variant = v;
    return v;
}

void pkr_shader_release(pkr_device *d, pkr_shader *s)
{
    while (s) {
        pkr_shader *next = s->next_variant;
        if (d && d->be->shader_destroy) d->be->shader_destroy(d, s);
        free(s->bytecode);
        free(s);
        s = next;
    }
}

const char *pkr_shader_text(const pkr_shader *s) { return s->lib->text; }

int pkr_shader_writes_fog(const pkr_shader *vs) { return vs ? vs->lib->writes_fog : 1; }

int pkr_shader_attribute(const pkr_shader *vs, int index, int *usage, int *usage_index)
{
    if (index < 0 || index >= vs->lib->attr_count) return 0;
    *usage = vs->lib->attr_usage[index];
    *usage_index = vs->lib->attr_index[index];
    return 1;
}

int pkr_shader_attribute_count(const pkr_shader *vs) { return vs->lib->attr_count; }

/* Packed constants of a stage for this shader: float block then ints then
 * bools (std140: 16 bytes each). Returns the byte size written to `out`. */
uint32_t pkr_shader_pack_constants(const pkr_shader *s, const pkr_state *st, uint8_t *out, uint32_t cap)
{
    const pkr_lib_shader *x = s->lib;
    uint32_t total = 16u * (uint32_t)(x->f_total + x->i_total + x->b_total);
    if (total > cap) return 0;
    memset(out, 0, total);
    const pkr_lib_map *map = x->maps;
    const float (*f)[4] = s->pixel ? (const float (*)[4])st->ps_f : (const float (*)[4])st->vs_f;
    uint32_t fmax = s->pixel ? 32 : 256;
    /* reg and dst rise together, so the registers in range are a prefix of the
     * map: one copy a map instead of one a register. */
    for (int k = 0; k < x->fmap_count; ++k, ++map) {
        uint32_t reg = (uint32_t)map->reg, dst = (uint32_t)map->dst, n = map->count > 0 ? (uint32_t)map->count : 0;
        if (reg >= fmax || dst >= (uint32_t)x->f_total) continue;
        if (n > fmax - reg) n = fmax - reg;
        if (n > (uint32_t)x->f_total - dst) n = (uint32_t)x->f_total - dst;
        memcpy(out + 16 * dst, f[reg], 16 * n);
    }
    for (int k = 0; k < x->texbem_count; ++k) {
        uint32_t stage = x->texbem_stage[k], dst = x->texbem_dst[k];
        if (stage >= PKR_STAGES || dst + 1 >= x->f_total) continue;
        float *m = (float *)(out + 16 * dst);
        memcpy(&m[0], &st->tss[stage][7], 4); memcpy(&m[1], &st->tss[stage][8], 4);
        memcpy(&m[2], &st->tss[stage][9], 4); memcpy(&m[3], &st->tss[stage][10], 4);
        memcpy(&m[4], &st->tss[stage][22], 4); memcpy(&m[5], &st->tss[stage][23], 4);
    }
    uint8_t *ip = out + 16u * x->f_total;
    const int32_t (*iv)[4] = s->pixel ? st->ps_i : st->vs_i;
    for (int k = 0; k < x->imap_count; ++k, ++map) {
        uint32_t reg = (uint32_t)map->reg, dst = (uint32_t)map->dst, n = map->count > 0 ? (uint32_t)map->count : 0;
        if (reg >= 16 || dst >= (uint32_t)x->i_total) continue;
        if (n > 16 - reg) n = 16 - reg;
        if (n > (uint32_t)x->i_total - dst) n = (uint32_t)x->i_total - dst;
        memcpy(ip + 16 * dst, iv[reg], 16 * n);
    }
    uint8_t *bp = ip + 16u * x->i_total;
    const int32_t *bv = s->pixel ? st->ps_b : st->vs_b;
    for (int k = 0; k < x->bmap_count; ++k, ++map)
        for (int r = 0; r < map->count; ++r) {
            uint32_t reg = (uint32_t)map->reg + (uint32_t)r, dst = (uint32_t)map->dst + (uint32_t)r;
            if (reg < 16 && dst < x->b_total) { int32_t v = bv[reg] != 0; memcpy(bp + 16 * dst, &v, 4); }
        }
    return total;
}

/* ------------------------------------------------------- variants */
/* How a vertex input of this element type reaches the shader: OpenGL ES
 * converts integer types itself and has no BGRA attribute; Vulkan reads the
 * integer types through UNORM/SNORM formats (USCALED/SSCALED are optional,
 * Adreno has none) and the shader scales them back. */
uint8_t pkr_decode_mode(uint8_t type, int vulkan)
{
    if (type == 4) return PKR_DECODE_BGRA;
    if (!vulkan) return PKR_DECODE_NONE;
    switch (type) {
    case 5: return PKR_DECODE_UBYTE4;
    case 6: return PKR_DECODE_SHORT2;
    case 7: return PKR_DECODE_SHORT4;
    case 13: return PKR_DECODE_UDEC3;
    default: return PKR_DECODE_NONE;
    }
}

/* The declaration element that feeds input location `loc` of the draw's
 * vertex half (a shader's attribute list, or the fixed-function locations). */
const pkr_element *pkr_input_element(const pkr_decl *decl, const pkr_shader *vs, uint32_t loc)
{
    if (!vs) {
        for (int i = 0; i < decl->count; ++i)
            if (pkr_ff_input_location(decl->el[i].usage, decl->el[i].usage_index) == (int)loc) return &decl->el[i];
        return NULL;
    }
    int u, ui;
    if (!pkr_shader_attribute(vs, (int)loc, &u, &ui)) return NULL;
    for (int i = 0; i < decl->count; ++i)
        if (decl->el[i].usage == u && decl->el[i].usage_index == ui) return &decl->el[i];
    return NULL;
}

/* Decode modes of every input location (3 bits each in the returned key). */
uint64_t pkr_decode_modes(const pkr_decl *decl, const pkr_shader *vs, int vulkan, uint8_t modes[16])
{
    uint64_t key = 0;
    for (uint32_t loc = 0; loc < 16; ++loc) {
        const pkr_element *e = pkr_input_element(decl, vs, loc);
        modes[loc] = e ? pkr_decode_mode(e->type, vulkan) : 0;
        key |= (uint64_t)modes[loc] << (3 * loc);
    }
    return key;
}

/* OpenGL ES text of a library program: the version, the variant constants
 * as #define lines, the body. malloc'ed. */
char *pkr_gles_program_text(const char *body, const char *defines)
{
    size_t n = strlen(body) + strlen(defines) + 64; /* PKR_RENDERFIX1: cache revision prefix */
    char *out = (char *)malloc(n);
    snprintf(out, n, "#version 310 es\n// PKR_RENDERFIX1 cache v2\n%s%s", defines, body);
    return out;
}

/* #define lines of the game shaders' variant constants. */
void pkr_shader_defines(char *out, size_t cap, int pixel, const uint8_t modes[16], int alpha_func, int fog)
{
    size_t n = 0;
    if (pixel) {
        snprintf(out, cap, "#define PKR_ALPHA_FUNC %d\n#define PKR_FOG %d\n", alpha_func, fog);
        return;
    }
    out[0] = 0;
    for (int loc = 0; loc < 16 && n < cap; ++loc)
        n += (size_t)snprintf(out + n, cap - n, "#define PKR_IN_%d %d\n", loc, modes ? modes[loc] : 0);
}
