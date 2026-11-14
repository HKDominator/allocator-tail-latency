/* A deliberately minimal test harness.
 *
 * The alternative was vendoring Criterion, Unity or cmocka. For a project whose
 * point is to measure an allocator, a test framework that allocates and links
 * extra machinery into the same process is a liability: it is one more source of
 * heap state in exactly the tests that assert things about heap state. Forty
 * lines of assertion macros plus CTest's own process isolation and reporting
 * cover everything needed here.
 */
#ifndef ATL_TEST_H
#define ATL_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int atl_test_failures = 0;
static int atl_test_checks = 0;
static const char *atl_test_current = "";

#define ATL_TEST_CASE(name) \
    do { atl_test_current = (name); fprintf(stderr, "  [case] %s\n", (name)); } while (0)

#define ATL_CHECK(cond)                                                        \
    do {                                                                       \
        atl_test_checks++;                                                     \
        if (!(cond)) {                                                         \
            atl_test_failures++;                                               \
            fprintf(stderr, "    FAIL %s:%d [%s] %s\n",                        \
                    __FILE__, __LINE__, atl_test_current, #cond);              \
        }                                                                      \
    } while (0)

#define ATL_CHECK_MSG(cond, ...)                                               \
    do {                                                                       \
        atl_test_checks++;                                                     \
        if (!(cond)) {                                                         \
            atl_test_failures++;                                               \
            fprintf(stderr, "    FAIL %s:%d [%s] ",                            \
                    __FILE__, __LINE__, atl_test_current);                     \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
        }                                                                      \
    } while (0)

#define ATL_CHECK_EQ_U64(a, b)                                                 \
    do {                                                                       \
        unsigned long long va_ = (unsigned long long)(a);                      \
        unsigned long long vb_ = (unsigned long long)(b);                      \
        ATL_CHECK_MSG(va_ == vb_, "%s == %s (%llu vs %llu)", #a, #b, va_, vb_);\
    } while (0)

#define ATL_CHECK_NEAR(a, b, tol)                                              \
    do {                                                                       \
        double va_ = (double)(a), vb_ = (double)(b), vt_ = (double)(tol);      \
        ATL_CHECK_MSG(fabs(va_ - vb_) <= vt_,                                  \
                      "%s ~= %s (%.6g vs %.6g, tolerance %.6g)",               \
                      #a, #b, va_, vb_, vt_);                                  \
    } while (0)

static int atl_test_report(const char *suite)
{
    if (atl_test_failures == 0) {
        fprintf(stderr, "%s: %d checks passed\n", suite, atl_test_checks);
        return EXIT_SUCCESS;
    }
    fprintf(stderr, "%s: %d of %d checks FAILED\n",
            suite, atl_test_failures, atl_test_checks);
    return EXIT_FAILURE;
}

#endif /* ATL_TEST_H */
