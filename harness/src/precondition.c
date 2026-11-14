#define _GNU_SOURCE
#include "atl/precondition.h"

#include "atl/clock.h"
#include "atl/procstat.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ATL_PRECOND_PAGE_STRIDE 4096


void atl_precondition_config_defaults(atl_precondition_config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->intensity = 0.0;
    cfg->retain_fraction = 0.5;
    cfg->footprint_bytes = 256u << 20;
    cfg->max_objects = 4u << 20;
    cfg->seed = 20261114;
    cfg->touch = true;
}

void atl_precondition_layout_for(double intensity,
                                 double retain_fraction,
                                 uint64_t total_objects,
                                 uint32_t *block_out,
                                 uint32_t *group_out)
{
    /* The carve keeps `block` objects out of every `group`, so the retained
     * share is block/group and is held fixed while `block` moves.
     *
     *   intensity 1 -> block = 1: survivors interleaved one-for-one with the
     *                  holes, the state an allocator can least easily undo;
     *   intensity 0 -> block = the entire retained run: survivors contiguous,
     *                  the freed remainder one long reclaimable run.
     *
     * The interpolation is geometric rather than linear, because what matters
     * to an allocator is the order of magnitude of a freed run relative to its
     * page and span sizes, not its absolute length. */
    if (block_out)
        *block_out = 0;
    if (group_out)
        *group_out = 0;

    if (!(retain_fraction > 0.0) || !(retain_fraction < 1.0))
        return;
    if (total_objects == 0)
        return;

    const double retained_total = (double)total_objects * retain_fraction;
    if (retained_total < 1.0)
        return;

    double clamped = intensity;
    if (clamped < 0.0) clamped = 0.0;
    if (clamped > 1.0) clamped = 1.0;

    /* block runs from retained_total (fully clustered) down to 1 (fully
     * interleaved) as intensity goes 0 -> 1. */
    double block = pow(retained_total, 1.0 - clamped);
    uint64_t b = (uint64_t)(block + 0.5);
    if (b < 1)
        b = 1;
    if ((double)b > retained_total)
        b = (uint64_t)retained_total;

    /* group = block / retain_fraction, rounded so the achieved share stays as
     * close to the requested one as integer arithmetic allows. */
    uint64_t g = (uint64_t)((double)b / retain_fraction + 0.5);
    if (g <= b)
        g = b + 1;

    if (block_out)
        *block_out = (uint32_t)b;
    if (group_out)
        *group_out = (uint32_t)g;
}

bool atl_precondition_measure(uint64_t live_bytes, double *phi_out,
                              uint64_t *anon_kb_out)
{
    uint64_t anon_kb = 0;
    bool have = false;

    /* smaps_rollup separates anonymous memory, which is what the allocator is
     * responsible for, from file mappings and the binary itself. VmRSS would
     * include both and overstate the denominator, making every heap look more
     * fragmented than it is. */
    atl_smaps_rollup roll;
    if (atl_smaps_rollup_read(&roll) && roll.valid && roll.anonymous_kb > 0) {
        anon_kb = roll.anonymous_kb;
        have = true;
    } else {
        atl_memstat mem;
        if (atl_memstat_read(&mem) && mem.valid) {
            /* Fall back to RssAnon where the kernel offers it; only then to
             * VmRSS, which is a worse denominator and is recorded as such. */
            anon_kb = mem.rss_anon_kb ? mem.rss_anon_kb : mem.vm_rss_kb;
            have = anon_kb > 0;
        }
    }

    if (anon_kb_out)
        *anon_kb_out = anon_kb;
    if (!have) {
        if (phi_out)
            *phi_out = 0.0;
        return false;
    }

    uint64_t resident_bytes = anon_kb * 1024ULL;
    double phi = 0.0;
    if (resident_bytes > 0) {
        phi = 1.0 - (double)live_bytes / (double)resident_bytes;
        /* Live data can momentarily exceed measured residency -- pages the
         * allocator has handed out but the process has not touched are live
         * yet not resident. A negative phi is not meaningful, so it is
         * clamped, and the clamp is why the report quotes phi alongside the
         * raw byte counts rather than on its own. */
        if (phi < 0.0)
            phi = 0.0;
        if (phi > 1.0)
            phi = 1.0;
    }
    if (phi_out)
        *phi_out = phi;
    return true;
}

static void touch_block(void *p, uint64_t size)
{
    volatile char *c = (volatile char *)p;
    for (uint64_t off = 0; off < size; off += ATL_PRECOND_PAGE_STRIDE)
        c[off] = (char)(off + 1);
    if (size > 0)
        c[size - 1] = 1;
}

bool atl_precondition_apply(const atl_precondition_config *cfg,
                            atl_sizedist *dist,
                            atl_precondition_hold *hold,
                            atl_precondition_result *result,
                            char *errbuf,
                            size_t errlen)
{
    memset(hold, 0, sizeof(*hold));
    memset(result, 0, sizeof(*result));

    if (!(cfg->intensity >= 0.0 && cfg->intensity <= 1.0)) {
        snprintf(errbuf, errlen, "preconditioning intensity must be in [0,1], got %g",
                 cfg->intensity);
        return false;
    }
    if (cfg->max_objects < 16) {
        snprintf(errbuf, errlen, "preconditioning needs at least 16 objects, got %u",
                 cfg->max_objects);
        return false;
    }

    atl_ns t0 = atl_now_ns();

    atl_memstat before;
    if (atl_memstat_read(&before) && before.valid)
        result->rss_before_kb = before.vm_rss_kb;

    if (!(cfg->retain_fraction > 0.0) || !(cfg->retain_fraction < 1.0)) {
        /* A clean heap is a legitimate, and in fact the most important,
         * experimental condition: it reproduces the regime the published
         * literature measures in, which is the baseline every other cell is
         * compared against. Nothing is allocated, so nothing is retained. */
        result->valid = true;
        result->metric_available =
            atl_precondition_measure(0, &result->fragmentation, &result->anon_after_kb);
        result->rss_after_kb = result->rss_before_kb;
        result->rss_peak_kb = result->rss_before_kb;
        result->elapsed_ns = atl_now_ns() - t0;
        /* With no live data of its own, phi describes whatever the process
         * already had resident, which is not a statement about the heap under
         * test. Reported as zero to avoid implying otherwise. */
        result->fragmentation = 0.0;
        return true;
    }

    /* --- step 1: grow ----------------------------------------------------- */

    void **ptrs = calloc(cfg->max_objects, sizeof(void *));
    uint64_t *sizes = calloc(cfg->max_objects, sizeof(uint64_t));
    if (!ptrs || !sizes) {
        free(ptrs);
        free(sizes);
        snprintf(errbuf, errlen, "out of memory setting up preconditioning tables");
        return false;
    }

    atl_rng rng;
    atl_rng_seed(&rng, cfg->seed, 0xBEEF);

    uint32_t count = 0;
    uint64_t total_bytes = 0;
    while (count < cfg->max_objects && total_bytes < cfg->footprint_bytes) {
        uint64_t size = atl_sizedist_sample(dist, &rng);
        void *p = malloc(size);
        if (!p)
            break;   /* the limit bound during preconditioning: still a result */

        if (cfg->touch)
            touch_block(p, size);

        ptrs[count] = p;
        sizes[count] = size;
        count++;
        total_bytes += size;
    }

    result->allocated_objects = count;
    result->allocated_bytes = total_bytes;

    atl_memstat peak;
    if (atl_memstat_read(&peak) && peak.valid)
        result->rss_peak_kb = peak.vm_rss_kb;

    /* --- step 2: carve ----------------------------------------------------- */

    /* Within each group of `group` objects, keep the first `block` and free
     * the rest. Walking in index order rather than at random is what makes the
     * hole structure a function of the configuration alone, and therefore
     * reproducible. */
    uint32_t block = 0, group = 0;
    atl_precondition_layout_for(cfg->intensity, cfg->retain_fraction,
                                count, &block, &group);
    if (block == 0 || group == 0) {
        /* Too few objects to carve a meaningful pattern. Everything is kept
         * and the result says the heap was not preconditioned, rather than
         * silently producing a state nobody asked for. */
        block = count;
        group = count ? count : 1;
    }
    result->block = block;
    result->group = group;

    uint32_t retained = 0;
    uint64_t retained_bytes = 0;
    uint64_t freed_bytes = 0;
    uint32_t freed = 0;

    for (uint32_t i = 0; i < count; i++) {
        if ((i % group) < block) {
            ptrs[retained] = ptrs[i];
            sizes[retained] = sizes[i];
            retained_bytes += sizes[i];
            retained++;
        } else {
            free(ptrs[i]);
            freed_bytes += sizes[i];
            freed++;
        }
    }

    result->retained_objects = retained;
    result->retained_bytes = retained_bytes;
    result->freed_objects = freed;
    result->freed_bytes = freed_bytes;

    /* --- step 3: verify ---------------------------------------------------- */

    atl_memstat after;
    if (atl_memstat_read(&after) && after.valid)
        result->rss_after_kb = after.vm_rss_kb;

    result->metric_available = atl_precondition_measure(
        retained_bytes, &result->fragmentation, &result->anon_after_kb);

    hold->ptrs = ptrs;
    hold->sizes = sizes;
    hold->count = retained;

    result->valid = true;
    result->elapsed_ns = atl_now_ns() - t0;
    return true;
}

void atl_precondition_release(atl_precondition_hold *hold)
{
    if (!hold->ptrs) {
        memset(hold, 0, sizeof(*hold));
        return;
    }
    for (uint32_t i = 0; i < hold->count; i++)
        free(hold->ptrs[i]);
    free(hold->ptrs);
    free(hold->sizes);
    memset(hold, 0, sizeof(*hold));
}

void atl_precondition_result_write_json(const atl_precondition_result *r, FILE *out)
{
    fprintf(out,
            "{\"valid\":%s,\"block\":%u,\"group\":%u,"
            "\"allocated_objects\":%llu,\"allocated_bytes\":%llu,"
            "\"retained_objects\":%llu,\"retained_bytes\":%llu,"
            "\"freed_objects\":%llu,\"freed_bytes\":%llu,"
            "\"rss_before_kb\":%llu,\"rss_peak_kb\":%llu,\"rss_after_kb\":%llu,"
            "\"anon_after_kb\":%llu,\"metric_available\":%s,"
            "\"fragmentation\":%.6f,\"elapsed_ns\":%llu}",
            r->valid ? "true" : "false",
            r->block, r->group,
            (unsigned long long)r->allocated_objects,
            (unsigned long long)r->allocated_bytes,
            (unsigned long long)r->retained_objects,
            (unsigned long long)r->retained_bytes,
            (unsigned long long)r->freed_objects,
            (unsigned long long)r->freed_bytes,
            (unsigned long long)r->rss_before_kb,
            (unsigned long long)r->rss_peak_kb,
            (unsigned long long)r->rss_after_kb,
            (unsigned long long)r->anon_after_kb,
            r->metric_available ? "true" : "false",
            r->fragmentation,
            (unsigned long long)r->elapsed_ns);
}
