/* Unit tests for the dashboard's 7-day report (src/web/web_status.c): the
 * per-day light and soil totals kept by local calendar day, and the report
 * of the last 7 days that gt_web_status_snapshot builds from them.
 *
 * Purpose: prove each day's light total, coverage and verdict (enough /
 * low / not enough readings / in progress), and its soil driest, wettest
 * and share too dry or too wet, land on the right local day, that the
 * report always has 7 days ending today (empty days included), and that
 * days roll out of the ring oldest first. The time zone comes from TZ, as
 * on the Pi; each test sets its own. Implements WSD-01 through WSD-08.
 *
 * The light tests use a 60 s light period (one reading a minute covers a
 * minute), so a full day is 1440 readings instead of 86400.
 *
 * What these tests cannot prove: the Pi's own time zone setting
 * (timedatectl), which the on-Pi check looks at. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "web_fixture.h"
#include "web_status.h"

static gt_web_status status;   /* static: the struct is large */
static gt_web_snapshot snapshot;

#define TODAY 20000   /* WEB_T0's UTC day, 2024-10-04 */

/* Use time zone `zone` (a POSIX TZ string, so no tz database is needed). */
static void use_zone(const char *zone)
{
    setenv("TZ", zone, 1);
    tzset();
}

/* A status whose light readings each cover a minute (see the header). */
static void minute_light_status(void)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.light_period_us = WEB_MIN_US;
    cfg.light_timeout_us = 3u * WEB_MIN_US;
    gt_web_status_init(&status, &cfg);
}

/* `count` light readings of `lux`, one per minute from start_us. */
static void minute_light_run(uint64_t start_us, uint32_t count, uint32_t lux)
{
    /* Invariant: readings 0..reading-1 have been fed. */
    for (uint32_t reading = 0; reading < count; reading++) {
        web_feed_data(&status, GT_SENSOR_LIGHT, start_us + reading * WEB_MIN_US,
                      WEB_RAW_FOR_LUX(lux));
    }
}

/* 1 if value is within 0.01 of expected. */
static int near(double value, double expected)
{
    return value > expected - 0.01 && value < expected + 0.01;
}

/* ---- WSD-01: calendar dates and day numbers convert both ways ---- */
static void test_wsd01_civil_conversion(void)
{
    CHECK_EQ(gt_web_days_from_civil(1970, 1, 1), 0);
    CHECK_EQ(gt_web_days_from_civil(2024, 10, 4), TODAY);
    CHECK_EQ(gt_web_days_from_civil(2024, 2, 29), 19782);
    CHECK_EQ(gt_web_days_from_civil(1969, 12, 31), -1);
    int year = 0;
    unsigned month = 0, mday = 0;
    gt_web_civil_from_days(19782, &year, &month, &mday);
    CHECK(year == 2024 && month == 2 && mday == 29);
    gt_web_civil_from_days(-1, &year, &month, &mday);
    CHECK(year == 1969 && month == 12 && mday == 31);
    gt_web_civil_from_days(TODAY, &year, &month, &mday);
    CHECK(year == 2024 && month == 10 && mday == 4);
}

/* ---- WSD-02: the local day follows TZ ----
 * MST7 is 7 h behind UTC: UTC midnight is 17:00 the evening before. */
static void test_wsd02_local_day_follows_zone(void)
{
    uint64_t into_day_us = 0;
    use_zone("UTC0");
    CHECK_EQ(gt_web_local_day(WEB_T0, &into_day_us), TODAY);
    CHECK_EQ(into_day_us, 0);
    CHECK_EQ(gt_web_local_day(WEB_T0 - 1u, NULL), TODAY - 1);
    use_zone("MST7");
    CHECK_EQ(gt_web_local_day(WEB_T0, &into_day_us), TODAY - 1);
    CHECK_EQ(into_day_us, 17u * WEB_HOUR_US);
    CHECK_EQ(gt_web_local_day(WEB_T0 + 7u * WEB_HOUR_US - WEB_SEC_US, &into_day_us), TODAY - 1);
    CHECK_EQ(into_day_us, WEB_DAY_US - WEB_SEC_US);
    CHECK_EQ(gt_web_local_day(WEB_T0 + 7u * WEB_HOUR_US, &into_day_us), TODAY);
    CHECK_EQ(into_day_us, 0);
}

/* ---- WSD-03: a day's soil: driest, wettest, share too dry / too wet ----
 * 2 readings below 400 (dry), 5 in range, 3 above 1200 (wet). */
static void test_wsd03_soil_summary(void)
{
    use_zone("UTC0");
    web_status_default(&status);
    uint64_t start_us = WEB_T0 + WEB_HOUR_US;
    web_feed_soil_run(&status, start_us, 2, 300);
    web_feed_soil_run(&status, start_us + 2u * WEB_MIN_US, 5, 800);
    web_feed_soil_run(&status, start_us + 7u * WEB_MIN_US, 3, 1300);
    gt_web_status_snapshot(&status, WEB_T0 + 12u * WEB_HOUR_US, &snapshot);
    const gt_web_report_day *today = &snapshot.report[GT_WEB_REPORT_DAYS - 1u];
    CHECK_EQ(today->day_number, TODAY);
    CHECK(today->year == 2024 && today->month == 10 && today->mday == 4);
    CHECK_EQ(today->soil_count, 10);
    CHECK_EQ(today->soil_min, 300);
    CHECK_EQ(today->soil_max, 1300);
    CHECK_EQ(today->dry_pct, 20);
    CHECK_EQ(today->wet_pct, 30);
    CHECK_EQ(today->verdict, GT_WEB_DAY_IN_PROGRESS);
}

/* ---- WSD-04: the report is always 7 days ending today ----
 * Only the day before yesterday has a reading; the rest are empty. */
static void test_wsd04_seven_days_ending_today(void)
{
    use_zone("UTC0");
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 - 2u * WEB_DAY_US + WEB_HOUR_US, 800);
    gt_web_status_snapshot(&status, WEB_T0 + 12u * WEB_HOUR_US, &snapshot);
    /* Invariant: report[0..index-1] are the days TODAY-6 .. TODAY-7+index. */
    for (uint32_t index = 0; index < GT_WEB_REPORT_DAYS; index++) {
        CHECK_EQ(snapshot.report[index].day_number, TODAY - 6 + (int64_t)index);
        CHECK_EQ(snapshot.report[index].soil_count, index == 4u ? 1u : 0u);
        CHECK_EQ(snapshot.report[index].has_light, 0);
    }
    CHECK_EQ(snapshot.report[4].verdict, GT_WEB_DAY_NO_DATA);
    CHECK_EQ(snapshot.report[5].verdict, GT_WEB_DAY_NO_DATA);
    CHECK_EQ(snapshot.report[6].verdict, GT_WEB_DAY_IN_PROGRESS);
    CHECK(snapshot.report[0].year == 2024 && snapshot.report[0].month == 9
          && snapshot.report[0].mday == 28);
}

/* ---- WSD-05: each day's light total, coverage and verdict ----
 * Target 6000 lux-hours. 3 days ago: 500 lux all day = 12000 (enough);
 * 2 days ago: 100 lux all day = 2400 (low); yesterday: 500 lux for half
 * the day (not enough readings); today: 500 lux for 1 h of 2 so far. */
static void test_wsd05_light_verdicts(void)
{
    use_zone("UTC0");
    minute_light_status();
    minute_light_run(WEB_T0 - 3u * WEB_DAY_US, 1440, 500);
    minute_light_run(WEB_T0 - 2u * WEB_DAY_US, 1440, 100);
    minute_light_run(WEB_T0 - 1u * WEB_DAY_US, 720, 500);
    minute_light_run(WEB_T0, 60, 500);
    gt_web_status_snapshot(&status, WEB_T0 + 2u * WEB_HOUR_US, &snapshot);
    const gt_web_report_day *report = snapshot.report;
    CHECK(near(report[3].lux_hours, 12000.0));
    CHECK_EQ(report[3].covered_pct, 100);
    CHECK_EQ(report[3].verdict, GT_WEB_DAY_ENOUGH);
    CHECK(near(report[4].lux_hours, 2400.0));
    CHECK_EQ(report[4].verdict, GT_WEB_DAY_LOW);
    CHECK(near(report[5].lux_hours, 6000.0));
    CHECK_EQ(report[5].covered_pct, 50);
    CHECK_EQ(report[5].verdict, GT_WEB_DAY_NOT_ENOUGH_READINGS);
    CHECK(near(report[6].lux_hours, 500.0));
    CHECK_EQ(report[6].covered_pct, 50);
    CHECK_EQ(report[6].verdict, GT_WEB_DAY_IN_PROGRESS);
    CHECK_EQ(report[6].has_light, 1);
    CHECK_EQ(report[2].verdict, GT_WEB_DAY_NO_DATA);
}

/* ---- WSD-06: the ring keeps the newest 7 days; a late reading finds its day ---- */
static void test_wsd06_ring_keeps_newest_days(void)
{
    use_zone("UTC0");
    web_status_default(&status);
    /* Invariant: days TODAY-8 .. TODAY-8+day-1 each have had one reading. */
    for (uint32_t day = 0; day < 9u; day++) {
        web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 - (8u - day) * WEB_DAY_US + WEB_HOUR_US, 800);
    }
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 - WEB_DAY_US + 2u * WEB_HOUR_US, 900);  /* late */
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 - 10u * WEB_DAY_US, 900);  /* too old: dropped */
    CHECK_EQ(status.report_count, GT_WEB_REPORT_DAYS);
    gt_web_status_snapshot(&status, WEB_T0 + 12u * WEB_HOUR_US, &snapshot);
    CHECK_EQ(snapshot.report[0].soil_count, 1);
    CHECK_EQ(snapshot.report[5].soil_count, 2);
    CHECK_EQ(snapshot.report[5].soil_max, 900);
    CHECK_EQ(snapshot.report[6].soil_count, 1);
}

/* ---- WSD-07: readings land on the local day, not the UTC day ----
 * In MST7, 03:00 UTC is 20:00 the evening before; 08:00 UTC is 01:00. */
static void test_wsd07_local_day_boundaries(void)
{
    use_zone("MST7");
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + 3u * WEB_HOUR_US, 700);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + 8u * WEB_HOUR_US, 800);
    gt_web_status_snapshot(&status, WEB_T0 + 9u * WEB_HOUR_US, &snapshot);
    CHECK_EQ(snapshot.report[6].day_number, TODAY);
    CHECK_EQ(snapshot.report[6].soil_count, 1);
    CHECK_EQ(snapshot.report[6].soil_min, 800);
    CHECK_EQ(snapshot.report[5].day_number, TODAY - 1);
    CHECK_EQ(snapshot.report[5].soil_count, 1);
    CHECK_EQ(snapshot.report[5].soil_min, 700);
    use_zone("UTC0");
}

/* ---- WSD-08: a GAP is not a reading; verdicts have names ---- */
static void test_wsd08_gap_and_verdict_names(void)
{
    use_zone("UTC0");
    web_status_default(&status);
    gt_record gap = web_gap(GT_SENSOR_SOIL, WEB_T0 + WEB_HOUR_US, 5);
    gt_web_status_feed(&status, &gap);
    gt_record light_gap = web_gap(GT_SENSOR_LIGHT, WEB_T0 + WEB_HOUR_US, 5);
    gt_web_status_feed(&status, &light_gap);
    gt_web_status_snapshot(&status, WEB_T0 + 2u * WEB_HOUR_US, &snapshot);
    CHECK_EQ(snapshot.report[6].soil_count, 0);
    CHECK_EQ(snapshot.report[6].has_light, 0);
    CHECK(strcmp(gt_web_day_verdict_name(GT_WEB_DAY_NO_DATA), "no_data") == 0);
    CHECK(strcmp(gt_web_day_verdict_name(GT_WEB_DAY_IN_PROGRESS), "in_progress") == 0);
    CHECK(strcmp(gt_web_day_verdict_name(GT_WEB_DAY_ENOUGH), "enough") == 0);
    CHECK(strcmp(gt_web_day_verdict_name(GT_WEB_DAY_LOW), "low") == 0);
    CHECK(strcmp(gt_web_day_verdict_name(GT_WEB_DAY_NOT_ENOUGH_READINGS),
                 "not_enough_readings") == 0);
    CHECK(strcmp(gt_web_day_verdict_name((gt_web_day_verdict)99), "unknown") == 0);
}

static const test_case_t tests[] = {
    {"WSD-01", "dates and day numbers convert both ways", test_wsd01_civil_conversion},
    {"WSD-02", "the local day follows TZ", test_wsd02_local_day_follows_zone},
    {"WSD-03", "a day's soil: min, max, dry %, wet %", test_wsd03_soil_summary},
    {"WSD-04", "the report is 7 days ending today", test_wsd04_seven_days_ending_today},
    {"WSD-05", "each day's light total and verdict", test_wsd05_light_verdicts},
    {"WSD-06", "the ring keeps the newest 7 days", test_wsd06_ring_keeps_newest_days},
    {"WSD-07", "readings land on the local day", test_wsd07_local_day_boundaries},
    {"WSD-08", "a GAP is no reading; verdict names", test_wsd08_gap_and_verdict_names},
};

int main(void)
{
    return RUN_TESTS(tests);
}
