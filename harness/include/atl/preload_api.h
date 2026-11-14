/* Interface between the harness and the LD_PRELOAD interposer.
 *
 * Mechanism 2 of the attribution model is "the allocator returned pages to the
 * kernel during this call". There is no counter for that anywhere in procfs:
 * madvise(MADV_DONTNEED) and munmap are things the allocator does, and from
 * outside the process they are invisible without tracing.
 *
 * The interposer sits in front of mmap, munmap and madvise and counts them per
 * thread. The harness reads those counters immediately either side of a timed
 * call. Because they are plain thread-local integers, reading them costs a
 * couple of nanoseconds, so unlike the procfs fault counters they can be
 * sampled around *every* operation and the resulting deltas are exact rather
 * than windowed.
 *
 * The harness must run with or without the interposer. The symbols below are
 * weak: when the library is not preloaded they resolve to NULL and the harness
 * records that page-return attribution was unavailable for that run, instead
 * of failing to start or, worse, reporting zeroes that look like "the
 * allocator never returned any pages".
 */
#ifndef ATL_PRELOAD_API_H
#define ATL_PRELOAD_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t mmap_calls;
    uint64_t munmap_calls;
    uint64_t madvise_calls;
    uint64_t madvise_dontneed_calls;   /* the page-return case specifically  */
    uint64_t madvise_free_calls;       /* MADV_FREE: lazier, different cost  */
    uint64_t mmap_bytes;
    uint64_t munmap_bytes;
    uint64_t madvise_bytes;
} atl_preload_counters;

/* Defined by the interposer. Weak here so the harness links and runs without
 * it. Returns the calling thread's counters, or NULL when not preloaded. */
extern const atl_preload_counters *atl_preload_thread_counters(void)
    __attribute__((weak));

/* Process-wide totals, for the run summary. */
extern void atl_preload_process_counters(atl_preload_counters *out)
    __attribute__((weak));

/* Version string of the interposer, for the run record. */
extern const char *atl_preload_version(void) __attribute__((weak));

static inline bool atl_preload_available(void)
{
    return atl_preload_thread_counters != NULL;
}

/* Whether the allocator currently in force actually routes its page
 * management through the interposed symbols.
 *
 * Being loaded is not the same as being effective. Allocators that ship as
 * separate shared objects -- jemalloc, tcmalloc, mimalloc -- call mmap,
 * munmap and madvise through the PLT, so the interposer sees every one of
 * them and page-return attribution is exact and per call. glibc's built-in
 * malloc calls mmap through an internal hidden alias that symbol
 * interposition cannot reach, so it sees none.
 *
 * Verified on this platform: a 64 MB allocation under glibc moves
 * mallinfo2().hblks from 0 to 1 and hblkhd to 67112960 bytes -- the mapping
 * certainly happened -- while the interposer records zero mmap calls.
 *
 * Reporting zero page returns in that case would be a false measurement
 * rather than a missing one, so the harness probes once at start-up with a
 * large allocation and records the answer. The report states the asymmetry
 * instead of silently comparing an attributed allocator against an
 * unattributed one. */
bool atl_preload_probe_effective(void);

#endif /* ATL_PRELOAD_API_H */
