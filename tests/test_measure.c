/* Drives android/host/measure.c. The expected interval is the gap used to
 * build the series, not a stored FPS constant. */
#include "../android/host/measure.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void expect(int condition, const char *name)
{
    if (condition) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    ++failures;
}

static void fill_uniform(uint64_t *stamps, size_t count, uint64_t gap_ns)
{
    size_t i;
    stamps[0] = 1000000000ull;
    for (i = 1; i < count; ++i) stamps[i] = stamps[0] + gap_ns * i;
}

int main(void)
{
    pk_present_stats stats;
    uint64_t uniform[501];
    uint64_t mixed[6];
    uint64_t slow[301];
    uint64_t gap_ns = 20000000ull; /* 20 ms -> 50 FPS, built into the stamps */
    size_t i;
    double median_gap_ms;
    double moved_x = 1.0 + 0.2;
    double tiny_x = 1.0 + 0.01;
    double still_x = 1.0 + 0.04;

    expect(pk_window_accept(1, 1, 2, 3, 10, -2, 1, 2, 3, 40, -2) == 1, "loaded still look");
    expect(pk_window_accept(0, 1, 2, 3, 10, -2, 1, 2, 3, 40, -2) == 0, "not loaded");
    expect(pk_window_accept(1, 1, 2, 3, 10, -2, moved_x, 2, 3, 40, -2) == 0, "translated");
    expect(pk_window_accept(1, 1, 2, 3, 10, -2, tiny_x, 2, 3, 10.2, -2) == 0, "look too small");
    expect(pk_window_accept(1, 0, 0, 0, 350, 0, 0, 0, 0, 10, 0) == 1, "yaw wrapped");
    expect(pk_window_accept(1, 1, 2, 3, 0, 0, still_x, 2.0, 3.0, 0, 5) == 1, "pitch only under epsilon");

    fill_uniform(uniform, 501, gap_ns);
    expect(pk_present_reduce(uniform, 501, &stats) == 1, "uniform reduce");
    median_gap_ms = (double)gap_ns / 1e6;
    expect(stats.intervals == 500, "uniform intervals");
    expect(fabs(stats.duration_s - 10.0) < 1e-9, "uniform duration");
    expect(fabs(stats.median_interval_ms - median_gap_ms) < 1e-9, "uniform median interval");
    expect(fabs(stats.median_fps - (1000.0 / median_gap_ms)) < 1e-9, "uniform median fps");
    expect(stats.median_fps >= 30.0, "uniform meets floor");
    expect(fabs(stats.p95_interval_ms - median_gap_ms) < 1e-9, "uniform p95");

    mixed[0] = 0;
    for (i = 1; i < 5; ++i) mixed[i] = mixed[i - 1] + gap_ns;
    mixed[5] = mixed[4] + 100000000ull;
    expect(pk_present_reduce(mixed, 6, &stats) == 1, "mixed reduce");
    expect(fabs(stats.median_interval_ms - median_gap_ms) < 1e-9, "mixed median is the short gap");
    expect(stats.median_fps > 30.0, "mixed median fps");
    expect(stats.p95_interval_ms > stats.median_interval_ms, "mixed p95 above median");

    fill_uniform(slow, 301, 50000000ull);
    expect(pk_present_reduce(slow, 301, &stats) == 1, "slow reduce");
    expect(stats.median_fps < 30.0, "slow misses floor");
    expect(stats.duration_s >= 10.0, "slow window length");

    uniform[3] = uniform[2];
    expect(pk_present_reduce(uniform, 501, &stats) == 0, "non-increasing rejected");
    expect(pk_present_reduce(uniform, 1, &stats) == 0, "one stamp rejected");

    if (failures) {
        fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
