/* Heap preconditioning: producing a reproducible fragmented state.
 *
 * Allocators are almost always benchmarked on a fresh heap, which is the one
 * condition a long-running process never enjoys. The clean-heap critique in
 * the literature establishes that this flatters general-purpose allocators on
 * throughput and footprint; this project asks whether it also flatters them on
 * latency, which requires being able to put the heap into a *controlled*
 * fragmented state rather than hoping a workload drifts into one.
 *
 * The procedure, in three steps:
 *
 *   1. Grow. Allocate objects drawn from the same size distribution the
 *      measured workload will use, until the heap has reached a target
 *      footprint. Using the same distribution matters: fragmenting with 4 kB
 *      blocks and then measuring 64-byte allocations would produce holes in
 *      size classes the workload never touches, and the preconditioning would
 *      do nothing.
 *
 *   2. Carve. Free a fixed share of the objects -- retain_fraction decides how
 *      much survives -- and vary only *where* the survivors sit.
 *
 *      Separating those two things is the whole point, and an earlier version
 *      of this file got it wrong. If the retained share is allowed to move
 *      with the intensity, then a sparse carve retains few bytes and a dense
 *      one retains many, and the fragmentation metric below mostly reports
 *      that difference in volume rather than any difference in layout. Two
 *      conditions that differ in how much memory is live are not a
 *      fragmentation axis.
 *
 *      So the retained volume is held constant and the layout is what moves.
 *      Objects are walked in groups; within each group the first `block`
 *      survive and the remainder are freed. Intensity sets `block`:
 *
 *        intensity 1  ->  block = 1: survivors are interleaved one-for-one
 *                         with holes, the most scattered state reachable, and
 *                         the one an allocator can least easily coalesce away;
 *        intensity 0  ->  block = the whole retained run: survivors are
 *                         contiguous and the freed remainder is one long run
 *                         the allocator can return to the kernel outright.
 *
 *      Both ends hold the same bytes live. What differs is whether the freed
 *      space is reclaimable, which is exactly the property under study.
 *
 *   3. Verify. Measure the resulting state with an allocator-independent
 *      metric and report it, instead of assuming the carving worked. The
 *      metric is
 *
 *          phi = 1 - retained_bytes / resident_anonymous_bytes
 *
 *      the share of resident anonymous memory that is not holding live data.
 *      It is computed from smaps_rollup rather than from allocator statistics,
 *      because the four allocators report their internals in incompatible ways
 *      and a comparison needs one number that means the same thing for all of
 *      them.
 *
 *      phi is only comparable between conditions that hold the same volume
 *      live, which is precisely what step 2 now guarantees.
 *
 * The retained objects must stay allocated for the whole measured run -- they
 * ARE the fragmentation. Releasing them would let the allocator coalesce and
 * the state would evaporate before anything was measured. The caller therefore
 * receives them and holds them until the run is over.
 */
#ifndef ATL_PRECONDITION_H
#define ATL_PRECONDITION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "atl/rng.h"
#include "atl/sizedist.h"

typedef struct {
    /* How scattered the surviving objects are, at a fixed retained volume.
     * 0.0 leaves survivors contiguous; 1.0 interleaves them one-for-one with
     * the holes. See the block-size discussion above. */
    double   intensity;

    /* What share of allocated objects survives the carve. Held constant
     * across intensities so that the fragmentation metric compares layout
     * rather than volume. Zero means "do not precondition at all", which is
     * the clean-heap baseline. */
    double   retain_fraction;

    /* How much memory to pass through before carving. Expressed in bytes and
     * normally set to a multiple of the measured workload's live-set target,
     * so the fragmented region actually overlaps the region the workload will
     * use. */
    size_t   footprint_bytes;

    uint32_t max_objects;
    uint64_t seed;

    /* Touch each object as it is allocated. Required for the state to mean
     * anything under a memory limit: untouched pages are not resident, so an
     * untouched "fragmented" heap costs nothing and the limit never binds. */
    bool     touch;
} atl_precondition_config;

typedef struct {
    bool     valid;

    uint64_t allocated_objects;
    uint64_t allocated_bytes;
    uint64_t retained_objects;
    uint64_t retained_bytes;
    uint64_t freed_objects;
    uint64_t freed_bytes;
    uint32_t block;               /* survivors kept per group                */
    uint32_t group;               /* objects per group (block + freed run)   */

    /* Independent verification, from smaps_rollup where available. */
    uint64_t rss_before_kb;
    uint64_t rss_peak_kb;
    uint64_t rss_after_kb;
    uint64_t anon_after_kb;
    bool     metric_available;
    double   fragmentation;       /* phi, as defined above                   */

    uint64_t elapsed_ns;
} atl_precondition_result;

void atl_precondition_config_defaults(atl_precondition_config *cfg);

/* A set of objects that must be held for the duration of the measured run. */
typedef struct {
    void   **ptrs;
    uint64_t *sizes;
    uint32_t count;
} atl_precondition_hold;

/* Apply the procedure. The retained objects come back in `hold` and the caller
 * must keep them until measurement finishes, then release them.
 *
 * Returns false only on setup failure. An intensity of 0 is a valid request
 * that does nothing and reports a clean heap, which is what the baseline
 * experiment needs. */
bool atl_precondition_apply(const atl_precondition_config *cfg,
                            atl_sizedist *dist,
                            atl_precondition_hold *hold,
                            atl_precondition_result *result,
                            char *errbuf,
                            size_t errlen);

void atl_precondition_release(atl_precondition_hold *hold);

/* Measure the fragmentation metric for a known amount of live data, without
 * preconditioning anything. Used to report the state at the end of a run as
 * well as after carving. */
bool atl_precondition_measure(uint64_t live_bytes, double *phi_out,
                              uint64_t *anon_kb_out);

void atl_precondition_result_write_json(const atl_precondition_result *r, FILE *out);

/* The block and group sizes a given intensity and retained share map onto.
 * Exposed so the mapping can be tested directly and quoted in the report
 * rather than being buried in the implementation.
 *
 * `total_objects` is needed because intensity 0 means "one contiguous block",
 * whose size depends on how many objects there are in all. */
void atl_precondition_layout_for(double intensity,
                                 double retain_fraction,
                                 uint64_t total_objects,
                                 uint32_t *block_out,
                                 uint32_t *group_out);

#endif /* ATL_PRECONDITION_H */
