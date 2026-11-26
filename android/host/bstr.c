/* BSTR layout reused from the local Sims2 host, with guest bounds/heap validation. */
#include "host.h"

static uint32_t bstr_owned_block(uint32_t string)
{
    if (string < 4) return 0;
    uint32_t block = string - 4, size = void_heap_size(void_process_heap(), block);
    if (size == UINT32_MAX || size < 6 || !void_vm_readable(block, size)) return 0;
    return MEM32(block) <= size - 6 ? block : 0;
}

WINAPI_EXPORT_AS("oleaut32.dll", SysAllocString, "SysAllocString", 2, 1)
{
    uint32_t source = ARG(0), bytes = 0;
    if (!source) return 0;
    for (;;) {
        uint64_t address = (uint64_t)source + bytes;
        if (address > UINT32_MAX - 1u || !void_vm_readable((uint32_t)address, 2))
            void_lift_trap(source, "invalid SysAllocString source");
        if (!MEM16((uint32_t)address)) break;
        if (bytes > UINT32_MAX - 8u) return 0;
        bytes += 2;
    }
    uint32_t block = void_galloc(bytes + 6);
    if (!block) return 0;
    MEM32(block) = bytes;
    memcpy(GPTR(block + 4), GPTR(source), bytes);
    MEM16(block + 4 + bytes) = 0;
    return block + 4;
}

WINAPI_EXPORT_AS("oleaut32.dll", SysFreeString, "SysFreeString", 6, 1)
{
    uint32_t string = ARG(0);
    if (!string) return 0;
    uint32_t block = bstr_owned_block(string);
    if (!block || !void_heap_free(void_process_heap(), block))
        void_lift_trap(string, "invalid or released BSTR allocation");
    return 0;
}

static uint32_t bstr_alloc(const void *source, uint32_t bytes, int wide_source)
{
    if (bytes > UINT32_MAX - 6u) return 0;
    uint32_t block = void_galloc(bytes + 6u);
    if (!block) return 0;
    MEM32(block) = bytes;
    if (source && bytes) memcpy(GPTR(block + 4), source, bytes);
    else if (bytes) memset(GPTR(block + 4), 0, bytes);
    MEM16(block + 4 + bytes) = 0;
    (void)wide_source;
    return block + 4;
}

/* Ordinals are the ones Painkiller.exe imports. A missing one used to trap. */
WINAPI_EXPORT_AS("oleaut32.dll", SysAllocStringLen, "SysAllocStringLen", 4, 2)
{
    uint32_t source = ARG(0), chars = ARG(1);
    if (chars > (UINT32_MAX - 6u) / 2u) return 0;
    if (source && !void_vm_readable(source, chars * 2u)) return 0;
    return bstr_alloc(source ? GPTR(source) : NULL, chars * 2u, 1);
}

WINAPI_EXPORT_AS("oleaut32.dll", SysAllocStringByteLen, "SysAllocStringByteLen", 150, 2)
{
    uint32_t source = ARG(0), bytes = ARG(1);
    if (source && bytes && !void_vm_readable(source, bytes)) return 0;
    return bstr_alloc(source ? GPTR(source) : NULL, bytes, 0);
}

WINAPI_EXPORT_AS("oleaut32.dll", SysStringLen, "SysStringLen", 7, 1)
{
    uint32_t block = bstr_owned_block(ARG(0));
    return block ? MEM32(block) / 2u : 0;
}

static uint32_t variant_copy(uint32_t dest, uint32_t src)
{
    if (!dest || !src || !void_vm_writable(dest, 16) || !void_vm_readable(src, 16)) return 0x80070057u;
    uint16_t vt = MEM16(src);
    if (vt == 8) {
        uint32_t copy = 0;
        uint32_t string = MEM32(src + 8);
        if (string) {
            uint32_t block = bstr_owned_block(string);
            uint32_t bytes = block ? MEM32(block) : 0;
            if (!block || !void_vm_readable(string, bytes)) return 0x80070057u;
            copy = bstr_alloc(GPTR(string), bytes, 1);
            if (!copy) return 0x8007000Eu;
        }
        memset(GPTR(dest), 0, 16);
        MEM16(dest) = 8;
        MEM32(dest + 8) = copy;
        return 0;
    }
    memcpy(GPTR(dest), GPTR(src), 16);
    return 0;
}

WINAPI_EXPORT_AS("oleaut32.dll", VariantCopy, "VariantCopy", 10, 2)
{
    return variant_copy(ARG(0), ARG(1));
}

/* A different type has no converter here. Same-type is a copy, not a success lie. */
WINAPI_EXPORT_AS("oleaut32.dll", VariantChangeType, "VariantChangeType", 12, 4)
{
    uint32_t src = ARG(2);
    if (!src || !void_vm_readable(src, 16)) return 0x80070057u;
    if ((uint16_t)ARG(3) != MEM16(src)) {
        void_set_last_error(ERROR_NOT_SUPPORTED_);
        return 0x80004001u;
    }
    return variant_copy(ARG(0), src);
}

WINAPI_EXPORT_AS("oleaut32.dll", LoadTypeLib, "LoadTypeLib", 161, 1)
{
    void_set_last_error(ERROR_NOT_SUPPORTED_);
    return 0x80029C4Au; /* TYPE_E_CANTLOADLIBRARY */
}
