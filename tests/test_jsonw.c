/* Tests for the JSON writer.
 *
 * A run record that cannot be parsed is a run that has to be repeated, and the
 * failure would only be noticed hours into a campaign. So the writer is checked
 * against exact expected output, including the cases that actually break
 * hand-rolled JSON in practice: strings out of /proc containing control
 * characters, quotes and backslashes in allocator version strings, and NaN or
 * infinity arriving from a ratio whose denominator was zero.
 */
#include "atl_test.h"
#include "atl/jsonw.h"

/* Render through a temporary file rather than open_memstream so the test runs
 * the same way on any libc. */
static char *render(void (*body)(atl_json *), size_t *len_out)
{
    FILE *f = tmpfile();
    if (!f)
        return NULL;

    atl_json j;
    atl_json_init(&j, f, false);
    body(&j);
    fflush(f);

    long len = ftell(f);
    if (len < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);

    char *buf = malloc((size_t)len + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)len, f);
    buf[got] = '\0';
    if (len_out)
        *len_out = got;
    fclose(f);
    return buf;
}

static void check_render(void (*body)(atl_json *), const char *expected, const char *what)
{
    char *got = render(body, NULL);
    ATL_CHECK_MSG(got != NULL, "%s: render failed", what);
    if (!got)
        return;
    ATL_CHECK_MSG(strcmp(got, expected) == 0,
                  "%s\n      expected: %s\n      actual:   %s", what, expected, got);
    free(got);
}

static void body_empty_object(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_object_end(j);
}

static void body_flat_object(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_kv_str(j, "allocator", "jemalloc");
    atl_json_kv_u64(j, "samples", 1234567);
    atl_json_kv_i64(j, "delta", -42);
    atl_json_kv_bool(j, "cgroup_v2", true);
    atl_json_kv_null(j, "psi");
    atl_json_object_end(j);
}

static void body_nested(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_key(j, "percentiles");
    atl_json_object_begin(j);
    atl_json_kv_u64(j, "p50", 58);
    atl_json_kv_u64(j, "p999", 14200);
    atl_json_object_end(j);
    atl_json_key(j, "threads");
    atl_json_array_begin(j);
    atl_json_u64(j, 0);
    atl_json_u64(j, 1);
    atl_json_u64(j, 2);
    atl_json_array_end(j);
    atl_json_object_end(j);
}

static void body_array_of_objects(atl_json *j)
{
    atl_json_array_begin(j);
    for (int i = 0; i < 2; i++) {
        atl_json_object_begin(j);
        atl_json_kv_i64(j, "i", i);
        atl_json_object_end(j);
    }
    atl_json_array_end(j);
}

static void body_escapes(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_kv_str(j, "quote", "say \"hi\"");
    atl_json_kv_str(j, "backslash", "C:\\path");
    atl_json_kv_str(j, "newline", "a\nb");
    atl_json_kv_str(j, "tab", "a\tb");
    atl_json_kv_str(j, "control", "a\x01z");
    atl_json_kv_str(j, "missing", NULL);
    atl_json_object_end(j);
}

static void body_doubles(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_kv_double(j, "half", 0.5);
    atl_json_kv_double(j, "nan", 0.0 / 0.0);
    atl_json_kv_double(j, "inf", 1.0 / 0.0);
    atl_json_object_end(j);
}

static void body_raw(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_key_raw(j, "hist", "{\"total\":3,\"buckets\":[[7,3]]}");
    atl_json_kv_u64(j, "after", 1);
    atl_json_object_end(j);
}

static void body_too_deep(atl_json *j)
{
    for (int i = 0; i < ATL_JSON_MAX_DEPTH + 4; i++)
        atl_json_object_begin(j);
}

static void test_structures(void)
{
    ATL_TEST_CASE("objects and arrays get their separators right");
    check_render(body_empty_object, "{}", "empty object");
    check_render(body_flat_object,
                 "{\"allocator\":\"jemalloc\",\"samples\":1234567,"
                 "\"delta\":-42,\"cgroup_v2\":true,\"psi\":null}",
                 "flat object");
    check_render(body_nested,
                 "{\"percentiles\":{\"p50\":58,\"p999\":14200},"
                 "\"threads\":[0,1,2]}",
                 "nested object and array");
    check_render(body_array_of_objects, "[{\"i\":0},{\"i\":1}]", "array of objects");
}

static void test_escaping(void)
{
    ATL_TEST_CASE("strings from /proc and version banners are escaped");
    check_render(body_escapes,
                 "{\"quote\":\"say \\\"hi\\\"\","
                 "\"backslash\":\"C:\\\\path\","
                 "\"newline\":\"a\\nb\","
                 "\"tab\":\"a\\tb\","
                 "\"control\":\"a\\u0001z\","
                 "\"missing\":null}",
                 "escape sequences");
}

static void test_doubles(void)
{
    ATL_TEST_CASE("non-finite doubles become null instead of invalid JSON");
    check_render(body_doubles, "{\"half\":0.5,\"nan\":null,\"inf\":null}", "doubles");
}

static void test_raw_fragment(void)
{
    ATL_TEST_CASE("a pre-rendered fragment is spliced in with correct separators");
    check_render(body_raw,
                 "{\"hist\":{\"total\":3,\"buckets\":[[7,3]]},\"after\":1}",
                 "raw fragment");
}

static void test_depth_overflow_is_reported(void)
{
    ATL_TEST_CASE("exceeding the nesting limit sets the error flag rather than corrupting output");
    FILE *f = tmpfile();
    ATL_CHECK(f != NULL);
    if (!f)
        return;
    atl_json j;
    atl_json_init(&j, f, false);
    ATL_CHECK_EQ_U64(atl_json_error(&j), 0);
    body_too_deep(&j);
    ATL_CHECK_MSG(atl_json_error(&j) != 0, "depth overflow went unreported");
    fclose(f);
}

static void body_pretty(atl_json *j)
{
    atl_json_object_begin(j);
    atl_json_kv_u64(j, "a", 1);
    atl_json_object_end(j);
}

static void test_pretty_mode(void)
{
    ATL_TEST_CASE("pretty mode indents without changing the data");
    FILE *f = tmpfile();
    ATL_CHECK(f != NULL);
    if (!f)
        return;
    atl_json j;
    atl_json_init(&j, f, true);
    body_pretty(&j);
    fflush(f);
    long len = ftell(f);
    rewind(f);
    char *buf = malloc((size_t)len + 1);
    size_t got = fread(buf, 1, (size_t)len, f);
    buf[got] = '\0';
    ATL_CHECK_MSG(strstr(buf, "\n") != NULL, "pretty output has no newlines: %s", buf);
    ATL_CHECK_MSG(strstr(buf, "\"a\": 1") != NULL, "pretty output malformed: %s", buf);
    free(buf);
    fclose(f);
}

int main(void)
{
    test_structures();
    test_escaping();
    test_doubles();
    test_raw_fragment();
    test_depth_overflow_is_reported();
    test_pretty_mode();
    return atl_test_report("test_jsonw");
}
