/* Guest COM object plumbing. */
#include "com.h"
#include <stdatomic.h>

#define MAX_OBJECTS 65536
static void *objects[MAX_OBJECTS];
static uint32_t object_hint = 1;
static pthread_mutex_t com_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t void_com_vtable(void_com_class *cls)
{
    if (cls->vtable) return cls->vtable;
    uint32_t vt = void_galloc(4u * (uint32_t)cls->count);
    for (int i = 0; i < cls->count; ++i) {
        char *name = (char *)malloc(96);
        snprintf(name, 96, "%s#%d", cls->name, i);
        MEM32(vt + 4u * (uint32_t)i) = void_thunk(cls->methods[i], name);
    }
    cls->vtable = vt;
    return vt;
}

uint32_t void_com_wrap(void_com_object *object, void_com_class *cls, uint32_t extra_guest)
{
    pthread_mutex_lock(&com_lock);
    uint32_t index = 0;
    for (uint32_t n = 0; n < MAX_OBJECTS; ++n) {
        uint32_t i = (object_hint + n) % MAX_OBJECTS;
        if (i && !objects[i]) { index = i; break; }
    }
    if (!index) void_fatal("COM object table full");
    objects[index] = object;
    object_hint = index + 1;
    pthread_mutex_unlock(&com_lock);
    uint32_t guest = void_galloc(8u + extra_guest);
    MEM32(guest) = void_com_vtable(cls);
    MEM32(guest + 4) = index;
    object->cls = cls;
    object->guest = guest;
    object->refs = 1;
    return guest;
}

/* Objects called recently, by guest address: (guest << 32 | table index) in
 * one word, so a reader never sees half of an entry. Every COM call resolves
 * its `this`, and the checked path (guest page map, then the index the guest
 * object holds) was 4% of the game thread in a race. An entry is trusted only
 * while the table holds an object at that index whose guest address is the
 * one called: a release clears the table entry first. Plain words, not
 * thread-local: this library is dlopen'ed, so every TLS access went through
 * the dynamic TLS resolver. */
#define COM_RECENT 1024u   /* a race touches hundreds of textures and buffers per frame; 64 slots thrashed */
static _Atomic uint64_t com_recent[COM_RECENT];

void *void_com_lookup(uint32_t guest)
{
    if (!guest || !void_vm_readable(guest, 8)) return NULL;
    uint32_t index = MEM32(guest + 4);
    if (!index || index >= MAX_OBJECTS) return NULL;
    void *object = objects[index];
    if (!object || ((void_com_object *)object)->guest != guest) return NULL;
    return object;
}

const char *void_com_class_name(uint32_t guest, int *count)
{
    void_com_object *object = void_com_lookup(guest);
    if (!object || !object->cls) return NULL;
    if (count) *count = object->cls->count;
    return object->cls->name;
}

int void_com_unbind_nonresource(uint32_t guest, uint32_t storage, uint32_t index)
{
    void_com_object *object = void_com_lookup(guest);
    /* Textures, surfaces and buffers all implement PreLoad (14 methods or more). */
    if (!object || !object->cls || object->cls->count >= 10) return 0;
    if (!storage || index >= 0x100000u) return 0;
    uint32_t slot = storage + index * 8u;
    if (slot < storage || !void_vm_readable(slot, 8)) return 0;
    if (MEM32(slot + 4) != guest) return 0;
    MEM32(slot + 4) = 0;
    return 1;
}

static void com_unbind_nop(void) {}

int void_com_unbind_selftest(void)
{
    static void_fn short_methods[6];
    static void_fn long_methods[22];
    static void_com_class short_class = { "IDirect3DStateBlock9", 6, short_methods, 0 };
    static void_com_class long_class = { "IDirect3DTexture9", 22, long_methods, 0 };
    static int filled;
    if (!filled) {
        for (int i = 0; i < 6; ++i) short_methods[i] = com_unbind_nop;
        for (int i = 0; i < 22; ++i) long_methods[i] = com_unbind_nop;
        filled = 1;
    }
    void_com_object *sb = (void_com_object *)calloc(1, sizeof *sb);
    void_com_object *tex = (void_com_object *)calloc(1, sizeof *tex);
    if (!sb || !tex) { free(sb); free(tex); return 1; }
    uint32_t guest = void_com_wrap(sb, &short_class, 0);
    uint32_t texture = void_com_wrap(tex, &long_class, 0);
    uint32_t storage = void_galloc(16);
    if (!guest || !texture || !storage) return 2;
    MEM32(storage) = 0x11111111u;
    MEM32(storage + 4) = guest;
    MEM32(storage + 8) = 0x33333333u;
    MEM32(storage + 12) = texture;
    if (void_com_unbind_nonresource(guest, storage, 1)) return 3;
    if (MEM32(storage + 4) != guest || MEM32(storage + 12) != texture) return 4;
    /* A real texture implements PreLoad. The same slot must stay put. */
    MEM32(storage + 4) = texture;
    if (void_com_unbind_nonresource(texture, storage, 0)) return 5;
    if (MEM32(storage + 4) != texture) return 6;
    MEM32(storage + 4) = guest;
    if (!void_com_unbind_nonresource(guest, storage, 0)) return 7;
    if (MEM32(storage + 4) != 0 || MEM32(storage) != 0x11111111u) return 8;
    if (MEM32(storage + 12) != texture) return 9;
    if (sb->refs != 1 || sb->guest != guest || !void_com_lookup(guest)) return 12;
    int count = 0;
    const char *name = void_com_class_name(guest, &count);
    if (!name || strcmp(name, "IDirect3DStateBlock9") != 0 || count != 6) return 10;
    void_com_release(sb);
    void_com_release(tex);
    void_gfree(storage);
    if (void_com_lookup(guest)) return 11;
    void_log("[selftest] non-resource texture slot clear PASS");
    return 0;
}

void *void_com_host(uint32_t guest)
{
    _Atomic uint64_t *slot = &com_recent[(guest >> 3) & (COM_RECENT - 1u)];
    uint64_t seen = atomic_load_explicit(slot, memory_order_relaxed);
    if (guest && (uint32_t)(seen >> 32) == guest) {
        void *object = objects[(uint32_t)seen & (MAX_OBJECTS - 1)];
        if (object && ((void_com_object *)object)->guest == guest) return object;
    }
    if (!guest || !void_vm_readable(guest, 8)) void_lift_trap(g_cur_func, "COM call on an invalid object");
    uint32_t index = MEM32(guest + 4);
    void *object = index && index < MAX_OBJECTS ? objects[index] : NULL;
    if (!object || ((void_com_object *)object)->guest != guest) void_lift_trap(g_cur_func, "COM call on a released object");
    atomic_store_explicit(slot, (uint64_t)guest << 32 | index, memory_order_relaxed);
    return object;
}

uint32_t void_com_addref(void_com_object *object) { return (uint32_t)++object->refs; }

uint32_t void_com_release(void_com_object *object)
{
    /* refs == 0 is a parked texture (a level is still held) or a texture
     * level the container owns. refs < 0 is the surface tombstone. A second
     * Release must not free the guest header again. */
    if (!object || object->refs <= 0) return 0;
    int refs = --object->refs;
    if (refs > 0) return (uint32_t)refs;
    uint32_t guest = object->guest;
    pthread_mutex_lock(&com_lock);
    objects[MEM32(guest + 4)] = NULL;
    pthread_mutex_unlock(&com_lock);
    MEM32(guest) = 0;
    MEM32(guest + 4) = 0;
    void_gfree(guest);
    if (object->destroy) object->destroy(object);
    else free(object);
    return 0;
}

int void_guid_equal(uint32_t guid_va, const uint8_t guid[16])
{
    return guid_va && !memcmp(GPTR(guid_va), guid, 16);
}

void void_guid_format(uint32_t g, char out[40])
{
    if (!g) { strcpy(out, "(null)"); return; }
    snprintf(out, 40, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", MEM32(g), MEM16(g + 4), MEM16(g + 6),
        MEM8(g + 8), MEM8(g + 9), MEM8(g + 10), MEM8(g + 11), MEM8(g + 12), MEM8(g + 13), MEM8(g + 14), MEM8(g + 15));
}
