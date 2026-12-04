/* Unit tests for the sampling-jitter window's end (src/common/sample_stats.c):
 * gt_sample_stats_window_due.
 *
 * Purpose: prove a window becomes due exactly at window_start_ms +
 * window_ms and not a millisecond before, so the sensor process logs one
 * `sample_stats` line per window. Pure logic: no clock, no logging. Run
 * under make test / asan / memcheck. Implements SSW-01 through SSW-03:
 *   SSW-01  not due 1 ms before the window ends
 *   SSW-02  due exactly at the end, and after it
 *   SSW-03  NULL is never due
 *
 * What these tests cannot prove: that the light and soil loops check it
 * each tick and take the line. That is LLP (light) and the soil loop
 * tests. */
#include <stdint.h>

#include "check.h"
#include "sample_stats.h"

/* ---- SSW-01: not due 1 ms before the window ends ----
 * A 10 min window begun at 5000 ms ends at 605000 ms. */
static void test_ssw01_not_due_before_end(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 5000);

    CHECK_EQ(gt_sample_stats_window_due(&stats, 5000), 0);
    CHECK_EQ(gt_sample_stats_window_due(&stats, 604999), 0);
}

/* ---- SSW-02: due exactly at the end, and after it ----
 * A tick that runs late (a stalled process) is still due. */
static void test_ssw02_due_at_and_after_end(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 5000);

    CHECK_EQ(gt_sample_stats_window_due(&stats, 605000), 1);
    CHECK_EQ(gt_sample_stats_window_due(&stats, 900000), 1);
}

/* ---- SSW-03: NULL is never due ---- */
static void test_ssw03_null_never_due(void)
{
    CHECK_EQ(gt_sample_stats_window_due(NULL, 605000), 0);
}

static const test_case_t tests[] = {
    { "SSW-01", "not due 1 ms before the window ends", test_ssw01_not_due_before_end },
    { "SSW-02", "due exactly at the end, and after it", test_ssw02_due_at_and_after_end },
    { "SSW-03", "NULL is never due", test_ssw03_null_never_due },
};

int main(void)
{
    return RUN_TESTS(tests);
}
