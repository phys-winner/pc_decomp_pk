/* Direct3D 9 shader bytecode -> GLSL with the renderer's conventions.
 *
 * One translator for two callers: tools/shaderlib/pk_shaderc.c runs it on the
 * PC over every shader the game ships (the library in the APK), and the
 * renderer runs it on the device for a shader the library does not have (a
 * mod, another edition). Both get the same text and facts. Plain C over
 * MojoShader; no renderer state. */
#ifndef PKR_TRANSLATE_H
#define PKR_TRANSLATE_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pkr_translation_symbol {   /* one constant of the shader's CTAB */
    char *name;
    int set, cls, type;
    unsigned index, count, rows, columns, elements;
} pkr_translation_symbol;

typedef struct pkr_translation {
    int pixel, major, minor, synthetic_ctab;
    int f_total, i_total, b_total;            /* packed registers per set */
    int map[3][64][3];                        /* fmap/imap/bmap: dst, register, count */
    int map_count[3];
    int texbem[8][2], texbem_count;           /* stage, destination register */
    int attributes[16][2], attribute_count;   /* usage, usage index in location order */
    int samplers[16][2], sampler_count;       /* register, type (0 2D, 1 cube, 2 3D) */
    unsigned ps_colors, ps_tex, ps_fog;       /* varyings a pixel half reads */
    int writes_fog;
    unsigned input_mask;                      /* vertex input locations */
    pkr_translation_symbol *symbols;
    int symbol_count;
    char *glsl;                               /* the body, without #version */
} pkr_translation;

/* 1 on success; on failure 0 with a reason in `error`. */
int pkr_translate(int pixel, const uint8_t *code, uint32_t size, pkr_translation *out, char *error, size_t error_cap);
/* For PS1 draws: two bits per stage, 0 default, 1 2D, 2 cube, 3 volume. */
int pkr_translate_sampler_variant(const uint8_t *code, uint32_t size, uint32_t targets,
                                  pkr_translation *out, char *error, size_t error_cap);
void pkr_translation_free(pkr_translation *t);

#ifdef __cplusplus
}
#endif
#endif
