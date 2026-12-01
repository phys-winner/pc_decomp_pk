/* Geometry for the native HUD fit used by the lifter hooks in
 * tools/lift_painkiller.py (pk_hud_fit_right / pk_hud_fit_slot / pk_hud_fit_slot_px).
 * cc -std=c11 tests/test_hud_fit.c -o build/test_hud_fit && build/test_hud_fit
 */
#include "../android/host/hud_fit.h"

#include <stdio.h>

static int failures;
static int port_state;

int pk_port_screen_state(void) { return port_state; }

static void expect(int condition, const char *name)
{
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) ++failures;
}

static int near(float a, float b)
{
    float d = a - b;
    if (d < 0) d = -d;
    return d < 0.02f;
}

static void right_at(float screen_w, float screen_h, float scale, const char *label)
{
    const float digits[] = {724.0f, 752.0f, 782.0f, 810.0f, 840.0f, 868.0f};
    float sx = screen_w / 1024.0f;
    float sy = screen_h / 768.0f;
    int wide = sy < sx * 0.98f;
    float prev = 0.0f;
    float bar_x, bar_w, first, last, last_w;
    unsigned i;
    char name[96];
    for (i = 0; i < 6; ++i) {
        float x = digits[i] * scale * sx;
        float w = 32.0f * scale * sx;
        pk_hud_fit_right(&x, &w, screen_w, screen_h);
        if (!wide) {
            expect(near(x, digits[i] * scale * sx) && near(w, 32.0f * scale * sx), label);
            return;
        }
        expect(near(w, 32.0f * scale * sy), label);
        expect(near(x, screen_w - (1024.0f - digits[i] * scale) * sy), label);
        if (i) {
            snprintf(name, sizeof name, "%s digit gap %u", label, i);
            expect(near(x - prev, (digits[i] - digits[i - 1]) * scale * sy), name);
        }
        prev = x;
        if (i == 0) first = x;
        last = x;
        last_w = w;
    }
    bar_x = 726.0f * scale * sx;
    bar_w = 173.0f * scale * sx;
    pk_hud_fit_right(&bar_x, &bar_w, screen_w, screen_h);
    snprintf(name, sizeof name, "%s bar covers digits", label);
    expect(bar_x <= first + 3.0f * scale * sy && bar_x + bar_w + 3.0f * scale * sy >= last + last_w, name);
    (void)name;
}

static void slot_center(float screen_w, float screen_h, float vx, float vw, const char *label)
{
    float sx = screen_w / 1024.0f;
    float sy = screen_h / 768.0f;
    float x = vx * sx;
    float w = vw * sx;
    float center = x + w * 0.5f;
    int wide = sy < sx * 0.98f;
    pk_hud_fit_slot(&x, &w, screen_w, screen_h);
    if (!wide || vw >= 900.0f) {
        expect(near(x, vx * sx) && near(w, vw * sx), label);
        return;
    }
    expect(near(w, vw * sy), label);
    expect(near(x + w * 0.5f, center), label);
}

int main(void)
{
    float x, w;
    const float scales[] = {0.65f, 1.0f, 1.4f};
    unsigned i;

    right_at(1024.0f, 768.0f, 1.0f, "4:3 counter");
    right_at(1600.0f, 1200.0f, 1.0f, "4:3 1600 counter");
    right_at(1920.0f, 1080.0f, 1.0f, "16:9 counter");
    right_at(2400.0f, 1080.0f, 1.0f, "20:9 counter");
    right_at(2560.0f, 1080.0f, 1.0f, "21:9 counter");
    for (i = 0; i < 3; ++i) {
        right_at(1920.0f, 1080.0f, scales[i], "16:9 scaled counter");
        right_at(2400.0f, 1080.0f, scales[i], "20:9 scaled counter");
    }
    x = 100.0f;
    w = 32.0f;
    pk_hud_fit_right(&x, &w, 1080.0f, 1920.0f);
    expect(near(x, 100.0f) && near(w, 32.0f), "taller screen leaves the counter");
    pk_hud_fit_right(0, &w, 1920.0f, 1080.0f);
    expect(near(w, 32.0f), "counter ignores a missing slot");

    slot_center(1024.0f, 768.0f, 370.0f, 512.0f, "4:3 sketch");
    slot_center(1920.0f, 1080.0f, 370.0f, 512.0f, "16:9 sketch");
    slot_center(2400.0f, 1080.0f, 370.0f, 512.0f, "20:9 sketch");
    slot_center(2400.0f, 1080.0f, 0.0f, 1024.0f, "20:9 full-bleed plate");
    slot_center(1920.0f, 1080.0f, 0.0f, 1024.0f, "16:9 full-bleed plate");
    x = 0.0f;
    w = 2400.0f;
    pk_hud_fit_slot(&x, &w, 2400.0f, 1080.0f);
    expect(near(x, 0.0f) && near(w, 2400.0f), "pixel-wide plate is not a slot");

    /* Map crystal 131x124, stored the way CalcSize stores tex * scale.
     * Draw and hit both chop toward zero, so the center may move by a pixel.
     */
    for (i = 0; i < 3; ++i) {
        const float screens[][2] = {{1920.0f, 1080.0f}, {2400.0f, 1080.0f}};
        unsigned s;
        for (s = 0; s < 2; ++s) {
            float sw = screens[s][0], sh = screens[s][1];
            float sx = sw / 1024.0f;
            float draw_x = (float)(int32_t)(400.0f * scales[i] * sx);
            float draw_w = (float)(int32_t)(131.0f * scales[i] * sx);
            float hit_x = draw_x, hit_w = draw_w;
            float center = draw_x + draw_w * 0.5f;
            float mid, delta;
            pk_hud_fit_slot_px(&draw_x, &draw_w, sw, sh);
            pk_hud_fit_slot_px(&hit_x, &hit_w, sw, sh);
            mid = draw_x + draw_w * 0.5f;
            delta = mid - center;
            if (delta < 0) delta = -delta;
            expect(near(draw_x, hit_x) && near(draw_w, hit_w), "image draw matches hit");
            expect(draw_w == (float)(int32_t)draw_w && draw_x == (float)(int32_t)draw_x, "image fit is integral");
            expect(draw_w < (float)(int32_t)(131.0f * scales[i] * sx), "image is narrower than the stretch");
            expect(delta <= 1.0f, "image stays within a pixel of the stretched center");
        }
    }
    x = 10.0f;
    w = 131.0f;
    pk_hud_fit_slot_px(&x, &w, 1024.0f, 768.0f);
    expect(near(x, 10.0f) && near(w, 131.0f), "4:3 image button is unchanged");
    x = 10.0f;
    w = 50.0f;
    pk_hud_fit_slot_px(&x, &w, 768.0f, 1024.0f);
    expect(near(x, 10.0f) && near(w, 50.0f), "taller screen leaves an image button");
    pk_hud_fit_slot_px(0, &w, 2400.0f, 1080.0f);
    expect(near(w, 50.0f), "image fit ignores a missing slot");

    /* Both native draws and image-button hits must keep the original width,
     * including while PainMenu is also active during a screen transition. */
    {
        const int states[] = {4, 8, 4 | 1, 8 | 1};
        unsigned state;
        for (state = 0; state < sizeof states / sizeof states[0]; ++state) {
            port_state = states[state];
            x = 1700.0f; w = 75.0f;
            pk_hud_fit_right(&x, &w, 2424.0f, 1080.0f);
            expect(near(x, 1700.0f) && near(w, 75.0f), "map/board counter stays stretched");
            x = 876.0f; w = 1212.0f;
            pk_hud_fit_slot(&x, &w, 2424.0f, 1080.0f);
            expect(near(x, 876.0f) && near(w, 1212.0f), "map/board sketch stays stretched");
            x = 947.0f; w = 310.0f;
            pk_hud_fit_slot_px(&x, &w, 2424.0f, 1080.0f);
            expect(near(x, 947.0f) && near(w, 310.0f), "map/board image art and hit stay stretched");
        }
        port_state = 1;
        x = 100.0f; w = 75.0f;
        pk_hud_fit_slot_px(&x, &w, 2424.0f, 1080.0f);
        expect(w < 75.0f, "ordinary menu image fitting remains enabled");
    }

    if (failures) {
        printf("%d failed\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
