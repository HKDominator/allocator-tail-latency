#include "atl/hdrhist.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ helpers */

static int32_t count_leading_zeros_u64(uint64_t v)
{
    /* v is never zero at the call sites below: every value is OR-ed with
     * sub_bucket_mask first, and that mask is non-zero by construction. */
    return (int32_t)__builtin_clzll(v);
}

static int32_t bucket_index_of(const atl_hist *h, uint64_t value)
{
    /* Position of the most significant set bit of (value | sub_bucket_mask).
     * OR-ing with the mask is what makes all values below the first bucket
     * boundary land in bucket 0 without a branch. */
    const int32_t pow2ceiling = 64 - count_leading_zeros_u64(value | h->sub_bucket_mask);
    return pow2ceiling - h->unit_magnitude - (h->sub_bucket_half_count_magnitude + 1);
}

static int32_t sub_bucket_index_of(const atl_hist *h, uint64_t value, int32_t bucket_index)
{
    return (int32_t)(value >> (bucket_index + h->unit_magnitude));
}

static int32_t counts_index_of(const atl_hist *h, int32_t bucket_index, int32_t sub_bucket_index)
{
    /* Buckets overlap in their lower half, so only the upper half of each
     * bucket beyond the first contributes new slots. */
    const int32_t bucket_base = (bucket_index + 1) << h->sub_bucket_half_count_magnitude;
    const int32_t offset_in_bucket = sub_bucket_index - h->sub_bucket_half_count;
    return bucket_base + offset_in_bucket;
}

static uint64_t value_from_sub_bucket(const atl_hist *h, int32_t bucket_index, int32_t sub_bucket_index)
{
    return (uint64_t)sub_bucket_index << (bucket_index + h->unit_magnitude);
}

static int32_t counts_index_for_value(const atl_hist *h, uint64_t value)
{
    const int32_t bi = bucket_index_of(h, value);
    const int32_t sbi = sub_bucket_index_of(h, value, bi);
    return counts_index_of(h, bi, sbi);
}

/* ------------------------------------------------------------- construction */

atl_hist *atl_hist_create(uint64_t lowest, uint64_t highest, int32_t sigfigs)
{
    if (lowest < 1 || sigfigs < 1 || sigfigs > 5)
        return NULL;
    if (highest < 2 * lowest)
        return NULL;

    atl_hist *h = calloc(1, sizeof(*h));
    if (!h)
        return NULL;

    h->lowest = lowest;
    h->highest = highest;
    h->sigfigs = sigfigs;

    /* unit_magnitude: everything below `lowest` is indistinguishable, so the
     * whole layout is shifted up by log2(lowest). */
    h->unit_magnitude = (int32_t)floor(log2((double)lowest));

    /* To resolve `sigfigs` significant figures we need at least 2 * 10^sigfigs
     * distinct linear steps inside a power-of-two bucket; round that up to a
     * power of two so the index arithmetic stays a shift. */
    const double largest_single_unit = 2.0 * pow(10.0, (double)sigfigs);
    int32_t sub_bucket_count_magnitude = (int32_t)ceil(log2(largest_single_unit));
    if (sub_bucket_count_magnitude < 1)
        sub_bucket_count_magnitude = 1;

    h->sub_bucket_half_count_magnitude = sub_bucket_count_magnitude - 1;
    h->sub_bucket_count = (int32_t)1 << (h->sub_bucket_half_count_magnitude + 1);
    h->sub_bucket_half_count = h->sub_bucket_count / 2;
    h->sub_bucket_mask = ((uint64_t)h->sub_bucket_count - 1u) << h->unit_magnitude;

    /* Add power-of-two buckets until `highest` is covered. */
    int32_t bucket_count = 1;
    uint64_t smallest_untrackable = (uint64_t)h->sub_bucket_count << h->unit_magnitude;
    while (smallest_untrackable <= highest) {
        if (smallest_untrackable > UINT64_MAX / 2)
            break;
        smallest_untrackable <<= 1;
        bucket_count++;
    }
    h->bucket_count = bucket_count;
    h->counts_len = (bucket_count + 1) * h->sub_bucket_half_count;

    h->counts = calloc((size_t)h->counts_len, sizeof(uint64_t));
    if (!h->counts) {
        free(h);
        return NULL;
    }

    h->min_value = UINT64_MAX;
    h->max_value = 0;
    return h;
}

void atl_hist_destroy(atl_hist *h)
{
    if (!h)
        return;
    free(h->counts);
    free(h);
}

void atl_hist_reset(atl_hist *h)
{
    memset(h->counts, 0, (size_t)h->counts_len * sizeof(uint64_t));
    h->total_count = 0;
    h->overflow_count = 0;
    h->min_value = UINT64_MAX;
    h->max_value = 0;
    h->sum = 0.0;
}

/* ---------------------------------------------------------------- recording */

int atl_hist_record(atl_hist *h, uint64_t value)
{
    if (value > h->max_value)
        h->max_value = value;
    if (value < h->min_value)
        h->min_value = value;
    h->sum += (double)value;

    if (value > h->highest) {
        /* Kept visible rather than clamped: a run whose overflow count is
         * non-zero has an unreliable tail and the analysis refuses it. */
        h->overflow_count++;
        h->total_count++;
        return -1;
    }

    const int32_t idx = counts_index_for_value(h, value);
    if (idx < 0 || idx >= h->counts_len) {
        h->overflow_count++;
        h->total_count++;
        return -1;
    }

    h->counts[idx]++;
    h->total_count++;
    return 0;
}

int atl_hist_add(atl_hist *dst, const atl_hist *src)
{
    if (dst->lowest != src->lowest || dst->highest != src->highest ||
        dst->sigfigs != src->sigfigs || dst->counts_len != src->counts_len)
        return -1;

    for (int32_t i = 0; i < src->counts_len; i++)
        dst->counts[i] += src->counts[i];

    dst->total_count += src->total_count;
    dst->overflow_count += src->overflow_count;
    dst->sum += src->sum;
    if (src->max_value > dst->max_value)
        dst->max_value = src->max_value;
    if (src->total_count > 0 && src->min_value < dst->min_value)
        dst->min_value = src->min_value;
    return 0;
}

/* ------------------------------------------------------------ bucket algebra */

uint64_t atl_hist_equivalent_range(const atl_hist *h, uint64_t value)
{
    const int32_t bi = bucket_index_of(h, value);
    const int32_t sbi = sub_bucket_index_of(h, value, bi);
    const int32_t adjusted = (sbi >= h->sub_bucket_count) ? bi + 1 : bi;
    return (uint64_t)1 << (h->unit_magnitude + adjusted);
}

uint64_t atl_hist_lowest_equivalent(const atl_hist *h, uint64_t value)
{
    const int32_t bi = bucket_index_of(h, value);
    const int32_t sbi = sub_bucket_index_of(h, value, bi);
    return value_from_sub_bucket(h, bi, sbi);
}

uint64_t atl_hist_highest_equivalent(const atl_hist *h, uint64_t value)
{
    return atl_hist_lowest_equivalent(h, value) + atl_hist_equivalent_range(h, value) - 1;
}

int atl_hist_values_equivalent(const atl_hist *h, uint64_t a, uint64_t b)
{
    return atl_hist_lowest_equivalent(h, a) == atl_hist_lowest_equivalent(h, b);
}

uint64_t atl_hist_value_at_index(const atl_hist *h, int32_t index)
{
    int32_t bucket_index = (index >> h->sub_bucket_half_count_magnitude) - 1;
    int32_t sub_bucket_index = (index & (h->sub_bucket_half_count - 1)) + h->sub_bucket_half_count;
    if (bucket_index < 0) {
        sub_bucket_index -= h->sub_bucket_half_count;
        bucket_index = 0;
    }
    return value_from_sub_bucket(h, bucket_index, sub_bucket_index);
}

uint64_t atl_hist_count_at_index(const atl_hist *h, int32_t index)
{
    if (index < 0 || index >= h->counts_len)
        return 0;
    return h->counts[index];
}

/* ---------------------------------------------------------------- summaries */

uint64_t atl_hist_count(const atl_hist *h) { return h->total_count; }
uint64_t atl_hist_max(const atl_hist *h)   { return h->max_value; }

uint64_t atl_hist_min(const atl_hist *h)
{
    return h->total_count == 0 ? 0 : h->min_value;
}

double atl_hist_mean(const atl_hist *h)
{
    /* The exact running sum, not the bucket-weighted one. The mean is a
     * secondary statistic here but it is also the quantity H1 compares the
     * tail against, so it should not carry bucket error of its own. */
    return h->total_count == 0 ? 0.0 : h->sum / (double)h->total_count;
}

uint64_t atl_hist_value_at_quantile(const atl_hist *h, double quantile)
{
    if (h->total_count == 0)
        return 0;
    if (quantile < 0.0)
        quantile = 0.0;
    if (quantile > 1.0)
        quantile = 1.0;

    /* Rank of the requested quantile, 1-based. ceil() is what makes p100 the
     * maximum rather than one bucket short of it. */
    double want = ceil(quantile * (double)h->total_count);
    if (want < 1.0)
        want = 1.0;
    const uint64_t target = (uint64_t)want;

    uint64_t cumulative = 0;
    for (int32_t i = 0; i < h->counts_len; i++) {
        cumulative += h->counts[i];
        if (cumulative >= target)
            return atl_hist_highest_equivalent(h, atl_hist_value_at_index(h, i));
    }

    /* Only reachable when the requested rank lies inside the overflow count,
     * i.e. the quantile is in the part of the distribution we failed to
     * bucket. Reporting the observed maximum is the honest answer. */
    return h->max_value;
}

/* ------------------------------------------------------------- serialisation */

void atl_hist_write_json(const atl_hist *h, FILE *out)
{
    fprintf(out,
            "{\"lowest\":%llu,\"highest\":%llu,\"sigfigs\":%d,"
            "\"unit_magnitude\":%d,\"sub_bucket_half_count_magnitude\":%d,"
            "\"sub_bucket_half_count\":%d,\"counts_len\":%d,"
            "\"total\":%llu,\"overflow\":%llu,\"min\":%llu,\"max\":%llu,"
            "\"sum\":%.17g,\"buckets\":[",
            (unsigned long long)h->lowest,
            (unsigned long long)h->highest,
            h->sigfigs,
            h->unit_magnitude,
            h->sub_bucket_half_count_magnitude,
            h->sub_bucket_half_count,
            h->counts_len,
            (unsigned long long)h->total_count,
            (unsigned long long)h->overflow_count,
            (unsigned long long)atl_hist_min(h),
            (unsigned long long)h->max_value,
            h->sum);

    int first = 1;
    for (int32_t i = 0; i < h->counts_len; i++) {
        if (h->counts[i] == 0)
            continue;
        fprintf(out, "%s[%d,%llu]", first ? "" : ",", i,
                (unsigned long long)h->counts[i]);
        first = 0;
    }
    fprintf(out, "]}");
}
