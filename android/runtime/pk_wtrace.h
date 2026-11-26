#ifndef PK_WTRACE_H
#define PK_WTRACE_H

#include <stddef.h>
#include <stdint.h>

extern unsigned char pk_wtrace_pages[1u << 20];
extern __thread uint32_t pk_wtrace_guest_ret, pk_wtrace_call_site;
extern unsigned char pk_wtrace_options;

size_t pk_wtrace_begin(uint32_t addr, uint64_t size);
size_t pk_wtrace_ptr_begin(const void *ptr, uint64_t size);
void pk_wtrace_end(size_t mark, uint32_t va, const char *host);
void pk_wtrace_body(uint32_t body);
void pk_wtrace_pool_free(uint32_t body);
void pk_wtrace_heap_free(uint32_t block, uint32_t size);
int pk_wtrace_take_test(uint32_t body);
void pk_wtrace_ref(uint32_t va, const char *host, uint32_t addr, uint32_t old, uint32_t value);
void pk_wtrace_heap(uint32_t va, uint32_t scene, uint32_t count);

enum WnanKind { WNAN_INT = 1, WNAN_X87, WNAN_SSE, WNAN_FILL, WNAN_COPY, WNAN_HOST };
enum { WTRACE_HEAP_ON = 1, WTRACE_TEST_ON = 2, WNAN_TEST_ON = 4 };
enum { WNAN_ONES_PENDING = 1, WNAN_ANY_PENDING = 2 };
#define WNAN_NO_SOURCE UINT32_MAX

extern uint64_t pk_wnan_pages[1u << 20];
extern unsigned char pk_wnan_pending;
void pk_wnan_write(uint32_t addr, uint64_t size, uint32_t va, const char *host,
                   enum WnanKind kind, uint32_t src);
void pk_wnan_fill(uint32_t addr, uint64_t size, uint32_t va, const char *host,
                  uint32_t value, unsigned width);
__attribute__((cold)) void pk_wnan_load(uint32_t va, uint32_t addr, uint64_t bits, unsigned width, uint16_t high);
int pk_wnan_control_store(uint32_t addr, uint32_t *original);

static inline size_t pk_wtrace_check(uint32_t addr, uint64_t size)
{
    // For small writes check at most two pages. The slow path bounds bulk scans.
    if (size <= 16u) {
        uint64_t last = (uint64_t)addr + size - 1u;
        if (!size || last > UINT32_MAX) return 0;
        if (!__atomic_load_n(&pk_wtrace_pages[addr >> 12], __ATOMIC_RELAXED) &&
            ((last >> 12) == (addr >> 12) ||
             !__atomic_load_n(&pk_wtrace_pages[last >> 12], __ATOMIC_RELAXED))) return 0;
    }
    return pk_wtrace_begin(addr, size);
}

/* Each page word flags the 64-byte stripes where a short store might
 * touch a tracked dword. The table marks both sides of a stripe boundary. */
static inline int pk_wnan_marked(uint32_t addr)
{
    uint64_t stripes = __atomic_load_n(&pk_wnan_pages[addr >> 12], __ATOMIC_RELAXED);
    return (stripes >> ((addr >> 6) & 63u)) & 1u;
}

static inline void pk_wnan_after32(uint32_t addr, uint32_t bits, uint32_t va, const char *host,
                                  enum WnanKind kind, uint32_t src)
{
    /* An affected four-byte match must include a written edge byte. */
    if (__builtin_expect(((bits | 0x80u) & 0xffu) == 0xffu ||
                         (bits | 0x80000000u) >= 0xff000000u ||
                         pk_wnan_marked(addr), 0))
        pk_wnan_write(addr, 4, va, host, kind, src);
}

#define PK_WNAN_AFTER(addr, size, va, host, kind, src) do { \
    if ((size) == 4) { \
        pk_wnan_after32((addr), MEM32(addr), (va), (host), (kind), (src)); \
    } else if ((size) == 1 || (size) == 2) { \
        uint32_t _wn_small = (size) == 1 ? MEM8(addr) : MEM16(addr); \
        if ((_wn_small & 0x7fu) == 0x7fu || (_wn_small & 0x7f00u) == 0x7f00u || pk_wnan_marked(addr)) \
            pk_wnan_write((addr), (size), (va), (host), (kind), (src)); \
    } else pk_wnan_write((addr), (size), (va), (host), (kind), (src)); \
} while (0)

#define PK_WTRACE_WRITE(addr, size, va, kind, ...) do { \
    uint32_t _wt_addr = (uint32_t)(addr); \
    uint64_t _wt_span = (size); \
    size_t _wt_mark = pk_wtrace_check(_wt_addr, _wt_span); \
    __VA_ARGS__; \
    if (_wt_mark) pk_wtrace_end(_wt_mark, (va), NULL); \
    PK_WNAN_AFTER(_wt_addr, _wt_span, (va), NULL, (kind), WNAN_NO_SOURCE); \
} while (0)

#define PK_WTRACE_WRITE32(addr, va, kind, src, value) do { \
    uint32_t _wt_addr = (uint32_t)(addr); \
    uint32_t _wt_bits = (uint32_t)(value); \
    size_t _wt_mark = pk_wtrace_check(_wt_addr, 4u); \
    MEM32(_wt_addr) = _wt_bits; \
    if (_wt_mark) pk_wtrace_end(_wt_mark, (va), NULL); \
    pk_wnan_after32(_wt_addr, _wt_bits, (va), NULL, (kind), (src)); \
} while (0)

#define PK_WTRACE_COPY(addr, width, va, src, ...) do { \
    uint32_t _wt_addr = (uint32_t)(addr), _wt_src = (uint32_t)(src); \
    uint64_t _wt_span = (width); \
    size_t _wt_mark = pk_wtrace_check(_wt_addr, _wt_span); \
    __VA_ARGS__; \
    if (_wt_mark) pk_wtrace_end(_wt_mark, (va), NULL); \
    PK_WNAN_AFTER(_wt_addr, _wt_span, (va), NULL, WNAN_COPY, _wt_src); \
} while (0)

#define PK_WTRACE_FILL(addr, width, count, va, value, ...) do { \
    uint32_t _wt_addr = (uint32_t)(addr), _wt_fill = (uint32_t)(value); \
    uint64_t _wt_span = (uint64_t)(count) * (width); \
    size_t _wt_mark = pk_wtrace_check(_wt_addr, _wt_span); \
    __VA_ARGS__; \
    if (_wt_mark) pk_wtrace_end(_wt_mark, (va), NULL); \
    pk_wnan_fill(_wt_addr, _wt_span, (va), NULL, _wt_fill, (width)); \
} while (0)

#define PK_WTRACE_PUSH(bits, va, value) do { \
    uint32_t _wt_value = (uint32_t)(value); \
    esp -= (bits) / 8; \
    if ((bits) == 32) PK_WTRACE_WRITE32(esp, (va), WNAN_INT, WNAN_NO_SOURCE, _wt_value); \
    else PK_WTRACE_WRITE(esp, (bits) / 8, (va), WNAN_INT, MEM##bits(_wt_addr) = _wt_value); \
} while (0)

#define PK_WTRACE_CALL(va, ret, call) do { \
    uint32_t _wt_saved_ret = pk_wtrace_guest_ret, _wt_saved_site = pk_wtrace_call_site; \
    pk_wtrace_guest_ret = (ret); \
    pk_wtrace_call_site = (va); \
    call; \
    pk_wtrace_guest_ret = _wt_saved_ret; \
    pk_wtrace_call_site = _wt_saved_site; \
} while (0)

#define PK_WTRACE_REF(va, host, addr, old, value) do { \
    if (__builtin_expect(((old) & 0x7fffffffu) == 0, 0)) \
        pk_wtrace_ref((va), (host), (addr), (old), (value)); \
} while (0)

#define PK_WTRACE_HEAP(va, scene) do { \
    if (__atomic_load_n(&pk_wtrace_options, __ATOMIC_RELAXED) & WTRACE_HEAP_ON) { \
        uint32_t _wt_count = MEM32((scene) + 0x18u); \
        if (_wt_count >= 4096u) pk_wtrace_heap((va), (scene), _wt_count); \
    } \
} while (0)

#define PK_WTRACE_TEST(body) do { \
    if ((__atomic_load_n(&pk_wtrace_options, __ATOMIC_RELAXED) & WTRACE_TEST_ON) && pk_wtrace_take_test(body)) { \
        uint32_t _wt_lane = (body) + 0xe4u, _wt_original = MEM32(_wt_lane); \
        PK_WTRACE_WRITE32(_wt_lane, 0x102060e0u, WNAN_INT, WNAN_NO_SOURCE, 0xffffffffu); \
        MEM32(_wt_lane) = _wt_original; \
        pk_wnan_after32(_wt_lane, _wt_original, 0x102060e0u, NULL, WNAN_INT, WNAN_NO_SOURCE); \
    } \
} while (0)

static inline void pk_wnan_check32(uint32_t va, uint32_t addr, uint32_t bits)
{
    if (__builtin_expect((bits & 0x7fffffffu) > 0x7f800000u, 0)) {
        unsigned slot = (bits | 0x80000000u) == UINT32_MAX ? WNAN_ONES_PENDING : WNAN_ANY_PENDING;
        if (__atomic_load_n(&pk_wnan_pending, __ATOMIC_RELAXED) & slot)
            pk_wnan_load(va, addr, bits, 4, 0);
    }
}

static inline void pk_wnan_check64(uint32_t va, uint32_t addr, uint64_t bits)
{
    if (__builtin_expect((bits | (UINT64_C(1) << 63)) == UINT64_MAX, 0) &&
        (__atomic_load_n(&pk_wnan_pending, __ATOMIC_RELAXED) & WNAN_ONES_PENDING))
        pk_wnan_load(va, addr, bits, 8, 0);
}

#define PK_WNAN_LOAD32(addr, va) ({ \
    uint32_t _wn_addr = (uint32_t)(addr), _wn_bits = MEM32(_wn_addr); \
    pk_wnan_check32((va), _wn_addr, _wn_bits); \
    _wn_bits; \
})

#define PK_WNAN_LOAD64(addr, va, lanes) ({ \
    uint32_t _wn_addr = (uint32_t)(addr); \
    uint64_t _wn_bits = MEM64(_wn_addr); \
    if ((lanes) == 2) { \
        pk_wnan_check32((va), _wn_addr, (uint32_t)_wn_bits); \
        pk_wnan_check32((va), _wn_addr + 4u, (uint32_t)(_wn_bits >> 32)); \
    } else pk_wnan_check64((va), _wn_addr, _wn_bits); \
    _wn_bits; \
})

#define PK_WNAN_LOAD80(addr, va) ({ \
    uint32_t _wn_addr = (uint32_t)(addr); \
    uint64_t _wn_bits = MEM64(_wn_addr); \
    if (__builtin_expect(_wn_bits == UINT64_MAX, 0) && \
        (__atomic_load_n(&pk_wnan_pending, __ATOMIC_RELAXED) & WNAN_ONES_PENDING)) { \
        uint16_t _wn_high = MEM16(_wn_addr + 8u); \
        if ((_wn_high | 0x8000u) == UINT16_MAX) pk_wnan_load((va), _wn_addr, _wn_bits, 10, _wn_high); \
    } \
    fp_ld80((const uint8_t *)ADDR(_wn_addr)); \
})

#define PK_WNAN_LOAD_XMM(addr, va, lanes) ({ \
    uint32_t _wn_addr = (uint32_t)(addr); \
    xmm_t _wn_xmm = xmm_ld(_wn_addr); \
    if ((lanes) == 4) { \
        for (unsigned _wn_i = 0; _wn_i < 4; ++_wn_i) \
            pk_wnan_check32((va), _wn_addr + 4 * _wn_i, _wn_xmm.u32[_wn_i]); \
    } else { \
        pk_wnan_check64((va), _wn_addr, _wn_xmm.u64[0]); \
        pk_wnan_check64((va), _wn_addr + 8u, _wn_xmm.u64[1]); \
    } \
    _wn_xmm; \
})

/* Exercise the actual lifted operand read without propagating the test NaN. */
#define PK_WNAN_CONTROL32(addr, va) ({ \
    uint32_t _wn_control_addr = (uint32_t)(addr), _wn_original; \
    int _wn_test = (__atomic_load_n(&pk_wtrace_options, __ATOMIC_RELAXED) & WNAN_TEST_ON) && \
        pk_wnan_control_store(_wn_control_addr, &_wn_original); \
    uint32_t _wn_value = PK_WNAN_LOAD32(_wn_control_addr, (va)); \
    if (__builtin_expect(_wn_test, 0)) { \
        MEM32(_wn_control_addr) = _wn_original; \
        pk_wnan_after32(_wn_control_addr, _wn_original, 0, "pk_wnan_control_restore", WNAN_HOST, WNAN_NO_SOURCE); \
        _wn_value = _wn_original; \
    } \
    _wn_value; \
})

#endif
