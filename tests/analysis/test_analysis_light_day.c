/* Unit tests for the analysis engine's daily light judgement
 * (src/analysis/analysis.c): gt_analysis_feed with light DATA records,
 * and gt_analysis_finish.
 *
 * Purpose: prove DESIGN.md's *Plant-care alert correctness* low-light row
 * and the insufficient-data rule from analysis.h. At the end of each UTC
 * day (when a record from a later day arrives, or at finish):
 *   - under insufficient_pct (50%) of the day covered by light readings:
 *     one analysis_insufficient_data, value = % covered, and no low_light;
 *   - otherwise the day's lux-hours, scaled up by 1 / fraction covered, and
 *     one low_light (value = that estimate) if it is under 6000.
 * Both are stamped at the day's end. Whole days with no records at all are
 * reported as insufficient_data with value 0. Every case checks every
 * alert kind, so a duplicate or stray alert fails it. Pure logic:
 * scripted records, no log on disk. Run under make test / asan /
 * memcheck. Implements ALD-01 through ALD-08.
 *
 * Config: light_period_us is 1 h, so a full day is 24 readings and each
 * reading adds exactly lux x 1.0 lux-hours (fast under valgrind, and the
 * sums are easy to check by hand). light_timeout_us is 7 days, so missing
 * readings here never raise sensor_offline: that is AOF's and AGP's job.
 * lux = raw / 1.2 (gt_light_raw_to_lux), so raw 120 is 100 lux and raw
 * 1440 is 1200 lux. Values are checked after the engine's round-to-nearest,
 * so the last bits of floating-point rounding don't matter. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

#define HOUR_US        3600000000ull
#define DAY_US         GT_ANALYSIS_DAY_US
#define READINGS_DAY   24u
#define DIM_RAW        120u      /* 100 lux: a full day is 2400 lux-h (low) */
#define BRIGHT_RAW     1440u     /* 1200 lux: a full day is 28800 lux-h */
#define DIM_DAY_LUX_H  2400u

/* The default config with hourly light readings and a 7-day light
 * timeout (see the header comment). Returned by value: the caller gets
 * its own copy of the struct. */
static gt_analysis_cfg hourly_light_cfg(void)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.light_period_us = HOUR_US;
    cfg.light_timeout_us = 7u * DAY_US;
    return cfg;
}

/* Start an engine with hourly_light_cfg. */
static void start_hourly(gt_analysis *analysis, alert_recorder *rec)
{
    const gt_analysis_cfg cfg = hourly_light_cfg();
    CHECK_EQ(harness_start(analysis, rec, &cfg), GT_OK);
}

/* One light reading at the next midnight: it moves the engine into day 1,
 * which judges day 0. Day 1 itself is never judged (no finish). */
static void roll_to_day1(gt_analysis *analysis)
{
    feed(analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + DAY_US, BRIGHT_RAW));
}

/* ---- ALD-01: a full bright day: no low_light ----
 * 24 h at 1200 lux = 28800 lux-h, well over 6000. */
static void test_ald01_bright_day_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, BRIGHT_RAW);
    roll_to_day1(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
}

/* ---- ALD-02: a full dim day: one low_light at the day's end ----
 * 24 h at 100 lux = 2400 lux-h. Nothing is raised until the day is over;
 * the alert carries the day's total and the midnight it ended. */
static void test_ald02_dim_day_low_light(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, DIM_RAW);
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    roll_to_day1(&analysis);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].kind, GT_ALERT_LOW_LIGHT);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, DIM_DAY_LUX_H);
}

/* ---- ALD-03: 12 h bright + 12 h dark: totalled, no alert ----
 * 12 x 1200 + 12 x 0 = 14400 lux-h. Dark readings are real data (100%
 * covered), and the day is judged on its total, not reading by reading. */
static void test_ald03_half_bright_day_totalled(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY / 2u, BRIGHT_RAW);
    feed_light_run(&analysis, next_us, READINGS_DAY / 2u, 0u);
    roll_to_day1(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
}

/* ---- ALD-04: 62% covered, dim: low_light scaled up ----
 * 15 of 24 hourly readings at 100 lux = 1500 lux-h over 15/24 = 0.625 of
 * the day, so the estimate is 1500 / 0.625 = 2400. 62% is over the 50%
 * line, so it is judged (low_light, not insufficient_data). */
static void test_ald04_partial_day_scaled_up(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, 15u, DIM_RAW);
    roll_to_day1(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, DIM_DAY_LUX_H);
}

/* ---- ALD-05: 41% covered: insufficient_data, not low_light ----
 * 10 of 24 readings (10 x 100 / 24 = 41%, rounded down) is under the 50%
 * line, so the dim readings are never judged as low light. */
static void test_ald05_under_half_insufficient(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, 10u, DIM_RAW);
    roll_to_day1(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].kind, GT_ALERT_INSUFFICIENT_DATA);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, 41u);
}

/* ---- ALD-06: exactly 50% covered is still judged ----
 * The rule is covered_pct < 100 - insufficient_pct, so 12 of 24 (50%) is
 * judged: 1200 lux-h / 0.5 = 2400, low_light. */
static void test_ald06_exactly_half_is_judged(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY / 2u, DIM_RAW);
    roll_to_day1(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].value, DIM_DAY_LUX_H);
}

/* ---- ALD-07: finish judges the open day once ----
 * A full dim day 0 (low_light when day 1's first reading arrives), then
 * finish with day 1 holding just that 1 reading: 1 x 100 / 24 = 4%
 * covered, so insufficient_data value 4, stamped at day 1's end. This is
 * the documented "partial last day" behaviour (SoakTargets.md C3 item 3).
 * A second finish adds nothing. */
static void test_ald07_finish_judges_open_day_once(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, DIM_RAW);
    feed_light_run(&analysis, next_us, 1u, DIM_RAW);
    gt_analysis_finish(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *insufficient = harness_find_alert(&rec, GT_ALERT_INSUFFICIENT_DATA, 0);
    CHECK(insufficient != NULL);
    if (insufficient != NULL) {
        CHECK_EQ(insufficient->timestamp_us, HARNESS_T0_US + 2u * DAY_US);
        CHECK_EQ(insufficient->value, 4u);
    }

    gt_analysis_finish(&analysis);
    EXPECT_ALERTS(&rec, expected);
}

/* ---- ALD-08: a 3-day jump reports the 2 empty days ----
 * A full bright day 0 (no alert), then the next record at day 3's
 * midnight. Days 1 and 2 had no records at all: one insufficient_data
 * each, value 0, stamped at each one's end. */
static void test_ald08_skipped_days_insufficient(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, BRIGHT_RAW);
    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + 3u * DAY_US, BRIGHT_RAW));

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 2u * DAY_US);
    CHECK_EQ(rec.alerts[0].value, 0u);
    CHECK_EQ(rec.alerts[1].timestamp_us, HARNESS_T0_US + 3u * DAY_US);
    CHECK_EQ(rec.alerts[1].value, 0u);
}

static const test_case_t tests[] = {
    { "ALD-01", "full bright day: no low_light",            test_ald01_bright_day_no_alert },
    { "ALD-02", "full dim day: one low_light at day end",   test_ald02_dim_day_low_light },
    { "ALD-03", "12 h bright + 12 h dark: no alert",        test_ald03_half_bright_day_totalled },
    { "ALD-04", "62% covered, dim: low_light scaled up",    test_ald04_partial_day_scaled_up },
    { "ALD-05", "41% covered: insufficient, no low_light",  test_ald05_under_half_insufficient },
    { "ALD-06", "exactly 50% covered is still judged",      test_ald06_exactly_half_is_judged },
    { "ALD-07", "finish judges the open day once",          test_ald07_finish_judges_open_day_once },
    { "ALD-08", "3-day jump: 2 empty days insufficient",    test_ald08_skipped_days_insufficient },
};

int main(void)
{
    return RUN_TESTS(tests);
}
