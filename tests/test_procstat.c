/* Tests for the procfs readers.
 *
 * These are parser tests against captured fixtures, not tests against this
 * machine's live /proc. That is deliberate: the parsers have to keep working
 * on a kernel whose fields differ from the one they were written on, and a
 * test that reads live /proc would pass or fail for reasons unrelated to the
 * code. The fixtures below are real captures, trimmed.
 *
 * The case that matters most is the /proc/<pid>/stat comm field. A process may
 * be called "(sd-pam)" or "my app (v2)", so splitting the line on whitespace
 * shifts every later field by one and reports a completely different counter
 * as the fault count -- with no error anywhere. That failure would quietly
 * corrupt the attribution results, so it gets several tests.
 *
 * A small number of live checks follow at the end, guarded so that they skip
 * rather than fail where /proc is not what it is on Linux.
 */
#include "atl_test.h"
#include "atl/procstat.h"

#include <unistd.h>

/* ------------------------------------------------------------- fixtures -- */

static const char *STAT_SIMPLE =
    "1234 (atl_harness) R 1200 1234 1200 34816 1234 4194304 "
    "98765 0 12 0 "
    "150 42 0 0 20 0 8 0 123456 1234567 890 18446744073709551615 "
    "93824992233472 93824992245432 140737488347424 0 0 0 0 0 0 0 0 0 17 3\n";

/* The comm field containing spaces and parentheses -- the case that breaks
 * naive parsers. minflt and majflt must still come out as 98765 and 12. */
static const char *STAT_NASTY_COMM =
    "1234 (my app (v2) :) R 1200 1234 1200 34816 1234 4194304 "
    "98765 0 12 0 "
    "150 42 0 0 20 0 8 0 123456 1234567 890\n";

static const char *STATUS_TEXT =
    "Name:\tatl_harness\n"
    "Umask:\t0022\n"
    "State:\tR (running)\n"
    "Tgid:\t1234\n"
    "Pid:\t1234\n"
    "VmPeak:\t 2097152 kB\n"
    "VmSize:\t 2095104 kB\n"
    "VmLck:\t       0 kB\n"
    "VmHWM:\t 1048576 kB\n"
    "VmRSS:\t 1040384 kB\n"
    "RssAnon:\t 1032192 kB\n"
    "RssFile:\t    8192 kB\n"
    "RssShmem:\t       0 kB\n"
    "Threads:\t8\n";

static const char *SMAPS_ROLLUP_TEXT =
    "55a1b2c00000-7ffd12345000 ---p 00000000 00:00 0 [rollup]\n"
    "Rss:             1040384 kB\n"
    "Pss:             1035000 kB\n"
    "Shared_Clean:       4096 kB\n"
    "Shared_Dirty:          0 kB\n"
    "Private_Clean:      4096 kB\n"
    "Private_Dirty:   1032192 kB\n"
    "Referenced:      1040384 kB\n"
    "Anonymous:       1032192 kB\n"
    "AnonHugePages:    204800 kB\n"
    "Swap:                  0 kB\n";

/* Two vmstat shapes: a kernel with aggregate direct-reclaim counters, and an
 * older one that only has them per zone. Both must give the same answer. */
static const char *VMSTAT_AGGREGATE =
    "nr_free_pages 1234567\n"
    "nr_zone_inactive_anon 1000\n"
    "pgfault 987654321\n"
    "pgmajfault 4321\n"
    "pswpin 10\n"
    "pswpout 20\n"
    "pgscan_kswapd 500000\n"
    "pgscan_direct 123456\n"
    "pgscan_direct_throttle 0\n"
    "pgsteal_kswapd 450000\n"
    "pgsteal_direct 98765\n"
    "allocstall 777\n"
    "compact_stall 13\n"
    "thp_fault_alloc 250\n"
    "thp_collapse_alloc 7\n";

static const char *VMSTAT_PER_ZONE =
    "nr_free_pages 1234567\n"
    "pgfault 987654321\n"
    "pgmajfault 4321\n"
    "pgscan_kswapd_dma 1000\n"
    "pgscan_kswapd_normal 499000\n"
    "pgscan_direct_dma 456\n"
    "pgscan_direct_normal 123000\n"
    "pgsteal_direct_dma 765\n"
    "pgsteal_direct_normal 98000\n"
    "allocstall_dma 77\n"
    "allocstall_normal 700\n";

static const char *PSI_TEXT =
    "some avg10=12.34 avg60=5.67 avg300=1.23 total=987654321\n"
    "full avg10=3.21 avg60=1.11 avg300=0.42 total=123456789\n";

/* ------------------------------------------------------------------ tests */

static void test_stat_parse(void)
{
    ATL_TEST_CASE("fault counters come out of a plain stat line");
    atl_faults f;
    ATL_CHECK(atl_faults_parse(STAT_SIMPLE, &f));
    ATL_CHECK(f.valid);
    ATL_CHECK_EQ_U64(f.minflt, 98765);
    ATL_CHECK_EQ_U64(f.majflt, 12);

    ATL_TEST_CASE("a comm field with spaces and parentheses does not shift the fields");
    atl_faults g;
    ATL_CHECK(atl_faults_parse(STAT_NASTY_COMM, &g));
    ATL_CHECK_EQ_U64(g.minflt, 98765);
    ATL_CHECK_EQ_U64(g.majflt, 12);

    ATL_TEST_CASE("malformed stat lines are refused rather than half-parsed");
    atl_faults h;
    ATL_CHECK(!atl_faults_parse(NULL, &h));
    ATL_CHECK(!atl_faults_parse("", &h));
    ATL_CHECK(!atl_faults_parse("1234 no-paren R 1 2 3", &h));
    ATL_CHECK(!atl_faults_parse("1234 (short) R 1 2", &h));
    ATL_CHECK(!h.valid);
}

static void test_status_parse(void)
{
    ATL_TEST_CASE("resident footprint fields are read from status");
    atl_memstat m;
    ATL_CHECK(atl_memstat_parse(STATUS_TEXT, &m));
    ATL_CHECK(m.valid);
    ATL_CHECK_EQ_U64(m.vm_size_kb, 2095104);
    ATL_CHECK_EQ_U64(m.vm_rss_kb, 1040384);
    ATL_CHECK_EQ_U64(m.vm_hwm_kb, 1048576);
    ATL_CHECK_EQ_U64(m.rss_anon_kb, 1032192);
    ATL_CHECK_EQ_U64(m.rss_file_kb, 8192);

    ATL_TEST_CASE("a prefix match does not capture the wrong field");
    /* "VmRSS" must not be satisfied by "VmRSSFoo", and "RssAnon" must not be
     * found by searching for "Rss". */
    atl_memstat m2;
    ATL_CHECK(!atl_memstat_parse("RssAnon:\t 999 kB\n", &m2));
    ATL_CHECK(!atl_memstat_parse("Name:\tx\n", &m2));

    ATL_TEST_CASE("a kernel without RssAnon still yields RSS");
    atl_memstat m3;
    ATL_CHECK(atl_memstat_parse("VmSize:\t 100 kB\nVmRSS:\t  50 kB\n", &m3));
    ATL_CHECK_EQ_U64(m3.vm_rss_kb, 50);
    ATL_CHECK_EQ_U64(m3.rss_anon_kb, 0);
}

static void test_smaps_rollup_parse(void)
{
    ATL_TEST_CASE("smaps_rollup gives the anonymous and huge-page shares");
    atl_smaps_rollup s;
    ATL_CHECK(atl_smaps_rollup_parse(SMAPS_ROLLUP_TEXT, &s));
    ATL_CHECK(s.valid);
    ATL_CHECK_EQ_U64(s.rss_kb, 1040384);
    ATL_CHECK_EQ_U64(s.pss_kb, 1035000);
    ATL_CHECK_EQ_U64(s.anonymous_kb, 1032192);
    ATL_CHECK_EQ_U64(s.private_dirty_kb, 1032192);
    ATL_CHECK_EQ_U64(s.private_clean_kb, 4096);
    ATL_CHECK_EQ_U64(s.anon_huge_pages_kb, 204800);

    /* "Rss" must match the Rss line and not Shared_Clean or RssShmem. */
    ATL_CHECK_MSG(s.rss_kb != 4096, "Rss matched the wrong line");
}

static void test_vmstat_parse_aggregate(void)
{
    ATL_TEST_CASE("aggregate direct-reclaim counters are read as they are");
    atl_vmstat v;
    ATL_CHECK(atl_vmstat_parse(VMSTAT_AGGREGATE, &v));
    ATL_CHECK(v.valid);
    ATL_CHECK_EQ_U64(v.pgfault, 987654321);
    ATL_CHECK_EQ_U64(v.pgmajfault, 4321);
    ATL_CHECK_EQ_U64(v.pswpin, 10);
    ATL_CHECK_EQ_U64(v.pswpout, 20);
    ATL_CHECK_EQ_U64(v.pgscan_kswapd, 500000);
    ATL_CHECK_EQ_U64(v.pgsteal_kswapd, 450000);
    ATL_CHECK_EQ_U64(v.allocstall, 777);
    ATL_CHECK_EQ_U64(v.compact_stall, 13);
    ATL_CHECK_EQ_U64(v.thp_fault_alloc, 250);
    ATL_CHECK_EQ_U64(v.thp_collapse_alloc, 7);

    /* The important one: pgscan_direct must be the aggregate field, not the
     * aggregate plus pgscan_direct_throttle. Double counting here would
     * inflate the share of the tail attributed to direct reclaim. */
    ATL_CHECK_EQ_U64(v.pgscan_direct, 123456);
    ATL_CHECK_EQ_U64(v.pgsteal_direct, 98765);
}

static void test_vmstat_parse_per_zone(void)
{
    ATL_TEST_CASE("per-zone counters are summed when no aggregate exists");
    atl_vmstat v;
    ATL_CHECK(atl_vmstat_parse(VMSTAT_PER_ZONE, &v));
    ATL_CHECK_EQ_U64(v.pgscan_direct, 456 + 123000);
    ATL_CHECK_EQ_U64(v.pgsteal_direct, 765 + 98000);
    ATL_CHECK_EQ_U64(v.pgscan_kswapd, 1000 + 499000);
    ATL_CHECK_EQ_U64(v.allocstall, 77 + 700);

    ATL_TEST_CASE("a counter the kernel does not export reads as zero, not as a failure");
    ATL_CHECK_EQ_U64(v.thp_fault_alloc, 0);
    ATL_CHECK_EQ_U64(v.compact_stall, 0);
    ATL_CHECK(v.valid);
}

static void test_vmstat_delta(void)
{
    ATL_TEST_CASE("deltas subtract field-wise");
    atl_vmstat before, after, d;
    ATL_CHECK(atl_vmstat_parse(VMSTAT_AGGREGATE, &before));
    ATL_CHECK(atl_vmstat_parse(VMSTAT_AGGREGATE, &after));
    after.pgscan_direct += 1000;
    after.pgfault += 50;

    atl_vmstat_delta(&before, &after, &d);
    ATL_CHECK_EQ_U64(d.pgscan_direct, 1000);
    ATL_CHECK_EQ_U64(d.pgfault, 50);
    ATL_CHECK_EQ_U64(d.pgmajfault, 0);
    ATL_CHECK(d.valid);

    ATL_TEST_CASE("a counter that went backwards saturates at zero");
    /* A counter can appear to go backwards if it was added mid-run or wrapped.
     * Unsigned subtraction would turn that into an enormous positive delta and
     * poison the attribution totals. */
    atl_vmstat d2;
    atl_vmstat_delta(&after, &before, &d2);
    ATL_CHECK_EQ_U64(d2.pgscan_direct, 0);
    ATL_CHECK_EQ_U64(d2.pgfault, 0);
}

static void test_psi_parse(void)
{
    ATL_TEST_CASE("PSI lines parse when the kernel provides them");
    atl_psi p;
    ATL_CHECK(atl_psi_parse(PSI_TEXT, &p));
    ATL_CHECK(p.available);
    ATL_CHECK_NEAR(p.some_avg10, 12.34, 1e-9);
    ATL_CHECK_NEAR(p.some_avg60, 5.67, 1e-9);
    ATL_CHECK_NEAR(p.some_avg300, 1.23, 1e-9);
    ATL_CHECK_EQ_U64(p.some_total_us, 987654321);
    ATL_CHECK_NEAR(p.full_avg10, 3.21, 1e-9);
    ATL_CHECK_EQ_U64(p.full_total_us, 123456789);

    ATL_TEST_CASE("a some-only file still parses");
    atl_psi q;
    ATL_CHECK(atl_psi_parse("some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n", &q));
    ATL_CHECK(q.available);
    ATL_CHECK_EQ_U64(q.full_total_us, 0);

    ATL_TEST_CASE("an absent or empty PSI file reports unavailable, not an error");
    atl_psi r;
    ATL_CHECK(!atl_psi_parse("", &r));
    ATL_CHECK(!r.available);
    ATL_CHECK(!atl_psi_read_path("/proc/this/does/not/exist", &r));
    ATL_CHECK(!r.available);
}

/* --------------------------------------------------- live /proc, if present */

static void test_live_readers(void)
{
    ATL_TEST_CASE("live readers agree with reality where /proc exists");
    if (access("/proc/self/stat", R_OK) != 0) {
        fprintf(stderr, "    (skipped: no /proc on this platform)\n");
        return;
    }

    atl_faults before, after;
    ATL_CHECK(atl_faults_read_self_thread(&before));

    /* Touch enough fresh anonymous pages that the minor fault count has to
     * move. 16 MB at 4 kB pages is 4096 faults; nothing else in this test
     * could account for that. */
    const size_t bytes = 16u << 20;
    volatile char *p = malloc(bytes);
    ATL_CHECK(p != NULL);
    if (p) {
        for (size_t i = 0; i < bytes; i += 4096)
            p[i] = 1;
    }

    ATL_CHECK(atl_faults_read_self_thread(&after));
    ATL_CHECK_MSG(after.minflt > before.minflt,
                  "touching 16 MB produced no minor faults (%llu -> %llu)",
                  (unsigned long long)before.minflt,
                  (unsigned long long)after.minflt);
    free((void *)p);

    atl_memstat m;
    ATL_CHECK(atl_memstat_read(&m));
    ATL_CHECK(m.vm_rss_kb > 0);
    ATL_CHECK(m.vm_hwm_kb >= m.vm_rss_kb);

    atl_vmstat v;
    ATL_CHECK(atl_vmstat_read(&v));
    ATL_CHECK(v.pgfault > 0);

    /* smaps_rollup and PSI are both optional. Record which this machine has;
     * the run record carries the same information, and the report's threats
     * to validity section depends on it being stated rather than assumed. */
    atl_smaps_rollup s;
    fprintf(stderr, "    (smaps_rollup: %s)\n",
            atl_smaps_rollup_read(&s) ? "available" : "not available");
    atl_psi psi;
    fprintf(stderr, "    (PSI memory: %s)\n",
            atl_psi_read_memory(&psi) ? "available" : "not available");

    ATL_CHECK(atl_gettid() > 0);
}

int main(void)
{
    test_stat_parse();
    test_status_parse();
    test_smaps_rollup_parse();
    test_vmstat_parse_aggregate();
    test_vmstat_parse_per_zone();
    test_vmstat_delta();
    test_psi_parse();
    test_live_readers();
    return atl_test_report("test_procstat");
}
