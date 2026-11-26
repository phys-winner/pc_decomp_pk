/* Painkiller texture converter: every DXT1/DXT3/DXT5 DDS file of the Data archives (*.pak) re-encoded into
 * ETC2 or ASTC 4x4 (pktc.h). The archives are read with the engine's own pack layout
 * (Engine.dll GPack::OpenPack / GetFile, tools/pkpak.py): byte 0 compressed flag, u32 directory
 * offset; at the directory u32 count, then per entry u32 name length, the name
 * (byte k XOR (index + len % 5 + 2 * (k + len))), u32 offset, u32 size, u32 stored size;
 * compressed entries are zlib streams. The originals are only read. */
#include "pktexconv.h"
#include "pktc.h"
#include "../launcher/native/zipmount.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <zlib.h>

#include "../../build/dependencies/astcenc/astcenc.h"
#include "../../build/dependencies/etcpak/ProcessRGB.hpp"

namespace {

std::mutex progress_lock;
pktex_progress progress_state;
std::atomic<bool> cancelled{false};
std::atomic<int64_t> done_textures{0}, done_bytes{0};

void set_message(const char *format, ...)
{
    std::lock_guard<std::mutex> lock(progress_lock);
    va_list args;
    va_start(args, format);
    vsnprintf(progress_state.message, sizeof progress_state.message, format, args);
    va_end(args);
}

void set_totals(int64_t total, int64_t bytes_total)
{
    std::lock_guard<std::mutex> lock(progress_lock);
    progress_state.total = total;
    progress_state.bytes_total = bytes_total;
    progress_state.message[0] = 0;
    done_textures = 0;
    done_bytes = 0;
}

uint32_t le16(const uint8_t *p) { return static_cast<uint32_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t *p) { return pktc_read32(p); }

constexpr uint32_t fourcc(char a, char b, char c, char d)
{
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) | (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}
constexpr uint32_t DXT1 = fourcc('D', 'X', 'T', '1'), DXT2 = fourcc('D', 'X', 'T', '2'), DXT3 = fourcc('D', 'X', 'T', '3'),
                   DXT4 = fourcc('D', 'X', 'T', '4'), DXT5 = fourcc('D', 'X', 'T', '5');

/* ------------------------------------------------------------- archives */
struct Entry {
    uint32_t archive;
    uint32_t offset, size, stored;
    bool compressed;
};

struct Archive {
    std::string path, name;
    uint64_t size = 0, base = 0;
    int fd = -1;
};

struct Source {
    zm_mount *mount = nullptr;
    std::vector<Archive> archives;
    std::vector<Entry> dds;              /* every .dds entry */
    int64_t unreadable = 0;
    ~Source() { for (Archive &a : archives) if (a.fd >= 0) close(a.fd); zm_close(mount); }
};

bool ends_with_nocase(const std::string &text, const char *suffix)
{
    size_t n = strlen(suffix);
    return text.size() >= n && !strcasecmp(text.c_str() + text.size() - n, suffix);
}

bool read_at(int fd, uint64_t offset, void *out, size_t size)
{
    uint8_t *p = static_cast<uint8_t *>(out);
    while (size) {
        ssize_t n = pread(fd, p, size, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n; offset += static_cast<uint64_t>(n); size -= static_cast<size_t>(n);
    }
    return true;
}

/* The pack's directory: appends its .dds entries. False when the file is no Painkiller pack. */
bool read_directory(Source &source, uint32_t index)
{
    Archive &a = source.archives[index];
    uint8_t head[5];
    if (a.size < 9 || !read_at(a.fd, a.base, head, 5)) return false;
    uint64_t directory = le32(head + 1);
    if (directory + 4 > a.size || a.size - directory > (64u << 20)) return false;
    std::vector<uint8_t> table(static_cast<size_t>(a.size - directory));
    if (!read_at(a.fd, a.base + directory, table.data(), table.size())) return false;
    uint32_t count = le32(table.data());
    size_t p = 4;
    bool compressed = head[0] != 0;
    std::vector<Entry> found;
    std::string name;
    for (uint32_t i = 0; i < count; ++i) {
        if (p + 4 > table.size()) return false;
        uint32_t n = le32(table.data() + p);
        p += 4;
        if (n > 1024 || p + n + 12 > table.size()) return false;
        name.resize(n);
        for (uint32_t k = 0; k < n; ++k) name[k] = static_cast<char>(table[p + k] ^ ((i + n % 5 + 2 * (k + n)) & 255));
        p += n;
        Entry e;
        e.archive = index;
        e.offset = le32(table.data() + p);
        e.size = le32(table.data() + p + 4);
        e.stored = le32(table.data() + p + 8);
        e.compressed = compressed;
        p += 12;
        uint64_t end = static_cast<uint64_t>(e.offset) + (compressed ? e.stored : e.size);
        if (e.size && end > a.size) return false;
        if (e.size >= 128 && ends_with_nocase(name, ".dds")) found.push_back(e);
    }
    source.dds.insert(source.dds.end(), found.begin(), found.end());
    return true;
}

/* <game>/Data, whatever its case. */
bool data_dir(const char *game, std::string &out)
{
    DIR *d = opendir(game);
    if (!d) return false;
    bool found = false;
    while (dirent *e = readdir(d))
        if (!strcasecmp(e->d_name, "Data")) { out = std::string(game) + "/" + e->d_name; found = true; break; }
    closedir(d);
    return found;
}

int archive_name(const zm_entry *entry, void *opaque)
{
    std::string path(entry->path, entry->length);
    size_t slash = path.find('/');
    if (slash == std::string::npos || path.find('/', slash + 1) != std::string::npos) return 0;
    std::string name = path.substr(slash + 1);
    if (ends_with_nocase(name, ".pak") || ends_with_nocase(name, ".pkm"))
        static_cast<std::vector<std::string> *>(opaque)->push_back(name);
    return 0;
}

bool open_source(const char *game, Source &source, const char *index, int archive_fd)
{
    std::string data;
    std::vector<std::string> names;
    if (index && *index) {
        source.mount = zm_open(archive_fd, index, game);
        if (!source.mount) { set_message("Cannot read ZIP index %s", index); return false; }
        data = std::string(game) + "/Data";
        zm_list(source.mount, "Data", archive_name, &names);
    } else {
        if (!game || !data_dir(game, data)) { set_message("No Data folder in %s", game ? game : "(null)"); return false; }
        DIR *d = opendir(data.c_str());
        if (!d) { set_message("Cannot read %s: %s", data.c_str(), strerror(errno)); return false; }
        while (dirent *e = readdir(d)) {
            std::string name = e->d_name;
            if (ends_with_nocase(name, ".pak") || ends_with_nocase(name, ".pkm")) names.push_back(name);
        }
        closedir(d);
    }
    std::sort(names.begin(), names.end(), [](const std::string &l, const std::string &r) { return strcasecmp(l.c_str(), r.c_str()) < 0; });
    for (const std::string &name : names) {
        Archive a;
        a.name = name;
        a.path = data + "/" + name;
        a.fd = open(a.path.c_str(), O_RDONLY | O_CLOEXEC);
        struct stat st;
        if (source.mount) {
            const zm_entry *entry = zm_find(source.mount, ("Data/" + name).c_str());
            if (entry && !(entry->flags & ZM_SIDECAR)) {
                if (a.fd >= 0) close(a.fd);
                a.fd = dup(archive_fd);
                a.base = entry->offset;
                a.size = entry->size;
            } else if (entry) {
                char path[2048];
                if (!zm_sidecar_path(source.mount, entry, path, sizeof path)) {
                    if (a.fd >= 0) close(a.fd);
                    a.fd = open(path, O_RDONLY | O_CLOEXEC);
                }
            }
        }
        if (a.fd < 0 || fstat(a.fd, &st)) {
            if (a.fd >= 0) close(a.fd);
            ++source.unreadable;
            continue;
        }
        if (!a.base) a.size = static_cast<uint64_t>(st.st_size);
        source.archives.push_back(a);
        if (!read_directory(source, static_cast<uint32_t>(source.archives.size() - 1))) {
            close(source.archives.back().fd);
            source.archives.pop_back();
            ++source.unreadable;
        }
    }
    if (source.archives.empty()) { set_message("No Painkiller archives (*.pak) in %s", data.c_str()); return false; }
    return true;
}

uint64_t signature(const Source &source)
{
    uint64_t h = 0x504B5349474E0001ull;
    for (const Archive &a : source.archives) {
        std::string lower = a.name;
        for (char &c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        h = pktc_xxh64(lower.data(), lower.size(), h);
        h = pktc_xxh64(&a.size, sizeof a.size, h);
    }
    return h;
}

/* The first `want` bytes of an entry (its DDS header). */
bool read_head(const Source &source, const Entry &e, uint8_t *out, size_t want)
{
    const Archive &a = source.archives[e.archive];
    if (!e.compressed) return read_at(a.fd, a.base + e.offset, out, want);
    uint8_t in[1024];
    size_t take = std::min<size_t>(sizeof in, e.stored);
    if (!read_at(a.fd, a.base + e.offset, in, take)) return false;
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit(&z) != Z_OK) return false;
    z.next_in = in; z.avail_in = static_cast<uInt>(take);
    z.next_out = out; z.avail_out = static_cast<uInt>(want);
    int r = inflate(&z, Z_SYNC_FLUSH);
    bool ok = (r == Z_OK || r == Z_STREAM_END) && z.avail_out == 0;
    inflateEnd(&z);
    return ok;
}

bool read_entry(const Source &source, const Entry &e, std::vector<uint8_t> &raw, std::vector<uint8_t> &out)
{
    const Archive &a = source.archives[e.archive];
    out.resize(e.size);
    if (!e.compressed) return read_at(a.fd, a.base + e.offset, out.data(), e.size);
    raw.resize(e.stored);
    if (!read_at(a.fd, a.base + e.offset, raw.data(), e.stored)) return false;
    uLongf size = e.size;
    return uncompress(out.data(), &size, raw.data(), e.stored) == Z_OK && size == e.size;
}

/* ------------------------------------------------------------- DDS */
struct Dds { uint32_t width = 0, height = 0, mips = 1, four = 0, faces = 1; int source = 0; };

uint64_t dxt_level(uint32_t four, uint32_t w, uint32_t h)
{
    return static_cast<uint64_t>((w + 3) / 4) * ((h + 3) / 4) * (four == DXT1 ? 8u : 16u);
}

/* 1 a DXT file this converter takes, 0 another DDS, -1 no DDS. Mirrors pkr_texture.c load_dds. */
int parse_dds(const uint8_t *data, uint64_t size, Dds &d)
{
    if (size < 128 || memcmp(data, "DDS ", 4)) return -1;
    const uint8_t *h = data + 4;
    d.height = le32(h + 8);
    d.width = le32(h + 12);
    uint32_t flags = le32(h + 4);
    d.mips = le32(h + 24);
    if (!(flags & 0x20000u) || !d.mips) d.mips = 1;
    if (!(le32(h + 76) & 4u)) return 0;
    d.four = le32(h + 80);
    uint32_t caps2 = le32(h + 108);
    if (caps2 & 0x200000u) return 0;
    d.faces = (caps2 & 0x200u) ? 6 : 1;
    d.source = d.four == DXT1 ? PKTC_SRC_DXT1 : (d.four == DXT2 || d.four == DXT3) ? PKTC_SRC_DXT3
             : (d.four == DXT4 || d.four == DXT5) ? PKTC_SRC_DXT5 : 0;
    if (!d.source) return 0;
    if (!d.width || !d.height || d.width > 8192 || d.height > 8192) return 0;
    if (d.mips > pktc_full_levels(d.width, d.height)) d.mips = pktc_full_levels(d.width, d.height);
    return 1;
}

uint64_t dxt_payload(const Dds &d, uint32_t mips)
{
    uint64_t total = 0;
    for (uint32_t l = 0; l < mips; ++l) {
        uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
        total += dxt_level(d.four, w, h);
    }
    return total * d.faces;
}

/* The decoders below produce the same texels as pkr_texture.c's pkr_decode_bc, the renderer's
 * own CPU path, so a converted texture starts from what the decoded one showed. */
void rgb565(uint32_t c, uint8_t *out)
{
    out[0] = static_cast<uint8_t>(((c >> 11) & 31) * 255 / 31);
    out[1] = static_cast<uint8_t>(((c >> 5) & 63) * 255 / 63);
    out[2] = static_cast<uint8_t>((c & 31) * 255 / 31);
}

void color_block(const uint8_t *block, uint8_t out[16][4], bool dxt1)
{
    uint32_t c0 = le16(block), c1 = le16(block + 2), bits = le32(block + 4);
    uint8_t pal[4][4];
    rgb565(c0, pal[0]); rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = 255;
    if (c0 > c1 || !dxt1) {
        for (int k = 0; k < 3; ++k) {
            pal[2][k] = static_cast<uint8_t>((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = static_cast<uint8_t>((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; ++k) pal[2][k] = static_cast<uint8_t>((pal[0][k] + pal[1][k]) / 2);
        pal[2][3] = 255;
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
    }
    for (int i = 0; i < 16; ++i) memcpy(out[i], pal[(bits >> (2 * i)) & 3], 4);
}

void alpha_block(const uint8_t *block, uint8_t out[16])
{
    uint32_t a0 = block[0], a1 = block[1];
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(block[2 + i]) << (8 * i);
    uint8_t pal[8];
    pal[0] = static_cast<uint8_t>(a0); pal[1] = static_cast<uint8_t>(a1);
    if (a0 > a1) {
        for (uint32_t i = 1; i < 7; ++i) pal[1 + i] = static_cast<uint8_t>(((7 - i) * a0 + i * a1 + 3) / 7);
    } else {
        for (uint32_t i = 1; i < 5; ++i) pal[1 + i] = static_cast<uint8_t>(((5 - i) * a0 + i * a1 + 2) / 5);
        pal[6] = 0; pal[7] = 255;
    }
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (3 * i)) & 7];
}

void decode_dxt(int source, const uint8_t *src, uint32_t width, uint32_t height, uint8_t *rgba)
{
    uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4, step = source == PKTC_SRC_DXT1 ? 8 : 16;
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t *block = src + (static_cast<size_t>(by) * bw + bx) * step;
            uint8_t texels[16][4], alpha[16];
            if (source == PKTC_SRC_DXT1) {
                color_block(block, texels, true);
            } else if (source == PKTC_SRC_DXT3) {
                color_block(block + 8, texels, false);
                for (int i = 0; i < 16; ++i) texels[i][3] = static_cast<uint8_t>(((block[i / 2] >> (4 * (i & 1))) & 15) * 17);
            } else {
                color_block(block + 8, texels, false);
                alpha_block(block, alpha);
                for (int i = 0; i < 16; ++i) texels[i][3] = alpha[i];
            }
            for (uint32_t y = 0; y < 4 && by * 4 + y < height; ++y)
                for (uint32_t x = 0; x < 4 && bx * 4 + x < width; ++x)
                    memcpy(rgba + ((static_cast<size_t>(by) * 4 + y) * width + bx * 4 + x) * 4, texels[y * 4 + x], 4);
        }
}

/* The next level by a 2x2 box filter, as the renderer's GPU mip generation and D3DX's box filter. */
void box_down(const std::vector<uint8_t> &src, uint32_t w, uint32_t h, std::vector<uint8_t> &out, uint32_t &nw, uint32_t &nh)
{
    nw = w > 1 ? w / 2 : 1; nh = h > 1 ? h / 2 : 1;
    out.resize(static_cast<size_t>(nw) * nh * 4);
    for (uint32_t y = 0; y < nh; ++y)
        for (uint32_t x = 0; x < nw; ++x) {
            uint32_t x0 = w > 1 ? 2 * x : 0, x1 = w > 1 ? 2 * x + 1 : 0, y0 = h > 1 ? 2 * y : 0, y1 = h > 1 ? 2 * y + 1 : 0;
            for (uint32_t c = 0; c < 4; ++c) {
                uint32_t s = src[(static_cast<size_t>(y0) * w + x0) * 4 + c] + src[(static_cast<size_t>(y0) * w + x1) * 4 + c] +
                             src[(static_cast<size_t>(y1) * w + x0) * 4 + c] + src[(static_cast<size_t>(y1) * w + x1) * 4 + c];
                out[(static_cast<size_t>(y) * nw + x) * 4 + c] = static_cast<uint8_t>((s + 2) / 4);
            }
        }
}

/* ------------------------------------------------------------- encoders */
struct AstcContext {
    astcenc_context *context = nullptr;
    ~AstcContext() { if (context) astcenc_context_free(context); }
    astcenc_context *get()
    {
        if (context) return context;
        astcenc_config config;
        unsigned flags = ASTCENC_FLG_USE_DECODE_UNORM8 | ASTCENC_FLG_USE_ALPHA_WEIGHT;
        if (astcenc_config_init(ASTCENC_PRF_LDR, 4, 4, 1, ASTCENC_PRE_FAST, flags, &config) != ASTCENC_SUCCESS) return nullptr;
        if (astcenc_context_alloc(&config, 1, &context, nullptr) != ASTCENC_SUCCESS) context = nullptr;
        return context;
    }
};

thread_local AstcContext astc_context;

bool encode_level(int encoding, const std::vector<uint8_t> &rgba, uint32_t w, uint32_t h, bool opaque, uint8_t *out)
{
    if (encoding == PKTC_ENC_ETC2_RGB || encoding == PKTC_ENC_ETC2_RGBA) {
        /* etcpak reads whole 4x4 blocks of B,G,R,A words: the edge texels repeat into the padding. */
        uint32_t pw = (w + 3) & ~3u, ph = (h + 3) & ~3u;
        std::vector<uint32_t> bgra(static_cast<size_t>(pw) * ph);
        for (uint32_t y = 0; y < ph; ++y)
            for (uint32_t x = 0; x < pw; ++x) {
                const uint8_t *p = &rgba[(static_cast<size_t>(std::min(y, h - 1)) * w + std::min(x, w - 1)) * 4];
                bgra[static_cast<size_t>(y) * pw + x] = static_cast<uint32_t>(p[2]) | (static_cast<uint32_t>(p[1]) << 8) |
                                                      (static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
            }
        uint32_t blocks = (pw / 4) * (ph / 4);
        if (encoding == PKTC_ENC_ETC2_RGB) CompressEtc2Rgb(bgra.data(), reinterpret_cast<uint64_t *>(out), blocks, pw, true);
        else CompressEtc2Rgba(bgra.data(), reinterpret_cast<uint64_t *>(out), blocks, pw, true);
        return true;
    }
    astcenc_context *context = astc_context.get();
    if (!context) return false;
    astcenc_image image{};
    image.dim_x = w; image.dim_y = h; image.dim_z = 1;
    image.data_type = ASTCENC_TYPE_U8;
    void *slices[] = {const_cast<uint8_t *>(rgba.data())};
    image.data = slices;
    const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, opaque ? ASTCENC_SWZ_1 : ASTCENC_SWZ_A};
    astcenc_error status = astcenc_compress_image(context, &image, &swizzle, out, pktc_level_bytes(encoding, w, h), 0);
    astcenc_compress_reset(context);
    return status == ASTCENC_SUCCESS;
}

/* One DDS file into an entry's blocks. 1 converted, 0 not a file this converter takes, -1 failed. */
int convert_file(const uint8_t *data, size_t size, int format, pktc_entry &entry, std::vector<uint8_t> &blob, std::string &why)
{
    Dds d;
    if (parse_dds(data, size, d) != 1) return 0;
    uint32_t mips = d.mips;
    if (128 + dxt_payload(d, mips) > size) {
        /* A short file: the renderer keeps level 0 of each face (pkr_texture.c load_dds). */
        mips = 1;
        if (128 + dxt_payload(d, 1) > size) return 0;
    }
    bool generate = mips == 1 && pktc_full_levels(d.width, d.height) > 1;
    uint32_t levels = generate ? pktc_full_levels(d.width, d.height) : mips;
    std::vector<std::vector<uint8_t>> images(static_cast<size_t>(d.faces) * levels);
    bool opaque = true;
    const uint8_t *src = data + 128;
    for (uint32_t f = 0; f < d.faces; ++f) {
        uint32_t w = d.width, h = d.height;
        for (uint32_t l = 0; l < levels; ++l) {
            std::vector<uint8_t> &level = images[f * levels + l];
            if (l < mips) {
                w = d.width >> l ? d.width >> l : 1; h = d.height >> l ? d.height >> l : 1;
                level.resize(static_cast<size_t>(w) * h * 4);
                decode_dxt(d.source, src, w, h, level.data());
                src += dxt_level(d.four, w, h);
            } else {
                uint32_t nw, nh;
                box_down(images[f * levels + l - 1], w, h, level, nw, nh);
                w = nw; h = nh;
            }
            for (size_t i = 3; i < level.size() && opaque; i += 4) opaque = level[i] == 255;
        }
    }
    int encoding = format == PKTC_FORMAT_ASTC ? PKTC_ENC_ASTC_4x4 : opaque ? PKTC_ENC_ETC2_RGB : PKTC_ENC_ETC2_RGBA;
    blob.resize(static_cast<size_t>(pktc_blob_bytes(encoding, d.width, d.height, levels, d.faces)));
    uint8_t *dst = blob.data();
    for (uint32_t f = 0; f < d.faces; ++f)
        for (uint32_t l = 0; l < levels; ++l) {
            uint32_t w = d.width >> l ? d.width >> l : 1, h = d.height >> l ? d.height >> l : 1;
            if (!encode_level(encoding, images[f * levels + l], w, h, opaque, dst)) { why = "the encoder failed"; return -1; }
            dst += pktc_level_bytes(encoding, w, h);
        }
    memset(&entry, 0, sizeof entry);
    entry.source_bytes = static_cast<uint32_t>(size);
    entry.bytes = static_cast<uint32_t>(blob.size());
    entry.width = static_cast<uint16_t>(d.width);
    entry.height = static_cast<uint16_t>(d.height);
    entry.levels = static_cast<uint8_t>(levels);
    entry.faces = static_cast<uint8_t>(d.faces);
    entry.source = static_cast<uint8_t>(d.source);
    entry.encoding = static_cast<uint8_t>(encoding);
    entry.source_levels = static_cast<uint8_t>(mips);
    entry.flags = static_cast<uint8_t>((opaque ? PKTC_ENTRY_OPAQUE : 0) | (generate ? PKTC_ENTRY_MIPS_GENERATED : 0));
    return 1;
}

/* ------------------------------------------------------------- cache file */
std::string cache_path(const char *cache_dir) { return std::string(cache_dir) + "/" + PKTC_FILE; }

bool read_header(const char *cache_dir, pktc_header &header)
{
    int fd = open(cache_path(cache_dir).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat(fd, &st) && read_at(fd, 0, &header, sizeof header) && header.magic == PKTC_MAGIC &&
              header.version == PKTC_VERSION && (header.flags & 1u) && header.file_size <= static_cast<uint64_t>(st.st_size) &&
              (header.format == PKTC_FORMAT_ETC2 || header.format == PKTC_FORMAT_ASTC);
    close(fd);
    return ok;
}

bool write_all(int fd, uint64_t offset, const void *data, size_t size)
{
    const uint8_t *p = static_cast<const uint8_t *>(data);
    while (size) {
        ssize_t n = pwrite(fd, p, size, static_cast<off_t>(offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n; offset += static_cast<uint64_t>(n); size -= static_cast<size_t>(n);
    }
    return true;
}

bool make_dirs(const std::string &path)
{
    std::string partial;
    for (size_t i = 1; i <= path.size(); ++i) {
        if (i != path.size() && path[i] != '/') continue;
        partial = path.substr(0, i);
        if (mkdir(partial.c_str(), 0775) && errno != EEXIST) {
            struct stat st;
            if (stat(partial.c_str(), &st) || !S_ISDIR(st.st_mode)) return false;
        }
    }
    return true;
}

int hardware_threads()
{
    unsigned n = std::thread::hardware_concurrency();
    if (!n) n = 4;
    /* Leave a core to the launcher and the system. */
    return static_cast<int>(n > 2 ? n - 1 : n);
}

struct Scanned {
    std::vector<Entry> dxt;
    std::vector<int> source;              /* PKTC_SRC_* of each dxt entry */
    int64_t bytes = 0, other = 0;
    uint32_t formats = 0;
};

bool scan_source(const Source &source, Scanned &out)
{
    for (const Entry &e : source.dds) {
        if (cancelled) return false;
        uint8_t head[128];
        Dds d;
        if (!read_head(source, e, head, sizeof head)) { ++out.other; continue; }
        int kind = parse_dds(head, e.size, d);
        if (kind != 1 || 128 + dxt_payload(d, 1) > e.size) { if (kind >= 0) ++out.other; continue; }
        out.dxt.push_back(e);
        out.source.push_back(d.source);
        out.bytes += e.size;
        out.formats |= 1u << d.source;
    }
    return true;
}

/* A complete cache file and its index, for extending it in place. */
bool read_cache(const std::string &path, pktc_header &h, std::vector<pktc_entry> &index)
{
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat(fd, &st) && read_at(fd, 0, &h, sizeof h) && h.magic == PKTC_MAGIC && h.version == PKTC_VERSION &&
              (h.flags & 1u) && h.file_size <= static_cast<uint64_t>(st.st_size) && h.index_offset >= sizeof h &&
              h.index_offset <= h.file_size && h.entry_count <= (h.file_size - h.index_offset) / sizeof(pktc_entry);
    if (ok) {
        index.resize(static_cast<size_t>(h.entry_count));
        ok = index.empty() || read_at(fd, h.index_offset, index.data(), index.size() * sizeof(pktc_entry));
    }
    close(fd);
    return ok;
}

}  // namespace

extern "C" int pktex_scan(const char *game_dir, const char *cache_dir, const char *index, int archive_fd, pktex_status *out)
{
    memset(out, 0, sizeof *out);
    cancelled = false;
    Source source;
    if (!open_source(game_dir, source, index, archive_fd)) return -1;
    Scanned scanned;
    if (!scan_source(source, scanned)) { set_message("Stopped"); return -1; }
    out->textures = static_cast<int64_t>(scanned.dxt.size());
    out->bytes = scanned.bytes;
    out->archives = static_cast<int64_t>(source.archives.size());
    out->unreadable = source.unreadable;
    out->source_formats = scanned.formats;
    out->other = scanned.other;
    pktc_header header;
    if (cache_dir && read_header(cache_dir, header)) {
        out->converted_format = static_cast<int>(header.format);
        out->converted_textures = static_cast<int64_t>(header.textures);
        out->converted_bytes = static_cast<int64_t>(header.file_size);
        out->converted_formats = static_cast<uint32_t>(header.source_formats);
        out->stale = header.signature != signature(source);
    }
    return 0;
}

extern "C" int pktex_convert(const char *game_dir, const char *cache_dir, int format, int threads)
{
    return pktex_convert_sources(game_dir, cache_dir, format, threads, 0, nullptr, -1);
}

extern "C" int pktex_convert_sources(const char *game_dir, const char *cache_dir, int format, int threads, uint32_t sources,
                                     const char *mount_index, int archive_fd)
{
    cancelled = false;
    set_totals(0, 0);
    if (format != PKTC_FORMAT_ETC2 && format != PKTC_FORMAT_ASTC) { set_message("Unknown texture format"); return -1; }
    Source source;
    if (!open_source(game_dir, source, mount_index, archive_fd)) return -1;
    Scanned scanned;
    if (!scan_source(source, scanned)) return 1;
    if (scanned.dxt.empty()) { set_message("No DXT textures in the game's archives"); return -1; }
    const uint32_t all = (1u << PKTC_SRC_DXT1) | (1u << PKTC_SRC_DXT3) | (1u << PKTC_SRC_DXT5);
    uint32_t wanted = sources ? sources & all : all;
    if (!wanted) { set_message("No DXT format among the requested sources (%#x)", sources); return -1; }
    if (!cache_dir || !make_dirs(cache_dir)) { set_message("Cannot create %s: %s", cache_dir ? cache_dir : "(null)", strerror(errno)); return -1; }
    std::string final_path = cache_path(cache_dir), temp_path = final_path + ".tmp";
    /* A selective run over a complete cache of this format and archives extends it: the formats it covers are
       skipped, the new blocks and the new index go after its end and the header is written last, so an
       interrupted run leaves the old cache as it was (the file is cut back to its old size). */
    pktc_header old;
    memset(&old, 0, sizeof old);
    std::vector<pktc_entry> index;
    bool extend = sources && read_cache(final_path, old, index) && old.format == static_cast<uint32_t>(format) &&
                  old.signature == signature(source);
    if (extend) wanted &= ~static_cast<uint32_t>(old.source_formats);
    else index.clear();
    /* the DDS files of the wanted formats */
    std::vector<Entry> work;
    int64_t work_bytes = 0;
    for (size_t i = 0; i < scanned.dxt.size(); ++i)
        if (wanted & (1u << scanned.source[i])) { work.push_back(scanned.dxt[i]); work_bytes += scanned.dxt[i].size; }
    if (extend && work.empty()) return 0;          /* the cache covers them already */
    if (work.empty()) { set_message("No DXT textures of the requested formats in the game's archives"); return -1; }
    set_totals(static_cast<int64_t>(work.size()), work_bytes);
    /* DXT1 is 4 bits a texel and becomes 8 (ASTC, ETC2 with alpha) or stays 4 (opaque ETC2);
     * DXT3/5 keep 8. Generated mip chains add a third to single-level files. Ask for the worst case. */
    struct statvfs vfs;
    uint64_t need = static_cast<uint64_t>(work_bytes) * 8 / 3 + (16u << 20);
    if (!statvfs(cache_dir, &vfs) && static_cast<uint64_t>(vfs.f_bavail) * vfs.f_frsize < need) {
        set_message("Not enough free space: %llu MB needed, %llu MB free", static_cast<unsigned long long>(need >> 20),
                    static_cast<unsigned long long>((static_cast<uint64_t>(vfs.f_bavail) * vfs.f_frsize) >> 20));
        return -1;
    }
    int fd = extend ? open(final_path.c_str(), O_RDWR | O_CLOEXEC)
                    : open(temp_path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    if (fd < 0) { set_message("Cannot write %s: %s", (extend ? final_path : temp_path).c_str(), strerror(errno)); return -1; }

    /* Large files first: the pool's last minutes are not one thread on one 2048x2048 texture. */
    std::stable_sort(work.begin(), work.end(), [](const Entry &l, const Entry &r) { return l.size > r.size; });
    std::mutex lock;
    std::unordered_set<uint64_t> seen;
    for (const pktc_entry &e : index) seen.insert(e.key);
    uint64_t position = extend ? old.file_size : sizeof(pktc_header);
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::atomic<uint64_t> source_bytes{extend ? old.source_bytes : 0}, textures{extend ? old.textures : 0};
    auto worker = [&]() {
        std::vector<uint8_t> raw, file, blob;
        while (!cancelled && !failed) {
            size_t i = next.fetch_add(1);
            if (i >= work.size()) break;
            const Entry &e = work[i];
            if (!read_entry(source, e, raw, file)) {
                set_message("Cannot read a texture of %s (the archive is damaged or was changed)", source.archives[e.archive].name.c_str());
                failed = true;
                break;
            }
            uint64_t key = pktc_key(file.data(), file.size());
            bool fresh;
            {
                std::lock_guard<std::mutex> l(lock);
                fresh = seen.insert(key).second;
            }
            if (fresh) {
                pktc_entry entry;
                std::string why;
                int result = convert_file(file.data(), file.size(), format, entry, blob, why);
                if (result < 0) { set_message("Texture conversion failed: %s", why.c_str()); failed = true; break; }
                if (result > 0) {
                    entry.key = key;
                    std::lock_guard<std::mutex> l(lock);
                    entry.offset = (position + 15) & ~15ull;
                    if (!write_all(fd, entry.offset, blob.data(), blob.size())) {
                        set_message("Cannot write the texture cache: %s", strerror(errno));
                        failed = true;
                        break;
                    }
                    position = entry.offset + blob.size();
                    index.push_back(entry);
                }
            }
            textures.fetch_add(1);
            source_bytes.fetch_add(e.size);
            done_textures.fetch_add(1);
            done_bytes.fetch_add(e.size);
        }
    };
    if (threads <= 0) threads = hardware_threads();
    if (threads > 16) threads = 16;
    std::vector<std::thread> pool;
    try {
        for (int t = 1; t < threads; ++t) pool.emplace_back(worker);
    } catch (...) {
        /* Work with the threads already created when Android refuses another. */
    }
    worker();
    for (std::thread &t : pool) t.join();
    int result = failed ? -1 : cancelled ? 1 : 0;
    if (!result) {
        std::sort(index.begin(), index.end(), [](const pktc_entry &l, const pktc_entry &r) { return l.key < r.key; });
        pktc_header header;
        memset(&header, 0, sizeof header);
        header.magic = PKTC_MAGIC; header.version = PKTC_VERSION; header.format = static_cast<uint32_t>(format);
        header.flags = 1;
        header.entry_count = index.size();
        header.index_offset = (position + 15) & ~15ull;
        header.data_offset = sizeof header;
        header.file_size = header.index_offset + index.size() * sizeof(pktc_entry);
        header.textures = textures;
        header.source_bytes = source_bytes;
        header.converted_bytes = position - sizeof header;
        header.signature = signature(source);
        /* the formats the cache covers: those met and converted now, and an extended cache's own */
        header.source_formats = (scanned.formats & wanted) | (extend ? old.source_formats : 0);
        if (extend) {
            /* the new index on the storage before the header that points at it; once the header is written
               the file is not cut back */
            if (!write_all(fd, header.index_offset, index.data(), index.size() * sizeof(pktc_entry)) ||
                ftruncate(fd, static_cast<off_t>(header.file_size)) || fsync(fd)) {
                set_message("Cannot extend the texture cache: %s", strerror(errno));
                result = -1;
            } else if (!write_all(fd, 0, &header, sizeof header) || fsync(fd)) {
                set_message("Cannot extend the texture cache: %s", strerror(errno));
                close(fd);
                return -1;
            }
        } else if (!write_all(fd, header.index_offset, index.data(), index.size() * sizeof(pktc_entry)) ||
            !write_all(fd, 0, &header, sizeof header) || ftruncate(fd, static_cast<off_t>(header.file_size)) || fsync(fd)) {
            set_message("Cannot write the texture cache: %s", strerror(errno));
            result = -1;
        }
    }
    if (extend) {
        /* stopped or failed before the header: the old cache, cut back to its own size, stays valid */
        if (result && ftruncate(fd, static_cast<off_t>(old.file_size))) {}
        close(fd);
        return result;
    }
    close(fd);
    if (!result && rename(temp_path.c_str(), final_path.c_str())) {
        set_message("Cannot replace %s: %s", final_path.c_str(), strerror(errno));
        result = -1;
    }
    if (result) unlink(temp_path.c_str());
    return result;
}

extern "C" int pktex_remove(const char *cache_dir)
{
    if (!cache_dir) return -1;
    std::string path = cache_path(cache_dir);
    unlink((path + ".tmp").c_str());
    if (unlink(path.c_str()) && errno != ENOENT) { set_message("Cannot remove %s: %s", path.c_str(), strerror(errno)); return -1; }
    return 0;
}

extern "C" void pktex_cancel(void) { cancelled = true; }

extern "C" void pktex_get_progress(pktex_progress *out)
{
    std::lock_guard<std::mutex> lock(progress_lock);
    *out = progress_state;
    out->done = done_textures;
    out->bytes_done = done_bytes;
}
