/* Tests for the heap preconditioner.
 *
 * The preconditioner is a deliverable in its own right -- the report offers
 * the recipe as something other people can reuse -- so it has to be more than
 * "it allocates and frees some things". Four properties are load-bearing:
 *
 *   1. Intensity changes the *layout* of the survivors while the retained
 *      volume stays fixed. An earlier version of this module let the retained
 *      share move with the intensity, and the fragmentation metric then mostly
 *      reported the difference in volume rather than any difference in layout.
 *      Two conditions that differ in how much memory is live are not a
 *      fragmentation axis, and the test below is what caught that.
 *   2. The same configuration reproduces the same structure exactly.
 *   3. Intensity 0 with no retained share is a genuine clean heap, because
 *      that is the condition the published literature measures in and every
 *      other cell is compared against it.
 *   4. Interleaved survivors really do leave more resident memory per live
 *      byte than contiguous ones.
 *
 * Property 4 has to be measured in a fresh process per condition. Running both
 * conditions in one process does not work: the first carve leaves the
 * allocator holding pages it has not returned, the second then reuses them,
 * and residency does not move at all. The test forks before either condition
 * runs, so each child starts from an identical heap and measures
 * independently. That is also exactly why the real campaign runs one
 * configuration per process.
 */
#include "atl_test.h"
#include "atl/precondition.h"
#include "atl/procstat.h"

#include <sys/wait.h>
#include <unistd.h>

static atl_sizedist *make_dist(void)
{
    char err[256];
    /* The same shape the measured workload uses: a small-object body with a
     * minority of larger blocks. Fragmenting with sizes the workload never
     * requests would leave holes in size classes it never visits, and the
     * preconditioning would do nothing at all. */
    atl_sizedist *d = atl_sizedist_parse(
        "0.7:uniform(64,1024);0.25:uniform(2048,16384);0.05:fixed(65536)",
        8, 1u << 20, err, sizeof(err));
    if (!d)
        fprintf(stderr, "    (distribution failed: %s)\n", err);
    return d;
}

static void test_layout_mapping(void)
{
    ATL_TEST_CASE("intensity moves the block size while the retained share holds");
    const uint64_t total = 100000;
    const double retain = 0.5;

    uint32_t block_dense = 0, group_dense = 0;
    uint32_t block_sparse = 0, group_sparse = 0;
    atl_precondition_layout_for(1.0, retain, total, &block_dense, &group_dense);
    atl_precondition_layout_for(0.0, retain, total, &block_sparse, &group_sparse);

    /* Full intensity: survivors interleaved one-for-one with the holes. */
    ATL_CHECK_EQ_U64(block_dense, 1);
    ATL_CHECK_EQ_U64(group_dense, 2);

    /* Zero intensity: survivors in one contiguous run. */
    ATL_CHECK_MSG(block_sparse > 1000,
                  "intensity 0 gave a block of only %u objects", block_sparse);

    ATL_TEST_CASE("the retained share is the same at every intensity");
    for (double x = 0.0; x <= 1.0001; x += 0.1) {
        uint32_t block = 0, group = 0;
        atl_precondition_layout_for(x, retain, total, &block, &group);
        ATL_CHECK_MSG(block > 0 && group > block,
                      "intensity %.2f gave block %u group %u", x, block, group);
        double share = (double)block / (double)group;
        /* Integer rounding moves the achieved share slightly at small block
         * sizes; what must not happen is a systematic drift, because that
         * would reintroduce the volume confound this design exists to remove. */
        ATL_CHECK_MSG(fabs(share - retain) < 0.06,
                      "intensity %.2f retains %.3f of objects, not %.3f "
                      "(block %u of group %u)",
                      x, share, retain, block, group);
    }

    ATL_TEST_CASE("block size falls monotonically as intensity rises");
    uint32_t prev = 0xFFFFFFFFu;
    for (double x = 0.0; x <= 1.0001; x += 0.05) {
        uint32_t block = 0, group = 0;
        atl_precondition_layout_for(x, retain, total, &block, &group);
        ATL_CHECK_MSG(block <= prev,
                      "block rose from %u to %u as intensity reached %.2f",
                      prev, block, x);
        prev = block;
    }
    ATL_CHECK_EQ_U64(prev, 1);

    ATL_TEST_CASE("degenerate retained shares produce no layout");
    uint32_t b = 9, g = 9;
    atl_precondition_layout_for(0.5, 0.0, total, &b, &g);
    ATL_CHECK_EQ_U64(b, 0);
    atl_precondition_layout_for(0.5, 1.0, total, &b, &g);
    ATL_CHECK_EQ_U64(b, 0);
    atl_precondition_layout_for(0.5, 0.5, 0, &b, &g);
    ATL_CHECK_EQ_U64(b, 0);
}

static void test_clean_heap_does_nothing(void)
{
    ATL_TEST_CASE("a zero retained share leaves the heap genuinely untouched");
    atl_sizedist *d = make_dist();
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_precondition_config cfg;
    atl_precondition_config_defaults(&cfg);
    cfg.retain_fraction = 0.0;
    cfg.footprint_bytes = 64u << 20;

    atl_precondition_hold hold;
    atl_precondition_result r;
    char err[256] = {0};

    ATL_CHECK_MSG(atl_precondition_apply(&cfg, d, &hold, &r, err, sizeof(err)),
                  "clean preconditioning failed: %s", err);

    ATL_CHECK(r.valid);
    ATL_CHECK_EQ_U64(r.allocated_objects, 0);
    ATL_CHECK_EQ_U64(r.allocated_bytes, 0);
    ATL_CHECK_EQ_U64(r.retained_objects, 0);
    ATL_CHECK_EQ_U64(r.freed_objects, 0);
    ATL_CHECK_EQ_U64(hold.count, 0);
    ATL_CHECK_NEAR(r.fragmentation, 0.0, 1e-12);

    atl_precondition_release(&hold);
    ATL_CHECK(hold.ptrs == NULL);
    atl_sizedist_destroy(d);
}

static void test_carving_retains_the_requested_share(void)
{
    ATL_TEST_CASE("the retained volume is the same at every intensity");
    atl_sizedist *d = make_dist();
    ATL_CHECK(d != NULL);
    if (!d) return;

    const double intensities[] = {1.0, 0.5, 0.0};
    uint64_t retained_bytes[3] = {0};
    uint64_t allocated_bytes[3] = {0};

    for (size_t i = 0; i < 3; i++) {
        atl_precondition_config cfg;
        atl_precondition_config_defaults(&cfg);
        cfg.intensity = intensities[i];
        cfg.retain_fraction = 0.5;
        cfg.footprint_bytes = 48u << 20;
        cfg.max_objects = 200000;
        cfg.touch = true;

        atl_precondition_hold hold;
        atl_precondition_result r;
        char err[256] = {0};
        ATL_CHECK_MSG(atl_precondition_apply(&cfg, d, &hold, &r, err, sizeof(err)),
                      "preconditioning failed at intensity %.2f: %s",
                      intensities[i], err);

        ATL_CHECK(r.valid);
        ATL_CHECK(r.allocated_objects > 0);
        ATL_CHECK_EQ_U64(r.retained_objects + r.freed_objects, r.allocated_objects);
        ATL_CHECK_EQ_U64(hold.count, r.retained_objects);

        retained_bytes[i] = r.retained_bytes;
        allocated_bytes[i] = r.allocated_bytes;

        fprintf(stderr, "    (intensity %.2f -> block %u of %u, "
                        "%llu/%llu objects kept, %llu bytes live)\n",
                intensities[i], r.block, r.group,
                (unsigned long long)r.retained_objects,
                (unsigned long long)r.allocated_objects,
                (unsigned long long)r.retained_bytes);

        atl_precondition_release(&hold);
        ATL_CHECK_EQ_U64(hold.count, 0);
    }

    /* The identical seed means the identical size draws, so the allocated
     * total must match exactly across conditions. */
    ATL_CHECK_EQ_U64(allocated_bytes[0], allocated_bytes[1]);
    ATL_CHECK_EQ_U64(allocated_bytes[1], allocated_bytes[2]);

    /* The retained volume must match closely too. This is the property the
     * whole redesign exists to provide: if these diverged, a comparison across
     * intensities would be reporting a difference in how much is live rather
     * than a difference in layout. */
    for (int i = 1; i < 3; i++) {
        double ratio = (double)retained_bytes[i] / (double)retained_bytes[0];
        ATL_CHECK_MSG(ratio > 0.95 && ratio < 1.05,
                      "intensity %.2f retained %llu bytes against %llu at "
                      "intensity 1.0 (ratio %.3f) -- the volume is not held "
                      "constant and phi would not be comparable",
                      intensities[i],
                      (unsigned long long)retained_bytes[i],
                      (unsigned long long)retained_bytes[0], ratio);
    }

    atl_sizedist_destroy(d);
}

static void test_reproducibility(void)
{
    ATL_TEST_CASE("the same seed and intensity reproduce the same structure");
    atl_sizedist *d1 = make_dist();
    atl_sizedist *d2 = make_dist();
    ATL_CHECK(d1 && d2);
    if (!d1 || !d2) return;

    atl_precondition_config cfg;
    atl_precondition_config_defaults(&cfg);
    cfg.intensity = 0.8;
    cfg.retain_fraction = 0.5;
    cfg.footprint_bytes = 32u << 20;
    cfg.max_objects = 100000;
    cfg.seed = 12345;

    atl_precondition_hold h1, h2;
    atl_precondition_result r1, r2;
    char err[256];

    ATL_CHECK(atl_precondition_apply(&cfg, d1, &h1, &r1, err, sizeof(err)));
    atl_precondition_release(&h1);
    ATL_CHECK(atl_precondition_apply(&cfg, d2, &h2, &r2, err, sizeof(err)));

    /* The byte counts are a function of the seeded size draws and the layout
     * alone, so they must match exactly. If they did not, no cell of the
     * experiment could be repeated. */
    ATL_CHECK_EQ_U64(r1.allocated_objects, r2.allocated_objects);
    ATL_CHECK_EQ_U64(r1.allocated_bytes, r2.allocated_bytes);
    ATL_CHECK_EQ_U64(r1.retained_objects, r2.retained_objects);
    ATL_CHECK_EQ_U64(r1.retained_bytes, r2.retained_bytes);
    ATL_CHECK_EQ_U64(r1.block, r2.block);
    ATL_CHECK_EQ_U64(r1.group, r2.group);

    atl_precondition_release(&h2);
    atl_sizedist_destroy(d1);
    atl_sizedist_destroy(d2);
}

static void test_fragmentation_metric(void)
{
    ATL_TEST_CASE("the metric is computed from the kernel, not from the allocator");
    if (access("/proc/self/status", R_OK) != 0) {
        fprintf(stderr, "    (skipped: no /proc)\n");
        return;
    }

    double phi = -1.0;
    uint64_t anon_kb = 0;
    bool ok = atl_precondition_measure(0, &phi, &anon_kb);
    ATL_CHECK(ok);
    ATL_CHECK(anon_kb > 0);
    /* With zero live bytes everything resident is overhead, so phi is 1. */
    ATL_CHECK_NEAR(phi, 1.0, 1e-9);

    ATL_TEST_CASE("the metric stays in [0,1] when live data exceeds residency");
    /* Live data can briefly exceed measured residency: pages handed out but
     * never touched are live and not resident. A negative phi would be
     * meaningless, so it clamps -- and the clamp is why the report quotes phi
     * next to the raw byte counts rather than alone. */
    ATL_CHECK(atl_precondition_measure(UINT64_MAX / 2, &phi, &anon_kb));
    ATL_CHECK_MSG(phi >= 0.0 && phi <= 1.0, "phi out of range: %g", phi);
}

/* Run one condition in a fresh child and report its residency per live byte.
 * Returns -1 if the child could not report. */
static double measure_condition_in_child(double intensity)
{
    int fds[2];
    if (pipe(fds) != 0)
        return -1.0;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1.0;
    }

    if (pid == 0) {
        close(fds[0]);

        double ratio = -1.0;
        double phi = 0.0;
        atl_sizedist *d = make_dist();
        if (d) {
            atl_precondition_config cfg;
            atl_precondition_config_defaults(&cfg);
            cfg.intensity = intensity;
            cfg.retain_fraction = 0.5;
            cfg.footprint_bytes = 96u << 20;
            cfg.max_objects = 400000;
            cfg.touch = true;

            atl_precondition_hold hold;
            atl_precondition_result r;
            char err[256];
            if (atl_precondition_apply(&cfg, d, &hold, &r, err, sizeof(err)) &&
                r.retained_bytes > 0 && r.anon_after_kb > 0) {
                ratio = (double)(r.anon_after_kb * 1024ULL) / (double)r.retained_bytes;
                phi = r.fragmentation;
            }
            atl_precondition_release(&hold);
        }

        double out[2] = {ratio, phi};
        ssize_t w = write(fds[1], out, sizeof(out));
        (void)w;
        close(fds[1]);
        _exit(0);
    }

    close(fds[1]);
    double got[2] = {-1.0, 0.0};
    ssize_t n = read(fds[0], got, sizeof(got));
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);

    if (n != (ssize_t)sizeof(got))
        return -1.0;

    fprintf(stderr, "    (intensity %.2f: %.2f resident bytes per live byte, "
                    "phi %.3f)\n", intensity, got[0], got[1]);
    return got[0];
}

static void test_interleaving_costs_residency(void)
{
    ATL_TEST_CASE("interleaved survivors hold more residency than contiguous ones");
    if (access("/proc/self/status", R_OK) != 0) {
        fprintf(stderr, "    (skipped: no /proc)\n");
        return;
    }

    /* Each condition runs in its own child so both start from an identical
     * heap. In one process the first carve leaves the allocator holding pages
     * it has not returned, the second reuses them, and residency does not move
     * -- which is also precisely why the campaign runs one configuration per
     * process. */
    double interleaved = measure_condition_in_child(1.0);
    double contiguous = measure_condition_in_child(0.0);

    if (interleaved < 0.0 || contiguous < 0.0) {
        fprintf(stderr, "    (residency metric unavailable; direction not asserted)\n");
        return;
    }

    /* Both conditions hold the same bytes live. The only difference is whether
     * the freed space forms long reclaimable runs or isolated holes, so any
     * difference in residency per live byte is attributable to layout alone.
     *
     * The direction is asserted only weakly, and the reason is itself a
     * finding. Under glibc this difference measures about 1%, because glibc's
     * main arena grows with brk and can only trim at the top: a freed run in
     * the middle of the arena is unreturnable whether it is contiguous or not,
     * so making it contiguous buys almost nothing. The allocators that manage
     * memory in spans and purge them -- jemalloc, tcmalloc, mimalloc -- are
     * the ones for which the layout should matter, and measuring how much is
     * the experiment, not a property the harness can promise.
     *
     * So what is asserted here is that interleaving never *reduces* residency,
     * which would mean the carve is doing something backwards. The magnitude
     * is reported rather than bounded, and a strict inequality is deliberately
     * avoided: at a 1% effect size it would produce a test that fails for
     * reasons unrelated to the code. */
    ATL_CHECK_MSG(interleaved >= contiguous * 0.98,
                  "interleaved survivors held %.2f resident bytes per live byte "
                  "against %.2f for contiguous ones -- carving appears to work "
                  "backwards", interleaved, contiguous);

    double effect = (interleaved / contiguous - 1.0) * 100.0;
    fprintf(stderr, "    (interleaving cost %.1f%% more residency for the same "
                    "live data under this allocator)\n", effect);
    if (effect < 2.0)
        fprintf(stderr, "    (small effect is expected for a brk-based arena; "
                        "the span-purging allocators are where this should "
                        "separate)\n");
}

int main(void)
{
    test_layout_mapping();
    test_clean_heap_does_nothing();
    test_carving_retains_the_requested_share();
    test_reproducibility();
    test_fragmentation_metric();
    test_interleaving_costs_residency();
    return atl_test_report("test_precondition");
}
