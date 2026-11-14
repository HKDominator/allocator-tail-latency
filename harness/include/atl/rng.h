/* Deterministic per-thread pseudo-random number generation.
 *
 * Every stochastic choice the harness makes -- allocation size, object lifetime,
 * whether a free crosses threads -- comes from here. Reproducibility of a run is
 * part of the experimental design, so the generator is seeded explicitly per
 * thread from (run seed, thread index) and never from the clock.
 *
 * xoshiro256++ is used because it is fast enough to sit on the hot path without
 * distorting the measurement (a few ns), has a 2^256 period, and passes the
 * standard statistical batteries. The alternative, rand48 or glibc rand_r, is
 * both slower and visibly non-random in the low bits.
 */
#ifndef ATL_RNG_H
#define ATL_RNG_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint64_t s[4];
} atl_rng;

/* Seed a generator from a 64-bit run seed and a stream index (thread id).
 * Different stream indices give independent, non-overlapping sequences. */
void atl_rng_seed(atl_rng *r, uint64_t seed, uint64_t stream);

/* Uniform over the whole 64-bit range. */
uint64_t atl_rng_next(atl_rng *r);

/* Uniform over [0, bound) without modulo bias. bound == 0 returns 0. */
uint64_t atl_rng_below(atl_rng *r, uint64_t bound);

/* Uniform over [0, 1). 53 significant bits. */
double atl_rng_double(atl_rng *r);

/* Standard normal, Box-Muller. Used by the log-normal size distribution. */
double atl_rng_normal(atl_rng *r);

/* Exponential with the given mean. Used for object lifetimes. */
double atl_rng_exponential(atl_rng *r, double mean);

/* In-place Fisher-Yates shuffle of an array of 32-bit indices.
 * Used to randomise free order, which is what produces fragmentation. */
void atl_rng_shuffle_u32(atl_rng *r, uint32_t *a, size_t n);

#endif /* ATL_RNG_H */
