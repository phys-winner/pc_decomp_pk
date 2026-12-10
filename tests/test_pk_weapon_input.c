/* Host test of the JNI mailbox and INP readers. Supply jni.h and compile with
 * -Iandroid/runtime -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -lm.
 * The engine pointers and masks share a small RAM image in place of the ARM64 VM. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define RECOMP_TYPES_H
#define VOID_HIDDEN
typedef struct { uint32_t words[4]; } xmm_t;
typedef struct recomp_ehframe recomp_ehframe_t;
static uint32_t g_eax, g_ecx, g_edx;
static uint32_t guest_memory[16384];
#define GPTR(va) ((uint8_t *)guest_memory + ((va) & 65535u))
#define MEM8(va) (*GPTR(va))
#define MEM32(va) (*(uint32_t *)GPTR(va))
#include "../android/host/pk_port.c"

int void_vm_readable(uint32_t va, uint32_t size) { return (va & 65535u) <= 65536u - size; }
void void_log(const char *format, ...) { (void)format; }
void void_input_mouse_move(int x, int y) { assert(0); }
void void_input_key(uint32_t key, int down) { assert(0); }
void void_input_mouse_button(int button, int down) { assert(0); }
void pk_input_end_pointer(void) {}
void pk_weapon_fov_set(int degrees) { assert(0); }
void pkr_bench_request(int seconds, const char *label) { assert(0); }

static jlong context;
static uint32_t action_mask = 0x2000 + 0x3454;

static void packet(uint32_t held)
{
    assert(Java_org_painkiller_port_GameActivity_nativeTouch(NULL, NULL, 0, 0, 0, 0, held, context));
}

static void check_actions(uint32_t bits, uint32_t remove)
{
    pk_inp_before();
    assert(MEM32(action_mask) == (A_LEFT | bits));
    MEM32(action_mask) &= ~remove;
    pk_inp_after();
    assert(MEM32(action_mask) == A_LEFT);
}

int main(void)
{
    MEM32(PK_GENGINE) = 0x1000;
    MEM32(0x1000 + 0xE0) = 0x2000;
    MEM32(action_mask) = A_LEFT; /* A real input coexists with each touch read. */
    touch_context_update(0);
    context = Java_org_painkiller_port_GameActivity_nativeTouchContext(NULL, NULL);
    uint32_t state = (3u << 20) | (2u << 16) | (1u << 8) | 3u;
    char message[32];
    snprintf(message, sizeof message, "player/%u", state | PLAYER_IN_LEVEL);
    pk_port_command(message);
    assert((uint32_t)Java_org_painkiller_port_GameActivity_nativeWeaponState(NULL, NULL) == state);
    pk_port_command("player/2147483647");
    assert((uint32_t)Java_org_painkiller_port_GameActivity_nativeWeaponState(NULL, NULL) == state);

    packet(T_FIRE | T_NEXT); packet(T_FIRE);
    packet(T_FIRE | T_NEXT); packet(T_FIRE);
    packet(T_FIRE | T_PREVIOUS); packet(T_FIRE);
    packet(T_FIRE | (1u << 10)); /* Keep the direct slot button held. */
    check_actions(A_FIRE, 0);
    pk_inp_tick();
    check_actions(A_FIRE | A_NEXT, A_NEXT);
    packet(T_FIRE | (1u << 10)); /* Further packets do not resurrect a removed command. */
    check_actions(A_FIRE, 0);
    pk_inp_tick(); check_actions(A_FIRE, 0);
    pk_inp_tick(); check_actions(A_FIRE | A_NEXT, 0);
    pk_inp_tick(); check_actions(A_FIRE | A_PREVIOUS, 0);
    pk_inp_tick(); pk_inp_tick(); /* Keep a pending command while no INP reader runs. */
    check_actions(A_FIRE | (1u << 11), 0);
    pk_inp_tick(); check_actions(A_FIRE, 0);
    packet(0);
    check_actions(0, 0);

    packet(T_NEXT); packet(0);
    Java_org_painkiller_port_GameActivity_nativeTouchReset(NULL, NULL);
    pk_inp_tick(); check_actions(0, 0);
    packet(T_NEXT); packet(0);
    touch_context_update(PK_STATE_MENU);
    touch_context_update(0);
    assert(!Java_org_painkiller_port_GameActivity_nativeTouch(NULL, NULL, 0, 0, 0, 0, T_NEXT, context));
    context = Java_org_painkiller_port_GameActivity_nativeTouchContext(NULL, NULL);
    pk_inp_tick(); check_actions(0, 0);
    pk_port_command("player/16384");
    packet(T_NEXT); packet(0);
    pk_inp_tick(); check_actions(0, 0);
    packet(0);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 1);
    for (int i = 0; i < 6; ++i) {
        pk_inp_tick();
        check_actions(i % 2 == 0 ? A_JUMP : 0, A_JUMP);
    }
    /* A disabling tap inserts a release even when the previous pulse was on. */
    pk_inp_tick(); check_actions(A_JUMP, A_JUMP);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 2);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(A_JUMP, A_JUMP);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(0, 0);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 2, 1);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(A_JUMP, 0);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 2, 0);
    pk_inp_tick(); check_actions(0, 0);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 1);
    touch_context_update(PK_STATE_MENU);
    assert(!autojump_active && !autojump_pulse);
    touch_context_update(0);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 1);
    pk_port_command("player/0");
    assert(!autojump_active && !autojump_pulse);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 1);
    uint64_t before_load = touch_context;
    pk_port_command("autojump_reset");
    assert(!autojump_active && !autojump_pulse && touch_context != before_load);
    /* Stale disable after reset must not re-arm. */
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 2);
    assert(!autojump_single && !autojump_pulse);
    pk_inp_tick(); check_actions(0, 0);
    /* Disable an open high pulse before any reader samples it. */
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 1);
    pk_inp_tick(); assert(autojump_pulse);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 2);
    check_actions(0, 0);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(A_JUMP, A_JUMP);
    pk_inp_tick(); check_actions(0, 0);
    /* Pad hold must not flatten low ticks or erase another source's latch. */
    src_world[SRC_PAD] = A_JUMP;
    sources_update_locked();
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 1);
    for (int i = 0; i < 6; ++i) {
        pk_inp_tick(); check_actions(i % 2 == 0 ? A_JUMP : 0, A_JUMP);
    }
    touch_latch |= A_JUMP;
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 1, 2);
    assert(touch_latch & A_JUMP);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(A_JUMP, A_JUMP);
    src_world[SRC_PAD] = 0;
    sources_update_locked();
    pk_inp_tick(); check_actions(0, 0);
    /* Hold down/up with no intervening tick still produces one edge. */
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 2, 1);
    Java_org_painkiller_port_GameActivity_nativeAutoJump(NULL, NULL, 2, 0);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(A_JUMP, A_JUMP);
    pk_inp_tick(); check_actions(0, 0);
    pk_inp_tick(); check_actions(0, 0);
    puts("PASS switching FIFO and autojump: repeat after consumption, disable single edge, hold release, menu and death reset");
    return 0;
}
