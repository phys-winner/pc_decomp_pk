/* Painkiller native renderer: the engine's RenderDevice (D3Dev.dll) implemented
 * directly over OpenGL ES 3 or Vulkan, without Direct3D 9 in between.
 *
 * The engine talks to D3Dev.dll only through the device object CreateDevice
 * returns (54 virtual slots, research/native-renderer.md). pkr_device.c
 * replaces CreateDevice and answers every slot natively. The slots translate
 * the engine's calls into a lean Direct3D 9 level state (this file), exactly
 * as the original D3Dev code did, and each draw resolves that state for a
 * backend (pkr_gles.c, pkr_vulkan.c). Shaders are native programs built on
 * the PC (pkr_shaderlib.h); effects run natively over the same library
 * (pkr_effect.c): no Direct3D 9 bytecode is translated at run time.
 *
 * Conventions shared by both backends:
 *   - every render target, the back buffer included, stores its rows top-down
 *     as Direct3D does: shaders negate clip-space Y (vpFlip = -1), the GL
 *     present blit flips once, Vulkan needs no flip at all;
 *   - D3D9's half-pixel offset is applied in the vertex stage (vpHalfPixel);
 *   - textures keep Direct3D's channel order in memory and sample through a
 *     component swizzle (BGRA, XRGB, L8, A8 ...), so uploads are plain copies. */
#ifndef PKR_INTERNAL_H
#define PKR_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "pkr_gamma.h"

#ifdef __cplusplus
extern "C" {
#endif

void void_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define PKR_LOG(...) void_log("[pkr] " __VA_ARGS__)

enum { PKR_BACKEND_NONE = 0, PKR_BACKEND_GLES = 1, PKR_BACKEND_VULKAN = 2 };
/* 0 when the native renderer is not selected (the old Direct3D 9 path runs). */
int pkr_selected_backend(void);
const char *pkr_backend_name(int backend);
void pkr_install(void);            /* hooks CreateDevice; called once after the modules are loaded */

/* ------------------------------------------------------------ formats */
/* What a texture stores on the GPU. Direct3D's byte order is kept; the swizzle
 * maps it to what shaders read. */
enum pkr_gpu_format {
    PKR_GPU_NONE = 0,
    PKR_GPU_RGBA8,      /* 4 bytes per texel, D3D memory order B,G,R,A (swizzled) or RGBA (render targets) */
    PKR_GPU_RG8,        /* A8L8 */
    PKR_GPU_R8,         /* L8, A8 */
    PKR_GPU_RG8_SNORM,  /* V8U8 */
    PKR_GPU_RGBA8_SNORM,/* Q8W8V8U8 */
    PKR_GPU_RGB565,     /* R5G6B5 as stored (B in low bits: swizzled) */
    PKR_GPU_RGBA4,      /* A4R4G4B4 */
    PKR_GPU_RGB5A1,     /* A1R5G5B5 / X1R5G5B5 */
    PKR_GPU_BC1, PKR_GPU_BC2, PKR_GPU_BC3,
    /* the launcher's converted cache (pkr_texcache.c): 4x4 blocks of 8, 16 and 16 bytes */
    PKR_GPU_ETC2_RGB, PKR_GPU_ETC2_RGBA, PKR_GPU_ASTC_4x4,
    PKR_GPU_R16F, PKR_GPU_RG16F, PKR_GPU_RGBA16F, PKR_GPU_R32F, PKR_GPU_RGBA32F,
    PKR_GPU_D24S8,
    PKR_GPU_COUNT
};

/* Component swizzle: what each of R,G,B,A of the shader read takes. */
enum { PKR_SW_R = 0, PKR_SW_G, PKR_SW_B, PKR_SW_A, PKR_SW_ZERO, PKR_SW_ONE };

typedef struct pkr_format {
    uint32_t d3d;                 /* D3DFORMAT */
    uint8_t gpu;                  /* pkr_gpu_format */
    uint8_t swizzle[4];
    uint8_t block;                /* 4 for BC formats (4x4 blocks), else 1 */
    uint8_t bytes;                /* bytes per texel, or per 4x4 block for BC */
    uint8_t depth;
} pkr_format;

/* Formats of the converted cache: not Direct3D's, named like its FOURCC codes. */
#define PKR_FMT_ETC2_RGB 0x31454B50u    /* 'PKE1' */
#define PKR_FMT_ETC2_RGBA 0x32454B50u   /* 'PKE2' */
#define PKR_FMT_ASTC_4x4 0x34414B50u    /* 'PKA4' */
const pkr_format *pkr_format_find(uint32_t d3dfmt);
uint32_t pkr_format_pitch(const pkr_format *f, uint32_t width);      /* bytes of one row (block row) */
uint32_t pkr_format_rows(const pkr_format *f, uint32_t height);      /* rows (block rows) */
uint32_t pkr_format_level_size(const pkr_format *f, uint32_t w, uint32_t h);
/* Decode BC1/2/3 blocks to RGBA8 (R,G,B,A byte order). */
void pkr_decode_bc(int bc, const uint8_t *src, uint32_t width, uint32_t height, uint32_t pitch, uint8_t *rgba);

/* -------------------------------------------------------- resources */
enum { PKR_TEX_2D = 0, PKR_TEX_CUBE = 1, PKR_TEX_3D = 2 };

typedef struct pkr_texture {
    int kind;                     /* PKR_TEX_* */
    int render_target, depth;     /* colour render target / depth-stencil surface */
    uint32_t width, height, depth_or_layers, levels;
    uint32_t d3dfmt;
    const pkr_format *fmt;        /* the format as it is stored (DXT may decode to RGBA8 on GPUs without BC) */
    uint8_t swizzle[4];
    uint32_t samples;             /* MSAA samples of a render target, 0/1 none */
    uint32_t mem_bytes;
    uint32_t guest_desc;          /* the engine Texture (guest VA) that owns the handle */
    /* Lockable textures (slot 26/27): a guest copy of level 0 in Direct3D layout. */
    uint32_t lock_mem, lock_pitch;
    int dynamic, menu_cursor;
    uint8_t dxt16;                /* DXT1 decoded to 16 bits: 1 RGB565, 2 RGB5A1 (pkr_texture.c) */
    void *backend;                /* backend object */
} pkr_texture;

enum { PKR_BUF_VERTEX = 2, PKR_BUF_INDEX = 1 };

typedef struct pkr_buffer {
    int type;                     /* PKR_BUF_* */
    uint32_t count, stride, size;
    uint32_t static_data;         /* guest VA the engine created it from (not lockable) */
    int index32;
    int dynamic;
    /* Lock: the engine writes into a guest staging area that is copied at unlock. */
    uint32_t staging;             /* guest VA of `size` bytes, allocated on first lock */
    uint32_t lock_offset, lock_size;
    int locked;
    uint32_t gl_name;             /* GLES: the buffer object when it never changes (0: see backend). On the
                                     line the stream setup already loaded: a draw then reads no gl_buf. */
    void *backend;
    uint64_t version;             /* bumped on every write (for the backends' upload tracking) */
} pkr_buffer;                     /* 64 bytes, allocated on a cache line of its own (pkr_buffer_create) */

/* D3DVERTEXELEMENT9 */
typedef struct pkr_element {
    uint16_t stream, offset;
    uint8_t type, method, usage, usage_index;
} pkr_element;

#define PKR_MAX_ELEMENTS 32
typedef struct pkr_decl {
    int count;
    pkr_element el[PKR_MAX_ELEMENTS];
    uint32_t hash;
} pkr_decl;

struct pkr_lib_shader;

/* A game shader: its entry of the build-time library (pkr_shaderlib.h). */
typedef struct pkr_shader {
    int pixel;
    const struct pkr_lib_shader *lib;
    uint32_t hash;                /* low half of the library hash (traces) */
    int major, minor;
    uint32_t sampler_types;       /* 2 bits per sampler register (0 2D, 1 cube, 2 volume) */
    uint32_t samplers;            /* bit per used sampler register */
    uint32_t id;
    uint8_t *bytecode;            /* original PS1 bytes for draw-time sampler targets */
    uint32_t targets;             /* sampler override key of this variant */
    struct pkr_shader *next_variant;
} pkr_shader;

/* An engine shader handle (slots 33/34/38): what SetShader binds. */
typedef struct pkr_shader_entry {
    int type;                     /* 1 vertex, 2 pixel */
    pkr_shader *shader;           /* NULL for a fixed-function vertex entry */
    pkr_decl decl;                /* explicit declaration (count 0: use fvf) */
    uint32_t fvf;
    uint32_t *tokens;             /* copy of the bytecode for the dedupe search */
    uint32_t token_count;
} pkr_shader_entry;

typedef struct pkr_query {
    int live, issued, pending;
    uint32_t visible_pixels;      /* the last answer */
    void *backend;
} pkr_query;

/* ------------------------------------------------------------ state */
typedef struct pkr_light {        /* D3DLIGHT9 */
    uint32_t type;
    float diffuse[4], specular[4], ambient[4];
    float position[3], direction[3];
    float range, falloff, att0, att1, att2, theta, phi;
} pkr_light;

typedef struct pkr_material {     /* D3DMATERIAL9 */
    float diffuse[4], ambient[4], specular[4], emissive[4];
    float power;
} pkr_material;

#define PKR_STAGES 8
#define PKR_SAMPLERS 16

typedef struct pkr_target {       /* a colour or depth attachment */
    pkr_texture *tex;             /* NULL: the back buffer (colour) / its depth (depth) */
    uint32_t face;
    int none;                     /* explicitly no attachment */
} pkr_target;

typedef struct pkr_state {
    uint32_t rs[256];
    uint32_t tss[PKR_STAGES][33];
    uint32_t ss[PKR_SAMPLERS][14];
    float world[16], view[16], proj[16];
    float texm[PKR_STAGES][16];
    pkr_material material;
    pkr_light lights[8];
    int light_enable[8];
    pkr_texture *textures[PKR_SAMPLERS];
    struct { pkr_buffer *buf; uint32_t offset, stride; } streams[8];
    pkr_buffer *indices;
    pkr_decl decl;                /* the active declaration (explicit or from fvf) */
    uint32_t fvf;                 /* nonzero when the declaration came from an FVF */
    pkr_shader *vs, *ps;
    float vs_f[256][4];
    int32_t vs_i[16][4], vs_b[16];
    float ps_f[32][4];
    int32_t ps_i[16][4], ps_b[16];
    uint32_t vs_f_dirty_lo, vs_f_dirty_hi, ps_f_dirty;   /* register ranges written since the last draw */
    struct { int32_t x, y, w, h; float minz, maxz; } viewport;
    struct { int32_t l, t, r, b; } scissor;
    pkr_target color, depth;
    uint32_t generation;          /* bumped on every state change the backends cache */
} pkr_state;

/* ------------------------------------------------------- draw packet */
/* Everything a backend needs for one draw, resolved from pkr_state. */
typedef struct pkr_ff_key {       /* fixed-function program identity (pkr_ff.c), compared bytewise */
    uint8_t vs[64];
    uint8_t ps[96];
    uint32_t vs_hash, ps_hash;    /* 0 when that half is a shader */
} pkr_ff_key;

typedef struct pkr_draw {
    uint32_t primitive;           /* D3DPRIMITIVETYPE */
    int indexed;
    uint32_t start;               /* first vertex or first index */
    uint32_t count;               /* vertices or indices */
    int32_t base_vertex;
    uint32_t min_index, vertex_count;
    pkr_shader *vs, *ps;          /* NULL: fixed function for that stage */
    pkr_ff_key ff;                /* valid for the fixed-function stages */
    int alpha_func;               /* 0 none, else D3DCMP_* applied in the pixel stage */
    float alpha_ref;
    float clip_scale;             /* first-person model FOV correction, otherwise 1 */
    int fog;                      /* fixed-function fog blend applied after a pixel shader */
} pkr_draw;

/* ----------------------------------------------------------- device */
typedef struct pkr_backend pkr_backend;

typedef struct pkr_device {
    uint32_t guest;               /* the guest device object */
    int backend_kind;
    const pkr_backend *be;
    void *be_state;

    uint16_t gamma_ramp[PKR_GAMMA_ENTRIES];
    uint32_t gamma_generation;
    int gamma_identity;

    /* Engine-visible facts */
    uint32_t hwclass;
    uint32_t max_stages, max_textures, max_anisotropy;
    uint32_t bb_width, bb_height;     /* the back buffer the engine sees (logical size) */
    uint32_t view_w, view_h;          /* the frame layout scaled onto the back buffer: bb size, or the guest's
                                         larger stale frame size after a mode change (pkr_frame_layout) */
    uint32_t render_percent;          /* world render scale */
    uint32_t samples;                 /* back buffer MSAA */
    int bc_formats;                   /* PKR_BC1/2/3 bits: the DXT formats the backend samples directly, each
                                         checked on its own (pkr_bc_sampled); a missing one is decoded or
                                         taken from the converted cache, the others stay original */
    int cache_etc2, cache_astc;       /* it samples the converted cache's ETC2 (RGB8, RGBA8) / ASTC 4x4 LDR */
    int fullscreen;
    uint32_t hwnd;

    /* Resource tables (handles are indices; 0 is never a texture) */
    pkr_texture **textures; uint32_t texture_count, texture_cap;
    pkr_buffer **buffers; uint32_t buffer_count, buffer_cap;
    pkr_shader_entry *shaders; uint32_t shader_count, shader_cap;
    pkr_query *queries; uint32_t query_count, query_cap;

    pkr_state st;
    /* Engine-level caches of the original (material state bytes, stage descriptors) */
    uint8_t mat_cache[16];
    uint32_t mat_fog_color, mat_ambient, mat_tfactor, fog_color_saved;
    int mat_valid;
    uint8_t stage_cache[PKR_STAGES][8];
    int32_t stage_texture[PKR_STAGES];
    int cull_flip;
    uint32_t vertex_count_stream0;
    int indexed;

    /* Frame and statistics */
    uint32_t frame;
    uint32_t frame_prims, frame_draws;
    uint64_t total_draws;
    struct { int32_t x, y, w, h, full_w, full_h; float minz, maxz; } frame_vp;
    int in_frame;

    /* Render scale below 100%: the 3D scene draws into a smaller buffer and the
     * interface into one of the logical size. The first pre-transformed draw
     * into the back buffer promotes the frame to the interface buffer (the
     * scene is upscaled into it, FSR1 when enabled), as the Direct3D 9 path does. */
    int ui_split, ui_promoted;
    struct { uint32_t view, frame; unsigned next; int ui; float strength; } hit_blur;
} pkr_device;

extern pkr_device *pkr_dev;

/* ---------------------------------------------------------- backend */
typedef struct pkr_tex_desc {
    int kind;
    uint32_t width, height, depth_or_layers, levels;
    const pkr_format *fmt;
    uint8_t swizzle[4];
    int render_target, depth;
    uint32_t samples;
    int dynamic;
    int autogen_mips;             /* the backend builds levels 1.. from level 0 */
} pkr_tex_desc;

struct pkr_backend {
    const char *name;
    int (*init)(pkr_device *d);                       /* creates the context on the current window */
    void (*shutdown)(pkr_device *d);
    int (*set_mode)(pkr_device *d);                   /* (re)create the back buffer at d->bb_* */
    void *(*tex_create)(pkr_device *d, const pkr_tex_desc *desc);
    void (*tex_upload)(pkr_device *d, pkr_texture *t, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
        uint32_t z, uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice);
    void (*tex_generate_mips)(pkr_device *d, pkr_texture *t);
    /* Level 0 of an uncompressed 2D texture as stored (Direct3D byte order); 0 if unsupported. */
    int (*tex_read)(pkr_device *d, pkr_texture *t, void *out, uint32_t pitch);
    /* Level 0 of a 2D texture into slice z of a volume of the same format. */
    int (*tex_copy_slice)(pkr_device *d, pkr_texture *src, pkr_texture *dst, uint32_t z);
    void (*tex_destroy)(pkr_device *d, pkr_texture *t);
    void *(*buf_create)(pkr_device *d, pkr_buffer *b, const void *data);
    /* `discard`: the engine locked from offset 0 (D3DLOCK_DISCARD): earlier
     * contents are no longer needed, draws already recorded keep theirs. */
    void (*buf_update)(pkr_device *d, pkr_buffer *b, uint32_t offset, uint32_t size, const void *data, int discard);
    void (*buf_destroy)(pkr_device *d, pkr_buffer *b);
    void (*begin_frame)(pkr_device *d);
    void (*clear)(pkr_device *d, uint32_t flags, uint32_t color, float z, uint32_t stencil);
    void (*draw)(pkr_device *d, const pkr_draw *draw);
    /* StretchRect of the back buffer (colour) or of the current depth into level 0 of `dst`. */
    int (*copy_backbuffer)(pkr_device *d, pkr_texture *dst);
    int (*copy_depth)(pkr_device *d, pkr_texture *dst);
    void (*present)(pkr_device *d);
    void *(*query_create)(pkr_device *d);
    void (*query_begin)(pkr_device *d, pkr_query *q);
    void (*query_end)(pkr_device *d, pkr_query *q);
    int (*query_result)(pkr_device *d, pkr_query *q, int *visible);   /* 1 when answered */
    void (*query_destroy)(pkr_device *d, pkr_query *q);
    /* RGBA8 copy of the back buffer as shown (screenshots); returns malloc'ed rows top-down. */
    uint8_t *(*read_backbuffer)(pkr_device *d, uint32_t *w, uint32_t *h);
    void (*shader_destroy)(pkr_device *d, pkr_shader *s);
    /* Upscales the scene into the interface buffer; later back-buffer work goes there. */
    void (*ui_promote)(pkr_device *d);
    /* Writes one of two reduced hit histories, then blends it over the current frame. */
    int (*hit_blur)(pkr_device *d, unsigned slot, float history_weight, float strength);
};

extern const pkr_backend pkr_gles_backend;
extern const pkr_backend pkr_vulkan_backend;

/* ------------------------------------------------------------- core */
void pkr_state_reset(pkr_device *d);                   /* D3Dev's sub_190053F0 defaults */
void pkr_hit_blur_size(uint32_t src_w, uint32_t src_h, uint32_t *width, uint32_t *height);
void pkr_set_rs(pkr_device *d, uint32_t state, uint32_t value);
void pkr_set_tss(pkr_device *d, uint32_t stage, uint32_t type, uint32_t value);
void pkr_set_ss(pkr_device *d, uint32_t sampler, uint32_t type, uint32_t value);
void pkr_set_transform(pkr_device *d, uint32_t which, const float *m);
void pkr_set_texture(pkr_device *d, uint32_t stage, pkr_texture *t);
void pkr_set_fvf(pkr_device *d, uint32_t fvf);
void pkr_set_decl(pkr_device *d, const pkr_decl *decl);
int pkr_fvf_to_decl(uint32_t fvf, pkr_decl *out);
void pkr_decl_hash(pkr_decl *decl);
void pkr_set_vs(pkr_device *d, pkr_shader *s);
void pkr_set_ps(pkr_device *d, pkr_shader *s);
void pkr_set_vs_f(pkr_device *d, uint32_t start, const float *data, uint32_t count);
void pkr_set_ps_f(pkr_device *d, uint32_t start, const float *data, uint32_t count);
void pkr_set_vs_b(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count);
void pkr_set_ps_b(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count);
void pkr_set_vs_i(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count);
void pkr_set_ps_i(pkr_device *d, uint32_t start, const int32_t *data, uint32_t count);
void pkr_draw_primitive(pkr_device *d, uint32_t type, uint32_t start, uint32_t prims, int indexed,
    int32_t base_vertex, uint32_t min_index, uint32_t vertices);
uint32_t pkr_prim_vertices(uint32_t type, uint32_t prims);

/* Fixed function (pkr_ff.c): the state as the constants of shaders/ff.vert and ff.frag */
void pkr_ff_key_build(const pkr_device *d, const pkr_draw *draw, pkr_ff_key *key, int need_vs, int need_ps);
uint32_t pkr_texture_projection_count(uint32_t flags, int vertex_shader);
float pkr_ps1_projection(const pkr_state *st, const pkr_draw *draw);
/* (constant id, value) pairs of a fixed-function half; returns the count. */
int pkr_ff_spec(const pkr_ff_key *key, int pixel, uint32_t *ids, int32_t *values, int cap);
int pkr_ff_valid(const pkr_ff_key *key, int pixel);
/* The same values as #define lines for OpenGL ES. */
void pkr_ff_defines(const pkr_ff_key *key, int pixel, char *out, size_t cap);
/* Vertex input location of the fixed-function vertex half for an element; -1 if unused. */
int pkr_ff_input_location(uint8_t usage, uint8_t usage_index);
#define PKR_FF_INPUTS 0x3FF9u     /* locations ff.vert declares: 0, 3, 4, 5, 6..13 */
/* Uniform block layout of the fixed-function halves (pkr_ff.c fills it per draw). */
typedef struct pkr_ff_uniforms {
    float world_view[16];         /* column-major for GLSL: world * view, then projection */
    float proj[16];
    float normal[12];             /* inverse transpose of world*view (3 vec4 rows) */
    float view[16];
    float texm[PKR_STAGES][16];
    float viewport[4];            /* x, y, w, h of the D3D viewport (for XYZRHW) */
    float material_diffuse[4], material_ambient[4], material_specular[4], material_emissive[4];
    float material_power[4];
    float global_ambient[4];
    float light_diffuse[8][4], light_specular[8][4], light_ambient[8][4];
    float light_position[8][4], light_direction[8][4];
    float light_atten[8][4];      /* att0, att1, att2, range */
    float light_spot[8][4];       /* cos(theta/2), cos(phi/2), falloff, type */
    float fog[4];                 /* start, end, density, 1/(end-start) */
    float fog_color[4];
    float tfactor[4];
    float bumpenv[PKR_STAGES][4];
    float alpha_ref[4];
} pkr_ff_uniforms;
void pkr_ff_uniforms_fill(const pkr_device *d, pkr_ff_uniforms *u);

/* Shaders (pkr_shader.c): entries of the build-time library, no translation */
pkr_shader *pkr_shader_create(pkr_device *d, int pixel, const uint8_t *bytecode, uint32_t size);
pkr_shader *pkr_shader_from_library(const struct pkr_lib_shader *lib, const uint8_t *bytecode);
pkr_shader *pkr_shader_for_textures(pkr_shader *s, const pkr_state *st);
void pkr_shader_release(pkr_device *d, pkr_shader *s);
uint32_t pkr_bytecode_size(uint32_t va);
const char *pkr_shader_text(const pkr_shader *s);       /* GLSL body (traces, OpenGL ES) */
int pkr_shader_writes_fog(const pkr_shader *vs);
int pkr_shader_attribute(const pkr_shader *vs, int index, int *usage, int *usage_index);
int pkr_shader_attribute_count(const pkr_shader *vs);
uint32_t pkr_shader_pack_constants(const pkr_shader *s, const pkr_state *st, uint8_t *out, uint32_t cap);
/* Vertex input decoding (pkr_spec.h PKR_DECODE_*) of an element type. */
uint8_t pkr_decode_mode(uint8_t type, int vulkan);
const pkr_element *pkr_input_element(const pkr_decl *decl, const pkr_shader *vs, uint32_t loc);
uint64_t pkr_decode_modes(const pkr_decl *decl, const pkr_shader *vs, int vulkan, uint8_t modes[16]);
char *pkr_gles_program_text(const char *body, const char *defines);
void pkr_shader_defines(char *out, size_t cap, int pixel, const uint8_t modes[16], int alpha_func, int fog);

/* Textures (pkr_texture.c) */
uint32_t pkr_texture_add(pkr_device *d, pkr_texture *t);
pkr_texture *pkr_texture_get(pkr_device *d, int32_t handle);
pkr_texture *pkr_texture_new(pkr_device *d, const pkr_tex_desc *desc, uint32_t d3dfmt);
void pkr_texture_free(pkr_device *d, pkr_texture *t);
int pkr_texture_create_from_desc(pkr_device *d, uint32_t desc);   /* slot 18 */
uint32_t pkr_texture_lock(pkr_device *d, uint32_t desc, uint32_t pitch_out);
void pkr_texture_unlock(pkr_device *d, uint32_t desc);
void pkr_texture_release_handles(pkr_device *d, uint32_t handles, uint32_t count);
void pkr_texture_release_all(pkr_device *d);
/* Decoded image of a file the engine handed over (DDS/TGA/BMP): RGBA8 or BC blocks. */
typedef struct pkr_image {
    int kind;                     /* PKR_TEX_2D / CUBE */
    uint32_t width, height, levels, faces;
    uint32_t d3dfmt;              /* D3DFMT of `data` */
    uint8_t *data;                /* face-major, then level; Direct3D layout */
    size_t size;
    uint32_t src_width, src_height;
    /* An image of the converted cache (pkr_texcache.c): `data` belongs to the cache's mapping. */
    int borrowed, cached;
    uint32_t src_fmt;             /* the DDS file's D3DFMT (memory statistics) */
    uint32_t src_levels;          /* levels the DDS file has; the cache holds a full chain */
} pkr_image;
int pkr_image_info(const uint8_t *file, size_t size, uint32_t *w, uint32_t *h, uint32_t *fmt);
int pkr_image_load(const uint8_t *file, size_t size, pkr_image *out);
void pkr_image_free(pkr_image *img);
/* The DXT formats a backend samples (pkr_device.bc_formats): BC1 = DXT1, BC2 = DXT2/3, BC3 = DXT4/5. */
enum { PKR_BC1 = 1, PKR_BC2 = 2, PKR_BC3 = 4, PKR_BC_ALL = 7 };
int pkr_bc_bit(uint32_t d3dfmt);                       /* 0 for a format that is not DXT */
int pkr_bc_sampled(const pkr_device *d, uint32_t d3dfmt);
/* The converted cache (pkr_texcache.c): used for a DXT file whose format the driver lacks. */
int pkr_texcache_active(const pkr_device *d, uint32_t source_fourcc);
int pkr_texcache_find(pkr_device *d, const uint8_t *file, size_t size, uint32_t source_fourcc, pkr_image *out);
void pkr_texcache_stats(uint64_t *hits, uint64_t *misses, uint64_t *bytes);
void pkr_texcache_report(void);                        /* a log line with the counts */

/* Buffers (pkr_buffer.c) */
int32_t pkr_buffer_create(pkr_device *d, uint32_t data, uint32_t flags, uint32_t count, uint32_t stride);
uint32_t pkr_buffer_lock(pkr_device *d, int32_t handle, uint32_t first, uint32_t count);
void pkr_buffer_unlock(pkr_device *d, int32_t handle);
void pkr_buffer_release_handles(pkr_device *d, uint32_t handles, uint32_t count);
void pkr_buffer_release_all(pkr_device *d);
pkr_buffer *pkr_buffer_get(pkr_device *d, int32_t handle);

/* Effects (pkr_effect.c): slot 39, CreateEffect, over native effects */
void pkr_slot_create_effect(void);

/* Pacing and present helpers (pkr_present.c) */
/* pkr_bench.c: the QA benchmark window ("__port__/bench/<seconds>/<label>", any thread to request). */
void pkr_bench_request(int seconds, const char *label);
void pkr_bench_frame(pkr_device *d, uint64_t now_ns);
int pkr_bench_wants_gpu(void);                    /* a window runs: backends time whole frames on the GPU */
void pkr_bench_gpu_frame(uint64_t gpu_ns);        /* one frame's GPU time, when the backend has it */
void pkr_pace_frame(void);                       /* the frame limiter's deadline wait */
int pkr_pace_swap_interval(void);                /* 1 when FIFO should pace */
int pkr_pace_unlimited(void);                    /* 1 when the cap is "no limit" (benchmark) */
float pkr_pace_limit(void);
void pkr_pace_set_limit(float fps);         /* the player changed the cap */
int pkr_frame_live(void);                       /* a native device exists */
uint32_t pkr_frame_now(void);                   /* its present counter (input pacing) */
uint32_t pkr_display_refresh(void);
unsigned pkr_presentation_cadence(void);
void pkr_frame_presented(pkr_device *d, const char *backend, double extra_ms);
void pkr_record_present(void);                  /* a frame reached the display (eglSwapBuffers / vkQueuePresentKHR) */

/* The launcher's renderer failure policy (launcher/native/replacements/renderer_failure.h, owner's decision of
 * 24 November 2026), pkr_present.c: a renderer that cannot start, or loses its GPU device, stops the game; no
 * other renderer or driver takes over. pkr_fail_note keeps the first cause seen while a backend starts (printf
 * format); pkr_renderer_failed records the failure for the launcher, hands it to GameActivity (which opens the
 * launcher) and ends the process; pkr_renderer_lost is a GPU device loss (VK_ERROR_DEVICE_LOST,
 * EGL_CONTEXT_LOST). pkr_renderer_qa_start: the QA switch debug.pk.renderer_fail asks the selected renderer to
 * fail its start (then it does not return). */
void pkr_fail_note(const char *format, ...) __attribute__((format(printf, 1, 2)));
const char *pkr_fail_reason(void);
void pkr_renderer_failed(const char *reason, int device_lost) __attribute__((noreturn));
void pkr_renderer_lost(const char *reason) __attribute__((noreturn));
int pkr_renderer_has_presented(void);
void pkr_renderer_qa_start(void);
/* Fit `sw` x `sh` into `dw` x `dh` keeping the aspect ratio. */
void pkr_fit(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int32_t *x, int32_t *y, int32_t *w, int32_t *h);
int pkr_env_int(const char *name, int fallback, int lo, int hi);
void pkr_scene_dimensions(const pkr_device *d, uint32_t *w, uint32_t *h);

/* FSR1 shared by the backends (pkr_fsr.c) */
int pkr_fsr_world(void);
int pkr_fsr_ui(void);
void pkr_frame_layout(pkr_device *d);
void pkr_fsr_note(int ready);
int pkr_upscaler_status(void);
void pkr_fsr_constants(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, uint32_t easu[16], uint32_t rcas[4]);
const char *pkr_fsr_vertex_source(int vulkan);
char *pkr_fsr_source(int rcas, int vulkan);

/* Guest helpers */
uint64_t pkr_now_ns(void);

#ifdef __cplusplus
}
#endif
#endif
