/* Start-up probe: is page-return attribution actually available this run?
 *
 * See the comment on atl_preload_probe_effective in preload_api.h for why
 * "the interposer is loaded" and "the interposer can see this allocator" are
 * different questions.
 *
 * The probe runs once, before any measurement, and its cost is irrelevant --
 * one large allocation and free during setup.
 */
#define _GNU_SOURCE
#include "atl/preload_api.h"

#include <stdlib.h>
#include <string.h>

bool atl_preload_probe_effective(void)
{
    if (!atl_preload_available())
        return false;

    const atl_preload_counters *c = atl_preload_thread_counters();
    if (!c)
        return false;

    const uint64_t before = c->mmap_calls;

    /* 64 MB is far above the mmap threshold of every allocator under test, so
     * an allocator whose mappings are visible must produce at least one mmap
     * here. Touching the memory makes sure the mapping is really established
     * rather than deferred. */
    const size_t probe_size = 64u << 20;
    void *p = malloc(probe_size);
    if (!p)
        return false;

    memset(p, 0xA5, probe_size);
    free(p);

    return c->mmap_calls > before;
}
