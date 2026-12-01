/* Host check for pk_color_cells.h. Runs the helpers and a simulated
 * 0x10065D20 click (button gates, hover byte, magic division, side effects).
 *
 * clang -std=c11 -Wall -Wextra -Werror -O2 -o test_color_cells.exe test_color_cells.c
 */
#include "../android/host/pk_color_cells.h"

#include <stdio.h>
#include <string.h>

static int failures;
static int checks;

static void expect(int condition, const char *name)
{
    ++checks;
    if (!condition) {
        printf("FAIL %s\n", name);
        ++failures;
    }
}

static int bits_eq(float a, float b)
{
    uint32_t xa, xb;
    memcpy(&xa, &a, 4);
    memcpy(&xb, &b, 4);
    return xa == xb;
}

static float baked_cell_x(int index, float scale, int32_t left)
{
    double st = (double)index;
    st *= (double)scale;
    st *= (double)PK_COLOR_CELL_STEP;
    st += (double)left;
    return (float)st;
}

static float baked_cell_w(float scale)
{
    return (float)((double)scale * (double)PK_COLOR_CELL_SIZE);
}

static float baked_hi_x(int index, float scale, int32_t left)
{
    double st = (double)index;
    st *= (double)scale;
    st *= (double)PK_COLOR_CELL_STEP;
    st += (double)left;
    st -= (double)scale * (double)PK_COLOR_CELL_OUTSET;
    return (float)st;
}

static float baked_hi_w(float scale)
{
    return (float)((double)scale * (double)PK_COLOR_CELL_STEP);
}

static int32_t pixel_of(int32_t virtual_pos, float scale)
{
    return pk_color_chop((double)virtual_pos * (double)scale);
}

/* 0x100659EC and edx, 0x8000000F, then the negative adjust before the highlight. */
static int32_t highlight_slot(int32_t index)
{
    uint32_t edx = (uint32_t)index & 0x8000000Fu;
    if ((int32_t)edx < 0) {
        edx = (edx - 1u) | 0xFFFFFFF0u;
        edx = edx + 1u;
    }
    return (int32_t)edx;
}

typedef struct ClickResult {
    int32_t index;
    int32_t player_name; /* this of "PlayerName" + 0x158 */
    int32_t char_color;  /* this of "CharPicker" + 0x138 */
    int wrote;
    int color_unguarded;
} ClickResult;

/* Gates at 0x10065D28 and 0x10065D3F: both stack args must be 1 and the
 * hover byte at this+0x8A must be set. The selection is clamped before the
 * native code loads one of the 16 colors. */
static void simulate_click(int arg0, int arg1, int hover,
                           int32_t mouse_x, float sx, float sy,
                           int32_t virtual_x, int32_t pixel_left,
                           const int32_t colors[PK_COLOR_CELL_COUNT],
                           int32_t previous, ClickResult *out)
{
    out->index = previous;
    out->player_name = -1;
    out->char_color = -1;
    out->wrote = 0;
    out->color_unguarded = 0;
    if (arg0 != 1 || arg1 != 1 || !hover) return;
    out->index = pk_color_clamp_index(pk_color_select_index(mouse_x, sx, sy, virtual_x, pixel_left));
    out->wrote = 1;
    out->player_name = out->index;
    if ((uint32_t)out->index < (uint32_t)PK_COLOR_CELL_COUNT)
        out->char_color = colors[out->index];
    else
        out->color_unguarded = 1;
}

static void check_magic_matches_trunc(void)
{
    int32_t q;
    for (q = -400; q <= 2000; ++q) {
        int32_t expect_q = q >= 0 ? q / 38 : -((-q) / 38);
        if (pk_color_magic_div38(q) != expect_q) {
            expect(0, "magic div38");
            return;
        }
    }
    expect(pk_color_magic_div38(0) == 0, "magic 0");
    expect(pk_color_magic_div38(37) == 0, "magic 37");
    expect(pk_color_magic_div38(38) == 1, "magic 38");
    expect(pk_color_magic_div38(608) == 16, "magic 608");
    expect(pk_color_magic_div38(-1) == 0, "magic -1");
    expect(pk_color_magic_div38(-38) == -1, "magic -38");
    expect(pk_color_magic_div38(-39) == -1, "magic -39");
}

static void check_zero(void)
{
    float x = 10.0f, w = 20.0f;
    int32_t width;
    pk_color_fit_quad(0, 0, 0, 2.0f, 1.0f, PK_COLOR_CELL_SIZE);
    pk_color_fit_quad(&x, &w, 5, 0.0f, 0.0f, PK_COLOR_CELL_SIZE);
    expect(bits_eq(x, 10.0f) && bits_eq(w, 20.0f), "zero sx sy leaves quad");
    pk_color_fit_quad(&x, &w, 5, 2.0f, 0.0f, PK_COLOR_CELL_SIZE);
    expect(bits_eq(x, 10.0f) && bits_eq(w, 20.0f), "zero sy leaves quad");
    pk_color_fit_quad(&x, &w, 5, 0.0f, 2.0f, PK_COLOR_CELL_SIZE);
    expect(bits_eq(x, 10.0f) && bits_eq(w, 20.0f), "zero sx leaves quad");
    expect(!pk_color_cells_square(0.0f, 0.0f), "zero not square");
    expect(!pk_color_cells_square(2.0f, 0.0f), "zero sy not square");
    expect(!pk_color_cells_square(0.0f, 2.0f), "zero sx not square");
    expect(pk_color_select_index(100, 0.0f, 0.0f, 338, 0) == (int32_t)0x80000000,
           "zero sx sy index indefinite");
    expect(pk_color_select_index(100, 0.0f, 2.0f, 338, 0) == (int32_t)0x80000000,
           "zero sx index indefinite");
    expect(pk_color_row_width(0.0f, 0.0f) == 0, "zero row width");
    expect(pk_color_row_height(0.0f) == 0, "zero row height");
    width = pk_color_row_width(2.0f, 0.0f);
    expect(width == pk_color_chop(2.0 * 608.0), "zero sy keeps sx width");
    expect(pk_color_hit(0, 0, 0, 0, 0, 0) == 1, "zero rect includes the point");
    expect(pk_color_hit(1, 0, 0, 0, 0, 0) == 0, "zero rect rejects x+1");
    expect(pk_color_hit(-1, 0, 0, 0, 0, 0) == 0, "zero rect rejects x-1");
    expect(pk_color_hit(0, 1, 0, 0, 0, 0) == 0, "zero rect rejects y+1");
}

static void check_aspect(int width_px, int height_px, int wide, int taller)
{
    const int32_t virtual_x = 338;
    const int32_t virtual_y = 633;
    const int32_t colors[PK_COLOR_CELL_COUNT] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F
    };
    float sx = (float)width_px / 1024.0f;
    float sy = (float)height_px / 768.0f;
    int32_t left = pixel_of(virtual_x, sx);
    int32_t top = pixel_of(virtual_y, sy);
    int32_t row_w = pk_color_row_width(sx, sy);
    int32_t row_h = pk_color_row_height(sy);
    int32_t old_w = pk_color_chop((double)sx * (double)PK_COLOR_ROW_VIRTUAL);
    int32_t seen[18];
    int32_t previous = -999;
    int32_t mouse;
    int i;
    char name[96];
    float cell_x[PK_COLOR_CELL_COUNT];
    float cell_w = 0.0f;
    float square_w = (float)((double)PK_COLOR_CELL_SIZE * (double)sy);
    float square_step = (float)((double)PK_COLOR_CELL_STEP * (double)sy);

    snprintf(name, sizeof name, "%dx%d", width_px, height_px);
    expect(pk_color_cells_square(sx, sy) == wide, name);
    if (!wide)
        expect(row_w == old_w, name);

    for (i = 0; i < PK_COLOR_CELL_COUNT; ++i) {
        float x = baked_cell_x(i, sx, left);
        float w = baked_cell_w(sx);
        float hx = baked_hi_x(i, sx, left);
        float hw = baked_hi_w(sx);
        float ox = x, ow = w, ohx = hx, ohw = hw;
        pk_color_fit_quad(&x, &w, left, sx, sy, PK_COLOR_CELL_SIZE);
        pk_color_fit_quad(&hx, &hw, left, sx, sy, PK_COLOR_CELL_STEP);
        cell_x[i] = x;
        cell_w = w;
        if (!wide) {
            expect(bits_eq(x, ox) && bits_eq(w, ow), name);
            expect(bits_eq(hx, ohx) && bits_eq(hw, ohw), name);
        } else {
            expect(bits_eq(w, square_w), name);
            expect(bits_eq(hw, square_step), name);
            if (i == 0) expect(bits_eq(x, ox), name);
            expect(x + w <= cell_x[0] + (float)row_w + 1.0f, name);
            expect(hx < x && hx + hw > x + w - 0.05f, name);
        }
        if (i > 0) {
            float step = x - cell_x[i - 1];
            float gap = step - cell_w;
            expect(step > cell_w, name);
            expect(gap > 0.0f && gap < cell_w, name);
        }
    }

    if (wide) {
        int32_t center_ok = 1;
        expect(old_w > row_w, name);
        expect(pk_color_hit(left + old_w, top, left, top, row_w, row_h) == 0, name);
        expect(pk_color_hit(left + old_w, top, left, top, old_w, row_h) == 1, name);
        for (i = 0; i < PK_COLOR_CELL_COUNT; ++i) {
            int32_t center = (int32_t)(cell_x[i] + cell_w * 0.5f);
            int32_t idx = pk_color_cell_index(center, left, sy);
            ClickResult click;
            int hover = pk_color_hit(center, top, left, top, row_w, row_h);
            if (idx != i || !hover) center_ok = 0;
            simulate_click(1, 1, hover, center, sx, sy, virtual_x, left, colors, previous, &click);
            if (!click.wrote || click.index != i || click.player_name != i ||
                click.char_color != colors[i])
                center_ok = 0;
            if (i + 1 < PK_COLOR_CELL_COUNT) {
                int32_t gap_m = (int32_t)(cell_x[i] + cell_w);
                if (gap_m >= left && (float)gap_m < cell_x[i + 1] &&
                    pk_color_cell_index(gap_m, left, sy) != i)
                    center_ok = 0;
            }
        }
        expect(center_ok, name);
    }

    memset(seen, 0, sizeof seen);
    previous = -1000;
    for (mouse = left; mouse <= left + row_w; ++mouse) {
        int hover = pk_color_hit(mouse, top + row_h, left, top, row_w, row_h);
        int32_t idx = pk_color_select_index(mouse, sx, sy, virtual_x, left);
        ClickResult click;
        expect(hover == 1, name);
        if (!wide)
            expect(idx == pk_color_index_original(mouse, sx, virtual_x), name);
        else if (previous != -1000 && (idx < previous || idx > previous + 1))
            expect(0, name);
        if (idx >= 0 && idx < 18) seen[idx] = 1;
        previous = idx;
        simulate_click(1, 1, hover, mouse, sx, sy, virtual_x, left, colors, 99, &click);
        expect(click.wrote && click.index == pk_color_clamp_index(idx) &&
               click.player_name == pk_color_clamp_index(idx) && !click.color_unguarded, name);
    }
    for (i = 0; i < PK_COLOR_CELL_COUNT; ++i)
        expect(seen[i], name);

    expect(pk_color_hit(left - 1, top, left, top, row_w, row_h) == 0, name);
    expect(pk_color_hit(left + row_w + 1, top, left, top, row_w, row_h) == 0, name);
    expect(pk_color_hit(left, top - 1, left, top, row_w, row_h) == 0, name);
    expect(pk_color_hit(left, top + row_h + 1, left, top, row_w, row_h) == 0, name);
    {
        ClickResult click;
        int32_t outside = left - (int32_t)(PK_COLOR_CELL_STEP * (wide ? sy : sx)) - 2;
        simulate_click(1, 1, 0, left - 1, sx, sy, virtual_x, left, colors, 42, &click);
        expect(!click.wrote && click.index == 42, name);
        simulate_click(1, 2, 1, left, sx, sy, virtual_x, left, colors, 42, &click);
        expect(!click.wrote && click.index == 42, name);
        simulate_click(0, 1, 1, left, sx, sy, virtual_x, left, colors, 42, &click);
        expect(!click.wrote && click.index == 42, name);
        simulate_click(1, 1, 1, outside, sx, sy, virtual_x, left, colors, 42, &click);
        expect(click.wrote && click.index == 0 && !click.color_unguarded, name);
        simulate_click(1, 1, 1, left + row_w + 8, sx, sy, virtual_x, left, colors, 42, &click);
        expect(click.wrote && click.index == PK_COLOR_CELL_COUNT - 1, name);
        expect(!click.color_unguarded && click.player_name == click.index, name);
    }

    if (!wide && !taller) {
        int diffs = 0;
        for (mouse = left - 40; mouse <= left + row_w + 2; ++mouse) {
            int32_t orig = pk_color_index_original(mouse, sx, virtual_x);
            int32_t square = pk_color_cell_index(mouse, left, sy);
            int32_t chosen = pk_color_select_index(mouse, sx, sy, virtual_x, left);
            if (orig != square) ++diffs;
            if (chosen != orig) {
                expect(0, name);
                return;
            }
        }
        /* 1024x768 is exact and matches. Smaller and larger 4:3 do not. */
        if (width_px != 1024)
            expect(diffs > 0, name);
        else
            expect(diffs == 0, name);
    }
    (void)taller;
}

static void print_row(int width_px, int height_px)
{
    float sx = (float)width_px / 1024.0f;
    float sy = (float)height_px / 768.0f;
    int32_t left = pixel_of(338, sx);
    int32_t row_w = pk_color_row_width(sx, sy);
    int32_t old_w = pk_color_chop((double)sx * (double)PK_COLOR_ROW_VIRTUAL);
    float x = baked_cell_x(0, sx, left);
    float w = baked_cell_w(sx);
    float h = (float)((double)sy * (double)PK_COLOR_CELL_SIZE);
    int32_t center;
    pk_color_fit_quad(&x, &w, left, sx, sy, PK_COLOR_CELL_SIZE);
    center = (int32_t)(x + 15.0f * (PK_COLOR_CELL_STEP * (pk_color_cells_square(sx, sy) ? sy : sx)) + w * 0.5f);
    printf("%dx%d square=%d left=%d oldW=%d newW=%d cell=%.3fx%.3f idx15=%d\n",
           width_px, height_px, pk_color_cells_square(sx, sy), left, old_w, row_w,
           w, h, pk_color_select_index(center, sx, sy, 338, left));
}

int main(void)
{
    expect(highlight_slot(0) == 0 && highlight_slot(15) == 15, "mask low cells");
    expect(highlight_slot(16) == 0, "mask 16 stays original");
    check_magic_matches_trunc();
    check_zero();
    check_aspect(1024, 768, 0, 0);
    check_aspect(800, 600, 0, 0);
    check_aspect(640, 480, 0, 0);
    check_aspect(1280, 960, 0, 0);
    check_aspect(1600, 1200, 0, 0);
    check_aspect(1920, 1080, 1, 0);
    check_aspect(2560, 1440, 1, 0);
    check_aspect(1280, 720, 1, 0);
    check_aspect(2400, 1080, 1, 0);
    check_aspect(3840, 1080, 1, 0);
    check_aspect(768, 1024, 0, 1);
    check_aspect(1080, 2400, 0, 1);
    print_row(1024, 768);
    print_row(800, 600);
    print_row(1920, 1080);
    print_row(2400, 1080);
    print_row(3840, 1080);
    print_row(1080, 2400);
    if (failures)
        printf("FAILED %d of %d checks\n", failures, checks);
    else
        printf("PASSED %d checks\n", checks);
    return failures ? 1 : 0;
}
