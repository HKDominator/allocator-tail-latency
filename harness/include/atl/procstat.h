/* Kernel-side observables.
 *
 * This is the attribution layer. The research question is not only "which
 * allocator has the worst p99.9" but "what was the machine doing at the moment
 * that sample was taken", and the four candidate mechanisms -- page-fault
 * service, allocator-initiated page return, kernel direct reclaim, and lock or
 * cross-thread contention -- are observed here, from procfs.
 *
 * The original plan called for eBPF and PSI. Neither is available on the kernel
 * this runs on: the WSL2 kernel is built without CONFIG_PSI, and without BTF
 * there is no usable bpftrace. Rather than drop the attribution, it is done
 * with what the kernel does export:
 *
 *   - per-thread minor and major fault counters, read around an outlier sample,
 *     give page-fault service directly and per thread;
 *   - /proc/vmstat gives direct-reclaim scan and steal counts, which is the
 *     observable PSI would otherwise have summarised;
 *   - allocator page returns are counted in the LD_PRELOAD interposer, not here.
 *
 * The cost of that substitution is honest and stated in the report: procfs
 * sampling has coarser time resolution than a tracepoint, so a sample is
 * attributed to a mechanism that was active in a window around it rather than
 * to one proven to have caused it. Overlapping windows are reported as an
 * explicit ambiguity class instead of being assigned to a winner.
 *
 * Every reader is split into a parse function and a read function. The parser
 * takes a string, so the field handling is unit-tested against captured
 * fixtures rather than against whatever this machine's /proc happens to say
 * today -- which also means the tests run unchanged in CI, inside a container,
 * and on a kernel with different fields.
 */
#ifndef ATL_PROCSTAT_H
#define ATL_PROCSTAT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

/* ------------------------------------------------------------- page faults */

typedef struct {
    uint64_t minflt;   /* faults served without I/O: the common case here    */
    uint64_t majflt;   /* faults that needed I/O: swap-in, or file readahead */
    bool     valid;
} atl_faults;

/* Parse the fault counters out of a /proc/<pid>/stat or
 * /proc/<pid>/task/<tid>/stat line.
 *
 * This is fiddlier than it looks: field 2 is the executable name in
 * parentheses and may itself contain spaces and parentheses, so the parse has
 * to find the LAST ')' rather than splitting on whitespace. Getting this wrong
 * shifts every subsequent field by one and silently reports the wrong
 * counters, which is exactly the kind of error a test should catch. */
bool atl_faults_parse(const char *stat_line, atl_faults *out);

/* Read the calling thread's own fault counters. */
bool atl_faults_read_self_thread(atl_faults *out);

/* Read whole-process fault counters. */
bool atl_faults_read_process(atl_faults *out);

/* The caller's kernel thread id, used to open the right task file and to tag
 * outlier records. */
pid_t atl_gettid(void);

/* ------------------------------------------------- per-thread resource usage */

/* Everything the attribution needs about one thread, from a single syscall.
 *
 * getrusage(RUSAGE_THREAD) returns the fault counters *and* the context-switch
 * counters together, which is both cheaper than reading
 * /proc/self/task/<tid>/stat -- one syscall against an open, read, close and
 * parse -- and strictly more informative.
 *
 * The context-switch counters were added after the pilot smoke run showed 99%
 * of captured outliers matching none of the four modelled mechanisms. On an
 * unconstrained heap there is no reclaim to blame and glibc's page returns are
 * not observable, so the remaining candidate was the thread simply losing the
 * CPU. An involuntary context switch during a timed call explains a slow
 * sample without any allocator being at fault, and leaving it out of the model
 * would have pushed it into "unexplained" and made the attribution look much
 * weaker than it is.
 *
 * Voluntary switches are counted separately: a thread that blocks on a futex
 * yields voluntarily, which is evidence of contention rather than of
 * preemption. */
typedef struct {
    uint64_t minflt;
    uint64_t majflt;
    uint64_t voluntary_switches;     /* blocked: contention, I/O            */
    uint64_t involuntary_switches;   /* preempted: the scheduler took the CPU */
    bool     valid;
} atl_thread_usage;

bool atl_thread_usage_read(atl_thread_usage *out);

/* ------------------------------------------------------- resident footprint */

typedef struct {
    uint64_t vm_size_kb;   /* virtual                                        */
    uint64_t vm_rss_kb;    /* resident                                       */
    uint64_t vm_hwm_kb;    /* peak resident, the figure the memory limit is  */
                           /* expressed against                              */
    uint64_t rss_anon_kb;  /* anonymous: what the allocator is responsible   */
                           /* for                                            */
    uint64_t rss_file_kb;
    bool     valid;
} atl_memstat;

bool atl_memstat_parse(const char *status_text, atl_memstat *out);
bool atl_memstat_read(atl_memstat *out);

/* --------------------------------------------------------- smaps_rollup -- */

/* The fragmentation metric needs resident bytes that the allocator actually
 * holds, which VmRSS overstates by including file mappings and the binary
 * itself. smaps_rollup separates them and additionally reports how much is
 * backed by transparent huge pages -- relevant because THP is one of the
 * largest sources of variance on this platform. */
typedef struct {
    uint64_t rss_kb;
    uint64_t pss_kb;
    uint64_t anonymous_kb;
    uint64_t private_dirty_kb;
    uint64_t private_clean_kb;
    uint64_t anon_huge_pages_kb;
    bool     valid;
} atl_smaps_rollup;

bool atl_smaps_rollup_parse(const char *text, atl_smaps_rollup *out);
bool atl_smaps_rollup_read(atl_smaps_rollup *out);

/* ------------------------------------------------------------- /proc/vmstat */

/* System-wide memory-management counters. The direct-reclaim fields are the
 * ones that matter: they distinguish "the kernel reclaimed in the background"
 * from "the allocating thread was made to reclaim before its allocation could
 * proceed", and the second is a prime suspect for the tail. */
typedef struct {
    uint64_t pgfault;
    uint64_t pgmajfault;
    uint64_t pgscan_direct;     /* pages scanned in direct reclaim          */
    uint64_t pgsteal_direct;    /* pages actually freed by direct reclaim   */
    uint64_t pgscan_kswapd;     /* background reclaim, for contrast         */
    uint64_t pgsteal_kswapd;
    uint64_t allocstall;        /* sum over all zones: allocations stalled  */
    uint64_t compact_stall;     /* compaction stalls, usually THP-related   */
    uint64_t thp_fault_alloc;
    uint64_t thp_collapse_alloc;
    uint64_t pswpin;
    uint64_t pswpout;
    bool     valid;
} atl_vmstat;

/* Fields are matched by exact name and absent names are left at zero, so a
 * kernel that renames or drops a counter degrades to a missing signal rather
 * than a parse failure. allocstall_* is summed across zones because the split
 * is not meaningful here. */
bool atl_vmstat_parse(const char *text, atl_vmstat *out);
bool atl_vmstat_read(atl_vmstat *out);

/* Field-wise difference, saturating at zero. Counters are monotonic in
 * principle, but a counter that appeared mid-run or wrapped should not produce
 * a nonsensical negative-as-huge-unsigned delta in the record. */
void atl_vmstat_delta(const atl_vmstat *before, const atl_vmstat *after,
                      atl_vmstat *out);

/* ------------------------------------------------- pressure stall information */

typedef struct {
    bool     available;      /* false when the kernel lacks CONFIG_PSI      */
    double   some_avg10;
    double   some_avg60;
    double   some_avg300;
    uint64_t some_total_us;
    double   full_avg10;
    double   full_avg60;
    double   full_avg300;
    uint64_t full_total_us;
} atl_psi;

/* PSI is read when it exists and reported as unavailable when it does not.
 * The harness never fails because of its absence -- it records the fact, and
 * the analysis falls back to the vmstat direct-reclaim counters. */
bool atl_psi_parse(const char *text, atl_psi *out);
bool atl_psi_read_memory(atl_psi *out);
bool atl_psi_read_path(const char *path, atl_psi *out);

/* ------------------------------------------------------------------ helpers */

/* Read a whole small file into a caller-provided buffer. Returns the number of
 * bytes read, or -1. Used for every procfs file above: they must be read in a
 * single call, because a partial read of a procfs file returns a snapshot that
 * may not be internally consistent. */
long atl_read_file(const char *path, char *buf, size_t buflen);

#endif /* ATL_PROCSTAT_H */
