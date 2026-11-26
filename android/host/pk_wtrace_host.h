#ifndef PK_WTRACE_HOST_H
#define PK_WTRACE_HOST_H

#include "pk_wtrace.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Wrapping here catches aliased host pointers as well as direct GPTR calls.
 * This also covers the calloc/realloc memset/memcpy in the included dlmalloc. */
static inline uint32_t pk_wnan_guest_addr(const void *ptr)
{
    uintptr_t offset = (uintptr_t)ptr - ADDR(0);
    return offset < UINT32_MAX ? (uint32_t)offset : WNAN_NO_SOURCE;
}

#define PK_WTRACE_HOST_BUFFER(dst, size, after, ...) ({ \
    __auto_type _wt_dst = (dst); \
    size_t _wt_size = (size); \
    size_t _wt_mark = pk_wtrace_ptr_begin(_wt_dst, _wt_size); \
    __auto_type _wt_result = (__VA_ARGS__); \
    if (_wt_mark) pk_wtrace_end(_wt_mark, 0, __func__); \
    uint32_t _wt_guest = pk_wnan_guest_addr(_wt_dst); \
    if (_wt_guest != WNAN_NO_SOURCE) { after; } \
    _wt_result; \
})

#define PK_WNAN_HOST_BYTES(bytes) \
    pk_wnan_write(_wt_guest, (bytes), 0, __func__, WNAN_HOST, WNAN_NO_SOURCE)
#define PK_WNAN_HOST_COPY(src) \
    pk_wnan_write(_wt_guest, _wt_size, 0, __func__, WNAN_COPY, pk_wnan_guest_addr(src))

#define memcpy(dst, src, n) ({ \
    const void *_wt_copy_src = (src); \
    PK_WTRACE_HOST_BUFFER(dst, n, PK_WNAN_HOST_COPY(_wt_copy_src), (memcpy)(_wt_dst, _wt_copy_src, _wt_size)); \
})
#define memmove(dst, src, n) ({ \
    const void *_wt_move_src = (src); \
    PK_WTRACE_HOST_BUFFER(dst, n, PK_WNAN_HOST_COPY(_wt_move_src), (memmove)(_wt_dst, _wt_move_src, _wt_size)); \
})
#define memset(dst, val, n) ({ \
    int _wt_fill_value = (val); \
    PK_WTRACE_HOST_BUFFER(dst, n, pk_wnan_fill(_wt_guest, _wt_size, 0, __func__, _wt_fill_value, 1), \
                         (memset)(_wt_dst, _wt_fill_value, _wt_size)); \
})
#define read(fd, dst, n) \
    PK_WTRACE_HOST_BUFFER(dst, n, if (_wt_result > 0) PK_WNAN_HOST_BYTES(_wt_result), (read)((fd), _wt_dst, _wt_size))
#define pread(fd, dst, n, off) \
    PK_WTRACE_HOST_BUFFER(dst, n, if (_wt_result > 0) PK_WNAN_HOST_BYTES(_wt_result), (pread)((fd), _wt_dst, _wt_size, (off)))
#define recvfrom(fd, dst, n, flags, addr, len) \
    PK_WTRACE_HOST_BUFFER(dst, n, if (_wt_result > 0) PK_WNAN_HOST_BYTES( \
        (size_t)_wt_result < _wt_size ? (size_t)_wt_result : _wt_size), \
        (recvfrom)((fd), _wt_dst, _wt_size, (flags), (addr), (len)))
#define fread(dst, width, n, stream) ({ \
    size_t _wt_width = (width), _wt_items = (n), _wt_bytes; \
    if (__builtin_mul_overflow(_wt_width, _wt_items, &_wt_bytes)) _wt_bytes = 0; \
    PK_WTRACE_HOST_BUFFER(dst, _wt_bytes, PK_WNAN_HOST_BYTES(_wt_result * _wt_width), \
                         (fread)(_wt_dst, _wt_width, _wt_items, (stream))); \
})
#define strcpy(dst, src) ({ \
    const char *_wt_src = (src); \
    PK_WTRACE_HOST_BUFFER(dst, strlen(_wt_src) + 1, PK_WNAN_HOST_COPY(_wt_src), (strcpy)(_wt_dst, _wt_src)); \
})

#define PK_WTRACE_HOST_WRITE(addr, size, ...) do { \
    uint32_t _wt_addr = (addr); \
    uint64_t _wt_span = (size); \
    size_t _wt_mark = pk_wtrace_check(_wt_addr, _wt_span); \
    __VA_ARGS__; \
    if (_wt_mark) pk_wtrace_end(_wt_mark, 0, __func__); \
    PK_WNAN_AFTER(_wt_addr, _wt_span, 0, __func__, WNAN_HOST, WNAN_NO_SOURCE); \
} while (0)

#endif
