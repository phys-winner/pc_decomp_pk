#include "measure.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A still character may jitter below a centimetre in this engine's units.
 * One degree of yaw or pitch is enough to see the view change. */
static const double k_still_units = 0.05;
static const double k_look_degrees = 1.0;

static double wrap_degrees(double delta)
{
    while (delta > 180.0) delta -= 360.0;
    while (delta < -180.0) delta += 360.0;
    return delta;
}

int pk_window_accept(int location_loaded,
                     double x0, double y0, double z0, double yaw0, double pitch0,
                     double x1, double y1, double z1, double yaw1, double pitch1)
{
    double dx, dy, dz, moved, yaw, pitch;
    if (!location_loaded) return 0;
    if (!isfinite(x0) || !isfinite(y0) || !isfinite(z0) ||
        !isfinite(x1) || !isfinite(y1) || !isfinite(z1) ||
        !isfinite(yaw0) || !isfinite(pitch0) || !isfinite(yaw1) || !isfinite(pitch1))
        return 0;
    dx = x1 - x0;
    dy = y1 - y0;
    dz = z1 - z0;
    moved = sqrt(dx * dx + dy * dy + dz * dz);
    if (!(moved < k_still_units)) return 0;
    yaw = fabs(wrap_degrees(yaw1 - yaw0));
    pitch = fabs(wrap_degrees(pitch1 - pitch0));
    if (!(yaw >= k_look_degrees || pitch >= k_look_degrees)) return 0;
    return 1;
}

static int compare_u64(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left;
    uint64_t b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

int pk_present_reduce(const uint64_t *timestamps_ns, size_t count, pk_present_stats *out)
{
    uint64_t *gaps;
    size_t intervals, index, p95_index;
    if (!timestamps_ns || !out || count < 2) return 0;
    for (index = 1; index < count; ++index)
        if (timestamps_ns[index] <= timestamps_ns[index - 1]) return 0;
    intervals = count - 1;
    gaps = (uint64_t *)malloc(intervals * sizeof *gaps);
    if (!gaps) return 0;
    for (index = 0; index < intervals; ++index)
        gaps[index] = timestamps_ns[index + 1] - timestamps_ns[index];
    qsort(gaps, intervals, sizeof *gaps, compare_u64);
    memset(out, 0, sizeof *out);
    out->intervals = (uint32_t)intervals;
    out->duration_s = (double)(timestamps_ns[count - 1] - timestamps_ns[0]) / 1e9;
    if (intervals & 1u)
        out->median_interval_ms = (double)gaps[intervals / 2] / 1e6;
    else
        out->median_interval_ms = ((double)gaps[intervals / 2 - 1] + (double)gaps[intervals / 2]) / 2.0 / 1e6;
    out->median_fps = out->median_interval_ms > 0.0 ? 1000.0 / out->median_interval_ms : 0.0;
    /* Nearest-rank p95: the smallest interval at or above the 95th percent. */
    p95_index = (size_t)ceil(0.95 * (double)intervals) - 1;
    if (p95_index >= intervals) p95_index = intervals - 1;
    out->p95_interval_ms = (double)gaps[p95_index] / 1e6;
    free(gaps);
    return 1;
}
