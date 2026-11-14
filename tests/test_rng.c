/* Tests for the deterministic RNG.
 *
 * Two properties actually matter for the experiment: a run must be reproducible
 * from its seed, and the bounded draw must be unbiased. The second one is not
 * pedantry -- size-class boundaries are powers of two, so modulo bias would
 * systematically favour some classes and quietly change the workload I claim to
 * be running. The statistical checks are coarse on purpose; this is a guard
 * against a broken port, not a replacement for TestU01.
 */
#include "atl_test.h"
#include "atl/rng.h"

static void test_reproducible(void)
{
    ATL_TEST_CASE("same seed and stream give the same sequence");
    atl_rng a, b;
    atl_rng_seed(&a, 12345, 7);
    atl_rng_seed(&b, 12345, 7);
    for (int i = 0; i < 1000; i++)
        ATL_CHECK_EQ_U64(atl_rng_next(&a), atl_rng_next(&b));
}

static void test_streams_independent(void)
{
    ATL_TEST_CASE("different streams diverge immediately");
    atl_rng a, b;
    atl_rng_seed(&a, 12345, 0);
    atl_rng_seed(&b, 12345, 1);

    int equal = 0;
    for (int i = 0; i < 1000; i++)
        if (atl_rng_next(&a) == atl_rng_next(&b))
            equal++;
    /* Two independent 64-bit streams colliding even once in 1000 draws has
     * probability about 5e-17. Anything above zero means they are correlated. */
    ATL_CHECK_EQ_U64(equal, 0);
}

static void test_below_in_range(void)
{
    ATL_TEST_CASE("bounded draws stay in range");
    atl_rng r;
    atl_rng_seed(&r, 99, 0);
    for (int i = 0; i < 100000; i++) {
        uint64_t bound = 1u + (uint64_t)(i % 977);
        uint64_t v = atl_rng_below(&r, bound);
        ATL_CHECK_MSG(v < bound, "draw %llu not below bound %llu",
                      (unsigned long long)v, (unsigned long long)bound);
    }
    ATL_CHECK_EQ_U64(atl_rng_below(&r, 0), 0);
    ATL_CHECK_EQ_U64(atl_rng_below(&r, 1), 0);
}

static void test_below_unbiased(void)
{
    ATL_TEST_CASE("bounded draws are uniform over a non-power-of-two bound");
    atl_rng r;
    atl_rng_seed(&r, 4242, 3);

    /* A bound that does not divide 2^64 is where modulo bias shows up. */
    enum { BOUND = 7, N = 700000 };
    uint64_t counts[BOUND] = {0};
    for (int i = 0; i < N; i++)
        counts[atl_rng_below(&r, BOUND)]++;

    double expected = (double)N / (double)BOUND;
    double chi2 = 0.0;
    for (int i = 0; i < BOUND; i++) {
        double d = (double)counts[i] - expected;
        chi2 += d * d / expected;
    }
    /* 6 degrees of freedom; the 0.999 critical value is 22.46. A naive modulo
     * implementation lands in the hundreds here. */
    ATL_CHECK_MSG(chi2 < 22.46, "chi-square %.3f exceeds critical value", chi2);
}

static void test_double_range(void)
{
    ATL_TEST_CASE("doubles lie in [0,1) with the right mean");
    atl_rng r;
    atl_rng_seed(&r, 7, 7);
    double sum = 0.0;
    enum { N = 200000 };
    for (int i = 0; i < N; i++) {
        double d = atl_rng_double(&r);
        ATL_CHECK(d >= 0.0 && d < 1.0);
        sum += d;
    }
    ATL_CHECK_NEAR(sum / (double)N, 0.5, 0.01);
}

static void test_normal_moments(void)
{
    ATL_TEST_CASE("standard normal has mean 0 and variance 1");
    atl_rng r;
    atl_rng_seed(&r, 31337, 1);
    enum { N = 400000 };
    double sum = 0.0, sumsq = 0.0;
    for (int i = 0; i < N; i++) {
        double z = atl_rng_normal(&r);
        sum += z;
        sumsq += z * z;
    }
    double mean = sum / (double)N;
    double var = sumsq / (double)N - mean * mean;
    ATL_CHECK_NEAR(mean, 0.0, 0.02);
    ATL_CHECK_NEAR(var, 1.0, 0.03);
}

static void test_exponential_mean(void)
{
    ATL_TEST_CASE("exponential draws have the requested mean");
    atl_rng r;
    atl_rng_seed(&r, 555, 2);
    enum { N = 400000 };
    double sum = 0.0;
    for (int i = 0; i < N; i++) {
        double x = atl_rng_exponential(&r, 250.0);
        ATL_CHECK(x >= 0.0);
        sum += x;
    }
    ATL_CHECK_NEAR(sum / (double)N, 250.0, 3.0);
}

static void test_shuffle_is_a_permutation(void)
{
    ATL_TEST_CASE("shuffle permutes without losing or duplicating elements");
    enum { N = 4096 };
    uint32_t *a = malloc(sizeof(uint32_t) * N);
    char *seen = calloc(N, 1);
    ATL_CHECK(a != NULL && seen != NULL);
    if (!a || !seen)
        return;

    for (uint32_t i = 0; i < N; i++)
        a[i] = i;

    atl_rng r;
    atl_rng_seed(&r, 2024, 9);
    atl_rng_shuffle_u32(&r, a, N);

    int moved = 0;
    for (int i = 0; i < N; i++) {
        ATL_CHECK(a[i] < N);
        ATL_CHECK(seen[a[i]] == 0);
        seen[a[i]] = 1;
        if (a[i] != (uint32_t)i)
            moved++;
    }
    /* A correct shuffle leaves on average one element in place. */
    ATL_CHECK_MSG(moved > N - 20, "only %d of %d elements moved", moved, N);

    free(a);
    free(seen);
}

int main(void)
{
    test_reproducible();
    test_streams_independent();
    test_below_in_range();
    test_below_unbiased();
    test_double_range();
    test_normal_moments();
    test_exponential_mean();
    test_shuffle_is_a_permutation();
    return atl_test_report("test_rng");
}
