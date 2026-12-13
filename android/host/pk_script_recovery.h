/* Included by core.c. Engine.dll Lua 5.0.2; all guest entry points are cdecl.
 * The build adapter wraps lua_call and luaD_throw, including direct calls.
 * Never return from luaD_throw: luaD_pcall owns the unwind and Lua cleanup.
 */

/* Recovery rationale (Engine.dll 1.64, Lua 5.0.2):
 * Script::Call 10147300 (Game_Tick2 caller 1001C711, Render 100B4146) and
 * overload 10146900 enter lua_call 101485F0 without errorJmp/errfunc.
 * luaD_throw 1014E450 invokes panic 10147520 then unconditionally exit(1)
 * at 1014E47E when errorJmp is NULL, even after MessageBox returns Ignore.
 * Game:Init instead uses DoString/lua_pcall and retains its protected policy,
 * including fatal incompatible-version exit 65 in user32.c.
 *
 * The build rewrite in tools/script_recovery.py wraps direct lua_call and
 * throw entries. Only unprotected calls gain luaD_pcall 1014F010, using f_call
 * 10148610 and oldtop relative to L->stack. Lua owns upvalue closure, stack,
 * ci/base/nCcalls/allowhook/errfunc cleanup; failure supplies requested nils
 * (zero values for MULTRET), restores host GPR/x87 state. Existing pcall and
 * coroutine owners retain their paths. Do not return from throw or jump to
 * a tick: either would resume invalid frames or skip Lua cleanup.
 * Panic runs before unwind to preserve traceback, guarded against recursion;
 * its GC threshold is restored even if reporting throws. OOM/report errors
 * use host reporting; table errors never invoke tostring. First errors use
 * the original reporter, duplicates count every 1000, with 64 fixed buckets
 * plus overflow, capped 8192-byte hashing and existing 16 MiB log rotation.
 * ShowWindow minimize during reporting is suppressed to avoid zero geometry.
 * rawrunprotected 1014E490 releases its MSVC jump context on both epilogues
 * (ebp-0x44) so successful calls cannot exhaust the host's 256 slots.
 *
 * tests/test_script_recovery.py exercises actual lifted pcall/throw/upvalue
 * cleanup, host jumps, nested owners, relocation, OOM, reporting failure,
 * 10000 repeated/distinct errors and 600 stack positions at O0/O2. Lua body,
 * allocator, SEH unwind imports and panic UI are fixtures. Success adds one
 * setjmp and saved Lua state, no allocation/hash/logging. PC timings do not
 * establish Android cost; hardware FPS comparison is required. Recovery does
 * not roll back partially executed game initialization or repair mod state.
 * True allocator OOM, real finalizer execution and the original Windows run
 * are not established by those fixtures.
 */
#ifndef PK_SCRIPT_RECOVERY_H
#define PK_SCRIPT_RECOVERY_H

typedef struct pk_script_boundary {
    struct pk_script_boundary *previous;
    uint32_t L;
    unsigned reported;
    uint32_t report_gc_threshold;
} pk_script_boundary;
static __thread pk_script_boundary *pk_script_active;
__thread unsigned pk_script_reporting;

/* Fixed storage, no guest allocations (also usable for LUA_ERRMEM). After
 * 64 distinct messages, unknown messages share an overflow counter. A mod
 * generating a different message each tick cannot defeat the output bound. */
static struct { uint64_t hash, repeats; } pk_script_messages[64];
static unsigned pk_script_message_count;
static uint64_t pk_script_overflow;

static void pk_script_fallback(uint32_t status)
{
    const char *message = status == 4 ? "Lua out of memory" : "Lua error in error handler";
    void_log("[script] %s; abandoning engine script call", message);
    char *path = void_path_to_host("script_error.log");
    FILE *file = path ? fopen(path, "w") : NULL;
    if (file) { fprintf(file, "%s\n", message); fclose(file); }
    free(path);
}

static int pk_script_first(uint32_t L, uint32_t status)
{
    uint32_t slot = MEM32(L + 8) - 16, type = MEM32(slot);
    uint64_t hash = (UINT64_C(14695981039346656037) ^ status) * UINT64_C(1099511628211);
    hash = (hash ^ type) * UINT64_C(1099511628211);
    if (type == 4) {
        uint32_t str = MEM32(slot + 8), len = MEM32(str + 12);
        hash = (hash ^ len) * UINT64_C(1099511628211);
        if (len > 8192) len = 8192;
        for (uint32_t i = 0; i < len; ++i)
            hash = (hash ^ MEM8(str + 16 + i)) * UINT64_C(1099511628211);
    }
    for (unsigned i = 0; i < pk_script_message_count; ++i) {
        if (pk_script_messages[i].hash != hash) continue;
        uint64_t repeats = ++pk_script_messages[i].repeats;
        if (repeats % 1000 == 0)
            void_log("[script] error %016llx: %llu repeats suppressed", (unsigned long long)hash,
                     (unsigned long long)repeats);
        return 0;
    }
    if (pk_script_message_count < 64) {
        pk_script_messages[pk_script_message_count++].hash = hash;
        return 1;
    }
    if (++pk_script_overflow % 1000 == 1)
        void_log("[script] distinct-error limit reached: %llu further errors suppressed",
                 (unsigned long long)pk_script_overflow);
    return 0;
}

/* Called before the original luaD_throw, while the failing frames still
 * exist. Only our outer rawrunprotected frame has previous == NULL. A Lua
 * pcall/coroutine owns its nested errors and must retain its old behavior. */
void pk_script_before_throw(void)
{
    uint32_t L = MEM32(g_esp + 4), status = MEM32(g_esp + 8), jump = MEM32(L + 0x58);
    pk_script_boundary *boundary = pk_script_active;
    if (!boundary || boundary->L != L || boundary->reported || !jump || MEM32(jump)) return;
    boundary->reported = 2;
    if (!pk_script_first(L, status)) return;
    if (status == 4 || status == 5) {
        /* LUA_ERRMEM / LUA_ERRERR: don't try to allocate a Lua traceback. */
        pk_script_fallback(status);
        return;
    }
    void_regs saved;
    void_regs_save(&saved);
    uint32_t top_offset = MEM32(L + 8) - MEM32(L + 0x1C);
    uint32_t global = MEM32(L + 0x10), panic = MEM32(global + 0x28);
    boundary->report_gc_threshold = MEM32(global + 0x20);
    boundary->reported = 1; /* in progress: reporter failure unwinds to our pcall */
    MEM32(global + 0x20) = UINT32_MAX; /* don't start another GC inside a failing __gc */
    ++pk_script_reporting;
    if (panic) void_call_guest(panic, 1, &L, 0);
    --pk_script_reporting;
    /* Panic's DoString normally restores top. Keep the error object rooted
     * throughout reporting and don't retain any temporary reporting values. */
    MEM32(L + 8) = MEM32(L + 0x1C) + top_offset;
    MEM32(global + 0x20) = boundary->report_gc_threshold;
    boundary->reported = 2;
    void_regs_load(&saved);
}

/* Return 0 to use the original lua_call for every already-protected call.
 * The success path allocates no objects and does no logging/hashing. It adds
 * precisely one engine rawrunprotected/setjmp, plus a small guest call frame. */
int pk_script_call(void)
{
    uint32_t entry = g_esp, L = MEM32(entry + 4);
    if (MEM32(L + 0x58)) return 0;
    uint32_t nargs = MEM32(entry + 8), results = MEM32(entry + 12);
    uint32_t func = MEM32(L + 8) - 16 * (nargs + 1);
    uint32_t oldtop = func - MEM32(L + 0x1C);
    int fp_top = g_fp_top;
#ifdef RECOMP_X87_WINDOW
    int fp_sp = g_fp_sp;
#endif
    unsigned reporting = pk_script_reporting;
    pk_script_boundary boundary = {pk_script_active, L, 0, 0};
    pk_script_active = &boundary;
    /* struct CallS { StkId func; int nresults; }, consumed by f_call.
     * Keep it on the guest C stack; Lua may reallocate its value stack. */
    g_esp -= 8;
    MEM32(g_esp) = func;
    MEM32(g_esp + 4) = results;
    uint32_t args[5] = {L, 0x10148610u, g_esp, oldtop, 0};
    uint32_t status = void_call_guest(0x1014F010u, 5, args, 0);
    pk_script_active = boundary.previous;
    pk_script_reporting = reporting;
    if (status) {
        if (boundary.reported == 1) {
            MEM32(MEM32(L + 0x10) + 0x20) = boundary.report_gc_threshold;
            pk_script_fallback(status);
        }
        /* luaD_pcall already closed upvalues, restored ci/base/nCcalls/hooks,
         * restored the stack limit, and left one error at oldtop. nil results
         * replace that error, matching luaD_poscall with no returned values.
         * Like lua_call, the caller must reserve its requested result slots. */
        uint32_t top = MEM32(L + 0x1C) + oldtop;
        uint32_t count = (int32_t)results < 0 ? 0 : results;
        for (uint32_t i = 0; i < count; ++i) MEM32(top + 16 * i) = 0;
        MEM32(L + 8) = top + 16 * count;
        g_fp_top = fp_top;
#ifdef RECOMP_X87_WINDOW
        g_fp_sp = fp_sp;
#endif
    }
    g_esp = entry + 4;  /* cdecl: consume only the incoming return address */
    return 1;
}
#endif
