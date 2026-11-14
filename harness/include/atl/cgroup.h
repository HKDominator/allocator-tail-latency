/* The memory-pressure axis, observed from inside the limited process.
 *
 * Design note, because this differs from the obvious approach.
 *
 * The harness does not create cgroups, does not move itself between them, and
 * needs no privileges. It only discovers the cgroup it was placed in and reads
 * what that cgroup reports. Creating the limited environment is the
 * orchestrator's job, done once per run with systemd-run before the harness
 * starts.
 *
 * The separation is deliberate:
 *
 *   - A measurement process that manipulates its own memory limit is changing
 *     the conditions it is measuring, from inside, while measuring. Setting
 *     memory.max writes to a kernel file and may trigger reclaim immediately;
 *     doing that on a thread that is also timing allocations contaminates the
 *     very samples the run exists to collect.
 *   - Running the harness as root to let it write cgroup files would mean the
 *     whole campaign runs as root, which changes OOM scoring, memory reserves
 *     and reclaim behaviour relative to how the measured allocators run in
 *     practice.
 *   - With a delegated user slice, systemd-run --user --scope sets the limit
 *     without a password, so an unattended campaign of dozens of runs does not
 *     need privilege escalation at all.
 *
 * What the harness does take responsibility for is verification: it reads back
 * the limit that is actually in force and records it. A run whose intended
 * limit did not apply is worse than no run, because its numbers look valid.
 * The orchestrator refuses any run where the observed limit does not match the
 * intended one.
 *
 * Both cgroup versions are supported. v2 is the target -- memory.max,
 * memory.high, memory.events and memory.stat are what the research plan is
 * written against -- but this kernel can be configured either way, so the
 * version in force is detected and recorded with every run rather than
 * assumed.
 */
#ifndef ATL_CGROUP_H
#define ATL_CGROUP_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "atl/procstat.h"

#define ATL_CGROUP_PATH_MAX 512

/* UINT64_MAX stands for "max", the cgroup string meaning no limit. */
#define ATL_CGROUP_UNLIMITED UINT64_MAX

typedef enum {
    ATL_CGROUP_NONE = 0,
    ATL_CGROUP_V1   = 1,
    ATL_CGROUP_V2   = 2
} atl_cgroup_version;

typedef struct {
    atl_cgroup_version version;
    char     rel_path[ATL_CGROUP_PATH_MAX];   /* as it appears in /proc/self/cgroup */
    char     fs_path[ATL_CGROUP_PATH_MAX];    /* where it is mounted                */
    bool     readable;                        /* the files could actually be opened */
    uint64_t limit_bytes;                     /* memory.max / limit_in_bytes        */
    uint64_t high_bytes;                      /* memory.high, v2 only               */
    uint64_t swap_max_bytes;                  /* memory.swap.max, v2 only           */
    bool     has_pressure;                    /* cgroup-level PSI file present      */
} atl_cgroup;

/* A point-in-time reading of the cgroup's memory state. */
typedef struct {
    bool     valid;
    uint64_t current;          /* memory.current / usage_in_bytes               */
    uint64_t peak;             /* memory.peak / max_usage_in_bytes, 0 if absent */
    uint64_t anon;
    uint64_t file;
    uint64_t slab;
    uint64_t pgfault;
    uint64_t pgmajfault;
    /* v2 memory.stat reclaim counters, scoped to this cgroup. These are the
     * figures that say whether the limit was reached and what the kernel did
     * about it -- the cgroup-scoped equivalent of the system-wide vmstat
     * counters, and much less noisy because nothing else on the machine
     * contributes to them. */
    uint64_t pgscan;
    uint64_t pgsteal;
    uint64_t pgscan_direct;
    uint64_t pgsteal_direct;
    uint64_t pgscan_kswapd;
    uint64_t pgsteal_kswapd;
    /* memory.events: the authoritative statement that the limit bound. */
    uint64_t ev_low;
    uint64_t ev_high;          /* times memory.high throttling kicked in        */
    uint64_t ev_max;           /* times memory.max forced reclaim               */
    uint64_t ev_oom;
    uint64_t ev_oom_kill;
    bool     events_valid;
    atl_psi  pressure;         /* cgroup-level PSI, when the kernel has it      */
} atl_cgroup_sample;

/* Discover the cgroup this process is in. Never fails destructively: on a
 * system with no cgroups the version comes back ATL_CGROUP_NONE and the run
 * record says so. */
bool atl_cgroup_detect(atl_cgroup *out);

/* Read the current state. */
bool atl_cgroup_sample_read(const atl_cgroup *cg, atl_cgroup_sample *out);

/* Field-wise delta of the counter fields, saturating at zero. The gauge fields
 * (current, peak, limit) are taken from `after`, since a difference of a gauge
 * is not meaningful. */
void atl_cgroup_sample_delta(const atl_cgroup_sample *before,
                             const atl_cgroup_sample *after,
                             atl_cgroup_sample *out);

void atl_cgroup_write_json(const atl_cgroup *cg, FILE *out);
void atl_cgroup_sample_write_json(const atl_cgroup_sample *s, FILE *out);

const char *atl_cgroup_version_name(atl_cgroup_version v);

/* ------------------------------------------------------- parsers, for tests */

/* Extract the memory-controller path from /proc/self/cgroup text.
 *
 * The file has two shapes. A v2 line is "0::/path"; a v1 line is
 * "N:controllers:/path" where controllers is a comma-separated list that must
 * contain "memory" exactly -- matching on substring would make "memory" match
 * inside a hypothetical "memory_foo" and pick the wrong hierarchy. On a hybrid
 * system both kinds are present at once, which is why the version has to be
 * resolved from the mounts rather than guessed from this file alone. */
bool atl_cgroup_proc_parse(const char *proc_self_cgroup,
                           atl_cgroup_version prefer,
                           char *rel_path,
                           size_t rel_path_len);

/* Parse a cgroup value file holding one number or the word "max". */
bool atl_cgroup_value_parse(const char *text, uint64_t *out);

/* Parse memory.stat (both versions: "key value" lines). */
bool atl_cgroup_stat_parse(const char *text, atl_cgroup_sample *out);

/* Parse memory.events ("key value" lines). */
bool atl_cgroup_events_parse(const char *text, atl_cgroup_sample *out);

#endif /* ATL_CGROUP_H */
