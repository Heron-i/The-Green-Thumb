/* Unit tests for the soil summary's long-term drift totals
 * (src/analysis/soil_summary.c): the hours, first_mean, last_mean and
 * max_step fields gt_soil_summary keeps over the hours reported so far.
 *
 * Purpose: prove the drift numbers in plant_analyze's SUMMARY (DESIGN.md
 * *Sensor accuracy* Drift row: report the trend, and find step changes)
 * match hand-computed results on synthetic data:
 *   - hours: how many hours had soil readings;
 *   - first_mean / last_mean: the first and last of those hours' means
 *     (the trend is last - first);
 *   - max_step: the largest change, up or down, between two consecutive
 *     reported hours, so a step change stands out.
 * Each hour here is a run of 60 identical readings, so every mean is a
 * whole number and compared exactly. Steps between hours stay under the
 * 80-count rise threshold, so no watering rises are involved. Run under
 * make test / asan / memcheck. Implements SMD-01 through SMD-05. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "soil_summary.h"
#include "soil_summary_harness.h"

#define T0_US   SOIL_HARNESS_T0_US
#define HOUR_US SOIL_HARNESS_HOUR_US
#define READINGS_PER_HOUR 60u

/* Feed one full hour (60 readings) of `raw` starting at hour `hour_index`
 * after T0. */
static void feed_hour(gt_soil_summary *summary, uint64_t hour_index, uint32_t raw)
{
    feed_soil_readings(summary, T0_US + hour_index * HOUR_US, READINGS_PER_HOUR, raw);
}

/* ---- SMD-01: rising trend 500 / 520 / 540 ----
 * 3 hours: first_mean 500, last_mean 540 (trend +40), largest step 20. */
static void test_smd01_rising_trend(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_hour(&summary, 0u, 500u);
    feed_hour(&summary, 1u, 520u);
    feed_hour(&summary, 2u, 540u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 3u);
    CHECK_EQ(summary.hours, 3u);
    CHECK(summary.first_mean == 500.0);
    CHECK(summary.last_mean == 540.0);
    CHECK(summary.max_step == 20.0);
}

/* ---- SMD-02: a downward step is measured as its size ----
 * 600, then 500 (a drop of 100), then 505. max_step is 100, not -100 and
 * not the later +5. */
static void test_smd02_downward_step(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_hour(&summary, 0u, 600u);
    feed_hour(&summary, 1u, 500u);
    feed_hour(&summary, 2u, 505u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(summary.hours, 3u);
    CHECK(summary.first_mean == 600.0);
    CHECK(summary.last_mean == 505.0);
    CHECK(summary.max_step == 100.0);
}

/* ---- SMD-03: 72 h of slow drying, 1 count per hour ----
 * The soak's length: hour h has mean 800 - h. 72 hours, first 800, last
 * 729 (trend -71), and no step bigger than 1: a smooth drift, no step
 * change. */
static void test_smd03_72h_slow_drift(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    /* Invariant: hours 0..hour_index-1 have been fed, hour h at 800 - h. */
    for (uint32_t hour_index = 0; hour_index < 72u; hour_index++) {
        feed_hour(&summary, hour_index, 800u - hour_index);
    }
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 72u);
    CHECK_EQ(rec.hours_overflowed, 0);
    CHECK_EQ(summary.hours, 72u);
    CHECK(summary.first_mean == 800.0);
    CHECK(summary.last_mean == 729.0);
    CHECK(summary.max_step == 1.0);
}

/* ---- SMD-04: hours with no readings are skipped, not zero ----
 * Hour 0 at 500, nothing in hours 1 and 2, hour 3 at 560. Only 2 hours
 * are reported, and the step is between those two (60): empty hours are
 * never treated as a mean of 0, which would show a fake step of 500. */
static void test_smd04_missing_hours_skipped(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_hour(&summary, 0u, 500u);
    feed_hour(&summary, 3u, 560u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 2u);
    CHECK_EQ(rec.hours[1].hour_start_us, T0_US + 3u * HOUR_US);
    CHECK_EQ(summary.hours, 2u);
    CHECK(summary.max_step == 60.0);
}

/* ---- SMD-05: one hour only: no trend, no step ----
 * 10 readings of 500: hours 1, first = last = 500, max_step 0. */
static void test_smd05_single_hour(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_soil_readings(&summary, T0_US, 10u, 500u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(summary.hours, 1u);
    CHECK(summary.first_mean == 500.0);
    CHECK(summary.last_mean == 500.0);
    CHECK(summary.max_step == 0.0);
}

static const test_case_t tests[] = {
    { "SMD-01", "rising trend 500/520/540: step 20",        test_smd01_rising_trend },
    { "SMD-02", "downward step measured as its size",       test_smd02_downward_step },
    { "SMD-03", "72 h slow drift: trend -71, step 1",       test_smd03_72h_slow_drift },
    { "SMD-04", "hours with no readings are skipped",       test_smd04_missing_hours_skipped },
    { "SMD-05", "one hour only: no trend, no step",         test_smd05_single_hour },
};

int main(void)
{
    return RUN_TESTS(tests);
}
