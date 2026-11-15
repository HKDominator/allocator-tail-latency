/* The workload generator.
 *
 * This is the thing whose allocation calls are timed. It is a synthetic
 * program whose heap behaviour is fully described by its configuration, so the
 * report can state exactly what was run and someone else can re-run it.
 *
 * The model, stated once here because the report's modelling chapter is built
 * on it:
 *
 *   Each of n threads maintains a population of live objects. Sizes are drawn
 *   from a declared mixture distribution. A thread allocates until its share
 *   of the live-set target is reached, then holds that target by freeing an
 *   object for every one it allocates. Which object it frees is set by the
 *   lifetime policy, and that choice is what determines the fragmentation the
 *   heap develops -- random victims interleave holes through the heap, FIFO
 *   frees in allocation order and leaves it compact, LIFO behaves like a
 *   stack. A configurable fraction of frees are performed by a *different*
 *   thread than the one that allocated, which is the pattern that exercises
 *   cross-thread free paths and remote free lists.
 *
 * Two timing decisions matter enough to state up front.
 *
 * First, allocation and first touch are timed separately. An allocator that
 * returns freshly mapped memory has not yet paid for the pages; the cost
 * arrives on the first write, as a page fault, in the application rather than
 * in malloc. Folding that into the malloc number would credit lazy allocators
 * with speed they do not have, and leaving it out entirely would miss a real
 * cost. Recording ATL_OP_MALLOC and ATL_OP_TOUCH as separate distributions
 * keeps both visible and lets the report separate "the allocator call was
 * slow" from "materialising the memory was slow".
 *
 * Second, the generator can run open-loop. In a closed loop -- issue, wait,
 * issue the next -- a slow allocation delays every subsequent request, and
 * those delayed requests are never recorded as slow. That is coordinated
 * omission, and it hides precisely the tail this project exists to measure.
 * With a target rate set, intended start times are fixed in advance and both
 * service time and response time (intended start to completion) are recorded.
 */
#ifndef ATL_WORKLOAD_H
#define ATL_WORKLOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "atl/clock.h"
#include "atl/hdrhist.h"
#include "atl/outliers.h"
#include "atl/sizedist.h"

/* Which live object a thread frees when it has to shed one. The choice is a
 * first-class workload parameter because it is the dominant control on how
 * fragmented the heap becomes. */
typedef enum {
    ATL_LIFETIME_RANDOM = 0,   /* uniformly random victim: exponential-ish
                                * lifetimes, holes spread through the heap    */
    ATL_LIFETIME_FIFO   = 1,   /* oldest first: near-uniform lifetimes, heap
                                * stays compact                               */
    ATL_LIFETIME_LIFO   = 2    /* newest first: stack-like, very low
                                * fragmentation, a useful contrast case       */
} atl_lifetime_policy;

const char *atl_lifetime_policy_name(atl_lifetime_policy p);
bool atl_lifetime_policy_parse(const char *name, atl_lifetime_policy *out);

typedef struct {
    uint64_t seed;
    uint32_t threads;
    uint64_t duration_ns;          /* measured phase                          */
    uint64_t warmup_ns;            /* run but discard: fills the live set and
                                    * lets the allocator reach steady state   */

    size_t   live_target_bytes;    /* across all threads                      */
    uint32_t max_live_objects;     /* per thread; bounds the slot table       */

    double   cross_thread_free_fraction;
    double   calloc_fraction;
    double   realloc_fraction;
    double   touch_fraction;       /* share of allocations that are written to */

    atl_lifetime_policy lifetime_policy;

    uint64_t target_ops_per_sec;   /* per thread; 0 means closed loop         */

    uint64_t outlier_threshold_ns;
    /* Per thread. Each slot is 104 bytes and every page is touched at
     * start-up so that capture never faults, so this is resident memory
     * charged against the same limit as the heap. 20000 costs about 2 MB per
     * thread; the earlier default of 200000 cost 20 MB per thread and
     * displaced the workload it was measuring. */
    uint32_t outlier_capacity;
    bool     capture_faults;
    uint32_t fault_refresh_ops;    /* how often the fault baseline is renewed */

    bool     pin_threads;          /* pin thread i to CPU i                   */
} atl_workload_config;

/* Fill in defaults that make a short, well-behaved run. */
void atl_workload_config_defaults(atl_workload_config *cfg);

/* Reject a configuration that cannot mean what it says, with a reason. */
bool atl_workload_config_validate(const atl_workload_config *cfg,
                                  char *errbuf, size_t errlen);

typedef struct {
    /* Latency distributions, merged across threads. Indexed by atl_op. */
    atl_hist *latency[ATL_OP__COUNT];
    /* Response time including queueing delay. Only populated in open loop,
     * where it is the number that is honest about coordinated omission. */
    atl_hist *response;

    uint64_t ops[ATL_OP__COUNT];
    uint64_t ops_total;
    uint64_t bytes_allocated;
    uint64_t bytes_freed;

    uint64_t cross_thread_frees;
    uint64_t handoff_queue_full;    /* handoffs that had to be done locally  */
    uint64_t handoff_contended;     /* handoff lock was already held          */

    uint64_t allocation_failures;   /* malloc returned NULL: the limit bit    */

    uint64_t peak_live_bytes;       /* summed over threads, sampled           */
    uint64_t final_live_bytes;
    uint64_t peak_live_objects;

    uint64_t elapsed_ns;
    uint64_t warmup_elapsed_ns;

    /* What the measuring *allocated*: outlier buffers, histogram count arrays
     * and the live-object slot tables.
     *
     * Allocated, not resident, and the distinction turned out to matter more
     * than expected. A large calloc of a fresh mapping is lazily zeroed, so
     * under glibc the untouched remainder of an oversized table never becomes
     * resident at all, while an allocator that commits eagerly pays for every
     * page of it. Measured directly: shrinking the slot table from 91.6 MB to
     * about 6 MB left glibc's peak resident set unchanged at 307 MB but moved
     * mimalloc from 444 MB to 348 MB and tcmalloc from 409 MB to 317 MB.
     *
     * So an oversized instrument does not inflate every allocator equally --
     * it inflates exactly the ones that commit eagerly, which is a bias in
     * favour of the lazy ones on precisely the footprint axis being compared.
     * The number is recorded so the report can state what the instrument
     * asked for; what it actually cost each allocator is visible only in the
     * resident figures, and is why the slot table is now sized from the
     * workload rather than from a ceiling. */
    uint64_t instrumentation_bytes;

    /* Whole-run page-return totals from the interposer, when preloaded. */
    bool     preload_available;   /* the interposer is loaded                */
    bool     preload_wired;       /* ...and a direct mmap is counted          */
    /* Whether this allocator is visible to the interposer is not a flag but a
     * measurement: the page-return totals below. Zero means either that the
     * allocator bypasses libc (glibc does) or that it managed no pages during
     * the run (tcmalloc, when the workload fits in sbrk). Keeping the wired
     * flag separate from the totals is what stops "no page returns observed"
     * being read as "no page returns happened". */
    uint64_t mmap_calls;
    uint64_t munmap_calls;
    uint64_t madvise_calls;
    uint64_t madvise_dontneed_calls;

    /* Merged outlier capture. */
    atl_outlier_buf outliers;
} atl_workload_result;

void atl_workload_result_destroy(atl_workload_result *r);

/* Run the workload. Returns false only on setup failure -- a run that hits its
 * memory limit and sees allocations fail is a successful run with a non-zero
 * allocation_failures count, because that is a result, not an error. */
bool atl_workload_run(const atl_workload_config *cfg,
                      atl_sizedist *dist,
                      atl_workload_result *out,
                      char *errbuf,
                      size_t errlen);

#endif /* ATL_WORKLOAD_H */
