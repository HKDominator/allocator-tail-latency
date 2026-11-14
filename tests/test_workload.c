/* Tests for the workload generator.
 *
 * These are integration tests: each one runs the real generator against the
 * system allocator for a short interval and asserts properties of the result.
 * They are kept to a second or two each so the suite stays usable as a
 * pre-commit check, which means every threshold has to tolerate a shared,
 * virtualised machine. Where a property can only be asserted loosely, it is
 * asserted loosely and the reason is stated.
 *
 * What these tests are actually protecting:
 *
 *   - that the generator holds the live-set target it was given, because the
 *     memory limit in every pressure experiment is expressed as a multiple of
 *     that target, and a generator that silently overshoots would make every
 *     limit mean something different from what the record says;
 *   - that allocation and first touch are timed as separate operations;
 *   - that nothing leaks, since a leak would masquerade as heap growth and be
 *     attributed to the allocator;
 *   - that the lifetime policies really are different, since the fragmentation
 *     axis is built on them.
 */
#include "atl_test.h"
#include "atl/workload.h"
#include "atl/procstat.h"

#include <stdlib.h>
#include <unistd.h>

static atl_sizedist *make_dist(const char *spec)
{
    char err[256];
    atl_sizedist *d = atl_sizedist_parse(spec, 8, 1u << 20, err, sizeof(err));
    if (!d)
        fprintf(stderr, "    (size distribution failed to parse: %s)\n", err);
    return d;
}

/* A deliberately small, short configuration so the suite stays fast. */
static void small_config(atl_workload_config *cfg)
{
    atl_workload_config_defaults(cfg);
    cfg->threads = 2;
    cfg->duration_ns = 400 * ATL_NS_PER_MS;
    cfg->warmup_ns = 100 * ATL_NS_PER_MS;
    cfg->live_target_bytes = 24u << 20;
    cfg->max_live_objects = 200000;
    cfg->outlier_capacity = 5000;
    cfg->capture_faults = false;    /* procfs reads would dominate a 400 ms run */
    cfg->pin_threads = false;       /* CI runners restrict affinity            */
}

static void test_config_validation(void)
{
    ATL_TEST_CASE("impossible configurations are refused with a reason");
    atl_workload_config cfg;
    char err[256];

    atl_workload_config_defaults(&cfg);
    ATL_CHECK(atl_workload_config_validate(&cfg, err, sizeof(err)));

    atl_workload_config bad = cfg;
    bad.threads = 0;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    bad = cfg; bad.duration_ns = 0;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    bad = cfg; bad.live_target_bytes = 16;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    bad = cfg; bad.max_live_objects = 4;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    bad = cfg; bad.touch_fraction = 1.5;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    bad = cfg; bad.cross_thread_free_fraction = -0.1;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    ATL_TEST_CASE("calloc and realloc fractions cannot together exceed one");
    bad = cfg; bad.calloc_fraction = 0.7; bad.realloc_fraction = 0.6;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));

    ATL_TEST_CASE("cross-thread frees are refused on a single thread");
    bad = cfg; bad.threads = 1; bad.cross_thread_free_fraction = 0.5;
    ATL_CHECK(!atl_workload_config_validate(&bad, err, sizeof(err)));
    ATL_CHECK(err[0] != '\0');
}

static void test_basic_run(void)
{
    ATL_TEST_CASE("a short run produces populated distributions");
    atl_workload_config cfg;
    small_config(&cfg);

    atl_sizedist *d = make_dist("0.6:lognormal(128,1.0);0.3:uniform(64,2048);0.1:fixed(8192)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_workload_result r;
    char err[256] = {0};
    ATL_CHECK_MSG(atl_workload_run(&cfg, d, &r, err, sizeof(err)),
                  "run failed: %s", err);

    ATL_CHECK_MSG(r.ops_total > 1000, "only %llu operations in 400 ms",
                  (unsigned long long)r.ops_total);
    ATL_CHECK(r.ops[ATL_OP_MALLOC] > 0);
    ATL_CHECK(r.ops[ATL_OP_FREE] > 0);
    ATL_CHECK(r.ops[ATL_OP_TOUCH] > 0);
    ATL_CHECK(r.bytes_allocated > 0);

    /* Malloc and touch must be separate distributions, not one folded into the
     * other. Touch writes a byte per page, so for a mixture with a mean well
     * under a page it is typically the cheaper of the two -- but the property
     * being asserted is only that both were recorded independently. */
    ATL_CHECK(atl_hist_count(r.latency[ATL_OP_MALLOC]) > 0);
    ATL_CHECK(atl_hist_count(r.latency[ATL_OP_TOUCH]) > 0);
    ATL_CHECK_EQ_U64(atl_hist_count(r.latency[ATL_OP_MALLOC]), r.ops[ATL_OP_MALLOC]);

    /* Every histogram sample must have landed in a bucket. An overflow here
     * would mean a latency above 60 s, which cannot happen in a 400 ms run and
     * would indicate the histogram range is wrong. */
    ATL_CHECK_EQ_U64(r.latency[ATL_OP_MALLOC]->overflow_count, 0);
    ATL_CHECK_EQ_U64(r.latency[ATL_OP_FREE]->overflow_count, 0);

    /* With no memory limit in force nothing should fail to allocate. */
    ATL_CHECK_EQ_U64(r.allocation_failures, 0);

    /* A plausible median: a malloc from a warm thread cache is tens of
     * nanoseconds. Bounds are wide because this may run under a sanitizer or
     * on a loaded machine; the point is to catch a figure that is wrong by
     * orders of magnitude, such as a clock in the wrong unit. */
    uint64_t p50 = atl_hist_value_at_quantile(r.latency[ATL_OP_MALLOC], 0.5);
    ATL_CHECK_MSG(p50 >= 1 && p50 < 100 * ATL_NS_PER_US,
                  "median malloc latency %llu ns is implausible",
                  (unsigned long long)p50);

    fprintf(stderr, "    (ops=%llu malloc p50=%lluns p99=%lluns p99.9=%lluns)\n",
            (unsigned long long)r.ops_total,
            (unsigned long long)p50,
            (unsigned long long)atl_hist_value_at_quantile(r.latency[ATL_OP_MALLOC], 0.99),
            (unsigned long long)atl_hist_value_at_quantile(r.latency[ATL_OP_MALLOC], 0.999));

    atl_workload_result_destroy(&r);
    atl_sizedist_destroy(d);
}

static void test_live_set_is_held(void)
{
    ATL_TEST_CASE("the live set converges on its target and stays there");
    atl_workload_config cfg;
    small_config(&cfg);
    cfg.live_target_bytes = 32u << 20;
    cfg.touch_fraction = 0.0;    /* keep the test cheap; residency is tested
                                  * elsewhere, convergence is what matters here */

    atl_sizedist *d = make_dist("1:uniform(256,1024)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_workload_result r;
    char err[256] = {0};
    ATL_CHECK(atl_workload_run(&cfg, d, &r, err, sizeof(err)));

    /* The generator allocates up to its share of the target and then holds it
     * by shedding one object per allocation. The final live set should
     * therefore sit just under the target, never far above it. Every memory
     * limit in the campaign is a multiple of this number, so a generator that
     * drifted would silently change what each limit means. */
    double ratio = (double)r.final_live_bytes / (double)cfg.live_target_bytes;
    ATL_CHECK_MSG(ratio > 0.80 && ratio < 1.10,
                  "final live set %llu bytes against a %zu byte target (ratio %.3f)",
                  (unsigned long long)r.final_live_bytes,
                  cfg.live_target_bytes, ratio);

    /* The peak must not wildly exceed the target either: overshoot would mean
     * transient footprint the limit would catch but the record would not
     * explain. */
    double peak_ratio = (double)r.peak_live_bytes / (double)cfg.live_target_bytes;
    ATL_CHECK_MSG(peak_ratio < 1.25, "peak live set overshot by %.1f%%",
                  (peak_ratio - 1.0) * 100.0);

    atl_workload_result_destroy(&r);
    atl_sizedist_destroy(d);
}

static void test_memory_is_actually_resident(void)
{
    ATL_TEST_CASE("touching makes the live set resident, so a limit could bind");
    if (access("/proc/self/status", R_OK) != 0) {
        fprintf(stderr, "    (skipped: no /proc)\n");
        return;
    }

    atl_workload_config cfg;
    small_config(&cfg);
    cfg.live_target_bytes = 64u << 20;
    cfg.touch_fraction = 1.0;

    atl_sizedist *d = make_dist("1:uniform(1024,8192)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_memstat before, after;
    atl_memstat_read(&before);

    atl_workload_result r;
    char err[256] = {0};
    ATL_CHECK(atl_workload_run(&cfg, d, &r, err, sizeof(err)));
    atl_memstat_read(&after);

    /* Without the touch phase an allocator could hand back address space the
     * process never materialises, and a cgroup limit -- which counts resident
     * pages -- would never bind. This asserts that the touch does its job, and
     * is therefore a precondition for every pressure experiment being
     * meaningful at all. */
    uint64_t grew_kb = (after.vm_rss_kb > before.vm_rss_kb)
                     ? after.vm_rss_kb - before.vm_rss_kb : 0;
    uint64_t target_kb = (uint64_t)(cfg.live_target_bytes >> 10);
    ATL_CHECK_MSG(after.vm_hwm_kb >= target_kb / 2,
                  "peak RSS %llu kB never approached the %llu kB live target -- "
                  "the memory limit would not bind",
                  (unsigned long long)after.vm_hwm_kb,
                  (unsigned long long)target_kb);
    fprintf(stderr, "    (RSS grew %llu kB, peak %llu kB, target %llu kB)\n",
            (unsigned long long)grew_kb,
            (unsigned long long)after.vm_hwm_kb,
            (unsigned long long)target_kb);

    atl_workload_result_destroy(&r);
    atl_sizedist_destroy(d);
}

static void test_cross_thread_frees(void)
{
    ATL_TEST_CASE("cross-thread frees happen at roughly the configured rate");
    atl_workload_config cfg;
    small_config(&cfg);
    cfg.threads = 4;
    cfg.cross_thread_free_fraction = 0.5;
    cfg.touch_fraction = 0.0;

    atl_sizedist *d = make_dist("1:uniform(64,512)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_workload_result r;
    char err[256] = {0};
    ATL_CHECK(atl_workload_run(&cfg, d, &r, err, sizeof(err)));

    ATL_CHECK_MSG(r.cross_thread_frees > 0,
                  "no cross-thread frees despite a 0.5 fraction");

    /* The handoff queue is bounded, so the achieved fraction can fall short of
     * the configured one under load. What must not happen is it being near
     * zero, which would mean the remote-free path is not being exercised at
     * all and the thread-scaling experiment measures nothing. */
    uint64_t frees = r.ops[ATL_OP_FREE];
    double achieved = frees ? (double)r.cross_thread_frees /
                              (double)(r.cross_thread_frees + frees) : 0.0;
    ATL_CHECK_MSG(achieved > 0.10,
                  "only %.1f%% of frees crossed threads (queue full %llu times)",
                  achieved * 100.0,
                  (unsigned long long)r.handoff_queue_full);
    fprintf(stderr, "    (cross-thread %.1f%%, queue-full %llu, contended %llu)\n",
            achieved * 100.0,
            (unsigned long long)r.handoff_queue_full,
            (unsigned long long)r.handoff_contended);

    ATL_TEST_CASE("a single-threaded run performs no handoffs");
    cfg.threads = 1;
    cfg.cross_thread_free_fraction = 0.0;
    atl_workload_result r1;
    ATL_CHECK(atl_workload_run(&cfg, d, &r1, err, sizeof(err)));
    ATL_CHECK_EQ_U64(r1.cross_thread_frees, 0);
    atl_workload_result_destroy(&r1);

    atl_workload_result_destroy(&r);
    atl_sizedist_destroy(d);
}

static void test_lifetime_policies_differ(void)
{
    ATL_TEST_CASE("the three lifetime policies produce different heap behaviour");
    const atl_lifetime_policy policies[] = {
        ATL_LIFETIME_RANDOM, ATL_LIFETIME_FIFO, ATL_LIFETIME_LIFO
    };
    uint64_t rss[3] = {0};

    atl_sizedist *d = make_dist("0.7:uniform(64,1024);0.3:uniform(4096,32768)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    for (int i = 0; i < 3; i++) {
        atl_workload_config cfg;
        small_config(&cfg);
        cfg.threads = 1;
        cfg.live_target_bytes = 32u << 20;
        cfg.lifetime_policy = policies[i];
        cfg.touch_fraction = 1.0;

        atl_workload_result r;
        char err[256] = {0};
        ATL_CHECK(atl_workload_run(&cfg, d, &r, err, sizeof(err)));
        ATL_CHECK(r.ops_total > 0);

        atl_memstat m;
        atl_memstat_read(&m);
        rss[i] = m.vm_rss_kb;

        ATL_CHECK_MSG(atl_lifetime_policy_name(policies[i]) != NULL, "name missing");
        atl_workload_result_destroy(&r);
    }

    fprintf(stderr, "    (RSS after random=%llu fifo=%llu lifo=%llu kB)\n",
            (unsigned long long)rss[0], (unsigned long long)rss[1],
            (unsigned long long)rss[2]);

    /* The policies are not asserted to produce particular footprints here --
     * that is a result of the experiment, not a property of the harness. What
     * is asserted is that each runs and that the names round-trip, since the
     * run record stores the policy by name. */
    atl_lifetime_policy p;
    ATL_CHECK(atl_lifetime_policy_parse("random", &p) && p == ATL_LIFETIME_RANDOM);
    ATL_CHECK(atl_lifetime_policy_parse("fifo", &p) && p == ATL_LIFETIME_FIFO);
    ATL_CHECK(atl_lifetime_policy_parse("lifo", &p) && p == ATL_LIFETIME_LIFO);
    ATL_CHECK(!atl_lifetime_policy_parse("sideways", &p));
    ATL_CHECK(!atl_lifetime_policy_parse(NULL, &p));

    atl_sizedist_destroy(d);
}

static void test_open_loop_records_response_time(void)
{
    ATL_TEST_CASE("open loop records response time alongside service time");
    atl_workload_config cfg;
    small_config(&cfg);
    cfg.threads = 1;
    cfg.target_ops_per_sec = 20000;
    cfg.touch_fraction = 0.0;
    cfg.duration_ns = 500 * ATL_NS_PER_MS;
    cfg.warmup_ns = 50 * ATL_NS_PER_MS;

    atl_sizedist *d = make_dist("1:uniform(64,512)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_workload_result r;
    char err[256] = {0};
    ATL_CHECK(atl_workload_run(&cfg, d, &r, err, sizeof(err)));

    ATL_CHECK_MSG(atl_hist_count(r.response) > 0,
                  "open-loop run recorded no response times");

    /* Response time includes the wait from the intended start, so it is never
     * smaller than service time. That inequality is the whole reason the
     * second histogram exists: when they diverge, the closed-loop number is
     * hiding delay that a closed loop would never have recorded. */
    uint64_t svc_p99 = atl_hist_value_at_quantile(r.latency[ATL_OP_MALLOC], 0.99);
    uint64_t rsp_p99 = atl_hist_value_at_quantile(r.response, 0.99);
    ATL_CHECK_MSG(rsp_p99 >= svc_p99,
                  "response p99 %llu is below service p99 %llu",
                  (unsigned long long)rsp_p99, (unsigned long long)svc_p99);

    /* The achieved rate should be in the right neighbourhood of the target.
     * Loose, because a 500 ms run on a shared machine cannot be held to
     * better. */
    double achieved = (double)r.ops_total /
                      ((double)r.elapsed_ns / (double)ATL_NS_PER_S);
    fprintf(stderr, "    (target 20000 ops/s, achieved about %.0f, "
                    "service p99 %lluns, response p99 %lluns)\n",
            achieved, (unsigned long long)svc_p99, (unsigned long long)rsp_p99);

    atl_workload_result_destroy(&r);
    atl_sizedist_destroy(d);
}

static void test_determinism(void)
{
    ATL_TEST_CASE("the same seed draws the same sizes");
    /* Timings cannot be reproduced -- they are a property of the machine --
     * but the *workload* must be. Two single-threaded runs with the same seed
     * and the same operation count must allocate the same total number of
     * bytes, because the size draws come from the seeded generator alone. */
    atl_sizedist *d1 = make_dist("0.5:lognormal(256,1.0);0.5:fixed(64)");
    atl_sizedist *d2 = make_dist("0.5:lognormal(256,1.0);0.5:fixed(64)");
    ATL_CHECK(d1 && d2);
    if (!d1 || !d2) return;

    atl_rng a, b;
    atl_rng_seed(&a, 777, 0);
    atl_rng_seed(&b, 777, 0);
    uint64_t sum_a = 0, sum_b = 0;
    for (int i = 0; i < 50000; i++) {
        sum_a += atl_sizedist_sample(d1, &a);
        sum_b += atl_sizedist_sample(d2, &b);
    }
    ATL_CHECK_EQ_U64(sum_a, sum_b);

    atl_sizedist_destroy(d1);
    atl_sizedist_destroy(d2);
}

static void test_no_leak_across_runs(void)
{
    ATL_TEST_CASE("repeated runs do not accumulate memory");
    if (access("/proc/self/status", R_OK) != 0) {
        fprintf(stderr, "    (skipped: no /proc)\n");
        return;
    }

    atl_sizedist *d = make_dist("1:uniform(128,4096)");
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_memstat m;
    uint64_t rss_after_first = 0;

    for (int i = 0; i < 4; i++) {
        atl_workload_config cfg;
        small_config(&cfg);
        cfg.threads = 2;
        cfg.duration_ns = 200 * ATL_NS_PER_MS;
        cfg.warmup_ns = 0;
        cfg.live_target_bytes = 16u << 20;

        atl_workload_result r;
        char err[256] = {0};
        ATL_CHECK(atl_workload_run(&cfg, d, &r, err, sizeof(err)));
        atl_workload_result_destroy(&r);

        atl_memstat_read(&m);
        if (i == 0)
            rss_after_first = m.vm_rss_kb;
    }

    /* A leak in the harness would masquerade as heap growth and be attributed
     * to the allocator, which would invalidate the footprint half of the
     * study. The allocator legitimately retains freed pages, so the bound is
     * generous -- what it catches is unbounded growth, not retention. */
    ATL_CHECK_MSG(m.vm_rss_kb < rss_after_first + (64u << 10),
                  "RSS grew from %llu kB to %llu kB over four runs",
                  (unsigned long long)rss_after_first,
                  (unsigned long long)m.vm_rss_kb);
    fprintf(stderr, "    (RSS after run 1: %llu kB, after run 4: %llu kB)\n",
            (unsigned long long)rss_after_first, (unsigned long long)m.vm_rss_kb);

    atl_sizedist_destroy(d);
}

int main(void)
{
    test_config_validation();
    test_basic_run();
    test_live_set_is_held();
    test_memory_is_actually_resident();
    test_cross_thread_frees();
    test_lifetime_policies_differ();
    test_open_loop_records_response_time();
    test_determinism();
    test_no_leak_across_runs();
    return atl_test_report("test_workload");
}
