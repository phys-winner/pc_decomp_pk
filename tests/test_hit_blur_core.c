/* Host regression for the history and composite weights passed to both backends.
 * cc -std=c11 -ffunction-sections -fdata-sections -Wl,--gc-sections \
 *    -Itests/host_stubs tests/test_hit_blur_core.c -o build/test_hit_blur_core
 */
#include <assert.h>
#include <stdio.h>

/* Bypass the ARM64-only guest header. This test calls the post-render hook. */
#define VOID_HOST_H
#define GPTR(va) ((void *)(uintptr_t)(va))
#define MEM32(va) (*(const uint32_t *)GPTR(va))
#include "../android/render/pkr_core.c"

static unsigned draws;
static unsigned write_slot;
static float previous_weight;
static float composite_alpha;

static int capture_blur(pkr_device *d, unsigned slot, float history_weight, float strength)
{
    (void)d;
    ++draws;
    write_slot = slot;
    previous_weight = history_weight;
    composite_alpha = strength;
    return 1;
}

static const pkr_backend backend = { .hit_blur = capture_blur };
static pkr_device device = { .be = &backend, .in_frame = 1 };
pkr_device *pkr_dev = &device;

int main(void)
{
    const uint32_t view = 1;
    device.frame = 1;
    pkr_hit_blur_view(view, 0.75f);
    assert(draws == 1 && write_slot == 0 && previous_weight == 0.0f && composite_alpha == 0.75f);

    device.frame = 2;
    pkr_hit_blur_view(view, 0.5f);
    assert(draws == 2 && write_slot == 1 && composite_alpha == 0.5f);
    assert(previous_weight * composite_alpha == 0.25f);

    device.frame = 3;
    pkr_hit_blur_view(view, 0.25f);
    assert(draws == 3 && write_slot == 0 && composite_alpha == 0.25f);
    assert(previous_weight * composite_alpha == 0.125f);

    device.frame = 4;
    pkr_hit_blur_view(view, 1.0f);
    assert(draws == 4 && write_slot == 1 && previous_weight == 0.0f && composite_alpha == 1.0f);

    device.frame = 6;
    pkr_hit_blur_view(view, 0.5f);
    assert(draws == 5 && write_slot == 0 && previous_weight == 0.0f && composite_alpha == 0.5f);

    puts("hit blur history weights passed");
    return 0;
}
