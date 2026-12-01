/* Slider lever and crosshair-preview geometry.
 * The lifter calls pk_hud_fit_slot once on the x/width already pushed for
 * HUD::DrawQuad at 0x10086140 (lever), 0x10087137 (SliderImage preview) and
 * 0x10087A71 (ImageButtonEx preview).
 * cc -std=c11 tests/test_hud_extra_fit.c -o build/test_hud_extra_fit && build/test_hud_extra_fit
 */
#include "../android/host/hud_fit.h"

#include <stdint.h>
#include <stdio.h>

static int failures;

int pk_port_screen_state(void) { return 1; }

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

/* dzwigienka_duza.tga is 45x59. Opaque centroid is texel 21.5, one texel
 * from the texture center. CheckMouse hits [left+9*sx, left+27*sx].
 */
static void lever(float screen_w, float screen_h, float left, const char *label)
{
    float sx = screen_w / 1024.0f;
    float sy = screen_h / 768.0f;
    float x = left;
    float w = 45.0f * sx;
    float center = x + w * 0.5f;
    float hit_l = left + 9.0f * sx;
    float hit_r = left + 27.0f * sx;
    float again_x, again_w;
    int wide = sy < sx * 0.98f;
    char name[128];

    pk_hud_fit_slot(&x, &w, screen_w, screen_h);
    if (!wide) {
        expect(near(x, left) && near(w, 45.0f * sx), label);
        again_x = x;
        again_w = w;
        pk_hud_fit_slot(&again_x, &again_w, screen_w, screen_h);
        snprintf(name, sizeof name, "%s second call stays", label);
        expect(near(again_x, x) && near(again_w, w), name);
        return;
    }
    snprintf(name, sizeof name, "%s width uses height scale", label);
    expect(near(w, 45.0f * sy), name);
    snprintf(name, sizeof name, "%s center stays on the track", label);
    expect(near(x + w * 0.5f, center), name);
    snprintf(name, sizeof name, "%s aspect is 45/59", label);
    expect(near((w / (59.0f * sy)), 45.0f / 59.0f), name);
    /* Hit math stays on sx. Coverage holds through 20:9 (sx/sy == 5/3),
     * where the fitted left edge lands on the hit's left edge. Wider than
     * that, a sliver of the hit window can sit outside the art.
     */
    snprintf(name, sizeof name, "%s hit center stays inside the art", label);
    expect(x <= (hit_l + hit_r) * 0.5f && x + w >= (hit_l + hit_r) * 0.5f, name);
    if (sx / sy <= 5.0f / 3.0f + 0.01f) {
        snprintf(name, sizeof name, "%s art covers the hit window", label);
        expect(x <= hit_l + 0.05f && x + w + 0.05f >= hit_r, name);
    } else {
        float overhang = hit_l - x;
        if (overhang < 0) overhang = 0;
        snprintf(name, sizeof name, "%s hit overhang stays under 3px", label);
        expect(overhang < 3.0f && x + w + 0.05f >= hit_r, name);
    }
}

/* Preview textures are 32x32 (HUD/crosshair) and 64x64 (HUD/crossy/cross*).
 * The draw is centered on the item point. The hit rect is 32 virtual pixels,
 * also centered on that point, and does not follow the texture size.
 */
static void preview(float screen_w, float screen_h, float item_x, float tex, const char *label)
{
    float sx = screen_w / 1024.0f;
    float sy = screen_h / 768.0f;
    float w = tex * sx;
    float x = item_x - w * 0.5f;
    float hit_l = item_x - 16.0f * sx;
    float hit_r = item_x + 16.0f * sx;
    int wide = sy < sx * 0.98f;
    char name[128];

    pk_hud_fit_slot(&x, &w, screen_w, screen_h);
    snprintf(name, sizeof name, "%s center is the item point", label);
    expect(near(x + w * 0.5f, item_x), name);
    if (!wide) {
        expect(near(w, tex * sx), label);
        return;
    }
    snprintf(name, sizeof name, "%s stays square", label);
    expect(near(w, tex * sy) && near(w / (tex * sy), 1.0f), name);
    snprintf(name, sizeof name, "%s hit center matches the art", label);
    expect(near((hit_l + hit_r) * 0.5f, x + w * 0.5f), name);
    if (tex >= 64.0f) {
        snprintf(name, sizeof name, "%s 64px art covers the 32px hit", label);
        expect(x <= hit_l + 0.05f && x + w + 0.05f >= hit_r, name);
    }
}

/* HUDConfig CrossImage. x = trunc(0.5*(textW - tex*sx) + arrowW*sx + arrowX)
 * before the draw. With width tex*sx the tex terms cancel, so the pushed
 * center is the designed point aside from that truncation. The fit keeps it.
 */
static void slider_image(float screen_w, float screen_h, float tex, const char *label)
{
    float sx = screen_w / 1024.0f;
    float sy = screen_h / 768.0f;
    float text_w = 48.0f;
    float arrow_x = 640.0f;
    float arrow_w = 62.0f;
    float designed = arrow_x + arrow_w * sx + text_w * 0.5f;
    float raw = (text_w - tex * sx) * 0.5f + arrow_w * sx + arrow_x;
    float x = (float)(int32_t)raw;
    float w = tex * sx;
    float center = x + w * 0.5f;
    float drift = center - designed;
    int wide = sy < sx * 0.98f;
    char name[128];

    if (drift < 0) drift = -drift;
    snprintf(name, sizeof name, "%s truncation stays under 1px", label);
    expect(drift < 1.0f, name);
    pk_hud_fit_slot(&x, &w, screen_w, screen_h);
    snprintf(name, sizeof name, "%s center stays", label);
    expect(near(x + w * 0.5f, center), name);
    if (!wide) {
        expect(near(w, tex * sx), label);
        return;
    }
    snprintf(name, sizeof name, "%s stays square", label);
    expect(near(w, tex * sy), name);
}

int main(void)
{
    const float screens[][2] = {
        {1024.0f, 768.0f},
        {1600.0f, 1200.0f},
        {1920.0f, 1080.0f},
        {2400.0f, 1080.0f},
        {2560.0f, 1080.0f},
        {1080.0f, 1920.0f},
    };
    unsigned i;

    for (i = 0; i < sizeof screens / sizeof screens[0]; ++i) {
        float sw = screens[i][0], sh = screens[i][1];
        char lever_name[64], small_name[64], big_name[64], image_name[64];
        snprintf(lever_name, sizeof lever_name, "lever %.0fx%.0f", sw, sh);
        snprintf(small_name, sizeof small_name, "preview32 %.0fx%.0f", sw, sh);
        snprintf(big_name, sizeof big_name, "preview64 %.0fx%.0f", sw, sh);
        snprintf(image_name, sizeof image_name, "sliderimage %.0fx%.0f", sw, sh);
        lever(sw, sh, 480.0f, lever_name);
        preview(sw, sh, 700.0f, 32.0f, small_name);
        preview(sw, sh, 700.0f, 64.0f, big_name);
        slider_image(sw, sh, 32.0f, image_name);
        snprintf(image_name, sizeof image_name, "sliderimage64 %.0fx%.0f", sw, sh);
        slider_image(sw, sh, 64.0f, image_name);
    }

    /* A missing slot must not be written. */
    {
        float w = 45.0f;
        pk_hud_fit_slot(0, &w, 2400.0f, 1080.0f);
        expect(near(w, 45.0f), "lever ignores a missing slot");
    }

    if (failures) {
        printf("%d failed\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
