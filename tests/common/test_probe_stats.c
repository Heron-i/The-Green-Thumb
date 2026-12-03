/* Unit tests for the shared probe sampling statistics
 * (src/common/sensor_probe.c): gt_probe_stats_init, gt_probe_stats_add_wake,
 * gt_probe_stats_add_good, gt_probe_stats_add_error and gt_probe_percentile.
 *
 * Purpose: check 4 of light_probe and soil_probe folds every sample into
 * one set of running totals and judges jitter by its p99. This proves the
 * first wake-up records no interval, later ones fold into min/max/sum,
 * good reads fold into raw min/max/sum while failed reads are only counted,
 * and the percentile is nearest-rank. Pure arithmetic: times are passed
 * in, so no clock and no bus. Run under make test / asan / memcheck.
 * Implements PST-01 through PST-04.
 *
 * What these tests cannot prove: real wake-up jitter on the Pi (the
 * on-Pi probe run does). */
#include <stdint.h>

#include "check.h"
#include "sensor_probe.h"

/* ---- PST-01: a fresh stats has no samples ---- */
static void test_pst01_fresh_stats_empty(void)
{
    gt_probe_stats stats;
    gt_probe_stats_init(&stats);

    CHECK_EQ(stats.wake_count, 0);
    CHECK_EQ(stats.interval_sum_us, 0);
    CHECK_EQ(stats.good_reads, 0);
    CHECK_EQ(stats.failed_reads, 0);
    CHECK_EQ(stats.raw_sum, 0);
}

/* ---- PST-02: intervals start at the second wake-up ----
 * Wakes at 1000, 2100, 3050 us: intervals 1100 and 950. */
static void test_pst02_intervals_from_second_wake(void)
{
    gt_probe_stats stats;
    gt_probe_stats_init(&stats);

    gt_probe_stats_add_wake(&stats, 1000);
    CHECK_EQ(stats.wake_count, 1);
    CHECK_EQ(stats.interval_sum_us, 0);

    gt_probe_stats_add_wake(&stats, 2100);
    gt_probe_stats_add_wake(&stats, 3050);
    CHECK_EQ(stats.wake_count, 3);
    CHECK_EQ(stats.interval_min_us, 950);
    CHECK_EQ(stats.interval_max_us, 1100);
    CHECK_EQ(stats.interval_sum_us, 2050);
}

/* ---- PST-03: failed reads don't touch the raw totals ----
 * Good reads 500, 200, 900 fold into min/max/sum; two failures are only
 * counted. */
static void test_pst03_failed_reads_only_counted(void)
{
    gt_probe_stats stats;
    gt_probe_stats_init(&stats);

    gt_probe_stats_add_good(&stats, 500);
    gt_probe_stats_add_error(&stats);
    gt_probe_stats_add_good(&stats, 200);
    gt_probe_stats_add_good(&stats, 900);
    gt_probe_stats_add_error(&stats);

    CHECK_EQ(stats.good_reads, 3);
    CHECK_EQ(stats.failed_reads, 2);
    CHECK_EQ(stats.raw_min, 200);
    CHECK_EQ(stats.raw_max, 900);
    CHECK_EQ(stats.raw_sum, 1600);
}

/* ---- PST-04: the percentile is nearest-rank ----
 * Of 10 sorted values 10..100, p50 is the 5th (50), p99 the 10th (100) and
 * p10 the 1st (10). A single value is every percentile. */
static void test_pst04_percentile_nearest_rank(void)
{
    const int64_t sorted[] = { 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
    const int     count = (int)(sizeof sorted / sizeof sorted[0]);
    const int64_t single[] = { 42 };

    CHECK_EQ(gt_probe_percentile(sorted, count, 50), 50);
    CHECK_EQ(gt_probe_percentile(sorted, count, 99), 100);
    CHECK_EQ(gt_probe_percentile(sorted, count, 10), 10);
    CHECK_EQ(gt_probe_percentile(single, 1, 50), 42);
    CHECK_EQ(gt_probe_percentile(single, 1, 99), 42);
}

static const test_case_t tests[] = {
    {"PST-01", "a fresh stats has no samples", test_pst01_fresh_stats_empty},
    {"PST-02", "intervals start at the second wake-up", test_pst02_intervals_from_second_wake},
    {"PST-03", "failed reads don't touch the raw totals", test_pst03_failed_reads_only_counted},
    {"PST-04", "the percentile is nearest-rank", test_pst04_percentile_nearest_rank},
};

int main(void)
{
    return RUN_TESTS(tests);
}
