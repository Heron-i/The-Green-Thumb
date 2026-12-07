/* Unit tests for the analysis engine's partial-day light judgement
 * (src/analysis/analysis.c): gt_analysis_feed and gt_analysis_finish on
 * UTC days the log only partly covers (it started or stopped mid-day).
 *
 * Purpose: prove the partial-day rules in analysis.h. A day's observation
 * window runs from the later of its midnight and the log's first record to
 * the earlier of its next midnight and the log's end (the latest time any
 * record covers: a light DATA covers one light period, a soil DATA only
 * its own time, a GAP missed x period; mixed 1 s / 60 s runs are in
 * test_analysis_mixed_window.c, AMW).
 *   - complete day (window + one light period >= 24 h): judged as in
 *     test_analysis_light_day.c (ALD);
 *   - partial day, light covering under 90% of the window: a real outage
 *     inside the recorded part, so one analysis_insufficient_data,
 *     value = % of the window covered, stamped at the day's end;
 *   - partial day otherwise: no alert at all (a total from part of a day is
 *     never scaled up to 24 h and judged), and partial_days counts it.
 * Every case checks every alert kind, so a duplicate or stray alert fails
 * it. Pure logic: scripted records, no log on disk. Run under make test /
 * asan / memcheck. Implements APD-01 through APD-10.
 *
 * Config: as ALD, light_period_us is 1 h (a full day is 24 readings, each
 * adding lux x 1.0 lux-hours) and light_timeout_us is 7 days, so missing
 * readings never raise sensor_offline here. insufficient_pct is the
 * default. lux = raw / 1.2, so raw 120 is 100 lux and raw 1440 is 1200. */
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
#define SOIL_OK_RAW    500u      /* between the dry and wet lines: no soil alerts */
#define DIM_DAY_LUX_H  2400u

/* Start an engine with the default config, hourly light readings and a
 * 7-day light timeout (see the header comment). */
static void start_hourly(gt_analysis *analysis, alert_recorder *rec)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.light_period_us = HOUR_US;
    cfg.light_timeout_us = 7u * DAY_US;
    CHECK_EQ(harness_start(analysis, rec, &cfg), GT_OK);
}

/* One light reading at midnight `day` days after T0: it judges the day
 * before. The day it opens is never judged (no finish). */
static void roll_to_day(gt_analysis *analysis, uint64_t day)
{
    feed(analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + day * DAY_US, BRIGHT_RAW));
}

/* ---- APD-01: log starts at noon, sensor fine: no alert ----
 * 12 dim hours from 12:00 cover the whole 12 h window, so day 0 is partial
 * and not judged. (Old rule: 50% of the day, scaled x2 -> low_light.) */
static void test_apd01_noon_start_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US + 12u * HOUR_US, 12u, DIM_RAW);
    roll_to_day(&analysis, 1u);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- APD-02: log starts at 06:00 (75% of day): not scaled up ----
 * 18 dim hours, the night included, would scale to 2400 (low_light) if
 * extrapolated to 24 h. The day is partial, so nothing is raised. */
static void test_apd02_morning_start_not_scaled(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US + 6u * HOUR_US, 18u, DIM_RAW);
    roll_to_day(&analysis, 1u);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- APD-03: log ends at noon, sensor fine: no alert ----
 * A full bright day 0 (judged, no alert), then 12 dim hours of day 1 and
 * finish. Day 1's window ends at the last reading + 1 h = 12:00 and is
 * fully covered: partial, not judged. (Old rule: low_light at 50%.) */
static void test_apd03_noon_end_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, BRIGHT_RAW);
    feed_light_run(&analysis, next_us, 12u, DIM_RAW);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- APD-04: outage inside a partial first day is still reported ----
 * Log starts 12:00: 2 dim readings, then a light GAP of 10 (14:00-24:00).
 * 2 of the window's 12 h covered = 16%: insufficient_data value 16 at
 * day 0's end. Not counted as a quiet partial day. */
static void test_apd04_outage_on_partial_first_day(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US + 12u * HOUR_US, 2u, DIM_RAW);
    feed(&analysis, gap_rec(GT_SENSOR_LIGHT, next_us, 10u));
    roll_to_day(&analysis, 1u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, 16u);
    CHECK_EQ(analysis.partial_days, 0u);
}

/* ---- APD-05: outage inside a partial last day is still reported ----
 * A full bright day 0, then day 1: 2 dim readings and a light GAP of 10,
 * then finish. The GAP counts toward the window (the log ran to 12:00)
 * but not toward coverage: 2 of 12 h = 16%, insufficient_data value 16
 * at day 1's end. */
static void test_apd05_outage_on_partial_last_day(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, BRIGHT_RAW);
    next_us = feed_light_run(&analysis, next_us, 2u, DIM_RAW);
    feed(&analysis, gap_rec(GT_SENSOR_LIGHT, next_us, 10u));
    gt_analysis_finish(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 2u * DAY_US);
    CHECK_EQ(rec.alerts[0].value, 16u);
    CHECK_EQ(analysis.partial_days, 0u);
}

/* ---- APD-06: a complete day after a partial one is judged ----
 * Log starts 12:00 (12 bright hours, partial), then a full dim day 1, then
 * a reading at day 2's midnight: one low_light for day 1 only, value
 * 2400, stamped at day 1's end. */
static void test_apd06_complete_day_after_partial(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US + 12u * HOUR_US, 12u, BRIGHT_RAW);
    feed_light_run(&analysis, next_us, READINGS_DAY, DIM_RAW);
    roll_to_day(&analysis, 2u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 2u * DAY_US);
    CHECK_EQ(rec.alerts[0].value, DIM_DAY_LUX_H);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- APD-07: a whole day with no light, log running: insufficient ----
 * Log starts 12:00 with light (partial day 0, quiet). Day 1 has soil
 * readings every minute but no light at all; light returns at day 2's
 * midnight. Day 1 is inside the log, so it is an outage: insufficient_data
 * value 0 at day 1's end. */
static void test_apd07_light_missing_full_day(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US + 12u * HOUR_US, 12u, BRIGHT_RAW);
    feed_soil_run(&analysis, HARNESS_T0_US + DAY_US, (uint32_t)(DAY_US / GT_ANALYSIS_SOIL_PERIOD_US),
                  SOIL_OK_RAW);
    roll_to_day(&analysis, 2u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 2u * DAY_US);
    CHECK_EQ(rec.alerts[0].value, 0u);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- APD-08: a log inside one day (09:00-16:00): no alert ----
 * 7 dim readings, then finish: the window is 7 h and fully covered.
 * (Old rule: 7 of 24 = 29% -> insufficient_data.) */
static void test_apd08_log_within_one_day(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US + 9u * HOUR_US, 7u, DIM_RAW);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- APD-09: last reading at 23:00 + 1 h period: complete ----
 * 24 dim readings 00:00-23:00, then finish. The last one covers up to
 * midnight, so the day is complete and judged: low_light 2400. */
static void test_apd09_finish_on_complete_day(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US, READINGS_DAY, DIM_RAW);
    gt_analysis_finish(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, DIM_DAY_LUX_H);
    CHECK_EQ(analysis.partial_days, 0u);
}

/* ---- APD-10: start within one period of midnight: complete ----
 * 24 dim readings from 00:30. The window is 23.5 h, within one light
 * period of a full day, so day 0 counts as complete and is judged:
 * low_light 2400 at day 0's end. */
static void test_apd10_start_near_midnight_complete(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    start_hourly(&analysis, &rec);

    feed_light_run(&analysis, HARNESS_T0_US + HOUR_US / 2u, READINGS_DAY, DIM_RAW);
    roll_to_day(&analysis, 1u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_LOW_LIGHT] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, DIM_DAY_LUX_H);
    CHECK_EQ(analysis.partial_days, 0u);
}

static const test_case_t tests[] = {
    { "APD-01", "noon start, sensor fine: no alert",        test_apd01_noon_start_no_alert },
    { "APD-02", "06:00 start (75%): not scaled up",         test_apd02_morning_start_not_scaled },
    { "APD-03", "noon end, sensor fine: no alert",          test_apd03_noon_end_no_alert },
    { "APD-04", "outage on partial first day: insufficient", test_apd04_outage_on_partial_first_day },
    { "APD-05", "outage on partial last day: insufficient", test_apd05_outage_on_partial_last_day },
    { "APD-06", "complete day after partial is judged",     test_apd06_complete_day_after_partial },
    { "APD-07", "no light for a whole logged day: insuff.", test_apd07_light_missing_full_day },
    { "APD-08", "log inside one day: no alert",             test_apd08_log_within_one_day },
    { "APD-09", "finish on a complete day: judged",         test_apd09_finish_on_complete_day },
    { "APD-10", "start within 1 period of 00:00: complete", test_apd10_start_near_midnight_complete },
};

int main(void)
{
    return RUN_TESTS(tests);
}
