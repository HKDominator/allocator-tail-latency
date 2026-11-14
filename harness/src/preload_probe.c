/* Start-up probe: is the interposition mechanism wired up this run?
 *
 * See the comment on atl_preload_probe_wired in preload_api.h for why "the
 * mechanism is wired up" and "this allocator is visible to it" are different
 * questions that must not be answered by the same test.
 *
 * The probe runs once, before any measurement, and costs one map and one
 * unmap.
 */
#define _GNU_SOURCE
#include "atl/preload_api.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

bool atl_preload_probe_wired(void)
{
    if (!atl_preload_available())
        return false;

    const atl_preload_counters *c = atl_preload_thread_counters();
    if (!c)
        return false;

    const uint64_t mmap_before = c->mmap_calls;
    const uint64_t munmap_before = c->munmap_calls;

    /* Map and unmap directly, NOT through malloc.
     *
     * The first version of this probe allocated 64 MB and asked whether that
     * caused an mmap. It does not, for most allocators: jemalloc and mimalloc
     * map large regions up front and serve a 64 MB request out of address
     * space they already hold, so the probe saw nothing and the harness
     * concluded that interposition did not work for them. It was about to
     * report page-return attribution as unavailable for the very allocators
     * where it works best -- jemalloc issues hundreds of MADV_DONTNEED calls
     * per run and every one of them was being counted correctly.
     *
     * The question this probe should answer is narrower and has a definite
     * answer: is the interposition mechanism wired up at all? A direct mmap
     * must be seen, whatever any allocator does. Whether a particular
     * allocator routes its page management through libc is then a measurement
     * made over the whole run, not a capability tested in advance. */
    const size_t probe_size = 1u << 20;
    void *p = mmap(NULL, probe_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return false;

    munmap(p, probe_size);

    return c->mmap_calls > mmap_before && c->munmap_calls > munmap_before;
}
