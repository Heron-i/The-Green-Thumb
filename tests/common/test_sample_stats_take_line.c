/* Unit tests for the sampling-jitter line (src/common/sample_stats.c):
 * gt_sample_stats_take_line.
 *
 * Purpose: prove the `sample_stats` line the soak reads jitter from is
 * right: p50 / p99 by the nearest-rank rule light_probe uses (whatever
 * order the samples came in), every sample counted in samples= and max_us
 * even past the array's capacity, and the window starting over afterwards.
 * An empty window gives no line. Pure logic: no clock, no logging. Run
 * under make test / asan / memcheck. Implements SSF-01 through SSF-06:
 *   SSF-01  an empty window writes nothing but still restarts
 *   SSF-02  one sample: p50 = p99 = max
 *   SSF-03  100 samples in reverse: nearest-rank p50 and p99
 *   SSF-04  overflow samples count in samples= and max_us
 *   SSF-05  after a line the window is empty and starts at now
 *   SSF-06  NULL arguments or size 0 write nothing
 *
 * What these tests cannot prove: that the sensor processes log the line
 * when a window ends and at stop. That is LLP (light) and the soil loop
 * tests. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "sample_stats.h"

/* ---- SSF-01: an empty window writes nothing but still restarts ----
 * A light sensor offline for a whole window took no reads: no line, and
 * the next window starts at the time given. */
static void test_ssf01_empty_window_no_line(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    char line[96] = "untouched";

    CHECK_EQ(gt_sample_stats_take_line(&stats, 600000, line, sizeof line), 0);
    CHECK(strcmp(line, "untouched") == 0);
    CHECK_EQ(stats.window_start_ms, 600000);
}

/* ---- SSF-02: one sample: p50 = p99 = max ---- */
static void test_ssf02_one_sample(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    gt_sample_stats_add(&stats, 110);
    char line[96];

    CHECK_EQ(gt_sample_stats_take_line(&stats, 600000, line, sizeof line), 1);
    CHECK(strcmp(line, "samples=1 p50_us=110 p99_us=110 max_us=110") == 0);
}

/* ---- SSF-03: 100 samples in reverse: nearest-rank p50 and p99 ----
 * Samples 100, 99, ..., 1 µs. Sorted, the 50th is 50 and the 99th is 99;
 * adding them backwards shows the line sorts before it picks. */
static void test_ssf03_nearest_rank_percentiles(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    /* Invariant: samples 100 down to lateness+1 have been added. */
    for (int64_t lateness = 100; lateness >= 1; lateness--) {
        gt_sample_stats_add(&stats, lateness);
    }
    char line[96];

    CHECK_EQ(gt_sample_stats_take_line(&stats, 600000, line, sizeof line), 1);
    CHECK(strcmp(line, "samples=100 p50_us=50 p99_us=99 max_us=100") == 0);
}

/* ---- SSF-04: overflow samples count in samples= and max_us ----
 * 600 stored samples of 100 µs, then a 9000 µs outlier past the capacity:
 * the percentiles come from the stored 600, but the line still reports
 * 601 samples and the outlier as the max. */
static void test_ssf04_overflow_in_count_and_max(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    /* Invariant: sample_index samples of 100 µs have been added. */
    for (int sample_index = 0; sample_index < GT_SAMPLE_STATS_CAPACITY; sample_index++) {
        gt_sample_stats_add(&stats, 100);
    }
    gt_sample_stats_add(&stats, 9000);
    char line[96];

    CHECK_EQ(gt_sample_stats_take_line(&stats, 600000, line, sizeof line), 1);
    CHECK(strcmp(line, "samples=601 p50_us=100 p99_us=100 max_us=9000") == 0);
}

/* ---- SSF-05: after a line the window is empty and starts at now ----
 * A later window must not carry over the earlier one's samples or max. */
static void test_ssf05_window_restarts_after_line(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    gt_sample_stats_add(&stats, 5000);
    char line[96];

    CHECK_EQ(gt_sample_stats_take_line(&stats, 600123, line, sizeof line), 1);
    CHECK_EQ(stats.count, 0);
    CHECK_EQ(stats.overflow, 0);
    CHECK_EQ(stats.max_us, 0);
    CHECK_EQ(stats.window_start_ms, 600123);
    CHECK_EQ(stats.window_ms, 600000);
}

/* ---- SSF-06: NULL arguments or size 0 write nothing ----
 * With no usable buffer the window is left as it was, so its samples can
 * still be reported by a later, correct call. */
static void test_ssf06_bad_arguments_no_line(void)
{
    gt_sample_stats stats;
    gt_sample_stats_init(&stats, 600000, 0);
    gt_sample_stats_add(&stats, 110);
    char line[96] = "untouched";

    CHECK_EQ(gt_sample_stats_take_line(NULL, 600000, line, sizeof line), 0);
    CHECK_EQ(gt_sample_stats_take_line(&stats, 600000, NULL, sizeof line), 0);
    CHECK_EQ(gt_sample_stats_take_line(&stats, 600000, line, 0), 0);
    CHECK(strcmp(line, "untouched") == 0);
    CHECK_EQ(stats.count, 1);
    CHECK_EQ(stats.window_start_ms, 0);
}

static const test_case_t tests[] = {
    { "SSF-01", "empty window writes nothing, restarts", test_ssf01_empty_window_no_line },
    { "SSF-02", "one sample: p50 = p99 = max", test_ssf02_one_sample },
    { "SSF-03", "100 reversed samples: nearest-rank p50/p99", test_ssf03_nearest_rank_percentiles },
    { "SSF-04", "overflow counts in samples= and max_us", test_ssf04_overflow_in_count_and_max },
    { "SSF-05", "after a line the window restarts at now", test_ssf05_window_restarts_after_line },
    { "SSF-06", "NULL arguments or size 0 write nothing", test_ssf06_bad_arguments_no_line },
};

int main(void)
{
    return RUN_TESTS(tests);
}
