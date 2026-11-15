#define _GNU_SOURCE
#include "atl/runrecord.h"

#include "atl/jsonw.h"
#include "atl/preload_api.h"

#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

/* ----------------------------------------------------------- environment */

static void read_trimmed(const char *path, char *out, size_t out_len)
{
    out[0] = '\0';
    char buf[ATL_ENV_STR_MAX * 2];
    if (atl_read_file(path, buf, sizeof(buf)) < 0)
        return;

    /* Strip the trailing newline and any trailing spaces; these files are
     * written for humans and the stray whitespace shows up in every record. */
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    /* The read buffer is deliberately larger than the destination, so that a
     * long sysfs value is detected rather than silently read short. Copying by
     * hand rather than through snprintf makes the bound explicit and keeps the
     * compiler from having to reason about a runtime precision. */
    if (n >= out_len)
        n = out_len - 1;
    memcpy(out, buf, n);
    out[n] = '\0';
}

static void read_cpu_model(char *out, size_t out_len)
{
    out[0] = '\0';
    static char buf[65536];
    if (atl_read_file("/proc/cpuinfo", buf, sizeof(buf)) < 0)
        return;

    const char *p = strstr(buf, "model name");
    if (!p)
        return;
    p = strchr(p, ':');
    if (!p)
        return;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    const char *eol = strchr(p, '\n');
    size_t len = eol ? (size_t)(eol - p) : strlen(p);
    if (len >= out_len)
        len = out_len - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

void atl_environment_capture(atl_environment *env)
{
    memset(env, 0, sizeof(*env));

    struct utsname uts;
    if (uname(&uts) == 0) {
        snprintf(env->kernel_release, sizeof(env->kernel_release), "%s", uts.release);
        snprintf(env->kernel_version, sizeof(env->kernel_version), "%s", uts.version);
        /* utsname fields are fixed-size arrays that need not be NUL
         * terminated when full, so the copy is bounded explicitly rather than
         * left to snprintf to infer. */
        snprintf(env->machine, sizeof(env->machine), "%.63s", uts.machine);
        /* A virtualised kernel bounds what these numbers generalise to, so it
         * is detected and stated rather than left for a reader to infer from
         * the release string. */
        env->is_wsl = (strstr(uts.release, "microsoft") != NULL) ||
                      (strstr(uts.release, "WSL") != NULL);
    }

    read_cpu_model(env->cpu_model, sizeof(env->cpu_model));
    env->cpu_count = sysconf(_SC_NPROCESSORS_ONLN);
    env->page_size = sysconf(_SC_PAGESIZE);

    read_trimmed("/sys/kernel/mm/transparent_hugepage/enabled",
                 env->thp_enabled, sizeof(env->thp_enabled));
    read_trimmed("/sys/kernel/mm/transparent_hugepage/defrag",
                 env->thp_defrag, sizeof(env->thp_defrag));
    read_trimmed("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor",
                 env->scaling_governor, sizeof(env->scaling_governor));

    char loadbuf[128];
    if (atl_read_file("/proc/loadavg", loadbuf, sizeof(loadbuf)) >= 0)
        env->load_average_1min = strtod(loadbuf, NULL);
}

void atl_environment_write_json(const atl_environment *env, FILE *out)
{
    atl_json j;
    atl_json_init(&j, out, false);
    atl_json_object_begin(&j);
    atl_json_kv_str(&j, "kernel_release", env->kernel_release);
    atl_json_kv_str(&j, "kernel_version", env->kernel_version);
    atl_json_kv_str(&j, "machine", env->machine);
    atl_json_kv_str(&j, "cpu_model", env->cpu_model);
    atl_json_kv_i64(&j, "cpu_count", env->cpu_count);
    atl_json_kv_i64(&j, "page_size", env->page_size);
    atl_json_kv_str(&j, "thp_enabled", env->thp_enabled);
    atl_json_kv_str(&j, "thp_defrag", env->thp_defrag);
    atl_json_kv_str(&j, "scaling_governor", env->scaling_governor);
    atl_json_kv_bool(&j, "is_wsl", env->is_wsl);
    atl_json_kv_double(&j, "load_average_1min", env->load_average_1min);
    atl_json_object_end(&j);
}

/* ------------------------------------------------------------- assessment */

bool atl_runrecord_assess(const atl_workload_result *result,
                          const atl_cgroup *cgroup,
                          uint64_t intended_max_bytes,
                          uint64_t intended_high_bytes,
                          const char **reason_out)
{
    const char *reason = NULL;

    /* A histogram that overflowed has a truncated tail, and the tail is the
     * measurement. This can only happen above 60 s, so it means something
     * pathological, but it must never pass silently. */
    for (int i = 0; i < ATL_OP__COUNT && !reason; i++)
        if (result->latency[i] && result->latency[i]->overflow_count > 0)
            reason = "a latency histogram overflowed: the tail is truncated";

    /* Dropped outliers are deliberately NOT fatal.
     *
     * The comment here used to say the analysis distinguishes "unusable for
     * attribution" from "unusable outright", while this code made no such
     * distinction and rejected the run. That cost real data: jemalloc at
     * dirty_decay_ms:0 releases pages so aggressively that all three of its
     * repetitions produced a quarter of a million above-threshold events in
     * fifteen seconds, overflowed a buffer sized for twenty thousand per
     * thread, and were thrown away entirely -- along with their latency
     * distributions, which were complete and unaffected.
     *
     * The bias is real but confined: the buffer fills in time order, so it
     * keeps early events and drops late ones. That skews the mechanism
     * shares and nothing else. The percentiles come from the histograms,
     * which have no capacity limit.
     *
     * The overflow is reported in the record as outliers.dropped, and the
     * analysis excludes such a run from the attribution shares while still
     * reporting its latency. An overflow this large is itself a result about
     * the configuration that produced it. */

    /* The decisive check. If a limit was intended and the cgroup does not
     * report it, the run measured something other than what the record would
     * claim. A run reporting a limit that was never applied is worse than a
     * failed run, because the numbers look valid.
     *
     * Whichever knob was asked for is the one checked. The campaign drives
     * pressure with memory.high, which throttles and reclaims rather than
     * killing; memory.max is then set far above it purely as a runaway guard.
     * Checking memory.max against the intended pressure would compare against
     * the wrong number entirely. */
    const bool want_high = intended_high_bytes != ATL_CGROUP_UNLIMITED;
    const bool want_max = intended_max_bytes != ATL_CGROUP_UNLIMITED;

    if (!reason && (want_high || want_max)) {
        if (!cgroup || cgroup->version == ATL_CGROUP_NONE || !cgroup->readable) {
            reason = "a memory limit was intended but no readable cgroup was found";
        } else {
            uint64_t expected = want_high ? intended_high_bytes : intended_max_bytes;
            uint64_t observed = want_high ? cgroup->high_bytes : cgroup->limit_bytes;

            if (observed == ATL_CGROUP_UNLIMITED) {
                reason = "a memory limit was intended but the cgroup reports none";
            } else {
                /* One percent tolerance: the kernel rounds the value it is
                 * given to a page boundary. */
                uint64_t diff = (observed > expected) ? observed - expected
                                                      : expected - observed;
                if (diff > expected / 100)
                    reason = "the cgroup limit in force differs from the one intended";
            }
        }
    }

    if (!reason && result->ops_total == 0)
        reason = "the run completed without performing any operations";

    if (reason_out)
        *reason_out = reason;
    return reason == NULL;
}

/* ----------------------------------------------------------- the record */

static void write_hist(atl_json *j, const char *key, const atl_hist *h, FILE *out)
{
    atl_json_key(j, key);
    if (h)
        atl_hist_write_json(h, out);
    else
        fputs("null", out);
    /* The histogram serialises itself straight to the stream, so the writer is
     * told a value was produced. */
    j->need_comma[j->depth] = true;
}

static void write_percentiles(atl_json *j, const atl_hist *h)
{
    static const double qs[] = {0.5, 0.9, 0.99, 0.999, 0.9999};
    static const char *names[] = {"p50", "p90", "p99", "p999", "p9999"};

    atl_json_object_begin(j);
    if (h && atl_hist_count(h) > 0) {
        atl_json_kv_u64(j, "count", atl_hist_count(h));
        atl_json_kv_double(j, "mean", atl_hist_mean(h));
        for (size_t i = 0; i < sizeof(qs) / sizeof(qs[0]); i++)
            atl_json_kv_u64(j, names[i], atl_hist_value_at_quantile(h, qs[i]));

        /* The extremes come from the exactly tracked values, not from the
         * bucket arithmetic.
         *
         * Asking the histogram for the value at quantile 1.0 returns the top
         * of the bucket the maximum fell into, which overstates it by up to
         * one bucket width -- for a 546 us sample that is a few hundred
         * nanoseconds of pure rounding. Since the true minimum and maximum are
         * tracked exactly anyway, reporting them is both more accurate and
         * less confusing than reporting a rounded figure under the same name. */
        atl_json_kv_u64(j, "min", atl_hist_min(h));
        atl_json_kv_u64(j, "max", atl_hist_max(h));
    } else {
        atl_json_kv_u64(j, "count", 0);
    }
    atl_json_object_end(j);
}

void atl_runrecord_write(const atl_runrecord *rec, FILE *out)
{
    atl_json j;
    atl_json_init(&j, out, true);

    atl_json_object_begin(&j);

    atl_json_kv_str(&j, "schema", "atl-runrecord-1");
    atl_json_kv_str(&j, "run_id", rec->run_id ? rec->run_id : "");
    atl_json_kv_str(&j, "label", rec->label ? rec->label : "");
    atl_json_kv_u64(&j, "started_realtime_ns", rec->started_realtime_ns);
    atl_json_kv_u64(&j, "finished_realtime_ns", rec->finished_realtime_ns);
    atl_json_kv_bool(&j, "usable", rec->usable);
    if (rec->unusable_reason)
        atl_json_kv_str(&j, "unusable_reason", rec->unusable_reason);
    else
        atl_json_kv_null(&j, "unusable_reason");

    /* ---- environment ---- */
    if (rec->environment) {
        atl_json_key(&j, "environment");
        atl_environment_write_json(rec->environment, out);
        j.need_comma[j.depth] = true;
    }

    /* ---- allocator ---- */
    if (rec->allocator) {
        atl_json_key(&j, "allocator");
        atl_allocid_write_json(rec->allocator, out);
        j.need_comma[j.depth] = true;
    }

    /* ---- interposer ---- */
    atl_json_key(&j, "interposer");
    atl_json_object_begin(&j);
    atl_json_kv_bool(&j, "available", rec->preload_available);
    atl_json_kv_bool(&j, "wired", rec->preload_wired);
    /* Whether this allocator is visible to the interposer is a measurement
     * over the whole run, not a capability tested in advance. An absence
     * means either that the allocator bypasses libc -- glibc calls mmap
     * through an internal alias that symbol interposition cannot reach -- or
     * that it managed no pages at all during the run. Reporting it next to
     * the wired flag keeps "no page returns observed" from being read as "no
     * page returns happened". */
    atl_json_kv_bool(&j, "observed_events",
                     rec->workload_result != NULL &&
                     (rec->workload_result->mmap_calls
                      + rec->workload_result->munmap_calls
                      + rec->workload_result->madvise_calls) > 0);
    atl_json_kv_str(&j, "version", rec->preload_version ? rec->preload_version : "");
    atl_json_object_end(&j);

    /* ---- clock calibration ---- */
    if (rec->clock) {
        atl_json_key(&j, "clock");
        atl_json_object_begin(&j);
        atl_json_kv_u64(&j, "resolution_ns", rec->clock->resolution_ns);
        atl_json_kv_u64(&j, "min_delta_ns", rec->clock->min_delta_ns);
        atl_json_kv_u64(&j, "overhead_p50_ns", rec->clock->overhead_p50_ns);
        atl_json_kv_u64(&j, "overhead_p99_ns", rec->clock->overhead_p99_ns);
        atl_json_kv_u64(&j, "overhead_p999_ns", rec->clock->overhead_p999_ns);
        atl_json_kv_u64(&j, "overhead_max_ns", rec->clock->overhead_max_ns);
        atl_json_kv_u64(&j, "zero_deltas", rec->clock->zero_deltas);
        atl_json_kv_u64(&j, "samples", rec->clock->samples);
        atl_json_object_end(&j);
    }

    /* ---- the pressure axis, as intended ---- */
    atl_json_key(&j, "pressure");
    atl_json_object_begin(&j);
    if (rec->mu >= 0.0)
        atl_json_kv_double(&j, "mu", rec->mu);
    else
        atl_json_kv_null(&j, "mu");
    atl_json_kv_str(&j, "basis",
                    (rec->limit_basis && rec->limit_basis[0]) ? rec->limit_basis
                                                              : "none");
    atl_json_object_end(&j);

    /* ---- cgroup ---- */
    if (rec->cgroup) {
        atl_json_key(&j, "cgroup");
        atl_cgroup_write_json(rec->cgroup, out);
        j.need_comma[j.depth] = true;
    }
    if (rec->cgroup_delta) {
        atl_json_key(&j, "cgroup_delta");
        atl_cgroup_sample_write_json(rec->cgroup_delta, out);
        j.need_comma[j.depth] = true;
    }

    /* ---- system counters ---- */
    if (rec->vmstat_delta) {
        const atl_vmstat *v = rec->vmstat_delta;
        atl_json_key(&j, "vmstat_delta");
        atl_json_object_begin(&j);
        atl_json_kv_bool(&j, "valid", v->valid);
        atl_json_kv_u64(&j, "pgfault", v->pgfault);
        atl_json_kv_u64(&j, "pgmajfault", v->pgmajfault);
        atl_json_kv_u64(&j, "pgscan_direct", v->pgscan_direct);
        atl_json_kv_u64(&j, "pgsteal_direct", v->pgsteal_direct);
        atl_json_kv_u64(&j, "pgscan_kswapd", v->pgscan_kswapd);
        atl_json_kv_u64(&j, "pgsteal_kswapd", v->pgsteal_kswapd);
        atl_json_kv_u64(&j, "allocstall", v->allocstall);
        atl_json_kv_u64(&j, "compact_stall", v->compact_stall);
        atl_json_kv_u64(&j, "thp_fault_alloc", v->thp_fault_alloc);
        atl_json_kv_u64(&j, "pswpin", v->pswpin);
        atl_json_kv_u64(&j, "pswpout", v->pswpout);
        atl_json_object_end(&j);
    }

    if (rec->memstat_after) {
        const atl_memstat *m = rec->memstat_after;
        atl_json_key(&j, "memory_after");
        atl_json_object_begin(&j);
        atl_json_kv_u64(&j, "vm_size_kb", m->vm_size_kb);
        atl_json_kv_u64(&j, "vm_rss_kb", m->vm_rss_kb);
        atl_json_kv_u64(&j, "vm_hwm_kb", m->vm_hwm_kb);
        atl_json_kv_u64(&j, "rss_anon_kb", m->rss_anon_kb);
        atl_json_kv_u64(&j, "rss_file_kb", m->rss_file_kb);
        atl_json_object_end(&j);
    }

    if (rec->smaps_after) {
        const atl_smaps_rollup *s = rec->smaps_after;
        atl_json_key(&j, "smaps_after");
        atl_json_object_begin(&j);
        atl_json_kv_bool(&j, "valid", s->valid);
        atl_json_kv_u64(&j, "rss_kb", s->rss_kb);
        atl_json_kv_u64(&j, "pss_kb", s->pss_kb);
        atl_json_kv_u64(&j, "anonymous_kb", s->anonymous_kb);
        atl_json_kv_u64(&j, "private_dirty_kb", s->private_dirty_kb);
        atl_json_kv_u64(&j, "anon_huge_pages_kb", s->anon_huge_pages_kb);
        atl_json_object_end(&j);
    }

    /* ---- workload configuration ---- */
    if (rec->workload_config) {
        const atl_workload_config *c = rec->workload_config;
        atl_json_key(&j, "workload");
        atl_json_object_begin(&j);
        atl_json_kv_u64(&j, "seed", c->seed);
        atl_json_kv_u64(&j, "threads", c->threads);
        atl_json_kv_u64(&j, "duration_ns", c->duration_ns);
        atl_json_kv_u64(&j, "warmup_ns", c->warmup_ns);
        atl_json_kv_u64(&j, "live_target_bytes", c->live_target_bytes);
        atl_json_kv_u64(&j, "max_live_objects", c->max_live_objects);
        atl_json_kv_double(&j, "cross_thread_free_fraction",
                           c->cross_thread_free_fraction);
        atl_json_kv_double(&j, "calloc_fraction", c->calloc_fraction);
        atl_json_kv_double(&j, "realloc_fraction", c->realloc_fraction);
        atl_json_kv_double(&j, "touch_fraction", c->touch_fraction);
        atl_json_kv_str(&j, "lifetime_policy",
                        atl_lifetime_policy_name(c->lifetime_policy));
        atl_json_kv_u64(&j, "target_ops_per_sec", c->target_ops_per_sec);
        atl_json_kv_u64(&j, "outlier_threshold_ns", c->outlier_threshold_ns);
        atl_json_kv_u64(&j, "outlier_capacity", c->outlier_capacity);
        atl_json_kv_bool(&j, "capture_faults", c->capture_faults);
        atl_json_kv_u64(&j, "fault_refresh_ops", c->fault_refresh_ops);
        atl_json_kv_bool(&j, "pin_threads", c->pin_threads);
        if (rec->sizedist) {
            atl_json_key(&j, "size_distribution");
            atl_sizedist_write_json(rec->sizedist, out);
            j.need_comma[j.depth] = true;
        }
        atl_json_object_end(&j);
    }

    /* ---- preconditioning ---- */
    if (rec->precondition_config && rec->precondition_result) {
        atl_json_key(&j, "precondition");
        atl_json_object_begin(&j);
        atl_json_kv_double(&j, "intensity", rec->precondition_config->intensity);
        atl_json_kv_double(&j, "retain_fraction",
                           rec->precondition_config->retain_fraction);
        atl_json_kv_u64(&j, "footprint_bytes",
                        rec->precondition_config->footprint_bytes);
        atl_json_kv_bool(&j, "touch", rec->precondition_config->touch);
        atl_json_key(&j, "result");
        atl_precondition_result_write_json(rec->precondition_result, out);
        j.need_comma[j.depth] = true;
        atl_json_object_end(&j);
    }

    /* ---- results ---- */
    if (rec->workload_result) {
        const atl_workload_result *r = rec->workload_result;
        atl_json_key(&j, "result");
        atl_json_object_begin(&j);

        atl_json_kv_u64(&j, "elapsed_ns", r->elapsed_ns);
        atl_json_kv_u64(&j, "ops_total", r->ops_total);
        atl_json_kv_u64(&j, "bytes_allocated", r->bytes_allocated);
        atl_json_kv_u64(&j, "bytes_freed", r->bytes_freed);
        atl_json_kv_u64(&j, "cross_thread_frees", r->cross_thread_frees);
        atl_json_kv_u64(&j, "handoff_queue_full", r->handoff_queue_full);
        atl_json_kv_u64(&j, "handoff_contended", r->handoff_contended);
        atl_json_kv_u64(&j, "allocation_failures", r->allocation_failures);
        atl_json_kv_u64(&j, "peak_live_bytes", r->peak_live_bytes);
        atl_json_kv_u64(&j, "instrumentation_bytes", r->instrumentation_bytes);
        atl_json_kv_u64(&j, "final_live_bytes", r->final_live_bytes);
        atl_json_kv_u64(&j, "mmap_calls", r->mmap_calls);
        atl_json_kv_u64(&j, "munmap_calls", r->munmap_calls);
        atl_json_kv_u64(&j, "madvise_calls", r->madvise_calls);
        atl_json_kv_u64(&j, "madvise_dontneed_calls", r->madvise_dontneed_calls);

        if (rec->final_fragmentation_valid)
            atl_json_kv_double(&j, "final_fragmentation", rec->final_fragmentation);
        else
            atl_json_kv_null(&j, "final_fragmentation");

        /* Percentile summaries first, for anyone reading the file directly,
         * then the raw histograms, which is what the analysis actually uses
         * and what makes these records re-analysable at other percentiles
         * without re-running anything. */
        atl_json_key(&j, "percentiles");
        atl_json_object_begin(&j);
        for (int i = 0; i < ATL_OP__COUNT; i++) {
            atl_json_key(&j, atl_op_name((atl_op)i));
            write_percentiles(&j, r->latency[i]);
        }
        atl_json_key(&j, "response");
        write_percentiles(&j, r->response);
        atl_json_object_end(&j);

        atl_json_key(&j, "histograms");
        atl_json_object_begin(&j);
        for (int i = 0; i < ATL_OP__COUNT; i++)
            write_hist(&j, atl_op_name((atl_op)i), r->latency[i], out);
        write_hist(&j, "response", r->response, out);
        atl_json_object_end(&j);

        atl_json_key(&j, "outliers");
        atl_json_object_begin(&j);
        atl_json_kv_u64(&j, "captured", r->outliers.count);
        atl_json_kv_u64(&j, "dropped", r->outliers.dropped);
        atl_json_kv_u64(&j, "threshold_ns", r->outliers.threshold_ns);
        atl_json_key(&j, "events");
        atl_outliers_write_json(&r->outliers, out);
        j.need_comma[j.depth] = true;
        atl_json_object_end(&j);

        atl_json_object_end(&j);
    }

    atl_json_object_end(&j);
    fputc('\n', out);
}
