#include "host.h"
#include <errno.h>
#include <strings.h>

extern int pk_port_menu_cursor(void);
extern uint32_t pk_port_map_crystal(void);

static uint32_t render_self;
static uint8_t render_cursor;
static int render_changed;

void pk_menu_render_before(void)
{
    render_self = g_ecx;
    render_changed = 0;
    if (!pk_port_menu_cursor() && render_self &&
        void_vm_writable(render_self + 0x3ADu, 1)) {
        render_cursor = MEM8(render_self + 0x3ADu);
        MEM8(render_self + 0x3ADu) = 0;
        render_changed = 1;
    }
}

void pk_menu_render_after(void)
{
    if (render_changed && void_vm_writable(render_self + 0x3ADu, 1))
        MEM8(render_self + 0x3ADu) = render_cursor;
    render_changed = 0;
}

extern void sub_1006FE00_lifted(void);
extern void sub_10066310_lifted(void);

void pk_menu_crystal_render(void)
{
    uint32_t item = g_ecx;
    if (!item || item != pk_port_map_crystal() || !void_vm_writable(item, 0x144u) ||
        MEM32(item) != 0x102B1FE0u || !MEM32(item + 0x140u)) {
        sub_10066310_lifted();
        return;
    }
    /* The crystal adds a second timed glow pass at +0x140. Keep the idle glow
     * steady while retaining the stock hover and pressed textures. */
    uint32_t base = MEM32(item + 0x134u), glow = MEM32(item + 0x140u);
    if (!MEM8(item + 0x8Au)) MEM32(item + 0x134u) = glow;
    MEM32(item + 0x140u) = 0;
    sub_10066310_lifted();
    MEM32(item + 0x134u) = base;
    MEM32(item + 0x140u) = glow;
}

/* MenuItem::DrawBackground places three pieces independently of its text. */
static void button_bounds(uint32_t item, int rect[4])
{
    float sx = MEMF(item + 0xE0u), sy = MEMF(item + 0xE4u);
    if (!(sx > 0 && sx <= 16 && sy > 0 && sy <= 16)) return;
    int count = (int)MEM32(item + 100u);
    if (MEM8(item + 104u) && MEM32(item + 40u) && MEM32(item + 44u) &&
        MEM32(item + 48u) && count > 0 && count <= 64) {
        int text_height = rect[3] - rect[1];
        for (uint32_t part = 0; part < 3; ++part) {
            uint32_t box = item + 52u + part * 16u;
            int x = (int)MEM32(box), y = (int)MEM32(box + 4u);
            int w = (int)MEM32(box + 8u), pad = (int)MEM32(box + 12u);
            if (x < -4096 || x > 4096 || y < -4096 || y > 4096 ||
                w <= 0 || w > 4096 || pad < 0 || pad > 4096) continue;
            int left = (int)(x * sx), top = (int)(y * sy);
            int right = left + (int)(w * sx) * (part == 1 ? count : 1);
            int bottom = top + (int)(pad * sy + text_height);
            if (left < rect[0]) rect[0] = left;
            if (top < rect[1]) rect[1] = top;
            if (right > rect[2]) rect[2] = right;
            if (bottom > rect[3]) rect[3] = bottom;
        }
    } else if (MEM32(item + 0x100u) == 1 && rect[2] > rect[0] && rect[3] > rect[1]) {
        /* Bare text buttons, including Save, Load and Back. */
        rect[0] -= (int)(20 * sx);
        rect[2] += (int)(20 * sx);
        rect[1] -= (int)(8 * sy);
        rect[3] += (int)(8 * sy);
    }
}

void pk_menu_hit(void)
{
    static uint64_t hover_busy_until;
    uint32_t item = g_ecx;
    int saved_errno = errno;
    if (!item || item > UINT32_MAX - 0x134u || !void_vm_writable(item, 0x134u) || !MEM8(item + 0x89u)) {
        sub_1006FE00_lifted();
        return;
    }
    static const uint32_t fields[] = {0x74u, 0x78u, 0xD8u, 0xDCu};
    int original[4];
    for (unsigned i = 0; i < 4; ++i) original[i] = (int)MEM32(item + fields[i]);
    int has_bounds = original[0] >= -32768 && original[0] <= 32768 &&
        original[1] >= -32768 && original[1] <= 32768 &&
        original[2] >= 0 && original[2] <= 32768 && original[3] >= 0 && original[3] <= 32768;
    if (has_bounds) {
        int rect[] = {original[0], original[1], original[0] + original[2], original[1] + original[3]};
        button_bounds(item, rect);
        MEM32(item + fields[0]) = (uint32_t)rect[0];
        MEM32(item + fields[1]) = (uint32_t)rect[1];
        MEM32(item + fields[2]) = (uint32_t)(rect[2] - rect[0]);
        MEM32(item + fields[3]) = (uint32_t)(rect[3] - rect[1]);
    }
    int hover_played = MEM8(item + 0x130u);
    uint64_t now = void_monotonic_ns();
    int suppress = !hover_played && now < hover_busy_until;
    if (suppress) MEM8(item + 0x130u) = 1;
    errno = saved_errno;
    sub_1006FE00_lifted();
    saved_errno = errno;
    if (has_bounds)
        for (unsigned i = 0; i < 4; ++i) MEM32(item + fields[i]) = (uint32_t)original[i];
    if (!suppress && !hover_played && MEM8(item + 0x130u)) {
        /* The engine plays these one-shot samples without retaining a voice.
         * The main menu's clips run up to 2624 ms and the map up to 2665 ms. */
        uint32_t name = MEM32(item + 280u), len = MEM32(item + 284u);
        uint64_t duration_ms = 2700;
        if (len > 0 && len < 96 && void_vm_readable(name, len + 1) && MEM8(name + len) == 0) {
            const char *sound = (const char *)GPTR(name);
            if (!strcasecmp(sound, "menu/menu/back-light-on")) duration_ms = 350;
            else if (!strcasecmp(sound, "menu/menu/option-light-on")) duration_ms = 600;
            else if (!strstr(sound, "_main") && !strstr(sound, "sign_pact")) duration_ms = 1100;
        }
        hover_busy_until = now + duration_ms * 1000000ull;
    }
    errno = saved_errno;
}
