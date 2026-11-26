/* Native zlib session for Engine.dll's zlib 1.2.1.
 *
 * The guest z_stream is 56 bytes. Its state field cannot hold an arm64
 * pointer, and a host inflate_state cannot be freed by the lifted inflateEnd.
 * A slot table keeps the host z_stream. The guest state field stores a
 * handle, and reserved (offset 52) stores PK_Z_MAGIC. Both must match a live
 * slot: uncompress leaves state uninitialized, so a small integer alone is
 * not a handle.
 *
 * pk_z_* is the core the guest wrappers and tests/test_pk_zlib.c both call.
 * A return of 0 means the caller must run the lifted body, and the image was
 * not tagged as native. A return of 1 means *code is the zlib result.
 */
#ifndef PK_ZLIB_H
#define PK_ZLIB_H

#include <stdint.h>

#define PK_Z_SLOTS 16
#define PK_Z_MAGIC 0x504B5A31u

enum {
    PK_Z_NEXT_IN = 0,
    PK_Z_AVAIL_IN = 1,
    PK_Z_TOTAL_IN = 2,
    PK_Z_NEXT_OUT = 3,
    PK_Z_AVAIL_OUT = 4,
    PK_Z_TOTAL_OUT = 5,
    PK_Z_MSG = 6,
    PK_Z_STATE = 7,
    PK_Z_ZALLOC = 8,
    PK_Z_ZFREE = 9,
    PK_Z_OPAQUE = 10,
    PK_Z_DATA_TYPE = 11,
    PK_Z_ADLER = 12,
    PK_Z_RESERVED = 13,
    PK_Z_WORDS = 14
};

typedef struct pk_z_stats {
    uint64_t inits, inflates, ends;
    uint64_t in_bytes, out_bytes;
    uint64_t native_ns, fallback_ns, fallbacks;
    uint64_t window_zlib, window_raw;
    uint64_t flush_finish, flush_sync, flush_other;
} pk_z_stats;

/* z is PK_Z_WORDS little-endian guest fields. next_in/next_out are opaque
 * tokens (guest VAs in the game); inflate advances them by the bytes zlib
 * consumed. The host pointers are the arguments, already checked by the
 * caller. version_ok is the lifted check: version[0] == '1' and size == 56.
 */
int pk_z_init2(uint32_t *z, int window_bits, int version_ok, int *code);
int pk_z_inflate(uint32_t *z, int flush, const uint8_t *next_in, uint8_t *next_out, int *code);
int pk_z_end(uint32_t *z, int *code);
int pk_z_slots_live(void);
pk_z_stats pk_z_stats_snapshot(void);
void pk_z_note_native(uint64_t ns);
void pk_z_note_fallback(uint64_t ns);

#ifdef PK_ZLIB_CORE_ONLY
void pk_z_test_reset(void);
#endif

#endif
