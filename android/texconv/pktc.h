/* The converted-texture cache shared by the launcher's converter (android/texconv/pktexconv.cpp,
 * libpktex.so) and both native renderers (android/render/pkr_texcache.c).
 *
 * Painkiller keeps its textures as DDS files (DXT1, DXT3, DXT5; a few uncompressed) inside the
 * Data archives (*.pak). The engine hands the whole file to the renderer (slot 18), which uploads
 * the DXT blocks where the driver samples them and otherwise decoded every level to RGBA8 on the
 * CPU. The converter re-encodes every DXT file once, on the device, into ETC2 or ASTC 4x4 with
 * its whole mip chain and all cube faces, and files it under a hash of the original DDS file.
 * When the engine hands over a file whose hash is in the cache and the selected driver lacks DXT,
 * the renderer uploads the converted blocks: no decode, and a quarter (opaque ETC2: an eighth) of
 * RGBA8's memory. A file that is not in the cache (a mod, a loose replacement) takes the old path.
 *
 * <cache root>/pk-textures.pktc, little-endian:
 *   pktc_header (128 bytes)
 *   data: each entry's blocks, 16-byte aligned: face-major, each face's levels largest first
 *   index: entry_count pktc_entry records sorted by key, at index_offset
 * Every encoding has 4x4 blocks: a level is ceil(w/4) * ceil(h/4) blocks of 8 bytes (ETC2 RGB)
 * or 16 bytes (ETC2 RGBA with EAC alpha, ASTC 4x4). Alpha is kept: an image with any texel below
 * 255 gets ETC2 RGBA or ASTC with alpha; ETC2 RGB is used only for fully opaque images. */
#ifndef PKTC_H
#define PKTC_H

#include <stdint.h>
#include <string.h>

#define PKTC_MAGIC 0x43544B50u          /* "PKTC" */
#define PKTC_VERSION 1u
#define PKTC_FILE "pk-textures.pktc"

enum { PKTC_FORMAT_ETC2 = 1, PKTC_FORMAT_ASTC = 2 };           /* the whole cache (the launcher's choice) */
enum { PKTC_SRC_DXT1 = 1, PKTC_SRC_DXT3 = 3, PKTC_SRC_DXT5 = 5 };
enum { PKTC_ENC_ETC2_RGB = 1, PKTC_ENC_ETC2_RGBA = 2, PKTC_ENC_ASTC_4x4 = 3 };
enum { PKTC_ENTRY_OPAQUE = 1, PKTC_ENTRY_MIPS_GENERATED = 2 };

typedef struct {
    uint32_t magic, version, format, flags;      /* flags bit 0: complete */
    uint64_t entry_count, index_offset;
    uint64_t data_offset, file_size;
    uint64_t textures;                            /* DXT files found (before deduplication) */
    uint64_t source_bytes;                        /* their DDS bytes */
    uint64_t converted_bytes;                     /* the data area */
    uint64_t signature;                           /* of the archives (names and sizes) */
    uint64_t source_formats;                      /* bit PKTC_SRC_* per DXT format the cache covers: a full
                                                     conversion every format met in the archives, a selective
                                                     one (the launcher's TextureBackend.selective) only those
                                                     the selected renderer lacked; a later selective run of
                                                     the same target format adds its formats in place (the new
                                                     blocks and index after the old end, the header last) */
    uint8_t reserved[128 - 88];
} pktc_header;

typedef struct {
    uint64_t key;                                 /* pktc_key of the DDS file */
    uint64_t offset;                              /* from the start of the file */
    uint32_t source_bytes, bytes;                 /* the DDS file; the entry's blocks */
    uint16_t width, height;
    uint8_t levels, faces;                        /* stored here: a full chain down to 1x1 */
    uint8_t source, encoding;
    uint8_t source_levels, flags;                 /* levels of the DDS file; PKTC_ENTRY_* */
    uint16_t reserved;
    uint32_t reserved2;
} pktc_entry;

#if defined(__cplusplus)
static_assert(sizeof(pktc_header) == 128, "pktc_header");
static_assert(sizeof(pktc_entry) == 40, "pktc_entry");
#else
_Static_assert(sizeof(pktc_header) == 128, "pktc_header");
_Static_assert(sizeof(pktc_entry) == 40, "pktc_entry");
#endif

/* ---------------------------------------------------------------- XXH64
 * The xxHash 64-bit algorithm (Yann Collet), written from its published specification
 * (the same code as The Sims 2 port's s2tc.h). */
#define PKTC_P1 0x9E3779B185EBCA87ull
#define PKTC_P2 0xC2B2AE3D27D4EB4Full
#define PKTC_P3 0x165667B19E3779F9ull
#define PKTC_P4 0x85EBCA77C2B2AE63ull
#define PKTC_P5 0x27D4EB2F165667C5ull

static inline uint64_t pktc_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t pktc_read64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint32_t pktc_read32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t pktc_round(uint64_t acc, uint64_t input)
{
    acc += input * PKTC_P2;
    acc = pktc_rotl(acc, 31);
    return acc * PKTC_P1;
}
static inline uint64_t pktc_merge(uint64_t acc, uint64_t val)
{
    acc ^= pktc_round(0, val);
    return acc * PKTC_P1 + PKTC_P4;
}

static inline uint64_t pktc_xxh64(const void *input, size_t len, uint64_t seed)
{
    const uint8_t *p = (const uint8_t *)input, *end = p + len;
    uint64_t h;
    if (len >= 32) {
        const uint8_t *limit = end - 32;
        uint64_t v1 = seed + PKTC_P1 + PKTC_P2, v2 = seed + PKTC_P2, v3 = seed, v4 = seed - PKTC_P1;
        do {
            v1 = pktc_round(v1, pktc_read64(p)); p += 8;
            v2 = pktc_round(v2, pktc_read64(p)); p += 8;
            v3 = pktc_round(v3, pktc_read64(p)); p += 8;
            v4 = pktc_round(v4, pktc_read64(p)); p += 8;
        } while (p <= limit);
        h = pktc_rotl(v1, 1) + pktc_rotl(v2, 7) + pktc_rotl(v3, 12) + pktc_rotl(v4, 18);
        h = pktc_merge(h, v1);
        h = pktc_merge(h, v2);
        h = pktc_merge(h, v3);
        h = pktc_merge(h, v4);
    } else {
        h = seed + PKTC_P5;
    }
    h += (uint64_t)len;
    while (p + 8 <= end) {
        h ^= pktc_round(0, pktc_read64(p));
        h = pktc_rotl(h, 27) * PKTC_P1 + PKTC_P4;
        p += 8;
    }
    if (p + 4 <= end) {
        h ^= (uint64_t)pktc_read32(p) * PKTC_P1;
        h = pktc_rotl(h, 23) * PKTC_P2 + PKTC_P3;
        p += 4;
    }
    while (p < end) {
        h ^= (*p) * PKTC_P5;
        h = pktc_rotl(h, 11) * PKTC_P1;
        ++p;
    }
    h ^= h >> 33;
    h *= PKTC_P2;
    h ^= h >> 29;
    h *= PKTC_P3;
    h ^= h >> 32;
    return h;
}

/* A file's key: all its bytes (header and blocks). */
static inline uint64_t pktc_key(const void *dds, size_t bytes)
{
    return pktc_xxh64(dds, bytes, 0x504B544300000001ull);
}

static inline uint32_t pktc_level_bytes(int encoding, uint32_t w, uint32_t h)
{
    return ((w + 3) / 4) * ((h + 3) / 4) * (encoding == PKTC_ENC_ETC2_RGB ? 8u : 16u);
}

static inline uint32_t pktc_full_levels(uint32_t w, uint32_t h)
{
    uint32_t n = 1;
    while (w > 1 || h > 1) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; ++n; }
    return n;
}

/* Bytes of an entry's blocks: `faces` faces of `levels` levels each. */
static inline uint64_t pktc_blob_bytes(int encoding, uint32_t w, uint32_t h, uint32_t levels, uint32_t faces)
{
    uint64_t total = 0;
    for (uint32_t l = 0; l < levels; ++l) {
        uint32_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        total += pktc_level_bytes(encoding, lw, lh);
    }
    return total * faces;
}

#endif
