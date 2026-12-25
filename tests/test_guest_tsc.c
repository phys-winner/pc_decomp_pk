/* Engine.dll 0x10001450 (milliseconds from RDTSC) on a phone that has been up for weeks.
 *
 * Crash report, 1.0.3: "guest trap at 10001493: divide: #DE quotient overflow" with 0x0033E118 =
 * 3399960 cycles per millisecond on the guest stack. The TSC counted from the phone's boot, so the
 * 64/32 DIV overflowed after 2^32 ms (49.7 days) of uptime. test_guest_tsc.py writes tsc_extract.h with
 * the shipped void_tsc_scale, lift32_divide and base expression. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void void_lift_trap(uint32_t address, const char *instruction);
#include "tsc_extract.h"

static unsigned traps;
static uint32_t trap_pc;
void void_lift_trap(uint32_t address, const char *instruction)
{
    (void)instruction;
    traps++; trap_pc = address;
}

#define CYCLES_PER_MS 0x0033E118u   /* the divisor in the log's stack dump */
#define DAY 86400ull

static int failures;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* 0x10001491 rdtsc; 0x10001493 div dword ptr [esp+4] */
static uint32_t engine_ms(uint64_t tsc)
{
    uint32_t eax = (uint32_t)tsc, edx = (uint32_t)(tsc >> 32);
    lift32_divide(&eax, &edx, CYCLES_PER_MS, 4, 0, 0x10001493u);
    return eax;
}

int main(void)
{
    /* cntfrq_el0: 19.2 MHz (Snapdragon), 13 MHz (MediaTek), 24.576 MHz (Tensor), 1 GHz (Armv8.6). */
    static const uint64_t freqs[] = { 19200000u, 13000000u, 24576000u, 1000000000u };
    static const uint64_t uptimes[] = { 0, 5, 3599, 3600, DAY, 49 * DAY, 50 * DAY, 400 * DAY, 3650 * DAY };

    /* The defect: a TSC counted from boot traps from the 50th day on, and not on the 49th. */
    traps = 0; engine_ms(void_tsc_scale(49 * DAY * freqs[0], 0, freqs[0])); CHECK(traps == 0);
    engine_ms(void_tsc_scale(50 * DAY * freqs[0], 0, freqs[0]));
    CHECK(traps == 1 && trap_pc == 0x10001493u);

    for (unsigned f = 0; f < sizeof freqs / sizeof *freqs; ++f)
        for (unsigned u = 0; u < sizeof uptimes / sizeof *uptimes; ++u) {
            uint64_t freq = freqs[f], start = uptimes[u] * freq, base = tsc_base(start, freq);
            traps = 0;
            /* An hour of guest uptime at the start, like GetTickCount and QPC. */
            CHECK(void_tsc_scale(start, base, freq) == 3600ull * 3400000000u);
            uint32_t first = engine_ms(void_tsc_scale(start, base, freq));
            CHECK(first >= 3600000u && first <= 3600100u);
            /* Intervals keep their length and the counter never runs backwards. */
            uint32_t later = engine_ms(void_tsc_scale(start + 10 * freq, base, freq));
            CHECK(later - first >= 9999u && later - first <= 10001u);
            CHECK(void_tsc_scale(start + 1, base, freq) >= void_tsc_scale(start, base, freq));
            /* A process that stays alive for 49 days still does not trap. */
            engine_ms(void_tsc_scale(start + 49 * DAY * freq, base, freq));
            CHECK(traps == 0);
        }

    /* A real overflow and a zero divisor must still be reported. */
    uint32_t eax = 0, edx = CYCLES_PER_MS;
    traps = 0; lift32_divide(&eax, &edx, CYCLES_PER_MS, 4, 0, 0x10001493u); CHECK(traps == 1);
    lift32_divide(&eax, &edx, 0, 4, 0, 0x10001493u); CHECK(traps == 2);
    /* No counter frequency: raw ticks, still from the base. */
    CHECK(void_tsc_scale(1000, 400, 0) == 600);
    if (!failures) puts("guest TSC: PASS");
    return failures != 0;
}
