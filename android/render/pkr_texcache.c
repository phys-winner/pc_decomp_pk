/* The converted-texture cache of the launcher's converter (android/texconv/pktc.h), read by both
 * native backends: a DDS file the engine hands over is looked up by the hash of its bytes, and
 * its ETC2 or ASTC 4x4 blocks (every level, every cube face) are uploaded as they are.
 *
 * Used for a file only when the selected driver does not sample that file's DXT format (each of
 * BC1/BC2/BC3 is measured on its own, pkr_device.bc_formats) and samples the cache's encoding
 * (cache_etc2 / cache_astc, measured by the backend at start). A driver with DXT (Turnip, PanVK,
 * Adreno 7xx, desktop-class GLES) gets the original blocks. A file missing from the cache (a mod, a
 * loose replacement, the Fix Compilation layer, a stale cache) takes the decode path.
 *
 * debug.pk.texcache=off ignores the cache; =check logs every miss. */
#include "pkr_internal.h"
#include "../texconv/pktc.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

static struct {
    int tried, usable, check;
    const uint8_t *map;
    size_t size;
    pktc_header header;
    const pktc_entry *index;
    uint64_t hits, misses, hit_bytes;
    int logged_unsupported;
} C;

static void cache_open(void)
{
    C.tried = 1;
    char prop[PROP_VALUE_MAX] = "";
    __system_property_get("debug.pk.texcache", prop);
    if (!strcmp(prop, "off")) { PKR_LOG("texture cache: off (debug.pk.texcache)"); return; }
    C.check = !strcmp(prop, "check");
    const char *roots[2] = { getenv("PORT_TEXTURE_CACHE_ROOT"), getenv("PORT_PART_GAME") };
    char path[1200];
    int fd = -1;
    for (int i = 0; i < 2 && fd < 0; ++i) {
        if (!roots[i] || !roots[i][0]) continue;
        snprintf(path, sizeof path, "%s/%s", roots[i], PKTC_FILE);
        fd = open(path, O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0) { PKR_LOG("texture cache: none (DXT is decoded where the driver lacks it)"); return; }
    struct stat st;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(pktc_header)) { close(fd); PKR_LOG("texture cache %s: too short", path); return; }
    void *map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED) { PKR_LOG("texture cache %s: mmap failed: %s", path, strerror(errno)); return; }
    pktc_header h;
    memcpy(&h, map, sizeof h);
    uint64_t size = (uint64_t)st.st_size;
    /* The file may be longer than the header says: a selective conversion that extended the cache in place
       and was killed before it wrote the header leaves the old cache intact, with its tail after it. */
    int ok = h.magic == PKTC_MAGIC && h.version == PKTC_VERSION && (h.flags & 1u) && h.file_size <= size &&
        (h.format == PKTC_FORMAT_ETC2 || h.format == PKTC_FORMAT_ASTC) && h.index_offset >= sizeof h &&
        h.index_offset % 8 == 0 && h.index_offset <= h.file_size &&
        h.entry_count <= (h.file_size - h.index_offset) / sizeof(pktc_entry);
    if (!ok) {
        munmap(map, (size_t)st.st_size);
        PKR_LOG("texture cache %s: not a complete version %u cache (ignored)", path, PKTC_VERSION);
        return;
    }
    C.map = (const uint8_t *)map;
    C.size = (size_t)h.file_size;
    C.header = h;
    C.index = (const pktc_entry *)(C.map + h.index_offset);
    C.usable = 1;
    PKR_LOG("texture cache %s: %s, %llu textures, %.1f MB, formats%s%s%s", path, h.format == PKTC_FORMAT_ASTC ? "ASTC 4x4" : "ETC2",
        (unsigned long long)h.entry_count, (double)h.file_size / 1048576.0, (h.source_formats & (1u << PKTC_SRC_DXT1)) ? " DXT1" : "",
        (h.source_formats & (1u << PKTC_SRC_DXT3)) ? " DXT3" : "", (h.source_formats & (1u << PKTC_SRC_DXT5)) ? " DXT5" : "");
}

static const pktc_entry *find(uint64_t key)
{
    uint64_t lo = 0, hi = C.header.entry_count;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (C.index[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < C.header.entry_count && C.index[lo].key == key ? &C.index[lo] : NULL;
}

/* The cache's encodings as the renderer's formats (pkr_texture.c lists them). */
static uint32_t encoding_format(int encoding)
{
    return encoding == PKTC_ENC_ETC2_RGB ? PKR_FMT_ETC2_RGB : encoding == PKTC_ENC_ETC2_RGBA ? PKR_FMT_ETC2_RGBA :
        encoding == PKTC_ENC_ASTC_4x4 ? PKR_FMT_ASTC_4x4 : 0;
}

/* The cache serves a DXT file only when the selected driver lacks that file's own format (each BC
 * format is checked on its own: a driver with DXT1 but without DXT3/5 keeps the DXT1 originals). */
int pkr_texcache_active(const pkr_device *d, uint32_t source_fourcc)
{
    if (!C.tried) cache_open();
    if (!C.usable || !pkr_bc_bit(source_fourcc) || pkr_bc_sampled(d, source_fourcc)) return 0;
    int supported = C.header.format == PKTC_FORMAT_ASTC ? d->cache_astc : d->cache_etc2;
    if (!supported && !C.logged_unsupported) {
        C.logged_unsupported = 1;
        PKR_LOG("texture cache: this driver does not sample %s; DXT is decoded", C.header.format == PKTC_FORMAT_ASTC ? "ASTC" : "ETC2");
    }
    return supported;
}

static void log_stats(const char *when)
{
    PKR_LOG("texture cache %s: %llu textures from the cache (%.1f MB), %llu not in it", when, (unsigned long long)C.hits,
        (double)C.hit_bytes / 1048576.0, (unsigned long long)C.misses);
}

/* The converted image of a DDS file; `out` borrows the mapping (pkr_image_free leaves it). */
int pkr_texcache_find(pkr_device *d, const uint8_t *file, size_t size, uint32_t source_fourcc, pkr_image *out)
{
    if (!pkr_texcache_active(d, source_fourcc)) return 0;
    const pktc_entry *e = find(pktc_key(file, size));
    uint32_t fmt = e ? encoding_format(e->encoding) : 0;
    if (!e || !fmt || e->source_bytes != size || !e->width || !e->height || !e->levels || (e->faces != 1 && e->faces != 6) ||
        e->offset > C.size || e->bytes > C.size - e->offset ||
        pktc_blob_bytes(e->encoding, e->width, e->height, e->levels, e->faces) != e->bytes) {
        ++C.misses;
        if (C.check || e) PKR_LOG("texture cache: %s for a %zu-byte file", e ? "damaged entry" : "miss", size);
        return 0;
    }
    memset(out, 0, sizeof *out);
    out->kind = e->faces == 6 ? PKR_TEX_CUBE : PKR_TEX_2D;
    out->width = e->width; out->height = e->height;
    out->levels = e->levels; out->faces = e->faces;
    out->d3dfmt = fmt;
    out->data = (uint8_t *)(uintptr_t)(C.map + e->offset);
    out->size = e->bytes;
    out->src_width = e->width; out->src_height = e->height;
    out->borrowed = 1;
    out->cached = 1;
    out->src_fmt = source_fourcc;
    out->src_levels = e->source_levels;
    ++C.hits;
    C.hit_bytes += e->bytes;
    if (C.hits == 1) PKR_LOG("texture cache: first texture from the cache (%s %ux%u, %u levels, %u faces)",
        e->encoding == PKTC_ENC_ASTC_4x4 ? "ASTC 4x4" : e->encoding == PKTC_ENC_ETC2_RGBA ? "ETC2 RGBA" : "ETC2 RGB",
        e->width, e->height, e->levels, e->faces);
    else if (C.hits % 1000 == 0) log_stats("so far");
    return 1;
}

void pkr_texcache_stats(uint64_t *hits, uint64_t *misses, uint64_t *bytes)
{
    *hits = C.hits; *misses = C.misses; *bytes = C.hit_bytes;
}

void pkr_texcache_report(void)
{
    if (C.usable && (C.hits || C.misses)) log_stats("at device release");
}
