/* Unit tests for feeding records into the dashboard status
 * (src/web/web_status.c): gt_web_status_init and gt_web_status_feed.
 *
 * Purpose: prove the status keeps the newest soil and light reading with
 * its time, that GAPs are never taken as readings, and that light is
 * totalled per UTC day with the last GT_WEB_DAYS finished days kept.
 * Implements WSF-01 through WSF-06. What the page makes of it (online /
 * stale, plant status) is test_web_status_snapshot.c; the event history is
 * test_web_status_events.c.
 *
 * What these tests cannot prove: that the records come from the real log
 * in order. That is log_tail's job (tests/notify/test_log_tail*.c). */
#include <math.h>

#include "check.h"
#include "web_fixture.h"
#include "web_status.h"

static gt_web_status status;   /* static: the struct is about 12 KiB */

/* ---- WSF-01: init refuses NULL args and bad thresholds ---- */
static void test_wsf01_init_rejects_bad_args(void)
{
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    CHECK_EQ(gt_web_status_init(NULL, &cfg), GT_ERR_INVAL);
    CHECK_EQ(gt_web_status_init(&status, NULL), GT_ERR_INVAL);
    cfg.soil_wet_raw = cfg.soil_dry_raw;   /* wet must be above dry */
    CHECK_EQ(gt_web_status_init(&status, &cfg), GT_ERR_INVAL);
    gt_analysis_cfg_default(&cfg);
    CHECK_EQ(gt_web_status_init(&status, &cfg), GT_OK);
    CHECK_EQ(status.records, 0);
    CHECK_EQ(status.light.has_data, 0);
    CHECK_EQ(status.soil.has_data, 0);
}

/* ---- WSF-02: the newest soil and light readings are kept with their times ---- */
static void test_wsf02_keeps_newest_readings(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0, 700);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + WEB_SEC_US, 300);
    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + WEB_MIN_US, 720);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + WEB_MIN_US + WEB_SEC_US, 360);

    CHECK_EQ(status.records, 4);
    CHECK_EQ(status.soil.has_data, 1);
    CHECK_EQ(status.soil.raw, 720);
    CHECK_EQ(status.soil.last_us, WEB_T0 + WEB_MIN_US);
    CHECK_EQ(status.light.has_data, 1);
    CHECK_EQ(status.light.raw, 360);
    CHECK_EQ(status.light.last_us, WEB_T0 + WEB_MIN_US + WEB_SEC_US);
}

/* ---- WSF-03: the light reading is shown in lux (raw / 1.2) ---- */
static void test_wsf03_light_shown_in_lux(void)
{
    web_status_default(&status);
    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0, WEB_RAW_FOR_LUX(1000));
    gt_web_snapshot snapshot;
    gt_web_status_snapshot(&status, WEB_T0, &snapshot);
    CHECK_EQ(snapshot.light.raw, 1200);
    CHECK(fabs(snapshot.light.lux - 1000.0) < 0.001);
}

/* ---- WSF-04: a GAP is not a reading ----
 * Missing readings must never show as the "latest" value. */
static void test_wsf04_gap_is_not_a_reading(void)
{
    web_status_default(&status);
    gt_record gap = web_gap(GT_SENSOR_SOIL, WEB_T0, 5);
    gt_web_status_feed(&status, &gap);
    CHECK_EQ(status.soil.has_data, 0);

    web_feed_data(&status, GT_SENSOR_SOIL, WEB_T0 + WEB_MIN_US, 650);
    gap = web_gap(GT_SENSOR_SOIL, WEB_T0 + 2u * WEB_MIN_US, 3);
    gt_web_status_feed(&status, &gap);
    CHECK_EQ(status.soil.raw, 650);
    CHECK_EQ(status.soil.last_us, WEB_T0 + WEB_MIN_US);
    CHECK_EQ(status.records, 3);   /* GAPs are still counted as records fed */
}

/* ---- WSF-05: a day's light total moves to the history at UTC midnight ----
 * One hour at 1000 lux is 1000 lux-hours, covering 1/24 of the day (4%). */
static void test_wsf05_day_total_moves_at_midnight(void)
{
    web_status_default(&status);
    web_feed_light_run(&status, WEB_T0, 3600, WEB_RAW_FOR_LUX(1000));
    CHECK_EQ(status.day_count, 0);   /* the day is still open */

    gt_web_snapshot snapshot;
    gt_web_status_snapshot(&status, WEB_T0 + WEB_HOUR_US, &snapshot);
    CHECK(fabs(snapshot.today_lux_hours - 1000.0) < 0.01);

    web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + WEB_DAY_US, WEB_RAW_FOR_LUX(1000));
    CHECK_EQ(status.day_count, 1);
    gt_web_status_snapshot(&status, WEB_T0 + WEB_DAY_US, &snapshot);
    CHECK_EQ(snapshot.day_count, 1);
    CHECK_EQ(snapshot.days[0].day_index, WEB_T0 / WEB_DAY_US);
    CHECK(fabs(snapshot.days[0].lux_hours - 1000.0) < 0.01);
    CHECK_EQ(snapshot.days[0].covered_pct, 4);
    CHECK_EQ(snapshot.today_index, WEB_T0 / WEB_DAY_US + 1u);
    CHECK(snapshot.today_lux_hours < 1.0);   /* one reading of the new day */
}

/* ---- WSF-06: only the newest GT_WEB_DAYS finished days are kept, oldest first ---- */
static void test_wsf06_day_history_keeps_seven(void)
{
    web_status_default(&status);
    /* Invariant: days 0..day-1 each got one light reading at their midnight. */
    for (uint64_t day = 0; day < 10; day++) {
        web_feed_data(&status, GT_SENSOR_LIGHT, WEB_T0 + day * WEB_DAY_US, 120);
    }
    /* Days 0..8 are finished (day 9 is open); the ring keeps days 2..8. */
    gt_web_snapshot snapshot;
    gt_web_status_snapshot(&status, WEB_T0 + 9u * WEB_DAY_US, &snapshot);
    CHECK_EQ(snapshot.day_count, GT_WEB_DAYS);
    CHECK_EQ(snapshot.days[0].day_index, WEB_T0 / WEB_DAY_US + 2u);
    CHECK_EQ(snapshot.days[GT_WEB_DAYS - 1u].day_index, WEB_T0 / WEB_DAY_US + 8u);
}

static const test_case_t tests[] = {
    {"WSF-01", "init refuses NULL args and bad thresholds", test_wsf01_init_rejects_bad_args},
    {"WSF-02", "newest soil and light readings are kept", test_wsf02_keeps_newest_readings},
    {"WSF-03", "the light reading is shown in lux", test_wsf03_light_shown_in_lux},
    {"WSF-04", "a GAP is not a reading", test_wsf04_gap_is_not_a_reading},
    {"WSF-05", "day light total moves at UTC midnight", test_wsf05_day_total_moves_at_midnight},
    {"WSF-06", "the newest 7 finished days are kept", test_wsf06_day_history_keeps_seven},
};

int main(void)
{
    return RUN_TESTS(tests);
}
