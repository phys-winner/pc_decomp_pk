/* Thread hooks MFC installs around CreateWindow. A zero WH_CBT handle makes
 * AfxHookWindowCreate throw CMemoryException, so the install has to succeed
 * and CreateWindow has to deliver HCBT_CREATEWND to that procedure. */
#include "host.h"

#define MAX_HOOKS 8
#define WH_CBT_ 5u
#define HCBT_CREATEWND_ 3u

typedef struct {
    int live;
    uint32_t handle, id, proc, module, thread;
} guest_hook;

static guest_hook hooks[MAX_HOOKS];
static uint32_t next_hook = 1;

static uint32_t install_hook(void)
{
    uint32_t proc = ARG(1);
    if (!proc) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    guest_hook *slot = NULL;
    for (int i = 0; i < MAX_HOOKS; ++i) if (!hooks[i].live) { slot = &hooks[i]; break; }
    if (!slot) { void_set_last_error(ERROR_NOT_SUPPORTED_); return 0; }
    slot->live = 1;
    slot->handle = 0x00060000u + next_hook++;
    slot->id = ARG(0);
    slot->proc = proc;
    slot->module = ARG(2);
    slot->thread = ARG(3);
    return slot->handle;
}

WINAPI_EXPORT("user32.dll", SetWindowsHookExA, 4) { return install_hook(); }
WINAPI_EXPORT("user32.dll", SetWindowsHookExW, 4) { return install_hook(); }

static guest_hook *find_hook(uint32_t handle)
{
    for (int i = 0; i < MAX_HOOKS; ++i) if (hooks[i].live && hooks[i].handle == handle) return &hooks[i];
    return NULL;
}

WINAPI_EXPORT("user32.dll", UnhookWindowsHookEx, 1)
{
    guest_hook *hook = find_hook(ARG(0));
    if (!hook) { void_set_last_error(1404); return 0; } /* ERROR_INVALID_HOOK_HANDLE */
    hook->live = 0;
    return 1;
}

/* Nonzero means a hook rejected the event. hook id is WH_*, ncode is the
 * code the procedure sees (HCBT_CREATEWND, not WH_CBT). */
int void_hook_notify(uint32_t id, uint32_t ncode, uint32_t wparam, uint32_t lparam)
{
    uint32_t tid = void_thread_id();
    for (int i = MAX_HOOKS - 1; i >= 0; --i) {
        guest_hook *hook = &hooks[i];
        if (!hook->live || hook->id != id) continue;
        if (hook->thread && hook->thread != tid) continue;
        uint32_t proc = hook->proc;
        uint32_t args[3] = { ncode, wparam, lparam };
        if (void_call_guest(proc, 3, args, 1)) return 1;
    }
    return 0;
}

static int hook_hits;
static uint32_t hook_ncode, hook_wparam;

static void hook_selftest_proc(void)
{
    hook_hits++;
    hook_ncode = ARG(0);
    hook_wparam = ARG(1);
    g_eax = 0;
    g_esp += 4u + 12u;
}

int void_hook_selftest(void)
{
    const void_shim *set_shim = void_shim_find("user32.dll", "SetWindowsHookExA", 0);
    const void_shim *unhook_shim = void_shim_find("user32.dll", "UnhookWindowsHookEx", 0);
    if (!set_shim || !unhook_shim) return 1;
    uint32_t set_va = void_thunk(set_shim->fn, set_shim->name);
    uint32_t unhook_va = void_thunk(unhook_shim->fn, unhook_shim->name);
    uint32_t proc = void_thunk(hook_selftest_proc, "cbt selftest");
    uint32_t args[4] = { WH_CBT_, proc, 0, void_thread_id() };
    uint32_t handle = void_call_guest(set_va, 4, args, 1);
    if (!handle) return 2;
    uint32_t record = void_galloc(8);
    if (!record) return 3;
    MEM32(record) = 0x111u;
    hook_hits = 0;
    int rejected = void_hook_notify(WH_CBT_, HCBT_CREATEWND_, 0x222u, record);
    int bad = rejected || hook_hits != 1 || hook_ncode != HCBT_CREATEWND_ || hook_wparam != 0x222u || MEM32(record) != 0x111u;
    uint32_t removed = void_call_guest(unhook_va, 1, &handle, 1);
    hook_hits = 0;
    int still = void_hook_notify(WH_CBT_, HCBT_CREATEWND_, 0x222u, record) || hook_hits;
    void_gfree(record);
    if (bad) return 4;
    if (removed != 1 || still) return 5;
    void_log("[selftest] WH_CBT install, HCBT_CREATEWND delivery and unhook PASS");
    return 0;
}

WINAPI_EXPORT("user32.dll", CallNextHookEx, 4)
{
    /* An empty chain returns zero and preserves LastError, including nCode<0. */
    return 0;
}
