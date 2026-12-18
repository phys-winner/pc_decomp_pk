/* Painkiller-specific port glue on the game thread.
 *
 * Game state for the touch layer: which of the engine's own screens owns the
 * pointer. Engine.dll keeps them under GEngine (0x14FEBE68) -> system (+0xF0):
 *   +0x5D6BD0 console      (CONSOLE.IsActive 0x10027870: byte +0x10)
 *   +0x5D6BD4 PainMenu     (PMENU.Active 0x10074740: byte +0x3AC;
 *                           its LoadingScreen at +0x88, PMENU.ActivateLoadingScreen 0x1007F1C0:
 *                           LoadingScreen::Activate 0x1006A790 keeps the flag in byte 0)
 *   +0x5D6BD8 MagicBoard   (EngineGame::SwitchMagicBoard 0x1001D2F0: byte 0)
 *   +0x5D6BDC map select   (same function: byte 0)
 * Bink movies run their own message loop (PeekMessage with PM_REMOVE|0x70000,
 * user32.c), which marks the movie bit while it pumps. */
#include "host.h"
#include "input.h"
#include <errno.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

int pk_port_state(void);
void pk_weapon_fov_set(int degrees);

enum {
    PK_GENGINE = 0x14FEBE68u,
    PK_STATE_MENU = 1, PK_STATE_LOADING = 2, PK_STATE_BOARD = 4, PK_STATE_MAP = 8,
    PK_STATE_CONSOLE = 16, PK_STATE_MOVIE = 32, PK_STATE_NONE = 64
};

static int pk_state = PK_STATE_NONE;
static uint64_t pk_movie_ns;
static uint32_t pk_player_status;
static uint32_t pk_aim_state;
static int pk_menu_cursor;

enum {
    /* Slot masks: owned 0..6 and stock names 20..26. Equipped slot 8..10, last 16..18 (1-based). */
    PLAYER_OWNED = 0x007Fu, PLAYER_WEAPONS = 0x07F7077Fu, PLAYER_ZOOM_CAPABLE = 0x0800u, PLAYER_ZOOMED = 0x1000u,
    PLAYER_CHEATS = 0x2000u, PLAYER_IN_LEVEL = 0x4000u
};

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int byte_at(uint32_t object, uint32_t offset)
{
    return object && void_vm_readable(object + offset, 1) ? MEM8(object + offset) != 0 : 0;
}

static uint32_t dword_at(uint32_t address)
{
    return address && void_vm_readable(address, 4) ? MEM32(address) : 0;
}

/* Game thread (owns the machine): recomputes the state. */
int pk_port_screen_state(void)
{
    uint32_t engine = dword_at(PK_GENGINE);
    uint32_t system = engine ? dword_at(engine + 0xF0u) : 0;
    if (!system || !void_vm_readable(system + 0x5D6BD0u, 16)) return PK_STATE_NONE;
    int state = 0;
    uint32_t console = MEM32(system + 0x5D6BD0u), menu = MEM32(system + 0x5D6BD4u);
    uint32_t board = MEM32(system + 0x5D6BD8u), map = MEM32(system + 0x5D6BDCu);
    if (!menu) return PK_STATE_NONE;
    if (byte_at(menu, 0x3ACu)) state |= PK_STATE_MENU;
    if (byte_at(menu, 0x88u)) state |= PK_STATE_LOADING;
    if (byte_at(board, 0)) state |= PK_STATE_BOARD;
    if (byte_at(map, 0)) state |= PK_STATE_MAP;
    if (byte_at(console, 0x10u)) state |= PK_STATE_CONSOLE;
    if (pk_movie_ns && now_ns() - pk_movie_ns < 250000000ull) state |= PK_STATE_MOVIE;
    return state;
}

/* The movie loop pumps messages (user32.c peek_message). */
void pk_port_movie_pump(void)
{
    pk_movie_ns = now_ns();
}

/* ----------------------------------------------------------- master server
 * GameSpy's servers are gone and so is OpenSpy, which replaced them until December 2026.
 * UniSpy (unispy.net) runs the same protocol: registration of a server (QR2, UDP 27900), the
 * encrypted server list (TCP 28910) and NAT negotiation, with the game's own key.
 * Every "gamespy.com" host name in Engine.dll becomes "unispy.net" in the mapped image before
 * any code runs. The new name is one byte shorter, so the rest of the string moves down.
 * The player's files stay unchanged. */
void pk_port_image_mapped(const char *name, uint32_t base, uint32_t size)
{
    if (strcasecmp(name, "Engine.dll")) return;
    static const char from[] = "gamespy.com", to[] = "unispy.net";
    const uint32_t n = sizeof from - 1, m = sizeof to - 1;
    uint32_t end = base + (size < 0x800000u ? size : 0x800000u), count = 0;
    for (uint32_t page = base; page < end; page += 0x1000u) {
        if (!void_vm_readable(page, 0x1000u) || !void_vm_writable(page, 0x1000u)) continue;
        uint8_t *p = GPTR(page);
        uint32_t limit = page + 0x1000u + n <= end ? 0x1000u : end - page - n;
        for (uint32_t i = 0; i < limit; ++i) {
            if (p[i] != 'g' || memcmp(p + i, from, n)) continue;
            uint32_t tail = n; /* up to and including the terminator */
            while (tail < 256u && page + i + tail < end && void_vm_readable(page + i + tail, 1) && p[i + tail]) ++tail;
            if (tail == 256u || page + i + tail >= end || !void_vm_writable(page + i, tail + 1u)) continue;
            memcpy(p + i, to, m);
            memmove(p + i + m, p + i + n, tail + 1u - n);
            ++count;
        }
    }
    void_log("[port] multiplayer: %u GameSpy host names of Engine.dll point to unispy.net", count);
}

/* ------------------------------------------------------------------ touch
 * The touch layer (GameControls / TouchInput, as in the UT3 port) sends semantic input:
 * the stick, a look delta and the held actions, tagged with the input context
 * (epoch << 2 | mode; mode 1 nothing, 2 the world, 3 the engine's own pointer screens).
 * A packet of an older context is refused, so a finger held through a menu or a load
 * never becomes a press in the next scene.
 *
 * The world gets the game's own commands, not emulated devices: Lua reads the action
 * bits with INP.Action / INP.GetActionStatus (input system +0x3454, the Actions table of
 * Definitions.lua) and INP.UIAction (+0x3458, UIActions). Wrappers around those readers
 * (tools/lift_painkiller.py INPUT_WRAPS) add the touch bits for the duration of the read
 * only, so the engine's own key state is never changed. A press shorter than a game tick
 * stays visible for one whole tick (DIInputSystem::Tick, 0x10035220, starts the next one);
 * NextWeapon / PrevWeapon are such one-tick commands. The look goes to the mouse counts
 * DIInputSystem::MouseTick turns into the camera with the game's own sensitivity. */
enum {
    T_FIRE = 1, T_ALT = 2, T_JUMP = 4, T_CARDS = 8, T_ZOOM = 16, T_PREVIOUS = 32, T_NEXT = 64,
    T_PAUSE = 128, T_SCORES = 256, T_QUICKSAVE = 1u << 30, T_QUICKLOAD = 1u << 31,
    /* Actions of Definitions.lua */
    A_FORWARD = 2, A_BACKWARD = 4, A_LEFT = 8, A_RIGHT = 16, A_JUMP = 32, A_FIRE = 64, A_ALTFIRE = 128,
    A_NEXT = 256, A_PREVIOUS = 512, A_WEAPON_SWITCH = 0x00FFFF00u, /* next, previous, slots 1..14 */
    A_FIRE_BEST1 = 0x01000000, A_FIRE_BEST2 = 0x02000000,
    A_ROCKET_JUMP = 0x04000000, A_FORWARD_ROCKET_JUMP = 0x08000000, A_USECARDS = 0x10000000,
    A_COMBO_FIRE = 0x20000000, A_SELECT_BEST1 = 0x40000000, A_SELECT_BEST2 = 0x80000000u,
    /* UIActions */
    U_SCOREBOARD = 16, U_QUICKLOAD = 128, U_QUICKSAVE = 256, U_ZOOM = 1024,
    MODE_NONE = 1, MODE_WORLD = 2, MODE_POINTER = 3
};

static pthread_mutex_t touch_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t touch_context = MODE_NONE;
/* Keep the fractional mouse counts and held state of each source separate. */
/* SRC_QA: development only, the "__port__/qa_hold/<TouchInput bits>" command (benchmarks). */
enum { SRC_TOUCH, SRC_PAD, SRC_GYRO, SRC_QA, SRC_COUNT };
static uint32_t src_held[SRC_COUNT];        /* TouchInput bits of the source's last packet */
static uint32_t src_world[SRC_COUNT], src_ui[SRC_COUNT]; /* its engine bits, one-tick commands included */
static int src_button[SRC_COUNT];            /* pointer screens: the source holds the left button */
static float src_rest_x[SRC_COUNT], src_rest_y[SRC_COUNT];
static uint32_t touch_world;                /* union of the sources' engine bits */
static uint32_t touch_actions, touch_ui;     /* held engine bits (without one-tick commands) */
static uint32_t touch_latch, touch_ui_latch; /* pressed since the tick began: kept for one tick */
static uint32_t touch_shown, touch_ui_shown; /* latched bits a reader already saw this tick */
static uint32_t touch_removed, touch_ui_removed; /* bits the game consumed (RemoveAction): until released */
static int touch_button;                     /* pointer screens: the left button is down */
static uint32_t touch_logged;
static int autojump_mode, autojump_active, autojump_pulse, autojump_single;
static int autojump_debug, autojump_previous;
static unsigned autojump_edges;

/* touch_lock protects both the UI command and the game-tick pulse. */
static void autojump_set_locked(int active, const char *reason)
{
    if (autojump_active != active) {
        autojump_active = active;
        void_log("[port] autojump mode=%d active=%d reason=%s", autojump_mode, active, reason);
    }
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeAutoJump(JNIEnv *env, jclass type,
    jint mode, jint command)
{
    (void)env; (void)type;
    pthread_mutex_lock(&touch_lock);
    if (mode < 0 || mode > 2) mode = 0;
    if (mode != autojump_mode) {
        autojump_mode = mode;
        autojump_active = autojump_pulse = autojump_single = 0;
        void_log("[port] autojump mode=%d active=0 reason=mode", mode);
    }
    if (command >= 0) {
        int active = command == 1 && mode && (touch_context & 3) == MODE_WORLD;
        int was_active = autojump_active;
        autojump_set_locked(active, command == 2 ? "tap" : command == 1 ? "gesture" : "release");
        if (command == 2) {
            // Always insert a release tick before the disabling tap's single press.
            autojump_pulse = 0;
            if (was_active) autojump_single = 2;
        } else if (active && mode == 2 && !was_active) {
            // Preserve even a down/up pair delivered before the next game tick.
            autojump_single = 2;
        } else if (!active) {
            if (mode != 2) autojump_single = 0;
            autojump_pulse = 0;
        }
    }
    int active = autojump_active;
    pthread_mutex_unlock(&touch_lock);
    return active ? JNI_TRUE : JNI_FALSE;
}

/* Two swipes or taps can finish between game ticks. A bit latch would merge them, or
 * present opposite directions together. Only the game thread advances this FIFO. */
enum { WEAPON_QUEUE_SIZE = 32 };
static uint32_t weapon_queue[WEAPON_QUEUE_SIZE], weapon_active;
static unsigned weapon_head, weapon_count;
static int weapon_seen, weapon_removed;

static uint32_t weapon_actions(uint32_t held)
{
    uint32_t a = 0;
    if (held & T_NEXT) a |= A_NEXT;
    if (held & T_PREVIOUS) a |= A_PREVIOUS;
    /* Touch bits 9–22 correspond in order to Actions.Weapon1–Weapon14. */
    return a | ((held & 0x007FFE00u) << 1);
}

static void weapon_enqueue_locked(uint32_t bits)
{
    while (bits && weapon_count < WEAPON_QUEUE_SIZE) {
        uint32_t action = bits & (0u - bits);
        weapon_queue[(weapon_head + weapon_count) % WEAPON_QUEUE_SIZE] = action;
        ++weapon_count;
        bits &= ~action;
    }
}

static void weapon_tick_locked(void)
{
    if (weapon_active && !weapon_seen) return;
    uint32_t previous = weapon_active;
    weapon_active = 0;
    weapon_seen = weapon_removed = 0;
    /* A second press of the same command needs a release tick for edge-sensitive readers. */
    if (weapon_count && weapon_queue[weapon_head] != previous) {
        weapon_active = weapon_queue[weapon_head];
        weapon_head = (weapon_head + 1) % WEAPON_QUEUE_SIZE;
        --weapon_count;
        /* CPlayer:ClientTick cycles until it finds an enabled slot in 1..7. */
        uint32_t player = __atomic_load_n(&pk_player_status, __ATOMIC_RELAXED);
        if ((weapon_active & (A_NEXT | A_PREVIOUS)) && (player & PLAYER_IN_LEVEL) && !(player & PLAYER_OWNED))
            weapon_active = 0;
    }
}

static uint32_t world_actions(uint32_t held, float x, float y)
{
    uint32_t a = weapon_actions(held);
    if (held & T_FIRE) a |= A_FIRE;
    if (held & T_ALT) a |= A_ALTFIRE;
    if (held & T_JUMP) a |= A_JUMP;
    if (held & T_CARDS) a |= A_USECARDS;
    if (held & (1u << 23)) a |= A_ROCKET_JUMP;
    if (held & (1u << 24)) a |= A_FORWARD_ROCKET_JUMP;
    if (held & (1u << 25)) a |= A_COMBO_FIRE;
    if (held & (1u << 26)) a |= A_FIRE_BEST1;
    if (held & (1u << 27)) a |= A_FIRE_BEST2;
    if (held & (1u << 28)) a |= A_SELECT_BEST1;
    if (held & (1u << 29)) a |= A_SELECT_BEST2;
    /* The game moves in eight directions at one speed: the stick's octant. */
    float length = hypotf(x, y);
    if (length >= 0.25f) {
        float nx = x / length, ny = y / length;
        if (ny > 0.38f) a |= A_FORWARD;
        if (ny < -0.38f) a |= A_BACKWARD;
        if (nx < -0.38f) a |= A_LEFT;
        if (nx > 0.38f) a |= A_RIGHT;
    }
    return a;
}

static uint32_t world_ui(uint32_t held)
{
    return (held & T_ZOOM ? U_ZOOM : 0u) | (held & T_SCORES ? U_SCOREBOARD : 0u) |
        (held & T_QUICKSAVE ? U_QUICKSAVE : 0u) | (held & T_QUICKLOAD ? U_QUICKLOAD : 0u);
}

/* Caller holds touch_lock: the union of the sources becomes the engine's bits. A bit that
 * rises is latched for one tick; the pointer button follows the union too. Returns the
 * new pointer button state when it changed, else -1. */
static int sources_update_locked(void)
{
    uint32_t now = 0, ui = 0;
    int button = 0;
    for (int i = 0; i < SRC_COUNT; ++i) { now |= src_world[i]; ui |= src_ui[i]; button |= src_button[i]; }
    touch_latch |= now & ~touch_world;
    touch_world = now;
    touch_ui_latch |= ui & ~touch_ui;
    touch_actions = now & ~(A_NEXT | A_PREVIOUS);
    touch_ui = ui;
    touch_removed &= now;
    touch_ui_removed &= ui;
    if (button == touch_button) return -1;
    touch_button = button;
    return button;
}

static void source_clear_locked(int source)
{
    src_held[source] = src_world[source] = src_ui[source] = 0;
    src_button[source] = 0;
    src_rest_x[source] = src_rest_y[source] = 0;
    if (source == SRC_TOUCH) {
        autojump_set_locked(0, "reset");
        autojump_single = autojump_pulse = 0;
        weapon_head = weapon_count = 0;
        weapon_active = 0;
        weapon_seen = weapon_removed = 0;
    }
}

/* Caller holds touch_lock. Lets go of everything; the pointer button is released by the caller. */
static int touch_clear_locked(void)
{
    int button = touch_button;
    for (int i = 0; i < SRC_COUNT; ++i) source_clear_locked(i);
    touch_world = touch_actions = touch_ui = 0;
    touch_latch = touch_ui_latch = touch_shown = touch_ui_shown = 0;
    touch_removed = touch_ui_removed = 0;
    touch_button = 0;
    return button;
}

static int touch_submit(int source, float x, float y, float dx, float dy, uint32_t held, uint64_t context)
{
    if (!isfinite(x) || !isfinite(y) || !isfinite(dx) || !isfinite(dy) || fabsf(dx) > 4096 || fabsf(dy) > 4096)
        return 0;
    if (x > 1) x = 1;
    if (x < -1) x = -1;
    if (y > 1) y = 1;
    if (y < -1) y = -1;
    int escape = 0, button = -1, look_x = 0, look_y = 0;
    pthread_mutex_lock(&touch_lock);
    if (context != touch_context) { pthread_mutex_unlock(&touch_lock); return 0; }
    uint32_t mode = (uint32_t)(context & 3);
    uint32_t before = src_held[source];
    if (mode == MODE_WORLD) {
        uint32_t now = world_actions(held, x, y), ui = world_ui(held);
        src_world[source] = now;
        if (source == SRC_TOUCH) {
            weapon_enqueue_locked(weapon_actions(held & ~before));
            src_world[source] &= ~A_WEAPON_SWITCH;
        }
        src_ui[source] = ui;
        escape = (held & T_PAUSE) && !(before & T_PAUSE);
        float fx = dx + src_rest_x[source], fy = dy + src_rest_y[source];
        look_x = (int)fx; look_y = (int)fy;
        src_rest_x[source] = fx - (float)look_x; src_rest_y[source] = fy - (float)look_y;
        if (touch_logged < 12 && (held & ~before)) {
            ++touch_logged;
            void_log("[%s] world held %03X actions %08X ui %03X", source == SRC_PAD ? "pad" : "touch", held, now, ui);
        }
    } else if (mode == MODE_POINTER) {
        src_button[source] = (held & T_FIRE) != 0;
    }
    src_held[source] = held;
    button = sources_update_locked();
    if (look_x || look_y) void_input_mouse_move(look_x, look_y);
    if (button >= 0) void_input_mouse_button(0, button);
    pthread_mutex_unlock(&touch_lock);
    if (escape) { void_input_key(0x1Bu, 1); void_input_key(0x1Bu, 0); }
    return 1;
}

static void touch_reset(int source)
{
    pthread_mutex_lock(&touch_lock);
    source_clear_locked(source);
    int button = sources_update_locked();
    if (button == 0) void_input_mouse_button(0, 0);
    pthread_mutex_unlock(&touch_lock);
}

/* Game thread: the context follows the engine's screens. */
static void touch_context_update(int state)
{
    uint32_t mode = state == 0 ? MODE_WORLD
        : state & (PK_STATE_LOADING | PK_STATE_CONSOLE | PK_STATE_NONE) ? MODE_NONE : MODE_POINTER;
    pthread_mutex_lock(&touch_lock);
    if ((touch_context & 3) != mode) {
        uint32_t old_mode = touch_context & 3;
        int button = touch_clear_locked();
        if (old_mode == MODE_POINTER) pk_input_end_pointer();
        else if (button) void_input_mouse_button(0, 0);
        __atomic_store_n(&touch_context, (((touch_context >> 2) + 1) << 2) | mode, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&touch_lock);
}

/* ---- the engine side (game thread) ---- */
static uint32_t pk_input_system(void)
{
    uint32_t engine = dword_at(PK_GENGINE);
    uint32_t input = engine ? dword_at(engine + 0xE0u) : 0;
    return input && void_vm_readable(input + 0x3454u, 8) ? input : 0;
}

/* Entries into DIInputSystem::Tick. pk_inp_tick is the prefix of sub_10035220
 * (tools/lift_painkiller.py): it runs before ProcessEvents and returns 0, so
 * the lifted body still runs. There is no hook at the end of that Tick.
 * Release so the UI thread's warp stamp observes this entry. */
static uint32_t menu_logic_tick;

uint32_t pk_menu_logic_tick(void)
{
    return __atomic_load_n(&menu_logic_tick, __ATOMIC_ACQUIRE);
}

/* DIInputSystem::Tick: one input tick begins; latched presses that were read retire. */
int pk_inp_tick(void)
{
    __atomic_add_fetch(&menu_logic_tick, 1, __ATOMIC_RELEASE);
    int debug = autojump_debug;
#ifdef __ANDROID__
    if (!(menu_logic_tick % 60)) {
        char value[PROP_VALUE_MAX];
        debug = __system_property_get("debug.pk.autojumplog", value) > 0 && value[0] == '1';
    }
#endif
    pthread_mutex_lock(&touch_lock);
    autojump_debug = debug;
    weapon_tick_locked();
    touch_latch &= ~touch_shown;
    touch_ui_latch &= ~touch_ui_shown;
    touch_shown = touch_ui_shown = 0;
    if (autojump_single) {
        autojump_pulse = autojump_single == 1;
        --autojump_single;
    } else autojump_pulse = autojump_active ? !autojump_pulse : 0;
    if (autojump_pulse) touch_removed &= ~A_JUMP;
    int jump = autojump_active || autojump_single || autojump_pulse ? autojump_pulse :
        !!((touch_actions | touch_latch) & ~touch_removed & A_JUMP);
    if (jump && !autojump_previous && autojump_debug)
        void_log("[port] autojump edge=%u tick=%u", ++autojump_edges, menu_logic_tick);
    autojump_previous = jump;
    pthread_mutex_unlock(&touch_lock);
    return 0;   /* the original tick runs */
}

static uint32_t inp_saved_a, inp_saved_u, inp_added_a, inp_added_u, inp_object;
static int inp_depth;

/* Before INP.Action / GetActionStatus / UIAction / RemoveAction / RemoveUIAction:
 * the touch bits join the masks for this read. */
void pk_inp_before(void)
{
    if (inp_depth++) return;
    inp_object = 0;
    if ((__atomic_load_n(&touch_context, __ATOMIC_ACQUIRE) & 3) != MODE_WORLD) return;
    uint32_t input = pk_input_system();
    if (!input) return;
    pthread_mutex_lock(&touch_lock);
    uint32_t a = (touch_actions | touch_latch) & ~touch_removed;
    if (autojump_active || autojump_single || autojump_pulse)
        a = (a & ~A_JUMP) | (autojump_pulse ? A_JUMP : 0);
    uint32_t u = (touch_ui | touch_ui_latch) & ~touch_ui_removed;
    if (!weapon_removed) a |= weapon_active;
    weapon_seen = 1;
    touch_shown |= touch_latch;
    touch_ui_shown |= touch_ui_latch;
    pthread_mutex_unlock(&touch_lock);
    if (!a && !u) return;
    inp_object = input;
    inp_saved_a = MEM32(input + 0x3454u);
    inp_saved_u = MEM32(input + 0x3458u);
    inp_added_a = a & ~inp_saved_a;
    inp_added_u = u & ~inp_saved_u;
    MEM32(input + 0x3454u) = inp_saved_a | a;
    MEM32(input + 0x3458u) = inp_saved_u | u;
}

/* After the reader: the masks lose the touch bits again; a bit the game removed stays
 * removed until the finger lets go of it. */
void pk_inp_after(void)
{
    if (--inp_depth || !inp_object) return;
    uint32_t input = inp_object;
    inp_object = 0;
    uint32_t a = MEM32(input + 0x3454u), u = MEM32(input + 0x3458u);
    uint32_t gone_a = inp_added_a & ~a, gone_u = inp_added_u & ~u;
    MEM32(input + 0x3454u) = a & ~inp_added_a;
    MEM32(input + 0x3458u) = u & ~inp_added_u;
    if (gone_a || gone_u) {
        pthread_mutex_lock(&touch_lock);
        touch_removed |= gone_a;
        touch_ui_removed |= gone_u;
        if (gone_a & weapon_active) weapon_removed = 1;
        pthread_mutex_unlock(&touch_lock);
    }
}

JNIEXPORT jlong JNICALL Java_org_painkiller_port_GameActivity_nativeTouchContext(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    pthread_mutex_lock(&touch_lock);
    uint64_t context = touch_context;
    pthread_mutex_unlock(&touch_lock);
    return (jlong)context;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeTouch(JNIEnv *env, jclass type,
    jfloat x, jfloat y, jfloat dx, jfloat dy, jint held, jlong context)
{
    (void)env; (void)type;
    return touch_submit(SRC_TOUCH, x, y, dx, dy, (uint32_t)held, (uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeTouchReset(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    touch_reset(SRC_TOUCH);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeTouchUiAction(JNIEnv *env, jclass type,
    jint action, jlong context)
{
    (void)env; (void)type;
    if (action != 2 && action != 4 && action != 32 && action != 64 && action != 512) return;
    pthread_mutex_lock(&touch_lock);
    if ((context & 3) == MODE_WORLD && (uint64_t)context == touch_context) touch_ui_latch |= (uint32_t)action;
    pthread_mutex_unlock(&touch_lock);
}

/* A physical gamepad (PadInput.java): the same packet as touch, its own source. */
JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativePad(JNIEnv *env, jclass type,
    jfloat x, jfloat y, jfloat dx, jfloat dy, jint held, jlong context)
{
    (void)env; (void)type;
    return touch_submit(SRC_PAD, x, y, dx, dy, (uint32_t)held, (uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativePadReset(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    touch_reset(SRC_PAD);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeGyro(JNIEnv *env, jclass type,
    jfloat dx, jfloat dy, jlong context)
{
    (void)env; (void)type;
    if ((context & 3) == MODE_WORLD) touch_submit(SRC_GYRO, 0, 0, dx, dy, 0, (uint64_t)context);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeAimState(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return (jint)__atomic_load_n(&pk_aim_state, __ATOMIC_ACQUIRE);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeWeaponState(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return (jint)(__atomic_load_n(&pk_player_status, __ATOMIC_ACQUIRE) & PLAYER_WEAPONS);
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeTouchZoomSupported(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return (__atomic_load_n(&pk_player_status, __ATOMIC_ACQUIRE) & PLAYER_ZOOM_CAPABLE) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeInLevel(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return (pk_port_state() == 0 && (__atomic_load_n(&pk_player_status, __ATOMIC_ACQUIRE) & PLAYER_IN_LEVEL))
        ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeMenuCursor(JNIEnv *env, jclass type, jboolean visible)
{
    (void)env; (void)type;
    __atomic_store_n(&pk_menu_cursor, visible != 0, __ATOMIC_RELEASE);
}

int pk_port_menu_cursor(void) { return __atomic_load_n(&pk_menu_cursor, __ATOMIC_ACQUIRE); }

uint32_t pk_port_map_crystal(void)
{
    uint32_t engine = dword_at(PK_GENGINE);
    uint32_t system = engine ? dword_at(engine + 0xF0u) : 0;
    uint32_t map = system ? dword_at(system + 0x5D6BDCu) : 0;
    return byte_at(map, 0) ? dword_at(map + 60u) : 0;
}

/* ------------------------------------------------------- the port's options
 * The port's settings are a page of the game's own options (android/port/Port.lua,
 * an APK asset). At start the host writes it into the save folder's overlay as
 * Data/LScripts/Port/Port.lua, after the current values from the Java side
 * (PortValues); once the menus are defined it runs DoFile on it between frames
 * (Script::DoString, as debug.pk.lua does). The page answers with names of files
 * it opens and the file layer never creates (files.c): "__port__/set/<key>=<value>",
 * "__port__/apply" and commands; the Java side polls them (nativePortPoll). */
enum { PK_SCRIPT_DOSTRING = 0x10147270u, PK_GSCRIPT = 0x14FEBED0u };
static pthread_mutex_t port_lock = PTHREAD_MUTEX_INITIALIZER;
static char port_values[2048];        /* key=value lines from Java */
static char port_out[4096];           /* set lines and !commands for Java */
static size_t port_out_len;
static char port_set[2048];           /* set lines since the last apply */
static size_t port_set_len;
static int port_installed, port_script_ready, port_rejoin, port_sync;
static int port_touch_visible;
static float port_display_hz;
static unsigned port_cheat_requests;
static int port_control_options;
static uint64_t port_next_try_ns;

static const char *const cheats[] = {"PKAMMO", "PKWEAPONS", "PKHEALTH", "PKPOWER", "PKGOD", "PKALWAYSGIB",
    "PKWEAKENEMIES", "PKGOLD", "PKHASTE", "PKDEMON", "PKWEAPONMODIFIER", "PKKEEPBODIES", "PKKEEPDECALS"};

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeCheat(JNIEnv *env, jclass type, jint command)
{
    (void)env; (void)type;
    if (command < 0 || (unsigned)command >= sizeof cheats / sizeof *cheats || pk_port_state() != 0 ||
        !(__atomic_load_n(&pk_player_status, __ATOMIC_ACQUIRE) & PLAYER_CHEATS)) return JNI_FALSE;
    pthread_mutex_lock(&port_lock);
    port_cheat_requests |= 1u << command;
    pthread_mutex_unlock(&port_lock);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativePortSync(JNIEnv *env, jclass type,
    jboolean touch_visible, jfloat display_hz)
{
    (void)env; (void)type;
    pthread_mutex_lock(&port_lock);
    port_touch_visible = touch_visible != 0;
    port_display_hz = isfinite(display_hz) && display_hz > 0 ? display_hz : 60.0f;
    port_sync = 1;
    pthread_mutex_unlock(&port_lock);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeControlOptions(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    pthread_mutex_lock(&port_lock);
    port_control_options = 1;
    pthread_mutex_unlock(&port_lock);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativePortValues(JNIEnv *env, jclass type, jstring values)
{
    (void)type;
    if (!values) return;
    const char *text = (*env)->GetStringUTFChars(env, values, NULL);
    if (!text) return;
    pthread_mutex_lock(&port_lock);
    snprintf(port_values, sizeof port_values, "%s", text);
    pthread_mutex_unlock(&port_lock);
    (*env)->ReleaseStringUTFChars(env, values, text);
}

JNIEXPORT jstring JNICALL Java_org_painkiller_port_GameActivity_nativePortPoll(JNIEnv *env, jclass type)
{
    (void)type;
    char out[sizeof port_out];
    pthread_mutex_lock(&port_lock);
    size_t n = port_out_len;
    memcpy(out, port_out, n);
    out[n] = 0;
    port_out_len = 0;
    pthread_mutex_unlock(&port_lock);
    return n ? (*env)->NewStringUTF(env, out) : NULL;
}

static void port_emit_locked(const char *line)
{
    size_t n = strlen(line);
    if (port_out_len + n + 1 >= sizeof port_out) return;
    memcpy(port_out + port_out_len, line, n);
    port_out_len += n;
    port_out[port_out_len++] = '\n';
}

/* files.c: a guest path with a "__port__" component. Only letters, digits and
 * "._=-/" pass; anything else is ignored. */
void pk_port_command(const char *name)
{
    char clean[128];
    size_t n = 0;
    for (; name[n] && n < sizeof clean - 1; ++n) {
        char c = name[n] == '\\' ? '/' : name[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '=' || c == '-' || c == '/')) return;
        clean[n] = c;
    }
    clean[n] = 0;
    if (!strcmp(clean, "autojump_reset")) {
        /* Lua's NewLevel also covers synchronous loads with no message-pump tick. */
        pthread_mutex_lock(&touch_lock);
        int button = touch_clear_locked();
        __atomic_store_n(&touch_context, touch_context + 4, __ATOMIC_RELEASE);
        if (button) void_input_mouse_button(0, 0);
        pthread_mutex_unlock(&touch_lock);
        return;
    }
    if (!strcmp(clean, "qa_jump")) {
        if (autojump_debug) void_log("[port] autojump physics-jump tick=%u", pk_menu_logic_tick());
        return;
    }
    if (!strncmp(clean, "view_weapon/", 12)) {
        char *end;
        long fov = strtol(clean + 12, &end, 10);
        if (end != clean + 12 && !*end && (fov == 0 || (fov >= 45 && fov <= 130))) pk_weapon_fov_set((int)fov);
        return;
    }
    if (!strncmp(clean, "bench/", 6)) {
        /* QA: bench/<seconds>[/<label>] (render/pkr_bench.c) */
        extern void pkr_bench_request(int seconds, const char *label);
        char *end;
        long seconds = strtol(clean + 6, &end, 10);
        if (end != clean + 6 && (!*end || *end == '/')) pkr_bench_request((int)seconds, *end ? end + 1 : "");
        void_log("[port] page: %s", clean);
        return;
    }
    if (!strncmp(clean, "qa_hold/", 8)) {
        /* QA: hold TouchInput bits (1 fire, 2 alt fire, ...) as a source of its own while the
         * world has the input; a context change (menu, load) lets go, as for touch. */
        char *end;
        unsigned long held = strtoul(clean + 8, &end, 10);
        if (end == clean + 8 || *end) return;
        pthread_mutex_lock(&touch_lock);
        if ((touch_context & 3) == MODE_WORLD) {
            src_held[SRC_QA] = (uint32_t)held;
            src_world[SRC_QA] = world_actions((uint32_t)held, 0, 0);
            src_ui[SRC_QA] = world_ui((uint32_t)held);
            sources_update_locked();
        }
        pthread_mutex_unlock(&touch_lock);
        void_log("[port] page: %s", clean);
        return;
    }
    if (!strncmp(clean, "player/", 7)) {
        char *end;
        unsigned long status = strtoul(clean + 7, &end, 10);
        unsigned long allowed = PLAYER_WEAPONS | PLAYER_ZOOM_CAPABLE | PLAYER_ZOOMED | PLAYER_CHEATS | PLAYER_IN_LEVEL;
        if (end != clean + 7 && !*end && !(status & ~allowed)) {
            uint32_t previous = __atomic_exchange_n(&pk_player_status, (uint32_t)status, __ATOMIC_ACQ_REL);
            if ((previous & PLAYER_IN_LEVEL) && !(status & PLAYER_IN_LEVEL)) {
                pthread_mutex_lock(&touch_lock);
                touch_clear_locked();
                __atomic_store_n(&touch_context, touch_context + 4, __ATOMIC_RELEASE);
                pthread_mutex_unlock(&touch_lock);
            }
        }
        return;
    }
    pthread_mutex_lock(&port_lock);
    if (!strncmp(clean, "set/", 4)) {
        size_t k = strlen(clean + 4);
        if (strchr(clean + 4, '=') && port_set_len + k + 1 < sizeof port_set) {
            memcpy(port_set + port_set_len, clean + 4, k);
            port_set_len += k;
            port_set[port_set_len++] = '\n';
        }
    } else if (!strcmp(clean, "apply")) {
        if (port_set_len && port_out_len + port_set_len < sizeof port_out) {
            memcpy(port_out + port_out_len, port_set, port_set_len);
            port_out_len += port_set_len;
        }
        port_set_len = 0;
    } else if (!strcmp(clean, "installed")) {
        __atomic_store_n(&port_installed, 1, __ATOMIC_RELEASE);
    } else if (!strcmp(clean, "rejoin")) {
        port_rejoin = 1;
    } else if (!strcmp(clean, "edit_layout") || !strcmp(clean, "restart") ||
               !strcmp(clean, "pad_page_on") || !strcmp(clean, "pad_page_off")) {
        char line[64];
        extern int pk_pad_page;
        if (!strncmp(clean, "pad_page_", 9)) __atomic_store_n(&pk_pad_page, !strcmp(clean, "pad_page_on"), __ATOMIC_RELEASE);
        snprintf(line, sizeof line, "!%s", clean);
        port_emit_locked(line);
    }
    pthread_mutex_unlock(&port_lock);
    if (strncmp(clean, "set/", 4)) void_log("[port] page: %s", clean);
}

static int port_mkdirs(char *path)
{
    for (char *p = path + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        int ok = mkdir(path, 0775) == 0 || errno == EEXIST;
        *p = '/';
        if (!ok) return 0;
    }
    return 1;
}

/* nativeStart: the page with the current values goes into the overlay. */
void pk_port_prepare(const char *data_dir)
{
    extern uint8_t *void_android_asset_load(const char *name, size_t *size);
    size_t size = 0;
    uint8_t *script = void_android_asset_load("port/Port.lua", &size);
    if (!script) { void_log("[port] port/Port.lua missing from the APK: no Android page in the options"); return; }
    char path[1200];
    snprintf(path, sizeof path, "%s/overlay/Data/LScripts/Port/Port.lua", data_dir);
    if (!port_mkdirs(path)) { free(script); return; }
    FILE *f = fopen(path, "wb");
    if (!f) { void_log("[port] cannot write %s: %s", path, strerror(errno)); free(script); return; }
    /* PortValues = { key = number, ... } from the key=value lines. */
    char values[sizeof port_values];
    pthread_mutex_lock(&port_lock);
    memcpy(values, port_values, sizeof values);
    pthread_mutex_unlock(&port_lock);
    fputs("-- Written by the port at start; the rest is android/port/Port.lua.\nPortValues = {", f);
#ifdef __ANDROID__
    char jump_debug[PROP_VALUE_MAX];
    if (__system_property_get("debug.pk.autojumplog", jump_debug) > 0 && jump_debug[0] == '1')
        fputs(" autoJumpDebug = 1,", f);
#endif
    for (char *line = strtok(values, "\n"); line; line = strtok(NULL, "\n")) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *key = line, *val = eq + 1;
        int good = *key != 0;
        for (const char *c = key; *c; ++c) if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9'))) good = 0;
        if (!good) continue;
        char *end = NULL;
        double number = strtod(val, &end);
        if (end == val || !isfinite(number)) continue;
        fprintf(f, " %s = %g,", key, number);
    }
    fputs(" }\n", f);
    fwrite(script, 1, size, f);
    fclose(f);
    free(script);
    port_script_ready = 1;
    void_log("[port] options page written (%zu bytes of script)", size);
}

static void port_do_string(const char *lua)
{
    if (!void_dispatch_find(PK_SCRIPT_DOSTRING)) return;
    uint32_t args[3] = { PK_GSCRIPT, void_gstrdup("%s"), void_gstrdup(lua) };
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    void_call_guest(PK_SCRIPT_DOSTRING, 3, args, 0);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    void_gfree(args[1]);
    void_gfree(args[2]);
}

/* Game thread, between frames: once the menus exist, the page installs itself. */
static void port_install_tick(int state)
{
    pthread_mutex_lock(&port_lock);
    int rejoin = port_rejoin;
    port_rejoin = 0;
    unsigned commands = port_cheat_requests;
    port_cheat_requests = 0;
    int sync = port_sync && port_installed;
    if (sync) port_sync = 0;
    int visible = port_touch_visible;
    float hz = port_display_hz;
    int controls = port_control_options && (state & PK_STATE_MENU) && !(state & (PK_STATE_LOADING | PK_STATE_MOVIE));
    if (controls) port_control_options = 0;
    pthread_mutex_unlock(&port_lock);
    if (sync) {
        char lua[128];
        snprintf(lua, sizeof lua, "if PortMenu and PortMenu.Sync then PortMenu:Sync(%d, %.4f) end", visible, hz);
        port_do_string(lua);
    }
    if (commands && state == 0 && (__atomic_load_n(&pk_player_status, __ATOMIC_RELAXED) & PLAYER_CHEATS)) {
        for (unsigned id = 0; id < sizeof cheats / sizeof *cheats; ++id) {
            if (!(commands & (1u << id))) continue;
            char lua[192];
            snprintf(lua, sizeof lua, "if Console and Console.Cmd_%s then Console:Cmd_%s() end", cheats[id], cheats[id]);
            port_do_string(lua);
        }
    }
    if (controls)
        port_do_string("if PortMenu and PortOptions then PortMenu:Sync(); PainMenu:ActivateScreen(PortOptions) end");
    if (rejoin) {
        void_log("[port] multiplayer: joining again with the server's version");
        port_do_string("if PortMenu and PortMenu.Rejoin then PortMenu:Rejoin() end");
    }
    if (!port_script_ready || __atomic_load_n(&port_installed, __ATOMIC_ACQUIRE)) return;
    if (!(state & PK_STATE_MENU) || (state & (PK_STATE_MOVIE | PK_STATE_LOADING))) return;
    uint64_t now = now_ns();
    if (now < port_next_try_ns) return;
    port_next_try_ns = now + 1000000000ull;
    port_do_string("DoFile('../Data/LScripts/Port/Port.lua', false)");
}

/* Called from the game thread's message pump (user32.c). */
void pk_port_tick(void)
{
    int state = pk_port_screen_state();
    int previous = __atomic_exchange_n(&pk_state, state, __ATOMIC_ACQ_REL);
    touch_context_update(state);
    uint32_t aim = 0;
    if (!state) {
        uint32_t player = __atomic_load_n(&pk_player_status, __ATOMIC_RELAXED);
        uint32_t input = pk_input_system();
        uint32_t action = input ? MEM32(input + 0x3454u) : 0;
        pthread_mutex_lock(&touch_lock);
        action |= touch_actions;
        pthread_mutex_unlock(&touch_lock);
        if (player & PLAYER_ZOOMED) aim |= 1;
        if (action & (A_FIRE | A_ALTFIRE | A_COMBO_FIRE | A_FIRE_BEST1 | A_FIRE_BEST2)) aim |= 2;
    }
    __atomic_store_n(&pk_aim_state, aim, __ATOMIC_RELEASE);
    port_install_tick(state);
    if (state != previous)
        void_log("[port] game state %s%s%s%s%s%s%s", state == 0 ? "gameplay" : "",
            state & PK_STATE_MENU ? "menu " : "", state & PK_STATE_LOADING ? "loading " : "",
            state & PK_STATE_BOARD ? "board " : "", state & PK_STATE_MAP ? "map " : "",
            state & PK_STATE_CONSOLE ? "console " : "", state & PK_STATE_MOVIE ? "movie " : "",
            state & PK_STATE_NONE ? "none" : "");
}

/* 0: the world owns input (touch controls shown); else the PK_STATE_* bits of the screens that do. */
int pk_port_state(void)
{
    return __atomic_load_n(&pk_state, __ATOMIC_ACQUIRE);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeGameState(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return pk_port_state();
}
