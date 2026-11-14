/* atl-harness: run one measured configuration and emit one run record.
 *
 * One process, one configuration, one record. That is a deliberate constraint,
 * not a simplification: an allocator's state carries over between
 * configurations within a process -- retained spans, grown arenas, populated
 * thread caches -- so running two cells in one process would let the first
 * contaminate the second. The preconditioner tests demonstrate exactly this,
 * and it is why the orchestrator launches a fresh process per cell.
 *
 * The process does not set its own memory limit. It is launched inside a
 * limited cgroup by the orchestrator, discovers what limit is in force, and
 * refuses to report a run whose observed limit does not match what was
 * intended. See cgroup.h for why the harness does not do this itself.
 *
 * Order of operations, which matters:
 *
 *   1. Calibrate the clock, before any allocation activity, so the noise floor
 *      is measured on a quiet process.
 *   2. Identify the allocator by probing the process, not by trusting the
 *      launcher. A preload that silently failed would otherwise produce a
 *      perfectly clean run of the wrong allocator.
 *   3. Probe whether page-return attribution is available for that allocator.
 *   4. Precondition the heap, if asked, and hold the survivors.
 *   5. Snapshot counters, run the workload, snapshot again.
 *   6. Assess and write the record.
 */
#define _GNU_SOURCE

#include "atl/allocid.h"
#include "atl/cgroup.h"
#include "atl/clock.h"
#include "atl/precondition.h"
#include "atl/preload_api.h"
#include "atl/procstat.h"
#include "atl/runrecord.h"
#include "atl/sizedist.h"
#include "atl/workload.h"

#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ATL_DEFAULT_SIZEDIST \
    "0.60:lognormal(96,1.1);0.25:uniform(256,4096);0.10:fixed(64);0.05:uniform(8192,131072)"

static void usage(FILE *out)
{
    fprintf(out,
"atl-harness -- measure allocation latency under controlled conditions\n"
"\n"
"usage: atl-harness [options]\n"
"\n"
"Workload:\n"
"  --threads N              worker threads (default 4)\n"
"  --duration MS            measured phase, milliseconds (default 10000)\n"
"  --warmup MS              discarded warm-up phase (default 2000)\n"
"  --live-mb MB             live-set target across all threads (default 256)\n"
"  --max-objects N          per-thread live object slots (default 1048576)\n"
"  --sizes SPEC             size distribution; see below\n"
"  --min-size BYTES         clamp floor (default 8)\n"
"  --max-size BYTES         clamp ceiling (default 1048576)\n"
"  --lifetime POLICY        random | fifo | lifo (default random)\n"
"  --cross-thread-free F    fraction of frees done by another thread (0..1)\n"
"  --calloc F               fraction of allocations via calloc (0..1)\n"
"  --realloc F              fraction of allocations via realloc (0..1)\n"
"  --touch F                fraction of allocations written to (default 1.0)\n"
"  --rate N                 target operations per second per thread;\n"
"                           0 (default) runs closed-loop\n"
"  --seed N                 random seed (default 20261114)\n"
"  --no-pin                 do not pin threads to CPUs\n"
"\n"
"Preconditioning:\n"
"  --frag-intensity F       0 = survivors contiguous, 1 = fully interleaved\n"
"  --frag-retain F          share of objects kept alive (0 disables entirely)\n"
"  --frag-footprint-mb MB   memory passed through before carving\n"
"\n"
"Attribution:\n"
"  --outlier-threshold NS   capture samples at or above this (default 50000)\n"
"  --outlier-capacity N     per-thread capture slots (default 20000). Each\n"
"                           slot is 104 resident bytes, charged against the\n"
"                           same memory limit as the heap under test.\n"
"  --no-faults              skip per-thread fault counters\n"
"  --fault-refresh N        operations between fault baselines (default 256)\n"
"\n"
"Verification:\n"
"  --expect-allocator NAME  fail if the running allocator is not this one\n"
"  --expect-limit BYTES     fail unless memory.max in force matches\n"
"  --expect-high BYTES      fail unless memory.high in force matches.\n"
"                           memory.high is what the campaign drives pressure\n"
"                           with: it throttles and reclaims rather than\n"
"                           killing, so a tight cell still yields a\n"
"                           distribution instead of a corpse.\n"
"  --mu VALUE               the pressure-axis value this limit represents\n"
"  --limit-basis NAME       what the limit is a multiple of: live_set or\n"
"                           measured_footprint. Recorded verbatim, because\n"
"                           the harness sees only an absolute byte count and\n"
"                           cannot derive the ratio the campaign intended.\n"
"\n"
"Output:\n"
"  --out PATH               write the run record here (default stdout)\n"
"  --run-id ID              identifier carried in the record\n"
"  --label TEXT             free-form label carried in the record\n"
"  --quiet                  suppress the human-readable summary on stderr\n"
"  -h, --help               this message\n"
"\n"
"Size distribution grammar:\n"
"  weight:fixed(size) | weight:uniform(lo,hi) | weight:lognormal(median,sigma)\n"
"  joined with ';'. Weights are relative and normalised.\n"
"  Default: %s\n"
"\n", ATL_DEFAULT_SIZEDIST);
}

typedef struct {
    atl_workload_config     workload;
    atl_precondition_config precondition;
    const char *sizes;
    size_t      min_size;
    size_t      max_size;
    const char *out_path;
    const char *run_id;
    const char *label;
    const char *expect_allocator;
    uint64_t    expect_limit;
    uint64_t    expect_high;
    /* The pressure axis as the campaign meant it: the limit divided by
     * whatever basis it was computed from. The harness cannot derive this --
     * it sees only an absolute byte count -- so it is told, and records it
     * verbatim. Deriving it downstream from the live-set target would give a
     * different number whenever the basis is the allocator's measured
     * footprint, which is exactly when the axis matters most. */
    double      mu;
    const char *limit_basis;
    bool        quiet;
} atl_options;

static bool parse_double_arg(const char *arg, const char *name, double *out)
{
    char *end = NULL;
    double v = strtod(arg, &end);
    if (end == arg || *end != '\0') {
        fprintf(stderr, "atl-harness: %s expects a number, got \"%s\"\n", name, arg);
        return false;
    }
    *out = v;
    return true;
}

static bool parse_u64_arg(const char *arg, const char *name, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v = strtoull(arg, &end, 10);
    if (end == arg || *end != '\0') {
        fprintf(stderr, "atl-harness: %s expects an integer, got \"%s\"\n", name, arg);
        return false;
    }
    *out = v;
    return true;
}

enum {
    OPT_THREADS = 1000, OPT_DURATION, OPT_WARMUP, OPT_LIVE_MB, OPT_MAX_OBJECTS,
    OPT_SIZES, OPT_MIN_SIZE, OPT_MAX_SIZE, OPT_LIFETIME, OPT_XFREE, OPT_CALLOC,
    OPT_REALLOC, OPT_TOUCH, OPT_RATE, OPT_SEED, OPT_NO_PIN,
    OPT_FRAG_INTENSITY, OPT_FRAG_RETAIN, OPT_FRAG_FOOTPRINT,
    OPT_OUTLIER_THRESHOLD, OPT_OUTLIER_CAPACITY, OPT_NO_FAULTS, OPT_FAULT_REFRESH,
    OPT_EXPECT_ALLOCATOR, OPT_EXPECT_LIMIT, OPT_EXPECT_HIGH, OPT_MU, OPT_BASIS,
    OPT_OUT, OPT_RUN_ID, OPT_LABEL, OPT_QUIET
};

static const struct option long_options[] = {
    {"threads",            required_argument, NULL, OPT_THREADS},
    {"duration",           required_argument, NULL, OPT_DURATION},
    {"warmup",             required_argument, NULL, OPT_WARMUP},
    {"live-mb",            required_argument, NULL, OPT_LIVE_MB},
    {"max-objects",        required_argument, NULL, OPT_MAX_OBJECTS},
    {"sizes",              required_argument, NULL, OPT_SIZES},
    {"min-size",           required_argument, NULL, OPT_MIN_SIZE},
    {"max-size",           required_argument, NULL, OPT_MAX_SIZE},
    {"lifetime",           required_argument, NULL, OPT_LIFETIME},
    {"cross-thread-free",  required_argument, NULL, OPT_XFREE},
    {"calloc",             required_argument, NULL, OPT_CALLOC},
    {"realloc",            required_argument, NULL, OPT_REALLOC},
    {"touch",              required_argument, NULL, OPT_TOUCH},
    {"rate",               required_argument, NULL, OPT_RATE},
    {"seed",               required_argument, NULL, OPT_SEED},
    {"no-pin",             no_argument,       NULL, OPT_NO_PIN},
    {"frag-intensity",     required_argument, NULL, OPT_FRAG_INTENSITY},
    {"frag-retain",        required_argument, NULL, OPT_FRAG_RETAIN},
    {"frag-footprint-mb",  required_argument, NULL, OPT_FRAG_FOOTPRINT},
    {"outlier-threshold",  required_argument, NULL, OPT_OUTLIER_THRESHOLD},
    {"outlier-capacity",   required_argument, NULL, OPT_OUTLIER_CAPACITY},
    {"no-faults",          no_argument,       NULL, OPT_NO_FAULTS},
    {"fault-refresh",      required_argument, NULL, OPT_FAULT_REFRESH},
    {"expect-allocator",   required_argument, NULL, OPT_EXPECT_ALLOCATOR},
    {"expect-limit",       required_argument, NULL, OPT_EXPECT_LIMIT},
    {"expect-high",        required_argument, NULL, OPT_EXPECT_HIGH},
    {"mu",                 required_argument, NULL, OPT_MU},
    {"limit-basis",        required_argument, NULL, OPT_BASIS},
    {"out",                required_argument, NULL, OPT_OUT},
    {"run-id",             required_argument, NULL, OPT_RUN_ID},
    {"label",              required_argument, NULL, OPT_LABEL},
    {"quiet",              no_argument,       NULL, OPT_QUIET},
    {"help",               no_argument,       NULL, 'h'},
    {NULL, 0, NULL, 0}
};

static bool parse_options(int argc, char **argv, atl_options *opt)
{
    atl_workload_config_defaults(&opt->workload);
    atl_precondition_config_defaults(&opt->precondition);
    opt->precondition.retain_fraction = 0.0;   /* clean heap unless asked */
    opt->sizes = ATL_DEFAULT_SIZEDIST;
    opt->min_size = 8;
    opt->max_size = 1u << 20;
    opt->out_path = NULL;
    opt->run_id = "";
    opt->label = "";
    opt->expect_allocator = NULL;
    opt->expect_limit = ATL_CGROUP_UNLIMITED;
    opt->expect_high = ATL_CGROUP_UNLIMITED;
    opt->mu = -1.0;
    opt->limit_basis = "";
    opt->quiet = false;

    int c;
    uint64_t u;
    double d;

    while ((c = getopt_long(argc, argv, "h", long_options, NULL)) != -1) {
        switch (c) {
        case 'h':
            usage(stdout);
            exit(EXIT_SUCCESS);

        case OPT_THREADS:
            if (!parse_u64_arg(optarg, "--threads", &u)) return false;
            opt->workload.threads = (uint32_t)u;
            break;
        case OPT_DURATION:
            if (!parse_u64_arg(optarg, "--duration", &u)) return false;
            opt->workload.duration_ns = u * ATL_NS_PER_MS;
            break;
        case OPT_WARMUP:
            if (!parse_u64_arg(optarg, "--warmup", &u)) return false;
            opt->workload.warmup_ns = u * ATL_NS_PER_MS;
            break;
        case OPT_LIVE_MB:
            if (!parse_u64_arg(optarg, "--live-mb", &u)) return false;
            opt->workload.live_target_bytes = (size_t)(u << 20);
            break;
        case OPT_MAX_OBJECTS:
            if (!parse_u64_arg(optarg, "--max-objects", &u)) return false;
            opt->workload.max_live_objects = (uint32_t)u;
            break;
        case OPT_SIZES:
            opt->sizes = optarg;
            break;
        case OPT_MIN_SIZE:
            if (!parse_u64_arg(optarg, "--min-size", &u)) return false;
            opt->min_size = (size_t)u;
            break;
        case OPT_MAX_SIZE:
            if (!parse_u64_arg(optarg, "--max-size", &u)) return false;
            opt->max_size = (size_t)u;
            break;
        case OPT_LIFETIME:
            if (!atl_lifetime_policy_parse(optarg, &opt->workload.lifetime_policy)) {
                fprintf(stderr, "atl-harness: --lifetime expects random, fifo or "
                                "lifo, got \"%s\"\n", optarg);
                return false;
            }
            break;
        case OPT_XFREE:
            if (!parse_double_arg(optarg, "--cross-thread-free", &d)) return false;
            opt->workload.cross_thread_free_fraction = d;
            break;
        case OPT_CALLOC:
            if (!parse_double_arg(optarg, "--calloc", &d)) return false;
            opt->workload.calloc_fraction = d;
            break;
        case OPT_REALLOC:
            if (!parse_double_arg(optarg, "--realloc", &d)) return false;
            opt->workload.realloc_fraction = d;
            break;
        case OPT_TOUCH:
            if (!parse_double_arg(optarg, "--touch", &d)) return false;
            opt->workload.touch_fraction = d;
            break;
        case OPT_RATE:
            if (!parse_u64_arg(optarg, "--rate", &u)) return false;
            opt->workload.target_ops_per_sec = u;
            break;
        case OPT_SEED:
            if (!parse_u64_arg(optarg, "--seed", &u)) return false;
            opt->workload.seed = u;
            opt->precondition.seed = u;
            break;
        case OPT_NO_PIN:
            opt->workload.pin_threads = false;
            break;

        case OPT_FRAG_INTENSITY:
            if (!parse_double_arg(optarg, "--frag-intensity", &d)) return false;
            opt->precondition.intensity = d;
            break;
        case OPT_FRAG_RETAIN:
            if (!parse_double_arg(optarg, "--frag-retain", &d)) return false;
            opt->precondition.retain_fraction = d;
            break;
        case OPT_FRAG_FOOTPRINT:
            if (!parse_u64_arg(optarg, "--frag-footprint-mb", &u)) return false;
            opt->precondition.footprint_bytes = (size_t)(u << 20);
            break;

        case OPT_OUTLIER_THRESHOLD:
            if (!parse_u64_arg(optarg, "--outlier-threshold", &u)) return false;
            opt->workload.outlier_threshold_ns = u;
            break;
        case OPT_OUTLIER_CAPACITY:
            if (!parse_u64_arg(optarg, "--outlier-capacity", &u)) return false;
            opt->workload.outlier_capacity = (uint32_t)u;
            break;
        case OPT_NO_FAULTS:
            opt->workload.capture_faults = false;
            break;
        case OPT_FAULT_REFRESH:
            if (!parse_u64_arg(optarg, "--fault-refresh", &u)) return false;
            opt->workload.fault_refresh_ops = (uint32_t)u;
            break;

        case OPT_EXPECT_ALLOCATOR:
            opt->expect_allocator = optarg;
            break;
        case OPT_EXPECT_LIMIT:
            if (!parse_u64_arg(optarg, "--expect-limit", &u)) return false;
            opt->expect_limit = u;
            break;
        case OPT_EXPECT_HIGH:
            if (!parse_u64_arg(optarg, "--expect-high", &u)) return false;
            opt->expect_high = u;
            break;
        case OPT_MU:
            if (!parse_double_arg(optarg, "--mu", &d)) return false;
            opt->mu = d;
            break;
        case OPT_BASIS:
            opt->limit_basis = optarg;
            break;

        case OPT_OUT:
            opt->out_path = optarg;
            break;
        case OPT_RUN_ID:
            opt->run_id = optarg;
            break;
        case OPT_LABEL:
            opt->label = optarg;
            break;
        case OPT_QUIET:
            opt->quiet = true;
            break;

        default:
            usage(stderr);
            return false;
        }
    }

    if (optind < argc) {
        fprintf(stderr, "atl-harness: unexpected argument \"%s\"\n", argv[optind]);
        return false;
    }
    return true;
}

static void print_summary(FILE *out,
                          const atl_allocator_id *alloc,
                          const atl_cgroup *cg,
                          const atl_clock_cal *clk,
                          const atl_workload_result *r,
                          const atl_precondition_result *pre,
                          bool usable,
                          const char *reason)
{
    fprintf(out, "\n");
    fprintf(out, "allocator     %s %s\n", alloc->name, alloc->version);
    fprintf(out, "cgroup        %s", atl_cgroup_version_name(cg->version));
    if (cg->limit_bytes == ATL_CGROUP_UNLIMITED)
        fprintf(out, ", no limit\n");
    else
        fprintf(out, ", limit %.1f MB\n", (double)cg->limit_bytes / (1024 * 1024));
    fprintf(out, "clock floor   p50 %llu ns, p99.9 %llu ns, max %llu ns\n",
            (unsigned long long)clk->overhead_p50_ns,
            (unsigned long long)clk->overhead_p999_ns,
            (unsigned long long)clk->overhead_max_ns);

    if (pre && pre->allocated_objects > 0)
        fprintf(out, "precondition  block %u of %u, %llu objects live, phi %.3f\n",
                pre->block, pre->group,
                (unsigned long long)pre->retained_objects,
                pre->fragmentation);

    fprintf(out, "operations    %llu in %.2f s (%.0f/s)\n",
            (unsigned long long)r->ops_total,
            (double)r->elapsed_ns / 1e9,
            (double)r->ops_total / ((double)r->elapsed_ns / 1e9));

    static const char *ops[] = {"malloc", "calloc", "realloc", "free", "touch"};
    fprintf(out, "\n%-9s %10s %8s %8s %9s %10s %12s\n",
            "op", "count", "p50", "p99", "p99.9", "p99.99", "max");
    for (int i = 0; i < ATL_OP__COUNT; i++) {
        const atl_hist *h = r->latency[i];
        if (!h || atl_hist_count(h) == 0)
            continue;
        fprintf(out, "%-9s %10llu %8llu %8llu %9llu %10llu %12llu\n",
                ops[i],
                (unsigned long long)atl_hist_count(h),
                (unsigned long long)atl_hist_value_at_quantile(h, 0.5),
                (unsigned long long)atl_hist_value_at_quantile(h, 0.99),
                (unsigned long long)atl_hist_value_at_quantile(h, 0.999),
                (unsigned long long)atl_hist_value_at_quantile(h, 0.9999),
                (unsigned long long)atl_hist_max(h));
    }
    if (r->response && atl_hist_count(r->response) > 0)
        fprintf(out, "%-9s %10llu %8llu %8llu %9llu %10llu %12llu\n",
                "response",
                (unsigned long long)atl_hist_count(r->response),
                (unsigned long long)atl_hist_value_at_quantile(r->response, 0.5),
                (unsigned long long)atl_hist_value_at_quantile(r->response, 0.99),
                (unsigned long long)atl_hist_value_at_quantile(r->response, 0.999),
                (unsigned long long)atl_hist_value_at_quantile(r->response, 0.9999),
                (unsigned long long)atl_hist_max(r->response));

    fprintf(out, "\noutliers      %u captured", r->outliers.count);
    if (r->outliers.dropped)
        fprintf(out, ", %llu DROPPED", (unsigned long long)r->outliers.dropped);
    fprintf(out, " (threshold %llu ns)\n",
            (unsigned long long)r->outliers.threshold_ns);

    if (r->allocation_failures)
        fprintf(out, "alloc failed  %llu times\n",
                (unsigned long long)r->allocation_failures);

    if (!usable)
        fprintf(out, "\nUNUSABLE: %s\n", reason ? reason : "unspecified");
    fprintf(out, "\n");
}

int main(int argc, char **argv)
{
    atl_options opt;
    if (!parse_options(argc, argv, &opt))
        return 2;

    char err[512] = {0};

    /* 1. Calibrate before doing anything else, while the process is quiet. */
    atl_clock_cal clock_cal = atl_clock_calibrate(200000);

    /* 2. Ask the process which allocator it actually has. */
    atl_allocator_id alloc;
    atl_allocid_detect(&alloc);

    if (opt.expect_allocator) {
        atl_allocator_kind expected;
        if (!atl_allocator_kind_parse(opt.expect_allocator, &expected)) {
            fprintf(stderr, "atl-harness: unknown allocator name \"%s\"\n",
                    opt.expect_allocator);
            return 2;
        }
        if (alloc.kind != expected) {
            /* The run is refused rather than recorded. A campaign where two
             * cells are secretly the same allocator would be clean,
             * reproducible and entirely wrong. */
            fprintf(stderr,
                    "atl-harness: expected allocator %s but the process is "
                    "running %s (%s). The preload probably did not take "
                    "effect.\n",
                    opt.expect_allocator, alloc.name, alloc.library_path);
            return 3;
        }
    }

    /* 3. Is page-return attribution available for this allocator? */
    bool preload_available = atl_preload_available();
    bool preload_effective = preload_available && atl_preload_probe_effective();

    atl_cgroup cgroup;
    atl_cgroup_detect(&cgroup);

    if (opt.expect_limit != ATL_CGROUP_UNLIMITED) {
        uint64_t observed = cgroup.limit_bytes;
        uint64_t diff = (observed > opt.expect_limit)
                      ? observed - opt.expect_limit
                      : opt.expect_limit - observed;
        if (observed == ATL_CGROUP_UNLIMITED || diff > opt.expect_limit / 100) {
            fprintf(stderr,
                    "atl-harness: expected a memory limit of %llu bytes but the "
                    "cgroup in force reports %s. Refusing to record a run whose "
                    "conditions are not the ones requested.\n",
                    (unsigned long long)opt.expect_limit,
                    observed == ATL_CGROUP_UNLIMITED ? "no limit" : "a different one");
            return 4;
        }
    }

    atl_sizedist *dist = atl_sizedist_parse(opt.sizes, opt.min_size, opt.max_size,
                                            err, sizeof(err));
    if (!dist) {
        fprintf(stderr, "atl-harness: %s\n", err);
        return 2;
    }

    if (!atl_workload_config_validate(&opt.workload, err, sizeof(err))) {
        fprintf(stderr, "atl-harness: %s\n", err);
        atl_sizedist_destroy(dist);
        return 2;
    }

    uint64_t started = atl_realtime_ns();

    /* 4. Precondition, and hold the survivors for the whole run -- they are
     *    the fragmentation. */
    atl_precondition_hold hold;
    atl_precondition_result pre_result;
    if (!atl_precondition_apply(&opt.precondition, dist, &hold, &pre_result,
                                err, sizeof(err))) {
        fprintf(stderr, "atl-harness: preconditioning failed: %s\n", err);
        atl_sizedist_destroy(dist);
        return 5;
    }

    /* 5. Snapshot, run, snapshot. */
    atl_vmstat vm_before, vm_after, vm_delta;
    atl_vmstat_read(&vm_before);
    atl_cgroup_sample cg_before, cg_after, cg_delta;
    atl_cgroup_sample_read(&cgroup, &cg_before);

    atl_workload_result result;
    bool ran = atl_workload_run(&opt.workload, dist, &result, err, sizeof(err));

    atl_vmstat_read(&vm_after);
    atl_vmstat_delta(&vm_before, &vm_after, &vm_delta);
    atl_cgroup_sample_read(&cgroup, &cg_after);
    atl_cgroup_sample_delta(&cg_before, &cg_after, &cg_delta);

    atl_memstat mem_after;
    atl_memstat_read(&mem_after);
    atl_smaps_rollup smaps_after;
    atl_smaps_rollup_read(&smaps_after);

    if (!ran) {
        fprintf(stderr, "atl-harness: run failed: %s\n", err);
        atl_precondition_release(&hold);
        atl_sizedist_destroy(dist);
        return 6;
    }

    /* The fragmentation at the end of the run, counting both the retained
     * preconditioning objects and the workload's own live set. */
    double final_phi = 0.0;
    bool final_phi_valid = atl_precondition_measure(
        pre_result.retained_bytes + result.final_live_bytes, &final_phi, NULL);

    /* 6. Assess and record. */
    const char *reason = NULL;
    bool usable = atl_runrecord_assess(&result, &cgroup, opt.expect_limit,
                                       opt.expect_high, &reason);

    atl_environment env;
    atl_environment_capture(&env);

    atl_runrecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.run_id = opt.run_id;
    rec.label = opt.label;
    rec.started_realtime_ns = started;
    rec.finished_realtime_ns = atl_realtime_ns();
    rec.environment = &env;
    rec.allocator = &alloc;
    rec.clock = &clock_cal;
    rec.cgroup = &cgroup;
    rec.cgroup_before = &cg_before;
    rec.cgroup_delta = &cg_delta;
    rec.vmstat_delta = &vm_delta;
    rec.memstat_after = &mem_after;
    rec.smaps_after = &smaps_after;
    rec.workload_config = &opt.workload;
    rec.workload_result = &result;
    rec.precondition_config = &opt.precondition;
    rec.precondition_result = &pre_result;
    rec.sizedist = dist;
    rec.final_fragmentation = final_phi;
    rec.final_fragmentation_valid = final_phi_valid;
    rec.mu = opt.mu;
    rec.limit_basis = opt.limit_basis;
    rec.preload_available = preload_available;
    rec.preload_effective = preload_effective;
    rec.preload_version = (preload_available && atl_preload_version)
                        ? atl_preload_version() : "";
    rec.usable = usable;
    rec.unusable_reason = reason;

    FILE *out = stdout;
    if (opt.out_path) {
        out = fopen(opt.out_path, "w");
        if (!out) {
            fprintf(stderr, "atl-harness: cannot write %s: %s\n",
                    opt.out_path, strerror(errno));
            atl_precondition_release(&hold);
            atl_workload_result_destroy(&result);
            atl_sizedist_destroy(dist);
            return 7;
        }
    }

    atl_runrecord_write(&rec, out);
    if (out != stdout)
        fclose(out);

    if (!opt.quiet)
        print_summary(stderr, &alloc, &cgroup, &clock_cal, &result, &pre_result,
                      usable, reason);

    /* The preconditioning survivors are released only now: freeing them
     * earlier would let the allocator coalesce and the fragmented state would
     * evaporate before the run finished. */
    atl_precondition_release(&hold);
    atl_workload_result_destroy(&result);
    atl_sizedist_destroy(dist);

    /* A completed but unusable run exits non-zero so the orchestrator notices
     * without parsing the record. The record is still written, because the
     * reason it was unusable is itself worth keeping. */
    return usable ? 0 : 1;
}
