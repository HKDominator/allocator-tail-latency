#include "atl/clock.h"

#include <stdlib.h>
#include <string.h>

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static atl_ns percentile_of_sorted(const uint32_t *sorted, uint64_t n, double q)
{
    if (n == 0)
        return 0;
    double want = q * (double)n;
    uint64_t rank = (uint64_t)(want < 1.0 ? 1.0 : want);
    if (rank > n)
        rank = n;
    return (atl_ns)sorted[rank - 1];
}

atl_clock_cal atl_clock_calibrate(uint64_t iterations)
{
    atl_clock_cal cal;
    memset(&cal, 0, sizeof(cal));

    struct timespec res;
    if (clock_getres(CLOCK_MONOTONIC, &res) == 0)
        cal.resolution_ns = (atl_ns)res.tv_sec * ATL_NS_PER_S + (atl_ns)res.tv_nsec;

    if (iterations == 0)
        return cal;

    uint32_t *deltas = malloc(sizeof(uint32_t) * iterations);
    if (!deltas)
        return cal;

    /* Warm the vDSO page and the branch predictors first, so the measured
     * distribution describes steady state rather than first-call effects. */
    for (int i = 0; i < 10000; i++) {
        atl_ns a = atl_now_ns();
        atl_ns b = atl_now_ns();
        (void)a; (void)b;
    }

    atl_ns min_nonzero = UINT64_MAX;
    uint64_t zeros = 0;
    for (uint64_t i = 0; i < iterations; i++) {
        atl_ns t0 = atl_now_ns();
        atl_ns t1 = atl_now_ns();
        atl_ns d = t1 - t0;
        if (d == 0)
            zeros++;
        else if (d < min_nonzero)
            min_nonzero = d;
        /* Saturating cast: a pair of clock reads taking over four seconds
         * means the machine was descheduled, and clamping keeps that visible
         * as a huge outlier rather than wrapping into a small one. */
        deltas[i] = (d > UINT32_MAX) ? UINT32_MAX : (uint32_t)d;
    }

    qsort(deltas, iterations, sizeof(uint32_t), cmp_u32);

    cal.samples = iterations;
    cal.zero_deltas = zeros;
    cal.min_delta_ns = (min_nonzero == UINT64_MAX) ? 0 : min_nonzero;
    cal.overhead_p50_ns = percentile_of_sorted(deltas, iterations, 0.50);
    cal.overhead_p99_ns = percentile_of_sorted(deltas, iterations, 0.99);
    cal.overhead_p999_ns = percentile_of_sorted(deltas, iterations, 0.999);
    cal.overhead_max_ns = (atl_ns)deltas[iterations - 1];

    free(deltas);
    return cal;
}

void atl_spin_until(atl_ns deadline)
{
    /* Sleeping is only safe while there is far more time left than the
     * scheduler's granularity; inside that margin we spin, because overshooting
     * an intended start time is precisely how coordinated omission creeps in. */
    for (;;) {
        atl_ns now = atl_now_ns();
        if (now >= deadline)
            return;
        atl_ns remaining = deadline - now;
        if (remaining > 2 * ATL_NS_PER_MS) {
            struct timespec req;
            atl_ns sleep_for = remaining - ATL_NS_PER_MS;
            req.tv_sec = (time_t)(sleep_for / ATL_NS_PER_S);
            req.tv_nsec = (long)(sleep_for % ATL_NS_PER_S);
            nanosleep(&req, NULL);
        } else {
            atl_cpu_relax();
        }
    }
}
