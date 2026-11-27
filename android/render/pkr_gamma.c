#include "pkr_gamma.h"

#include <math.h>
#include <string.h>

int pkr_gamma_build(float contrast, float gamma, float brightness, uint16_t ramp[PKR_GAMMA_ENTRIES])
{
    if (!(gamma > 0.0f)) {
        memset(ramp, 0, PKR_GAMMA_ENTRIES * sizeof *ramp);
        return 0;
    }

    const float exponent = 1.0f / gamma;
    const float gain = contrast + 0.5f;
    const float offset_b = (brightness - 0.5f) * 32768.0f;
    const float offset_a = contrast * 32768.0f;
    int identity = 1;
    for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i) {
        /* The x87 loop multiplies by a binary32 reciprocal without rounding the product to float. */
        const double x = i * (double)0x1.010102p-8f;
        const float y = (float)(pow(x, exponent) * gain * 65535.0 + offset_b - offset_a + 16384.0);
        const double rounded = nearbyint((double)y);
        /* Invalid FISTP yields INT32_MIN, which the original clamps to zero. */
        const int32_t n = (rounded >= INT32_MIN && rounded <= INT32_MAX) ? (int32_t)rounded : INT32_MIN;
        ramp[i] = n < 0 ? 0 : n > 65535 ? 65535 : (uint16_t)n;
        identity &= ramp[i] == 257 * i;
    }
    return identity;
}

void pkr_gamma_pack(const uint16_t ramp[PKR_GAMMA_ENTRIES], uint8_t rg[2 * PKR_GAMMA_ENTRIES])
{
    for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i) {
        rg[2 * i] = (uint8_t)(ramp[i] >> 8);
        rg[2 * i + 1] = (uint8_t)ramp[i];
    }
}

void pkr_gamma_pack_display(const uint16_t ramp[PKR_GAMMA_ENTRIES], uint8_t codes[PKR_GAMMA_ENTRIES])
{
    for (int i = 0; i < PKR_GAMMA_ENTRIES; ++i)
        codes[i] = (uint8_t)((ramp[i] + 128u) / 257u);
}
