#ifndef TEST_HARNESS_H
#define TEST_HARNESS_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_run    = 0;
static int g_tests_passed = 0;
static int g_tests_failed = 0;
static int g_cur_failed   = 0;

#define TEST_FAIL_MSG(fmt, ...) do { \
    fprintf(stderr, "    FAIL [%s:%d]: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
    g_cur_failed = 1; \
} while (0)

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { TEST_FAIL_MSG("expected true: %s", #cond); } \
} while (0)

#define ASSERT_FALSE(cond) do { \
    if ((cond)) { TEST_FAIL_MSG("expected false: %s", #cond); } \
} while (0)

#define ASSERT_EQ_INT(expected, actual) do { \
    long long _e = (long long)(expected); \
    long long _a = (long long)(actual); \
    if (_e != _a) { TEST_FAIL_MSG("expected %lld, got %lld (%s == %s)", _e, _a, #expected, #actual); } \
} while (0)

#define ASSERT_EQ_U32(expected, actual) do { \
    uint32_t _e = (uint32_t)(expected); \
    uint32_t _a = (uint32_t)(actual); \
    if (_e != _a) { TEST_FAIL_MSG("expected %u, got %u (%s == %s)", (unsigned)_e, (unsigned)_a, #expected, #actual); } \
} while (0)

#define ASSERT_NEAR(expected, actual, tol) do { \
    double _e = (double)(expected); \
    double _a = (double)(actual); \
    double _t = (double)(tol); \
    if (!isfinite(_a) || fabs(_e - _a) > _t) { \
        TEST_FAIL_MSG("expected %.4f (+/- %.4f), got %.4f (%s)", _e, _t, _a, #actual); \
    } \
} while (0)

#define ASSERT_NAN(actual) do { \
    double _a = (double)(actual); \
    if (!isnan(_a)) { TEST_FAIL_MSG("expected NaN, got %.4f (%s)", _a, #actual); } \
} while (0)

#define ASSERT_FINITE(actual) do { \
    double _a = (double)(actual); \
    if (!isfinite(_a)) { TEST_FAIL_MSG("expected finite, got %.4f (%s)", _a, #actual); } \
} while (0)

#define ASSERT_STR_EQ(expected, actual) do { \
    const char *_e = (expected); \
    const char *_a = (actual); \
    if (!_e || !_a || strcmp(_e, _a) != 0) { \
        TEST_FAIL_MSG("expected \"%s\", got \"%s\"", _e ? _e : "(null)", _a ? _a : "(null)"); \
    } \
} while (0)

#define ASSERT_MEM_EQ(expected, actual, len) do { \
    if (memcmp((expected), (actual), (len)) != 0) { \
        TEST_FAIL_MSG("memory mismatch (%zu bytes): %s != %s", (size_t)(len), #expected, #actual); \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    g_tests_run++; \
    g_cur_failed = 0; \
    fn(); \
    if (g_cur_failed) { \
        g_tests_failed++; \
        fprintf(stderr, "  [FAIL] %s\n", #fn); \
    } else { \
        g_tests_passed++; \
        printf("  [PASS] %s\n", #fn); \
    } \
} while (0)

#define TEST_SUMMARY(suite_name) do { \
    printf("=== %s: %d/%d passed (%d failed) ===\n", \
           (suite_name), g_tests_passed, g_tests_run, g_tests_failed); \
    return g_tests_failed ? 1 : 0; \
} while (0)

#endif /* TEST_HARNESS_H */
