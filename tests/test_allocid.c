/* Tests for allocator identification.
 *
 * The point of this module is to catch a preload that silently failed. A
 * campaign where two of the four cells are secretly glibc would be clean,
 * reproducible, and entirely wrong, and nothing else in the pipeline would
 * notice. So identification must be based on what the process actually has
 * loaded, never on what the launcher intended.
 *
 * The maps parser gets most of the attention here, because it is the part with
 * a wrong answer available: matching the needle against the whole line would
 * let it hit an address range, an offset or an inode number instead of a path.
 */
#include "atl_test.h"
#include "atl/allocid.h"

/* A real /proc/self/maps excerpt, trimmed. */
static const char *MAPS_GLIBC =
    "55a1b2c00000-55a1b2c01000 r--p 00000000 08:20 1234567 /usr/bin/atl-harness\n"
    "7f3c4d000000-7f3c4d028000 r--p 00000000 08:20 2345678 /usr/lib/x86_64-linux-gnu/libc.so.6\n"
    "7f3c4d028000-7f3c4d1b0000 r-xp 00028000 08:20 2345678 /usr/lib/x86_64-linux-gnu/libc.so.6\n"
    "7ffd12340000-7ffd12361000 rw-p 00000000 00:00 0 [stack]\n";

static const char *MAPS_JEMALLOC =
    "55a1b2c00000-55a1b2c01000 r--p 00000000 08:20 1234567 /usr/bin/atl-harness\n"
    "7f1111000000-7f1111050000 r-xp 00000000 08:20 3456789 /usr/lib/x86_64-linux-gnu/libjemalloc.so.2\n"
    "7f3c4d000000-7f3c4d028000 r--p 00000000 08:20 2345678 /usr/lib/x86_64-linux-gnu/libc.so.6\n";

static void test_find_mapping(void)
{
    ATL_TEST_CASE("a library path is found in maps output");
    char path[512];

    ATL_CHECK(atl_allocid_find_mapping(MAPS_GLIBC, "libc.so", path, sizeof(path)));
    ATL_CHECK_MSG(strcmp(path, "/usr/lib/x86_64-linux-gnu/libc.so.6") == 0,
                  "got \"%s\"", path);

    ATL_CHECK(atl_allocid_find_mapping(MAPS_JEMALLOC, "jemalloc", path, sizeof(path)));
    ATL_CHECK_MSG(strcmp(path, "/usr/lib/x86_64-linux-gnu/libjemalloc.so.2") == 0,
                  "got \"%s\"", path);

    ATL_TEST_CASE("an absent library is reported absent");
    ATL_CHECK(!atl_allocid_find_mapping(MAPS_GLIBC, "jemalloc", path, sizeof(path)));
    ATL_CHECK(!atl_allocid_find_mapping(MAPS_GLIBC, "mimalloc", path, sizeof(path)));
    ATL_CHECK_EQ_U64(path[0], 0);

    ATL_TEST_CASE("the match is confined to the path, not the whole line");
    /* "08:20" and "2345678" appear in the address, device and inode columns.
     * A parser that searched the whole line would match them and return a
     * path for a library that is not loaded. */
    ATL_CHECK(!atl_allocid_find_mapping(MAPS_GLIBC, "2345678", path, sizeof(path)));
    ATL_CHECK(!atl_allocid_find_mapping(MAPS_GLIBC, "55a1b2c0", path, sizeof(path)));

    ATL_TEST_CASE("anonymous and special mappings do not confuse the scan");
    ATL_CHECK(!atl_allocid_find_mapping(
        "7ffd12340000-7ffd12361000 rw-p 00000000 00:00 0 [stack]\n",
        "stack", path, sizeof(path)));

    ATL_TEST_CASE("malformed input is handled");
    ATL_CHECK(!atl_allocid_find_mapping(NULL, "libc", path, sizeof(path)));
    ATL_CHECK(!atl_allocid_find_mapping(MAPS_GLIBC, NULL, path, sizeof(path)));
    ATL_CHECK(!atl_allocid_find_mapping("", "libc", path, sizeof(path)));

    ATL_TEST_CASE("a path longer than the buffer is truncated, not overflowed");
    char tiny[8];
    if (atl_allocid_find_mapping(MAPS_GLIBC, "libc.so", tiny, sizeof(tiny)))
        ATL_CHECK_EQ_U64(strlen(tiny), sizeof(tiny) - 1);
}

static void test_kind_names_round_trip(void)
{
    ATL_TEST_CASE("allocator names round-trip, since the record stores them as text");
    const atl_allocator_kind kinds[] = {
        ATL_ALLOC_GLIBC, ATL_ALLOC_JEMALLOC, ATL_ALLOC_TCMALLOC, ATL_ALLOC_MIMALLOC
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        const char *name = atl_allocator_kind_name(kinds[i]);
        atl_allocator_kind back;
        ATL_CHECK_MSG(atl_allocator_kind_parse(name, &back),
                      "name \"%s\" did not parse back", name);
        ATL_CHECK_EQ_U64(back, kinds[i]);
    }

    ATL_CHECK(strcmp(atl_allocator_kind_name(ATL_ALLOC_UNKNOWN), "unknown") == 0);

    ATL_TEST_CASE("an unrecognised name is refused, not silently accepted");
    atl_allocator_kind k;
    ATL_CHECK(!atl_allocator_kind_parse("tcmaloc", &k));   /* a plausible typo */
    ATL_CHECK(!atl_allocator_kind_parse("", &k));
    ATL_CHECK(!atl_allocator_kind_parse(NULL, &k));
    ATL_CHECK(!atl_allocator_kind_parse("unknown", &k));
}

static void test_live_detection(void)
{
    ATL_TEST_CASE("the running allocator is identified from the process itself");
    atl_allocator_id id;
    atl_allocid_detect(&id);

    fprintf(stderr, "    (detected: %s %s%s%s)\n",
            id.name, id.version,
            id.library_path[0] ? " from " : "",
            id.library_path);

    /* Whichever allocator is in force, the identification must be internally
     * consistent and must never come back half-filled. */
    ATL_CHECK(id.name[0] != '\0');
    ATL_CHECK(id.version[0] != '\0');
    ATL_CHECK(strcmp(id.name, atl_allocator_kind_name(id.kind)) == 0);

    /* These tests link no allocator of their own, so unless the suite is being
     * run under a preload, this should be glibc -- and glibc reports its
     * version, so version_known must be true. */
    if (id.kind == ATL_ALLOC_GLIBC) {
        ATL_CHECK_MSG(id.version_known, "glibc did not report a version");
        ATL_CHECK_MSG(id.library_path[0] != '\0', "glibc path not found in maps");
    }

    ATL_TEST_CASE("the detected allocator serialises into the record");
    FILE *f = tmpfile();
    ATL_CHECK(f != NULL);
    if (!f)
        return;
    atl_allocid_write_json(&id, f);
    fflush(f);
    long len = ftell(f);
    rewind(f);
    char *buf = malloc((size_t)len + 1);
    size_t got = fread(buf, 1, (size_t)len, f);
    buf[got] = '\0';

    ATL_CHECK(strstr(buf, "\"kind\":") != NULL);
    ATL_CHECK(strstr(buf, "\"version\":") != NULL);
    ATL_CHECK(strstr(buf, id.name) != NULL);

    free(buf);
    fclose(f);
}

int main(void)
{
    test_find_mapping();
    test_kind_names_round_trip();
    test_live_detection();
    return atl_test_report("test_allocid");
}
