/* Tests for cgroup discovery and reading.
 *
 * The parsers are tested against captured fixtures from all three layouts this
 * code has to survive: a pure cgroup v2 system, a pure v1 system, and the
 * hybrid layout this project's development machine actually boots with, where
 * both hierarchies are mounted at once and only one of them carries a usable
 * memory controller.
 *
 * The hybrid case is the one worth testing hardest. /proc/self/cgroup there
 * contains a v2 line AND a v1 memory line, so code that takes the first line
 * it recognises picks whichever happens to come first and then reads a limit
 * that is not the one in force. A run reporting a limit that was never applied
 * is worse than a failed run, because the numbers look valid.
 */
#include "atl_test.h"
#include "atl/cgroup.h"

/* ------------------------------------------------------------- fixtures -- */

static const char *PROC_CGROUP_V2_ONLY =
    "0::/user.slice/user-1000.slice/user@1000.service/app.slice/run-abc.scope\n";

static const char *PROC_CGROUP_V1_ONLY =
    "11:devices:/user.slice\n"
    "10:memory:/user.slice/atl-run\n"
    "9:cpuset:/\n"
    "8:cpu,cpuacct:/user.slice\n";

/* The hybrid layout: a v2 line plus a separate v1 memory line. */
static const char *PROC_CGROUP_HYBRID =
    "28:misc:/\n"
    "12:memory:/user.slice/v1-path\n"
    "5:cpu,cpuacct:/user.slice\n"
    "1:name=systemd:/user.slice/session-3.scope\n"
    "0::/user.slice/v2-path\n";

/* A controller list where naive substring matching would go wrong. */
static const char *PROC_CGROUP_TRICKY =
    "9:memory_foo:/wrong/one\n"
    "8:cpu,memory,pids:/right/one\n";

static const char *MEMORY_STAT_V2 =
    "anon 1073741824\n"
    "file 16777216\n"
    "kernel 8388608\n"
    "slab 4194304\n"
    "file_mapped 1048576\n"
    "file_dirty 0\n"
    "anon_thp 536870912\n"
    "pgfault 2345678\n"
    "pgmajfault 12\n"
    "pgrefill 90000\n"
    "pgscan 150000\n"
    "pgsteal 140000\n"
    "pgscan_kswapd 50000\n"
    "pgscan_direct 100000\n"
    "pgsteal_kswapd 45000\n"
    "pgsteal_direct 95000\n";

static const char *MEMORY_STAT_V1 =
    "cache 16777216\n"
    "rss 1073741824\n"
    "rss_huge 0\n"
    "pgpgin 100000\n"
    "pgpgout 90000\n"
    "pgfault 2345678\n"
    "pgmajfault 12\n"
    "total_cache 16777216\n"
    "total_rss 1073741824\n"
    "total_pgfault 2345678\n"
    "total_pgmajfault 12\n";

static const char *MEMORY_EVENTS =
    "low 0\n"
    "high 1234\n"
    "max 56\n"
    "oom 0\n"
    "oom_kill 0\n";

/* ------------------------------------------------------------------ tests */

static void test_value_parse(void)
{
    ATL_TEST_CASE("cgroup value files parse, including the word max");
    uint64_t v = 0;
    ATL_CHECK(atl_cgroup_value_parse("1073741824\n", &v));
    ATL_CHECK_EQ_U64(v, 1073741824ULL);

    ATL_CHECK(atl_cgroup_value_parse("max\n", &v));
    ATL_CHECK_EQ_U64(v, ATL_CGROUP_UNLIMITED);

    ATL_CHECK(atl_cgroup_value_parse("  42  ", &v));
    ATL_CHECK_EQ_U64(v, 42);

    ATL_CHECK(!atl_cgroup_value_parse("", &v));
    ATL_CHECK(!atl_cgroup_value_parse("not-a-number\n", &v));
    ATL_CHECK(!atl_cgroup_value_parse(NULL, &v));
}

static void test_proc_cgroup_v2(void)
{
    ATL_TEST_CASE("a v2-only system yields the unified path");
    char rel[512];
    ATL_CHECK(atl_cgroup_proc_parse(PROC_CGROUP_V2_ONLY, ATL_CGROUP_V2,
                                    rel, sizeof(rel)));
    ATL_CHECK_MSG(strcmp(rel, "/user.slice/user-1000.slice/user@1000.service"
                              "/app.slice/run-abc.scope") == 0,
                  "got \"%s\"", rel);

    ATL_TEST_CASE("asking a v2-only system for a v1 memory path finds nothing");
    ATL_CHECK(!atl_cgroup_proc_parse(PROC_CGROUP_V2_ONLY, ATL_CGROUP_V1,
                                     rel, sizeof(rel)));
}

static void test_proc_cgroup_v1(void)
{
    ATL_TEST_CASE("a v1 system yields the memory controller path");
    char rel[512];
    ATL_CHECK(atl_cgroup_proc_parse(PROC_CGROUP_V1_ONLY, ATL_CGROUP_V1,
                                    rel, sizeof(rel)));
    ATL_CHECK_MSG(strcmp(rel, "/user.slice/atl-run") == 0, "got \"%s\"", rel);

    ATL_TEST_CASE("a v1 system has no unified line");
    ATL_CHECK(!atl_cgroup_proc_parse(PROC_CGROUP_V1_ONLY, ATL_CGROUP_V2,
                                     rel, sizeof(rel)));
}

static void test_proc_cgroup_hybrid(void)
{
    ATL_TEST_CASE("on a hybrid system each version resolves to its own path");
    char rel[512];

    ATL_CHECK(atl_cgroup_proc_parse(PROC_CGROUP_HYBRID, ATL_CGROUP_V2,
                                    rel, sizeof(rel)));
    ATL_CHECK_MSG(strcmp(rel, "/user.slice/v2-path") == 0,
                  "v2 lookup returned \"%s\" -- picking the wrong hierarchy "
                  "would report a limit that is not in force", rel);

    ATL_CHECK(atl_cgroup_proc_parse(PROC_CGROUP_HYBRID, ATL_CGROUP_V1,
                                    rel, sizeof(rel)));
    ATL_CHECK_MSG(strcmp(rel, "/user.slice/v1-path") == 0,
                  "v1 lookup returned \"%s\"", rel);
}

static void test_controller_matching_is_exact(void)
{
    ATL_TEST_CASE("a controller list is matched element-wise, not by substring");
    char rel[512];
    ATL_CHECK(atl_cgroup_proc_parse(PROC_CGROUP_TRICKY, ATL_CGROUP_V1,
                                    rel, sizeof(rel)));
    /* "memory_foo" contains "memory" as a substring but is a different
     * controller. Matching it would read the wrong hierarchy entirely. */
    ATL_CHECK_MSG(strcmp(rel, "/right/one") == 0,
                  "matched \"%s\" -- substring matching picked memory_foo", rel);
}

static void test_proc_cgroup_malformed(void)
{
    ATL_TEST_CASE("malformed /proc/self/cgroup content is refused");
    char rel[512];
    ATL_CHECK(!atl_cgroup_proc_parse(NULL, ATL_CGROUP_V2, rel, sizeof(rel)));
    ATL_CHECK(!atl_cgroup_proc_parse("", ATL_CGROUP_V2, rel, sizeof(rel)));
    ATL_CHECK(!atl_cgroup_proc_parse("garbage\n", ATL_CGROUP_V2, rel, sizeof(rel)));
    ATL_CHECK(!atl_cgroup_proc_parse("0:\n", ATL_CGROUP_V2, rel, sizeof(rel)));

    ATL_TEST_CASE("a path longer than the buffer is refused, not truncated");
    char small[8];
    ATL_CHECK(!atl_cgroup_proc_parse(PROC_CGROUP_V2_ONLY, ATL_CGROUP_V2,
                                     small, sizeof(small)));
}

static void test_memory_stat_v2(void)
{
    ATL_TEST_CASE("v2 memory.stat gives the cgroup-scoped reclaim counters");
    atl_cgroup_sample s;
    memset(&s, 0, sizeof(s));
    ATL_CHECK(atl_cgroup_stat_parse(MEMORY_STAT_V2, &s));

    ATL_CHECK_EQ_U64(s.anon, 1073741824ULL);
    ATL_CHECK_EQ_U64(s.file, 16777216ULL);
    ATL_CHECK_EQ_U64(s.slab, 4194304ULL);
    ATL_CHECK_EQ_U64(s.pgfault, 2345678ULL);
    ATL_CHECK_EQ_U64(s.pgmajfault, 12);

    /* These four are the point of preferring v2: direct reclaim scoped to this
     * cgroup, with nothing else on the machine contributing noise. */
    ATL_CHECK_EQ_U64(s.pgscan, 150000);
    ATL_CHECK_EQ_U64(s.pgsteal, 140000);
    ATL_CHECK_EQ_U64(s.pgscan_direct, 100000);
    ATL_CHECK_EQ_U64(s.pgsteal_direct, 95000);
    ATL_CHECK_EQ_U64(s.pgscan_kswapd, 50000);
    ATL_CHECK_EQ_U64(s.pgsteal_kswapd, 45000);

    ATL_TEST_CASE("a prefixed key does not satisfy a shorter one");
    /* "file" must come from the "file" line, not from "file_mapped". */
    ATL_CHECK_MSG(s.file != 1048576ULL, "file matched file_mapped");
    /* "anon" must not pick up "anon_thp". */
    ATL_CHECK_MSG(s.anon != 536870912ULL, "anon matched anon_thp");
}

static void test_memory_stat_v1_fallback(void)
{
    ATL_TEST_CASE("v1 memory.stat is read through its own field names");
    atl_cgroup_sample s;
    memset(&s, 0, sizeof(s));
    ATL_CHECK(atl_cgroup_stat_parse(MEMORY_STAT_V1, &s));

    ATL_CHECK_EQ_U64(s.anon, 1073741824ULL);
    ATL_CHECK_EQ_U64(s.file, 16777216ULL);
    ATL_CHECK_EQ_U64(s.pgfault, 2345678ULL);

    /* v1 simply has no direct-reclaim breakdown. Reading zero here is the
     * correct, informative answer -- it is why the report states that a v1
     * fallback run cannot attribute the tail to direct reclaim from cgroup
     * data alone and has to lean on system-wide vmstat instead. */
    ATL_CHECK_EQ_U64(s.pgscan_direct, 0);
    ATL_CHECK_EQ_U64(s.pgsteal_direct, 0);
}

static void test_memory_events(void)
{
    ATL_TEST_CASE("memory.events records that the limit actually bound");
    atl_cgroup_sample s;
    memset(&s, 0, sizeof(s));
    ATL_CHECK(atl_cgroup_events_parse(MEMORY_EVENTS, &s));
    ATL_CHECK(s.events_valid);
    ATL_CHECK_EQ_U64(s.ev_low, 0);
    ATL_CHECK_EQ_U64(s.ev_high, 1234);
    ATL_CHECK_EQ_U64(s.ev_max, 56);
    ATL_CHECK_EQ_U64(s.ev_oom, 0);
    ATL_CHECK_EQ_U64(s.ev_oom_kill, 0);

    ATL_TEST_CASE("oom and oom_kill are told apart");
    atl_cgroup_sample t;
    memset(&t, 0, sizeof(t));
    ATL_CHECK(atl_cgroup_events_parse("oom 7\noom_kill 3\n", &t));
    ATL_CHECK_EQ_U64(t.ev_oom, 7);
    ATL_CHECK_EQ_U64(t.ev_oom_kill, 3);
}

static void test_sample_delta(void)
{
    ATL_TEST_CASE("counters are differenced and gauges are carried forward");
    atl_cgroup_sample before, after, d;
    memset(&before, 0, sizeof(before));
    memset(&after, 0, sizeof(after));
    atl_cgroup_stat_parse(MEMORY_STAT_V2, &before);
    atl_cgroup_stat_parse(MEMORY_STAT_V2, &after);
    before.valid = after.valid = true;
    before.current = 1000;
    after.current = 2000;
    after.pgscan_direct += 777;
    after.ev_max = 5;

    atl_cgroup_sample_delta(&before, &after, &d);
    ATL_CHECK_EQ_U64(d.pgscan_direct, 777);
    ATL_CHECK_EQ_U64(d.ev_max, 5);
    /* current is a gauge: the delta carries the final reading, not a
     * difference, because "the cgroup grew by 1000 bytes" is not what the
     * analysis wants to know. */
    ATL_CHECK_EQ_U64(d.current, 2000);
    ATL_CHECK(d.valid);

    ATL_TEST_CASE("a counter that went backwards saturates rather than wrapping");
    atl_cgroup_sample d2;
    atl_cgroup_sample_delta(&after, &before, &d2);
    ATL_CHECK_EQ_U64(d2.pgscan_direct, 0);
    ATL_CHECK_EQ_U64(d2.ev_max, 0);
}

static void test_live_detection(void)
{
    ATL_TEST_CASE("detection reports this machine's actual configuration");
    atl_cgroup cg;
    bool found = atl_cgroup_detect(&cg);

    fprintf(stderr, "    (cgroup: %s", atl_cgroup_version_name(cg.version));
    if (found) {
        fprintf(stderr, ", path %s", cg.rel_path);
        if (cg.limit_bytes == ATL_CGROUP_UNLIMITED)
            fprintf(stderr, ", limit unlimited");
        else
            fprintf(stderr, ", limit %llu bytes",
                    (unsigned long long)cg.limit_bytes);
        fprintf(stderr, ", pressure %s", cg.has_pressure ? "yes" : "no");
    }
    fprintf(stderr, ")\n");

    /* Detection must never crash or lie, but a machine without cgroups is a
     * legitimate configuration -- CI containers included -- so absence is not
     * a failure. What is asserted is internal consistency. */
    if (found) {
        ATL_CHECK(cg.version != ATL_CGROUP_NONE);
        ATL_CHECK(cg.readable);
        ATL_CHECK(cg.rel_path[0] == '/');
        ATL_CHECK(cg.fs_path[0] == '/');

        atl_cgroup_sample s;
        if (atl_cgroup_sample_read(&cg, &s)) {
            ATL_CHECK(s.valid);
            /* Any live process occupies some memory. */
            ATL_CHECK_MSG(s.current > 0, "cgroup reports zero current usage");
        }
    } else {
        ATL_CHECK_EQ_U64(cg.version, ATL_CGROUP_NONE);
        fprintf(stderr, "    (no readable memory cgroup; "
                        "pressure experiments will be unavailable here)\n");
    }
}

int main(void)
{
    test_value_parse();
    test_proc_cgroup_v2();
    test_proc_cgroup_v1();
    test_proc_cgroup_hybrid();
    test_controller_matching_is_exact();
    test_proc_cgroup_malformed();
    test_memory_stat_v2();
    test_memory_stat_v1_fallback();
    test_memory_events();
    test_sample_delta();
    test_live_detection();
    return atl_test_report("test_cgroup");
}
