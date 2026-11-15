#define _GNU_SOURCE
#include "atl/workload.h"

#include "atl/preload_api.h"
#include "atl/procstat.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Latency range the histograms cover: 1 ns to 60 s.
 *
 * The top end is deliberately absurd. Under a tight memory limit an allocation
 * that enters direct reclaim can block for a very long time, and a histogram
 * that overflowed at, say, 100 ms would silently truncate exactly the samples
 * the study is about. Overflow is counted either way, but it should never
 * happen. */
#define ATL_LAT_MIN 1ULL
#define ATL_LAT_MAX (60ULL * ATL_NS_PER_S)
#define ATL_LAT_SIGFIGS 3

#define ATL_HANDOFF_CAPACITY 1024
#define ATL_PAGE_STRIDE 4096

const char *atl_lifetime_policy_name(atl_lifetime_policy p)
{
    switch (p) {
    case ATL_LIFETIME_FIFO: return "fifo";
    case ATL_LIFETIME_LIFO: return "lifo";
    default:                return "random";
    }
}

bool atl_lifetime_policy_parse(const char *name, atl_lifetime_policy *out)
{
    if (!name)
        return false;
    if (strcmp(name, "random") == 0) { *out = ATL_LIFETIME_RANDOM; return true; }
    if (strcmp(name, "fifo") == 0)   { *out = ATL_LIFETIME_FIFO;   return true; }
    if (strcmp(name, "lifo") == 0)   { *out = ATL_LIFETIME_LIFO;   return true; }
    return false;
}

void atl_workload_config_defaults(atl_workload_config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->seed = 20261114;
    cfg->threads = 4;
    cfg->duration_ns = 10 * ATL_NS_PER_S;
    cfg->warmup_ns = 2 * ATL_NS_PER_S;
    cfg->live_target_bytes = 256ULL << 20;
    cfg->max_live_objects = 1u << 20;
    cfg->cross_thread_free_fraction = 0.0;
    cfg->calloc_fraction = 0.0;
    cfg->realloc_fraction = 0.0;
    cfg->touch_fraction = 1.0;
    cfg->lifetime_policy = ATL_LIFETIME_RANDOM;
    cfg->target_ops_per_sec = 0;
    cfg->outlier_threshold_ns = 50 * ATL_NS_PER_US;
    cfg->outlier_capacity = 20000;
    cfg->capture_faults = true;
    cfg->fault_refresh_ops = 256;
    cfg->pin_threads = true;
}

bool atl_workload_config_validate(const atl_workload_config *cfg,
                                  char *errbuf, size_t errlen)
{
#define FAIL(...) do { snprintf(errbuf, errlen, __VA_ARGS__); return false; } while (0)

    if (cfg->threads < 1 || cfg->threads > 1024)
        FAIL("threads must be between 1 and 1024, got %u", cfg->threads);
    if (cfg->duration_ns == 0)
        FAIL("duration must be positive");
    if (cfg->live_target_bytes < 4096)
        FAIL("live-set target must be at least 4096 bytes, got %zu",
             cfg->live_target_bytes);
    if (cfg->max_live_objects < 16)
        FAIL("max live objects per thread must be at least 16, got %u",
             cfg->max_live_objects);

    const double fractions[] = {
        cfg->cross_thread_free_fraction, cfg->calloc_fraction,
        cfg->realloc_fraction, cfg->touch_fraction
    };
    static const char *names[] = {
        "cross-thread-free", "calloc", "realloc", "touch"
    };
    for (size_t i = 0; i < sizeof(fractions) / sizeof(fractions[0]); i++)
        if (!(fractions[i] >= 0.0 && fractions[i] <= 1.0))
            FAIL("%s fraction must be in [0,1], got %g", names[i], fractions[i]);

    if (cfg->calloc_fraction + cfg->realloc_fraction > 1.0)
        FAIL("calloc and realloc fractions sum to %g, which exceeds 1",
             cfg->calloc_fraction + cfg->realloc_fraction);

    if (cfg->threads == 1 && cfg->cross_thread_free_fraction > 0.0)
        FAIL("cross-thread frees need more than one thread");

    if (cfg->capture_faults && cfg->fault_refresh_ops == 0)
        FAIL("fault refresh interval must be positive when capturing faults");

#undef FAIL
    return true;
}

/* ------------------------------------------------------------ thread state */

typedef struct {
    void    *ptr;
    uint64_t size;
} atl_slot;

/* Bounded MPSC queue of objects handed to this thread to free. Guarded by a
 * mutex rather than made lock-free on purpose: contention on this lock is one
 * of the four mechanisms being attributed, so it should be a real, countable
 * lock, and trylock lets the producer notice contention without blocking on
 * the measured path. */
typedef struct {
    pthread_mutex_t lock;
    atl_slot        items[ATL_HANDOFF_CAPACITY];
    uint32_t        head;
    uint32_t        count;
} atl_handoff;

typedef struct atl_thread_state {
    uint32_t index;
    const atl_workload_config *cfg;
    atl_sizedist *dist;
    struct atl_thread_state *all;
    uint32_t nthreads;

    atl_rng   rng;
    atl_slot *slots;
    uint32_t  nslots;
    uint32_t  live_objects;
    uint64_t  live_bytes;
    uint32_t  fifo_head;      /* index of the oldest live slot, FIFO policy */

    atl_hist *latency[ATL_OP__COUNT];
    atl_hist *response;
    atl_outlier_buf outliers;

    uint64_t ops[ATL_OP__COUNT];
    uint64_t ops_total;
    uint64_t bytes_allocated;
    uint64_t bytes_freed;
    uint64_t cross_thread_frees;
    uint64_t handoff_queue_full;
    uint64_t handoff_contended;
    uint64_t allocation_failures;
    uint64_t peak_live_bytes;
    uint64_t peak_live_objects;

    atl_handoff inbox;

    /* Attribution baseline: faults and context switches together, from one
     * getrusage call rather than a procfs read. */
    atl_thread_usage usage_baseline;
    uint32_t   ops_since_fault_refresh;

    /* Set by the controller to end the measured phase. */
    volatile int *stop;

    atl_ns deadline;
    atl_ns phase_start;

    int   error;
    char  errmsg[256];
} atl_thread_state;

/* ------------------------------------------------------------- page returns */

static inline void read_preload(atl_preload_counters *out)
{
    if (atl_preload_thread_counters) {
        const atl_preload_counters *c = atl_preload_thread_counters();
        if (c) {
            *out = *c;
            return;
        }
    }
    memset(out, 0, sizeof(*out));
}

/* ---------------------------------------------------------------- handoffs */

static bool handoff_push(atl_handoff *h, const atl_slot *slot, bool *contended)
{
    /* trylock first: blocking here would add the producer's wait to the
     * measured operation, and the wait is itself the signal we want to
     * record. */
    if (pthread_mutex_trylock(&h->lock) != 0) {
        *contended = true;
        if (pthread_mutex_lock(&h->lock) != 0)
            return false;
    }

    bool ok = false;
    if (h->count < ATL_HANDOFF_CAPACITY) {
        uint32_t tail = (h->head + h->count) % ATL_HANDOFF_CAPACITY;
        h->items[tail] = *slot;
        h->count++;
        ok = true;
    }
    pthread_mutex_unlock(&h->lock);
    return ok;
}

static uint32_t handoff_drain(atl_handoff *h, atl_slot *out, uint32_t max)
{
    if (h->count == 0)
        return 0;   /* racy read, but only as a cheap early exit */

    if (pthread_mutex_trylock(&h->lock) != 0)
        return 0;   /* the producer has it; try again next time */

    uint32_t n = 0;
    while (n < max && h->count > 0) {
        out[n++] = h->items[h->head];
        h->head = (h->head + 1) % ATL_HANDOFF_CAPACITY;
        h->count--;
    }
    pthread_mutex_unlock(&h->lock);
    return n;
}

/* --------------------------------------------------------------- the loop */

/* Everything needed to decide whether an operation is an outlier and, if so,
 * to describe it. Kept in one struct so the timed region stays tight. */
typedef struct {
    atl_preload_counters pre;
    atl_ns t0;
} atl_timed_begin;

static inline void timed_begin(atl_timed_begin *tb)
{
    read_preload(&tb->pre);
    tb->t0 = atl_now_ns();
}

static void capture_outlier(atl_thread_state *st,
                            const atl_timed_begin *tb,
                            atl_ns t1,
                            atl_op op,
                            uint64_t size,
                            bool contended)
{
    atl_preload_counters post;
    read_preload(&post);

    atl_outlier ev;
    memset(&ev, 0, sizeof(ev));
    ev.t_start_ns = tb->t0;
    ev.latency_ns = t1 - tb->t0;
    ev.op = (uint32_t)op;
    ev.size = size;
    ev.thread_index = st->index;
    ev.contended_delta = contended ? 1 : 0;

    ev.madvise_delta = post.madvise_dontneed_calls + post.madvise_free_calls
                     - tb->pre.madvise_dontneed_calls - tb->pre.madvise_free_calls;
    ev.munmap_delta  = post.munmap_calls - tb->pre.munmap_calls;
    ev.mmap_delta    = post.mmap_calls - tb->pre.mmap_calls;

    if (st->cfg->capture_faults) {
        atl_thread_usage now;
        if (atl_thread_usage_read(&now) && st->usage_baseline.valid) {
#define ATL_USAGE_DELTA(field)     ((now.field >= st->usage_baseline.field)         ? now.field - st->usage_baseline.field : 0)
            ev.minflt_delta = ATL_USAGE_DELTA(minflt);
            ev.majflt_delta = ATL_USAGE_DELTA(majflt);
            ev.preempted_delta = ATL_USAGE_DELTA(involuntary_switches);
            ev.blocked_delta = ATL_USAGE_DELTA(voluntary_switches);
#undef ATL_USAGE_DELTA
            ev.faults_window_ops = st->ops_since_fault_refresh + 1;

            /* Renew the baseline here, so a following outlier gets a tightly
             * scoped window. Outliers cluster -- once reclaim starts, several
             * consecutive allocations are slow -- and this is what lets the
             * second and later members of a cluster be attributed exactly. */
            st->usage_baseline = now;
            st->ops_since_fault_refresh = 0;
        }
    }

    atl_outliers_record(&st->outliers, &ev);
}

static inline void record_sample(atl_thread_state *st,
                                 const atl_timed_begin *tb,
                                 atl_ns t1,
                                 atl_op op,
                                 uint64_t size,
                                 bool contended,
                                 bool measuring)
{
    if (!measuring)
        return;

    atl_ns latency = t1 - tb->t0;
    atl_hist_record(st->latency[op], latency);
    st->ops[op]++;
    st->ops_total++;

    if (st->outliers.capacity > 0 && atl_outliers_interesting(&st->outliers, latency))
        capture_outlier(st, tb, t1, op, size, contended);
}

/* Write one byte per page so the pages actually become resident. Without this
 * an allocator could return address space the process never materialises, and
 * the memory limit -- which counts resident pages -- would never bind. */
static void touch_object(atl_thread_state *st, void *p, uint64_t size, bool measuring)
{
    atl_timed_begin tb;
    timed_begin(&tb);

    volatile char *c = (volatile char *)p;
    for (uint64_t off = 0; off < size; off += ATL_PAGE_STRIDE)
        c[off] = (char)(off + 1);
    if (size > 0)
        c[size - 1] = 1;

    atl_ns t1 = atl_now_ns();
    record_sample(st, &tb, t1, ATL_OP_TOUCH, size, false, measuring);
}

static void do_free(atl_thread_state *st, const atl_slot *slot, bool measuring)
{
    atl_timed_begin tb;
    timed_begin(&tb);
    free(slot->ptr);
    atl_ns t1 = atl_now_ns();
    record_sample(st, &tb, t1, ATL_OP_FREE, slot->size, false, measuring);
    st->bytes_freed += slot->size;
}

/* Choose which live object to shed, per the lifetime policy. Returns the slot
 * index, and compacts the table by moving the last live slot into the hole. */
static uint32_t pick_victim(atl_thread_state *st)
{
    switch (st->cfg->lifetime_policy) {
    case ATL_LIFETIME_LIFO:
        return st->live_objects - 1;
    case ATL_LIFETIME_FIFO:
        /* With swap-with-last compaction the table is not in allocation order,
         * so a true FIFO needs its own cursor. Walking it round the live
         * region approximates oldest-first closely enough that the resulting
         * fragmentation is clearly distinct from the random policy, which is
         * the property the parameter exists to provide. */
        if (st->fifo_head >= st->live_objects)
            st->fifo_head = 0;
        return st->fifo_head++;
    default:
        return (uint32_t)atl_rng_below(&st->rng, st->live_objects);
    }
}

static void shed_one(atl_thread_state *st, bool measuring)
{
    if (st->live_objects == 0)
        return;

    uint32_t victim = pick_victim(st);
    atl_slot slot = st->slots[victim];

    /* Remove from the table first: whoever ends up calling free(), this thread
     * no longer owns the object, and its live accounting must reflect that
     * immediately. */
    st->slots[victim] = st->slots[st->live_objects - 1];
    st->live_objects--;
    st->live_bytes -= slot.size;

    bool handed_off = false;
    if (st->nthreads > 1 &&
        st->cfg->cross_thread_free_fraction > 0.0 &&
        atl_rng_double(&st->rng) < st->cfg->cross_thread_free_fraction) {

        /* Pick any thread but this one. */
        uint32_t target = (uint32_t)atl_rng_below(&st->rng, st->nthreads - 1);
        if (target >= st->index)
            target++;

        bool contended = false;
        if (handoff_push(&st->all[target].inbox, &slot, &contended)) {
            st->cross_thread_frees++;
            handed_off = true;
        } else {
            /* Queue full. Freeing locally keeps the live set honest; the count
             * records that the intended cross-thread fraction was not fully
             * achieved, so the analysis can see it rather than assume it. */
            st->handoff_queue_full++;
        }
        if (contended)
            st->handoff_contended++;
    }

    if (!handed_off)
        do_free(st, &slot, measuring);
}

static void drain_inbox(atl_thread_state *st, bool measuring)
{
    atl_slot batch[64];
    uint32_t n = handoff_drain(&st->inbox, batch, 64);
    for (uint32_t i = 0; i < n; i++)
        do_free(st, &batch[i], measuring);
}

static void allocate_one(atl_thread_state *st, bool measuring)
{
    if (st->live_objects >= st->nslots) {
        shed_one(st, measuring);
        if (st->live_objects >= st->nslots)
            return;
    }

    uint64_t size = atl_sizedist_sample(st->dist, &st->rng);
    double roll = atl_rng_double(&st->rng);

    void *p = NULL;
    atl_op op = ATL_OP_MALLOC;
    atl_timed_begin tb;

    if (roll < st->cfg->calloc_fraction) {
        op = ATL_OP_CALLOC;
        timed_begin(&tb);
        p = calloc(1, size);
    } else if (roll < st->cfg->calloc_fraction + st->cfg->realloc_fraction &&
               st->live_objects > 0) {
        /* realloc an existing object to a new size: the one operation that can
         * map, copy and unmap in a single call, and the one most likely to be
         * slow on a fragmented heap. */
        uint32_t idx = (uint32_t)atl_rng_below(&st->rng, st->live_objects);
        atl_slot *slot = &st->slots[idx];
        op = ATL_OP_REALLOC;
        timed_begin(&tb);
        p = realloc(slot->ptr, size);
        atl_ns t1 = atl_now_ns();
        record_sample(st, &tb, t1, op, size, false, measuring);

        if (p) {
            st->live_bytes -= slot->size;
            st->live_bytes += size;
            st->bytes_allocated += size;
            slot->ptr = p;
            slot->size = size;
            if (st->cfg->touch_fraction > 0.0 &&
                atl_rng_double(&st->rng) < st->cfg->touch_fraction)
                touch_object(st, p, size, measuring);
        } else {
            /* realloc failing leaves the original block valid and owned. */
            st->allocation_failures++;
        }
        return;
    } else {
        timed_begin(&tb);
        p = malloc(size);
    }

    atl_ns t1 = atl_now_ns();
    record_sample(st, &tb, t1, op, size, false, measuring);

    if (!p) {
        /* Under a tight limit this is the expected outcome, not an error. It
         * is counted, and the run continues: how an allocator behaves as it
         * starts failing is part of what the experiment observes. */
        st->allocation_failures++;
        return;
    }

    st->slots[st->live_objects].ptr = p;
    st->slots[st->live_objects].size = size;
    st->live_objects++;
    st->live_bytes += size;
    st->bytes_allocated += size;

    if (st->live_bytes > st->peak_live_bytes)
        st->peak_live_bytes = st->live_bytes;
    if (st->live_objects > st->peak_live_objects)
        st->peak_live_objects = st->live_objects;

    if (st->cfg->touch_fraction > 0.0 &&
        atl_rng_double(&st->rng) < st->cfg->touch_fraction)
        touch_object(st, p, size, measuring);
}

static void run_phase(atl_thread_state *st, atl_ns end_time, bool measuring)
{
    const uint64_t per_thread_target =
        st->cfg->live_target_bytes / st->nthreads;

    const atl_ns interval = st->cfg->target_ops_per_sec
        ? ATL_NS_PER_S / st->cfg->target_ops_per_sec : 0;

    atl_ns phase_start = atl_now_ns();
    uint64_t op_index = 0;
    uint32_t since_drain = 0;

    while (!*st->stop) {
        atl_ns now = atl_now_ns();
        if (now >= end_time)
            break;

        atl_ns intended = 0;
        if (interval) {
            /* Intended start times are fixed in advance from the schedule, not
             * from when the previous operation happened to finish. That is the
             * whole point: a slow operation must not push the schedule back,
             * or its successors escape being recorded as late. */
            intended = phase_start + op_index * interval;
            if (intended > now)
                atl_spin_until(intended);
        }

        atl_ns op_begin = atl_now_ns();

        if (++since_drain >= 16) {
            since_drain = 0;
            drain_inbox(st, measuring);
        }

        if (st->live_bytes < per_thread_target && st->live_objects < st->nslots)
            allocate_one(st, measuring);
        else {
            shed_one(st, measuring);
            allocate_one(st, measuring);
        }

        if (interval && measuring) {
            /* Response time: from the moment the operation should have started
             * to the moment it finished. In a healthy run this tracks service
             * time; when the allocator stalls it is dramatically larger, and
             * that gap is the coordinated-omission correction. */
            atl_ns done = atl_now_ns();
            atl_hist_record(st->response, done > intended ? done - intended : 0);
            (void)op_begin;
        }

        if (st->cfg->capture_faults) {
            if (++st->ops_since_fault_refresh >= st->cfg->fault_refresh_ops) {
                atl_thread_usage u;
                if (atl_thread_usage_read(&u)) {
                    st->usage_baseline = u;
                    st->ops_since_fault_refresh = 0;
                }
            }
        }

        op_index++;
    }
}

static void *thread_main(void *arg)
{
    atl_thread_state *st = (atl_thread_state *)arg;

    if (st->cfg->pin_threads) {
        /* Pinning removes migration between cores as a source of variance.
         * Failure is not fatal: inside a container the affinity mask may be
         * restricted, and a run that is not pinned is still a run -- the fact
         * is recorded. */
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpu > 0) {
            int cpu = (int)((long)st->index % ncpu);
            cpu_set_t set;
            CPU_ZERO(&set);
            /* glibc's CPU_SET expands to index arithmetic that trips
             * -Wsign-conversion. The suppression is scoped to the macro
             * itself; `cpu` is already known to be in [0, ncpu). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
            CPU_SET(cpu, &set);
#pragma GCC diagnostic pop
            pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
        }
    }

    if (st->cfg->capture_faults)
        atl_thread_usage_read(&st->usage_baseline);

    atl_ns now = atl_now_ns();

    if (st->cfg->warmup_ns > 0) {
        /* The warm-up fills the live set and lets the allocator settle into
         * steady state -- thread caches populated, arenas grown, pages faulted
         * in. Measuring through it would mix one-off start-up costs into the
         * tail and make every allocator look worse than it is in service. */
        run_phase(st, now + st->cfg->warmup_ns, false);
    }

    st->phase_start = atl_now_ns();
    run_phase(st, st->phase_start + st->cfg->duration_ns, true);

    /* Drain whatever arrived at the very end, so the final live accounting is
     * not short by the objects still sitting in this thread's inbox. */
    drain_inbox(st, false);
    return NULL;
}

/* ------------------------------------------------------------ setup/teardown */

static void thread_state_destroy(atl_thread_state *st)
{
    for (int i = 0; i < ATL_OP__COUNT; i++)
        atl_hist_destroy(st->latency[i]);
    atl_hist_destroy(st->response);
    atl_outliers_destroy(&st->outliers);
    free(st->slots);
    pthread_mutex_destroy(&st->inbox.lock);
}

static bool thread_state_init(atl_thread_state *st,
                              const atl_workload_config *cfg,
                              atl_sizedist *dist,
                              atl_thread_state *all,
                              uint32_t index,
                              volatile int *stop)
{
    memset(st, 0, sizeof(*st));
    st->index = index;
    st->cfg = cfg;
    st->dist = dist;
    st->all = all;
    st->nthreads = cfg->threads;
    st->stop = stop;

    atl_rng_seed(&st->rng, cfg->seed, index);

    /* Size the slot table from what the workload will actually hold, not from
     * the configured ceiling.
     *
     * The table is resident memory charged against the same limit as the heap
     * under test. Sized at the ceiling it dominated everything else the
     * instrument used: 1,500,000 slots per thread over four threads is 91.6 MB
     * against a 192 MB live-set target, while the workload's mean object size
     * meant only about 38,000 objects were ever live across all threads -- the
     * table was 150 times larger than it needed to be, and the memory limit
     * was mostly constraining it.
     *
     * The expected object count is the thread's share of the live-set target
     * divided by the mean draw from the size distribution. Four times that
     * leaves generous headroom for the distribution's upper tail, and the
     * configured ceiling still applies as an upper bound. */
    uint32_t needed = cfg->max_live_objects;
    double mean_size = atl_sizedist_expected_size(dist);
    if (mean_size >= 1.0) {
        double per_thread = (double)cfg->live_target_bytes / (double)cfg->threads;
        double expected = per_thread / mean_size;
        double with_headroom = expected * 4.0;
        if (with_headroom < 1024.0)
            with_headroom = 1024.0;
        if (with_headroom < (double)needed)
            needed = (uint32_t)with_headroom;
    }

    st->nslots = needed;
    st->slots = calloc(st->nslots, sizeof(atl_slot));
    if (!st->slots)
        return false;

    for (int i = 0; i < ATL_OP__COUNT; i++) {
        st->latency[i] = atl_hist_create(ATL_LAT_MIN, ATL_LAT_MAX, ATL_LAT_SIGFIGS);
        if (!st->latency[i])
            return false;
    }
    st->response = atl_hist_create(ATL_LAT_MIN, ATL_LAT_MAX, ATL_LAT_SIGFIGS);
    if (!st->response)
        return false;

    if (!atl_outliers_init(&st->outliers, cfg->outlier_capacity,
                           cfg->outlier_threshold_ns))
        return false;

    if (pthread_mutex_init(&st->inbox.lock, NULL) != 0)
        return false;

    return true;
}

static void free_remaining(atl_thread_state *st)
{
    for (uint32_t i = 0; i < st->live_objects; i++)
        free(st->slots[i].ptr);
    st->live_objects = 0;

    atl_slot batch[64];
    uint32_t n;
    while ((n = handoff_drain(&st->inbox, batch, 64)) > 0)
        for (uint32_t i = 0; i < n; i++)
            free(batch[i].ptr);
}

void atl_workload_result_destroy(atl_workload_result *r)
{
    for (int i = 0; i < ATL_OP__COUNT; i++) {
        atl_hist_destroy(r->latency[i]);
        r->latency[i] = NULL;
    }
    atl_hist_destroy(r->response);
    r->response = NULL;
    atl_outliers_destroy(&r->outliers);
}

bool atl_workload_run(const atl_workload_config *cfg,
                      atl_sizedist *dist,
                      atl_workload_result *out,
                      char *errbuf,
                      size_t errlen)
{
    memset(out, 0, sizeof(*out));

    if (!atl_workload_config_validate(cfg, errbuf, errlen))
        return false;

    atl_thread_state *states = calloc(cfg->threads, sizeof(atl_thread_state));
    pthread_t *tids = calloc(cfg->threads, sizeof(pthread_t));
    if (!states || !tids) {
        snprintf(errbuf, errlen, "out of memory allocating thread state");
        free(states);
        free(tids);
        return false;
    }

    volatile int stop = 0;
    bool ok = true;
    uint32_t created = 0;

    for (uint32_t i = 0; i < cfg->threads; i++) {
        if (!thread_state_init(&states[i], cfg, dist, states, i, &stop)) {
            snprintf(errbuf, errlen, "failed to set up thread %u", i);
            ok = false;
            break;
        }
    }

    for (int i = 0; i < ATL_OP__COUNT && ok; i++) {
        out->latency[i] = atl_hist_create(ATL_LAT_MIN, ATL_LAT_MAX, ATL_LAT_SIGFIGS);
        if (!out->latency[i]) {
            snprintf(errbuf, errlen, "failed to allocate result histograms");
            ok = false;
        }
    }
    if (ok) {
        out->response = atl_hist_create(ATL_LAT_MIN, ATL_LAT_MAX, ATL_LAT_SIGFIGS);
        if (!out->response) {
            snprintf(errbuf, errlen, "failed to allocate response histogram");
            ok = false;
        }
    }
    /* The merged outlier buffer is deliberately NOT allocated here.
     *
     * Sizing it at capacity x threads up front doubles the instrumentation's
     * resident footprint for memory that is almost never used: a run captures
     * a few hundred outliers, not the hundreds of thousands the capacity
     * allows. Measured on this workload, the two buffers together came to
     * 158.7 MB against a 192 MB live set -- so the memory limit under test was
     * mostly constraining the instrument rather than the heap.
     *
     * It is allocated after the threads have finished, at exactly the number
     * of events they actually captured. */

    /* Page-return counters are a delta across the measured phase alone.
     *
     * Process totals would include the start-up probe's own map and unmap,
     * everything the preconditioner did, and the harness's own buffer
     * allocations -- so glibc, which the interposer cannot see at all, showed
     * one mmap and one munmap and was credited with managing pages purely
     * because the instrument had allocated something. The snapshot is taken
     * immediately before the worker threads start and read immediately after
     * they join, so only what the allocator did while being measured counts. */
    atl_preload_counters preload_before;
    memset(&preload_before, 0, sizeof(preload_before));

    atl_ns t_start = 0;
    if (ok) {
        if (atl_preload_process_counters)
            atl_preload_process_counters(&preload_before);
        t_start = atl_now_ns();
        for (uint32_t i = 0; i < cfg->threads; i++) {
            if (pthread_create(&tids[i], NULL, thread_main, &states[i]) != 0) {
                snprintf(errbuf, errlen, "failed to create thread %u: %s",
                         i, strerror(errno));
                ok = false;
                break;
            }
            created++;
        }
    }

    if (!ok)
        stop = 1;

    for (uint32_t i = 0; i < created; i++)
        pthread_join(tids[i], NULL);

    if (ok) {
        out->elapsed_ns = atl_now_ns() - t_start;

        /* Read the page-return counters here, before the merged outlier
         * buffer is allocated: that allocation is the instrument's, not the
         * workload's, and under glibc it is large enough to become an mmap. */
        if (atl_preload_process_counters) {
            atl_preload_counters totals;
            atl_preload_process_counters(&totals);
#define ATL_PRELOAD_DELTA(field)     ((totals.field >= preload_before.field)         ? totals.field - preload_before.field : 0)
            out->mmap_calls = ATL_PRELOAD_DELTA(mmap_calls);
            out->munmap_calls = ATL_PRELOAD_DELTA(munmap_calls);
            out->madvise_calls = ATL_PRELOAD_DELTA(madvise_calls);
            out->madvise_dontneed_calls = ATL_PRELOAD_DELTA(madvise_dontneed_calls);
#undef ATL_PRELOAD_DELTA
        }

        /* Size the merged buffer to what was actually captured. */
        uint64_t captured = 0;
        for (uint32_t i = 0; i < cfg->threads; i++)
            captured += states[i].outliers.count;
        if (captured > UINT32_MAX)
            captured = UINT32_MAX;
        if (!atl_outliers_init(&out->outliers, (uint32_t)captured,
                               cfg->outlier_threshold_ns)) {
            snprintf(errbuf, errlen, "failed to allocate merged outlier buffer");
            ok = false;
        }

        /* What the instrumentation itself cost, so the report can state it
         * rather than leave a reader to wonder how much of the measured
         * footprint was the measuring. */
        out->instrumentation_bytes =
            (uint64_t)cfg->outlier_capacity * cfg->threads * sizeof(atl_outlier)
            + captured * sizeof(atl_outlier);
        for (uint32_t i = 0; i < cfg->threads; i++) {
            for (int o = 0; o < ATL_OP__COUNT; o++)
                if (states[i].latency[o])
                    out->instrumentation_bytes +=
                        (uint64_t)states[i].latency[o]->counts_len * sizeof(uint64_t);
            out->instrumentation_bytes +=
                (uint64_t)states[i].nslots * sizeof(atl_slot);
        }
    }

    if (ok) {
        for (uint32_t i = 0; i < cfg->threads; i++) {
            atl_thread_state *st = &states[i];
            for (int o = 0; o < ATL_OP__COUNT; o++) {
                atl_hist_add(out->latency[o], st->latency[o]);
                out->ops[o] += st->ops[o];
            }
            atl_hist_add(out->response, st->response);

            out->ops_total += st->ops_total;
            out->bytes_allocated += st->bytes_allocated;
            out->bytes_freed += st->bytes_freed;
            out->cross_thread_frees += st->cross_thread_frees;
            out->handoff_queue_full += st->handoff_queue_full;
            out->handoff_contended += st->handoff_contended;
            out->allocation_failures += st->allocation_failures;
            out->peak_live_bytes += st->peak_live_bytes;
            out->peak_live_objects += st->peak_live_objects;
            out->final_live_bytes += st->live_bytes;

            for (uint32_t k = 0; k < st->outliers.count; k++)
                atl_outliers_record(&out->outliers, &st->outliers.items[k]);
            out->outliers.dropped += st->outliers.dropped;
        }

        out->preload_available = atl_preload_available();
        out->preload_wired = out->preload_available && atl_preload_probe_wired();
    }

    for (uint32_t i = 0; i < cfg->threads; i++) {
        free_remaining(&states[i]);
        thread_state_destroy(&states[i]);
    }
    free(states);
    free(tids);

    if (!ok)
        atl_workload_result_destroy(out);

    return ok;
}
