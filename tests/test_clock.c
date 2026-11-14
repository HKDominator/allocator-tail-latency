/* Tests for the time source.
 *
 * These assert properties, not numbers. The actual clock overhead is a property
 * of the machine and gets recorded per run; what has to hold everywhere is that
 * the clock is monotonic, that it advances at roughly the right rate, that
 * calibration produces an ordered set of percentiles, and that the open-loop
 * spin lands on its deadline rather than past it.
 *
 * The bounds are deliberately loose. These run in CI on a shared runner, and a
 * test that fails because a virtual machine was descheduled teaches nothing.
 */
#include "atl_test.h"
#include "atl/clock.h"

static void test_monotonic(void)
{
    ATL_TEST_CASE("the clock never goes backwards");
    atl_ns prev = atl_now_ns();
    int backwards = 0;
    for (int i = 0; i < 200000; i++) {
        atl_ns now = atl_now_ns();
        if (now < prev)
            backwards++;
        prev = now;
    }
    ATL_CHECK_EQ_U64(backwards, 0);
}

static void test_advances_at_the_right_rate(void)
{
    ATL_TEST_CASE("a 50 ms sleep measures as roughly 50 ms");
    struct timespec req = {0, 50 * 1000 * 1000};
    atl_ns t0 = atl_now_ns();
    nanosleep(&req, NULL);
    atl_ns t1 = atl_now_ns();
    atl_ns elapsed = t1 - t0;

    /* Lower bound is tight -- nanosleep must not return early. Upper bound is
     * generous because a loaded or virtualised machine oversleeps freely. */
    ATL_CHECK_MSG(elapsed >= 48 * ATL_NS_PER_MS,
                  "50 ms sleep measured as %llu ns, too short",
                  (unsigned long long)elapsed);
    ATL_CHECK_MSG(elapsed < 2 * ATL_NS_PER_S,
                  "50 ms sleep measured as %llu ns, implausibly long",
                  (unsigned long long)elapsed);
}

static void test_realtime_is_a_plausible_wall_clock(void)
{
    ATL_TEST_CASE("the wall clock reads as a date after 2020");
    atl_ns rt = atl_realtime_ns();
    /* 2020-01-01T00:00:00Z in nanoseconds. A record stamped before that means
     * the machine's clock is unset and the run cannot be lined up against
     * externally sampled counters. */
    ATL_CHECK(rt > 1577836800ULL * ATL_NS_PER_S);
}

static void test_calibration_shape(void)
{
    ATL_TEST_CASE("calibration returns an ordered, plausible overhead distribution");
    atl_clock_cal cal = atl_clock_calibrate(200000);

    ATL_CHECK_EQ_U64(cal.samples, 200000);
    ATL_CHECK(cal.overhead_p50_ns <= cal.overhead_p99_ns);
    ATL_CHECK(cal.overhead_p99_ns <= cal.overhead_p999_ns);
    ATL_CHECK(cal.overhead_p999_ns <= cal.overhead_max_ns);

    /* A median pair of clock reads taking more than a microsecond means the
     * read is going through a syscall rather than the vDSO, which would make
     * every latency in the campaign dominated by instrumentation. Worth
     * failing loudly: this is the check that catches a kernel or container
     * configuration that would invalidate the whole run. */
    ATL_CHECK_MSG(cal.overhead_p50_ns < 1000,
                  "median clock-pair overhead %llu ns -- the clock is probably "
                  "not served from the vDSO",
                  (unsigned long long)cal.overhead_p50_ns);

    /* Either the clock resolves individual pairs, or it reports them as zero.
     * Both are informative; what would be wrong is claiming nanosecond
     * resolution while every delta is identical and non-zero. */
    ATL_CHECK(cal.zero_deltas <= cal.samples);
    if (cal.zero_deltas < cal.samples)
        ATL_CHECK(cal.min_delta_ns > 0);
}

static void test_calibration_handles_zero(void)
{
    ATL_TEST_CASE("calibrating with zero iterations is harmless");
    atl_clock_cal cal = atl_clock_calibrate(0);
    ATL_CHECK_EQ_U64(cal.samples, 0);
    ATL_CHECK_EQ_U64(cal.overhead_max_ns, 0);
    /* clock_getres still answers, so the resolution field stays meaningful. */
    ATL_CHECK(cal.resolution_ns > 0);
}

static void test_spin_until_hits_its_deadline(void)
{
    ATL_TEST_CASE("the open-loop spin lands on the deadline, not before it");
    const atl_ns targets[] = {0, 50 * ATL_NS_PER_US, 3 * ATL_NS_PER_MS};
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        atl_ns start = atl_now_ns();
        atl_ns deadline = start + targets[i];
        atl_spin_until(deadline);
        atl_ns after = atl_now_ns();

        /* Never early: returning before the intended start time is what
         * silently reintroduces coordinated omission into an open-loop
         * generator. */
        ATL_CHECK_MSG(after >= deadline,
                      "spin returned %llu ns early for a %llu ns wait",
                      (unsigned long long)(deadline - after),
                      (unsigned long long)targets[i]);
    }
}

static void test_spin_until_past_deadline_returns_immediately(void)
{
    ATL_TEST_CASE("a deadline already in the past returns at once");
    atl_ns now = atl_now_ns();
    atl_ns t0 = atl_now_ns();
    atl_spin_until(now - ATL_NS_PER_S);
    atl_ns t1 = atl_now_ns();
    ATL_CHECK_MSG(t1 - t0 < 100 * ATL_NS_PER_MS,
                  "returning from a past deadline took %llu ns",
                  (unsigned long long)(t1 - t0));
}

int main(void)
{
    test_monotonic();
    test_advances_at_the_right_rate();
    test_realtime_is_a_plausible_wall_clock();
    test_calibration_shape();
    test_calibration_handles_zero();
    test_spin_until_hits_its_deadline();
    test_spin_until_past_deadline_returns_immediately();
    return atl_test_report("test_clock");
}
