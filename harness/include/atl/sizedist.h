/* The allocation size distribution.
 *
 * The size distribution is the single most consequential parameter of the
 * workload, because it decides which size classes the allocator uses, how much
 * internal fragmentation it suffers, and whether requests are served from a
 * thread cache or from the page-level backend. Comparing allocators under one
 * hard-coded distribution would measure a property of that distribution as much
 * as of the allocators, so it is a declared, recorded, swept input instead.
 *
 * Real heaps do not follow any single textbook density. The literature on
 * allocator workloads describes a body of small short-lived objects spread over
 * roughly a decade of sizes, together with sharp spikes at specific sizes --
 * a node type, a buffer size, a page. A finite mixture reproduces both: a
 * log-normal component for the body, uniform components for broad plateaus, and
 * fixed components for the spikes.
 *
 * Specification grammar, parsed from the run configuration and echoed verbatim
 * into the run record:
 *
 *     spec       := component (';' component)*
 *     component  := weight ':' kind
 *     kind       := 'fixed' '(' size ')'
 *                 | 'uniform' '(' lo ',' hi ')'
 *                 | 'lognormal' '(' median ',' sigma ')'
 *
 * Weights are relative and normalised on parse; they need not sum to one.
 * Sizes are in bytes. `lognormal(m, s)` has median m bytes and shape s, so a
 * component is read directly as "centred on m, spreading about e^s either way",
 * which is easier to reason about than quoting the mean and variance of the
 * underlying normal.
 *
 * Every sample is clamped into [min_size, max_size]. Clamping distorts the
 * declared density, so the clamp counters are recorded and the analysis warns
 * when a configuration clamps more than a negligible fraction of its draws.
 */
#ifndef ATL_SIZEDIST_H
#define ATL_SIZEDIST_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "atl/rng.h"

typedef enum {
    ATL_SIZE_FIXED = 0,
    ATL_SIZE_UNIFORM = 1,
    ATL_SIZE_LOGNORMAL = 2
} atl_size_kind;

typedef struct {
    atl_size_kind kind;
    double weight;        /* normalised                                      */
    double cumulative;    /* running sum, for selection by a single draw     */
    double a;             /* fixed: size   uniform: lo   lognormal: median   */
    double b;             /* uniform: hi   lognormal: sigma                  */
} atl_size_component;

typedef struct atl_sizedist atl_sizedist;

struct atl_sizedist {
    atl_size_component *components;
    int                 count;
    size_t              min_size;
    size_t              max_size;
    char               *spec;          /* the original string, for the record */
    /* Clamp accounting. Mutable during a run; not on the timed path. */
    uint64_t            clamped_low;
    uint64_t            clamped_high;
    uint64_t            drawn;
};

/* Parse a specification. On failure returns NULL and writes a human-readable
 * reason into errbuf, which the launcher prints rather than failing silently
 * halfway into a campaign. */
atl_sizedist *atl_sizedist_parse(const char *spec,
                                 size_t min_size,
                                 size_t max_size,
                                 char *errbuf,
                                 size_t errlen);

void atl_sizedist_destroy(atl_sizedist *d);

/* Draw one size. Called off the timed path: the workload generator draws the
 * size, then times only the allocation call itself. */
size_t atl_sizedist_sample(atl_sizedist *d, atl_rng *r);

/* The analytic expectation before clamping, used to turn a live-set target in
 * bytes into a target object count without first running the workload. */
double atl_sizedist_expected_size(const atl_sizedist *d);

const char *atl_sizedist_spec(const atl_sizedist *d);

void atl_sizedist_write_json(const atl_sizedist *d, FILE *out);

#endif /* ATL_SIZEDIST_H */
