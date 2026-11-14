#define _GNU_SOURCE
#include "atl/cgroup.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

const char *atl_cgroup_version_name(atl_cgroup_version v)
{
    switch (v) {
    case ATL_CGROUP_V1: return "v1";
    case ATL_CGROUP_V2: return "v2";
    default:            return "none";
    }
}

/* ------------------------------------------------------------------ parsing */

bool atl_cgroup_value_parse(const char *text, uint64_t *out)
{
    if (!text)
        return false;
    while (*text == ' ' || *text == '\t' || *text == '\n')
        text++;

    /* "max" is how cgroup v2 spells "no limit". v1 uses a very large number
     * instead (PAGE_COUNTER_MAX scaled to bytes), which the caller normalises
     * separately -- there is no single sentinel that covers both. */
    if (strncmp(text, "max", 3) == 0) {
        *out = ATL_CGROUP_UNLIMITED;
        return true;
    }

    char *end = NULL;
    unsigned long long v = strtoull(text, &end, 10);
    if (end == text)
        return false;
    *out = v;
    return true;
}

/* True when `list` contains `name` as a complete comma-separated element. */
static bool controller_list_contains(const char *list, size_t list_len,
                                     const char *name)
{
    size_t name_len = strlen(name);
    size_t i = 0;

    while (i < list_len) {
        size_t start = i;
        while (i < list_len && list[i] != ',')
            i++;
        size_t elem_len = i - start;
        if (elem_len == name_len && memcmp(list + start, name, name_len) == 0)
            return true;
        if (i < list_len)
            i++;   /* skip the comma */
    }
    return false;
}

bool atl_cgroup_proc_parse(const char *proc_self_cgroup,
                           atl_cgroup_version prefer,
                           char *rel_path,
                           size_t rel_path_len)
{
    if (!proc_self_cgroup || rel_path_len == 0)
        return false;
    rel_path[0] = '\0';

    const char *line = proc_self_cgroup;
    while (*line) {
        const char *eol = strchr(line, '\n');
        size_t line_len = eol ? (size_t)(eol - line) : strlen(line);

        /* hierarchy-id ':' controllers ':' path */
        const char *c1 = memchr(line, ':', line_len);
        if (c1) {
            size_t rest_len = line_len - (size_t)(c1 + 1 - line);
            const char *c2 = memchr(c1 + 1, ':', rest_len);
            if (c2) {
                const char *controllers = c1 + 1;
                size_t controllers_len = (size_t)(c2 - controllers);
                const char *path = c2 + 1;
                size_t path_len = line_len - (size_t)(path - line);

                bool is_v2 = (controllers_len == 0);
                bool has_memory = controller_list_contains(controllers,
                                                           controllers_len,
                                                           "memory");

                bool match = (prefer == ATL_CGROUP_V2) ? is_v2
                           : (prefer == ATL_CGROUP_V1) ? (!is_v2 && has_memory)
                           : (is_v2 || has_memory);

                if (match && path_len > 0 && path_len < rel_path_len) {
                    memcpy(rel_path, path, path_len);
                    rel_path[path_len] = '\0';
                    return true;
                }
            }
        }

        if (!eol)
            break;
        line = eol + 1;
    }
    return false;
}

/* Shared "key value" line scanner for memory.stat and memory.events. */
static bool keyed_u64(const char *text, const char *key, uint64_t *out)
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

bool atl_cgroup_stat_parse(const char *text, atl_cgroup_sample *out)
{
    if (!text)
        return false;

    bool got = false;
    got |= keyed_u64(text, "anon", &out->anon);
    got |= keyed_u64(text, "file", &out->file);
    got |= keyed_u64(text, "slab", &out->slab);
    got |= keyed_u64(text, "pgfault", &out->pgfault);
    got |= keyed_u64(text, "pgmajfault", &out->pgmajfault);

    /* v2 exposes aggregate pgscan/pgsteal plus a direct/kswapd split on newer
     * kernels; v1's memory.stat has none of these, which is one of the
     * concrete reasons v2 is the preferred configuration for this study. */
    got |= keyed_u64(text, "pgscan", &out->pgscan);
    got |= keyed_u64(text, "pgsteal", &out->pgsteal);
    keyed_u64(text, "pgscan_direct", &out->pgscan_direct);
    keyed_u64(text, "pgsteal_direct", &out->pgsteal_direct);
    keyed_u64(text, "pgscan_kswapd", &out->pgscan_kswapd);
    keyed_u64(text, "pgsteal_kswapd", &out->pgsteal_kswapd);

    /* v1 spells its counters differently. Only consulted when the v2 names
     * were absent, so a v2 cgroup is never overwritten by a v1 lookalike. */
    if (out->anon == 0)
        keyed_u64(text, "total_rss", &out->anon);
    if (out->file == 0)
        keyed_u64(text, "total_cache", &out->file);
    if (out->pgfault == 0)
        keyed_u64(text, "total_pgfault", &out->pgfault);
    if (out->pgmajfault == 0)
        keyed_u64(text, "total_pgmajfault", &out->pgmajfault);

    return got;
}

bool atl_cgroup_events_parse(const char *text, atl_cgroup_sample *out)
{
    if (!text)
        return false;

    bool got = false;
    got |= keyed_u64(text, "low", &out->ev_low);
    got |= keyed_u64(text, "high", &out->ev_high);
    got |= keyed_u64(text, "max", &out->ev_max);
    got |= keyed_u64(text, "oom", &out->ev_oom);
    keyed_u64(text, "oom_kill", &out->ev_oom_kill);

    out->events_valid = got;
    return got;
}

/* ---------------------------------------------------------------- discovery */

static bool dir_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool file_readable(const char *path)
{
    return access(path, R_OK) == 0;
}

/* Find where a cgroup hierarchy is mounted, by looking for a path that both
 * exists and contains the file we need. Mount layouts vary -- a pure v2 system
 * uses /sys/fs/cgroup, while a hybrid one puts v2 under /sys/fs/cgroup/unified
 * and the v1 memory controller under /sys/fs/cgroup/memory -- so the candidates
 * are tried in order rather than hard-coded. */
static bool resolve_fs_path(atl_cgroup_version version,
                            const char *rel_path,
                            char *out,
                            size_t out_len)
{
    static const char *v2_roots[] = {
        "/sys/fs/cgroup",
        "/sys/fs/cgroup/unified",
        NULL
    };
    static const char *v1_roots[] = {
        "/sys/fs/cgroup/memory",
        NULL
    };

    const char **roots = (version == ATL_CGROUP_V2) ? v2_roots : v1_roots;
    const char *probe = (version == ATL_CGROUP_V2) ? "memory.current"
                                                   : "memory.usage_in_bytes";

    for (int i = 0; roots[i]; i++) {
        char candidate[ATL_CGROUP_PATH_MAX];
        char probe_path[ATL_CGROUP_PATH_MAX + 64];

        int n = snprintf(candidate, sizeof(candidate), "%s%s",
                         roots[i], (strcmp(rel_path, "/") == 0) ? "" : rel_path);
        if (n < 0 || (size_t)n >= sizeof(candidate))
            continue;
        if (!dir_exists(candidate))
            continue;

        snprintf(probe_path, sizeof(probe_path), "%s/%s", candidate, probe);
        if (!file_readable(probe_path))
            continue;

        snprintf(out, out_len, "%s", candidate);
        return true;
    }
    return false;
}

static bool read_cgroup_u64(const char *dir, const char *file, uint64_t *out)
{
    char path[ATL_CGROUP_PATH_MAX + 64];
    char buf[128];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    if (atl_read_file(path, buf, sizeof(buf)) < 0)
        return false;
    return atl_cgroup_value_parse(buf, out);
}

bool atl_cgroup_detect(atl_cgroup *out)
{
    memset(out, 0, sizeof(*out));
    out->version = ATL_CGROUP_NONE;
    out->limit_bytes = ATL_CGROUP_UNLIMITED;
    out->high_bytes = ATL_CGROUP_UNLIMITED;
    out->swap_max_bytes = ATL_CGROUP_UNLIMITED;

    char proc_buf[8192];
    if (atl_read_file("/proc/self/cgroup", proc_buf, sizeof(proc_buf)) < 0)
        return false;

    /* v2 first: on a hybrid system both hierarchies exist, and v2 is the one
     * this study is designed around. Only if the v2 hierarchy has no usable
     * memory controller does the v1 path get used. */
    char rel[ATL_CGROUP_PATH_MAX];
    if (atl_cgroup_proc_parse(proc_buf, ATL_CGROUP_V2, rel, sizeof(rel))) {
        char fs[ATL_CGROUP_PATH_MAX];
        if (resolve_fs_path(ATL_CGROUP_V2, rel, fs, sizeof(fs))) {
            out->version = ATL_CGROUP_V2;
            snprintf(out->rel_path, sizeof(out->rel_path), "%s", rel);
            snprintf(out->fs_path, sizeof(out->fs_path), "%s", fs);
            out->readable = true;
            read_cgroup_u64(fs, "memory.max", &out->limit_bytes);
            read_cgroup_u64(fs, "memory.high", &out->high_bytes);
            read_cgroup_u64(fs, "memory.swap.max", &out->swap_max_bytes);

            char pressure[ATL_CGROUP_PATH_MAX + 32];
            snprintf(pressure, sizeof(pressure), "%s/memory.pressure", fs);
            out->has_pressure = file_readable(pressure);
            return true;
        }
    }

    if (atl_cgroup_proc_parse(proc_buf, ATL_CGROUP_V1, rel, sizeof(rel))) {
        char fs[ATL_CGROUP_PATH_MAX];
        if (resolve_fs_path(ATL_CGROUP_V1, rel, fs, sizeof(fs))) {
            out->version = ATL_CGROUP_V1;
            snprintf(out->rel_path, sizeof(out->rel_path), "%s", rel);
            snprintf(out->fs_path, sizeof(out->fs_path), "%s", fs);
            out->readable = true;
            if (read_cgroup_u64(fs, "memory.limit_in_bytes", &out->limit_bytes)) {
                /* v1 writes an enormous number rather than "max". Anything at
                 * or above 2^53 bytes (8 PiB) is not a real limit on any
                 * machine this will run on, so it is normalised to the same
                 * sentinel v2 uses and the two versions compare cleanly. */
                if (out->limit_bytes >= (1ULL << 53))
                    out->limit_bytes = ATL_CGROUP_UNLIMITED;
            }
            return true;
        }
    }

    return false;
}

bool atl_cgroup_sample_read(const atl_cgroup *cg, atl_cgroup_sample *out)
{
    memset(out, 0, sizeof(*out));
    if (cg->version == ATL_CGROUP_NONE || !cg->readable)
        return false;

    const bool v2 = (cg->version == ATL_CGROUP_V2);

    if (!read_cgroup_u64(cg->fs_path,
                         v2 ? "memory.current" : "memory.usage_in_bytes",
                         &out->current))
        return false;

    /* memory.peak is recent (Linux 6.8); v1's max_usage_in_bytes is ancient.
     * Either way its absence is survivable -- the harness tracks its own peak
     * from VmHWM as well. */
    read_cgroup_u64(cg->fs_path,
                    v2 ? "memory.peak" : "memory.max_usage_in_bytes",
                    &out->peak);

    char path[ATL_CGROUP_PATH_MAX + 64];
    char buf[16384];

    snprintf(path, sizeof(path), "%s/memory.stat", cg->fs_path);
    if (atl_read_file(path, buf, sizeof(buf)) >= 0)
        atl_cgroup_stat_parse(buf, out);

    if (v2) {
        snprintf(path, sizeof(path), "%s/memory.events", cg->fs_path);
        if (atl_read_file(path, buf, sizeof(buf)) >= 0)
            atl_cgroup_events_parse(buf, out);

        if (cg->has_pressure) {
            snprintf(path, sizeof(path), "%s/memory.pressure", cg->fs_path);
            atl_psi_read_path(path, &out->pressure);
        }
    }

    out->valid = true;
    return true;
}

void atl_cgroup_sample_delta(const atl_cgroup_sample *before,
                             const atl_cgroup_sample *after,
                             atl_cgroup_sample *out)
{
    memset(out, 0, sizeof(*out));

#define ATL_CG_DELTA(f) \
    out->f = (after->f >= before->f) ? (after->f - before->f) : 0

    ATL_CG_DELTA(pgfault);
    ATL_CG_DELTA(pgmajfault);
    ATL_CG_DELTA(pgscan);
    ATL_CG_DELTA(pgsteal);
    ATL_CG_DELTA(pgscan_direct);
    ATL_CG_DELTA(pgsteal_direct);
    ATL_CG_DELTA(pgscan_kswapd);
    ATL_CG_DELTA(pgsteal_kswapd);
    ATL_CG_DELTA(ev_low);
    ATL_CG_DELTA(ev_high);
    ATL_CG_DELTA(ev_max);
    ATL_CG_DELTA(ev_oom);
    ATL_CG_DELTA(ev_oom_kill);
#undef ATL_CG_DELTA

    /* Gauges, not counters: differencing them would be meaningless. The final
     * reading and the high-water mark are what the analysis wants. */
    out->current = after->current;
    out->peak = after->peak;
    out->anon = after->anon;
    out->file = after->file;
    out->slab = after->slab;

    /* PSI totals are counters; the averages are gauges. */
    out->pressure = after->pressure;
    if (after->pressure.available && before->pressure.available) {
        out->pressure.some_total_us =
            (after->pressure.some_total_us >= before->pressure.some_total_us)
                ? after->pressure.some_total_us - before->pressure.some_total_us : 0;
        out->pressure.full_total_us =
            (after->pressure.full_total_us >= before->pressure.full_total_us)
                ? after->pressure.full_total_us - before->pressure.full_total_us : 0;
    }

    out->events_valid = after->events_valid;
    out->valid = before->valid && after->valid;
}

/* ----------------------------------------------------------- serialisation */

static void write_limit(FILE *out, const char *key, uint64_t value)
{
    if (value == ATL_CGROUP_UNLIMITED)
        fprintf(out, "\"%s\":null", key);
    else
        fprintf(out, "\"%s\":%llu", key, (unsigned long long)value);
}

void atl_cgroup_write_json(const atl_cgroup *cg, FILE *out)
{
    fprintf(out, "{\"version\":\"%s\",\"readable\":%s,\"rel_path\":\"%s\",",
            atl_cgroup_version_name(cg->version),
            cg->readable ? "true" : "false",
            cg->rel_path);
    write_limit(out, "limit_bytes", cg->limit_bytes);
    fputc(',', out);
    write_limit(out, "high_bytes", cg->high_bytes);
    fputc(',', out);
    write_limit(out, "swap_max_bytes", cg->swap_max_bytes);
    fprintf(out, ",\"has_pressure\":%s}", cg->has_pressure ? "true" : "false");
}

void atl_cgroup_sample_write_json(const atl_cgroup_sample *s, FILE *out)
{
    fprintf(out,
            "{\"valid\":%s,\"current\":%llu,\"peak\":%llu,"
            "\"anon\":%llu,\"file\":%llu,\"slab\":%llu,"
            "\"pgfault\":%llu,\"pgmajfault\":%llu,"
            "\"pgscan\":%llu,\"pgsteal\":%llu,"
            "\"pgscan_direct\":%llu,\"pgsteal_direct\":%llu,"
            "\"pgscan_kswapd\":%llu,\"pgsteal_kswapd\":%llu,"
            "\"events_valid\":%s,"
            "\"ev_low\":%llu,\"ev_high\":%llu,\"ev_max\":%llu,"
            "\"ev_oom\":%llu,\"ev_oom_kill\":%llu,"
            "\"pressure_available\":%s,"
            "\"pressure_some_total_us\":%llu,"
            "\"pressure_full_total_us\":%llu}",
            s->valid ? "true" : "false",
            (unsigned long long)s->current, (unsigned long long)s->peak,
            (unsigned long long)s->anon, (unsigned long long)s->file,
            (unsigned long long)s->slab,
            (unsigned long long)s->pgfault, (unsigned long long)s->pgmajfault,
            (unsigned long long)s->pgscan, (unsigned long long)s->pgsteal,
            (unsigned long long)s->pgscan_direct,
            (unsigned long long)s->pgsteal_direct,
            (unsigned long long)s->pgscan_kswapd,
            (unsigned long long)s->pgsteal_kswapd,
            s->events_valid ? "true" : "false",
            (unsigned long long)s->ev_low, (unsigned long long)s->ev_high,
            (unsigned long long)s->ev_max, (unsigned long long)s->ev_oom,
            (unsigned long long)s->ev_oom_kill,
            s->pressure.available ? "true" : "false",
            (unsigned long long)s->pressure.some_total_us,
            (unsigned long long)s->pressure.full_total_us);
}
