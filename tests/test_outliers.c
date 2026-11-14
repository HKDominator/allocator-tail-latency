/* Tests for the outlier capture buffer.
 *
 * Small module, but two of its properties are load-bearing for the results:
 * it must never allocate while recording, and it must make overflow visible.
 *
 * Overflow matters more than it looks. The buffer fills in time order, so
 * dropping on overflow means keeping the early outliers and discarding the
 * late ones. In a pressure run that is exactly backwards -- pressure builds
 * over the run, so the discarded events are the most informative ones. A run
 * that dropped anything has a biased attribution sample, and the only way the
 * analysis can know that is if the drop count survives into the record.
 */
#include "atl_test.h"
#include "atl/outliers.h"

static atl_outlier make_event(uint64_t latency, uint32_t thread)
{
    atl_outlier ev;
    memset(&ev, 0, sizeof(ev));
    ev.t_start_ns = 1000 + latency;
    ev.latency_ns = latency;
    ev.op = ATL_OP_MALLOC;
    ev.size = 4096;
    ev.thread_index = thread;
    ev.minflt_delta = 3;
    ev.madvise_delta = 1;
    ev.faults_window_ops = 1;
    return ev;
}

static void test_init_and_threshold(void)
{
    ATL_TEST_CASE("the threshold decides what counts as interesting");
    atl_outlier_buf buf;
    ATL_CHECK(atl_outliers_init(&buf, 128, 50000));
    ATL_CHECK(buf.items != NULL);
    ATL_CHECK_EQ_U64(buf.capacity, 128);
    ATL_CHECK_EQ_U64(buf.count, 0);
    ATL_CHECK_EQ_U64(buf.dropped, 0);

    ATL_CHECK(!atl_outliers_interesting(&buf, 49999));
    ATL_CHECK(atl_outliers_interesting(&buf, 50000));
    ATL_CHECK(atl_outliers_interesting(&buf, 1000000));

    atl_outliers_destroy(&buf);
    ATL_CHECK(buf.items == NULL);
}

static void test_zero_capacity_is_valid(void)
{
    ATL_TEST_CASE("a zero-capacity buffer is a valid configuration");
    /* "Collect percentiles but skip attribution" is what the harness
     * validation runs want, and it must not be a special case everywhere
     * else. */
    atl_outlier_buf buf;
    ATL_CHECK(atl_outliers_init(&buf, 0, 1000));
    ATL_CHECK_EQ_U64(buf.capacity, 0);

    atl_outlier ev = make_event(999999, 0);
    ATL_CHECK(!atl_outliers_record(&buf, &ev));
    ATL_CHECK_EQ_U64(buf.count, 0);
    ATL_CHECK_EQ_U64(buf.dropped, 1);

    atl_outliers_destroy(&buf);
}

static void test_recording_preserves_events(void)
{
    ATL_TEST_CASE("recorded events come back unchanged and in order");
    atl_outlier_buf buf;
    ATL_CHECK(atl_outliers_init(&buf, 64, 100));

    for (uint32_t i = 0; i < 10; i++) {
        atl_outlier ev = make_event(1000 + i, i);
        ATL_CHECK(atl_outliers_record(&buf, &ev));
    }
    ATL_CHECK_EQ_U64(buf.count, 10);
    ATL_CHECK_EQ_U64(buf.dropped, 0);

    for (uint32_t i = 0; i < 10; i++) {
        ATL_CHECK_EQ_U64(buf.items[i].latency_ns, 1000 + i);
        ATL_CHECK_EQ_U64(buf.items[i].thread_index, i);
        ATL_CHECK_EQ_U64(buf.items[i].minflt_delta, 3);
        ATL_CHECK_EQ_U64(buf.items[i].madvise_delta, 1);
    }

    atl_outliers_destroy(&buf);
}

static void test_overflow_drops_and_counts(void)
{
    ATL_TEST_CASE("overflow drops the newest and counts every loss");
    atl_outlier_buf buf;
    ATL_CHECK(atl_outliers_init(&buf, 4, 100));

    for (uint32_t i = 0; i < 10; i++) {
        atl_outlier ev = make_event(2000 + i, i);
        bool ok = atl_outliers_record(&buf, &ev);
        ATL_CHECK_MSG(ok == (i < 4), "event %u: recorded=%d", i, (int)ok);
    }

    ATL_CHECK_EQ_U64(buf.count, 4);
    ATL_CHECK_EQ_U64(buf.dropped, 6);

    /* Not a ring buffer: the first four survive. Overwriting instead would
     * bias the capture toward the end of the run invisibly, whereas dropping
     * biases it toward the start *and says so*. */
    for (uint32_t i = 0; i < 4; i++)
        ATL_CHECK_EQ_U64(buf.items[i].latency_ns, 2000 + i);

    atl_outliers_destroy(&buf);
}

static void test_reset(void)
{
    ATL_TEST_CASE("reset clears counts without reallocating");
    atl_outlier_buf buf;
    ATL_CHECK(atl_outliers_init(&buf, 8, 100));
    atl_outlier *items_before = buf.items;

    for (int i = 0; i < 20; i++) {
        atl_outlier ev = make_event(3000, 0);
        atl_outliers_record(&buf, &ev);
    }
    ATL_CHECK(buf.count > 0 && buf.dropped > 0);

    atl_outliers_reset(&buf);
    ATL_CHECK_EQ_U64(buf.count, 0);
    ATL_CHECK_EQ_U64(buf.dropped, 0);
    ATL_CHECK_EQ_U64(buf.capacity, 8);
    ATL_CHECK_MSG(buf.items == items_before,
                  "reset reallocated the buffer");

    atl_outliers_destroy(&buf);
}

static void test_op_names(void)
{
    ATL_TEST_CASE("operation names round-trip into the record");
    ATL_CHECK(strcmp(atl_op_name(ATL_OP_MALLOC), "malloc") == 0);
    ATL_CHECK(strcmp(atl_op_name(ATL_OP_CALLOC), "calloc") == 0);
    ATL_CHECK(strcmp(atl_op_name(ATL_OP_REALLOC), "realloc") == 0);
    ATL_CHECK(strcmp(atl_op_name(ATL_OP_FREE), "free") == 0);
    ATL_CHECK(strcmp(atl_op_name(ATL_OP_TOUCH), "touch") == 0);
    ATL_CHECK(strcmp(atl_op_name((atl_op)99), "unknown") == 0);
}

static void test_serialisation(void)
{
    ATL_TEST_CASE("events serialise as JSON and as JSON lines");
    atl_outlier_buf buf;
    ATL_CHECK(atl_outliers_init(&buf, 8, 100));
    for (uint32_t i = 0; i < 3; i++) {
        atl_outlier ev = make_event(4000 + i, i);
        atl_outliers_record(&buf, &ev);
    }

    FILE *f = tmpfile();
    ATL_CHECK(f != NULL);
    if (!f) { atl_outliers_destroy(&buf); return; }

    atl_outliers_write_json(&buf, f);
    fflush(f);
    long len = ftell(f);
    rewind(f);
    char *text = malloc((size_t)len + 1);
    size_t got = fread(text, 1, (size_t)len, f);
    text[got] = '\0';

    ATL_CHECK(text[0] == '[');
    ATL_CHECK(text[got - 1] == ']');
    ATL_CHECK(strstr(text, "\"op\":\"malloc\"") != NULL);
    ATL_CHECK(strstr(text, "\"lat\":4000") != NULL);
    ATL_CHECK(strstr(text, "\"lat\":4002") != NULL);
    ATL_CHECK(strstr(text, "\"madvise\":1") != NULL);
    ATL_CHECK(strstr(text, "\"fwin\":1") != NULL);
    /* Three events, so two separating commas between objects. */
    int braces = 0;
    for (size_t i = 0; i < got; i++)
        if (text[i] == '{')
            braces++;
    ATL_CHECK_EQ_U64(braces, 3);

    free(text);
    fclose(f);

    ATL_TEST_CASE("an empty buffer serialises as an empty array");
    atl_outliers_reset(&buf);
    FILE *g = tmpfile();
    ATL_CHECK(g != NULL);
    if (g) {
        atl_outliers_write_json(&buf, g);
        fflush(g);
        long glen = ftell(g);
        ATL_CHECK_EQ_U64(glen, 2);
        fclose(g);
    }

    atl_outliers_destroy(&buf);
}

int main(void)
{
    test_init_and_threshold();
    test_zero_capacity_is_valid();
    test_recording_preserves_events();
    test_overflow_drops_and_counts();
    test_reset();
    test_op_names();
    test_serialisation();
    return atl_test_report("test_outliers");
}
