/* PMENU Lua C-function adapters. Included by core.c after the dispatch helpers.
 * Registration pairs: Engine.dll 102B2590..102B2668. These entry points are
 * called indirectly by luaD_precall (1014E980), so dispatch replacement also
 * covers calls from mods without changing generated direct calls.
 */
#ifndef PK_MENU_SAFETY_H
#define PK_MENU_SAFETY_H

typedef struct {
    uint32_t va, strings;
    const char *name;
    void_fn original;
} pk_menu_safe_entry;

static pk_menu_safe_entry pk_menu_safe_entries[] = {
    {0x10075A40u, 6, "AddTextButton", NULL},
    {0x10075C90u, 6, "AddCheckbox", NULL},
    {0x10075F00u, 6, "AddTextButtonEx", NULL},
    {0x100761E0u, 6, "AddSlider", NULL},
    {0x10078500u, 2, "AddStaticText", NULL},
    {0x10079750u, 2, "SetItemText", NULL},
    {0x100798C0u, 2, "SetItemDesc", NULL},
    {0x100764C0u, 63, "AddKeyControl", NULL},
    {0x10076A20u, 2, "AddSimpleKeyConf", NULL},
    {0x10076C80u, 6, "AddScroller", NULL},
    {0x10076ED0u, 22, "AddTextEdit", NULL},
    {0x100771C0u, 6, "AddSliderImage", NULL},
    {0x100774A0u, 6, "AddServerList", NULL},
    {0x10077720u, 22, "AddNumEdit", NULL},
    {0x10077A10u, 22, "AddPassword", NULL},
    {0x10078270u, 6, "AddNumRange", NULL},
    /* Verified in functions_0017/0018: GetString(index, NULL) feeds the
     * non-null string constructor. ImageButtonEx arg 4 is numeric; KeyControl
     * args 7-8 have string defaults and retain their fallback semantics. */
    {0x100786D0u, 63, "AddImageButton", NULL},
    {0x100794F0u, 7, "AddImageButtonEx", NULL},
    {0x10079050u, 7, "AddColorPicker", NULL},
    {0x100792A0u, 7, "AddCharPicker", NULL},
    {0x1007BBD0u, 3, "AddItemToList", NULL},
    {0x1007BD50u, 63, "AddSaveGameToList", NULL},
    {0x10079DE0u, 10, "SetItemFonts", NULL},
    {0x1007A000u, 6, "SetItemFontsTex", NULL},
    {0x1007AC50u, 6, "SetItemSounds", NULL},
};

static void pk_menu_safe_call(unsigned index)
{
    pk_menu_safe_entry *entry = &pk_menu_safe_entries[index];
    uint32_t L = MEM32(g_esp + 4), base = MEM32(L + 12), top = MEM32(L + 8);
    unsigned invalid = 0;
    for (unsigned arg = 1; arg <= 6; ++arg) {
        uint32_t slot = base + 16 * (arg - 1);
        if (!(entry->strings & (1u << (arg - 1)))) continue;
        /* lua_tolstring accepts strings and numbers, and returns NULL for all
         * other types. Keep numeric conversion in the lifted implementation. */
        if (slot >= top || (MEM32(slot) != 3 && MEM32(slot) != 4))
            invalid |= 1u << (arg - 1);
    }
    if (invalid) {
        void_regs saved;
        void_regs_save(&saved);
        /* luaS_newlstr(L, "", 0), cdecl -> TString*. The returned object is
         * rooted below before any further guest call can collect it. */
        static uint32_t empty_chars;
        if (!empty_chars) empty_chars = void_gstrdup("");
        if (!empty_chars) void_fatal("PMENU empty string allocation failed");
        uint32_t args[3] = {L, empty_chars, 0};
        uint32_t empty = void_call_guest(0x10157D90u, 3, args, 0);
        void_regs_load(&saved);
        base = MEM32(L + 12);
        top = MEM32(L + 8);
        for (unsigned arg = 1; arg <= 6; ++arg) {
            if (!(invalid & (1u << (arg - 1)))) continue;
            uint32_t slot = base + 16 * (arg - 1);
            /* Lua reserves LUA_MINSTACK=20 slots for each C function in
             * 1014E980. At most six arguments are needed here. Fill any
             * missing intervening arguments with nil, as lua_settop does. */
            while (top <= slot) {
                memset(GPTR(top), 0, 16);
                top += 16;
            }
            MEM32(slot) = 4;       /* LUA_TSTRING */
            MEM32(slot + 8) = empty;
        }
        MEM32(L + 8) = top;
        void_log("[pk] PMENU.%s: NULL text arguments mask=%X -> empty string", entry->name, invalid);
    }
    /* No extra guest return slot: the original consumes the incoming cdecl
     * return address itself. Its registers, flags and stack ABI stay intact.
     * Lua owns these argument slots and discards them when this callback ends. */
    entry->original();
}

#define PK_MENU_SAFE_WRAPPER(n) static void pk_menu_safe_##n(void) { pk_menu_safe_call(n); }
PK_MENU_SAFE_WRAPPER(0)
PK_MENU_SAFE_WRAPPER(1)
PK_MENU_SAFE_WRAPPER(2)
PK_MENU_SAFE_WRAPPER(3)
PK_MENU_SAFE_WRAPPER(4)
PK_MENU_SAFE_WRAPPER(5)
PK_MENU_SAFE_WRAPPER(6)
PK_MENU_SAFE_WRAPPER(7)
PK_MENU_SAFE_WRAPPER(8)
PK_MENU_SAFE_WRAPPER(9)
PK_MENU_SAFE_WRAPPER(10)
PK_MENU_SAFE_WRAPPER(11)
PK_MENU_SAFE_WRAPPER(12)
PK_MENU_SAFE_WRAPPER(13)
PK_MENU_SAFE_WRAPPER(14)
PK_MENU_SAFE_WRAPPER(15)
PK_MENU_SAFE_WRAPPER(16)
PK_MENU_SAFE_WRAPPER(17)
PK_MENU_SAFE_WRAPPER(18)
PK_MENU_SAFE_WRAPPER(19)
PK_MENU_SAFE_WRAPPER(20)
PK_MENU_SAFE_WRAPPER(21)
PK_MENU_SAFE_WRAPPER(22)
PK_MENU_SAFE_WRAPPER(23)
PK_MENU_SAFE_WRAPPER(24)
#undef PK_MENU_SAFE_WRAPPER

/* PMENU.AddServerToList uses the server browser of the open list (item +360). The engine
 * creates none while the master reports the game as unavailable (GEngine +380), and the
 * browser's functions do not check for NULL. */
static void_fn pk_add_server_original;
static void pk_add_server_to_list(void)
{
    uint32_t engine = MEM32(0x14FEBE68u);
    if (!engine || !MEM8(engine + 380u)) {
        void_log("[port] server list: no server browser, server not added");
        g_eax = 0;
        g_esp += 4;
        return;
    }
    void_log("[port] server list: asking a known server directly");
    pk_add_server_original();
}

static void pk_menu_safety_install(void)
{
    static void_fn wrappers[] = {pk_menu_safe_0, pk_menu_safe_1, pk_menu_safe_2,
        pk_menu_safe_3, pk_menu_safe_4, pk_menu_safe_5, pk_menu_safe_6, pk_menu_safe_7,
        pk_menu_safe_8, pk_menu_safe_9, pk_menu_safe_10, pk_menu_safe_11,
        pk_menu_safe_12, pk_menu_safe_13, pk_menu_safe_14, pk_menu_safe_15,
        pk_menu_safe_16, pk_menu_safe_17, pk_menu_safe_18, pk_menu_safe_19,
        pk_menu_safe_20, pk_menu_safe_21, pk_menu_safe_22, pk_menu_safe_23, pk_menu_safe_24};
    for (unsigned i = 0; i < sizeof wrappers / sizeof *wrappers; ++i) {
        pk_menu_safe_entry *entry = &pk_menu_safe_entries[i];
        if (entry->original) continue;
        entry->original = void_dispatch_find(entry->va);
        if (entry->original) void_dispatch_add(entry->va, wrappers[i]);
    }
    if (!pk_add_server_original) {
        pk_add_server_original = void_dispatch_find(0x1007E3B0u);
        if (pk_add_server_original) void_dispatch_add(0x1007E3B0u, pk_add_server_to_list);
    }
}
#endif
