#include "port_policy.h"

#include <math.h>
#include <string.h>

int pk_rate_equal(float a, float b)
{
    return isfinite(a) && isfinite(b) && fabsf(a - b) <= 0.05f;
}

static int rate_less(float a, float b)
{
    return a < b && !pk_rate_equal(a, b);
}

int pk_display_rates(const pk_mode *modes, int count, int width, int height,
                     float *out, int out_cap)
{
    if (!modes || !out || count < 1 || out_cap < 1 || width < 8 || height < 8) return 0;
    int used = 0;
    for (int i = 0; i < count; ++i) {
        float hz = modes[i].refresh_hz;
        if (modes[i].width != width || modes[i].height != height) continue;
        if (!isfinite(hz) || hz < 1.0f || hz > 1000.0f) continue;
        int place = used;
        for (int j = 0; j < used; ++j) {
            if (pk_rate_equal(out[j], hz)) { place = -1; break; }
            if (rate_less(hz, out[j])) { place = j; break; }
        }
        if (place < 0) continue;
        if (used < out_cap) ++used;
        else if (place == used) continue;
        for (int j = used - 1; j > place; --j) out[j] = out[j - 1];
        out[place] = hz;
    }
    return used;
}

float pk_select_refresh(const float *rates, int count, float saved, float current)
{
    if (!rates || count < 1) return 60.0f;
    for (int i = 0; i < count; ++i) if (pk_rate_equal(rates[i], saved)) return rates[i];
    for (int i = 0; i < count; ++i) if (pk_rate_equal(rates[i], current)) return rates[i];
    return rates[0];
}

float pk_resolve_cap(float saved_cap, int legacy_index, float selected_refresh, int *migrated)
{
    static const float legacy[] = {30.0f, 45.0f, 60.0f, 0.0f};
    if (migrated) *migrated = 0;
    float cap = saved_cap;
    if (cap == PK_FPS_HALF || cap == PK_FPS_THIRD) return cap;
    if (!(cap >= 0.0f) && legacy_index >= 0 && legacy_index < 4) {
        cap = legacy[legacy_index];
        if (migrated) *migrated = 1;
    }
    if (!(cap >= 0.0f)) cap = 60.0f;
    if (cap > 0.0f && cap < 1.0f) cap = 60.0f;
    if (cap > 1000.0f) cap = 1000.0f;
    (void)selected_refresh;
    return cap;
}

float pk_applied_cap(float cap, float selected_refresh)
{
    if (cap > 0.0f) return cap;
    if (!(selected_refresh >= 1.0f && selected_refresh <= 1000.0f)) selected_refresh = 60.0f;
    if (cap == PK_FPS_HALF) return selected_refresh / 2.0f;
    if (cap == PK_FPS_THIRD) return selected_refresh / 3.0f;
    return selected_refresh;
}

int pk_back_action(int settings_open, int editor_open, int game_started)
{
    if (settings_open) return PK_BACK_CLOSE_SETTINGS;
    if (editor_open) return PK_BACK_CLOSE_EDITOR;
    if (!game_started) return PK_BACK_IGNORE;
    return PK_BACK_ESCAPE;
}

void pk_menu_key_args(int down, uint32_t vk, uint32_t scan, pk_menu_key *out)
{
    if (!out) return;
    out->msg = 0;
    out->wparam = 0;
    out->lparam = 0;
    if ((vk & 0xFFu) == 0) return;
    vk &= 0xFFu;
    scan &= 0x1FFu;
    out->msg = down ? 0x100u : 0x101u;
    out->wparam = vk;
    out->lparam = 1u | (scan << 16) | (down ? 0u : 0xC0000000u);
}

int pk_gesture(float moved_px, float slop_px, int held_ms, int hold_ms, int cancelled)
{
    if (cancelled) return PK_GESTURE_CANCEL;
    if (!(slop_px > 0.0f)) slop_px = 16.0f;
    if (moved_px > slop_px) return PK_GESTURE_DRAG;
    if (hold_ms > 0 && held_ms >= hold_ms) return PK_GESTURE_HOLD;
    return PK_GESTURE_TAP;
}

int pk_click_hold_up(int down_delivered, uint32_t down_frame, uint32_t now_frame)
{
    if (!down_delivered) return 0;
    return now_frame - down_frame < 2u;
}

int pk_menu_edge_held(uint32_t stamp, uint32_t logic_now)
{
    return logic_now - stamp == 0u;
}

uint32_t pk_audio_retry_ms(int failures)
{
    if (failures < 1) return 0;
    uint32_t delay = 20u;
    for (int i = 1; i < failures && delay < 2000u; ++i) delay *= 2u;
    return delay > 2000u ? 2000u : delay;
}

int pk_audio_log_ok(uint32_t *lines, uint64_t *window_start_ms, uint64_t now_ms)
{
    if (!lines || !window_start_ms) return 0;
    if (now_ms - *window_start_ms >= 10000u || now_ms < *window_start_ms) {
        *window_start_ms = now_ms;
        *lines = 0;
    }
    if (*lines >= 8u) return 0;
    ++*lines;
    return 1;
}

const char *pk_exit_reason(int reason)
{
    switch (reason) {
    case 0: return "unknown";
    case 1: return "the game closed itself";
    case 2: return "killed by a signal";
    case 3: return "killed by Android for low memory";
    case 4: return "Java crash";
    case 5: return "native crash";
    case 6: return "not responding";
    case 7: return "initialization failure";
    case 8: return "a permission changed";
    case 9: return "killed for excessive resource use";
    case 10: return "stopped by the user";
    case 11: return "stopped with the user";
    case 12: return "a dependency died";
    case 13: return "other";
    case 14: return "freezer";
    case 15: return "package state changed";
    case 16: return "package updated";
    default: return "unlisted";
    }
}

int pk_text_byte(uint32_t codepoint)
{
    if (codepoint >= 0x0410u && codepoint <= 0x044Eu) return (int)(codepoint - 0x0350u);
    if (codepoint == 0x044Fu) return 0xBE; /* The Russian font uses this slot for я. */
    if (codepoint == 0x0401u) return 0xA8;
    if (codepoint == 0x0451u) return 0xB8;
    switch (codepoint) {
    case 0x0104: return 0xA5; /* Ą */
    case 0x0105: return 0xB1; /* ą */
    case 0x0106: return 0xC6; /* Ć */
    case 0x0107: return 0xE6; /* ć */
    case 0x0118: return 0xCA; /* Ę */
    case 0x0119: return 0xEA; /* ę */
    case 0x0141: return 0xA3; /* Ł */
    case 0x0142: return 0xB3; /* ł */
    case 0x0143: return 0xD1; /* Ń */
    case 0x0144: return 0xF1; /* ń */
    case 0x00D3: return 0xD3; /* Ó */
    case 0x00F3: return 0xF3; /* ó */
    case 0x015A: return 0x8C; /* Ś */
    case 0x015B: return 0x9C; /* ś */
    case 0x0179: return 0x8F; /* Ź */
    case 0x017A: return 0x9F; /* ź */
    case 0x017B: return 0xAF; /* Ż */
    case 0x017C: return 0xBF; /* ż */
    default: break;
    }
    if (codepoint >= 32u && codepoint <= 255u && codepoint != 127u) return (int)codepoint;
    return -1;
}

int pk_text_action(uint32_t codepoint)
{
    if (codepoint == 8u) return PK_TEXT_BACKSPACE;
    if (codepoint == 127u) return PK_TEXT_DELETE;
    if (codepoint == 10u || codepoint == 13u) return PK_TEXT_ENTER;
    return pk_text_byte(codepoint) >= 0 ? PK_TEXT_CHAR : PK_TEXT_NONE;
}

void pk_render_size(uint32_t width, uint32_t height, uint32_t percent, uint32_t *out_w, uint32_t *out_h)
{
    uint32_t a = width, b = height;
    while (b) {
        uint32_t remainder = a % b;
        a = b;
        b = remainder;
    }
    uint32_t units = a ? (a * percent + 50) / 100 : 0;
    if (a && !units) units = 1;
    *out_w = a ? (width / a) * units : width;
    *out_h = a ? (height / a) * units : height;
}

int pk_pointer_client(float nx, float ny, int client_w, int client_h,
                      int window_w, int window_h, int *x, int *y)
{
    if (!x || !y || client_w <= 0 || client_h <= 0 || window_w <= 0 || window_h <= 0) return 0;
    if (!isfinite(nx) || !isfinite(ny)) return 0;
    float scale = fminf((float)window_w / (float)client_w, (float)window_h / (float)client_h);
    if (!(scale > 0.f)) return 0;
    float px = (nx * (float)window_w - ((float)window_w - (float)client_w * scale) * 0.5f) / scale;
    float py = (ny * (float)window_h - ((float)window_h - (float)client_h * scale) * 0.5f) / scale;
    if (px < 0.f || py < 0.f || px >= (float)client_w || py >= (float)client_h) return 0;
    *x = (int)px;
    *y = (int)py;
    return 1;
}

int pk_msaa_query_format(int has_internal, int render_target, int depth,
                         int block_bytes, int stencil, uint32_t format)
{
    if (!has_internal || (!render_target && !depth) || block_bytes) return 0;
    if (stencil && format != 75u && format != 77u) return 0;
    return 1;
}

int pk_guest_ptr_live(uint32_t ptr)
{
    return ptr != 0;
}

int pk_msaa_defer_depth_discard(int rt0_samples, int scene_samples, int backbuffer_samples)
{
    return rt0_samples > 1 || scene_samples > 1 || backbuffer_samples > 1;
}

void pk_surface_client(int window_w, int window_h, int client_w, int client_h,
                       int *out_w, int *out_h)
{
    if (!out_w || !out_h) return;
    if (client_w > 0 && client_h > 0) {
        *out_w = client_w;
        *out_h = client_h;
        return;
    }
    *out_w = window_w > 0 ? window_w : 0;
    *out_h = window_h > 0 ? window_h : 0;
}

int pk_false_gamepad(const char *name)
{
    if (!name || !name[0]) return 0;
    char lower[128];
    size_t n = strlen(name);
    if (n >= sizeof lower) n = sizeof lower - 1;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    lower[n] = 0;
    if (strstr(lower, "fingerprint")) return 1;
    if (strncmp(lower, "uinput-fpc", 10) == 0) return 1;
    if (strncmp(lower, "uinput-goodix", 13) == 0) return 1;
    return 0;
}
