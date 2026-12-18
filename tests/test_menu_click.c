/* Drives the real menu-click queue in android/host/input.c.
 * pk_inp_tick and pk_port_state come from android/host/pk_port.c.
 * pk_menu_edge_held comes from android/host/port_policy.c.
 * Present frames and logic ticks are the counters below; nothing sleeps.
 * Compile with tests/test_menu_click.py (host compiler, no extra packages). */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "host.h"
#include "input.h"
#include "hud_fit.h"

int pk_inp_tick(void);
void pk_port_tick(void);
int pk_port_state(void);
uint32_t pk_port_map_crystal(void);

uint32_t g_eax, g_ecx, g_edx;
uint8_t pk_test_guest[65536];
int pk_test_mkdir_unused(const char *path) { (void)path; return 0; }

static int failures;
static uint32_t present_frame = 10;
static int post_down, post_up;

static void expect(int condition, const char *name)
{
    if (condition) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    ++failures;
}

int pkr_frame_live(void) { return 1; }
uint32_t pkr_frame_now(void) { return present_frame; }
uint32_t void_window_main(void) { return 1; }
void void_post_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    (void)hwnd; (void)wparam; (void)lparam;
    if (msg == 0x201u) ++post_down;
    if (msg == 0x202u) ++post_up;
}
void void_log(const char *fmt, ...) { (void)fmt; }
uint64_t void_monotonic_ns(void) { return 1000000; }
uint32_t void_tick_ms(void) { return 1; }
int void_vm_readable(uint32_t address, uint32_t size) { (void)address; (void)size; return 1; }
int void_vm_writable(uint32_t address, uint32_t size) { (void)address; (void)size; return 1; }
void_fn void_dispatch_find(uint32_t va) { (void)va; return 0; }
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int stdcall_pops)
{
    (void)va; (void)nargs; (void)args; (void)stdcall_pops; return 0;
}
uint32_t void_call_guest_this(uint32_t va, uint32_t this_ptr, int nargs, const uint32_t *args)
{
    (void)va; (void)this_ptr; (void)nargs; (void)args; return 0;
}
void void_regs_save(void_regs *regs) { (void)regs; }
void void_regs_load(const void_regs *regs) { (void)regs; }
int pk_pad_page;
void pk_text_drain(void) {}
void crashday_text_editor_request(uint32_t epoch) { (void)epoch; }
int void_android_touch_only(void) { return 1; }
uint32_t void_gstrdup(const char *text) { (void)text; return 0; }
void void_gfree(uint32_t va) { (void)va; }
void pk_weapon_fov_set(int degrees) { (void)degrees; }
void pkr_bench_request(int seconds, const char *label) { (void)seconds; (void)label; }
int void_touch_game_read(uint32_t out[4]) { (void)out; return 0; }
int void_touch_game_details(uint32_t out[2]) { (void)out; return 0; }
int void_touch_weapon_request(uint32_t request) { (void)request; return 0; }
int void_touch_steer(float out[3], uint32_t *flags) { (void)out; (void)flags; return 0; }
int void_touch_ui_mouse(uint32_t out[2]) { (void)out; return -1; }
int void_touch_ui_control(void) { return 1; }
int void_touch_ui_scroll(int steps) { (void)steps; return -1; }
int void_machine_is_owned(void) { return 0; }
uint8_t *void_android_asset_load(const char *name, size_t *size)
{
    (void)name;
    if (size) *size = 0;
    return 0;
}

static int mark_down, mark_up;

static void mark_posts(void)
{
    mark_down = post_down;
    mark_up = post_up;
}

static void take_edges(int *down, int *up)
{
    void_input_event ev[32];
    int n = void_input_mouse_events(ev, 32, 0);
    int d = 0, u = 0, other = 0;
    for (int i = 0; i < n; ++i) {
        if (ev[i].ofs != 12u) { ++other; continue; }
        if (ev[i].data & 0x80u) ++d;
        else ++u;
    }
    expect(other == 0, "mouse ring has no extra edge beside the button");
    expect(post_down - mark_down == d && post_up - mark_up == u,
           "posted WM_LBUTTON matches the single ring delivery");
    mark_posts();
    *down = d;
    *up = u;
}

static int left_down(void)
{
    return (void_input_key_state(0x01) & 0x8000) != 0;
}

static void map_screens(int menu)
{
    memset(pk_test_guest, 0, sizeof pk_test_guest);
    MEM32(0x14FEBE68u) = 0x1000;
    MEM32(0x1000u + 0xF0u) = 0x2000;
    MEM32(0x2000u + 0x5D6BD0u) = 0x6000;
    MEM32(0x2000u + 0x5D6BD4u) = 0x3000;
    MEM32(0x2000u + 0x5D6BD8u) = 0x4000;
    MEM32(0x2000u + 0x5D6BDCu) = 0x5000;
    MEM8(0x3000u + 0x3ACu) = (uint8_t)(menu ? 1 : 0);
}

int main(void)
{
    int d = 0, u = 0;
    expect(pk_port_state() != 0, "before a screen read the port is not world mode");
    expect(pk_menu_logic_tick() == 0, "logic counter starts at zero");

    void_input_key(0x1B, 1);
    void_input_key(0x1B, 0);
    void_input_pump();
    expect((void_input_key_state(0x1B) & 0x8000) != 0, "escape up still waits on the present frame");
    present_frame += 1;
    void_input_pump();
    expect((void_input_key_state(0x1B) & 0x8000) != 0, "one present does not release the key");
    present_frame += 1;
    void_input_pump();
    expect((void_input_key_state(0x1B) & 0x8000) == 0, "two presents release the key");

    present_frame += 40;
    void_input_mouse_warp(20, 30);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    present_frame += 40;
    mark_posts();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0, "burst: many presents and no logic tick deliver nothing");
    expect(!left_down(), "burst: the press is not down yet");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 1 && u == 0 && left_down(), "burst: the tick after the warp delivers only down");
    present_frame += 40;
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0 && left_down(), "burst: presents do not release the up");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 1 && !left_down(), "burst: the next tick delivers only up");

    /* Frozen presents, ticks still run: the old present wait never releases. */
    uint32_t frozen = present_frame;
    void_input_mouse_warp(25, 35);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0, "frozen present: same tick keeps the tap queued");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 1 && u == 0 && present_frame == frozen, "frozen present: a logic tick still delivers down");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 1 && present_frame == frozen, "frozen present: the up is not stuck");

    void_input_mouse_warp(50, 60);
    pk_inp_tick();
    pk_inp_tick();
    pk_inp_tick();
    present_frame += 30;
    void_input_mouse_warp(50, 60);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    present_frame += 30;
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0, "zero-delta warp: a stale stamp is not reused");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 1 && u == 0, "zero-delta warp: the next tick delivers down");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 1 && !left_down(), "zero-delta warp: the up follows on the tick after down");

    void_input_mouse_warp(70, 80);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    void_input_mouse_warp(90, 100);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 1 && u == 0, "two taps: first tick is only the first down");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 1, "two taps: next tick is only the first up");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 1 && u == 0, "two taps: the second down is not in the up's tick");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 1 && !left_down(), "two taps: the second up is its own tick");

    void_input_mouse_warp(15, 15);
    void_input_mouse_button(0, 1);
    pk_inp_tick();
    void_input_mouse_warp(400, 300);
    present_frame += 20;
    void_input_pump();
    take_edges(&d, &u);
    {
        uint32_t x = 0, y = 0;
        void_input_cursor(&x, &y);
        expect(d == 1 && u == 0 && x == 400 && y == 300,
               "drag: a later warp does not postpone the queued down");
    }
    void_input_mouse_warp(400, 300);
    void_input_mouse_button(0, 0);
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0 && left_down(), "drag release: same-pixel up warp does not deliver up yet");
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 1 && !left_down(), "drag release: up arrives on the following tick");

    void_input_mouse_warp(30, 40);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    pk_input_end_pointer();
    pk_inp_tick();
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0 && !left_down(), "end pointer drops a queued menu tap");

    map_screens(1);
    pk_port_tick();
    expect(pk_port_state() == 1, "engine menu flag is pointer mode");
    {
        /* Synchronous activation may draw before the next message pump. */
        float x = 876.0f, width = 1212.0f;
        MEM8(0x5000u) = 1;
        MEM32(0x5000u + 60u) = 0x7000u;
        expect(pk_port_state() == 1 && pk_port_screen_state() == 9,
               "map activation is visible before publishing the next input state");
        pk_hud_fit_slot(&x, &width, 2424.0f, 1080.0f);
        expect(x == 876.0f && width == 1212.0f,
               "first map sketch is stretched before the message pump");
        expect(pk_port_map_crystal() == 0x7000u,
               "first map crystal uses the steady glow before the message pump");
        MEM8(0x5000u) = 0;
        MEM8(0x3000u + 0x88u) = 1;
        expect(pk_port_state() == 1 && pk_port_screen_state() == 3,
               "synchronous loading reads its current flag without publishing input");
        expect(pk_port_map_crystal() == 0,
               "closing the map stops its crystal override immediately");
        MEM8(0x3000u + 0x88u) = 0;
        MEM8(0x4000u) = 1;
        pk_hud_fit_slot_px(&x, &width, 2424.0f, 1080.0f);
        expect(x == 876.0f && width == 1212.0f && pk_port_state() == 1,
               "first board image and hit keep the stretched rectangle");
        MEM8(0x4000u) = 0;
        pk_hud_fit_slot(&x, &width, 2424.0f, 1080.0f);
        expect(width < 1212.0f && pk_port_screen_state() == 1,
               "returning to ordinary menus fits immediately without a state tick");
        MEM8(0x3000u + 0x3ACu) = 0;
        MEM8(0x5000u) = 1;
        pk_port_tick();
        MEM8(0x5000u) = 0;
        MEM8(0x3000u + 0x88u) = 1;
        expect(pk_port_state() == 8 && pk_port_screen_state() == 2 && !pk_port_map_crystal(),
               "map-to-loading reads the new screen while published input still says map");
        map_screens(1);
        pk_port_tick();
    }
    void_input_mouse_warp(30, 40);
    void_input_mouse_button(0, 1);
    void_input_mouse_button(0, 0);
    map_screens(0);
    pk_port_tick();
    expect(pk_port_state() == 0, "leaving the menu reaches world mode");
    pk_inp_tick();
    pk_inp_tick();
    void_input_pump();
    take_edges(&d, &u);
    expect(d == 0 && u == 0 && !left_down(), "menu transition cancels the queued tap");

    {
        uint32_t before = pk_menu_logic_tick();
        uint32_t presents = present_frame;
        void_input_mouse_warp(200, 220);
        void_input_mouse_button(0, 1);
        void_input_mouse_button(0, 0);
        void_input_pump();
        take_edges(&d, &u);
        expect(d == 1 && u == 1 && !left_down(), "game mode delivers down and up in one pump");
        expect(pk_menu_logic_tick() == before && present_frame == presents,
               "game mode does not wait for a logic tick or a present");
    }

    expect(pk_inp_tick() == 0, "the tick hook does not skip the guest Tick");
    if (failures) {
        printf("%d FAIL\n", failures);
        return 1;
    }
    puts("PASS menu click logic-tick schedule");
    return 0;
}
