/* The run record.
 *
 * One JSON document per run, holding everything needed to interpret that run's
 * numbers without reference to anything else: the configuration that produced
 * them, the environment they were produced in, the raw histograms, the
 * captured outliers, and the counters.
 *
 * Self-containment is the design rule. A percentile table in the report is
 * worth exactly as much as the ability to say which allocator version, which
 * kernel, which memory limit and which transparent-hugepage setting produced
 * it. Allocator comparisons in the literature are hard to reproduce mostly
 * because that context is reported in prose, if at all, and the raw
 * distributions are almost never published. Every number in this report traces
 * back to one of these files, and the files are committed.
 *
 * The environment fingerprint exists for a second reason: it is what makes a
 * campaign auditable after the fact. If the governor changed halfway through,
 * or transparent hugepages were on for some runs and off for others, the
 * records say so and those cells can be excluded -- rather than the effect
 * quietly ending up attributed to an allocator.
 */
#ifndef ATL_RUNRECORD_H
#define ATL_RUNRECORD_H

#include <stdbool.h>
#include <stdio.h>

#include "atl/allocid.h"
#include "atl/cgroup.h"
#include "atl/clock.h"
#include "atl/precondition.h"
#include "atl/procstat.h"
#include "atl/sizedist.h"
#include "atl/workload.h"

#define ATL_ENV_STR_MAX 256

typedef struct {
    char   kernel_release[ATL_ENV_STR_MAX];
    char   kernel_version[ATL_ENV_STR_MAX];
    char   machine[64];
    char   cpu_model[ATL_ENV_STR_MAX];
    long   cpu_count;
    long   page_size;

    /* Transparent hugepages are among the largest sources of run-to-run
     * variance on this platform, large enough to swamp the effect being
     * measured. The setting is recorded with every run so that a campaign
     * cannot accidentally mix the two and attribute the difference to an
     * allocator. */
    char   thp_enabled[ATL_ENV_STR_MAX];
    char   thp_defrag[ATL_ENV_STR_MAX];
    char   scaling_governor[ATL_ENV_STR_MAX];

    /* Whether this is a virtualised kernel, because it bears on what the
     * numbers can be generalised to. */
    bool   is_wsl;

    double load_average_1min;
} atl_environment;

void atl_environment_capture(atl_environment *env);
void atl_environment_write_json(const atl_environment *env, FILE *out);

/* Everything that goes into one record. Assembled by the caller from the
 * pieces each subsystem produced. */
typedef struct {
    const char *run_id;
    const char *label;
    const char *config_json;      /* the configuration, verbatim, or NULL    */

    uint64_t started_realtime_ns;
    uint64_t finished_realtime_ns;

    const atl_environment         *environment;
    const atl_allocator_id        *allocator;
    const atl_clock_cal           *clock;
    const atl_cgroup              *cgroup;
    const atl_cgroup_sample       *cgroup_before;
    const atl_cgroup_sample       *cgroup_delta;
    const atl_vmstat              *vmstat_delta;
    const atl_memstat             *memstat_after;
    const atl_smaps_rollup        *smaps_after;
    const atl_workload_config     *workload_config;
    const atl_workload_result     *workload_result;
    const atl_precondition_config *precondition_config;
    const atl_precondition_result *precondition_result;
    atl_sizedist                  *sizedist;

    double   final_fragmentation;
    bool     final_fragmentation_valid;

    /* The pressure axis as the campaign meant it. Carried rather than derived:
     * the harness sees only an absolute byte count, and dividing it by the
     * live-set target downstream gives the wrong number whenever the limit was
     * computed from the allocator's measured footprint instead -- which is
     * exactly the case the axis exists for. Negative means no limit. */
    double      mu;
    const char *limit_basis;

    const char *preload_version;
    bool        preload_available;
    bool        preload_effective;

    /* Whether the harness considers this run usable. A run can complete and
     * still be unusable -- histogram overflow, dropped outliers, a memory
     * limit that was not actually in force -- and saying so here is cheaper
     * than discovering it during analysis. */
    bool        usable;
    const char *unusable_reason;
} atl_runrecord;

/* Write the record to `out`. Pretty-printed, because these files are read by
 * people and diffed in git as well as parsed. */
void atl_runrecord_write(const atl_runrecord *rec, FILE *out);

/* Decide whether a completed run is usable, and say why if not. Called by the
 * harness before writing, so the verdict travels with the data. */
bool atl_runrecord_assess(const atl_workload_result *result,
                          const atl_cgroup *cgroup,
                          uint64_t intended_max_bytes,
                          uint64_t intended_high_bytes,
                          const char **reason_out);

#endif /* ATL_RUNRECORD_H */
