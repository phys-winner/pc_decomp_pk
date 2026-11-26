/* Sample-window and present-interval helpers. No logcat and no GL. */
#ifndef PK_MEASURE_H
#define PK_MEASURE_H

#include <stddef.h>
#include <stdint.h>

/* 1 when a finished location load, a visible look change, and no character
 * translation all hold for the two pose samples. Angles are degrees. */
int pk_window_accept(int location_loaded,
                     double x0, double y0, double z0, double yaw0, double pitch0,
                     double x1, double y1, double z1, double yaw1, double pitch1);

typedef struct pk_present_stats {
    uint32_t intervals;
    double duration_s;
    double median_interval_ms;
    double median_fps;
    double p95_interval_ms;
} pk_present_stats;

/* Reduce strictly increasing present timestamps (nanoseconds) to the median
 * interval. Returns 0 when fewer than two stamps are present or the series
 * is not strictly increasing. */
int pk_present_reduce(const uint64_t *timestamps_ns, size_t count, pk_present_stats *out);

#endif
