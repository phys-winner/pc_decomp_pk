#ifndef PKR_GAMMA_H
#define PKR_GAMMA_H

#include <stdint.h>

enum { PKR_GAMMA_ENTRIES = 256 };

/* All three D3D channels use the same curve. Returns true for an identity ramp. */
int pkr_gamma_build(float contrast, float gamma, float brightness, uint16_t ramp[PKR_GAMMA_ENTRIES]);
void pkr_gamma_pack(const uint16_t ramp[PKR_GAMMA_ENTRIES], uint8_t rg[2 * PKR_GAMMA_ENTRIES]);
void pkr_gamma_pack_display(const uint16_t ramp[PKR_GAMMA_ENTRIES], uint8_t codes[PKR_GAMMA_ENTRIES]);

#endif
