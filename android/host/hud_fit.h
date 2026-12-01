/* Widescreen fitting for native HUD quads that do not go through Port.lua.
 * screen_w / screen_h are the viewport floats at 0x103E9DE8 / 0x103E9DEC
 * (full pixel width and height, the same pair the boss ring uses).
 * A screen that is not wider than 4:3 is left unchanged.
 */
#ifndef PAINKILLER_HUD_FIT_H
#define PAINKILLER_HUD_FIT_H

#include <stdint.h>

/* Draw/hit run on the game thread, including before the next message pump. */
extern int pk_port_screen_state(void);

static inline int pk_hud_wide(float screen_w, float screen_h, float *sx, float *sy)
{
    float x_scale, y_scale;
    /* MagicBoard (4) and map (8) keep their original stretched art and hits. */
    if (pk_port_screen_state() & (4 | 8)) return 0;
    if (!(screen_w > 0.0f) || !(screen_h > 0.0f)) return 0;
    x_scale = screen_w / 1024.0f;
    y_scale = screen_h / 768.0f;
    if (!(x_scale > 0.0f) || y_scale >= x_scale * 0.98f) return 0;
    if (sx) *sx = x_scale;
    if (sy) *sy = y_scale;
    return 1;
}

/* MagicBoard::DrawCounter anchors every digit and both plates to the right
 * edge of the 1024 grid. Per-quad zones would split the row: two digit centers
 * fall in the center band and the rest in the right band.
 */
static inline void pk_hud_fit_right(float *x, float *width, float screen_w, float screen_h)
{
    float sx, sy, px, pw;
    if (!x || !width) return;
    if (!pk_hud_wide(screen_w, screen_h, &sx, &sy)) return;
    px = *x;
    pw = *width;
    *x = screen_w - (1024.0f - px / sx) * sy;
    *width = pw * (sy / sx);
}

/* Keep the center of a quad inside the rectangle the stretched layout already
 * chose, and give it the height scale. Full-bleed plates (virtual width >= 900)
 * stay stretched so a sketch's frame does not shrink.
 */
static inline void pk_hud_fit_slot(float *x, float *width, float screen_w, float screen_h)
{
    float sx, sy, px, pw, fitted;
    if (!x || !width) return;
    if (!pk_hud_wide(screen_w, screen_h, &sx, &sy)) return;
    px = *x;
    pw = *width;
    if (!(pw > 0.0f) || pw / sx >= 900.0f) return;
    fitted = pw * (sy / sx);
    *x = px + (pw - fitted) * 0.5f;
    *width = fitted;
}

/* Image buttons store integer x and width. Draw and hit both chop toward zero,
 * which is what fistp does after `or ah, 0xc`.
 */
static inline void pk_hud_fit_slot_px(float *x, float *width, float screen_w, float screen_h)
{
    pk_hud_fit_slot(x, width, screen_w, screen_h);
    if (x) *x = (float)(int32_t)*x;
    if (width) *width = (float)(int32_t)*width;
}

#endif
