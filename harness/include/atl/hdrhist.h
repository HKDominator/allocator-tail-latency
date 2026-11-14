/* A high dynamic range histogram.
 *
 * The whole project rests on percentiles out to p99.99, so the recording
 * structure has to satisfy three constraints at once:
 *
 *   1. Recording must be constant time and allocation free. If recording a
 *      latency sample itself called malloc, the instrument would perturb the
 *      thing it measures, which is the one mistake this project cannot make.
 *   2. The value range must span nanoseconds to seconds -- five or six orders
 *      of magnitude -- at bounded *relative* error. A linear histogram with
 *      enough resolution at 50 ns would need billions of buckets to reach 1 s.
 *   3. Merging per-thread histograms must be lossless, because the tail lives
 *      in the rare samples and any lossy merge would attenuate exactly those.
 *
 * This is the HdrHistogram bucket layout (Tene et al.): the value range is cut
 * into power-of-two buckets, each subdivided linearly into a fixed number of
 * sub-buckets chosen so that every value is recorded to the requested number of
 * significant figures. That gives constant-time recording, bounded relative
 * error, and merging as a plain element-wise addition of count arrays.
 *
 * I implemented it rather than vendoring HdrHistogram_c for a reason stated in
 * the report: the quantile error bound is part of my measurement model, so I
 * wanted the bucket arithmetic to be mine and unit-tested against a brute-force
 * reference rather than taken on trust.
 */
#ifndef ATL_HDRHIST_H
#define ATL_HDRHIST_H

#include <stdint.h>
#include <stdio.h>

typedef struct atl_hist atl_hist;

struct atl_hist {
    uint64_t lowest;                       /* lowest discernible value        */
    uint64_t highest;                      /* highest trackable value         */
    int32_t  sigfigs;                      /* significant figures, 1..5       */

    int32_t  unit_magnitude;               /* log2(lowest)                    */
    int32_t  sub_bucket_half_count_magnitude;
    int32_t  sub_bucket_count;
    int32_t  sub_bucket_half_count;
    uint64_t sub_bucket_mask;
    int32_t  bucket_count;
    int32_t  counts_len;

    uint64_t total_count;
    uint64_t min_value;
    uint64_t max_value;
    uint64_t overflow_count;               /* samples above `highest`         */
    double   sum;                          /* for an exact mean, not a bucketed one */

    uint64_t *counts;
};

/* Create a histogram covering [lowest, highest] at `sigfigs` significant
 * figures. Returns NULL on bad parameters or allocation failure. */
atl_hist *atl_hist_create(uint64_t lowest, uint64_t highest, int32_t sigfigs);
void      atl_hist_destroy(atl_hist *h);
void      atl_hist_reset(atl_hist *h);

/* Record one value. Returns 0 if it landed in a bucket, -1 if it was above
 * `highest` (in which case it is counted in overflow_count and still reflected
 * in max_value, so an overflowing run is detectable rather than silent).
 *
 * This is the only function called from the timed path. It performs no
 * allocation, no locking and no syscalls. */
int atl_hist_record(atl_hist *h, uint64_t value);

/* Merge src into dst. Both must have identical parameters. Lossless: counts
 * are added bucket by bucket. Returns 0 on success, -1 on parameter mismatch. */
int atl_hist_add(atl_hist *dst, const atl_hist *src);

uint64_t atl_hist_count(const atl_hist *h);
uint64_t atl_hist_min(const atl_hist *h);
uint64_t atl_hist_max(const atl_hist *h);
double   atl_hist_mean(const atl_hist *h);

/* The value at a quantile in [0,1]. Returns the highest value equivalent to
 * the bucket the quantile falls in, which is the conservative choice: a
 * reported p99.9 is never smaller than the true p99.9. */
uint64_t atl_hist_value_at_quantile(const atl_hist *h, double quantile);

/* Bucket arithmetic, exposed because the error bound in the report is stated
 * in terms of these and the tests check them directly. */
uint64_t atl_hist_lowest_equivalent(const atl_hist *h, uint64_t value);
uint64_t atl_hist_highest_equivalent(const atl_hist *h, uint64_t value);
uint64_t atl_hist_equivalent_range(const atl_hist *h, uint64_t value);
int      atl_hist_values_equivalent(const atl_hist *h, uint64_t a, uint64_t b);

/* Index <-> value mapping, needed by the serialiser and by the Python side
 * which has to reconstruct values from a sparse index list. */
uint64_t atl_hist_value_at_index(const atl_hist *h, int32_t index);
uint64_t atl_hist_count_at_index(const atl_hist *h, int32_t index);

/* Write the histogram as a JSON object to `out`.
 *
 * Only non-zero buckets are emitted, as [index, count] pairs, together with the
 * construction parameters. That is both compact (a typical run touches a few
 * hundred of the ~2000 buckets) and lossless, so two run records can be merged
 * after the fact without re-running anything. */
void atl_hist_write_json(const atl_hist *h, FILE *out);

#endif /* ATL_HDRHIST_H */
