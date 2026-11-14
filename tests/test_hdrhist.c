/* Tests for the HDR histogram.
 *
 * The histogram is the instrument the entire result rests on, so these tests
 * check it against a brute-force reference rather than against itself: every
 * recorded value is also kept in a plain array, sorted, and the exact quantile
 * read off directly. The histogram's answer must fall in the same bucket as the
 * exact answer -- not merely close to it, but equivalent under the bucket
 * algebra. That is the strongest statement that can be made and it is exactly
 * the error bound claimed in the report.
 */
#include "atl_test.h"
#include "atl/hdrhist.h"
#include "atl/rng.h"

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* The exact quantile under the same rank convention the histogram uses:
 * rank = ceil(q * n), 1-based, into the sorted sample. */
static uint64_t exact_quantile(uint64_t *sorted, size_t n, double q)
{
    double want = ceil(q * (double)n);
    if (want < 1.0)
        want = 1.0;
    size_t rank = (size_t)want;
    if (rank > n)
        rank = n;
    return sorted[rank - 1];
}

static void test_construction(void)
{
    ATL_TEST_CASE("construction rejects impossible parameters");
    ATL_CHECK(atl_hist_create(0, 1000, 3) == NULL);
    ATL_CHECK(atl_hist_create(1, 1, 3) == NULL);
    ATL_CHECK(atl_hist_create(1, 1000, 0) == NULL);
    ATL_CHECK(atl_hist_create(1, 1000, 6) == NULL);

    atl_hist *h = atl_hist_create(1, 3600ULL * 1000 * 1000 * 1000, 3);
    ATL_CHECK(h != NULL);
    if (!h)
        return;
    ATL_CHECK(h->counts_len > 0);
    ATL_CHECK(h->sub_bucket_count >= 2048);
    ATL_CHECK_EQ_U64(atl_hist_count(h), 0);
    atl_hist_destroy(h);
}

static void test_single_values(void)
{
    ATL_TEST_CASE("single recorded values are reported back inside their bucket");
    atl_hist *h = atl_hist_create(1, 1000000, 3);
    if (!h) { ATL_CHECK(0); return; }

    const uint64_t values[] = {1, 2, 7, 99, 100, 101, 1000, 1023, 1024, 65535, 999999};
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        atl_hist_reset(h);
        ATL_CHECK_EQ_U64(atl_hist_record(h, values[i]), 0);
        ATL_CHECK_EQ_U64(atl_hist_count(h), 1);
        uint64_t got = atl_hist_value_at_quantile(h, 0.5);
        ATL_CHECK_MSG(atl_hist_values_equivalent(h, got, values[i]),
                      "recorded %llu, p50 came back %llu (not equivalent)",
                      (unsigned long long)values[i], (unsigned long long)got);
        ATL_CHECK_EQ_U64(atl_hist_max(h), values[i]);
        ATL_CHECK_EQ_U64(atl_hist_min(h), values[i]);
        ATL_CHECK_NEAR(atl_hist_mean(h), (double)values[i], 1e-9);
    }
    atl_hist_destroy(h);
}

static void test_relative_error_bound(void)
{
    ATL_TEST_CASE("every value is resolved to the requested significant figures");
    const int32_t sigfigs = 3;
    atl_hist *h = atl_hist_create(1, 1000000000ULL, sigfigs);
    if (!h) { ATL_CHECK(0); return; }

    /* The contract, stated precisely, has two regimes.
     *
     * Below sub_bucket_count the layout already stores every value in its own
     * unit-wide bucket -- the finest resolution the histogram can offer -- so
     * the guarantee there is absolute, not relative: width is exactly 1. The
     * relative error at v = 1 is 100%, and no bucketing scheme with a fixed
     * unit could do better.
     *
     * Above that point the guarantee becomes relative: the bucket containing v
     * is never wider than 2v / sub_bucket_count, which for 3 significant
     * figures and 2048 sub-buckets is under v / 1000.
     *
     * This is the error bound quoted in the report, so it is asserted in the
     * same two pieces rather than as a single relative claim that is false at
     * the bottom of the range. */
    const double bound = pow(10.0, -(double)sigfigs);
    const uint64_t unit_resolution_limit = (uint64_t)h->sub_bucket_count;
    for (uint64_t v = 1; v < 1000000000ULL; v = (uint64_t)((double)v * 1.37) + 1) {
        uint64_t range = atl_hist_equivalent_range(h, v);

        if (v < unit_resolution_limit) {
            ATL_CHECK_MSG(range == 1,
                          "value %llu is below the unit-resolution limit but has "
                          "bucket width %llu",
                          (unsigned long long)v, (unsigned long long)range);
        } else {
            double relative = (double)range / (double)v;
            ATL_CHECK_MSG(relative <= bound,
                          "value %llu has bucket width %llu (relative %.6f > %.6f)",
                          (unsigned long long)v, (unsigned long long)range,
                          relative, bound);
        }

        /* Either way, the width never exceeds the theoretical bucket size for
         * this layout. */
        double theoretical = 2.0 * (double)v / (double)h->sub_bucket_count;
        ATL_CHECK_MSG((double)range <= (theoretical < 1.0 ? 1.0 : theoretical),
                      "value %llu width %llu exceeds the layout bound %.3f",
                      (unsigned long long)v, (unsigned long long)range, theoretical);

        uint64_t lo = atl_hist_lowest_equivalent(h, v);
        uint64_t hi = atl_hist_highest_equivalent(h, v);
        ATL_CHECK_MSG(lo <= v && v <= hi,
                      "value %llu outside its own bucket [%llu, %llu]",
                      (unsigned long long)v, (unsigned long long)lo,
                      (unsigned long long)hi);
    }
    atl_hist_destroy(h);
}

static void test_quantiles_against_brute_force(void)
{
    ATL_TEST_CASE("quantiles match a sorted-array reference, including the tail");
    enum { N = 400000 };
    atl_hist *h = atl_hist_create(1, 60ULL * 1000 * 1000 * 1000, 3);
    uint64_t *all = malloc(sizeof(uint64_t) * N);
    if (!h || !all) { ATL_CHECK(0); free(all); atl_hist_destroy(h); return; }

    /* A distribution shaped like the thing being measured: a tight body around
     * 50-200 ns with a deliberate heavy tail out to tens of microseconds, so
     * the test exercises the sparse high buckets where p99.99 lives. */
    atl_rng r;
    atl_rng_seed(&r, 20261114, 0);
    for (int i = 0; i < N; i++) {
        uint64_t v;
        double u = atl_rng_double(&r);
        if (u < 0.99)
            v = 40 + atl_rng_below(&r, 200);
        else if (u < 0.9995)
            v = 1000 + atl_rng_below(&r, 50000);
        else
            v = 100000 + atl_rng_below(&r, 20000000);
        all[i] = v;
        atl_hist_record(h, v);
    }
    qsort(all, N, sizeof(uint64_t), cmp_u64);

    ATL_CHECK_EQ_U64(atl_hist_count(h), N);
    ATL_CHECK_EQ_U64(h->overflow_count, 0);
    ATL_CHECK_EQ_U64(atl_hist_min(h), all[0]);
    ATL_CHECK_EQ_U64(atl_hist_max(h), all[N - 1]);

    const double qs[] = {0.0, 0.1, 0.5, 0.9, 0.99, 0.999, 0.9999, 1.0};
    for (size_t i = 0; i < sizeof(qs) / sizeof(qs[0]); i++) {
        uint64_t want = exact_quantile(all, N, qs[i]);
        uint64_t got = atl_hist_value_at_quantile(h, qs[i]);
        ATL_CHECK_MSG(atl_hist_values_equivalent(h, want, got),
                      "q=%.5f exact %llu, histogram %llu -- different buckets",
                      qs[i], (unsigned long long)want, (unsigned long long)got);
        /* The reported value is the top of the bucket, so it is an upper bound
         * on the truth. That direction matters: a tail percentile must never be
         * under-reported. */
        ATL_CHECK_MSG(got >= want, "q=%.5f under-reported: %llu < %llu",
                      qs[i], (unsigned long long)got, (unsigned long long)want);
    }

    /* The exact mean is carried separately from the buckets, so it should be
     * exact rather than merely close. */
    double sum = 0.0;
    for (int i = 0; i < N; i++)
        sum += (double)all[i];
    ATL_CHECK_NEAR(atl_hist_mean(h), sum / (double)N, 1e-6);

    free(all);
    atl_hist_destroy(h);
}

static void test_merge_is_lossless(void)
{
    ATL_TEST_CASE("merging per-thread histograms loses nothing");
    enum { NTHREADS = 8, PER = 50000, N = NTHREADS * PER };
    atl_hist *merged = atl_hist_create(1, 60ULL * 1000 * 1000 * 1000, 3);
    atl_hist *direct = atl_hist_create(1, 60ULL * 1000 * 1000 * 1000, 3);
    atl_hist *parts[NTHREADS];
    uint64_t *all = malloc(sizeof(uint64_t) * N);
    if (!merged || !direct || !all) { ATL_CHECK(0); return; }

    atl_rng r;
    atl_rng_seed(&r, 777, 0);
    size_t k = 0;
    for (int t = 0; t < NTHREADS; t++) {
        parts[t] = atl_hist_create(1, 60ULL * 1000 * 1000 * 1000, 3);
        for (int i = 0; i < PER; i++) {
            uint64_t v = 50 + atl_rng_below(&r, 1000000);
            atl_hist_record(parts[t], v);
            atl_hist_record(direct, v);
            all[k++] = v;
        }
    }
    for (int t = 0; t < NTHREADS; t++)
        ATL_CHECK_EQ_U64(atl_hist_add(merged, parts[t]), 0);

    /* Bucket-for-bucket identity with recording everything into one histogram
     * is the strongest form of "lossless" available. */
    ATL_CHECK_EQ_U64(atl_hist_count(merged), atl_hist_count(direct));
    ATL_CHECK_EQ_U64(atl_hist_max(merged), atl_hist_max(direct));
    ATL_CHECK_EQ_U64(atl_hist_min(merged), atl_hist_min(direct));
    int differing = 0;
    for (int32_t i = 0; i < merged->counts_len; i++)
        if (atl_hist_count_at_index(merged, i) != atl_hist_count_at_index(direct, i))
            differing++;
    ATL_CHECK_EQ_U64(differing, 0);

    qsort(all, N, sizeof(uint64_t), cmp_u64);
    const double qs[] = {0.5, 0.99, 0.999, 0.9999};
    for (size_t i = 0; i < sizeof(qs) / sizeof(qs[0]); i++) {
        uint64_t want = exact_quantile(all, N, qs[i]);
        uint64_t got = atl_hist_value_at_quantile(merged, qs[i]);
        ATL_CHECK_MSG(atl_hist_values_equivalent(merged, want, got),
                      "merged q=%.4f exact %llu, histogram %llu",
                      qs[i], (unsigned long long)want, (unsigned long long)got);
    }

    ATL_TEST_CASE("merging histograms with different parameters is refused");
    atl_hist *other = atl_hist_create(1, 1000, 2);
    ATL_CHECK_EQ_U64(atl_hist_add(merged, other) == -1, 1);
    atl_hist_destroy(other);

    for (int t = 0; t < NTHREADS; t++)
        atl_hist_destroy(parts[t]);
    atl_hist_destroy(merged);
    atl_hist_destroy(direct);
    free(all);
}

static void test_overflow_is_visible(void)
{
    ATL_TEST_CASE("values above the trackable range are counted, not dropped silently");
    atl_hist *h = atl_hist_create(1, 10000, 3);
    if (!h) { ATL_CHECK(0); return; }

    for (int i = 0; i < 100; i++)
        atl_hist_record(h, 500);
    ATL_CHECK_EQ_U64(atl_hist_record(h, 10000000), -1);

    ATL_CHECK_EQ_U64(h->overflow_count, 1);
    ATL_CHECK_EQ_U64(atl_hist_count(h), 101);
    /* The maximum still reflects reality even though the sample had no bucket,
     * which is how a run with a truncated tail is detected downstream. */
    ATL_CHECK_EQ_U64(atl_hist_max(h), 10000000);
    atl_hist_destroy(h);
}

static void test_index_round_trip(void)
{
    ATL_TEST_CASE("index and value mappings are inverse, which the JSON format relies on");
    atl_hist *h = atl_hist_create(1, 1000000000ULL, 3);
    if (!h) { ATL_CHECK(0); return; }

    for (int32_t i = 0; i < h->counts_len; i += 7) {
        uint64_t v = atl_hist_value_at_index(h, i);
        if (v > h->highest)
            continue;
        atl_hist_reset(h);
        atl_hist_record(h, v);
        int found = -1;
        for (int32_t j = 0; j < h->counts_len; j++)
            if (atl_hist_count_at_index(h, j) == 1) { found = j; break; }
        ATL_CHECK_MSG(found == i,
                      "index %d maps to value %llu which records back at index %d",
                      i, (unsigned long long)v, found);
    }
    atl_hist_destroy(h);
}

static void test_empty_histogram(void)
{
    ATL_TEST_CASE("an empty histogram answers without dividing by zero");
    atl_hist *h = atl_hist_create(1, 1000, 3);
    if (!h) { ATL_CHECK(0); return; }
    ATL_CHECK_EQ_U64(atl_hist_count(h), 0);
    ATL_CHECK_EQ_U64(atl_hist_min(h), 0);
    ATL_CHECK_EQ_U64(atl_hist_max(h), 0);
    ATL_CHECK_NEAR(atl_hist_mean(h), 0.0, 1e-12);
    ATL_CHECK_EQ_U64(atl_hist_value_at_quantile(h, 0.999), 0);
    atl_hist_destroy(h);
}

int main(void)
{
    test_construction();
    test_single_values();
    test_relative_error_bound();
    test_quantiles_against_brute_force();
    test_merge_is_lossless();
    test_overflow_is_visible();
    test_index_round_trip();
    test_empty_histogram();
    return atl_test_report("test_hdrhist");
}
