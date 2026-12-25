/* Direct3D 9 shader bytecode -> GLSL for the native renderer (pkr_translate.h).
 *
 * MojoShader (reference/mojoshader, GLSL ES 3 profile, built with
 * MOJOSHADER_FLIP_RENDERTARGET and MOJOSHADER_DEPTH_CLIPPING) translates the
 * bytecode. The text fixes: ps_1_x texture-coordinate varyings, pixel
 * precision, address-register moves, SM1/2 colour saturation, PS1 constant
 * range, pre-3.0 oFog naming, DEF constant arrays, explicit layouts. The
 * variants are constants of the program:
 *   vertex  PKR_IN_<n>       decode of input n (BGRA swizzle, integer formats)
 *   pixel   PKR_ALPHA_FUNC   alpha test (D3DCMP_*, 0 off), PKR_FOG fog blend
 * Vulkan reads them as specialization constants (#ifdef VULKAN), OpenGL ES
 * gets #define lines in front of the text. Every vertex shader declares and
 * initialises all standard varyings (colours, eight texture coordinates,
 * fog), so any pixel half links with it. */
#include "pkr_translate.h"
#include "mojoshader.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------- string helpers */
static char *xstrdup(const char *s) { size_t n = strlen(s) + 1; char *d = (char *)malloc(n); memcpy(d, s, n); return d; }

static char *insert_before(const char *src, const char *anchor, const char *text)
{
    const char *at = strstr(src, anchor);
    size_t head = at ? (size_t)(at - src) : strlen(src), len = strlen(src), n = strlen(text);
    char *out = (char *)malloc(len + n + 1);
    memcpy(out, src, head);
    memcpy(out + head, text, n);
    strcpy(out + head + n, src + head);
    return out;
}

static char *replace_all(const char *src, const char *what, const char *with)
{
    size_t wl = strlen(what), nl = strlen(with), count = 0;
    for (const char *p = strstr(src, what); p; p = strstr(p + wl, what)) ++count;
    char *out = (char *)malloc(strlen(src) + count * (nl > wl ? nl - wl : 0) + 1), *w = out;
    for (const char *p = src;;) {
        const char *at = strstr(p, what);
        if (!at) { strcpy(w, p); break; }
        memcpy(w, p, (size_t)(at - p)); w += at - p;
        memcpy(w, with, nl); w += nl;
        p = at + wl;
    }
    return out;
}

typedef int (*line_fn)(const char *line, size_t n, char *out, void *ctx);
static char *map_lines(const char *src, line_fn fn, void *ctx)
{
    size_t len = strlen(src);
    char *out = (char *)malloc(len * 2 + 8192), *w = out;
    for (const char *line = src; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line + 1) : strlen(line);
        int written = fn(line, n, w, ctx);
        if (written >= 0) w += written;
        else { memcpy(w, line, n); w += n; }
        line += n;
    }
    *w = 0;
    return out;
}

/* Text inserted right after the opening brace of main(). */
static char *insert_after_main_brace(const char *src, const char *text)
{
    const char *mainp = strstr(src, "void main()");
    const char *brace = mainp ? strchr(mainp, '{') : NULL;
    if (!brace || !*text) return xstrdup(src);
    size_t at = (size_t)(brace + 1 - src), n = strlen(text);
    char *out = (char *)malloc(strlen(src) + n + 2);
    memcpy(out, src, at);
    out[at] = '\n';
    memcpy(out + at + 1, text, n);
    strcpy(out + at + 1 + n, src + at);
    return out;
}

/* ------------------------------------- fixes of the run-time translation */
static char *fix_pixel_varyings(const char *src)
{
    char decls[2048] = "", moved[2048] = "";
    size_t dn = 0, mn = 0;
    for (const char *p = strstr(src, "io_"); p; p = strstr(p + 3, "io_")) {
        if (p > src && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) continue;
        unsigned u, i;
        if (sscanf(p, "io_%u_%u", &u, &i) != 2) continue;
        char decl[48];
        snprintf(decl, sizeof decl, "in highp vec4 io_%u_%u;", u, i);
        if (strstr(src, decl) || strstr(decls, decl)) continue;
        dn += (size_t)snprintf(decls + dn, sizeof decls - dn, "%s\n", decl);
    }
    size_t len = strlen(src);
    char *body = (char *)malloc(len + 1), *w = body;
    for (const char *line = src; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line + 1) : strlen(line);
        char name[32];
        unsigned u, i;
        if (!strncmp(line, "vec4 ps_", 8) && sscanf(line, "vec4 %31[a-z_0-9] = io_%u_%u;", name, &u, &i) == 3) {
            w += sprintf(w, "vec4 %s;\n", name);
            mn += (size_t)snprintf(moved + mn, sizeof moved - mn, "\t%s = io_%u_%u;\n", name, u, i);
        } else { memcpy(w, line, n); w += n; }
        line += n;
    }
    *w = 0;
    if (!dn && !mn) return body;
    char *with_decls = insert_before(body, "void main()", decls);
    free(body);
    if (!mn) return with_decls;
    char *out = insert_after_main_brace(with_decls, moved);
    free(with_decls);
    return out;
}

static char *fix_pixel_precision(const char *src)
{
    const char *old = "precision mediump float;", *at = strstr(src, old);
    if (!at) return xstrdup(src);
    const char *precision = "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
                            "precision highp samplerCube;\nprecision highp sampler3D;";
    size_t head = (size_t)(at - src);
    char *out = (char *)malloc(strlen(src) + strlen(precision) + 1);
    memcpy(out, src, head);
    strcpy(out + head, precision);
    strcpy(out + head + strlen(precision), at + strlen(old));
    return out;
}

/* VS1 MOV to a0 rounds down. Painkiller's palette shaders bias the
 * packed blend indices before MOV, so nearest rounding selects the
 * wrong matrix row. VS2+ MOVA is already emitted by MojoShader. */
static int address_line(const char *line, size_t n, char *w, void *ctx)
{
    (void)ctx;
    const char *p = line;
    while (*p == '\t' || *p == ' ') ++p;
    char mask[8];
    int prefix = 0;
    if (sscanf(p, "vs_a0.%7[xyzw] = %n", mask, &prefix) == 1 && prefix > 0 &&
        strncmp(p + prefix, "int(", 4) && strncmp(p + prefix, "ivec", 4)) {
        const char *expr = p + prefix, *semi = strchr(expr, ';');
        if (semi && semi < line + n) {
            size_t comps = strlen(mask);
            int k = sprintf(w, "%.*s", (int)(p - line), line);
            if (comps == 1) k += sprintf(w + k, "vs_a0.%s = int(floor(%.*s));\n", mask, (int)(semi - expr), expr);
            else k += sprintf(w + k, "vs_a0.%s = ivec%zu(floor(%.*s));\n", mask, comps, (int)(semi - expr), expr);
            return k;
        }
    }
    return -1;
}

/* SM1/2 vertex colours are saturated before interpolation, at every exit. */
static char *fix_vertex_color_range(const char *src)
{
    char tail[160] = "";
    if (strstr(src, "#define vs_oD0 ")) strcat(tail, "\tvs_oD0 = clamp(vs_oD0, 0.0, 1.0);\n");
    if (strstr(src, "#define vs_oD1 ")) strcat(tail, "\tvs_oD1 = clamp(vs_oD1, 0.0, 1.0);\n");
    const char *mainp = strstr(src, "void main()");
    const char *brace = mainp ? strchr(mainp, '{') : NULL;
    if (!*tail || !brace) return xstrdup(src);
    size_t exits = 1;
    for (const char *p = brace; (p = strstr(p, "return;")); p += 7) ++exits;
    char *out = (char *)malloc(strlen(src) + exits * strlen(tail) + 1), *w = out;
    size_t head = (size_t)(brace + 1 - src);
    memcpy(w, src, head); w += head;
    unsigned depth = 1;
    const char *p = brace + 1;
    for (; *p && depth; ++p) {
        if (*p == '{') ++depth;
        if (*p == '}' && !--depth) { strcpy(w, tail); w += strlen(tail); }
        if (!strncmp(p, "return;", 7)) { strcpy(w, tail); w += strlen(tail); }
        *w++ = *p;
    }
    strcpy(w, p);
    return out;
}

/* PS1 constants have range [-1,1], DEF literals included. */
static int constant_line(const char *line, size_t n, char *w, void *ctx)
{
    (void)ctx;
    const char *end = memchr(line, '\n', n);
    unsigned index;
    int prefix = 0, literal = 0;
    if (sscanf(line, "#define ps_c%u %n", &index, &prefix) != 1 || !prefix || !isspace((unsigned char)line[prefix - 1])) {
        prefix = 0;
        if (sscanf(line, "const vec4 ps_c%u = %n", &index, &prefix) == 1 && prefix) literal = 1;
    }
    const char *stop = literal ? strchr(line + prefix, ';') : end;
    if (!stop && !literal) stop = line + n;
    if (prefix && stop && stop <= line + n) {
        int k = sprintf(w, "%.*sclamp(%.*s, -1.0, 1.0)%s", prefix, line, (int)(stop - line - prefix), line + prefix, literal ? ";" : "");
        if (end) w[k++] = '\n';
        return k;
    }
    return -1;
}

/* Shaders stored without a constant table cannot use relative constant
 * addressing in MojoShader: give them a synthetic CTAB over every register. */
static uint8_t *with_synthetic_ctab(const uint8_t *code, uint32_t size, int pixel, uint32_t *out_size)
{
    uint32_t regs = pixel ? 224 : 256;
    uint8_t blob[128];
    memset(blob, 0, sizeof blob);
    uint32_t *w = (uint32_t *)blob;
    const char *target = pixel ? "ps_3_0" : "vs_3_0";
    w[0] = 28; w[1] = 80; memcpy(&w[2], code, 4); w[3] = 1; w[4] = 28; w[5] = 0; w[6] = 96;
    w[7] = 72; w[8] = 2u; w[9] = regs; w[10] = 48; w[11] = 0;
    w[12] = 1u | (3u << 16); w[13] = 1u | (4u << 16); w[14] = regs; w[15] = 0;
    memcpy(blob + 72, "void_c", 7);
    memcpy(blob + 80, "void host", 10);
    memcpy(blob + 96, target, 7);
    uint32_t comment_dwords = 1 + 104 / 4;
    *out_size = size + 4 * (1 + comment_dwords);
    uint8_t *out = (uint8_t *)malloc(*out_size);
    memcpy(out, code, 4);
    uint32_t token = 0xFFFEu | (comment_dwords << 16), fourcc = 0x42415443u;   /* 'CTAB' */
    memcpy(out + 4, &token, 4);
    memcpy(out + 8, &fourcc, 4);
    memcpy(out + 12, blob, 104);
    memcpy(out + 12 + 104, code + 4, size - 4);
    return out;
}

/* ---------------------------------------------------- layouts */
static int varying_location(unsigned usage, unsigned index)
{
    if (usage == 10 && index < 2) return (int)index;          /* COLOR0/1 */
    if (usage == 5 && index < 8) return 2 + (int)index;       /* TEXCOORD0-7 */
    if (usage == 11 && index == 0) return 10;                 /* FOG */
    return 11 + (int)((usage * 3 + index) % 5);               /* the rest (rare) */
}

typedef struct layout_ctx { const MOJOSHADER_parseData *pd; int pixel; } layout_ctx;

static int layout_line(const char *line, size_t n, char *w, void *opaque)
{
    layout_ctx *c = (layout_ctx *)opaque;
    const char *stage = c->pixel ? "ps" : "vs";
    char name[64];
    unsigned u, i, size;
    if (!c->pixel && c->pd->major_ver < 3) {
        if (!strncmp(line, "out highp float io_4_2;", 23)) return 0;
        if (!strncmp(line, "#define vs_oPts io_4_2", 22))
            return sprintf(w, "#define vs_oPts gl_PointSize\n");
    }
    if (sscanf(line, "uniform vec4 %63[a-z_0-9][%u];", name, &size) == 2 && strstr(name, "_uniforms_vec4"))
        return sprintf(w, "/*pkr:f*/vec4 %s[%u];\n", name, size);
    if (sscanf(line, "uniform ivec4 %63[a-z_0-9][%u];", name, &size) == 2 && strstr(name, "_uniforms_ivec4"))
        return sprintf(w, "/*pkr:i*/ivec4 %s[%u];\n", name, size);
    if (sscanf(line, "uniform bool %63[a-z_0-9][%u];", name, &size) == 2 && strstr(name, "_uniforms_bool"))
        return sprintf(w, "/*pkr:b*/bool %s[%u];\n", name, size);
    if (!strncmp(line, "uniform float vpFlip;", 21)) return 0;
    if (!strncmp(line, "uniform vec2 vposFlip;", 22)) return sprintf(w, "#define vposFlip port_vpos.xy\n");
    char type[32];
    unsigned reg;
    if (sscanf(line, "uniform %31s %63[a-z_0-9];", type, name) == 2 && !strncmp(type, "sampler", 7)) {
        char want[8];
        snprintf(want, sizeof want, "%s_s", stage);
        if (!strncmp(name, want, 4) && sscanf(name + 4, "%u", &reg) == 1)
            return sprintf(w, "layout(binding = %u) uniform highp %s %s;\n", (c->pixel ? 4u : 20u) + reg, type, name);
    }
    if (!c->pixel && sscanf(line, "in vec4 %63[a-z_0-9];", name) == 1) {
        for (int a = 0; a < c->pd->attribute_count; ++a)
            if (c->pd->attributes[a].name && !strcmp(c->pd->attributes[a].name, name))
                return sprintf(w, "layout(location = %d) in vec4 %s;\n", a, name);
    }
    const char *q = line;
    while (*q == ' ' || *q == '\t') ++q;
    int is_out = !strncmp(q, "out highp vec4 io_", 18), is_in = !strncmp(q, "in highp vec4 io_", 17);
    int is_outf = !strncmp(q, "out highp float io_", 19);
    if ((is_out || is_in || is_outf) && sscanf(strstr(q, "io_"), "io_%u_%u", &u, &i) == 2) {
        int loc = varying_location(u, i);
        if (is_outf) return sprintf(w, "layout(location = %d) out highp vec4 io_%u_%u;\n", loc, u, i);
        return sprintf(w, "layout(location = %d) %.*s", loc, (int)(n - (size_t)(q - line)), q);
    }
    return -1;
}

static char *gather_blocks(const char *src, int pixel)
{
    char members[4096] = "";
    size_t mn = 0;
    size_t len = strlen(src);
    char *body = (char *)malloc(len + 1), *w = body;
    for (const char *line = src; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line + 1) : strlen(line);
        if (!strncmp(line, "/*pkr:", 6) && n > 9)
            mn += (size_t)snprintf(members + mn, sizeof members - mn, "\t%.*s", (int)(n - 9), line + 9);
        else { memcpy(w, line, n); w += n; }
        line += n;
    }
    *w = 0;
    char block[4800];
    int k = snprintf(block, sizeof block,
        "layout(std140, binding = 3) uniform PKR_PORT { vec4 port_flip; vec4 port_alpha; vec4 port_fog_color; vec4 port_vpos; };\n"
        "#define vpFlip port_flip.x\n");
    if (mn) snprintf(block + k, sizeof block - (size_t)k, "layout(std140, binding = %d) uniform PKR_%s_CONST {\n%s};\n",
        pixel ? 1 : 0, pixel ? "PS" : "VS", members);
    char *out = insert_before(body, "void main()", block);
    free(body);
    return out;
}

static char *adjust_clip(const char *src)
{
    const char *flip = "gl_Position.y = gl_Position.y * vpFlip;";
    return replace_all(src, flip, "gl_Position.y = gl_Position.y * vpFlip;\n\tgl_Position.xy *= port_flip.w;\n\tgl_Position.xy += port_flip.yz * gl_Position.w;");
}

static int synthetic_relative_line(const char *line, size_t n, char *w, void *ctx)
{
    (void)ctx;
    const char *array = "vs_uniforms_vec4[";
    size_t length = strlen(array);
    const char *p = line, *at;
    int k = 0;
    while ((at = strstr(p, array)) != NULL && at < line + n) {
        const char *index = at + length;
        const char *end = strchr(index, ']');
        if (!end || end >= line + n) break;
        const char *relative = strstr(index, "vs_a0.");
        if (!relative || relative > end) {
            k += sprintf(w + k, "%.*s", (int)(end + 1 - p), p);
        } else {
            k += sprintf(w + k, "%.*spkr_vs_constant(%.*s)", (int)(at - p), p, (int)(end - index), index);
        }
        p = end + 1;
    }
    return k + sprintf(w + k, "%.*s", (int)(line + n - p), p);
}

static char *guard_synthetic_constants(const char *src, const MOJOSHADER_parseData *pd)
{
    char helper[12288];
    int k = sprintf(helper, "vec4 pkr_vs_constant(int index)\n{\n");
    for (int i = 0; i < pd->constant_count; ++i) {
        const MOJOSHADER_constant *c = &pd->constants[i];
        if (c->type == MOJOSHADER_UNIFORM_FLOAT && (unsigned)c->index < 256)
            k += sprintf(helper + k, "\tif (index == %d) return vs_c%d;\n", c->index, c->index);
    }
    sprintf(helper + k, "\treturn index >= 0 && index < 256 ? vs_uniforms_vec4[index] : vec4(0.0);\n}\n");
    char *calls = map_lines(src, synthetic_relative_line, NULL);
    char *out = insert_before(calls, "void main()", helper);
    free(calls);
    return out;
}

/* Relative addressing into DEF constants: MojoShader declares a uniform array
 * the GL glue is supposed to fill at link time; it becomes a constant array
 * with the DEF values (formerly it read zeros, and Vulkan rejected it). */
static int const_array_line(const char *line, size_t n, char *w, void *opaque)
{
    const MOJOSHADER_parseData *pd = (const MOJOSHADER_parseData *)opaque;
    char name[64];
    unsigned base, size, count;
    (void)n;
    if (sscanf(line, "uniform vec4 %63[a-z_0-9][%u];", name, &count) != 2 || !strstr(name, "_const_array_")) return -1;
    const char *tail = strstr(name, "_const_array_") + 13;
    if (sscanf(tail, "%u_%u", &base, &size) != 2 || size != count) return -1;
    int k = sprintf(w, "const vec4 %s[%u] = vec4[%u](", name, count, count);
    for (unsigned i = 0; i < count; ++i) {
        const float *f = NULL;
        for (int c = 0; c < pd->constant_count; ++c)
            if (pd->constants[c].type == MOJOSHADER_UNIFORM_FLOAT && pd->constants[c].index == (int)(base + i))
                f = pd->constants[c].value.f;
        static const float zero[4] = {0, 0, 0, 0};
        if (!f) { fprintf(stderr, "constant array %s: c%u is not defined\n", name, base + i); f = zero; }
        k += sprintf(w + k, "%svec4(", i ? ", " : "");
        for (int j = 0; j < 4; ++j) {
            char num[32];
            snprintf(num, sizeof num, "%.9g", (double)f[j]);
            if (!strpbrk(num, ".e")) strcat(num, ".0");
            k += sprintf(w + k, "%s%s", j ? ", " : "", num);
        }
        k += sprintf(w + k, ")");
    }
    k += sprintf(w + k, ");\n");
    return k;
}

static int texcoord_line(const char *line, size_t n, char *w, void *ctx)
{
    (void)n;
    int spotlight = *(const int *)ctx;
    unsigned dst, input;
    int consumed = 0;
    if (sscanf(line, "\tps_t%u = io_5_%u;%n", &dst, &input, &consumed) == 2 && consumed) {
        if (spotlight && input == 0) return -1;
        return sprintf(w, "\tps_t%u = pkr_project_coord(io_5_%u, %u);\n", dst, input, input);
    }
    if (sscanf(line, "\tps_t%u = vec4(clamp(io_5_%u.xyz", &dst, &input) != 2 || dst != input)
        return -1;
    return sprintf(w, "\tps_t%u = vec4(clamp(ps_t%u.xyz, vec3(0.0), vec3(1.0)), 1.0);\n", dst, dst);
}

/* MojoShader lowers a texture matrix chain to one statement. Retain each
 * row's source token so its swizzle and signed-scale modifier survive. */
typedef struct sm1_walk {
    const uint8_t *code;
    uint32_t words, offset;
    uint32_t row_src[2];
    unsigned rows;
} sm1_walk;

static uint32_t shader_word(const uint8_t *code, unsigned offset)
{
    uint32_t token;
    memcpy(&token, code + 4u * offset, 4);
    return token;
}

static unsigned sm1_next(sm1_walk *walk, uint32_t args[3])
{
    static const int8_t operands[] = {
         0, 2, 3, 3, 4, 3, 2, 2, 3, 3, 3, 3, 3, 3, 2, 2,
         2, 3, 4, 2, 3, 3, 3, 3, 3, 1, 2, 2, 0, 0, 1, 2,
         3, 3, 4, 2, 2, 4, 1, 0, 1, 2, 0, 0, 0, 2, 2, 2,
         5,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
         1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2,-1, 3, 2, 2, 2,
         4, 5, 2, 2, 2, 2, 2, 1, 4, 3, 4, 2, 2, 5, 3, 3,
         1,
    };
    while (walk->offset < walk->words) {
        uint32_t token = shader_word(walk->code, walk->offset++);
        unsigned op = token & 0xffffu;
        if (op == 0xfffe) {
            walk->offset += (token >> 16) & 0x7fffu;
            continue;
        }
        if (op == 0xfffd && walk->code[0] == 4) continue;  /* PS1.4 PHASE */
        if (op >= sizeof operands || operands[op] < 0) break;
        unsigned count = (unsigned)operands[op];
        if (walk->code[0] == 4 && (op == 64 || op == 66)) count = 2;
        if (count > walk->words - walk->offset) break;
        for (unsigned i = 0; i < count && i < 3; ++i)
            args[i] = shader_word(walk->code, walk->offset + i);
        walk->offset += count;
        return op;
    }
    return 0xffff;
}

static int matrix_texture_line(const char *line, size_t n, char *w, void *ctx)
{
    sm1_walk *walk = ctx;
    const char *dot = strstr(line, "dot(ps_t");
    if (!dot || dot >= line + n) return -1;
    unsigned dst, left, right;
    if (sscanf(line, "\tps_t%u =", &dst) != 1 ||
        sscanf(dot, "dot(ps_t%u.xyz, ps_t%u.xyz)", &left, &right) != 2) return -1;
    uint32_t args[3];
    unsigned op;
    while ((op = sm1_next(walk, args)) != 0xffff) {
        if (op == 71 || op == 73) {
            if (walk->rows < 2) walk->row_src[walk->rows++] = args[1];
        } else if (op == 72 || op == 74 || op == 76 || op == 77 || op == 86) {
            break;
        }
    }
    if (op == 0xffff) return -1;
    uint32_t sources[3] = { walk->row_src[0], walk->row_src[1], 0 };
    unsigned rows = walk->rows + 1;
    sources[rows - 1] = args[1];
    walk->rows = 0;
    const char *p = line;
    int k = 0;
    for (unsigned row = 0; row < rows; ++row) {
        dot = strstr(p, "dot(ps_t");
        int consumed = 0;
        if (!dot || dot >= line + n ||
            sscanf(dot, "dot(ps_t%u.xyz, ps_t%u.xyz)%n", &left, &right, &consumed) != 2 || !consumed)
            return -1;
        uint32_t source = sources[row];
        const char *swizzle = "xyzw";
        char arg[40];
        snprintf(arg, sizeof arg, "ps_t%u.%c%c%c", right,
                 swizzle[(source >> 16) & 3], swizzle[(source >> 18) & 3], swizzle[(source >> 20) & 3]);
        k += sprintf(w + k, "%.*sdot(ps_t%u.xyz, ", (int)(dot - p), p, left);
        switch ((source >> 24) & 15u) {
        case 1: k += sprintf(w + k, "-%s", arg); break;
        case 4: k += sprintf(w + k, "(%s * 2.0 - 1.0)", arg); break;
        case 5: k += sprintf(w + k, "(1.0 - %s * 2.0)", arg); break;
        default: k += sprintf(w + k, "%s", arg); break;
        }
        k += sprintf(w + k, ")");
        p = dot + consumed;
    }
    if (op == 76)
        return k + sprintf(w + k, "), ps_c%u.xyz));\n", args[2] & 0x7ffu);
    return k + sprintf(w + k, "%.*s", (int)(line + n - p), p);
}

static int expp_line(const char *line, size_t n, char *w, void *ctx)
{
    sm1_walk *walk = ctx;
    const char *call = strstr(line, "exp2(");
    if (!call || call >= line + n) return -1;
    uint32_t args[3];
    unsigned op;
    do { op = sm1_next(walk, args); } while (op != 14 && op != 78 && op != 0xffff);
    if (op != 78) return -1;
    const char *expr = call + 5, *end = expr;
    for (unsigned depth = 1; end < line + n; ++end) {
        if (*end == '(') ++depth;
        if (*end == ')' && !--depth) break;
    }
    if (end >= line + n) return -1;
    unsigned mask = (args[0] >> 16) & 15u;
    char swizzle[5];
    unsigned count = 0;
    for (unsigned c = 0; c < 4; ++c)
        if (mask & (1u << c)) swizzle[count++] = "xyzw"[c];
    swizzle[count] = 0;
    return sprintf(w, "%.*spkr_expp((%.*s)%s).%s%.*s", (int)(call - line), line,
                   (int)(end - expr), expr, count == 1 ? "" : ".x", swizzle,
                   (int)(line + n - end - 1), end + 1);
}

static int texbem_luminance_line(const char *line, size_t n, char *w, void *ctx)
{
    (void)ctx;
    const char *scale = strstr(line, "_texbeml.x) + ");
    if (!scale || scale >= line + n) return -1;
    const char *offset = strstr(scale, "_texbem.y");
    if (!offset || offset >= line + n) return -1;
    return sprintf(w, "%.*s_texbeml.y%.*s", (int)(offset - line), line,
                   (int)(line + n - offset - 9), offset + 9);
}

/* Ask MojoShader for the complete NRM source expression even for a masked
 * destination. The length always uses xyz, including for a write to w. */
static unsigned next_nrm(sm1_walk *walk, uint32_t *destination)
{
    while (walk->offset + 1 < walk->words) {
        unsigned at = walk->offset;
        uint32_t token = shader_word(walk->code, at);
        unsigned op = token & 0xffffu;
        unsigned count = op == 0xfffe ? (token >> 16) & 0x7fffu : (token >> 24) & 15u;
        if (op == 0xffff || count >= walk->words - at) break;
        walk->offset += 1 + count;
        if (op == 36 && count >= 2) {
            *destination = shader_word(walk->code, at + 1);
            return at + 1;
        }
    }
    return 0;
}

static uint8_t *with_full_nrm_writes(const uint8_t *code, uint32_t size)
{
    sm1_walk walk = { .code = code, .words = size / 4, .offset = 1 };
    uint8_t *adjusted = NULL;
    uint32_t dst;
    unsigned at;
    while ((at = next_nrm(&walk, &dst)) != 0) {
        if ((dst & 0x000f0000u) == 0x000f0000u) continue;
        if (!adjusted) {
            adjusted = malloc(size);
            memcpy(adjusted, code, size);
        }
        dst |= 0x000f0000u;
        memcpy(adjusted + at * 4, &dst, 4);
    }
    return adjusted;
}

static int normalization_line(const char *line, size_t n, char *w, void *ctx)
{
    const char *call = strstr(line, "normalize(");
    if (!call || call >= line + n) return -1;
    const char *eq = strchr(line, '=');
    const char *end = strchr(call, ';');
    if (!eq || eq > call || !end || end >= line + n) return -1;
    uint32_t dst;
    if (!next_nrm(ctx, &dst)) return -1;
    char mask[5];
    unsigned count = 0;
    for (unsigned c = 0; c < 4; ++c)
        if (dst & (1u << (16 + c))) mask[count++] = "xyzw"[c];
    mask[count] = 0;
    const char *lhs = eq;
    while (lhs > line && isspace((unsigned char)lhs[-1])) --lhs;
    return sprintf(w, "%.*s.%s = (%.*spkr_nrm(%.*s).%s;\n",
                   (int)(lhs - line), line, mask, (int)(call - eq - 2), eq + 2,
                   (int)(end - call - 10), call + 10, mask);
}

typedef struct compare_walk {
    sm1_walk tokens;
    unsigned groups;
    int alias;
} compare_walk;

static int next_compare(sm1_walk *walk, uint32_t args[4])
{
    if (walk->code[1] == 1) {
        unsigned op;
        do { op = sm1_next(walk, args); } while (op != 80 && op != 88 && op != 0xffff);
        if (op == 0xffff) return 0;
        args[3] = shader_word(walk->code, walk->offset - 1);
        return 1;
    }
    while (walk->offset < walk->words) {
        unsigned at = walk->offset;
        uint32_t token = shader_word(walk->code, at);
        unsigned op = token & 0xffffu;
        unsigned count = op == 0xfffe ? (token >> 16) & 0x7fffu : (token >> 24) & 15u;
        if (op == 0xffff || count >= walk->words - at) break;
        walk->offset += 1 + count;
        if (op == 88 && count >= 4) {
            for (unsigned i = 0; i < 4; ++i) args[i] = shader_word(walk->code, at + 1 + i);
            return 1;
        }
    }
    return 0;
}

/* MojoShader groups CMP/CND by the first operand's swizzle and emits a
 * separate assignment for each group. Every group must see the old register. */
static int compare_line(const char *line, size_t n, char *w, void *ctx)
{
    const char *cond = strstr(line, " ? ");
    if (!cond || cond >= line + n) return -1;
    if ((cond - line < 7 || strncmp(cond - 7, ">= 0.0)", 7)) &&
        (cond - line < 6 || strncmp(cond - 6, "> 0.5)", 6))) return -1;
    compare_walk *walk = ctx;
    int first = walk->groups == 0;
    if (first) {
        uint32_t args[4];
        if (!next_compare(&walk->tokens, args)) return -1;
        unsigned swizzles = 0;
        walk->alias = 0;
        for (unsigned c = 0; c < 4; ++c) {
            if (!(args[0] & (1u << (16 + c)))) continue;
            unsigned bit = 1u << ((args[1] >> (16 + c * 2)) & 3u);
            if (!(swizzles & bit)) ++walk->groups;
            swizzles |= bit;
        }
        const uint32_t reg_bits = 0x70001fffu;
        if (walk->groups > 1)
            for (unsigned j = 1; j <= 3; ++j)
                if ((args[j] & reg_bits) == (args[0] & reg_bits)) walk->alias = 1;
    }
    if (walk->groups) --walk->groups;
    if (!walk->alias) return -1;
    const char *p = line;
    while (*p == '\t' || *p == ' ') ++p;
    char name[32];
    if (sscanf(p, "%31[a-z0-9_]", name) != 1) return -1;
    const char *rhs = strchr(p, '=');
    if (!rhs || rhs >= cond) return -1;
    int k = 0;
    if (first) k += sprintf(w + k, "\t{ vec4 pkr_before_compare = %s;\n", name);
    k += sprintf(w + k, "%.*s", (int)(rhs - line), line);
    size_t len = strlen(name);
    p = rhs;
    const char *at;
    while ((at = strstr(p, name)) != NULL && at < line + n) {
        if (isalnum((unsigned char)at[-1]) || at[-1] == '_' ||
            isalnum((unsigned char)at[len]) || at[len] == '_') {
            k += sprintf(w + k, "%.*s", (int)(at + len - p), p);
        } else {
            k += sprintf(w + k, "%.*spkr_before_compare", (int)(at - p), p);
        }
        p = at + len;
    }
    k += sprintf(w + k, "%.*s", (int)(line + n - p), p);
    if (!walk->groups) k += sprintf(w + k, "\t}\n");
    return k;
}

static char *fix_instructions(const char *src, const MOJOSHADER_parseData *pd, int pixel,
                              const uint8_t *code, uint32_t size)
{
    sm1_walk walk = { .code = code, .words = size / 4, .offset = 1 };
    char *out;
    if (pixel && pd->major_ver == 1 && pd->minor_ver < 4) {
        char *matrix = map_lines(src, matrix_texture_line, &walk);
        char *reflected = replace_all(matrix, "(normal * eyeray) / (normal * normal)",
                                     "dot(normal, eyeray) / dot(normal, normal)");
        out = map_lines(reflected, texbem_luminance_line, NULL);
        free(reflected);
        free(matrix);
    } else if (!pixel && pd->major_ver == 1 && strstr(src, "exp2(")) {
        char *exp = map_lines(src, expp_line, &walk);
        out = insert_before(exp, "void main()", "vec4 pkr_expp(float x)\n{\n"
                            "\treturn vec4(exp2(floor(x)), fract(x), exp2(x), 1.0);\n}\n");
        free(exp);
    } else out = xstrdup(src);
    if (pixel && (strstr(out, ">= 0.0) ?") || strstr(out, "> 0.5) ?"))) {
        compare_walk comparisons = { .tokens = { .code = code, .words = size / 4, .offset = 1 } };
        char *safe = map_lines(out, compare_line, &comparisons);
        free(out);
        out = safe;
    }
    if (pd->major_ver >= 2 && strstr(out, "normalize(")) {
        char *calls = map_lines(out, normalization_line, &walk);
        free(out);
        out = insert_before(calls, "void main()",
            "vec4 pkr_nrm(vec4 v)\n{\n"
            "\tfloat l2 = dot(v.xyz, v.xyz);\n"
            "\treturn v * (l2 == 0.0 ? 3.402823466e+38 : inversesqrt(l2));\n}\n");
        free(calls);
    }
    if (strstr(out, "texture3DProj(")) {
        char *expanded = insert_before(out, "#define texture3D texture", "#define texture3DProj textureProj\n");
        free(out);
        out = expanded;
    }
    if (strstr(out, "const float FLT_MAX = 1e38;")) {
        char *expanded = replace_all(out, "const float FLT_MAX = 1e38;", "const float FLT_MAX = 3.402823466e+38;");
        free(out);
        out = expanded;
    }
    if (strstr(out, "log2(")) {
        char *expanded = replace_all(out, "log2(", "pkr_log(");
        free(out);
        out = insert_before(expanded, "void main()",
            "float pkr_log(float x) { return x == 0.0 ? -3.402823466e+38 : log2(abs(x)); }\n"
            "vec2 pkr_log(vec2 x) { return vec2(pkr_log(x.x), pkr_log(x.y)); }\n"
            "vec3 pkr_log(vec3 x) { return vec3(pkr_log(x.xy), pkr_log(x.z)); }\n"
            "vec4 pkr_log(vec4 x) { return vec4(pkr_log(x.xyz), pkr_log(x.w)); }\n");
        free(expanded);
    }
    return out;
}

static char *patch_common(const char *src_in, const MOJOSHADER_parseData *pd, int pixel, int spotlight)
{
    char *a;
    int legacy_projection = pixel && pd->major_ver == 1 && pd->minor_ver < 4;
    char *src = map_lines(src_in, const_array_line, (void *)pd);
    if (!pixel) {
        char *ranged = pd->major_ver >= 1 && pd->major_ver < 3 ? fix_vertex_color_range(src) : xstrdup(src);
        if (pd->major_ver < 3) {
            /* MojoShader names a pre-3.0 oFog after its RASTOUT register (1): io_11_1.
             * Every other half uses FOG index 0, so the linker matches one name. */
            char *renamed = replace_all(ranged, "io_11_1", "io_11_0");
            free(ranged);
            ranged = renamed;
        }
        a = map_lines(ranged, address_line, NULL);
        free(ranged);
    } else {
        char *ranged = pd->major_ver == 1 ? map_lines(src, constant_line, NULL) : xstrdup(src);
        char *precise = fix_pixel_precision(ranged);
        free(ranged);
        char *varyings = fix_pixel_varyings(precise);
        a = legacy_projection ? map_lines(varyings, texcoord_line, &spotlight) : xstrdup(varyings);
        free(varyings);
        free(precise);
    }
    layout_ctx c = { pd, pixel };
    char *b = map_lines(a, layout_line, &c);
    free(a);
    char *blocks = gather_blocks(b, pixel);
    free(b);
    char *out = blocks;
    if (legacy_projection)
        out = insert_before(blocks, "void main()",
            "vec4 pkr_project_coord(vec4 uv, int stage)\n{\n"
            "\tint count = ((int(port_alpha.y) >> (2 * stage)) & 3) + 1;\n"
            "\tif (count > 1) uv.xyz /= uv[count - 1];\n"
            "\treturn uv;\n}\n");
    else if (!pixel)
        out = adjust_clip(blocks);
    if (out != blocks) free(blocks);
    free(src);
    return out;
}

/* ------------------------------------------------ variant constants */
/* Vertex inputs: "layout(location = a) in vec4 NAME;" -> a raw input and a
 * decoded global; the standard varyings: declared and given D3D's defaults;
 * the clip-space depth remap only for OpenGL ES. */
static char *vertex_variants(const char *src, unsigned *input_mask)
{
    size_t len = strlen(src);
    char *out = (char *)malloc(len * 2 + 8192), *w = out;
    char prologue[8192] = "";
    size_t pn = 0;
    *input_mask = 0;
    int declared[16] = {0};
    for (const char *line = src; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line + 1) : strlen(line);
        unsigned loc;
        char name[64], one[512];
        int used = 0;
        snprintf(one, sizeof one, "%.*s", (int)(n < sizeof one - 1 ? n : sizeof one - 1), line);
        if (sscanf(line, "layout(location = %u) in vec4 %63[a-z_0-9];", &loc, name) == 2 && loc < 16) {
            w += sprintf(w, "layout(location = %u) in vec4 pkr_in_%u;\nvec4 %s;\n", loc, loc, name);
            pn += (size_t)snprintf(prologue + pn, sizeof prologue - pn, "\t%s = pkr_decode(pkr_in_%u, PKR_IN_%u);\n", name, loc, loc);
            *input_mask |= 1u << loc;
            used = 1;
        } else if (sscanf(line, "layout(location = %u)", &loc) == 1 && strstr(one, ") out highp vec4 io_") && loc < 16) {
            declared[loc] = 1;
        } else if (strstr(one, "gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;")) {
            w += sprintf(w, "#ifndef VULKAN\n%.*s#endif\n", (int)n, line);
            used = 1;
        }
        if (!used) { memcpy(w, line, n); w += n; }
        line += n;
    }
    *w = 0;
    char decls[4096] = "";
    size_t dn = 0;
    dn += (size_t)snprintf(decls + dn, sizeof decls - dn, "#ifdef VULKAN\n");
    for (unsigned a = 0; a < 16; ++a)
        if (*input_mask & (1u << a))
            dn += (size_t)snprintf(decls + dn, sizeof decls - dn, "layout(constant_id = %u) const int PKR_IN_%u = 0;\n", a, a);
    dn += (size_t)snprintf(decls + dn, sizeof decls - dn, "#endif\n"
        "vec4 pkr_decode(vec4 v, int mode)\n{\n"
        "\tif (mode == 1) return v.zyxw;\n"
        "\tif (mode == 2) return floor(v * 255.0 + 0.5);\n"
        "\tif (mode == 3) return vec4(floor(v.xy * 32767.0 + 0.5), 0.0, 1.0);\n"
        "\tif (mode == 4) return floor(v * 32767.0 + 0.5);\n"
        "\tif (mode == 5) return vec4(floor(v.xyz * 1023.0 + 0.5), 1.0);\n"
        "\treturn v;\n}\n");
    static const char *const std_names[11] = { "io_10_0", "io_10_1", "io_5_0", "io_5_1", "io_5_2", "io_5_3",
        "io_5_4", "io_5_5", "io_5_6", "io_5_7", "io_11_0" };
    static const char *const std_defaults[11] = { "vec4(1.0)", "vec4(0.0)", "vec4(0.0, 0.0, 0.0, 1.0)",
        "vec4(0.0, 0.0, 0.0, 1.0)", "vec4(0.0, 0.0, 0.0, 1.0)", "vec4(0.0, 0.0, 0.0, 1.0)", "vec4(0.0, 0.0, 0.0, 1.0)",
        "vec4(0.0, 0.0, 0.0, 1.0)", "vec4(0.0, 0.0, 0.0, 1.0)", "vec4(0.0, 0.0, 0.0, 1.0)", "vec4(1.0)" };
    char defaults[2048] = "";
    size_t fn = 0;
    for (int l = 0; l < 11; ++l) {
        if (!declared[l]) dn += (size_t)snprintf(decls + dn, sizeof decls - dn, "layout(location = %d) out highp vec4 %s;\n", l, std_names[l]);
        fn += (size_t)snprintf(defaults + fn, sizeof defaults - fn, "\t%s = %s;\n", std_names[l], std_defaults[l]);
    }
    char *with_decls = insert_before(out, "void main()", decls);
    free(out);
    char both[10240];
    snprintf(both, sizeof both, "%s%s", defaults, prologue);
    char *final = insert_after_main_brace(with_decls, both);
    free(with_decls);
    return final;
}

/* PKR_RENDERFIX1: precise register destinations also protect skinning/address
 * arithmetic shared with varyings. Precision propagation alone does not cross a
 * GLSL function call, and Mali's compiler rejects the qualifier on a function's
 * return type (S0042, the whole shader is lost): vertex_return_line passes
 * every returned value through a precise local instead. */
static int function_line(const char *p, const char *end)
{
    const char *open = memchr(p, '(', (size_t)(end - p));
    if (!open) return 0;
    return !memchr(p, '=', (size_t)(open - p)) && !memchr(p, ';', (size_t)(open - p));
}

static const char *float_type(const char *p)
{
    static const char *const types[] = { "float", "vec2", "vec3", "vec4", "mat3", "mat4" };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; ++i) {
        size_t k = strlen(types[i]);
        if (!strncmp(p, types[i], k) && p[k] == ' ') return types[i];
    }
    return NULL;
}

static int vertex_return_line(const char *line, size_t n, char *w, void *ctx)
{
    const char **type = (const char **)ctx, *end = line + n;
    if (*line != ' ' && *line != '\t' && *line != '{' && *line != '}' && *line != '\n' && *line != '\r' && function_line(line, end))
        *type = float_type(line);          /* NULL for void and integer functions */
    if (!*type) return -1;
    const char *ret = strstr(line, "return ");
    if (!ret || ret >= end || (ret > line && ret[-1] != ' ' && ret[-1] != '\t' && ret[-1] != '{')) return -1;
    const char *expr = ret + 7, *semi = memchr(expr, ';', (size_t)(end - expr));
    if (!semi) return -1;
    const char *q = expr;                  /* a plain copy has no arithmetic to protect */
    while (q < semi && (isalnum((unsigned char)*q) || *q == '_' || *q == '.')) ++q;
    if (q == semi) return -1;
    return sprintf(w, "%.*s{ PKR_PRECISE %s pkr_result = %.*s; return pkr_result; }%.*s", (int)(ret - line), line,
                   *type, (int)(semi - expr), expr, (int)(end - semi - 1), semi + 1);
}

static int vertex_precise_line(const char *line, size_t n, char *w, void *ctx)
{
    (void)ctx;
    const char *p = line;
    while (*p == ' ' || *p == '\t') ++p;
    /* PKR_RENDERFIX1: MOVA's float rounding feeds integer palette addresses. */
    char mask[8];
    int prefix = 0;
    if (sscanf(p, "vs_a0.%7[xyzw] = %n", mask, &prefix) == 1 && prefix) {
        const char *expr = p + prefix, *open = strchr(expr, '('), *semi = memchr(expr, ';', n - (size_t)(expr - line));
        if (open && semi && open < semi && semi[-1] == ')' &&
            (!strncmp(expr, "int(", 4) || !strncmp(expr, "ivec", 4))) {
            size_t comps = strlen(mask);
            char type[8];
            if (comps == 1) strcpy(type, "float"); else snprintf(type, sizeof type, "vec%zu", comps);
            return sprintf(w, "%.*s{ PKR_PRECISE %s pkr_address = %.*s; vs_a0.%s = %.*s(pkr_address); }\n",
                (int)(p - line), line, type, (int)(semi - 1 - (open + 1)), open + 1, mask, (int)(open - expr), expr);
        }
    }
    /* PKR_RENDERFIX1: output aliases can share temporary components with position. */
    const char *output = strstr(p, ") out highp ");
    if (output && output < line + n && !strncmp(p, "layout(", 7))
        return sprintf(w, "%.*s PKR_PRECISE%.*s", (int)(output + 1 - line), line,
                       (int)(n - (size_t)(output + 1 - line)), output + 1);
    if (float_type(p) && !(p == line && function_line(p, line + n)))
        return sprintf(w, "%.*sPKR_PRECISE %.*s", (int)(p - line), line, (int)(n - (size_t)(p - line)), p);
    return -1;
}

static char *vertex_position_contract(const char *src)
{
    static const char header[] =
        "// PKR_RENDERFIX1: keep position arithmetic identical across multipass shaders.\n"
        "#if __VERSION__ >= 400 || (defined(GL_ES) && __VERSION__ >= 320)\n"
        "#define PKR_PRECISE precise\n"
        "#elif defined(GL_EXT_gpu_shader5)\n"
        "#extension GL_EXT_gpu_shader5 : enable\n"
        "#define PKR_PRECISE precise\n"
        "#elif defined(GL_OES_gpu_shader5)\n"
        "#extension GL_OES_gpu_shader5 : enable\n"
        "#define PKR_PRECISE precise\n"
        "#else\n"
        "#define PKR_PRECISE\n"
        "#endif\n"
        "invariant gl_Position;\n"
        "#if __VERSION__ >= 320 || defined(GL_EXT_gpu_shader5) || defined(GL_OES_gpu_shader5)\n"
        "PKR_PRECISE gl_Position;\n"
        "#endif\n"
        "float pkr_dot(vec2 a, vec2 b);\n"
        "float pkr_dot(vec3 a, vec3 b);\n"
        "float pkr_dot(vec4 a, vec4 b);\n"
        "float pkr_mix(float a, float b, float t);\n"
        "vec2 pkr_mix(vec2 a, vec2 b, vec2 t);\n"
        "vec2 pkr_mix(vec2 a, vec2 b, float t);\n"
        "vec3 pkr_mix(vec3 a, vec3 b, vec3 t);\n"
        "vec3 pkr_mix(vec3 a, vec3 b, float t);\n"
        "vec4 pkr_mix(vec4 a, vec4 b, vec4 t);\n"
        "vec4 pkr_mix(vec4 a, vec4 b, float t);\n";
    static const char helpers[] =
        "float pkr_dot(vec2 a, vec2 b)\n"
        "{\n"
        "    PKR_PRECISE float x = a.x * b.x;\n"
        "    PKR_PRECISE float y = a.y * b.y;\n"
        "    PKR_PRECISE float s = x + y;\n"
        "    return s;\n"
        "}\n"
        "float pkr_dot(vec3 a, vec3 b)\n"
        "{\n"
        "    PKR_PRECISE float x = a.x * b.x;\n"
        "    PKR_PRECISE float y = a.y * b.y;\n"
        "    PKR_PRECISE float z = a.z * b.z;\n"
        "    PKR_PRECISE float s = x + y;\n"
        "    s = s + z;\n"
        "    return s;\n"
        "}\n"
        "float pkr_dot(vec4 a, vec4 b)\n"
        "{\n"
        "    PKR_PRECISE float x = a.x * b.x;\n"
        "    PKR_PRECISE float y = a.y * b.y;\n"
        "    PKR_PRECISE float z = a.z * b.z;\n"
        "    PKR_PRECISE float w = a.w * b.w;\n"
        "    PKR_PRECISE float s = x + y;\n"
        "    s = s + z;\n"
        "    s = s + w;\n"
        "    return s;\n"
        "}\n";
    /* PKR_RENDERFIX1: LRP skinning also needs explicit non-fused operations. */
    char *mixes = replace_all(src, "mix(", "pkr_mix(");
    char *dots = replace_all(mixes, "dot(", "pkr_dot(");
    free(mixes);
    char *regs = map_lines(dots, vertex_precise_line, NULL);
    free(dots);
    /* Extensions precede precision declarations, helpers follow default precision. */
    static const char lerp_helpers[] =
        "float pkr_mix(float a, float b, float t)\n"
        "{\n"
        "    PKR_PRECISE float u = 1.0 - t;\n"
        "    PKR_PRECISE float x = a * u;\n"
        "    PKR_PRECISE float y = b * t;\n"
        "    return x + y;\n"
        "}\n"
        "vec2 pkr_mix(vec2 a, vec2 b, vec2 t)\n"
        "{\n"
        "    PKR_PRECISE vec2 u = 1.0 - t;\n"
        "    PKR_PRECISE vec2 x = a * u;\n"
        "    PKR_PRECISE vec2 y = b * t;\n"
        "    return x + y;\n"
        "}\n"
        "vec2 pkr_mix(vec2 a, vec2 b, float t)\n"
        "{\n"
        "    PKR_PRECISE float u = 1.0 - t;\n"
        "    PKR_PRECISE vec2 x = a * u;\n"
        "    PKR_PRECISE vec2 y = b * t;\n"
        "    return x + y;\n"
        "}\n"
        "vec3 pkr_mix(vec3 a, vec3 b, vec3 t)\n"
        "{\n"
        "    PKR_PRECISE vec3 u = 1.0 - t;\n"
        "    PKR_PRECISE vec3 x = a * u;\n"
        "    PKR_PRECISE vec3 y = b * t;\n"
        "    return x + y;\n"
        "}\n"
        "vec3 pkr_mix(vec3 a, vec3 b, float t)\n"
        "{\n"
        "    PKR_PRECISE float u = 1.0 - t;\n"
        "    PKR_PRECISE vec3 x = a * u;\n"
        "    PKR_PRECISE vec3 y = b * t;\n"
        "    return x + y;\n"
        "}\n"
        "vec4 pkr_mix(vec4 a, vec4 b, vec4 t)\n"
        "{\n"
        "    PKR_PRECISE vec4 u = 1.0 - t;\n"
        "    PKR_PRECISE vec4 x = a * u;\n"
        "    PKR_PRECISE vec4 y = b * t;\n"
        "    return x + y;\n"
        "}\n"
        "vec4 pkr_mix(vec4 a, vec4 b, float t)\n"
        "{\n"
        "    PKR_PRECISE float u = 1.0 - t;\n"
        "    PKR_PRECISE vec4 x = a * u;\n"
        "    PKR_PRECISE vec4 y = b * t;\n"
        "    return x + y;\n"
        "}\n";
    char *lerps = insert_before(regs, "void main()", lerp_helpers);
    char *body = insert_before(lerps, "void main()", helpers);
    free(lerps);
    free(regs);
    const char *type = NULL;
    char *returns = map_lines(body, vertex_return_line, &type);
    free(body);
    char *out = insert_before(returns, "#define texture2D ", header);
    free(returns);
    return out;
}

/* The pixel epilogue: fixed-function fog after the shader, then the alpha
 * test on the clamped 8-bit alpha, at every exit of main. */
static char *pixel_variants(const char *src)
{
    const char *mainp = strstr(src, "void main()");
    if (!mainp || !strstr(src, "ps_oC0")) return xstrdup(src);
    char helper[2048];
    snprintf(helper, sizeof helper,
        "%s#ifdef VULKAN\nlayout(constant_id = 20) const int PKR_ALPHA_FUNC = 0;\nlayout(constant_id = 21) const int PKR_FOG = 0;\n#endif\n"
        "void pkr_epilogue()\n{\n"
        "\tif (PKR_FOG != 0) ps_oC0.rgb = mix(port_fog_color.rgb, ps_oC0.rgb, clamp(io_11_0.x, 0.0, 1.0));\n"
        "\tif (PKR_ALPHA_FUNC != 0) {\n"
        "\t\tfloat a = floor(clamp(ps_oC0.a, 0.0, 1.0) * 255.0 + 0.5), r = port_alpha.x;\n"
        "\t\tbool pass = PKR_ALPHA_FUNC == 2 ? a < r : PKR_ALPHA_FUNC == 3 ? a == r : PKR_ALPHA_FUNC == 4 ? a <= r :\n"
        "\t\t\tPKR_ALPHA_FUNC == 5 ? a > r : PKR_ALPHA_FUNC == 6 ? a != r : PKR_ALPHA_FUNC == 7 ? a >= r : false;\n"
        "\t\tif (!pass) discard;\n\t}\n}\n",
        strstr(src, "in highp vec4 io_11_0;") ? "" : "layout(location = 10) in highp vec4 io_11_0;\n");
    size_t len = strlen(src);
    char *out = (char *)malloc(len * 2 + sizeof helper + 64), *w = out;
    size_t head = (size_t)(mainp - src);
    memcpy(w, src, head); w += head;
    strcpy(w, helper); w += strlen(helper);
    const char *p = mainp, *brace = strchr(p, '{');
    if (!brace) { strcpy(w, p); return out; }
    memcpy(w, p, (size_t)(brace - p + 1)); w += brace - p + 1;
    int depth = 1;
    p = brace + 1;
    while (*p && depth > 0) {
        if (*p == '{') ++depth;
        else if (*p == '}') { if (--depth == 0) break; }
        if (!strncmp(p, "return;", 7) && !isalnum((unsigned char)p[-1])) {
            w += sprintf(w, "{ pkr_epilogue(); return; }");
            p += 7;
            continue;
        }
        *w++ = *p++;
    }
    w += sprintf(w, "\tpkr_epilogue();\n");
    strcpy(w, p);
    return out;
}

static int array_size(const char *src, const char *name)
{
    const char *p = strstr(src, name);
    unsigned n = 0;
    if (p && sscanf(p + strlen(name), "[%u]", &n) == 1) return (int)n;
    return 0;
}

/* Shaders.pak proj.pso (tu2_spotpass and ntu_spotpass). PS 1.1 TEX
 * leaves the texture target and projection to the pass. The offline library
 * bakes sampler targets, so match this pass's shader bytecode exactly. */
static int is_stock_spotlight(const uint8_t *code, uint32_t size)
{
    static const uint32_t proj_pso[] = {
        0xffff0101, 0x00000042, 0xb00f0000, 0x00000042, 0xb00f0001, 0x00000042,
        0xb00f0002, 0x00000042, 0xb00f0003, 0x00000005, 0x81070000, 0xb0e40000,
        0x90e40000, 0x40000005, 0x80080000, 0xb0ff0003, 0xb0ff0001, 0x00000005,
        0x80070000, 0x80e40000, 0x80ff0000, 0x00000008, 0x801f0001, 0x94e40001,
        0xb4e40002, 0x00000005, 0x80070000, 0x80e40000, 0x80ff0001, 0x40000005,
        0x80080000, 0x80ff0000, 0x80ff0001, 0x00000005, 0x81070000, 0x80e40000,
        0xb0e40003, 0x0000ffff,
    };
    return size == sizeof proj_pso && memcmp(code, proj_pso, size) == 0;
}

/* PS1 bytecode does not declare sampler types. These stock pass bindings
 * keep the library's common variants precompiled. Draws can override them. */
static uint32_t stock_sampler_targets(const uint8_t *code, uint32_t size, int spotlight)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < size; ++i) hash = (hash ^ code[i]) * 0x100000001b3ull;
    switch (hash) {
    case 0x376973949658a082ull: /* light.shader, ps_atten_dst2 */
    case 0xfe12da03de6da8e3ull: /* water.shader, teleport_embm_14 */
    case 0xd0df4ff749c62b9dull: /* water.shader, water_embm_14 */
        return 2u << 4;
    case 0xf5b739f2766186ffull: /* skin.shader, skin_PixelSpecTable */
        return (2u << 4) | (2u << 6);
    default:
        return spotlight ? 2u << 4 : 0;
    }
}

static const MOJOSHADER_parseData *parse(const uint8_t *code, uint32_t size, uint32_t targets)
{
    static const MOJOSHADER_samplerType types[] = {
        MOJOSHADER_SAMPLER_2D, MOJOSHADER_SAMPLER_CUBE, MOJOSHADER_SAMPLER_VOLUME
    };
    MOJOSHADER_samplerMap map[16];
    unsigned count = 0;
    for (unsigned s = 0; targets; ++s, targets >>= 2) {
        unsigned target = targets & 3u;
        if (target) map[count++] = (MOJOSHADER_samplerMap){ s, types[target - 1] };
    }
    return MOJOSHADER_parse(MOJOSHADER_PROFILE_GLSLES3, "main", code, size, NULL, 0,
                           map, count, NULL, NULL, NULL);
}

static void fail(char *error, size_t cap, const char *what)
{
    if (error && cap) snprintf(error, cap, "%s", what);
}

static int translate(int pixel, const uint8_t *code, uint32_t size, uint32_t targets,
                     pkr_translation *out, char *error, size_t error_cap)
{
    memset(out, 0, sizeof *out);
    uint8_t *normalized_code = size >= 4 && code[1] >= 2 ? with_full_nrm_writes(code, size) : NULL;
    const uint8_t *input = normalized_code ? normalized_code : code;
    uint8_t *parse_code = NULL;
    uint32_t parse_size = 0;
    int spotlight = pixel && is_stock_spotlight(code, size);
    uint32_t defaults = pixel && size >= 4 && code[1] == 1 ? stock_sampler_targets(code, size, spotlight) : 0;
    for (unsigned s = 0; s < 32; s += 2)
        if (!(targets & (3u << s))) targets |= defaults & (3u << s);
    spotlight = spotlight && (targets & 3u) <= 1;
    const MOJOSHADER_parseData *pd = parse(input, size, targets);
    if (pd && pd->error_count && strstr(pd->errors[0].error, "without a CTAB")) {
        MOJOSHADER_freeParseData(pd);
        parse_code = with_synthetic_ctab(input, size, pixel, &parse_size);
        pd = parse(parse_code, parse_size, targets);
        out->synthetic_ctab = 1;
    }
    if (!pd || pd->error_count) {
        fail(error, error_cap, pd && pd->error_count ? pd->errors[0].error : "no parse data");
        if (pd) MOJOSHADER_freeParseData(pd);
        free(parse_code);
        free(normalized_code);
        return 0;
    }
    out->pixel = pixel;
    out->major = pd->major_ver;
    out->minor = pd->minor_ver;
    char *instructions = fix_instructions(pd->output, pd, pixel, code, size);
    char *glsl = patch_common(instructions, pd, pixel, spotlight);
    free(instructions);
    if (!pixel && out->synthetic_ctab) {
        char *guarded = guard_synthetic_constants(glsl, pd);
        free(glsl);
        glsl = guarded;
    }
    if (spotlight) {
        /* tu2_proj_1.vso exports the projector divisor in TEXCOORD0.w. */
        const char *sample = "texture2D(ps_s0, ps_t0.xy)";
        if (!strstr(glsl, sample)) {
            fail(error, error_cap, "unexpected proj.pso stage 0 translation");
            free(glsl);
            free(parse_code);
            free(normalized_code);
            MOJOSHADER_freeParseData(pd);
            return 0;
        }
        char *projected = replace_all(glsl, sample, "texture2DProj(ps_s0, ps_t0)");
        free(glsl);
        glsl = projected;
    }
    /* Array sizes from MojoShader's own text, where the declaration comes
     * before the register #defines (the patched text moves it into a block). */
    const char *st = pixel ? "ps" : "vs";
    char name[48];
    snprintf(name, sizeof name, "uniform vec4 %s_uniforms_vec4", st); out->f_total = array_size(pd->output, name);
    snprintf(name, sizeof name, "uniform ivec4 %s_uniforms_ivec4", st); out->i_total = array_size(pd->output, name);
    snprintf(name, sizeof name, "uniform bool %s_uniforms_bool", st); out->b_total = array_size(pd->output, name);
    char *final = pixel ? pixel_variants(glsl) : vertex_variants(glsl, &out->input_mask);
    /* The callers put their own #version (310 es / 450) and the variant lines first. */
    if (!strncmp(final, "#version", 8)) {
        const char *eol = strchr(final, '\n');
        memmove(final, eol ? eol + 1 : final + strlen(final), strlen(eol ? eol + 1 : "") + 1);
    }
    /* PKR_RENDERFIX1: applies to both the Vulkan and GLES text. */
    if (!pixel) {
        char *position = vertex_position_contract(final);
        free(final);
        final = position;
    }
    /* constant packing: dst, register, count per set */
    static const MOJOSHADER_uniformType types[3] = { MOJOSHADER_UNIFORM_FLOAT, MOJOSHADER_UNIFORM_INT, MOJOSHADER_UNIFORM_BOOL };
    for (int set = 0; set < 3; ++set) {
        int dst = 0;
        for (int k = 0; k < pd->uniform_count; ++k) {
            const MOJOSHADER_uniform *u = &pd->uniforms[k];
            if (u->constant || u->type != types[set] || out->map_count[set] >= 64) continue;
            int count = u->array_count ? u->array_count : 1;
            int *m = out->map[set][out->map_count[set]++];
            m[0] = dst; m[1] = u->index; m[2] = count;
            dst += count;
        }
    }
    /* texbem: stage -> destination register of its bump matrix */
    for (const char *p = strstr(pd->output, "_texbem ps_uniforms_vec4["); p && out->texbem_count < 8;
         p = strstr(p + 8, "_texbem ps_uniforms_vec4[")) {
        const char *def = p;
        while (def > pd->output && def[-1] != '\n') --def;
        unsigned stage, dst;
        if (sscanf(def, "#define ps_s%u_texbem ps_uniforms_vec4[%u]", &stage, &dst) == 2) {
            out->texbem[out->texbem_count][0] = (int)stage;
            out->texbem[out->texbem_count][1] = (int)dst;
            ++out->texbem_count;
        }
    }
    for (int a = 0; a < pd->attribute_count && a < 16; ++a) {
        out->attributes[a][0] = (int)pd->attributes[a].usage;
        out->attributes[a][1] = pd->attributes[a].index;
        out->attribute_count = a + 1;
    }
    for (int k = 0; k < pd->sampler_count && out->sampler_count < 16; ++k) {
        int t = pd->samplers[k].type == MOJOSHADER_SAMPLER_CUBE ? 1 : pd->samplers[k].type == MOJOSHADER_SAMPLER_VOLUME ? 2 : 0;
        out->samplers[out->sampler_count][0] = pd->samplers[k].index;
        out->samplers[out->sampler_count][1] = t;
        ++out->sampler_count;
    }
    if (pixel) {
        for (const char *p = strstr(final, "in highp vec4 io_"); p; p = strstr(p + 1, "in highp vec4 io_")) {
            unsigned u, i;
            if (sscanf(p + 17, "%u_%u", &u, &i) != 2) continue;
            if (u == 10 && i < 2) out->ps_colors |= 1u << i;
            else if (u == 5 && i < 8) out->ps_tex |= 1u << i;
        }
        out->ps_fog = strstr(pd->output, "io_11_") != NULL;
    }
    /* oFog after the io_11_1 -> io_11_0 rename of pre-3.0 shaders, or dcl_fog of vs_3_0 */
    out->writes_fog = !pixel && strstr(glsl, "io_11_0") != NULL;
    if (!out->synthetic_ctab && pd->symbol_count) {
        out->symbols = (pkr_translation_symbol *)calloc((size_t)pd->symbol_count, sizeof *out->symbols);
        for (int k = 0; k < pd->symbol_count; ++k) {
            const MOJOSHADER_symbol *s = &pd->symbols[k];
            pkr_translation_symbol *d = &out->symbols[out->symbol_count++];
            d->name = xstrdup(s->name ? s->name : "");
            d->set = (int)s->register_set; d->index = s->register_index; d->count = s->register_count;
            d->cls = (int)s->info.parameter_class; d->type = (int)s->info.parameter_type;
            d->rows = s->info.rows; d->columns = s->info.columns; d->elements = s->info.elements;
        }
    }
    out->glsl = final;
    free(glsl);
    free(parse_code);
    free(normalized_code);
    MOJOSHADER_freeParseData(pd);
    return 1;
}

int pkr_translate(int pixel, const uint8_t *code, uint32_t size, pkr_translation *out, char *error, size_t error_cap)
{
    return translate(pixel, code, size, 0, out, error, error_cap);
}

int pkr_translate_sampler_variant(const uint8_t *code, uint32_t size, uint32_t targets,
                                  pkr_translation *out, char *error, size_t error_cap)
{
    return translate(1, code, size, targets, out, error, error_cap);
}

void pkr_translation_free(pkr_translation *t)
{
    for (int i = 0; i < t->symbol_count; ++i) free(t->symbols[i].name);
    free(t->symbols);
    free(t->glsl);
    memset(t, 0, sizeof *t);
}
