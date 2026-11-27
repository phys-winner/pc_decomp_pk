/* The native shader library: every shader the game ships, translated on the
 * PC at build time (tools/build_shaders.py) into GLSL ES text (OpenGL ES) and
 * SPIR-V (Vulkan), keyed by the FNV-1a 64 hash of its Direct3D 9 bytecode; the
 * effects' parameters, techniques and passes; the fixed-function, present and
 * FSR1 shaders. It is a file of the APK (assets/shaders/pkr_shaderlib.bin)
 * that pkr_shaderlib.c loads; libpainkiller.so does not contain it. */
#ifndef PKR_SHADERLIB_H
#define PKR_SHADERLIB_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pkr_lib_shader {
    uint64_t hash;                /* FNV-1a 64 of the bytecode up to its end token */
    uint32_t size;
    uint8_t pixel, major, minor, writes_fog;
    uint32_t glsl;                /* offset of the GLSL body in the text pool */
    uint32_t spv, spv_words;      /* SPIR-V in the word pool */
    uint8_t attr_count;           /* vertex inputs in location order: usage, usage index */
    uint8_t attr_usage[16], attr_index[16];
    uint16_t input_mask;          /* input locations the vertex shader declares */
    uint16_t samplers;            /* bit per sampler register */
    uint32_t sampler_types;       /* 2 bits per register: 0 2D, 1 cube, 2 3D */
    uint8_t ps_colors, ps_tex, ps_fog;   /* varyings a pixel shader reads */
    uint16_t f_total, i_total, b_total;  /* std140 block: packed registers per set */
    uint16_t map_first, fmap_count, imap_count, bmap_count;
    uint8_t texbem_count, texbem_stage[8];
    uint16_t texbem_dst[8];
    const char *name;             /* the game file or effect technique it came from */
    /* Resolved when the entry is made (the library file or a run-time translation): */
    const char *text;             /* the GLSL body */
    const struct pkr_lib_map *maps;   /* fmap, then imap, then bmap */
    const uint32_t *spirv;        /* NULL: translated on the device, SPIR-V compiled when Vulkan needs it */
    int runtime;                  /* 1: not from the library (a mod, another edition) */
    uint64_t backend_module;      /* the Vulkan backend's module, made once */
} pkr_lib_shader;

typedef struct pkr_lib_map { uint16_t dst, reg, count; } pkr_lib_map;   /* packed element <- register */

typedef struct pkr_lib_builtin { const char *name; uint32_t gles, spv, spv_words; } pkr_lib_builtin;
enum { PKR_BUILTIN_FF_VS, PKR_BUILTIN_FF_PS, PKR_BUILTIN_PRESENT_VS, PKR_BUILTIN_PRESENT_PS,
       PKR_BUILTIN_FSR_VS, PKR_BUILTIN_FSR_EASU, PKR_BUILTIN_FSR_RCAS,
       PKR_BUILTIN_HIT_VS, PKR_BUILTIN_HIT_REDUCE_PS, PKR_BUILTIN_HIT_BLEND_PS,
       PKR_BUILTIN_PRESENT_GAMMA_PS, PKR_BUILTIN_COUNT };

/* Effects (fx_2_0): what D3DX would have read from the .fxo at run time. */
typedef struct pkr_lib_anno { const char *name; const char *string; } pkr_lib_anno;
typedef struct pkr_lib_param {
    const char *name;
    uint8_t cls, type, rows, columns;   /* D3DXPARAMETER_CLASS / _TYPE */
    uint16_t elements;
    uint32_t bytes, value;              /* size of the value, first default word in the value pool */
    uint16_t anno_first, anno_count;
} pkr_lib_param;
typedef struct pkr_lib_const {          /* one constant of a pass shader's table */
    uint16_t param;                     /* effect-relative parameter index */
    uint8_t set, cls;                   /* D3DXREGISTER_SET, D3DXPARAMETER_CLASS of the constant */
    uint16_t index, count;              /* registers */
} pkr_lib_const;
typedef struct pkr_lib_pass {
    const char *name;
    int16_t vs, ps;                     /* library shaders, -1 none */
    uint32_t vs_off, ps_off;            /* bytecode offsets inside the .fxo */
    uint16_t vs_first, vs_count, ps_first, ps_count;   /* constants */
    uint16_t anno_first, anno_count;
} pkr_lib_pass;
typedef struct pkr_lib_technique { const char *name; uint16_t pass_first, pass_count, anno_first, anno_count; } pkr_lib_technique;
typedef struct pkr_lib_effect {
    uint64_t hash;                      /* FNV-1a 64 of the whole .fxo */
    uint32_t size;
    const char *file;
    uint16_t param_first, param_count, tech_first, tech_count;
} pkr_lib_effect;

typedef struct pkr_lib {
    const pkr_lib_shader *shaders; uint32_t shader_count;
    const pkr_lib_map *maps;
    const char *text;
    const uint32_t *spv;
    const pkr_lib_builtin *builtins;
    const uint32_t *values;
    const pkr_lib_anno *annos;
    const pkr_lib_param *params;
    const pkr_lib_const *consts;
    const pkr_lib_pass *passes;
    const pkr_lib_technique *techniques;
    const pkr_lib_effect *effects; uint32_t effect_count;
} pkr_lib;

/* Filled from the APK's assets/shaders/pkr_shaderlib.bin by pkr_lib_load(). */
extern pkr_lib pkr_shader_library;
/* Loads the library once; 0 when it is missing or damaged (logged). */
int pkr_lib_load(void);

uint64_t pkr_fnv64(const void *data, uint32_t size);
/* The library shader of this bytecode, or NULL (logged once per hash). */
/* The shader of this bytecode: the library's entry, else a translation made
 * on the device (cached by hash; NULL only when the bytecode cannot be
 * translated). debug.pk.shaderlib=runtime translates every shader. */
const pkr_lib_shader *pkr_lib_shader_for(int pixel, const uint8_t *code, uint32_t size);
const pkr_lib_shader *pkr_lib_sampler_variant(const pkr_lib_shader *base, const uint8_t *code, uint32_t targets);

/* An effect as the native effect runtime reads it: the library's tables, or
 * tables parsed on the device from the .fxo (a mod). Indices in the records
 * are relative to these bases. */
typedef struct pkr_effect_def {
    const char *file;
    int runtime;
    uint32_t param_count, tech_count;
    const pkr_lib_param *params;      /* the effect's parameters */
    const pkr_lib_technique *techs;   /* the effect's techniques */
    const pkr_lib_pass *passes;       /* base of the techniques' pass_first */
    const pkr_lib_const *consts;      /* base of the passes' constant ranges */
    const pkr_lib_anno *annos;        /* base of every annotation range */
    const uint32_t *values;           /* base of the parameters' default values */
    const pkr_lib_shader *const *shaders;   /* base of the passes' vs/ps */
    uint32_t shader_count;
} pkr_effect_def;

/* `data` is the guest address of the .fxo the engine passes. NULL when it
 * cannot be read as an fx_2_0 effect. */
const pkr_effect_def *pkr_lib_effect_for(uint32_t data, uint32_t size);
/* Clears the backend modules cached on every entry (the Vulkan device went away). */
void pkr_lib_forget_modules(void);

#ifdef __cplusplus
}
#endif
#endif
