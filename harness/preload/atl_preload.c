/* Page-return interposer.
 *
 * Mechanism 2 of the attribution model is "the allocator gave pages back to
 * the kernel during this call". Nothing in procfs reports that: madvise and
 * munmap are things the allocator does to itself, and from outside the process
 * they are invisible without tracing. The original plan used eBPF; this kernel
 * has no BTF and no bpftrace, so the events are counted here instead, by
 * sitting in front of the three syscalls that matter.
 *
 * Why this is a reasonable substitute rather than a compromise:
 *
 *   - It is exact. The counters are plain thread-local integers, so the
 *     harness reads them immediately either side of a timed call for a couple
 *     of nanoseconds. A tracepoint-based approach would give the same events
 *     with more overhead and a correlation step.
 *   - It is per thread. A process-wide counter could not tell which thread's
 *     allocation coincided with which release.
 *   - It costs the measured path almost nothing: a load, an add and a store on
 *     a thread-local, on syscalls that already cost microseconds.
 *
 * What it cannot do, stated plainly because the report has to: it sees only
 * what the allocator routes through libc. An allocator issuing raw syscalls
 * would be invisible here. All four allocators under test use the libc
 * wrappers, and the harness-validation run checks the counts against strace
 * totals to confirm that.
 *
 * Interposition is by symbol, resolved through dlsym(RTLD_NEXT). This file
 * deliberately does NOT interpose malloc: the allocator under test is selected
 * by preloading its own library, and adding a second layer in front of it
 * would put this code on the hot path it is supposed to be measuring.
 */
#define _GNU_SOURCE

#include "atl/preload_api.h"

#include <dlfcn.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define ATL_PRELOAD_VERSION "atl-preload 1.0"

/* Per-thread counters. Thread-local storage, so reading them needs no lock and
 * no atomic, which is what makes per-operation sampling affordable. */
static __thread atl_preload_counters tls_counters;

/* Process-wide totals for the run summary. Relaxed atomics: these syscalls are
 * rare -- an allocator making an mmap call per allocation would be pathological
 * -- so the contended increment is irrelevant, and no ordering is needed
 * because nothing is published through them. */
static atomic_ullong g_mmap_calls;
static atomic_ullong g_munmap_calls;
static atomic_ullong g_madvise_calls;
static atomic_ullong g_madvise_dontneed;
static atomic_ullong g_madvise_free;
static atomic_ullong g_mmap_bytes;
static atomic_ullong g_munmap_bytes;
static atomic_ullong g_madvise_bytes;

typedef void *(*mmap_fn)(void *, size_t, int, int, int, off_t);
typedef int (*munmap_fn)(void *, size_t);
typedef int (*madvise_fn)(void *, size_t, int);

static mmap_fn real_mmap;
static munmap_fn real_munmap;
static madvise_fn real_madvise;

/* Resolving the real symbols can itself allocate, because dlsym may. That is
 * safe here precisely because malloc is NOT interposed: dlsym's allocation goes
 * straight to the allocator under test and cannot recurse back into this file.
 * The flag guards against the initialiser running twice on concurrent first
 * calls, which would be harmless but wasteful. */
static atomic_int initialised;

static void resolve_symbols(void)
{
    if (atomic_load_explicit(&initialised, memory_order_acquire))
        return;

    mmap_fn m = (mmap_fn)dlsym(RTLD_NEXT, "mmap");
    munmap_fn u = (munmap_fn)dlsym(RTLD_NEXT, "munmap");
    madvise_fn a = (madvise_fn)dlsym(RTLD_NEXT, "madvise");

    real_mmap = m;
    real_munmap = u;
    real_madvise = a;

    atomic_store_explicit(&initialised, 1, memory_order_release);
}

__attribute__((constructor))
static void atl_preload_init(void)
{
    /* Resolving at load time rather than on first call keeps the first timed
     * allocation of a run from paying for a dlsym, which would otherwise show
     * up as a spurious outlier in the very first samples. */
    resolve_symbols();
}

/* ------------------------------------------------------------- interposers */

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    if (!real_mmap)
        resolve_symbols();

    tls_counters.mmap_calls++;
    tls_counters.mmap_bytes += length;
    atomic_fetch_add_explicit(&g_mmap_calls, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_mmap_bytes, length, memory_order_relaxed);

    return real_mmap(addr, length, prot, flags, fd, offset);
}

int munmap(void *addr, size_t length)
{
    if (!real_munmap)
        resolve_symbols();

    tls_counters.munmap_calls++;
    tls_counters.munmap_bytes += length;
    atomic_fetch_add_explicit(&g_munmap_calls, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_munmap_bytes, length, memory_order_relaxed);

    return real_munmap(addr, length);
}

int madvise(void *addr, size_t length, int advice)
{
    if (!real_madvise)
        resolve_symbols();

    tls_counters.madvise_calls++;
    tls_counters.madvise_bytes += length;
    atomic_fetch_add_explicit(&g_madvise_calls, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_madvise_bytes, length, memory_order_relaxed);

    /* The two advices are counted apart because they cost different things.
     * MADV_DONTNEED unmaps the pages immediately and the next touch takes a
     * fault; MADV_FREE marks them reclaimable and the kernel may never
     * actually take them, so the cost is deferred and often never paid. An
     * allocator's choice between them is one of the configuration differences
     * the experiment is designed to expose. */
    if (advice == MADV_DONTNEED) {
        tls_counters.madvise_dontneed_calls++;
        atomic_fetch_add_explicit(&g_madvise_dontneed, 1, memory_order_relaxed);
    }
#ifdef MADV_FREE
    else if (advice == MADV_FREE) {
        tls_counters.madvise_free_calls++;
        atomic_fetch_add_explicit(&g_madvise_free, 1, memory_order_relaxed);
    }
#endif

    return real_madvise(addr, length, advice);
}

/* ------------------------------------------------------- harness-facing API */

const atl_preload_counters *atl_preload_thread_counters(void)
{
    return &tls_counters;
}

void atl_preload_process_counters(atl_preload_counters *out)
{
    memset(out, 0, sizeof(*out));
    out->mmap_calls = atomic_load_explicit(&g_mmap_calls, memory_order_relaxed);
    out->munmap_calls = atomic_load_explicit(&g_munmap_calls, memory_order_relaxed);
    out->madvise_calls = atomic_load_explicit(&g_madvise_calls, memory_order_relaxed);
    out->madvise_dontneed_calls =
        atomic_load_explicit(&g_madvise_dontneed, memory_order_relaxed);
    out->madvise_free_calls =
        atomic_load_explicit(&g_madvise_free, memory_order_relaxed);
    out->mmap_bytes = atomic_load_explicit(&g_mmap_bytes, memory_order_relaxed);
    out->munmap_bytes = atomic_load_explicit(&g_munmap_bytes, memory_order_relaxed);
    out->madvise_bytes = atomic_load_explicit(&g_madvise_bytes, memory_order_relaxed);
}

const char *atl_preload_version(void)
{
    return ATL_PRELOAD_VERSION;
}
