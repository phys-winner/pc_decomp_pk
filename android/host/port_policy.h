/* Pure port decisions. No JNI, no files, no GL. Tests and the host share this. */
#ifndef PK_PORT_POLICY_H
#define PK_PORT_POLICY_H

#include <stddef.h>
#include <stdint.h>

typedef struct pk_mode {
    int32_t width;
    int32_t height;
    float refresh_hz;
} pk_mode;

/* Rates of modes whose size is the current physical size. Sorted, unique
 * within 0.05 Hz. One reported rate is a valid list. Returns the count. */
int pk_display_rates(const pk_mode *modes, int count, int width, int height,
                     float *out, int out_cap);

/* 1 when two panel rates are the same choice (60 and 60.000004). */
int pk_rate_equal(float a, float b);

/* Pick the saved refresh from the collected list. An unknown value keeps the
 * current mode rate when that rate is in the list, otherwise the first rate. */
float pk_select_refresh(const float *rates, int count, float saved, float current);

/* PK_FPS_UNLIMITED (the largest accepted cap) turns the limiter off for
 * benchmarks: no deadline wait, swap interval 0, a non-FIFO swapchain. */
enum {
    PK_FPS_THIRD = -3, PK_FPS_HALF = -2, PK_FPS_UNSET = -1,
    PK_FPS_FOLLOW = 0, PK_FPS_UNLIMITED = 1000
};

/* saved_cap is a FPS number, or PK_FPS_UNSET. legacy_index is the old
 * 30/45/60/follow slot, or -1. Selecting a 120 Hz panel must not replace a
 * saved 60. Zero means follow the selected refresh. *migrated is 1 when the
 * legacy index supplied the value. */
float pk_resolve_cap(float saved_cap, int legacy_index, float selected_refresh, int *migrated);

/* Follow, half and third use the active panel rate. Fixed caps stay numeric. */
float pk_applied_cap(float cap, float selected_refresh);

enum {
    PK_BACK_IGNORE = 0,
    PK_BACK_CLOSE_SETTINGS = 1,
    PK_BACK_CLOSE_EDITOR = 2,
    PK_BACK_ESCAPE = 3
};

/* Settings, then the layout editor, then Escape only after the game starts. */
int pk_back_action(int settings_open, int editor_open, int game_started);

typedef struct pk_menu_key {
    uint32_t msg;
    uint32_t wparam;
    uint32_t lparam;
} pk_menu_key;

/* DIInputSystem::HandleMessages arguments for one key edge. The parchment
 * menu sets the message flag and then skips KeyboardTick, so a DirectInput
 * buffer entry never reaches it. vk 0 produces a zero message. scan is the
 * 9-bit lparam scan, extended bit included. */
void pk_menu_key_args(int down, uint32_t vk, uint32_t scan, pk_menu_key *out);

enum { PK_GESTURE_CANCEL = 0, PK_GESTURE_TAP = 1, PK_GESTURE_DRAG = 2, PK_GESTURE_HOLD = 3 };

/* A tap is the release. Movement past the slop is a drag. A still finger
 * held for hold_ms is a hold, and the release is not a tap. */
int pk_gesture(float moved_px, float slop_px, int held_ms, int hold_ms, int cancelled);

/* Present-frame rule: 1 when a queued button-up must stay down for two
 * presented frames. The keyboard pump still uses that bound. Menu clicks do
 * not; they use pk_menu_edge_held and the logic-tick counter. */
int pk_click_hold_up(int down_delivered, uint32_t down_frame, uint32_t now_frame);

/* 1 when a menu edge stamped with `stamp` must wait for another
 * DIInputSystem::Tick entry. Both values are pk_menu_logic_tick samples.
 * Unsigned equality is the wait, so a wrap to the same value waits one more
 * entry and every other distance delivers. */
int pk_menu_edge_held(uint32_t stamp, uint32_t logic_now);

/* Open retry after a lost audio route. The first failure waits 20 ms, then
 * the delay doubles up to 2000 ms. */
uint32_t pk_audio_retry_ms(int failures);

/* 1 when another disconnect line may be logged (at most 8 per 10 s). */
int pk_audio_log_ok(uint32_t *lines, uint64_t *window_start_ms, uint64_t now_ms);

/* ApplicationExitInfo reason codes (API 30). Unknown codes stay numeric. */
const char *pk_exit_reason(int reason);

/* 1 when the device name is a fingerprint scanner reported as a gamepad. */
int pk_false_gamepad(const char *name);

enum {
    PK_TEXT_NONE = 0,
    PK_TEXT_CHAR = 1,
    PK_TEXT_BACKSPACE = 2,
    PK_TEXT_DELETE = 3,
    PK_TEXT_ENTER = 4
};

/* Byte the game's MenuItemTextEdit::OnPrintable stores, or -1. ASCII and
 * Windows-1250 Polish letters. Delete and newlines are actions, not bytes. */
int pk_text_byte(uint32_t codepoint);

/* Maps one Unicode scalar from the Android keyboard onto the game editor. */
int pk_text_action(uint32_t codepoint);

/* A 0..1 touch on the window, into the centered client the game laid out.
 * Returns 0 when the point is outside that client. */
int pk_pointer_client(float nx, float ny, int client_w, int client_h,
                      int window_w, int window_h, int *x, int *y);

/* A new window does not replace a client the game already chose. A client of
 * 0 adopts the window. */
void pk_surface_client(int window_w, int window_h, int client_w, int client_h,
                       int *out_w, int *out_h);

/* Scale the physical dimensions in whole steps of the reduced aspect ratio. */
void pk_render_size(uint32_t width, uint32_t height, uint32_t percent, uint32_t *out_w, uint32_t *out_h);

/* 1 when a D3D format is asked for a multisample mask. D24S8 (75) is the
 * depth GraphicsDevice::SetMode writes; it shares GL_DEPTH24_STENCIL8 with
 * D24X8 (77). Leaving 75 out makes Reset of x4 fail after the textures were
 * already released. */
int pk_msaa_query_format(int has_internal, int render_target, int depth,
                         int block_bytes, int stencil, uint32_t format);

/* 0 when a D3Dev texture slot was released. DrawQuad still sees the type
 * bits and would lock a null pointer. */
int pk_guest_ptr_live(uint32_t ptr);

/* 1 when Present must resolve color before it invalidates depth. A
 * multisampled color target shares the tiler's open pass with depth, so
 * discarding depth first resolves black (Mali-G76, x4 Apply). Sample counts
 * are the current color target, the 3D scene, and the back buffer. */
int pk_msaa_defer_depth_discard(int rt0_samples, int scene_samples, int backbuffer_samples);

#endif
