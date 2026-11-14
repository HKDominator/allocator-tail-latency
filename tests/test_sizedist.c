/* Tests for the size distribution.
 *
 * Two kinds of check. First, the parser: a malformed specification has to be
 * rejected at launch with a readable reason, because the alternative is a
 * campaign that runs for an hour under a workload nobody intended. Second, the
 * sampler: the empirical distribution of a large draw has to match the declared
 * one, since the whole point of declaring the distribution is that the report
 * can state what was run.
 */
#include "atl_test.h"
#include "atl/sizedist.h"

static int cmp_size(const void *a, const void *b)
{
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return (x > y) - (x < y);
}

static void test_parser_accepts_valid_specs(void)
{
    ATL_TEST_CASE("valid specifications parse");
    char err[256];
    const char *specs[] = {
        "1:fixed(64)",
        "1:uniform(16,128)",
        "1:lognormal(96,1.1)",
        "0.55:lognormal(96,1.1);0.30:uniform(64,1024);0.15:fixed(4096)",
        "  3 : fixed( 8 ) ;  1 : uniform( 16 , 32 )  ",
        "7:fixed(8);2:fixed(16);1:fixed(32)",
    };
    for (size_t i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        err[0] = '\0';
        atl_sizedist *d = atl_sizedist_parse(specs[i], 8, 1 << 20, err, sizeof(err));
        ATL_CHECK_MSG(d != NULL, "spec \"%s\" rejected: %s", specs[i], err);
        if (d) {
            ATL_CHECK(d->count >= 1);
            /* Weights are normalised on parse and the last cumulative is
             * pinned to 1.0 so no draw can fall through unselected. */
            double sum = 0.0;
            for (int k = 0; k < d->count; k++)
                sum += d->components[k].weight;
            ATL_CHECK_NEAR(sum, 1.0, 1e-9);
            ATL_CHECK_NEAR(d->components[d->count - 1].cumulative, 1.0, 1e-12);
            atl_sizedist_destroy(d);
        }
    }
}

static void test_parser_rejects_invalid_specs(void)
{
    ATL_TEST_CASE("malformed specifications are refused with a reason");
    const char *bad[] = {
        "",
        "fixed(64)",              /* missing weight                     */
        "1 fixed(64)",            /* missing colon                      */
        "1:wobble(64)",           /* unknown kind                       */
        "1:fixed(0)",             /* zero size                          */
        "1:fixed(64",             /* unclosed paren                     */
        "0:fixed(64)",            /* non-positive weight                */
        "-1:fixed(64)",
        "1:uniform(128,16)",      /* inverted bounds                    */
        "1:lognormal(96,0)",      /* zero sigma                         */
        "1:fixed(64);",           /* trailing separator, nothing after  */
        "1:fixed(64) junk",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char err[256] = {0};
        atl_sizedist *d = atl_sizedist_parse(bad[i], 8, 1 << 20, err, sizeof(err));
        ATL_CHECK_MSG(d == NULL, "spec \"%s\" should have been rejected", bad[i]);
        ATL_CHECK_MSG(err[0] != '\0', "spec \"%s\" rejected without a reason", bad[i]);
        atl_sizedist_destroy(d);
    }

    ATL_TEST_CASE("impossible size bounds are refused");
    char err[256];
    ATL_CHECK(atl_sizedist_parse("1:fixed(64)", 0, 1024, err, sizeof(err)) == NULL);
    ATL_CHECK(atl_sizedist_parse("1:fixed(64)", 1024, 64, err, sizeof(err)) == NULL);
}

static void test_fixed_is_exact(void)
{
    ATL_TEST_CASE("a fixed component always returns its size");
    char err[256];
    atl_sizedist *d = atl_sizedist_parse("1:fixed(256)", 8, 1 << 20, err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_rng r;
    atl_rng_seed(&r, 1, 0);
    for (int i = 0; i < 10000; i++)
        ATL_CHECK_EQ_U64(atl_sizedist_sample(d, &r), 256);
    ATL_CHECK_NEAR(atl_sizedist_expected_size(d), 256.0, 1e-9);
    ATL_CHECK_EQ_U64(d->clamped_low + d->clamped_high, 0);
    atl_sizedist_destroy(d);
}

static void test_mixture_weights_are_honoured(void)
{
    ATL_TEST_CASE("components are selected in proportion to their weights");
    char err[256];
    /* Three disjoint fixed sizes make the component of every draw identifiable
     * from the draw itself, so the selection frequencies can be checked
     * directly. */
    atl_sizedist *d = atl_sizedist_parse("7:fixed(8);2:fixed(16);1:fixed(32)",
                                         1, 1 << 20, err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_rng r;
    atl_rng_seed(&r, 424242, 0);
    enum { N = 300000 };
    int n8 = 0, n16 = 0, n32 = 0;
    for (int i = 0; i < N; i++) {
        size_t s = atl_sizedist_sample(d, &r);
        if (s == 8) n8++;
        else if (s == 16) n16++;
        else if (s == 32) n32++;
        else ATL_CHECK_MSG(0, "unexpected size %zu", s);
    }
    ATL_CHECK_NEAR((double)n8 / N, 0.7, 0.01);
    ATL_CHECK_NEAR((double)n16 / N, 0.2, 0.01);
    ATL_CHECK_NEAR((double)n32 / N, 0.1, 0.01);

    /* 0.7*8 + 0.2*16 + 0.1*32 = 12 */
    ATL_CHECK_NEAR(atl_sizedist_expected_size(d), 12.0, 1e-9);
    atl_sizedist_destroy(d);
}

static void test_uniform_shape(void)
{
    ATL_TEST_CASE("a uniform component covers its range evenly");
    char err[256];
    atl_sizedist *d = atl_sizedist_parse("1:uniform(1000,2000)", 1, 1 << 20,
                                         err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_rng r;
    atl_rng_seed(&r, 31, 0);
    enum { N = 200000, BINS = 10 };
    int bins[BINS] = {0};
    double sum = 0.0;
    for (int i = 0; i < N; i++) {
        size_t s = atl_sizedist_sample(d, &r);
        ATL_CHECK(s >= 1000 && s <= 2000);
        sum += (double)s;
        int b = (int)((s - 1000) * BINS / 1001);
        if (b >= 0 && b < BINS)
            bins[b]++;
    }
    ATL_CHECK_NEAR(sum / N, 1500.0, 5.0);
    for (int b = 0; b < BINS; b++)
        ATL_CHECK_NEAR((double)bins[b] / N, 0.1, 0.01);

    ATL_CHECK_NEAR(atl_sizedist_expected_size(d), 1500.0, 1e-9);
    atl_sizedist_destroy(d);
}

static void test_lognormal_median_and_mean(void)
{
    ATL_TEST_CASE("lognormal(median,sigma) has that median and the implied mean");
    char err[256];
    const double median = 96.0, sigma = 1.1;
    atl_sizedist *d = atl_sizedist_parse("1:lognormal(96,1.1)", 1, 1u << 30,
                                         err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;

    enum { N = 300000 };
    size_t *all = malloc(sizeof(size_t) * N);
    ATL_CHECK(all != NULL);
    if (!all) { atl_sizedist_destroy(d); return; }

    atl_rng r;
    atl_rng_seed(&r, 909, 0);
    double sum = 0.0;
    for (int i = 0; i < N; i++) {
        all[i] = atl_sizedist_sample(d, &r);
        sum += (double)all[i];
    }
    qsort(all, N, sizeof(size_t), cmp_size);

    /* The declared median is the scale parameter, so the empirical median
     * should sit on it within sampling error. This is the property that makes
     * the specification readable, so it is worth asserting rather than
     * assuming. */
    double empirical_median = (double)all[N / 2];
    ATL_CHECK_NEAR(empirical_median / median, 1.0, 0.02);

    /* E[X] = median * exp(sigma^2 / 2) */
    double expected_mean = median * exp(0.5 * sigma * sigma);
    ATL_CHECK_NEAR(sum / N / expected_mean, 1.0, 0.03);
    ATL_CHECK_NEAR(atl_sizedist_expected_size(d), expected_mean, 1e-6);

    free(all);
    atl_sizedist_destroy(d);
}

static void test_clamping_is_counted(void)
{
    ATL_TEST_CASE("clamped draws are counted so a distorted configuration is visible");
    char err[256];
    /* A distribution centred well above the ceiling: most draws must clamp,
     * and the counter must say so. */
    atl_sizedist *d = atl_sizedist_parse("1:fixed(100000)", 8, 1024, err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_rng r;
    atl_rng_seed(&r, 5, 0);
    for (int i = 0; i < 1000; i++)
        ATL_CHECK_EQ_U64(atl_sizedist_sample(d, &r), 1024);
    ATL_CHECK_EQ_U64(d->clamped_high, 1000);
    ATL_CHECK_EQ_U64(d->clamped_low, 0);
    ATL_CHECK_EQ_U64(d->drawn, 1000);
    atl_sizedist_destroy(d);

    d = atl_sizedist_parse("1:fixed(2)", 64, 1024, err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;
    atl_rng_seed(&r, 6, 0);
    for (int i = 0; i < 1000; i++)
        ATL_CHECK_EQ_U64(atl_sizedist_sample(d, &r), 64);
    ATL_CHECK_EQ_U64(d->clamped_low, 1000);
    atl_sizedist_destroy(d);
}

static void test_samples_always_in_bounds(void)
{
    ATL_TEST_CASE("no draw ever escapes [min_size, max_size]");
    char err[256];
    /* A wide log-normal is the component most likely to produce an extreme
     * draw, so it is the one worth stress-testing against the clamp. */
    atl_sizedist *d = atl_sizedist_parse(
        "0.5:lognormal(512,3.0);0.3:uniform(8,65536);0.2:fixed(16)",
        16, 65536, err, sizeof(err));
    ATL_CHECK(d != NULL);
    if (!d) return;

    atl_rng r;
    atl_rng_seed(&r, 77, 0);
    for (int i = 0; i < 500000; i++) {
        size_t s = atl_sizedist_sample(d, &r);
        ATL_CHECK_MSG(s >= 16 && s <= 65536, "draw %zu out of bounds", s);
    }
    atl_sizedist_destroy(d);
}

static void test_reproducible_draws(void)
{
    ATL_TEST_CASE("the same seed reproduces the same sequence of sizes");
    char err[256];
    const char *spec = "0.55:lognormal(96,1.1);0.30:uniform(64,1024);0.15:fixed(4096)";
    atl_sizedist *a = atl_sizedist_parse(spec, 8, 1 << 20, err, sizeof(err));
    atl_sizedist *b = atl_sizedist_parse(spec, 8, 1 << 20, err, sizeof(err));
    ATL_CHECK(a != NULL && b != NULL);
    if (!a || !b) return;

    atl_rng ra, rb;
    atl_rng_seed(&ra, 20261114, 3);
    atl_rng_seed(&rb, 20261114, 3);
    for (int i = 0; i < 20000; i++)
        ATL_CHECK_EQ_U64(atl_sizedist_sample(a, &ra), atl_sizedist_sample(b, &rb));

    ATL_CHECK(strcmp(atl_sizedist_spec(a), spec) == 0);
    atl_sizedist_destroy(a);
    atl_sizedist_destroy(b);
}

int main(void)
{
    test_parser_accepts_valid_specs();
    test_parser_rejects_invalid_specs();
    test_fixed_is_exact();
    test_mixture_weights_are_honoured();
    test_uniform_shape();
    test_lognormal_median_and_mean();
    test_clamping_is_counted();
    test_samples_always_in_bounds();
    test_reproducible_draws();
    return atl_test_report("test_sizedist");
}
