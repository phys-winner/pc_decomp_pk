/* Vertex and index buffers by handle (slots 30-32, 48). The original keeps a
 * vector of 24-byte entries and reuses the first free one. A buffer created
 * from engine data is never locked again; one created empty is the engine's
 * ring: a lock at offset 0 discards, a later one appends without overwriting
 * (0x190031B0: D3DLOCK_DISCARD / D3DLOCK_NOOVERWRITE). The engine writes into a
 * guest staging copy; the unlock hands the written range to the backend. */
#include "pkr_internal.h"
#include "../host/host.h"
#include <stdlib.h>

_Static_assert(sizeof(pkr_buffer) == 64, "pkr_buffer fills one cache line");

#define F_VB_MB 0x040u
#define F_IB_MB 0x044u

pkr_buffer *pkr_buffer_get(pkr_device *d, int32_t handle)
{
    return handle >= 0 && (uint32_t)handle < d->buffer_count ? d->buffers[handle] : NULL;
}

static void add_mb(pkr_device *d, uint32_t field, float mb)
{
    float v;
    memcpy(&v, GPTR(d->guest + field), 4);
    v += mb;
    memcpy(GPTR(d->guest + field), &v, 4);
}

/* slot 30: CreateBuffer(data, flags, count, stride). flags 0x1000000 index16,
 * 0x2000000 index32 (stride follows the format), bit 31 software processing. */
int32_t pkr_buffer_create(pkr_device *d, uint32_t data, uint32_t flags, uint32_t count, uint32_t stride)
{
    int index = (flags & 0x3000000u) != 0;
    if (flags & 0x1000000u) stride = 2;
    else if (flags & 0x2000000u) stride = 4;
    uint32_t size = count * stride;
    if (!size) size = 4;
    pkr_buffer *b = NULL;
    if (posix_memalign((void **)&b, 64, sizeof *b)) return -1;
    memset(b, 0, sizeof *b);
    b->type = index ? PKR_BUF_INDEX : PKR_BUF_VERTEX;
    b->count = count;
    b->stride = stride;
    b->size = size;
    b->static_data = data;
    b->index32 = (flags & 0x2000000u) != 0;
    b->dynamic = data == 0;
    b->backend = d->be->buf_create(d, b, data ? GPTR(data) : NULL);
    if (!b->backend) {
        PKR_LOG("ERROR: CreateBuffer of %u bytes failed", size);
        free(b);
        return -1;
    }
    uint32_t slot = 0;
    while (slot < d->buffer_count && d->buffers[slot]) ++slot;
    if (slot == d->buffer_count) {
        if (d->buffer_count == d->buffer_cap) {
            d->buffer_cap *= 2;
            d->buffers = (pkr_buffer **)realloc(d->buffers, d->buffer_cap * sizeof *d->buffers);
        }
        ++d->buffer_count;
    }
    d->buffers[slot] = b;
    add_mb(d, index ? F_IB_MB : F_VB_MB, (float)size * 0.0000009536743f);
    static int logged;
    if (b->dynamic && logged < 24) {
        ++logged;
        PKR_LOG("dynamic %s buffer %u: %u x %u bytes", index ? "index" : "vertex", slot, count, stride);
    }
    return (int32_t)slot;
}

/* slot 31: Lock(handle, first, count): count 0 with first > 0 locks to the end. */
uint32_t pkr_buffer_lock(pkr_device *d, int32_t handle, uint32_t first, uint32_t count)
{
    pkr_buffer *b = pkr_buffer_get(d, handle);
    if (!b || b->static_data) return 0;
    if (first > 0 && count == 0) count = b->count - first;
    uint32_t offset = first * b->stride, size = count * b->stride;
    if (!size && !first) size = b->size;
    if (offset > b->size) return 0;
    if (size > b->size - offset) size = b->size - offset;
    if (!b->staging) {
        b->staging = void_galloc(b->size);
        if (!b->staging) return 0;
    }
    b->lock_offset = offset;
    b->lock_size = size;
    b->locked = 1;
    return b->staging + offset;
}

/* slot 32 */
void pkr_buffer_unlock(pkr_device *d, int32_t handle)
{
    pkr_buffer *b = pkr_buffer_get(d, handle);
    if (!b || !b->locked) return;
    b->locked = 0;
    if (b->lock_size)
        d->be->buf_update(d, b, b->lock_offset, b->lock_size, GPTR(b->staging + b->lock_offset), b->lock_offset == 0);
    ++b->version;
}

static void buffer_free(pkr_device *d, uint32_t slot)
{
    pkr_buffer *b = d->buffers[slot];
    if (!b) return;
    for (int i = 0; i < 8; ++i) if (d->st.streams[i].buf == b) d->st.streams[i].buf = NULL;
    if (d->st.indices == b) d->st.indices = NULL;
    add_mb(d, b->type == PKR_BUF_INDEX ? F_IB_MB : F_VB_MB, -(float)b->size * 0.0000009536743f);
    d->be->buf_destroy(d, b);
    if (b->staging) void_gfree(b->staging);
    free(b);
    d->buffers[slot] = NULL;
}

/* slot 48 type 2 */
void pkr_buffer_release_handles(pkr_device *d, uint32_t handles, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        int32_t h = (int32_t)MEM32(handles + 4u * i);
        if (h != -1 && h >= 0 && (uint32_t)h < d->buffer_count) buffer_free(d, (uint32_t)h);
    }
}

void pkr_buffer_release_all(pkr_device *d)
{
    for (uint32_t i = 0; i < d->buffer_count; ++i) buffer_free(d, i);
    d->buffer_count = 0;
}
