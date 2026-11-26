/* The launcher's texture converter (libpktex.so): pktc.h describes the cache it writes. */
#ifndef PKTEXCONV_H
#define PKTEXCONV_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int64_t textures, bytes;              /* DXT files in the archives and their DDS bytes */
    int64_t archives, unreadable;         /* archives read; archives that are no Painkiller pack */
    uint32_t source_formats;              /* bit PKTC_SRC_* per format met */
    int64_t other;                        /* DDS files in other formats (left as they are) */
    int converted_format;                 /* 0, PKTC_FORMAT_ETC2 or PKTC_FORMAT_ASTC */
    int64_t converted_textures, converted_bytes;
    int stale;                            /* the cache belongs to other archives */
    uint32_t converted_formats;           /* bit PKTC_SRC_* per format the cache covers (pktc_header.source_formats) */
} pktex_status;

typedef struct {
    int64_t done, total, bytes_done, bytes_total;
    char message[256];
} pktex_progress;

/* 0 done; -1 failed (the progress message says why). */
int pktex_scan(const char *game_dir, const char *cache_dir, const char *index, int archive_fd, pktex_status *out);
/* 0 done, 1 cancelled, -1 failed. `format` is PKTC_FORMAT_*; threads <= 0: the device's cores. */
int pktex_convert(const char *game_dir, const char *cache_dir, int format, int threads);
/* Selective: only DDS files whose DXT format is in `sources` (bit PKTC_SRC_*; 0 all). A complete cache of the
 * same target format and archives is extended in place (formats it covers are skipped); otherwise a new cache
 * replaces it. Same results as pktex_convert. */
int pktex_convert_sources(const char *game_dir, const char *cache_dir, int format, int threads, uint32_t sources,
                          const char *index, int archive_fd);
int pktex_remove(const char *cache_dir);
void pktex_cancel(void);
void pktex_get_progress(pktex_progress *out);

#ifdef __cplusplus
}
#endif
#endif
