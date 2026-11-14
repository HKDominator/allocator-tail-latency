/* Capture of individual slow allocations.
 *
 * A histogram says that a p99.9 of 40 microseconds happened. It cannot say
 * *when*, on which thread, for which size, or what else the process was doing
 * at that instant. Attribution needs the individual events, so every sample
 * above a configured threshold is also written out in full.
 *
 * Constraints, in order of importance:
 *
 *   1. Capturing an outlier must not allocate. The capture happens
 *      microseconds after a malloc that was already slow, often while the
 *      cgroup is at its limit; calling into the allocator there would both
 *      perturb the measurement and risk recursing into the very slow path
 *      being recorded. The buffer is therefore preallocated at a fixed
 *      capacity and never grows.
 *   2. Overflow must be visible. A run that produced more outliers than the
 *      buffer could hold has a biased sample -- it kept the early ones and
 *      discarded the late ones, which is exactly backwards if pressure builds
 *      over the run. The drop count goes into the record, and the analysis
 *      refuses to report attribution shares from a run that dropped any.
 *   3. Capture must be cheap enough not to distort the tail it is measuring.
 *      The fault counters come from a procfs read, which costs microseconds --
 *      far too much for every sample, acceptable for the ~0.1% that exceed the
 *      threshold, and the cost is measured and reported rather than assumed
 *      negligible.
 *
 * Each buffer belongs to exactly one thread, so no locking is needed.
 */
#ifndef ATL_OUTLIERS_H
#define ATL_OUTLIERS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Which call produced the sample. Recorded separately because they have
 * genuinely different cost structures: malloc may map new pages, free may
 * return them, and realloc may do both plus a copy. */
typedef enum {
    ATL_OP_MALLOC = 0,
    ATL_OP_CALLOC = 1,
    ATL_OP_REALLOC = 2,
    ATL_OP_FREE = 3,
    ATL_OP_TOUCH = 4,      /* first write to freshly allocated memory */
    ATL_OP__COUNT = 5
} atl_op;

const char *atl_op_name(atl_op op);

typedef struct {
    uint64_t t_start_ns;        /* monotonic, for joining to sampled counters */
    uint64_t latency_ns;
    uint64_t size;
    uint32_t thread_index;
    uint32_t op;                /* atl_op                                     */

    /* Mechanism evidence, as deltas measured across the call itself.
     *
     * These are what turn "this sample was slow" into "this sample was slow
     * and the kernel serviced 12 minor faults during it". Each is the
     * difference of a counter read immediately before and immediately after
     * the timed call, so it is scoped to the call rather than to a window
     * around it. */
    uint64_t minflt_delta;      /* page faults served without I/O             */
    uint64_t majflt_delta;      /* faults that needed I/O                     */
    uint64_t madvise_delta;     /* allocator returned pages during this call  */
    uint64_t munmap_delta;
    uint64_t mmap_delta;        /* allocator asked the kernel for new pages   */
    uint64_t contended_delta;   /* cross-thread handoff lock was contended    */

    /* Scheduler activity across the call.
     *
     * An involuntary switch means the kernel took the CPU away mid-call: the
     * sample is slow and no allocator is responsible. Added after the pilot
     * smoke run attributed 99% of outliers to nothing at all, which is what
     * the four-mechanism model looks like when it is missing the mechanism
     * that actually dominates an unconstrained run.
     *
     * Voluntary switches are kept apart because they mean the opposite: a
     * thread that blocks has usually hit contention, which is a property of
     * the allocator. */
    uint64_t preempted_delta;   /* involuntary: the scheduler intervened      */
    uint64_t blocked_delta;     /* voluntary: the thread waited on something  */

    /* How many operations the fault deltas above are spread across.
     *
     * The syscall-free counters (madvise, munmap, mmap) come from thread-local
     * integers in the preload interposer and are read immediately either side
     * of the call, so they are exact and this field does not apply to them.
     *
     * Fault counters come from procfs and cost microseconds to read, which
     * cannot be paid on every operation. The baseline is refreshed every N
     * operations and again immediately after each captured outlier, so a
     * value of 1 here means the fault delta is scoped to this call alone,
     * and a larger value means it covers a window ending at this call. The
     * analysis weights the evidence accordingly instead of pretending every
     * delta is exact. */
    uint32_t faults_window_ops;
} atl_outlier;

typedef struct {
    atl_outlier *items;
    uint32_t     capacity;
    uint32_t     count;
    uint64_t     dropped;       /* events that did not fit                    */
    uint64_t     threshold_ns;
} atl_outlier_buf;

/* Allocate the buffer up front. Called during setup, never during measurement. */
bool atl_outliers_init(atl_outlier_buf *buf, uint32_t capacity, uint64_t threshold_ns);
void atl_outliers_destroy(atl_outlier_buf *buf);
void atl_outliers_reset(atl_outlier_buf *buf);

/* Record an event. Returns false if it was dropped for lack of space.
 * Allocation free and lock free. */
bool atl_outliers_record(atl_outlier_buf *buf, const atl_outlier *ev);

static inline bool atl_outliers_interesting(const atl_outlier_buf *buf, uint64_t latency_ns)
{
    return latency_ns >= buf->threshold_ns;
}

/* Write as a JSON array. Emitted into the run record only when the count is
 * small enough to stay diffable; larger captures go to a sidecar JSONL file,
 * which is why the writer is exposed in both shapes. */
void atl_outliers_write_json(const atl_outlier_buf *buf, FILE *out);
void atl_outliers_write_jsonl(const atl_outlier_buf *buf, FILE *out);

#endif /* ATL_OUTLIERS_H */
