/* Time source for the measurement.
 *
 * Everything the project claims is a statement about a duration, so the clock
 * and its cost are part of the experimental apparatus and get reported with the
 * results rather than assumed away.
 *
 * CLOCK_MONOTONIC is used, read through the vDSO. The alternatives and why they
 * were not chosen:
 *
 *   - RDTSC / RDTSCP: fewer cycles, but needs an invariant-TSC guarantee, a
 *     calibration to wall time, and serialising instructions to stop the read
 *     from drifting across the call boundary. Under a hypervisor -- and WSL2 is
 *     one -- TSC may be trapped or offset per vCPU. The extra tens of
 *     nanoseconds of clock_gettime are a cost I can measure and report; a
 *     silently wrong TSC is not.
 *   - CLOCK_MONOTONIC_RAW: immune to NTP slew, but on many kernels it is not
 *     served from the vDSO and falls back to a real syscall, which would cost
 *     more than the allocations being timed.
 *   - CLOCK_THREAD_CPUTIME_ID: measures CPU time, which deliberately excludes
 *     time spent descheduled. Since a large part of the tail this project is
 *     hunting is exactly time spent off-CPU in reclaim, that clock would hide
 *     the phenomenon.
 *
 * The calibration below measures what a back-to-back pair of reads costs, so
 * the report can state the noise floor instead of claiming a resolution the
 * instrument does not have.
 */
#ifndef ATL_CLOCK_H
#define ATL_CLOCK_H

#include <stdint.h>
#include <time.h>

typedef uint64_t atl_ns;

#define ATL_NS_PER_US 1000ULL
#define ATL_NS_PER_MS 1000000ULL
#define ATL_NS_PER_S  1000000000ULL

/* Spin hint. On x86 PAUSE both saves power and avoids the memory-order
 * violation penalty when leaving a tight loop; on aarch64 YIELD is the
 * equivalent. Anywhere else an empty barrier is enough to stop the compiler
 * hoisting the loop condition. */
static inline void atl_cpu_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

static inline atl_ns atl_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (atl_ns)ts.tv_sec * ATL_NS_PER_S + (atl_ns)ts.tv_nsec;
}

/* Wall-clock reference, recorded once per run so a run record can be lined up
 * against externally sampled counters. Never used for latency. */
static inline atl_ns atl_realtime_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (atl_ns)ts.tv_sec * ATL_NS_PER_S + (atl_ns)ts.tv_nsec;
}

typedef struct {
    atl_ns   resolution_ns;    /* what clock_getres claims                   */
    atl_ns   min_delta_ns;     /* smallest non-zero delta actually observed  */
    atl_ns   overhead_p50_ns;  /* cost of one timed-pair, median             */
    atl_ns   overhead_p99_ns;
    atl_ns   overhead_p999_ns;
    atl_ns   overhead_max_ns;  /* the floor under any tail claim             */
    uint64_t zero_deltas;      /* pairs that could not be told apart         */
    uint64_t samples;
} atl_clock_cal;

/* Measure the clock against itself: `iterations` back-to-back read pairs with
 * nothing in between. The resulting distribution is the floor below which no
 * measured latency means anything.
 *
 * Exact percentiles from a sorted sample, not from a histogram: this is the
 * measurement that establishes the histogram's own error floor, so it must not
 * inherit it. Allocates one array of `iterations` 32-bit values. */
atl_clock_cal atl_clock_calibrate(uint64_t iterations);

/* Busy-wait until `deadline`, yielding the CPU only when the remaining time is
 * long enough that sleeping cannot overshoot. Used by the open-loop workload
 * generator to hit intended start times without sleeping through them. */
void atl_spin_until(atl_ns deadline);

#endif /* ATL_CLOCK_H */
