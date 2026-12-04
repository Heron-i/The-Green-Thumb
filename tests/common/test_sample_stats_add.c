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

/* ---- SSA-02: samples are stored in the order they came ----
 * Three reads, 120, 95 and 300 µs late, sit in lateness_us[0..2] as
 * given: nothing is sorted until a line is taken. */
static void test_ssa02_samples_stored_in_order(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    gt_sample_stats_add(&stats, 120);
    gt_sample_stats_add(&stats, 95);
    gt_sample_stats_add(&stats, 300);

    CHECK_EQ(stats.count, 3);
    CHECK_EQ(stats.overflow, 0);
    CHECK_EQ(stats.lateness_us[0], 120);
    CHECK_EQ(stats.lateness_us[1], 95);
    CHECK_EQ(stats.lateness_us[2], 300);
}

/* ---- SSA-03: max_us is the largest sample ----
 * The largest (800 µs) comes second; later, smaller samples must not
 * lower it. */
static void test_ssa03_max_is_largest_sample(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    gt_sample_stats_add(&stats, 150);
    gt_sample_stats_add(&stats, 800);
    gt_sample_stats_add(&stats, 90);

    CHECK_EQ(stats.max_us, 800);
}

/* ---- SSA-04: past the capacity, samples count as overflow ----
 * Fill the array with 600 samples of 100 µs, then add two more: 50 and a
 * 9000 µs outlier. Neither is stored (the last slot still holds 100), both
 * count as overflow, and the outlier still becomes max_us. */
static void test_ssa04_overflow_counted_and_max(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    /* Invariant: sample_index samples of 100 µs have been added. */
    for (int sample_index = 0; sample_index < GT_SAMPLE_STATS_CAPACITY; sample_index++) {
        gt_sample_stats_add(&stats, 100);
    }
    gt_sample_stats_add(&stats, 50);
    gt_sample_stats_add(&stats, 9000);

    CHECK_EQ(stats.count, GT_SAMPLE_STATS_CAPACITY);
    CHECK_EQ(stats.overflow, 2);
    CHECK_EQ(stats.lateness_us[GT_SAMPLE_STATS_CAPACITY - 1], 100);
    CHECK_EQ(stats.max_us, 9000);
}

/* ---- SSA-05: NULL is a no-op ----
 * Neither call may crash; reaching the CHECK is the pass. */
static void test_ssa05_null_is_noop(void)
{
    gt_sample_stats_init(NULL, 600000, 0);
    gt_sample_stats_add(NULL, 100);

    CHECK(1);
}

static const test_case_t tests[] = {
    { "SSA-01", "new window is empty, starts at given time", test_ssa01_new_window_empty },
    { "SSA-02", "samples are stored in the order they came", test_ssa02_samples_stored_in_order },
    { "SSA-03", "max_us is the largest sample", test_ssa03_max_is_largest_sample },
    { "SSA-04", "past capacity: overflow counted, max kept", test_ssa04_overflow_counted_and_max },
    { "SSA-05", "NULL is a no-op", test_ssa05_null_is_noop },
};

int main(void)
{
    return RUN_TESTS(tests);
}
