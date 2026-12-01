/* Drives android/host/port_policy.c from its real entry points. */
#include "../android/host/port_policy.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void expect(int condition, const char *name)
{
    if (condition) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    ++failures;
}

int main(void)
{
    pk_mode modes[] = {
        {2400, 1080, 120.000004f},
        {2400, 1080, 60.0f},
        {2400, 1080, 60.000004f},
        {1920, 1080, 144.0f},
        {2400, 1080, 90.0f},
        {2400, 1080, 48.0f},
    };
    float rates[8];
    int n = pk_display_rates(modes, 6, 2400, 1080, rates, 8);
    expect(n == 4, "physical size drops the other resolution");
    expect(pk_rate_equal(rates[0], 48.0f) && pk_rate_equal(rates[1], 60.0f) &&
           pk_rate_equal(rates[2], 90.0f) && pk_rate_equal(rates[3], 120.000004f),
           "rates sorted and 60 deduped");
    pk_mode only = {1080, 2400, 40.0f};
    expect(pk_display_rates(&only, 1, 1080, 2400, rates, 8) == 1, "single mode kept");
    expect(pk_rate_equal(pk_select_refresh(rates, 1, 60.0f, 40.0f), 40.0f), "unknown saved uses current");

    float panel[4];
    n = pk_display_rates(modes, 6, 2400, 1080, panel, 4);
    float saved_refresh = pk_select_refresh(panel, n, 120.0f, 60.0f);
    expect(pk_rate_equal(saved_refresh, 120.000004f), "fractional 120 matches saved 120");
    int migrated = 0;
    float cap = pk_resolve_cap(60.0f, 3, saved_refresh, &migrated);
    expect(cap == 60.0f && !migrated, "120 Hz panel keeps saved 60 cap");
    expect(pk_applied_cap(cap, saved_refresh) == 60.0f, "applied cap stays 60");
    cap = pk_resolve_cap(PK_FPS_UNSET, 3, saved_refresh, &migrated);
    expect(migrated && cap == 0.0f, "legacy index 3 migrates to follow");
    expect(pk_rate_equal(pk_applied_cap(cap, saved_refresh), 120.000004f), "follow uses the panel");
    cap = pk_resolve_cap(PK_FPS_UNSET, -1, 60.0f, &migrated);
    expect(!migrated && cap == 60.0f, "default cap is 60");
    cap = pk_resolve_cap((float)PK_FPS_UNLIMITED, -1, 60.0f, &migrated);
    expect(cap == (float)PK_FPS_UNLIMITED && pk_applied_cap(cap, 60.0f) == (float)PK_FPS_UNLIMITED, "no limit survives");
    cap = pk_resolve_cap(PK_FPS_HALF, 3, 90.0f, &migrated);
    expect(cap == PK_FPS_HALF && !migrated && pk_applied_cap(cap, 90.0f) == 45.0f, "half uses the panel");
    cap = pk_resolve_cap(PK_FPS_THIRD, -1, 60.0f, &migrated);
    expect(cap == PK_FPS_THIRD && pk_applied_cap(cap, 60.0f) == 20.0f, "third uses the panel");
    expect(pk_rate_equal(pk_applied_cap(cap, 100.0f), 100.0f / 3.0f), "fractional third is preserved");
    uint32_t render_w, render_h;
    pk_render_size(2340, 1080, 50, &render_w, &render_h);
    expect(render_w == 1170 && render_h == 540, "50 percent of a 13:6 display");
    pk_render_size(2340, 1080, 67, &render_w, &render_h);
    expect(render_w * 1080 == render_h * 2340, "rounded render size preserves the exact display aspect");
    pk_render_size(2411, 1081, 50, &render_w, &render_h);
    expect(render_w == 2411 && render_h == 1081, "a coprime size has one exact match");

    expect(pk_back_action(1, 1, 1) == PK_BACK_CLOSE_SETTINGS, "back closes settings first");
    expect(pk_back_action(0, 1, 1) == PK_BACK_CLOSE_EDITOR, "back closes the editor next");
    expect(pk_back_action(0, 0, 0) == PK_BACK_IGNORE, "back before start is not escape");
    expect(pk_back_action(0, 0, 1) == PK_BACK_ESCAPE, "back then sends escape");
    pk_menu_key menu_key;
    pk_menu_key_args(1, 0x1B, 0x01, &menu_key);
    expect(menu_key.msg == 0x100u && menu_key.wparam == 0x1Bu &&
           menu_key.lparam == (1u | (0x01u << 16)),
           "escape down is the menu WM_KEYDOWN");
    pk_menu_key_args(0, 0x1B, 0x01, &menu_key);
    expect(menu_key.msg == 0x101u && menu_key.wparam == 0x1Bu &&
           (menu_key.lparam & 0xC0000000u) == 0xC0000000u &&
           ((menu_key.lparam >> 16) & 0x1FFu) == 0x01u,
           "escape up is the menu WM_KEYUP");
    pk_menu_key_args(1, 0, 1, &menu_key);
    expect(menu_key.msg == 0, "vk 0 is not a menu key");
    pk_menu_key_args(1, 0x25, 0x14B, &menu_key);
    expect(menu_key.msg == 0x100u && ((menu_key.lparam >> 16) & 0x1FFu) == 0x14Bu,
           "arrow scan stays in the menu lparam");

    expect(pk_gesture(0, 16, 40, 450, 0) == PK_GESTURE_TAP, "short release is a tap");
    expect(pk_gesture(20, 16, 40, 450, 0) == PK_GESTURE_DRAG, "slop is a drag");
    expect(pk_gesture(2, 16, 450, 450, 0) == PK_GESTURE_HOLD, "still hold is not a tap");
    expect(pk_gesture(0, 16, 800, 450, 1) == PK_GESTURE_CANCEL, "cancel drops the gesture");

    expect(pk_click_hold_up(1, 10, 10) == 1, "same frame holds the up");
    expect(pk_click_hold_up(1, 10, 11) == 1, "next frame still holds the up");
    expect(pk_click_hold_up(1, 10, 12) == 0, "two frames later the up is delivered");
    expect(pk_click_hold_up(0, 10, 10) == 0, "up without a down is not held");
    expect(pk_menu_edge_held(5, 5) == 1, "same logic tick holds a menu edge");
    expect(pk_menu_edge_held(5, 6) == 0, "the next logic tick releases a menu edge");
    expect(pk_menu_edge_held(0, 0) == 1, "a stamp before any tick still waits");
    expect(pk_menu_edge_held(0xffffffffu, 0) == 0, "wrap by one tick releases");
    expect(pk_menu_edge_held(1, 0) == 0, "a wrapped counter is not a signed wait");

    expect(pk_audio_retry_ms(0) == 0, "no delay before a failure");
    expect(pk_audio_retry_ms(1) == 20, "first retry is 20 ms");
    expect(pk_audio_retry_ms(2) == 40, "second retry doubles");
    expect(pk_audio_retry_ms(8) == 2000, "retry caps at 2 s");
    uint32_t lines = 0;
    uint64_t window = 0;
    int logged = 0;
    for (int i = 0; i < 10; ++i) logged += pk_audio_log_ok(&lines, &window, 1000);
    expect(logged == 8, "at most eight audio lines in a window");
    expect(pk_audio_log_ok(&lines, &window, 11000) == 1, "a new window logs again");

    expect(strcmp(pk_exit_reason(5), "native crash") == 0, "native crash reason");
    expect(strcmp(pk_exit_reason(99), "unlisted") == 0, "unknown exit reason");
    expect(pk_false_gamepad("oplus_fp_input") == 0, "keyboard-only scanner name is not enough");
    expect(pk_false_gamepad("uinput-goodix") == 1, "goodix scanner");
    expect(pk_false_gamepad("Fingerprint") == 1, "fingerprint name");
    expect(pk_false_gamepad("Xbox Wireless Controller") == 0, "a real pad stays");
    expect(pk_text_action(8) == PK_TEXT_BACKSPACE, "backspace");
    expect(pk_text_action(13) == PK_TEXT_ENTER, "enter");
    expect(pk_text_action(127) == PK_TEXT_DELETE, "delete");
    expect(pk_text_action('A') == PK_TEXT_CHAR && pk_text_byte('A') == 'A', "ascii letter");
    expect(pk_text_byte(0x0142) == 0xB3, "polish l-stroke is cp1250");
    expect(pk_text_action(0x1F600) == PK_TEXT_NONE, "emoji is not a game character");

    int sx = 0, sy = 0;
    pk_surface_client(2340, 1080, 1560, 720, &sx, &sy);
    expect(sx == 1560 && sy == 720, "a new window keeps the game client");
    pk_surface_client(2340, 1080, 0, 0, &sx, &sy);
    expect(sx == 2340 && sy == 1080, "no client yet adopts the window");
    int px = 0, py = 0;
    float nx = 1100.f / 2340.f, ny = 674.f / 1080.f;
    expect(pk_pointer_client(nx, ny, 1560, 720, 2340, 1080, &px, &py) == 1, "menu tap maps");
    expect(px == 733 && py == 449, "tap lands on the client row, not the window pixel");
    expect(pk_pointer_client(nx, ny, 2340, 1080, 2340, 1080, &px, &py) == 1, "window-sized client is 1:1");
    expect(px == 1100 && py == 674, "a client that matches the window keeps the touch pixel");

    expect(pk_msaa_query_format(1, 0, 1, 0, 1, 75) == 1, "D24S8 is queried for samples");
    expect(pk_msaa_query_format(1, 0, 1, 0, 1, 77) == 1, "D24X8 stays queried");
    expect(pk_msaa_query_format(1, 0, 1, 0, 1, 82) == 0, "other stencil formats stay out");
    expect(pk_msaa_query_format(1, 1, 0, 0, 0, 21) == 1, "A8R8G8B8 color is queried");
    expect(pk_msaa_query_format(0, 1, 0, 0, 0, 21) == 0, "a format with no GL image is not queried");
    expect(pk_guest_ptr_live(0) == 0, "a released D3Dev texture is not locked");
    expect(pk_guest_ptr_live(0x14u) == 1, "a live texture pointer is locked");
    expect(pk_msaa_defer_depth_discard(0, 0, 0) == 0, "single-sample present still discards depth first");
    expect(pk_msaa_defer_depth_discard(1, 0, 0) == 0, "one sample is not a multisample pass");
    expect(pk_msaa_defer_depth_discard(0, 0, 4) == 1, "x4 backbuffer keeps color until resolve");
    expect(pk_msaa_defer_depth_discard(4, 0, 4) == 1, "a multisample color target defers the discard");
    expect(pk_msaa_defer_depth_discard(0, 4, 0) == 1, "a multisample 3D scene defers the discard");

    if (failures) {
        fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
