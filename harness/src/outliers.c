#include "atl/outliers.h"

#include <stdlib.h>
#include <string.h>

const char *atl_op_name(atl_op op)
{
    switch (op) {
    case ATL_OP_MALLOC:  return "malloc";
    case ATL_OP_CALLOC:  return "calloc";
    case ATL_OP_REALLOC: return "realloc";
    case ATL_OP_FREE:    return "free";
    case ATL_OP_TOUCH:   return "touch";
    default:             return "unknown";
    }
}

bool atl_outliers_init(atl_outlier_buf *buf, uint32_t capacity, uint64_t threshold_ns)
{
    memset(buf, 0, sizeof(*buf));
    if (capacity == 0) {
        /* A zero-capacity buffer is a legitimate configuration: it means
         * "collect percentiles but skip attribution", which is what the
         * harness-validation runs want. */
        buf->threshold_ns = threshold_ns;
        return true;
    }

    buf->items = calloc(capacity, sizeof(atl_outlier));
    if (!buf->items)
        return false;

    /* Touch every page now, so the first outlier of the run does not pay a
     * page fault inside the capture path and get recorded as slower than it
     * was. The buffer is the one piece of memory whose faults would land
     * directly on the measurement. */
    memset(buf->items, 0, (size_t)capacity * sizeof(atl_outlier));

    buf->capacity = capacity;
    buf->threshold_ns = threshold_ns;
    return true;
}

void atl_outliers_destroy(atl_outlier_buf *buf)
{
    free(buf->items);
    memset(buf, 0, sizeof(*buf));
}

void atl_outliers_reset(atl_outlier_buf *buf)
{
    buf->count = 0;
    buf->dropped = 0;
}

bool atl_outliers_record(atl_outlier_buf *buf, const atl_outlier *ev)
{
    if (buf->count >= buf->capacity) {
        /* Deliberately not a ring buffer. Overwriting the oldest entries would
         * silently bias the capture toward the end of the run, and the bias
         * would be invisible. Dropping and counting is honest: the analysis
         * can see that this run's attribution sample is incomplete and refuse
         * to quote shares from it. */
        buf->dropped++;
        return false;
    }
    buf->items[buf->count++] = *ev;
    return true;
}

static void write_one(const atl_outlier *o, FILE *out)
{
    fprintf(out,
            "{\"t\":%llu,\"lat\":%llu,\"op\":\"%s\",\"size\":%llu,\"thread\":%u,"
            "\"minflt\":%llu,\"majflt\":%llu,"
            "\"madvise\":%llu,\"munmap\":%llu,\"mmap\":%llu,"
            "\"contended\":%llu,\"preempted\":%llu,\"blocked\":%llu,"
            "\"fwin\":%u}",
            (unsigned long long)o->t_start_ns,
            (unsigned long long)o->latency_ns,
            atl_op_name((atl_op)o->op),
            (unsigned long long)o->size,
            o->thread_index,
            (unsigned long long)o->minflt_delta,
            (unsigned long long)o->majflt_delta,
            (unsigned long long)o->madvise_delta,
            (unsigned long long)o->munmap_delta,
            (unsigned long long)o->mmap_delta,
            (unsigned long long)o->contended_delta,
            (unsigned long long)o->preempted_delta,
            (unsigned long long)o->blocked_delta,
            o->faults_window_ops);
}

void atl_outliers_write_json(const atl_outlier_buf *buf, FILE *out)
{
    fputc('[', out);
    for (uint32_t i = 0; i < buf->count; i++) {
        if (i)
            fputc(',', out);
        write_one(&buf->items[i], out);
    }
    fputc(']', out);
}

void atl_outliers_write_jsonl(const atl_outlier_buf *buf, FILE *out)
{
    for (uint32_t i = 0; i < buf->count; i++) {
        write_one(&buf->items[i], out);
        fputc('\n', out);
    }
}
