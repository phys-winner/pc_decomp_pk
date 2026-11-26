/* Shared PE resource lookup, adapted from the existing host's type/name/language walk. */
#include "host.h"
#include <string.h>
#include <wctype.h>

enum { RESOURCE_DATA_NOT_FOUND = 1812, RESOURCE_TYPE_NOT_FOUND = 1813,
       RESOURCE_NAME_NOT_FOUND = 1814, RESOURCE_LANG_NOT_FOUND = 1815 };

typedef struct { uint32_t base, image_size, root, size; } resource_image;
typedef struct { uint32_t value, length; int named, wide; } resource_key;

static int resource_range(const resource_image *image, uint32_t offset, uint32_t size)
{
    return offset <= image->size && size <= image->size - offset &&
           void_vm_readable(image->root + offset, size);
}

static int resource_image_open(uint32_t module, resource_image *image)
{
    uint32_t base = module ? module : void_module_exe_base();
    if (!base || !void_module_path(base)) { void_set_last_error(ERROR_INVALID_HANDLE_); return 0; }
    if (!void_vm_readable(base, 64) || MEM16(base) != 0x5A4D) goto invalid;
    uint32_t nt_offset = MEM32(base + 0x3C);
    if ((uint64_t)base + nt_offset + 0x90 > 0x100000000ull ||
        !void_vm_readable(base + nt_offset, 0x90)) goto invalid;
    uint32_t nt = base + nt_offset, size = MEM32(nt + 0x50);
    if (MEM32(nt) != 0x4550 || MEM16(nt + 0x18) != 0x10B || MEM16(nt + 0x14) < 0x78 ||
        MEM32(nt + 0x74) < 3 || size < 0x90 || nt_offset > size - 0x90 ||
        (uint64_t)base + size > 0x100000000ull) goto invalid;
    uint32_t rva = MEM32(nt + 0x88), span = MEM32(nt + 0x8C);
    if (!rva || span < 16 || rva > size || span > size - rva ||
        !void_vm_readable(base + rva, span)) goto invalid;
    *image = (resource_image){base, size, base + rva, span};
    return 1;
invalid:
    void_set_last_error(RESOURCE_DATA_NOT_FOUND);
    return 0;
}

static uint16_t resource_character(uint32_t address, uint32_t index, int wide)
{
    return wide ? MEM16(address + 2u * index) : void_ansi_to_u16(MEM8(address + index));
}

static int resource_key_read(uint32_t value, int wide, resource_key *key)
{
    *key = (resource_key){value, 0, value >= 0x10000u, wide};
    if (!key->named) return 1;
    uint32_t width = wide ? 2 : 1;
    for (;;) {
        uint64_t address = (uint64_t)value + (uint64_t)width * key->length;
        if (key->length > 65535 || address + width > 0x100000000ull ||
            !void_vm_readable((uint32_t)address, width)) goto invalid;
        if (!resource_character(value, key->length, wide)) break;
        ++key->length;
    }
    if (key->length && resource_character(value, 0, wide) == '#') {
        uint32_t id = 0;
        if (key->length == 1) goto invalid;
        for (uint32_t i = 1; i < key->length; ++i) {
            uint16_t c = resource_character(value, i, wide);
            if (c < '0' || c > '9' || id > (65535u - (c - '0')) / 10u) goto invalid;
            id = id * 10u + c - '0';
        }
        key->named = 0;
        key->value = id;
    }
    return 1;
invalid:
    void_set_last_error(ERROR_INVALID_PARAMETER_);
    return 0;
}

static int resource_matches(const resource_image *image, uint32_t name, const resource_key *key)
{
    if (!(name & 0x80000000u)) return !key->named && name == key->value;
    uint32_t offset = name & 0x7FFFFFFFu;
    if (!resource_range(image, offset, 2)) return -1;
    uint32_t length = MEM16(image->root + offset);
    if (!resource_range(image, offset + 2, 2u * length)) return -1;
    if (!key->named || length != key->length) return 0;
    for (uint32_t i = 0; i < length; ++i)
        if (towupper(MEM16(image->root + offset + 2 + 2 * i)) !=
            towupper(resource_character(key->value, i, key->wide))) return 0;
    return 1;
}

static int resource_data(const resource_image *image, uint32_t entry, uint32_t *data, uint32_t *size)
{
    if (entry < image->root || !resource_range(image, entry - image->root, 16)) goto invalid;
    uint32_t rva = MEM32(entry), length = MEM32(entry + 4);
    if (rva >= image->image_size || length > image->image_size - rva || MEM32(entry + 12) ||
        !void_vm_readable(image->base + rva, length ? length : 1)) goto invalid;
    if (data) *data = image->base + rva;
    if (size) *size = length;
    return 1;
invalid:
    void_set_last_error(RESOURCE_DATA_NOT_FOUND);
    return 0;
}

static uint32_t resource_entry(uint32_t module, uint32_t type, uint32_t name, int wide)
{
    resource_image image;
    resource_key keys[2];
    if (!resource_image_open(module, &image) || !resource_key_read(type, wide, &keys[0]) ||
        !resource_key_read(name, wide, &keys[1])) return 0;
    uint32_t directory = 0;
    for (unsigned level = 0; level < 3; ++level) {
        if (!resource_range(&image, directory, 16)) goto invalid;
        uint32_t count = MEM16(image.root + directory + 12) + MEM16(image.root + directory + 14);
        if (!resource_range(&image, directory + 16, count * 8u)) goto invalid;
        uint32_t selected = 0;
        int found = 0, preference = -1;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t entry = image.root + directory + 16 + 8 * i;
            uint32_t id = MEM32(entry), target = MEM32(entry + 4);
            int matches = level < 2 ? resource_matches(&image, id, &keys[level]) : 1;
            if (matches < 0) goto invalid;
            if (!matches) continue;
            if (level < 2) { selected = target; found = 1; break; }
            if (id & 0xFFFF0000u) goto invalid;
            /* Host locale is ru-RU; neutral, host language, English, then available data. */
            int rank = id == 0 ? 3 : id == 0x0419 ? 2 : id == 0x0409 ? 1 : 0;
            if (rank > preference) { selected = target; found = 1; preference = rank; }
        }
        if (!found) { void_set_last_error(level == 0 ? RESOURCE_TYPE_NOT_FOUND :
            level == 1 ? RESOURCE_NAME_NOT_FOUND : RESOURCE_LANG_NOT_FOUND); return 0; }
        if (level < 2) {
            if (!(selected & 0x80000000u)) goto invalid;
            directory = selected & 0x7FFFFFFFu;
        } else {
            if (selected & 0x80000000u || !resource_range(&image, selected, 16)) goto invalid;
            uint32_t entry = image.root + selected;
            return resource_data(&image, entry, NULL, NULL) ? entry : 0;
        }
    }
invalid:
    void_set_last_error(RESOURCE_DATA_NOT_FOUND);
    return 0;
}

WINAPI_EXPORT("kernel32.dll", FindResourceW, 3) { return resource_entry(ARG(0), ARG(2), ARG(1), 1); }
WINAPI_EXPORT("kernel32.dll", FindResourceA, 3) { return resource_entry(ARG(0), ARG(2), ARG(1), 0); }

/* EnumResourceLanguages is (module, type, name, callback, param). Type comes
 * before name, the opposite of FindResource. The callback is stdcall with five
 * arguments and stops the walk by returning zero. */
static int resource_select(const resource_image *image, uint32_t directory, const resource_key *key, uint32_t *target)
{
    if (!resource_range(image, directory, 16)) return -1;
    uint32_t count = (uint32_t)MEM16(image->root + directory + 12) + MEM16(image->root + directory + 14);
    if (!resource_range(image, directory + 16, count * 8u)) return -1;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t entry = image->root + directory + 16 + 8 * i;
        int matches = resource_matches(image, MEM32(entry), key);
        if (matches < 0) return -1;
        if (!matches) continue;
        *target = MEM32(entry + 4);
        return 1;
    }
    return 0;
}

static uint32_t enum_resource_languages(uint32_t module, uint32_t type, uint32_t name, uint32_t proc, uint32_t param, int wide)
{
    if (!proc) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    resource_image image;
    resource_key keys[2];
    if (!resource_image_open(module, &image) || !resource_key_read(type, wide, &keys[0]) ||
        !resource_key_read(name, wide, &keys[1])) return 0;
    uint32_t target = 0;
    int found = resource_select(&image, 0, &keys[0], &target);
    if (found < 0) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
    if (!found) { void_set_last_error(RESOURCE_TYPE_NOT_FOUND); return 0; }
    if (!(target & 0x80000000u)) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
    found = resource_select(&image, target & 0x7FFFFFFFu, &keys[1], &target);
    if (found < 0) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
    if (!found) { void_set_last_error(RESOURCE_NAME_NOT_FOUND); return 0; }
    if (!(target & 0x80000000u)) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
    uint32_t directory = target & 0x7FFFFFFFu;
    if (!resource_range(&image, directory, 16)) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
    uint32_t count = (uint32_t)MEM16(image.root + directory + 12) + MEM16(image.root + directory + 14);
    if (!count) { void_set_last_error(RESOURCE_LANG_NOT_FOUND); return 0; }
    if (!resource_range(&image, directory + 16, count * 8u)) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t entry = image.root + directory + 16 + 8 * i;
        uint32_t id = MEM32(entry);
        if (id & 0xFFFF0000u) { void_set_last_error(RESOURCE_DATA_NOT_FOUND); return 0; }
        uint32_t args[5] = { module, type, name, id & 0xFFFFu, param };
        if (!void_call_guest(proc, 5, args, 1)) return 0;
    }
    return 1;
}

WINAPI_EXPORT("kernel32.dll", EnumResourceLanguagesA, 5)
{
    return enum_resource_languages(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), 0);
}

WINAPI_EXPORT("kernel32.dll", EnumResourceLanguagesW, 5)
{
    return enum_resource_languages(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), 1);
}

WINAPI_EXPORT("kernel32.dll", LoadResource, 2)
{
    resource_image image;
    uint32_t data;
    return resource_image_open(ARG(0), &image) && resource_data(&image, ARG(1), &data, NULL) ? data : 0;
}

WINAPI_EXPORT("kernel32.dll", SizeofResource, 2)
{
    resource_image image;
    uint32_t size;
    return resource_image_open(ARG(0), &image) && resource_data(&image, ARG(1), NULL, &size) ? size : 0;
}

WINAPI_EXPORT("kernel32.dll", LockResource, 1)
{
    if (ARG(0) && void_vm_readable(ARG(0), 1)) return ARG(0);
    void_set_last_error(ERROR_INVALID_HANDLE_);
    return 0;
}

static uint32_t resource_find(uint32_t module, uint32_t type, uint32_t name, uint32_t *size, int wide)
{
    uint32_t entry = resource_entry(module, type, name, wide), data;
    resource_image image;
    if (!entry || !resource_image_open(module, &image) || !resource_data(&image, entry, &data, size)) return 0;
    return data;
}

uint32_t void_resource_find(uint32_t module, uint32_t type, uint32_t name, uint32_t *size)
{
    return resource_find(module, type, name, size, 1);
}

uint32_t void_resource_find_a(uint32_t module, uint32_t type, uint32_t name, uint32_t *size)
{
    return resource_find(module, type, name, size, 0);
}

/* Startup check of the shipped export. The directory is planted in ntdll's
 * header page: RT_VERSION (16), integer name 1, languages 0x0409 then 0x0419.
 * That is the shape Painkiller asks for. The page is restored before return. */
static uint16_t lang_seen[4];
static int lang_seen_count, lang_stop_after, lang_bad_args;
static uint32_t lang_expect_module, lang_expect_type, lang_expect_name;

static void resource_lang_cb(void)
{
    if (ARG(0) != lang_expect_module || ARG(1) != lang_expect_type || ARG(2) != lang_expect_name)
        lang_bad_args = 1;
    uint32_t lang = ARG(3) & 0xFFFFu;
    if (lang_seen_count < 4) lang_seen[lang_seen_count] = (uint16_t)lang;
    lang_seen_count++;
    uint32_t param = ARG(4);
    if (param && void_vm_writable(param, 2)) MEM16(param) = (uint16_t)lang;
    g_eax = (lang_stop_after && lang_seen_count >= lang_stop_after) ? 0u : 1u;
    g_esp += 4u + 20u;
}

static void plant_version_languages(uint32_t base)
{
    uint32_t nt = base + 0x80u;
    uint32_t root = base + 0x200u;
    MEM32(nt + 0x74) = 16;
    MEM32(nt + 0x88) = 0x200;
    MEM32(nt + 0x8C) = 0x80;
    memset(GPTR(root), 0, 0x80);
    MEM16(root + 14) = 1;
    MEM32(root + 16) = 16;
    MEM32(root + 20) = 0x80000020u;
    MEM16(root + 0x20 + 14) = 1;
    MEM32(root + 0x30) = 1;
    MEM32(root + 0x34) = 0x80000040u;
    MEM16(root + 0x40 + 14) = 2;
    MEM32(root + 0x50) = 0x0409;
    MEM32(root + 0x54) = 0x60;
    MEM32(root + 0x58) = 0x0419;
    MEM32(root + 0x5C) = 0x70;
}

int void_resource_lang_selftest(void)
{
    const void_shim *shim = void_shim_find("kernel32.dll", "EnumResourceLanguagesA", 0);
    const void_shim *wide = void_shim_find("kernel32.dll", "EnumResourceLanguagesW", 0);
    uint32_t ntdll = void_module_handle("ntdll.dll");
    uint32_t slot = void_galloc(4);
    if (!shim || !wide || !ntdll || !slot || !void_vm_readable(ntdll, 0x280)) return 1;
    uint8_t saved[0x280];
    memcpy(saved, GPTR(ntdll), sizeof saved);
    uint32_t proc = void_thunk(shim->fn, shim->name);
    uint32_t proc_w = void_thunk(wide->fn, wide->name);
    uint32_t cb = void_thunk(resource_lang_cb, "enum lang selftest");
    lang_expect_module = ntdll;
    lang_expect_type = 16;
    lang_expect_name = 1;
    int code = 0;
    uint32_t args[5] = { 1, 16, 1, cb, slot };
    lang_seen_count = 0;
    lang_stop_after = 0;
    lang_bad_args = 0;
    if (void_call_guest(proc, 5, args, 1) || void_get_last_error() != ERROR_INVALID_HANDLE_ || lang_seen_count)
        code = 2;
    args[3] = 0;
    if (!code && (void_call_guest(proc, 5, args, 1) || void_get_last_error() != ERROR_INVALID_PARAMETER_))
        code = 3;
    plant_version_languages(ntdll);
    MEM16(slot) = 0;
    lang_seen_count = 0;
    args[0] = ntdll;
    args[3] = cb;
    uint32_t listed = code ? 0 : void_call_guest(proc, 5, args, 1);
    if (!code && (listed != 1 || lang_seen_count != 2 || lang_seen[0] != 0x0409 || lang_seen[1] != 0x0419 ||
                  MEM16(slot) != 0x0419 || lang_bad_args))
        code = 4;
    lang_seen_count = 0;
    lang_stop_after = 1;
    lang_bad_args = 0;
    MEM16(slot) = 0;
    if (!code && (void_call_guest(proc, 5, args, 1) || lang_seen_count != 1 || lang_seen[0] != 0x0409 ||
                  MEM16(slot) != 0x0409 || lang_bad_args))
        code = 5;
    lang_seen_count = 0;
    lang_stop_after = 0;
    args[2] = 2;
    if (!code && (void_call_guest(proc, 5, args, 1) || void_get_last_error() != RESOURCE_NAME_NOT_FOUND || lang_seen_count))
        code = 6;
    args[2] = 1;
    lang_seen_count = 0;
    lang_bad_args = 0;
    MEM16(slot) = 0;
    if (!code && (void_call_guest(proc_w, 5, args, 1) != 1 || lang_seen_count != 2 || lang_seen[0] != 0x0409 ||
                  lang_seen[1] != 0x0419 || lang_bad_args))
        code = 7;
    memcpy(GPTR(ntdll), saved, sizeof saved);
    void_gfree(slot);
    /* Painkiller's frame window loads menu 128 from the exe. The template
     * header is version 0 and the item offset is 16. */
    const void_shim *menu_shim = void_shim_find("user32.dll", "LoadMenuA", 0);
    uint32_t exe = void_module_exe_base();
    if (!code && (!menu_shim || !exe)) code = 8;
    if (!code) {
        uint32_t menu_va = void_thunk(menu_shim->fn, menu_shim->name);
        uint32_t menu_args[2] = { exe, 128 };
        uint32_t menu = void_call_guest(menu_va, 2, menu_args, 1);
        menu_args[1] = 99999;
        uint32_t missing = void_call_guest(menu_va, 2, menu_args, 1);
        /* Standard menu template: version 0, item offset 0, first item MF_POPUP. */
        int menu_ok = menu && !missing && void_vm_readable(menu, 6) &&
            MEM16(menu) == 0 && MEM16(menu + 2) == 0 && MEM16(menu + 4) == 0x0010;
        if (!menu_ok) {
            void_log("[selftest] LoadMenuA menu=%08X missing=%08X ver=%u off=%u opt=%04X",
                menu, missing, menu && void_vm_readable(menu, 6) ? MEM16(menu) : 0xFFFFu,
                menu && void_vm_readable(menu, 6) ? MEM16(menu + 2) : 0xFFFFu,
                menu && void_vm_readable(menu, 6) ? MEM16(menu + 4) : 0xFFFFu);
            code = 8;
        }
    }
    if (code) {
        void_log("[selftest] EnumResourceLanguages FAIL %d seen=%d first=%04X second=%04X bad_args=%d",
            code, lang_seen_count, lang_seen_count > 0 ? lang_seen[0] : 0,
            lang_seen_count > 1 ? lang_seen[1] : 0, lang_bad_args);
        return code;
    }
    void_log("[selftest] EnumResourceLanguagesA/W version languages 0409,0419 PASS");
    return 0;
}
