/* Integration test for the page-return interposer.
 *
 * This binary is run twice by CTest: once plainly, and once with the
 * interposer preloaded. The expectations differ, and both matter.
 *
 * Without the interposer the harness must still run. Its weak symbols resolve
 * to NULL and page-return attribution is simply unavailable for that run. The
 * failure mode this guards against is the harness reporting zeroes instead,
 * which would read as "the allocator never returned any pages" -- a factual
 * claim, and a false one.
 *
 * With it preloaded the counters must actually move, and move by the right
 * amount, for syscalls this test issues itself. Issuing them directly rather
 * than hoping the allocator does is what makes the assertion exact: this test
 * knows it called madvise(MADV_DONTNEED) exactly once.
 *
 * Which mode is expected is passed as argv[1], so one binary covers both.
 */
#include "atl_test.h"
#include "atl/preload_api.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void test_absent(void)
{
    ATL_TEST_CASE("without the interposer, attribution reports itself unavailable");
    ATL_CHECK_MSG(!atl_preload_available(),
                  "the interposer appears loaded but this run expected it absent");
    ATL_CHECK(atl_preload_thread_counters == NULL);
    ATL_CHECK(atl_preload_process_counters == NULL);
    ATL_CHECK(atl_preload_version == NULL);
}

static void test_present(void)
{
    ATL_TEST_CASE("with the interposer, the harness can see it");
    ATL_CHECK_MSG(atl_preload_available(),
                  "the interposer was expected but is not loaded");
    if (!atl_preload_available())
        return;

    ATL_CHECK(atl_preload_version != NULL);
    if (atl_preload_version)
        fprintf(stderr, "    (interposer: %s)\n", atl_preload_version());

    const atl_preload_counters *c = atl_preload_thread_counters();
    ATL_CHECK(c != NULL);
    if (!c)
        return;

    ATL_TEST_CASE("mmap, madvise and munmap are each counted exactly once");
    const size_t len = 4u << 20;

    atl_preload_counters before = *c;

    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ATL_CHECK(p != MAP_FAILED);
    if (p == MAP_FAILED)
        return;

    atl_preload_counters after_mmap = *c;
    ATL_CHECK_EQ_U64(after_mmap.mmap_calls - before.mmap_calls, 1);
    ATL_CHECK_EQ_U64(after_mmap.mmap_bytes - before.mmap_bytes, len);

    /* Touch the pages so the release has something to release. */
    memset(p, 1, len);

    int rc = madvise(p, len, MADV_DONTNEED);
    ATL_CHECK_EQ_U64(rc, 0);

    atl_preload_counters after_madvise = *c;
    ATL_CHECK_EQ_U64(after_madvise.madvise_calls - after_mmap.madvise_calls, 1);
    ATL_CHECK_EQ_U64(after_madvise.madvise_dontneed_calls
                     - after_mmap.madvise_dontneed_calls, 1);
    ATL_CHECK_EQ_U64(after_madvise.madvise_bytes - after_mmap.madvise_bytes, len);

    /* MADV_FREE is counted separately because it costs something different:
     * it marks pages reclaimable rather than dropping them, so the fault on
     * next touch may never happen. Which of the two an allocator uses is one
     * of the configuration differences the experiment is built to expose. */
#ifdef MADV_FREE
    memset(p, 2, len);
    if (madvise(p, len, MADV_FREE) == 0) {
        atl_preload_counters after_free = *c;
        ATL_CHECK_EQ_U64(after_free.madvise_free_calls
                         - after_madvise.madvise_free_calls, 1);
        ATL_CHECK_EQ_U64(after_free.madvise_dontneed_calls
                         - after_madvise.madvise_dontneed_calls, 0);
    }
#endif

    atl_preload_counters before_unmap = *c;
    ATL_CHECK_EQ_U64(munmap(p, len), 0);
    atl_preload_counters after_unmap = *c;
    ATL_CHECK_EQ_U64(after_unmap.munmap_calls - before_unmap.munmap_calls, 1);
    ATL_CHECK_EQ_U64(after_unmap.munmap_bytes - before_unmap.munmap_bytes, len);

    ATL_TEST_CASE("process totals are at least as large as this thread's");
    atl_preload_counters totals;
    atl_preload_process_counters(&totals);
    ATL_CHECK(totals.mmap_calls >= c->mmap_calls);
    ATL_CHECK(totals.munmap_calls >= c->munmap_calls);
    ATL_CHECK(totals.madvise_calls >= c->madvise_calls);
    /* The process has done at least the work this thread has, and more: the
     * C library maps its own arenas at start-up. */
    ATL_CHECK_MSG(totals.mmap_calls > 0, "process mmap total is zero");

    fprintf(stderr, "    (process totals: mmap=%llu munmap=%llu "
                    "madvise=%llu dontneed=%llu)\n",
            (unsigned long long)totals.mmap_calls,
            (unsigned long long)totals.munmap_calls,
            (unsigned long long)totals.madvise_calls,
            (unsigned long long)totals.madvise_dontneed_calls);
}

/* Whether the allocator in force routes its page management through the
 * interposable libc symbols.
 *
 * This is NOT a property of the harness, it is a property of the allocator,
 * and the two cases are both legitimate:
 *
 *   - jemalloc, tcmalloc and mimalloc are separate shared objects. Their calls
 *     to mmap, munmap and madvise go through the PLT and are interposed, so
 *     page-return attribution is exact and per call.
 *
 *   - glibc's built-in malloc calls mmap through an internal hidden alias that
 *     symbol interposition cannot reach. Verified on this platform: a 64 MB
 *     allocation moves mallinfo2().hblks from 0 to 1 and hblkhd to 67112960
 *     bytes -- so the mapping definitely happened -- while the interposer
 *     records zero mmap calls.
 *
 * The harness must therefore not report zero page returns for glibc as though
 * that were a measurement. It probes at start-up, exactly as this test does,
 * and records page-return attribution as unavailable when the probe comes back
 * empty. The report states the asymmetry rather than quietly comparing an
 * attributed allocator against an unattributed one.
 */
static void test_allocator_visibility_probe(void)
{
    ATL_TEST_CASE("the probe detects whether this allocator is interposable");
    if (!atl_preload_available())
        return;

    const atl_preload_counters *c = atl_preload_thread_counters();
    atl_preload_counters before = *c;

    /* Far above any allocator's mmap threshold, so a visible allocator must
     * map it rather than serve it from an existing arena. */
    const size_t big = 64u << 20;
    void *p = malloc(big);
    ATL_CHECK(p != NULL);
    if (!p)
        return;
    memset(p, 7, big);
    free(p);

    atl_preload_counters after = *c;
    uint64_t mapped = after.mmap_calls - before.mmap_calls;
    uint64_t released = (after.munmap_calls - before.munmap_calls)
                      + (after.madvise_dontneed_calls - before.madvise_dontneed_calls)
                      + (after.madvise_free_calls - before.madvise_free_calls);

    if (mapped > 0) {
        fprintf(stderr, "    (allocator is interposable: %llu mmap, "
                        "%llu release calls for 64 MB)\n",
                (unsigned long long)mapped, (unsigned long long)released);
        /* If the mapping was seen, the release should be too -- an allocator
         * that maps through the PLT does not unmap around it. */
        ATL_CHECK_MSG(released > 0,
                      "mmap was interposed but the matching release was not, "
                      "which would mean the counters are only half wired up");
    } else {
        fprintf(stderr, "    (allocator is NOT interposable -- page-return "
                        "attribution unavailable for this allocator; "
                        "expected for glibc malloc)\n");
        /* Nothing is asserted here. Invisibility is a property of glibc, not a
         * defect, and failing the suite over it would mean the tests only pass
         * when a non-default allocator happens to be loaded. What must hold is
         * that the counters stay consistent: no releases without maps. */
        ATL_CHECK_MSG(released == 0,
                      "no mmap was interposed but %llu releases were, which "
                      "would mean the counters disagree with each other",
                      (unsigned long long)released);
    }
}

int main(int argc, char **argv)
{
    const char *mode = (argc > 1) ? argv[1] : "present";

    if (strcmp(mode, "absent") == 0) {
        test_absent();
        return atl_test_report("test_preload[absent]");
    }

    test_present();
    test_allocator_visibility_probe();
    return atl_test_report("test_preload[present]");
}
