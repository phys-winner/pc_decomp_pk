/* Boss-health ring geometry. HUD::DrawBossHealth (sub_1008E450) blits one
 * screen quad through the shared drawer sub_1008B830. Width is multiplied by
 * screen_w/1024 and height by screen_h/768, so on a widescreen the ring is an
 * ellipse around the round emblem Port.lua already keeps circular.
 * The lifter applies this to that call's X and WIDTH only (guest 0x1008EBDD).
 * Y is the top anchor -2 and stays on the height scale, as does the height.
 */
#ifndef PAINKILLER_HUD_BOSS_H
#define PAINKILLER_HUD_BOSS_H

static inline void pk_hud_fit_boss_apply(float *x, float *width, float screen_w, float screen_h)
{
    float sx, sy, px, pw;
    if (!x || !width) return;
    if (!(screen_w > 0.0f) || !(screen_h > 0.0f)) return;
    sx = screen_w / 1024.0f;
    sy = screen_h / 768.0f;
    /* Port.lua HudFit: a screen that is not wider than 4:3 is left alone. */
    if (!(sx > 0.0f) || sy >= sx * 0.98f) return;
    px = *x;
    pw = *width;
    *x = screen_w * 0.5f + (px / sx - 512.0f) * sy;
    *width = pw * (sy / sx);
}

#endif
