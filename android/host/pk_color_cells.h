/* ColorPicker cell geometry for MenuItem vtable 0x102B1F30 only.
 * Render 0x100659A0, CalcSize 0x10065AD0, click 0x10065D20.
 * CharPicker (0x102B1F88) is a different vtable and must not call these.
 *
 * Engine.dll .rdata floats: 0x102B1F78 = 32, 0x102B1F7C = 38, 0x102B1F80 = 608,
 * 0x102AEEF0 = 3. Sixteen slots of 38 are 608. The click divisor is the
 * signed magic 0x6BCA1AF3, sar 4, at 0x10065D7E.
 *
 * sx is this+0xE0 (viewport/1024), sy is this+0xE4 (viewport/768).
 * Pixel left is this+0x74. Virtual X is this+0x6C. On an absolute item,
 * 0x1006552D stores chop(virtualX * sx) into the pixel left. Draw adds that
 * pixel left; it does not read virtual X. Wider than 4:3 keeps that left
 * and uses sy for the horizontal step, swatch, highlight and row width.
 * 4:3 and taller keep the original sx multiplies and the original
 * mouse/sx - virtualX magic division, so those results stay bit-identical.
 */
#ifndef PK_COLOR_CELLS_H
#define PK_COLOR_CELLS_H

#include <stdint.h>

#define PK_COLOR_CELL_COUNT 16
#define PK_COLOR_CELL_STEP 38.0f
#define PK_COLOR_CELL_SIZE 32.0f
#define PK_COLOR_CELL_OUTSET 3.0f
#define PK_COLOR_ROW_VIRTUAL 608.0f
#define PK_COLOR_DIV38_MAGIC 0x6BCA1AF3

_Static_assert(PK_COLOR_CELL_COUNT * 38 == 608, "color row is 16 steps of 38");

static inline int pk_color_cells_square(float sx, float sy)
{
    return (sx > sy) && (sy > 0.0f) && (sx > 0.0f);
}

/* fistp dword after `or ah, 0xc` (round toward zero). Out of range and NaN
 * become the x87 integer indefinite, the same value fp_round_i32 stores. */
static inline int32_t pk_color_chop(double value)
{
    if (!(value >= -2147483648.0 && value <= 2147483647.0))
        return (int32_t)0x80000000;
    return (int32_t)value;
}

/* imul ecx by 0x6BCA1AF3; sar edx, 4; add the sign bit. Truncates toward zero. */
static inline int32_t pk_color_magic_div38(int32_t quotient)
{
    int64_t product = (int64_t)(int32_t)PK_COLOR_DIV38_MAGIC * (int64_t)quotient;
    int32_t hi = (int32_t)(product >> 32);
    hi >>= 4;
    return hi + (int32_t)((uint32_t)hi >> 31);
}

/* Original 0x10065D61..0x10065DA4. mouse_x is the int written by the
 * [edx+0x44] cursor call and then fild'd from [esp+4]. sx == 0 is the
 * x87 divide-by-zero case: fistp yields the integer indefinite. */
static inline int32_t pk_color_index_original(int32_t mouse_x, float sx, int32_t virtual_x)
{
    double scaled;
    int32_t chopped;
    if (!(sx > 0.0f) && !(sx < 0.0f))
        return (int32_t)0x80000000;
    scaled = (double)mouse_x / (double)sx;
    chopped = pk_color_chop(scaled);
    if (chopped == (int32_t)0x80000000 &&
        !(scaled >= -2147483648.0 && scaled <= 2147483647.0))
        return chopped;
    chopped -= virtual_x;
    return pk_color_magic_div38(chopped);
}

/* Slot index once the row is square. Same step the draw uses (38 * sy),
 * measured from the pixel left the draw adds. */
static inline int32_t pk_color_cell_index(int32_t mouse_x, int32_t pixel_left, float sy)
{
    float rel = (float)((int64_t)mouse_x - pixel_left);
    float step = PK_COLOR_CELL_STEP * sy;
    return pk_color_chop((double)(rel / step));
}

/* The shared hover rectangle includes its right edge; the original click
 * then selected entry 16 from a 16-element palette. Stale hover state can
 * likewise produce a negative index. */
static inline int32_t pk_color_clamp_index(int32_t index)
{
    if (index < 0) return 0;
    if (index >= PK_COLOR_CELL_COUNT) return PK_COLOR_CELL_COUNT - 1;
    return index;
}

static inline int32_t pk_color_select_index(int32_t mouse_x, float sx, float sy,
                                            int32_t virtual_x, int32_t pixel_left)
{
    if (pk_color_cells_square(sx, sy))
        return pk_color_cell_index(mouse_x, pixel_left, sy);
    return pk_color_index_original(mouse_x, sx, virtual_x);
}

/* CalcSize width at 0x10065B07. Height stays chop(sy * 38) in the original. */
static inline int32_t pk_color_row_width(float sx, float sy)
{
    double scale = pk_color_cells_square(sx, sy) ? (double)sy : (double)sx;
    return pk_color_chop(scale * (double)PK_COLOR_ROW_VIRTUAL);
}

static inline int32_t pk_color_row_height(float sy)
{
    return pk_color_chop((double)sy * (double)PK_COLOR_CELL_STEP);
}

/* Generic hover at 0x1006FE35. Right and bottom edges are inclusive (`jg`). */
static inline int pk_color_hit(int32_t mouse_x, int32_t mouse_y,
                               int32_t left, int32_t top,
                               int32_t width, int32_t height)
{
    if (mouse_x < left) return 0;
    if (mouse_y < top) return 0;
    if (mouse_x > left + width) return 0;
    if (mouse_y > top + height) return 0;
    return 1;
}

/* x and width are the floats already pushed for HUD::DrawQuad.
 * virtual_w is 38 for the highlight (0x10065A4E) and 32 for the swatch
 * (0x10065ABA). 4:3 and taller return without writing. Wider screens
 * rescale the baked sx span about pixel_left and set the width from sy
 * with the same double-then-float rounding as the height fmul. */
static inline void pk_color_fit_quad(float *x, float *width, int32_t pixel_left,
                                     float sx, float sy, float virtual_w)
{
    float left, span, factor;
    if (!x || !width) return;
    if (!pk_color_cells_square(sx, sy)) return;
    left = (float)pixel_left;
    span = *x - left;
    factor = sy / sx;
    *x = left + span * factor;
    *width = (float)((double)virtual_w * (double)sy);
}

#endif
