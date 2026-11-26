/* Guest-visible COM objects implemented by the host.
 *
 * A guest object is 8 bytes of guest memory: the vtable VA (a table of
 * synthetic method VAs) and an index into the host object table. Win32 COM
 * uses stdcall with `this` on the stack. Steam's MSVC interfaces use thiscall:
 * `this` is in ECX, and only the explicit arguments occupy the stack. */
#ifndef VOID_COM_H
#define VOID_COM_H
#include "host.h"

typedef struct void_com_class {
    const char *name;
    int count;
    const void_fn *methods;
    uint32_t vtable;      /* built on first use */
} void_com_class;

typedef struct void_com_object {
    void_com_class *cls;
    uint32_t guest;       /* the guest object VA */
    int refs;
    void (*destroy)(struct void_com_object *);
} void_com_object;

uint32_t void_com_vtable(void_com_class *cls);
/* Allocate the guest half of host object `object` (which must start with a
 * void_com_object header). extra_guest bytes follow the 8-byte header. */
uint32_t void_com_wrap(void_com_object *object, void_com_class *cls, uint32_t extra_guest);
void *void_com_host(uint32_t guest_this);
/* NULL when `guest` is not a live object. Does not trap. */
void *void_com_lookup(uint32_t guest);
const char *void_com_class_name(uint32_t guest, int *count);
/* Painkiller's D3Dev texture vector is pairs of (descriptor, COM pointer).
 * A stateblock, shader, declaration or query has no IDirect3DResource9::PreLoad
 * (vtable + 0x24 is past the allocation and reads as 0). If slot `index` of
 * `storage` holds such an object, clear that pointer and leave the object
 * alive: the effect that created it still owns the reference. Returns 1 when
 * the slot was cleared. */
int void_com_unbind_nonresource(uint32_t guest, uint32_t storage, uint32_t index);
int void_com_unbind_selftest(void);
uint32_t void_com_addref(void_com_object *object);
uint32_t void_com_release(void_com_object *object);
int void_guid_equal(uint32_t guid_va, const uint8_t guid[16]);
void void_guid_format(uint32_t guid_va, char out[40]);

#define THIS_ ARG(0)

/* Pop `nargs` explicit stack arguments, then the return address. For stdcall
 * that count includes `this`; for thiscall it does not (ECX holds `this`). */
#define COM_METHOD(prefix, name, nargs) \
    static uint32_t prefix##_##name##_impl(void); \
    static void prefix##_##name(void) { uint32_t _r = prefix##_##name##_impl(); g_eax = _r; g_esp += 4u + 4u * (nargs); } \
    static uint32_t prefix##_##name##_impl(void)

/* An unimplemented slot: traps with the interface and slot name. */
#define COM_TODO(prefix, name) \
    static void prefix##_##name(void) { \
        void_log("[com] %s::%s is not implemented (caller %08X)", #prefix, #name, g_cur_func); \
        void_lift_trap(g_cur_func, "unimplemented COM method"); }

#endif
