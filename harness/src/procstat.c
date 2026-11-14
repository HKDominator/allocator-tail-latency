#define _GNU_SOURCE
#include "atl/procstat.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/syscall.h>

long atl_read_file(const char *path, char *buf, size_t buflen)
{
    if (buflen == 0)
        return -1;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;

    size_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf + total, buflen - 1 - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        total += (size_t)n;
        if (total >= buflen - 1)
            break;
    }
    close(fd);
    buf[total] = '\0';
    return (long)total;
}

pid_t atl_gettid(void)
{
    /* gettid() is only wrapped by glibc from 2.30. Going through syscall()
     * directly keeps this working on older distributions without a configure
     * check. */
    return (pid_t)syscall(SYS_gettid);
}

/* ------------------------------------------------------------- page faults */

bool atl_faults_parse(const char *stat_line, atl_faults *out)
{
    memset(out, 0, sizeof(*out));
    if (!stat_line)
        return false;

    /* Field 2 is "(comm)" and the command name may contain both spaces and
     * parentheses -- "(sd-pam)", or anything a process chose via prctl. The
     * only safe anchor is the LAST ')' in the line. Splitting on whitespace
     * instead shifts every later field and reports a different counter
     * entirely, without any error. */
    const char *close_paren = strrchr(stat_line, ')');
    if (!close_paren)
        return false;

    const char *p = close_paren + 1;

    /* After ')' the fields are, 1-based from the original numbering:
     *   3  state     4  ppid    5  pgrp     6  session  7  tty_nr
     *   8  tpgid     9  flags  10  minflt  11  cminflt  12  majflt
     * so minflt is the 8th token after the parenthesis and majflt the 10th. */
    const int minflt_token = 8;
    const int majflt_token = 10;

    unsigned long long minflt = 0, majflt = 0;
    int token = 0;
    while (*p) {
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        token++;
        char *end = NULL;
        unsigned long long v = strtoull(p, &end, 10);
        if (token == minflt_token) {
            if (end == p)
                return false;
            minflt = v;
        } else if (token == majflt_token) {
            if (end == p)
                return false;
            majflt = v;
            break;
        }
        /* Skip to the next whitespace regardless of whether this token was a
         * number: field 3 is a single-letter state. */
        while (*p && *p != ' ')
            p++;
    }

    if (token < majflt_token)
        return false;

    out->minflt = minflt;
    out->majflt = majflt;
    out->valid = true;
    return true;
}

static bool faults_read_path(const char *path, atl_faults *out)
{
    char buf[4096];
    if (atl_read_file(path, buf, sizeof(buf)) < 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return atl_faults_parse(buf, out);
}

bool atl_faults_read_self_thread(atl_faults *out)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/task/%d/stat", (int)atl_gettid());
    return faults_read_path(path, out);
}

bool atl_faults_read_process(atl_faults *out)
{
    return faults_read_path("/proc/self/stat", out);
}

bool atl_thread_usage_read(atl_thread_usage *out)
{
    struct rusage ru;
    memset(out, 0, sizeof(*out));

    if (getrusage(RUSAGE_THREAD, &ru) != 0)
        return false;

    out->minflt = (uint64_t)ru.ru_minflt;
    out->majflt = (uint64_t)ru.ru_majflt;
    out->voluntary_switches = (uint64_t)ru.ru_nvcsw;
    out->involuntary_switches = (uint64_t)ru.ru_nivcsw;
    out->valid = true;
    return true;
}

/* ---------------------------------------------------------- keyed kB fields */

/* Several procfs files share the shape "Name:   1234 kB". One scanner serves
 * them all. Returns true if the key was found. */
static bool find_kb_field(const char *text, const char *key, uint64_t *out)
{
    size_t keylen = strlen(key);
    const char *p = text;

    while ((p = strstr(p, key)) != NULL) {
        /* Require the match to start a line and to be followed by ':', so
         * "Rss" does not match inside "RssAnon". */
        bool at_line_start = (p == text) || (p[-1] == '\n');
        if (at_line_start && p[keylen] == ':') {
            const char *v = p + keylen + 1;
            while (*v == ' ' || *v == '\t')
                v++;
            char *end = NULL;
            unsigned long long value = strtoull(v, &end, 10);
            if (end != v) {
                *out = value;
                return true;
            }
            return false;
        }
        p += keylen;
    }
    return false;
}

bool atl_memstat_parse(const char *status_text, atl_memstat *out)
{
    memset(out, 0, sizeof(*out));
    if (!status_text)
        return false;

    bool got_rss = find_kb_field(status_text, "VmRSS", &out->vm_rss_kb);
    find_kb_field(status_text, "VmSize", &out->vm_size_kb);
    find_kb_field(status_text, "VmHWM", &out->vm_hwm_kb);
    /* RssAnon and RssFile appeared in Linux 4.5; their absence is not an error,
     * it just means the anonymous share has to come from smaps_rollup. */
    find_kb_field(status_text, "RssAnon", &out->rss_anon_kb);
    find_kb_field(status_text, "RssFile", &out->rss_file_kb);

    out->valid = got_rss;
    return got_rss;
}

bool atl_memstat_read(atl_memstat *out)
{
    char buf[8192];
    if (atl_read_file("/proc/self/status", buf, sizeof(buf)) < 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return atl_memstat_parse(buf, out);
}

bool atl_smaps_rollup_parse(const char *text, atl_smaps_rollup *out)
{
    memset(out, 0, sizeof(*out));
    if (!text)
        return false;

    bool got_rss = find_kb_field(text, "Rss", &out->rss_kb);
    find_kb_field(text, "Pss", &out->pss_kb);
    find_kb_field(text, "Anonymous", &out->anonymous_kb);
    find_kb_field(text, "Private_Dirty", &out->private_dirty_kb);
    find_kb_field(text, "Private_Clean", &out->private_clean_kb);
    find_kb_field(text, "AnonHugePages", &out->anon_huge_pages_kb);

    out->valid = got_rss;
    return got_rss;
}

bool atl_smaps_rollup_read(atl_smaps_rollup *out)
{
    char buf[8192];
    /* smaps_rollup needs Linux 4.14 and read permission on the process. It is
     * the preferred source for the fragmentation metric, but its absence is
     * survivable: the analysis falls back to RssAnon from status. */
    if (atl_read_file("/proc/self/smaps_rollup", buf, sizeof(buf)) < 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return atl_smaps_rollup_parse(buf, out);
}

/* ------------------------------------------------------------- /proc/vmstat */

/* vmstat lines are "name value", one per line. */
static bool find_vmstat_field(const char *text, const char *key, uint64_t *out)
{
    size_t keylen = strlen(key);
    const char *p = text;

    while ((p = strstr(p, key)) != NULL) {
        bool at_line_start = (p == text) || (p[-1] == '\n');
        if (at_line_start && (p[keylen] == ' ' || p[keylen] == '\t')) {
            const char *v = p + keylen;
            while (*v == ' ' || *v == '\t')
                v++;
            char *end = NULL;
            unsigned long long value = strtoull(v, &end, 10);
            if (end != v) {
                *out = value;
                return true;
            }
            return false;
        }
        p += keylen;
    }
    return false;
}

/* Sum every counter whose name starts with `prefix`. allocstall is split per
 * zone (allocstall_dma, allocstall_normal, ...) and the split carries no
 * information for this experiment. */
static uint64_t sum_vmstat_prefix(const char *text, const char *prefix)
{
    size_t prefixlen = strlen(prefix);
    uint64_t total = 0;
    const char *p = text;

    while ((p = strstr(p, prefix)) != NULL) {
        bool at_line_start = (p == text) || (p[-1] == '\n');
        if (at_line_start) {
            const char *v = p + prefixlen;
            while (*v && *v != ' ' && *v != '\t' && *v != '\n')
                v++;
            while (*v == ' ' || *v == '\t')
                v++;
            char *end = NULL;
            unsigned long long value = strtoull(v, &end, 10);
            if (end != v)
                total += value;
        }
        p += prefixlen;
    }
    return total;
}

bool atl_vmstat_parse(const char *text, atl_vmstat *out)
{
    memset(out, 0, sizeof(*out));
    if (!text)
        return false;

    bool got_any = find_vmstat_field(text, "pgfault", &out->pgfault);
    find_vmstat_field(text, "pgmajfault", &out->pgmajfault);
    find_vmstat_field(text, "pswpin", &out->pswpin);
    find_vmstat_field(text, "pswpout", &out->pswpout);
    find_vmstat_field(text, "compact_stall", &out->compact_stall);
    find_vmstat_field(text, "thp_fault_alloc", &out->thp_fault_alloc);
    find_vmstat_field(text, "thp_collapse_alloc", &out->thp_collapse_alloc);

    /* These are per-zone on some kernels (pgscan_direct_normal) and aggregate
     * on others (pgscan_direct). Summing the prefix covers both, and the exact
     * aggregate field is itself matched by its own prefix, so a kernel that
     * reports both would double count -- which is why the aggregate is tried
     * first and the prefix sum only used when it is absent. */
    if (!find_vmstat_field(text, "pgscan_direct", &out->pgscan_direct))
        out->pgscan_direct = sum_vmstat_prefix(text, "pgscan_direct");
    if (!find_vmstat_field(text, "pgsteal_direct", &out->pgsteal_direct))
        out->pgsteal_direct = sum_vmstat_prefix(text, "pgsteal_direct");
    if (!find_vmstat_field(text, "pgscan_kswapd", &out->pgscan_kswapd))
        out->pgscan_kswapd = sum_vmstat_prefix(text, "pgscan_kswapd");
    if (!find_vmstat_field(text, "pgsteal_kswapd", &out->pgsteal_kswapd))
        out->pgsteal_kswapd = sum_vmstat_prefix(text, "pgsteal_kswapd");

    if (!find_vmstat_field(text, "allocstall", &out->allocstall))
        out->allocstall = sum_vmstat_prefix(text, "allocstall");

    out->valid = got_any;
    return got_any;
}

bool atl_vmstat_read(atl_vmstat *out)
{
    /* /proc/vmstat is around 4 kB on a 5.x kernel and grows with the number of
     * counters; 32 kB leaves generous headroom so the single-read snapshot
     * stays complete. */
    static char buf[32768];
    if (atl_read_file("/proc/vmstat", buf, sizeof(buf)) < 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return atl_vmstat_parse(buf, out);
}

void atl_vmstat_delta(const atl_vmstat *before, const atl_vmstat *after,
                      atl_vmstat *out)
{
#define ATL_DELTA(field) \
    out->field = (after->field >= before->field) ? (after->field - before->field) : 0

    ATL_DELTA(pgfault);
    ATL_DELTA(pgmajfault);
    ATL_DELTA(pgscan_direct);
    ATL_DELTA(pgsteal_direct);
    ATL_DELTA(pgscan_kswapd);
    ATL_DELTA(pgsteal_kswapd);
    ATL_DELTA(allocstall);
    ATL_DELTA(compact_stall);
    ATL_DELTA(thp_fault_alloc);
    ATL_DELTA(thp_collapse_alloc);
    ATL_DELTA(pswpin);
    ATL_DELTA(pswpout);
#undef ATL_DELTA

    out->valid = before->valid && after->valid;
}

/* --------------------------------------------------------------------- PSI */

bool atl_psi_parse(const char *text, atl_psi *out)
{
    memset(out, 0, sizeof(*out));
    if (!text)
        return false;

    /* Format:
     *   some avg10=0.00 avg60=0.00 avg300=0.00 total=0
     *   full avg10=0.00 avg60=0.00 avg300=0.00 total=0
     * The "full" line is absent for some resources at the system level. */
    const char *some = strstr(text, "some ");
    if (some && (some == text || some[-1] == '\n')) {
        sscanf(some, "some avg10=%lf avg60=%lf avg300=%lf total=%llu",
               &out->some_avg10, &out->some_avg60, &out->some_avg300,
               (unsigned long long *)&out->some_total_us);
        out->available = true;
    }

    const char *full = strstr(text, "full ");
    if (full && (full == text || full[-1] == '\n')) {
        sscanf(full, "full avg10=%lf avg60=%lf avg300=%lf total=%llu",
               &out->full_avg10, &out->full_avg60, &out->full_avg300,
               (unsigned long long *)&out->full_total_us);
        out->available = true;
    }

    return out->available;
}

bool atl_psi_read_path(const char *path, atl_psi *out)
{
    char buf[1024];
    if (atl_read_file(path, buf, sizeof(buf)) < 0) {
        memset(out, 0, sizeof(*out));
        /* Not an error worth propagating: a kernel without CONFIG_PSI simply
         * has no such file, which the record states as available=false. */
        return false;
    }
    return atl_psi_parse(buf, out);
}

bool atl_psi_read_memory(atl_psi *out)
{
    return atl_psi_read_path("/proc/pressure/memory", out);
}
