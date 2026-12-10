/* Textures by handle (slot 18 and its paths, slots 26-29, 48).
 *
 * The original loads image files with D3DXCreate(Cube)TextureFromFileInMemoryEx
 * (D3DX_DEFAULT mip chain, box mip filter, the file's format) and builds raw,
 * dynamic, volume, dudv and render-target textures with Direct3D 9 calls. Here
 * DDS (DXT1/3/5, uncompressed, cube maps), TGA and BMP are decoded natively;
 * the descriptor fields the engine reads afterwards are written as the original
 * writes them. Engine Texture descriptor (guest):
 *   +0 type (0 2D file/raw, 1 cube file, 2 volume, 19 cube RT, 20 RT, 21 depth, 22 normalization cube)
 *   +1 render-target format code, +4 flags, +6 volume bits, +20 data, +24 data size,
 *   +28 handle, +32 frames, +36 frame handles, +164..+184 results, +172/+176/+180 size,
 *   +188 name, +200 LOD category, +204 memory category, +208 locked. */
#include "pkr_internal.h"
#include "../host/host.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include <sys/system_properties.h>
#include <unistd.h>

#define D_TYPE 0u
#define D_RTFMT 1u
#define D_FLAGS 4u
#define D_VOLBITS 6u
#define D_DATA 20u
#define D_SIZE 24u
#define D_HANDLE 28u
#define D_FRAMES 32u
#define D_FRAME0 36u
#define D_R41 164u
#define D_R42 168u
#define D_W 172u
#define D_H 176u
#define D_D 180u
#define D_BYTES 184u
#define D_NAME 188u
#define D_LODCAT 200u
#define D_MEMCAT 204u
#define D_LOCKED 208u

#define F_TEX_MB 0x010u
#define F_LOD_SKIP 0x048u

#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define FMT_DXT1 FOURCC('D', 'X', 'T', '1')
#define FMT_DXT2 FOURCC('D', 'X', 'T', '2')
#define FMT_DXT3 FOURCC('D', 'X', 'T', '3')
#define FMT_DXT4 FOURCC('D', 'X', 'T', '4')
#define FMT_DXT5 FOURCC('D', 'X', 'T', '5')

/* ------------------------------------------------------------- formats */
#define SW(r, g, b, a) {PKR_SW_##r, PKR_SW_##g, PKR_SW_##b, PKR_SW_##a}
static const pkr_format formats[] = {
    {21, PKR_GPU_RGBA8, SW(B, G, R, A), 1, 4, 0},          /* A8R8G8B8: bytes B,G,R,A */
    {22, PKR_GPU_RGBA8, SW(B, G, R, ONE), 1, 4, 0},        /* X8R8G8B8 */
    {32, PKR_GPU_RGBA8, SW(R, G, B, A), 1, 4, 0},          /* A8B8G8R8 */
    {33, PKR_GPU_RGBA8, SW(R, G, B, ONE), 1, 4, 0},        /* X8B8G8R8 */
    {23, PKR_GPU_RGB565, SW(R, G, B, ONE), 1, 2, 0},       /* R5G6B5 */
    {28, PKR_GPU_R8, SW(ZERO, ZERO, ZERO, R), 1, 1, 0},    /* A8 */
    {50, PKR_GPU_R8, SW(R, R, R, ONE), 1, 1, 0},           /* L8 */
    {51, PKR_GPU_RG8, SW(R, R, R, G), 1, 2, 0},            /* A8L8 */
    {60, PKR_GPU_RG8_SNORM, SW(R, G, ONE, ONE), 1, 2, 0},  /* V8U8 */
    {63, PKR_GPU_RGBA8_SNORM, SW(R, G, B, A), 1, 4, 0},    /* Q8W8V8U8 */
    {111, PKR_GPU_R16F, SW(R, ONE, ONE, ONE), 1, 2, 0},
    {112, PKR_GPU_RG16F, SW(R, G, ONE, ONE), 1, 4, 0},
    {113, PKR_GPU_RGBA16F, SW(R, G, B, A), 1, 8, 0},
    {114, PKR_GPU_R32F, SW(R, ONE, ONE, ONE), 1, 4, 0},
    {116, PKR_GPU_RGBA32F, SW(R, G, B, A), 1, 16, 0},
    {75, PKR_GPU_D24S8, SW(R, R, R, R), 1, 4, 1},
    {77, PKR_GPU_D24S8, SW(R, R, R, R), 1, 4, 1},
    {FMT_DXT1, PKR_GPU_BC1, SW(R, G, B, A), 4, 8, 0},
    {FMT_DXT2, PKR_GPU_BC2, SW(R, G, B, A), 4, 16, 0},
    {FMT_DXT3, PKR_GPU_BC2, SW(R, G, B, A), 4, 16, 0},
    {FMT_DXT4, PKR_GPU_BC3, SW(R, G, B, A), 4, 16, 0},
    {FMT_DXT5, PKR_GPU_BC3, SW(R, G, B, A), 4, 16, 0},
    /* the converted cache: R,G,B,A as the converter wrote them */
    {PKR_FMT_ETC2_RGB, PKR_GPU_ETC2_RGB, SW(R, G, B, ONE), 4, 8, 0},
    {PKR_FMT_ETC2_RGBA, PKR_GPU_ETC2_RGBA, SW(R, G, B, A), 4, 16, 0},
    {PKR_FMT_ASTC_4x4, PKR_GPU_ASTC_4x4, SW(R, G, B, A), 4, 16, 0},
};
/* RGBA8 in R,G,B,A order: what BC and the 16-bit formats decode to. */
static const pkr_format rgba8_plain = {0, PKR_GPU_RGBA8, SW(R, G, B, A), 1, 4, 0};
/* DXT1 where the GPU has no BC1 (OpenGL ES on Mali): 16 bits as OpenGL packs them (red in the top
 * bits; RGB5A1 with alpha in bit 0) instead of RGBA8, half the memory and the bandwidth. */
static const pkr_format rgb565_plain = {0, PKR_GPU_RGB565, SW(R, G, B, ONE), 1, 2, 0};
static const pkr_format rgb5a1_plain = {0, PKR_GPU_RGB5A1, SW(R, G, B, A), 1, 2, 0};
#undef SW

const pkr_format *pkr_format_find(uint32_t d3dfmt)
{
    for (size_t i = 0; i < sizeof formats / sizeof formats[0]; ++i)
        if (formats[i].d3d == d3dfmt) return &formats[i];
    return NULL;
}

uint32_t pkr_format_pitch(const pkr_format *f, uint32_t width)
{
    return f->block > 1 ? ((width + 3u) / 4u) * f->bytes : width * f->bytes;
}

uint32_t pkr_format_rows(const pkr_format *f, uint32_t height)
{
    return f->block > 1 ? (height + 3u) / 4u : height;
}

uint32_t pkr_format_level_size(const pkr_format *f, uint32_t w, uint32_t h)
{
    return pkr_format_pitch(f, w ? w : 1) * pkr_format_rows(f, h ? h : 1);
}

static int is_bc(uint32_t fmt) { return fmt == FMT_DXT1 || fmt == FMT_DXT2 || fmt == FMT_DXT3 || fmt == FMT_DXT4 || fmt == FMT_DXT5; }

int pkr_bc_bit(uint32_t fmt)
{
    return fmt == FMT_DXT1 ? PKR_BC1 : (fmt == FMT_DXT2 || fmt == FMT_DXT3) ? PKR_BC2 : (fmt == FMT_DXT4 || fmt == FMT_DXT5) ? PKR_BC3 : 0;
}

/* The selected driver samples this DXT format directly (each BC format is checked on its own). */
int pkr_bc_sampled(const pkr_device *d, uint32_t fmt)
{
    int bit = pkr_bc_bit(fmt);
    return bit && (d->bc_formats & bit) == bit;
}

/* sub_19008F80: bits per texel of a format, for the memory statistics. */
static uint32_t format_bits(uint32_t fmt)
{
    if (fmt == FMT_DXT1) return 4;
    if (is_bc(fmt)) return 8;
    const pkr_format *f = pkr_format_find(fmt);
    return f ? 8u * f->bytes : 32u;
}

/* ------------------------------------------------------------- BC decode */
static void rgb565(uint16_t c, uint8_t out[3])
{
    out[0] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
    out[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
    out[2] = (uint8_t)((c & 31) * 255 / 31);
}

static void color_block(const uint8_t *b, uint8_t out[16][4], int dxt1)
{
    uint16_t c0 = (uint16_t)(b[0] | b[1] << 8), c1 = (uint16_t)(b[2] | b[3] << 8);
    uint8_t p[4][4];
    rgb565(c0, p[0]); rgb565(c1, p[1]);
    p[0][3] = p[1][3] = 255;
    if (c0 > c1 || !dxt1) {
        for (int i = 0; i < 3; ++i) {
            p[2][i] = (uint8_t)((2 * p[0][i] + p[1][i] + 1) / 3);
            p[3][i] = (uint8_t)((p[0][i] + 2 * p[1][i] + 1) / 3);
        }
        p[2][3] = p[3][3] = 255;
    } else {
        for (int i = 0; i < 3; ++i) { p[2][i] = (uint8_t)((p[0][i] + p[1][i]) / 2); p[3][i] = 0; }
        p[2][3] = 255; p[3][3] = 0;
    }
    uint32_t bits = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    for (int i = 0; i < 16; ++i) memcpy(out[i], p[(bits >> (2 * i)) & 3], 4);
}

void pkr_decode_bc(int bc, const uint8_t *src, uint32_t width, uint32_t height, uint32_t pitch, uint8_t *rgba)
{
    uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4, block = bc == 1 ? 8 : 16;
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t *b = src + by * pitch + bx * block;
            uint8_t px[16][4];
            if (bc == 1) color_block(b, px, 1);
            else {
                color_block(b + 8, px, 0);
                if (bc == 2) {
                    for (int i = 0; i < 16; ++i) { uint8_t a = (uint8_t)((b[i / 2] >> (4 * (i & 1))) & 15); px[i][3] = (uint8_t)(a * 17); }
                } else {
                    uint8_t a[8];
                    a[0] = b[0]; a[1] = b[1];
                    if (a[0] > a[1]) for (int i = 1; i < 7; ++i) a[i + 1] = (uint8_t)(((7 - i) * a[0] + i * a[1] + 3) / 7);
                    else { for (int i = 1; i < 5; ++i) a[i + 1] = (uint8_t)(((5 - i) * a[0] + i * a[1] + 2) / 5); a[6] = 0; a[7] = 255; }
                    uint64_t bits = 0;
                    for (int i = 0; i < 6; ++i) bits |= (uint64_t)b[2 + i] << (8 * i);
                    for (int i = 0; i < 16; ++i) px[i][3] = a[(bits >> (3 * i)) & 7];
                }
            }
            for (int y = 0; y < 4; ++y) {
                uint32_t py = by * 4 + (uint32_t)y;
                if (py >= height) break;
                for (int x = 0; x < 4; ++x) {
                    uint32_t pxx = bx * 4 + (uint32_t)x;
                    if (pxx >= width) break;
                    memcpy(rgba + ((size_t)py * width + pxx) * 4, px[y * 4 + x], 4);
                }
            }
        }
    }
}

/* ------------------------------------------------------------- images */
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

void pkr_image_free(pkr_image *img) { if (!img->borrowed) free(img->data); memset(img, 0, sizeof *img); }

static uint32_t levels_full(uint32_t w, uint32_t h)
{
    uint32_t n = 1, m = w > h ? w : h;
    while (m > 1) { m >>= 1; ++n; }
    return n;
}

/* DDS: `h` is the file start; DDS_PIXELFORMAT at 76. */
static int dds_format(const uint8_t *h, uint32_t *fmt)
{
    uint32_t pf_flags = rd32(h + 80), fourcc = rd32(h + 84), bits = rd32(h + 88);
    uint32_t rmask = rd32(h + 92), gmask = rd32(h + 96), bmask = rd32(h + 100), amask = rd32(h + 104);
    if (pf_flags & 4u) {
        if (is_bc(fourcc)) { *fmt = fourcc; return 1; }
        if (fourcc >= 20 && fourcc <= 116) { *fmt = fourcc; return pkr_format_find(fourcc) != NULL; }
        return 0;
    }
    if (pf_flags & 0x80000u) { if (bits == 16) { *fmt = 60; return 1; } if (bits == 32) { *fmt = 63; return 1; } return 0; }
    if (pf_flags & 0x20000u) { *fmt = bits == 16 ? 51 : 50; return bits == 8 || bits == 16; }   /* luminance */
    if ((pf_flags & 2u) && bits == 8) { *fmt = 28; return 1; }                                 /* alpha only */
    if (bits == 32) {
        if (rmask == 0xFF0000u && gmask == 0xFF00u && bmask == 0xFFu) { *fmt = amask ? 21 : 22; return 1; }
        if (rmask == 0xFFu && gmask == 0xFF00u && bmask == 0xFF0000u) { *fmt = amask ? 32 : 33; return 1; }
        return 0;
    }
    if (bits == 16) {
        if (rmask == 0xF800u) { *fmt = 23; return 1; }
        if (rmask == 0x7C00u) { *fmt = amask ? 25 : 24; return 1; }
        if (rmask == 0x0F00u) { *fmt = 26; return 1; }
        if (rmask == 0xFFu && amask == 0xFF00u) { *fmt = 51; return 1; }
        if (rmask == 0xFFu && !amask) { *fmt = 51; return 1; }
        return 0;
    }
    if (bits == 24 && rmask == 0xFF0000u) { *fmt = 20; return 1; }
    if (bits == 8) { *fmt = 50; return 1; }
    return 0;
}

static uint32_t raw_level_size(uint32_t fmt, uint32_t w, uint32_t h)
{
    if (fmt == 20) return w * h * 3;
    if (fmt == 24 || fmt == 25 || fmt == 26) return w * h * 2;
    const pkr_format *f = pkr_format_find(fmt);
    return f ? pkr_format_level_size(f, w, h) : 0;
}

static int load_dds(const uint8_t *file, size_t size, pkr_image *out)
{
    if (size < 128 || rd32(file) != FOURCC('D', 'D', 'S', ' ')) return 0;
    const uint8_t *h = file + 4;
    uint32_t height = rd32(h + 8), width = rd32(h + 12), mips = rd32(h + 24), caps2 = rd32(h + 108);
    uint32_t flags = rd32(h + 4);
    if (!(flags & 0x20000u) || !mips) mips = 1;
    uint32_t fmt;
    if (!width || !height || !dds_format(file, &fmt)) return 0;
    int cube = (caps2 & 0x200u) != 0;
    if (caps2 & 0x200000u) return 0;   /* volume DDS: none in Painkiller's data */
    uint32_t faces = cube ? 6 : 1;
    size_t total = 0;
    for (uint32_t f = 0; f < faces; ++f)
        for (uint32_t l = 0; l < mips; ++l) total += raw_level_size(fmt, width >> l ? width >> l : 1, height >> l ? height >> l : 1);
    if (128 + total > size) {
        /* A short file: keep the levels that are there. */
        mips = 1;
        total = (size_t)raw_level_size(fmt, width, height) * faces;
        if (128 + total > size) return 0;
    }
    out->data = (uint8_t *)malloc(total);
    if (!out->data) return 0;
    if (cube) {
        /* DDS stores face-major with each face's mip chain, the layout used here. */
        memcpy(out->data, file + 128, total);
    } else memcpy(out->data, file + 128, total);
    out->kind = cube ? PKR_TEX_CUBE : PKR_TEX_2D;
    out->width = width; out->height = height; out->levels = mips; out->faces = faces;
    out->d3dfmt = fmt; out->size = total;
    out->src_width = width; out->src_height = height;
    return 1;
}

/* TGA: true colour (2/10), grey (3/11), colour-mapped (1/9). Decodes to
 * B,G,R,A bytes (A8R8G8B8) or L8. */
static int load_tga(const uint8_t *file, size_t size, pkr_image *out)
{
    if (size < 18) return 0;
    uint8_t id_len = file[0], cmap_type = file[1], type = file[2];
    uint16_t cmap_first = rd16(file + 3), cmap_len = rd16(file + 5);
    uint8_t cmap_bits = file[7];
    uint16_t width = rd16(file + 12), height = rd16(file + 14);
    uint8_t bits = file[16], desc = file[17];
    int rle = type >= 9;
    int base = rle ? type - 8 : type;
    if (!width || !height || (base != 1 && base != 2 && base != 3)) return 0;
    if (base == 2 && bits != 16 && bits != 24 && bits != 32) return 0;
    if ((base == 3 || base == 1) && bits != 8) return 0;
    size_t pos = 18u + id_len;
    const uint8_t *cmap = NULL;
    uint32_t cmap_bytes = (cmap_bits + 7u) / 8u;
    if (cmap_type) { cmap = file + pos; pos += (size_t)cmap_len * cmap_bytes; }
    if (pos > size) return 0;
    uint32_t bpp = (bits + 7u) / 8u, count = (uint32_t)width * height;
    uint8_t *pixels = (uint8_t *)malloc((size_t)count * bpp);
    if (!pixels) return 0;
    if (!rle) {
        if (pos + (size_t)count * bpp > size) { free(pixels); return 0; }
        memcpy(pixels, file + pos, (size_t)count * bpp);
    } else {
        uint32_t done = 0;
        while (done < count && pos < size) {
            uint8_t head = file[pos++];
            uint32_t n = (head & 127u) + 1u;
            if (done + n > count) n = count - done;
            if (head & 128u) {
                if (pos + bpp > size) break;
                for (uint32_t i = 0; i < n; ++i) memcpy(pixels + (size_t)(done + i) * bpp, file + pos, bpp);
                pos += bpp;
            } else {
                if (pos + (size_t)n * bpp > size) break;
                memcpy(pixels + (size_t)done * bpp, file + pos, (size_t)n * bpp);
                pos += (size_t)n * bpp;
            }
            done += n;
        }
        if (done < count) memset(pixels + (size_t)done * bpp, 0, (size_t)(count - done) * bpp);
    }
    int top_down = (desc & 0x20u) != 0;
    int grey = base == 3;
    uint32_t out_bpp = grey ? 1 : 4;
    uint8_t *img = (uint8_t *)malloc((size_t)count * out_bpp);
    if (!img) { free(pixels); return 0; }
    int has_alpha = 0;
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t sy = top_down ? y : height - 1 - y;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *s = pixels + ((size_t)sy * width + x) * bpp;
            uint8_t *d = img + ((size_t)y * width + x) * out_bpp;
            if (grey) { d[0] = s[0]; continue; }
            if (base == 1) {
                uint32_t index = (uint32_t)s[0] - cmap_first;
                const uint8_t *c = cmap && index < cmap_len ? cmap + index * cmap_bytes : NULL;
                if (c && cmap_bytes >= 3) { d[0] = c[0]; d[1] = c[1]; d[2] = c[2]; d[3] = cmap_bytes == 4 ? c[3] : 255; }
                else { d[0] = d[1] = d[2] = 0; d[3] = 255; }
                if (cmap_bytes == 4) has_alpha = 1;
            } else if (bpp == 4) { memcpy(d, s, 4); has_alpha = 1; }
            else if (bpp == 3) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; }
            else {
                uint16_t v = rd16(s);
                d[0] = (uint8_t)((v & 31) * 255 / 31); d[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31);
                d[2] = (uint8_t)(((v >> 10) & 31) * 255 / 31); d[3] = (v & 0x8000u) ? 255 : 0;
                has_alpha = 1;
            }
        }
    }
    free(pixels);
    out->kind = PKR_TEX_2D;
    out->width = width; out->height = height; out->levels = 1; out->faces = 1;
    out->d3dfmt = grey ? 50 : has_alpha && (bits == 32 || cmap_bytes == 4 || bits == 16) ? 21 : 22;
    out->data = img; out->size = (size_t)count * out_bpp;
    out->src_width = width; out->src_height = height;
    return 1;
}

/* BMP: BI_RGB 8/24/32 bit, bottom-up or top-down. */
static int load_bmp(const uint8_t *file, size_t size, pkr_image *out)
{
    if (size < 54 || file[0] != 'B' || file[1] != 'M') return 0;
    uint32_t offset = rd32(file + 10), header = rd32(file + 14);
    int32_t width = (int32_t)rd32(file + 18), height = (int32_t)rd32(file + 22);
    uint16_t bits = rd16(file + 28);
    uint32_t compression = rd32(file + 30), colors = rd32(file + 46);
    if (width <= 0 || !height || (compression != 0 && compression != 3) || offset >= size) return 0;
    int top_down = height < 0;
    uint32_t h = (uint32_t)(top_down ? -height : height), w = (uint32_t)width;
    if (bits != 8 && bits != 24 && bits != 32) return 0;
    uint32_t row = ((w * bits + 31u) / 32u) * 4u;
    if ((size_t)offset + (size_t)row * h > size) return 0;
    const uint8_t *palette = file + 14 + header;
    if (bits == 8 && !colors) colors = 256;
    uint8_t *img = (uint8_t *)malloc((size_t)w * h * 4);
    if (!img) return 0;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *s = file + offset + (size_t)(top_down ? y : h - 1 - y) * row;
        uint8_t *d = img + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; ++x, d += 4) {
            if (bits == 8) {
                uint8_t i = s[x];
                const uint8_t *c = i < colors && palette + 4u * i + 3 < file + size ? palette + 4u * i : NULL;
                d[0] = c ? c[0] : 0; d[1] = c ? c[1] : 0; d[2] = c ? c[2] : 0; d[3] = 255;
            } else if (bits == 24) { d[0] = s[3 * x]; d[1] = s[3 * x + 1]; d[2] = s[3 * x + 2]; d[3] = 255; }
            else { memcpy(d, s + 4 * x, 4); d[3] = 255; }
        }
    }
    out->kind = PKR_TEX_2D;
    out->width = w; out->height = h; out->levels = 1; out->faces = 1;
    out->d3dfmt = 22; out->data = img; out->size = (size_t)w * h * 4;
    out->src_width = w; out->src_height = h;
    return 1;
}

int pkr_image_load(const uint8_t *file, size_t size, pkr_image *out)
{
    memset(out, 0, sizeof *out);
    if (load_dds(file, size, out)) return 1;
    if (size >= 2 && file[0] == 'B' && file[1] == 'M' && load_bmp(file, size, out)) return 1;
    if (load_tga(file, size, out)) return 1;
    return 0;
}

int pkr_image_info(const uint8_t *file, size_t size, uint32_t *w, uint32_t *h, uint32_t *fmt)
{
    if (size >= 128 && rd32(file) == FOURCC('D', 'D', 'S', ' ')) {
        *h = rd32(file + 12); *w = rd32(file + 16);
        return dds_format(file, fmt);
    }
    if (size >= 26 && file[0] == 'B' && file[1] == 'M') {
        int32_t hh = (int32_t)rd32(file + 22);
        *w = rd32(file + 18); *h = (uint32_t)(hh < 0 ? -hh : hh); *fmt = 22;
        return 1;
    }
    if (size >= 18) { *w = rd16(file + 12); *h = rd16(file + 14); *fmt = file[2] == 3 ? 50 : 21; return *w && *h; }
    return 0;
}

/* 16-bit formats and R8G8B8 become A8R8G8B8 bytes (B,G,R,A). */
static uint8_t *widen(uint32_t fmt, const uint8_t *src, uint32_t w, uint32_t h)
{
    uint8_t *out = (uint8_t *)malloc((size_t)w * h * 4);
    if (!out) return NULL;
    for (uint32_t i = 0; i < w * h; ++i) {
        uint8_t *d = out + 4 * (size_t)i;
        if (fmt == 20) { d[0] = src[3 * i]; d[1] = src[3 * i + 1]; d[2] = src[3 * i + 2]; d[3] = 255; continue; }
        uint16_t v = rd16(src + 2 * (size_t)i);
        if (fmt == 26) { d[0] = (uint8_t)((v & 15) * 17); d[1] = (uint8_t)(((v >> 4) & 15) * 17); d[2] = (uint8_t)(((v >> 8) & 15) * 17); d[3] = (uint8_t)((v >> 12) * 17); }
        else { d[0] = (uint8_t)((v & 31) * 255 / 31); d[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31); d[2] = (uint8_t)(((v >> 10) & 31) * 255 / 31); d[3] = fmt == 25 ? ((v & 0x8000u) ? 255 : 0) : 255; }
    }
    return out;
}

/* 2x2 box filter of 4-byte texels (unsigned or, for snorm, signed). */
static uint8_t *box_down(const uint8_t *src, uint32_t w, uint32_t h, uint32_t bpp, int is_signed, uint32_t *ow, uint32_t *oh)
{
    uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
    uint8_t *out = (uint8_t *)malloc((size_t)nw * nh * bpp);
    if (!out) return NULL;
    for (uint32_t y = 0; y < nh; ++y)
        for (uint32_t x = 0; x < nw; ++x)
            for (uint32_t c = 0; c < bpp; ++c) {
                uint32_t x0 = 2 * x, y0 = 2 * y, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
                if (w == 1) x0 = x1 = 0;
                if (h == 1) y0 = y1 = 0;
                int s;
                if (is_signed)
                    s = (int8_t)src[((size_t)y0 * w + x0) * bpp + c] + (int8_t)src[((size_t)y0 * w + x1) * bpp + c] +
                        (int8_t)src[((size_t)y1 * w + x0) * bpp + c] + (int8_t)src[((size_t)y1 * w + x1) * bpp + c];
                else
                    s = src[((size_t)y0 * w + x0) * bpp + c] + src[((size_t)y0 * w + x1) * bpp + c] +
                        src[((size_t)y1 * w + x0) * bpp + c] + src[((size_t)y1 * w + x1) * bpp + c];
                out[((size_t)y * nw + x) * bpp + c] = (uint8_t)(is_signed ? (int8_t)((s >= 0 ? s + 2 : s - 2) / 4) : (s + 2) / 4);
            }
    *ow = nw; *oh = nh;
    return out;
}

/* ------------------------------------------------------------- table */
uint32_t pkr_texture_add(pkr_device *d, pkr_texture *t)
{
    if (d->texture_count == d->texture_cap) {
        d->texture_cap *= 2;
        d->textures = (pkr_texture **)realloc(d->textures, d->texture_cap * sizeof *d->textures);
    }
    d->textures[d->texture_count] = t;
    return d->texture_count++;
}

pkr_texture *pkr_texture_get(pkr_device *d, int32_t handle)
{
    return handle > 0 && (uint32_t)handle < d->texture_count ? d->textures[handle] : NULL;
}

pkr_texture *pkr_texture_new(pkr_device *d, const pkr_tex_desc *desc, uint32_t d3dfmt)
{
    pkr_texture *t = (pkr_texture *)calloc(1, sizeof *t);
    t->kind = desc->kind;
    t->render_target = desc->render_target;
    t->depth = desc->depth;
    t->width = desc->width; t->height = desc->height; t->depth_or_layers = desc->depth_or_layers;
    t->levels = desc->levels;
    t->d3dfmt = d3dfmt;
    t->fmt = desc->fmt;
    memcpy(t->swizzle, desc->swizzle, 4);
    t->samples = desc->samples;
    t->dynamic = desc->dynamic;
    t->backend = d->be->tex_create(d, desc);
    if (!t->backend) { free(t); return NULL; }
    return t;
}

void pkr_texture_free(pkr_device *d, pkr_texture *t)
{
    if (!t) return;
    for (int i = 0; i < PKR_SAMPLERS; ++i) if (d->st.textures[i] == t) d->st.textures[i] = NULL;
    if (d->st.color.tex == t) { d->st.color.tex = NULL; d->st.color.none = 0; }
    if (d->st.depth.tex == t) { d->st.depth.tex = NULL; d->st.depth.none = 0; }
    d->be->tex_destroy(d, t);
    if (t->lock_mem) void_gfree(t->lock_mem);
    free(t);
}

static void add_tex_mb(pkr_device *d, uint32_t category, float mb)
{
    if (category > 11) return;
    float v;
    memcpy(&v, GPTR(d->guest + F_TEX_MB + 4 * category), 4);
    v += mb;
    memcpy(GPTR(d->guest + F_TEX_MB + 4 * category), &v, 4);
}

/* sub_19008AA0: the memory category from the texture's path. */
static void categorize(uint32_t desc)
{
    static const char *const names[] = {"decals", "hud", "items", "levels", "models", "particles", "skies", "special"};
    uint32_t name_va = MEM32(desc + D_NAME);
    if (!name_va) return;
    const char *name = (const char *)GPTR(name_va);
    for (int i = 0; i < 8; ++i)
        if (strstr(name, names[i])) {
            MEM32(desc + D_MEMCAT) = (uint32_t)(i + 1);
            if (i == 4 && MEM32(desc + D_LODCAT) == 1) MEM32(desc + D_MEMCAT) = 9;
        }
}

static const char *desc_name(uint32_t desc)
{
    uint32_t va = MEM32(desc + D_NAME);
    return va ? (const char *)GPTR(va) : "?";
}

/* ------------------------------------------------- upload helpers */
static void identity_swizzle(uint8_t sw[4]) { sw[0] = PKR_SW_R; sw[1] = PKR_SW_G; sw[2] = PKR_SW_B; sw[3] = PKR_SW_A; }

typedef struct level_data {
    const uint8_t *data;
    uint32_t w, h, pitch;
    uint8_t *owned;
} level_data;

/* DXT1 decoded to 16 bits instead of RGBA8 (OpenGL ES without BC1). A DXT1 block stores its two
 * colours as RGB565, so only the two interpolated colours lose up to one step of 5 or 6 bits;
 * a block's transparent texels (colour 3 with c0 <= c1) keep their one bit in RGB5A1.
 * debug.pk.dxt16=0 keeps RGBA8. */
static int dxt16_enabled(const pkr_device *d)
{
    static int value = -1;
    if (value < 0) {
        char v[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.dxt16", v);
        value = v[0] != '0';
        PKR_LOG("DXT1 without BC1 decodes to %s", value ? "RGB565 / RGB5A1 (16 bits)" : "RGBA8");
    }
    return value && d->backend_kind == PKR_BACKEND_GLES;
}

/* Whether any block of the DXT1 data uses its transparent colour. */
static int dxt1_has_alpha(const uint8_t *p, size_t bytes)
{
    for (size_t at = 0; at + 8 <= bytes; at += 8) {
        uint16_t c0 = (uint16_t)(p[at] | p[at + 1] << 8), c1 = (uint16_t)(p[at + 2] | p[at + 3] << 8);
        if (c0 > c1) continue;
        uint32_t bits = (uint32_t)p[at + 4] | (uint32_t)p[at + 5] << 8 | (uint32_t)p[at + 6] << 16 | (uint32_t)p[at + 7] << 24;
        for (int i = 0; i < 16; ++i, bits >>= 2) if ((bits & 3u) == 3u) return 1;
    }
    return 0;
}

/* RGBA8 (R,G,B,A bytes) to OpenGL's packed 5_6_5 or 5_5_5_1, rounded to nearest, in place. */
static void pack16(uint8_t *rgba, size_t texels, int alpha)
{
    uint16_t *out = (uint16_t *)rgba;
    for (size_t i = 0; i < texels; ++i) {
        const uint8_t *c = rgba + 4 * i;
        uint32_t r = ((uint32_t)c[0] * 31u + 127u) / 255u, b = ((uint32_t)c[2] * 31u + 127u) / 255u;
        if (alpha) {
            uint32_t g = ((uint32_t)c[1] * 31u + 127u) / 255u;
            out[i] = (uint16_t)(r << 11 | g << 6 | b << 1 | (c[3] >= 128u));
        } else {
            uint32_t g = ((uint32_t)c[1] * 63u + 127u) / 255u;
            out[i] = (uint16_t)(r << 11 | g << 5 | b);
        }
    }
}

/* Upload one image (all faces/levels from `first_level`) into a new texture.
 * BC stays BC where the backend samples it, else decodes to RGBA8; levels the
 * file lacks are generated when `want_mips`. */
static pkr_texture *texture_from_image(pkr_device *d, const pkr_image *img, uint32_t first_level, int want_mips,
    uint32_t *out_bytes)
{
    uint32_t fmt = img->d3dfmt;
    int decode_bc = is_bc(fmt) && !pkr_bc_sampled(d, fmt);
    int widen16 = fmt == 20 || fmt == 24 || fmt == 25 || fmt == 26;
    const pkr_format *f = pkr_format_find(widen16 ? 21u : fmt);
    if (!f && !decode_bc) return NULL;
    uint32_t levels_in = img->levels > first_level ? img->levels - first_level : 1;
    if (first_level >= img->levels) first_level = img->levels - 1;
    uint32_t w0 = img->width >> first_level, h0 = img->height >> first_level;
    if (!w0) w0 = 1;
    if (!h0) h0 = 1;
    int generate = want_mips && levels_in == 1 && levels_full(w0, h0) > 1 && !img->cached;
    /* The memory statistics count what the original path uploads: the DDS file's format and levels. */
    uint32_t stat_fmt = img->cached ? img->src_fmt : fmt;
    uint32_t stat_levels = img->cached ? img->src_levels : img->levels;
    pkr_tex_desc desc;
    memset(&desc, 0, sizeof desc);
    desc.kind = img->faces == 6 ? PKR_TEX_CUBE : PKR_TEX_2D;
    desc.width = w0; desc.height = h0; desc.depth_or_layers = 1;
    desc.levels = generate ? levels_full(w0, h0) : (want_mips ? levels_in : 1);
    if (decode_bc || generate) {
        /* GPU mip generation needs an uncompressed format. */
        if (is_bc(fmt)) { decode_bc = 1; f = &rgba8_plain; }
    }
    int dxt16 = 0;
    if (decode_bc && fmt == FMT_DXT1 && dxt16_enabled(d)) {
        size_t total = 0;
        for (uint32_t l = 0; l < img->levels; ++l) {
            uint32_t lw = img->width >> l, lh = img->height >> l;
            total += raw_level_size(fmt, lw ? lw : 1, lh ? lh : 1);
        }
        dxt16 = dxt1_has_alpha(img->data, total * img->faces) ? 2 : 1;
    }
    desc.fmt = dxt16 == 1 ? &rgb565_plain : dxt16 == 2 ? &rgb5a1_plain : decode_bc ? &rgba8_plain : f;
    memcpy(desc.swizzle, desc.fmt->swizzle, 4);
    desc.autogen_mips = generate;
    pkr_texture *t = pkr_texture_new(d, &desc, decode_bc ? 32u : (widen16 ? 21u : fmt));
    if (!t) return NULL;
    t->dxt16 = (uint8_t)dxt16;
    uint32_t bytes = 0;
    const uint8_t *p = img->data;
    for (uint32_t face = 0; face < img->faces; ++face) {
        for (uint32_t l = 0; l < img->levels; ++l) {
            uint32_t lw = img->width >> l, lh = img->height >> l;
            if (!lw) lw = 1;
            if (!lh) lh = 1;
            uint32_t src_size = raw_level_size(fmt, lw, lh);
            uint32_t dst_level = l - first_level;
            if (l >= first_level && dst_level < desc.levels && !(generate && dst_level > 0)) {
                const uint8_t *data = p;
                uint8_t *owned = NULL;
                uint32_t pitch;
                if (decode_bc) {
                    owned = (uint8_t *)malloc((size_t)lw * lh * 4);
                    int bc = fmt == FMT_DXT1 ? 1 : (fmt == FMT_DXT2 || fmt == FMT_DXT3) ? 2 : 3;
                    pkr_decode_bc(bc, p, lw, lh, ((lw + 3) / 4) * (bc == 1 ? 8u : 16u), owned);
                    data = owned; pitch = lw * 4;
                    if (dxt16) { pack16(owned, (size_t)lw * lh, dxt16 == 2); pitch = lw * 2; }
                } else if (widen16) {
                    owned = widen(fmt, p, lw, lh);
                    data = owned; pitch = lw * 4;
                } else pitch = pkr_format_pitch(f, lw);
                if (data) d->be->tex_upload(d, t, face, dst_level, 0, 0, 0, lw, lh, 1, data, pitch, 0);
                if (l < stat_levels) bytes += lw * lh * format_bits(stat_fmt) / 8;
                free(owned);
            }
            p += src_size;
        }
    }
    if (generate) d->be->tex_generate_mips(d, t);
    t->mem_bytes = bytes * (generate || (img->cached && stat_levels == 1 && desc.levels > 1) ? 4u : 3u) / 3u;
    *out_bytes = t->mem_bytes;
    return t;
}

/* Downscale an uncompressed image (`img` RGBA-class 4 or 1 byte texels) by 2^skip. */
static void image_skip_levels(pkr_image *img, uint32_t skip)
{
    if (!skip) return;
    if (img->levels > skip) return;   /* texture_from_image starts at level `skip` */
    if (is_bc(img->d3dfmt) || img->cached || img->faces != 1) return;
    const pkr_format *f = pkr_format_find(img->d3dfmt);
    uint32_t bpp = f ? f->bytes : 4;
    if (bpp != 4 && bpp != 1) return;
    uint8_t *cur = img->data;
    uint32_t w = img->width, h = img->height;
    for (uint32_t i = 0; i < skip && (w > 32 || h > 32); ++i) {
        uint32_t nw, nh;
        uint8_t *next = box_down(cur, w, h, bpp, img->d3dfmt == 60 || img->d3dfmt == 63, &nw, &nh);
        if (!next) break;
        free(cur);
        cur = next; w = nw; h = nh;
    }
    img->data = cur; img->width = w; img->height = h; img->levels = 1;
    img->size = (size_t)w * h * bpp;
}

/* The LOD skip of the original: >> skip, but not below 32 if it was larger. */
static uint32_t lod_skip(pkr_device *d, uint32_t desc, uint32_t w, uint32_t h)
{
    if (MEM32(desc + D_FLAGS) & 8u) return 0;
    uint32_t cat = MEM32(desc + D_LODCAT);
    uint32_t skip = cat < 4 ? MEM32(d->guest + F_LOD_SKIP + 4 * cat) : 0;
    if (skip > 8) skip = 8;
    uint32_t n = 0;
    while (n < skip && ((w >> (n + 1)) >= 32 || (h >> (n + 1)) >= 32)) ++n;
    return n;
}

static void record(uint32_t desc, uint32_t handle, uint32_t src_w, uint32_t src_h, uint32_t w, uint32_t h, uint32_t bytes)
{
    MEM32(desc + D_R41) = src_w;
    MEM32(desc + D_R42) = src_h;
    MEM32(desc + D_W) = w;
    MEM32(desc + D_H) = h;
    MEM32(desc + D_BYTES) = bytes;
    MEM32(desc + D_HANDLE) = handle;
}

/* Temporary census of textures created from files (debug.pk.texlog=1): per 5-s window the number of
 * creations, distinct names, decode ms and file bytes, and the most frequent names. Measures how much
 * spawn loading re-creates in combat; remove once that question is settled. */
#define TEXLOG_SLOTS 512
typedef struct texlog_slot { uint32_t hash, count, bytes; float ms; char name[56]; } texlog_slot;
static texlog_slot texlog_tab[TEXLOG_SLOTS];
static int texlog_on = -1;
static double texlog_start, texlog_ms;
static uint32_t texlog_n, texlog_distinct, texlog_bytes;
static pthread_mutex_t texlog_mu = PTHREAD_MUTEX_INITIALIZER;

static double texlog_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static int texlog_cmp(const void *a, const void *b)
{
    const texlog_slot *x = a, *y = b;
    return x->count != y->count ? (x->count < y->count ? 1 : -1) : (x->ms < y->ms ? 1 : x->ms > y->ms ? -1 : 0);
}

static void texlog_flush(double now)
{
    static texlog_slot top[TEXLOG_SLOTS];
    uint32_t k = 0;
    for (uint32_t i = 0; i < TEXLOG_SLOTS; ++i)
        if (texlog_tab[i].count) top[k++] = texlog_tab[i];
    qsort(top, k, sizeof top[0], texlog_cmp);
    PKR_LOG("[texlog] %.0f ms window: %u created, %u distinct, %.1f ms decode, %.1f MB files",
            now - texlog_start, texlog_n, texlog_distinct, texlog_ms, texlog_bytes / 1048576.0);
    for (uint32_t i = 0; i < k && i < 10; ++i)
        PKR_LOG("[texlog]   x%u %.1f ms %u KB %s", top[i].count, top[i].ms, top[i].bytes / 1024u, top[i].name);
    memset(texlog_tab, 0, sizeof texlog_tab);
    texlog_n = texlog_distinct = texlog_bytes = 0;
    texlog_ms = 0;
    texlog_start = now;
}

static void texlog_note(const char *name, uint32_t size, double t0)
{
    double now = texlog_now();
    pthread_mutex_lock(&texlog_mu);
    if (texlog_start == 0) texlog_start = t0;
    size_t len = strlen(name);
    const char *key = len >= sizeof texlog_tab[0].name ? name + len - (sizeof texlog_tab[0].name - 1) : name;
    uint32_t h = 2166136261u;
    for (const char *c = key; *c; ++c) h = (h ^ (uint8_t)*c) * 16777619u;
    uint32_t i = h % TEXLOG_SLOTS, probes = 0;
    while (texlog_tab[i].count && (texlog_tab[i].hash != h || strcmp(texlog_tab[i].name, key)) &&
           probes++ < TEXLOG_SLOTS)
        i = (i + 1) % TEXLOG_SLOTS;
    if (probes <= TEXLOG_SLOTS) {
        texlog_slot *s = &texlog_tab[i];
        if (!s->count) {
            s->hash = h;
            snprintf(s->name, sizeof s->name, "%s", key);
            ++texlog_distinct;
        }
        ++s->count;
        s->bytes += size;
        s->ms += (float)(now - t0);
    }
    ++texlog_n;
    texlog_bytes += size;
    texlog_ms += now - t0;
    if (now - texlog_start >= 5000) texlog_flush(now);
    pthread_mutex_unlock(&texlog_mu);
}

static int create_from_file_body(pkr_device *d, uint32_t desc, int cube);

/* type 0/1 from a file */
static int create_from_file(pkr_device *d, uint32_t desc, int cube)
{
    if (texlog_on < 0) {
        char v[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.texlog", v);
        texlog_on = v[0] == '1';
        if (texlog_on) PKR_LOG("[texlog] texture creation census on");
    }
    if (!texlog_on) return create_from_file_body(d, desc, cube);
    double t0 = texlog_now();
    int ok = create_from_file_body(d, desc, cube);
    texlog_note(desc_name(desc), MEM32(desc + D_SIZE), t0);
    return ok;
}

static int create_from_file_body(pkr_device *d, uint32_t desc, int cube)
{
    uint32_t data = MEM32(desc + D_DATA), size = MEM32(desc + D_SIZE);
    pkr_image img;
    const uint8_t *file = (const uint8_t *)GPTR(data);
    /* A DXT file whose format the driver lacks: its converted blocks when the launcher's cache has
     * them (a format the driver samples keeps the original blocks). */
    uint32_t four = size >= 128 && rd32(file) == FOURCC('D', 'D', 'S', ' ') && (rd32(file + 80) & 4u) ? rd32(file + 84) : 0;
    int cached = is_bc(four) && pkr_texcache_find(d, file, size, four, &img);
    if (!cached && !pkr_image_load(file, size, &img)) {
        static int damaged_reported;
        const uint8_t *head = size >= 4 ? file : (const uint8_t *)"\0\0\0\0";
        PKR_LOG("ERROR: cannot decode texture %s (%u bytes) head=%02x %02x %02x %02x",
                desc_name(desc), size, head[0], head[1], head[2], head[3]);
        int dds = size >= 4 && rd32(file) == FOURCC('D', 'D', 'S', ' ');
        int type = size >= 18 ? file[2] : 0;
        int base = type >= 9 ? type - 8 : type;
        int tga = size >= 18 && file[1] <= 1 && rd16(file + 12) && rd16(file + 14) &&
                  ((base == 2 && (file[16] == 16 || file[16] == 24 || file[16] == 32)) ||
                   ((base == 1 || base == 3) && file[16] == 8));
        if (!dds && !tga && !damaged_reported) {
            damaged_reported = 1;
            PKR_LOG("game data looks damaged: %s; reinstall or re-import the game files", desc_name(desc));
        }
        return 0;
    }
    if (cube && img.faces != 6) {
        PKR_LOG("ERROR: %s is not a cube map", desc_name(desc));
        pkr_image_free(&img);
        return 0;
    }
    uint32_t skip = lod_skip(d, desc, img.width, img.height);
    image_skip_levels(&img, skip);
    /* The LOD skip takes levels the file itself has; a chain the converter generated is not skipped,
     * as the decode path keeps level 0 of a single-level file. */
    uint32_t first = (img.cached ? img.src_levels : img.levels) > skip ? skip : 0;
    int mips = !(MEM32(desc + D_FLAGS) & 2u);
    uint32_t bytes = 0;
    pkr_texture *t = texture_from_image(d, &img, first, mips, &bytes);
    if (!t) {
        PKR_LOG("ERROR: texture %s format %08X not supported", desc_name(desc), img.d3dfmt);
        pkr_image_free(&img);
        return 0;
    }
    t->guest_desc = desc;
    const char *name = desc_name(desc);
    const char *slash = strrchr(name, '/');
    const char *backslash = strrchr(name, '\\');
    if (!slash || (backslash && backslash > slash)) slash = backslash;
    const char *leaf = slash ? slash + 1 : name;
    t->menu_cursor = !strcasecmp(leaf, "kursor") || !strcasecmp(leaf, "kursor.tga") || !strcasecmp(leaf, "kursor.dds");
    uint32_t handle = pkr_texture_add(d, t);
    categorize(desc);
    if (cube) bytes *= 6;
    add_tex_mb(d, MEM32(desc + D_MEMCAT), (float)bytes * 0.0000009536743f);
    record(desc, handle, img.src_width, img.src_height, t->width, t->height, bytes);
    pkr_image_free(&img);
    return 1;
}

/* type 0 with flag 4: a dudv map from the image's R and G bytes (V8U8). */
static int create_dudv(pkr_device *d, uint32_t desc)
{
    uint32_t data = MEM32(desc + D_DATA), size = MEM32(desc + D_SIZE);
    pkr_image img;
    if (!pkr_image_load((const uint8_t *)GPTR(data), size, &img)) return 0;
    uint32_t w = img.width, h = img.height;
    uint8_t *bgra = NULL;
    if (is_bc(img.d3dfmt)) {
        uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4);
        int bc = img.d3dfmt == FMT_DXT1 ? 1 : (img.d3dfmt == FMT_DXT2 || img.d3dfmt == FMT_DXT3) ? 2 : 3;
        pkr_decode_bc(bc, img.data, w, h, ((w + 3) / 4) * (bc == 1 ? 8u : 16u), rgba);
        bgra = (uint8_t *)malloc((size_t)w * h * 4);
        for (size_t i = 0; i < (size_t)w * h; ++i) { bgra[4 * i] = rgba[4 * i + 2]; bgra[4 * i + 1] = rgba[4 * i + 1]; bgra[4 * i + 2] = rgba[4 * i]; bgra[4 * i + 3] = rgba[4 * i + 3]; }
        free(rgba);
    } else if (img.d3dfmt == 21 || img.d3dfmt == 22) {
        bgra = img.data; img.data = NULL;
    } else { pkr_image_free(&img); return create_from_file(d, desc, 0); }
    /* dst[0] = R, dst[1] = G of the B,G,R,A source (0x19009830) */
    uint8_t *uv = (uint8_t *)malloc((size_t)w * h * 2);
    for (size_t i = 0; i < (size_t)w * h; ++i) { uv[2 * i] = bgra[4 * i + 2]; uv[2 * i + 1] = bgra[4 * i + 1]; }
    free(bgra);
    int mips = !(MEM32(desc + D_FLAGS) & 2u);
    pkr_tex_desc td;
    memset(&td, 0, sizeof td);
    td.kind = PKR_TEX_2D; td.width = w; td.height = h; td.depth_or_layers = 1;
    td.levels = mips ? levels_full(w, h) : 1;
    td.fmt = pkr_format_find(60);
    memcpy(td.swizzle, td.fmt->swizzle, 4);
    pkr_texture *t = pkr_texture_new(d, &td, 60);
    if (!t) { free(uv); pkr_image_free(&img); return 0; }
    uint8_t *cur = uv;
    uint32_t lw = w, lh = h, bytes = 0;
    for (uint32_t l = 0; l < td.levels; ++l) {
        d->be->tex_upload(d, t, 0, l, 0, 0, 0, lw, lh, 1, cur, lw * 2, 0);
        bytes += lw * lh * 2;
        if (l + 1 < td.levels) {
            uint32_t nw, nh;
            uint8_t *next = box_down(cur, lw, lh, 2, 1, &nw, &nh);
            free(cur);
            cur = next; lw = nw; lh = nh;
            if (!cur) break;
        }
    }
    free(cur);
    t->guest_desc = desc;
    t->mem_bytes = bytes;
    uint32_t handle = pkr_texture_add(d, t);
    categorize(desc);
    add_tex_mb(d, MEM32(desc + D_MEMCAT), (float)bytes * 0.0000009536743f);
    record(desc, handle, img.src_width, img.src_height, w, h, bytes);
    pkr_image_free(&img);
    return 1;
}

/* Format of the raw paths: flag 0x1000 the original's D3DFMT 41 (never
 * seen; kept 32-bit), 0x8000 A8R8G8B8, else X8R8G8B8. */
static uint32_t raw_format(uint32_t flags)
{
    if (flags & 0x1000u) { static int logged; if (!logged++) PKR_LOG("raw texture flag 0x1000 (D3DFMT 41) as A8R8G8B8"); return 21; }
    return (flags & 0x8000u) ? 21 : 22;
}

/* type 0 raw (flags 0x1800): regular (managed, box mips unless flag 2) or
 * dynamic (lockable). The source rows are desc[+176] texels apart, as the
 * original copies them. */
static int create_raw(pkr_device *d, uint32_t desc, int dynamic)
{
    uint32_t w = MEM32(desc + D_W), h = MEM32(desc + D_H), flags = MEM32(desc + D_FLAGS);
    if ((int32_t)w <= 0 || (int32_t)h <= 0) {
        PKR_LOG("ERROR: invalid W,H for Create%sTexture (raw) (%d,%d)", dynamic ? "Dynamic" : "Regular", (int)w, (int)h);
        return 0;
    }
    uint32_t fmt = raw_format(flags);
    int mips = !dynamic && !(flags & 2u);
    pkr_tex_desc td;
    memset(&td, 0, sizeof td);
    td.kind = PKR_TEX_2D; td.width = w; td.height = h; td.depth_or_layers = 1;
    td.levels = mips ? levels_full(w, h) : 1;
    td.fmt = pkr_format_find(fmt);
    memcpy(td.swizzle, td.fmt->swizzle, 4);
    td.dynamic = dynamic;
    td.autogen_mips = mips;
    pkr_texture *t = pkr_texture_new(d, &td, fmt);
    if (!t) { PKR_LOG("Error creating %s texture %s", dynamic ? "dynamic" : "regular", desc_name(desc)); return 0; }
    uint32_t src = MEM32(desc + D_DATA), stride = MEM32(desc + D_H);
    t->lock_pitch = w * 4;
    t->lock_mem = void_galloc(w * h * 4);
    if (t->lock_mem && src) {
        for (uint32_t y = 0; y < h; ++y)
            memcpy(GPTR(t->lock_mem + y * w * 4), GPTR(src + 4u * y * stride), w * 4);
    }
    if (t->lock_mem) d->be->tex_upload(d, t, 0, 0, 0, 0, 0, w, h, 1, GPTR(t->lock_mem), w * 4, 0);
    if (mips) d->be->tex_generate_mips(d, t);
    if (!dynamic) { void_gfree(t->lock_mem); t->lock_mem = 0; }
    t->guest_desc = desc;
    t->mem_bytes = w * h * 4;
    uint32_t handle = pkr_texture_add(d, t);
    MEM32(desc + D_HANDLE) = handle;
    if (dynamic) PKR_LOG("DynamicTex: [%u] %s (%u) (%u,%u)", handle, desc_name(desc), MEM32(desc + D_SIZE), w, h);
    return 1;
}

/* type 2: a volume texture, optionally filled from 2D frame textures. */
extern int pkr_backend_copy_slice(pkr_device *d, pkr_texture *src, pkr_texture *dst, uint32_t z);
static int create_volume(pkr_device *d, uint32_t desc)
{
    uint32_t w = MEM32(desc + D_W), h = MEM32(desc + D_H), depth = MEM32(desc + D_D), flags = MEM32(desc + D_FLAGS);
    PKR_LOG("VOLUME: %u %u %u", w, h, depth);
    uint32_t fmt = raw_format(flags);
    pkr_texture *frame0 = NULL;
    if (flags & 0x20000u) {
        frame0 = pkr_texture_get(d, (int32_t)MEM32(desc + D_FRAME0));
        if (frame0) fmt = frame0->d3dfmt;
        if (frame0 && frame0->fmt && frame0->fmt->gpu >= PKR_GPU_ETC2_RGB && frame0->fmt->gpu <= PKR_GPU_ASTC_4x4) {
            /* No 3D ETC2/ASTC images: such a volume needs its frames decoded (not met in the game's levels so far). */
            PKR_LOG("ERROR: 3DTex %s: frames from the converted texture cache cannot fill a volume", desc_name(desc));
            return 0;
        }
    }
    const pkr_format *f = fmt == 32 ? &rgba8_plain : pkr_format_find(fmt);
    if (!f || !w || !h || !depth) return 0;
    pkr_tex_desc td;
    memset(&td, 0, sizeof td);
    td.kind = PKR_TEX_3D; td.width = w; td.height = h; td.depth_or_layers = depth; td.levels = 1;
    td.fmt = f;
    memcpy(td.swizzle, f->swizzle, 4);
    pkr_texture *t = pkr_texture_new(d, &td, fmt);
    if (!t) return 0;
    t->guest_desc = desc;
    uint32_t handle = pkr_texture_add(d, t);
    MEM32(desc + D_HANDLE) = handle;
    PKR_LOG("3DTex: [%u] %s (%u) (%u,%u,%u)", handle, desc_name(desc), MEM32(desc + D_SIZE), w, h, depth);
    if (MEM8(desc + D_VOLBITS) & 2u) {
        uint32_t frames = MEM32(desc + D_FRAMES);
        for (uint32_t z = 0; z < frames && z < depth; ++z) {
            pkr_texture *src = pkr_texture_get(d, (int32_t)MEM32(desc + D_FRAME0 + 4 * z));
            if (src && !pkr_backend_copy_slice(d, src, t, z)) PKR_LOG("3DTex slice %u copy failed", z);
        }
    }
    return 1;
}

/* type 20 / 19: render targets; type 21: depth surface */
static const uint32_t rt_formats[26] = {
    21, 21, 28, 36, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 113, 111, 112, 116, 114, 115,
};

static int create_target(pkr_device *d, uint32_t desc, int type)
{
    uint32_t w = MEM32(desc + D_W), h = type == 19 ? w : MEM32(desc + D_H);
    if ((int32_t)w <= 0 || (int32_t)h <= 0) {
        PKR_LOG("ERROR: invalid W,H for %s (%d,%d)", type == 21 ? "depth surface" : "render target", (int)w, (int)h);
        return 0;
    }
    uint32_t code = MEM8(desc + D_RTFMT);
    uint32_t fmt = type == 21 ? 75 : type == 19 ? 22 : (code < 26 ? rt_formats[code] : 21);
    if (fmt == 36 || fmt == 115) fmt = 113;   /* RGBA16 unorm / RG32F: kept as RGBA16F */
    const pkr_format *f = pkr_format_find(fmt);
    pkr_tex_desc td;
    memset(&td, 0, sizeof td);
    td.kind = type == 19 ? PKR_TEX_CUBE : PKR_TEX_2D;
    td.width = w; td.height = h; td.depth_or_layers = 1; td.levels = 1;
    td.fmt = f;
    /* A render target holds R,G,B,A as the GPU writes it. */
    if (type == 21) memcpy(td.swizzle, f->swizzle, 4);
    else if (fmt == 22) { identity_swizzle(td.swizzle); td.swizzle[3] = PKR_SW_ONE; }
    else if (fmt == 28) { td.swizzle[0] = td.swizzle[1] = td.swizzle[2] = PKR_SW_ZERO; td.swizzle[3] = PKR_SW_R; }
    else memcpy(td.swizzle, f->gpu == PKR_GPU_RGBA8 ? rgba8_plain.swizzle : f->swizzle, 4);
    td.render_target = type != 21;
    td.depth = type == 21;
    pkr_texture *t = pkr_texture_new(d, &td, fmt);
    if (!t) {
        PKR_LOG("ERROR: could not create %s target %ux%u", type == 21 ? "depth" : "render", w, h);
        return 0;
    }
    t->guest_desc = desc;
    uint32_t bytes = w * h * format_bits(fmt) / 8 * (type == 19 ? 6u : 1u);
    t->mem_bytes = bytes;
    uint32_t handle = pkr_texture_add(d, t);
    if (type == 19) {
        MEM32(desc + D_R41) = w; MEM32(desc + D_W) = w;
        MEM32(desc + D_R42) = 0; MEM32(desc + D_H) = 0;
        MEM32(desc + D_BYTES) = bytes;
        MEM32(desc + D_HANDLE) = handle;
    } else record(desc, handle, w, h, w, h, bytes);
    return 1;
}

/* type 22: the normalization cube map of 0x19008BE0 (X8R8G8B8, one level). */
static int create_normalization_cube(pkr_device *d, uint32_t desc)
{
    uint32_t size = MEM32(desc + D_W);
    if (!size || size > 2048) return 0;
    pkr_tex_desc td;
    memset(&td, 0, sizeof td);
    td.kind = PKR_TEX_CUBE; td.width = td.height = size; td.depth_or_layers = 1; td.levels = 1;
    td.fmt = pkr_format_find(22);
    memcpy(td.swizzle, td.fmt->swizzle, 4);
    pkr_texture *t = pkr_texture_new(d, &td, 22);
    if (!t) return 0;
    uint8_t *px = (uint8_t *)malloc((size_t)size * size * 4);
    for (uint32_t face = 0; face < 6; ++face) {
        for (uint32_t y = 0; y < size; ++y) {
            float tv = size > 1 ? 2.0f * (float)y / (float)(size - 1) - 1.0f : 0.0f;
            for (uint32_t x = 0; x < size; ++x) {
                float s = size > 1 ? 2.0f * (float)x / (float)(size - 1) - 1.0f : 0.0f, v[3];
                switch (face) {
                case 0: v[0] = 1; v[1] = -tv; v[2] = -s; break;
                case 1: v[0] = -1; v[1] = -tv; v[2] = s; break;
                case 2: v[0] = s; v[1] = 1; v[2] = tv; break;
                case 3: v[0] = s; v[1] = -1; v[2] = -tv; break;
                case 4: v[0] = s; v[1] = -tv; v[2] = 1; break;
                default: v[0] = -s; v[1] = -tv; v[2] = -1; break;
                }
                float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                for (int i = 0; i < 3; ++i) v[i] = len > 0 ? v[i] / len : 0;
                uint8_t *p = px + ((size_t)y * size + x) * 4;
                p[0] = (uint8_t)(int)((v[2] + 1.0f) * 127.0f);   /* B */
                p[1] = (uint8_t)(int)((v[1] + 1.0f) * 127.0f);   /* G */
                p[2] = (uint8_t)(int)((v[0] + 1.0f) * 127.0f);   /* R */
                p[3] = 0;
            }
        }
        d->be->tex_upload(d, t, face, 0, 0, 0, 0, size, size, 1, px, size * 4, 0);
    }
    free(px);
    t->guest_desc = desc;
    uint32_t handle = pkr_texture_add(d, t);
    MEM32(desc + D_HANDLE) = handle;
    MEM32(desc + D_H) = size;
    return 1;
}

/* slot 18 */
int pkr_texture_create_from_desc(pkr_device *d, uint32_t desc)
{
    uint32_t flags = MEM32(desc + D_FLAGS);
    MEM32(desc + D_HANDLE) = 0xFFFFFFFFu;
    MEM32(desc + D_R41) = 0xFFFFFFFFu;
    MEM32(desc + D_R42) = 0xFFFFFFFFu;
    MEM32(desc + D_BYTES) = 0xFFFFFFFFu;
    uint8_t type = MEM8(desc + D_TYPE);
    int has_data = MEM32(desc + D_DATA) && (int32_t)MEM32(desc + D_SIZE) > 0;
    if (!(type >= 19 && type <= 22) && !has_data) return type;
    uint64_t start = pkr_now_ns();
    int ok = 0;
    switch (type) {
    case 0:
        if (flags & 0x1800u) ok = create_raw(d, desc, (flags & 0x10000u) != 0);
        else if (flags & 4u) ok = create_dudv(d, desc);
        else ok = create_from_file(d, desc, 0);
        break;
    case 1: if (!(flags & 0x1800u)) ok = create_from_file(d, desc, 1); break;
    case 2: if ((flags & 0x1800u) || (flags & 0x20000u)) ok = create_volume(d, desc); break;
    case 19: case 20: case 21: ok = create_target(d, desc, type); break;
    case 22: if (MEM32(desc + D_W)) ok = create_normalization_cube(d, desc); break;
    default: break;
    }
    void_perf_add(VOID_PERF_TEXTURE, pkr_now_ns() - start, 0);
    (void)ok;
    return type;
}

/* slot 26: LockRect of level 0. Dynamic and raw textures keep a guest copy;
 * other textures get a zeroed one (logged: the game is not known to read them). */
uint32_t pkr_texture_lock(pkr_device *d, uint32_t desc, uint32_t pitch_out)
{
    pkr_texture *t = desc ? pkr_texture_get(d, (int32_t)MEM32(desc + D_HANDLE)) : NULL;
    if (!t) return 0;
    if (!t->lock_mem) {
        uint32_t pitch = t->dxt16 ? t->width * 4 : t->fmt ? pkr_format_pitch(t->fmt, t->width) : t->width * 4;
        t->lock_pitch = pitch;
        t->lock_mem = void_galloc(pitch * (t->fmt ? pkr_format_rows(t->fmt, t->height) : t->height));
        if (!t->lock_mem) return 0;
        memset(GPTR(t->lock_mem), 0, pitch * (t->fmt ? pkr_format_rows(t->fmt, t->height) : t->height));
        if (t->dxt16) PKR_LOG("lock of a 16-bit decoded DXT1 texture %s: a 32-bit copy, packed at unlock", desc_name(desc));
        /* The engine edits loaded textures in place (font atlases): start from what the GPU holds. */
        int read = !t->dxt16 && d->be->tex_read && t->kind == PKR_TEX_2D && d->be->tex_read(d, t, GPTR(t->lock_mem), pitch);
        static int logged;
        if (logged++ < 8) PKR_LOG("lock of texture %s (%ux%u fmt %u): %s", desc_name(desc), t->width, t->height, t->d3dfmt,
            read ? "contents read back" : "zeroed copy");
    }
    if (pitch_out) MEM32(pitch_out) = t->lock_pitch;
    MEM8(desc + D_LOCKED) = 1;
    return t->lock_mem;
}

/* slot 27 */
void pkr_texture_unlock(pkr_device *d, uint32_t desc)
{
    pkr_texture *t = desc ? pkr_texture_get(d, (int32_t)MEM32(desc + D_HANDLE)) : NULL;
    if (!t || !t->lock_mem) return;
    if (t->fmt && t->fmt->gpu >= PKR_GPU_ETC2_RGB && t->fmt->gpu <= PKR_GPU_ASTC_4x4) {
        /* The lock handed out zeroes, not these blocks: keep the texture. */
        static int logged;
        if (!logged++) PKR_LOG("unlock of converted texture %s ignored", desc_name(desc));
        MEM8(desc + D_LOCKED) = 0;
        return;
    }
    if (t->dxt16) {
        size_t texels = (size_t)t->width * t->height;
        uint8_t *packed = (uint8_t *)malloc(texels * 4);
        if (packed) {
            memcpy(packed, GPTR(t->lock_mem), texels * 4);
            pack16(packed, texels, t->dxt16 == 2);
            d->be->tex_upload(d, t, 0, 0, 0, 0, 0, t->width, t->height, 1, packed, t->width * 2, 0);
            free(packed);
        }
    } else d->be->tex_upload(d, t, 0, 0, 0, 0, 0, t->width, t->height, 1, GPTR(t->lock_mem), t->lock_pitch, 0);
    if (t->levels > 1 && t->fmt->block == 1) d->be->tex_generate_mips(d, t);
    MEM8(desc + D_LOCKED) = 0;
}

static void texture_slot_free(pkr_device *d, uint32_t handle)
{
    pkr_texture *t = d->textures[handle];
    if (!t) return;
    uint32_t desc = t->guest_desc;
    if (desc && MEM8(desc + D_TYPE) == 0 && t->mem_bytes)
        add_tex_mb(d, MEM32(desc + D_MEMCAT), -(float)t->mem_bytes * 0.0000009536743f);
    pkr_texture_free(d, t);
    d->textures[handle] = NULL;
}

/* slot 48 type 1 */
void pkr_texture_release_handles(pkr_device *d, uint32_t handles, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        int32_t h = (int32_t)MEM32(handles + 4u * i);
        if (h < 0 || (uint32_t)h >= d->texture_count) break;
        texture_slot_free(d, (uint32_t)h);
    }
}

/* slot 8: the vector is reset to its empty first pair */
void pkr_texture_release_all(pkr_device *d)
{
    for (uint32_t i = 1; i < d->texture_count; ++i) texture_slot_free(d, i);
    d->texture_count = 1;
}
