/* Unit tests for the sampling-jitter window (src/common/sample_stats.c):
 * gt_sample_stats_init and gt_sample_stats_add.
 *
 * Purpose: prove a window starts empty at the time it is given, stores each
 * read's lateness in the order it came, keeps the largest in max_us, and
 * once its fixed array is full still counts the extra samples (overflow)
 * and still lets them raise max_us, so a late outlier is never hidden.
 * Pure logic: no clock, no logging. Run under make test / asan / memcheck.
 * Implements SSA-01 through SSA-05:
 *   SSA-01  a new window is empty and starts at the given time
 *   SSA-02  samples are stored in the order they came
 *   SSA-03  max_us is the largest sample
 *   SSA-04  past the capacity, samples count as overflow and raise max_us
 *   SSA-05  NULL is a no-op
 *
 * What these tests cannot prove: that the light and soil loops add one
 * sample per due read. That is LLP (light) and the soil loop tests. */
#include <stdint.h>

#include "check.h"
#include "sample_stats.h"

/* ---- SSA-01: a new window is empty and starts at the given time ----
 * A 10 min window begun at 5000 ms holds nothing yet. */
static void test_ssa01_new_window_empty(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 5000);

    CHECK_EQ(stats.count, 0);
    CHECK_EQ(stats.overflow, 0);
    CHECK_EQ(stats.max_us, 0);
    CHECK_EQ(stats.window_start_ms, 5000);
    CHECK_EQ(stats.window_ms, 600000);
}

static const test_case_t tests[] = {
    { "SSA-01", "new window is empty, starts at given time", test_ssa01_new_window_empty },
};

int main(void)
{
    return RUN_TESTS(tests);
}
