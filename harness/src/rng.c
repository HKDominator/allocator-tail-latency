#include "atl/rng.h"

#include <math.h>

/* splitmix64: used only to expand the user-visible seed into the 256-bit state.
 * Seeding xoshiro from a counter directly gives correlated streams; splitmix
 * is the author-recommended fix. */
static uint64_t splitmix64(uint64_t *x)
{
    uint64_t z = (*x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static inline uint64_t rotl(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

void atl_rng_seed(atl_rng *r, uint64_t seed, uint64_t stream)
{
    /* Mixing the stream into the seed before expansion keeps per-thread
     * sequences independent while remaining a pure function of (seed, stream),
     * so a run is reproducible from its record. */
    uint64_t x = seed ^ (stream * 0xD1B54A32D192ED03ULL);
    for (int i = 0; i < 4; i++)
        r->s[i] = splitmix64(&x);
    /* An all-zero state is absorbing; splitmix cannot produce it from four
     * draws in practice, but the check costs nothing. */
    if ((r->s[0] | r->s[1] | r->s[2] | r->s[3]) == 0)
        r->s[0] = 0x9E3779B97F4A7C15ULL;
}

uint64_t atl_rng_next(atl_rng *r)
{
    const uint64_t result = rotl(r->s[0] + r->s[3], 23) + r->s[0];
    const uint64_t t = r->s[1] << 17;

    r->s[2] ^= r->s[0];
    r->s[3] ^= r->s[1];
    r->s[1] ^= r->s[2];
    r->s[0] ^= r->s[3];
    r->s[2] ^= t;
    r->s[3] = rotl(r->s[3], 45);

    return result;
}

uint64_t atl_rng_below(atl_rng *r, uint64_t bound)
{
    if (bound == 0)
        return 0;

    /* Lemire's debiased bounded generation, 64-bit variant via __uint128_t.
     * Rejection is rare (expected < 1 draw extra) and keeps the distribution
     * exactly uniform, which matters because size-class boundaries are powers
     * of two and modulo bias would systematically favour some classes. */
    __uint128_t m = (__uint128_t)atl_rng_next(r) * (__uint128_t)bound;
    uint64_t low = (uint64_t)m;
    if (low < bound) {
        uint64_t threshold = (uint64_t)(-bound) % bound;
        while (low < threshold) {
            m = (__uint128_t)atl_rng_next(r) * (__uint128_t)bound;
            low = (uint64_t)m;
        }
    }
    return (uint64_t)(m >> 64);
}

double atl_rng_double(atl_rng *r)
{
    /* Top 53 bits scaled into [0,1): the standard construction, exact in
     * double precision. */
    return (double)(atl_rng_next(r) >> 11) * 0x1.0p-53;
}

double atl_rng_normal(atl_rng *r)
{
    /* Box-Muller. We discard the second variate rather than caching it: the
     * cache would make the generator stateful across call sites and break the
     * property that a thread's draw sequence depends only on how many values
     * it has consumed. Lifetimes and sizes are not drawn on the timed path,
     * so the extra log/sqrt is not a measurement concern. */
    double u1 = atl_rng_double(r);
    double u2 = atl_rng_double(r);
    if (u1 < 1e-300)
        u1 = 1e-300;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * 3.14159265358979323846 * u2);
}

double atl_rng_exponential(atl_rng *r, double mean)
{
    double u = atl_rng_double(r);
    if (u < 1e-300)
        u = 1e-300;
    return -mean * log(u);
}

void atl_rng_shuffle_u32(atl_rng *r, uint32_t *a, size_t n)
{
    for (size_t i = n; i > 1; i--) {
        size_t j = (size_t)atl_rng_below(r, (uint64_t)i);
        uint32_t tmp = a[i - 1];
        a[i - 1] = a[j];
        a[j] = tmp;
    }
}
