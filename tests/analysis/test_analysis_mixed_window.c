/* Unit tests for the analysis engine's observation window when light and
 * soil sample at different rates (src/analysis/analysis.c):
 * gt_analysis_feed and gt_analysis_finish on short recordings with 1 s
 * light and 60 s soil readings, the hub's real periods.
 *
 * Purpose: regression for the Pi hardware test at b5b4f62. A 316 s run
 * (317 light + 6 soil readings) gave a false analysis_insufficient_data
 * at 88%: the last soil reading was taken to cover 60 s past its own
 * time, so the window ended about 360 s in while light only covered 317 s.
 * The window's end (end_us) now comes from:
 *   - a light DATA: its time + one light period (the time that reading covers);
 *   - a GAP for one sensor: its time + missed x that sensor's period;
 *   - a soil DATA: its own time only (the log was running then, no later).
 * So a healthy recording is fully covered whenever it stops relative to
 * the last soil reading, and light that is really missing (light silent
 * while soil goes on, or a light GAP) still lowers the coverage.
 * Every case checks every alert kind, so a stray alert fails it. Pure
 * logic: scripted records, no log on disk. Run under make test / asan /
 * memcheck. Implements AMW-01 through AMW-08.
 *
 * Config: the defaults (light 1 s, soil 60 s, light timeout 3 s,
 * insufficient_pct 10, so under 90% of a window covered is an outage).
 * Each recording starts at noon (or 23:58 for the midnight cases), so
 * every day here is partial and never judged for low_light. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

#define SECOND_US      1000000ull
#define MINUTE_US      (60ull * SECOND_US)
#define HOUR_US        (60ull * MINUTE_US)
#define DAY_US         GT_ANALYSIS_DAY_US
#define NOON_US        (HARNESS_T0_US + 12u * HOUR_US)
#define BEFORE_MIDNIGHT_US (HARNESS_T0_US + DAY_US - 2u * MINUTE_US)   /* 23:58:00 */
#define LIGHT_RAW      1440u     /* 1200 lux: the value doesn't matter on a partial day */
#define SOIL_OK_RAW    500u      /* between the dry and wet lines: no soil alerts */
#define PI_LIGHT_COUNT 317u      /* the hardware run: 317 light readings */
#define PI_SOIL_COUNT  6u        /* and 6 soil readings, the last at 300 s */

/* Feed a mixed recording in time order: light_count light readings one
 * light period apart and soil_count soil readings one soil period apart,
 * both starting at start_us. When a light and a soil reading share a time,
 * the light one goes first. The last light reading covers up to
 * start_us + light_count s, which is where the run "stopped". */
static void feed_mixed(gt_analysis *analysis, uint64_t start_us, uint32_t light_count,
                       uint32_t soil_count)
{
    uint64_t light_period_us = analysis->cfg.light_period_us;
    uint64_t soil_period_us = analysis->cfg.soil_period_us;
    uint32_t light_index = 0;
    uint32_t soil_index = 0;
    /* Invariant: every reading earlier than both next times has been fed. */
    while (light_index < light_count || soil_index < soil_count) {
        uint64_t light_us = start_us + light_index * light_period_us;
        uint64_t soil_us = start_us + soil_index * soil_period_us;
        int light_next = light_index < light_count
                         && (soil_index >= soil_count || light_us <= soil_us);
        if (light_next) {
            feed(analysis, data_rec(GT_SENSOR_LIGHT, light_us, LIGHT_RAW));
            light_index++;
        } else {
            feed(analysis, data_rec(GT_SENSOR_SOIL, soil_us, SOIL_OK_RAW));
            soil_index++;
        }
    }
}

/* ---- AMW-01: the Pi run (317 light, 6 soil): no alert ----
 * Light 0..316 s, soil 0..300 s, then finish. The window is 0..317 s and
 * light covers all of it. (Old rule: the soil at 300 s stretched the
 * window to 360 s, 317/360 = 88% -> insufficient_data.) */
static void test_amw01_pi_run_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, NOON_US, PI_LIGHT_COUNT, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- AMW-02: stop at the last soil reading: no alert ----
 * Light 0..300 s, soil 0..300 s: the last light and soil share 300 s.
 * Window 0..301 s, fully covered. (Old: 301/360 = 83%.) */
static void test_amw02_stop_at_last_soil(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, NOON_US, 301u, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- AMW-03: stop 1 s after the last soil: no alert ----
 * Light 0..301 s, soil 0..300 s. Window 0..302 s, fully covered.
 * (Old: 302/360 = 83%.) */
static void test_amw03_stop_1s_after_soil(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, NOON_US, 302u, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- AMW-04: stop 59 s after the last soil: no alert ----
 * Light 0..359 s, soil 0..300 s: the run stops just before the next soil
 * reading is due. Window 0..360 s, fully covered. (This boundary passed
 * under the old rule too, and must keep passing.) */
static void test_amw04_stop_59s_after_soil(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, NOON_US, 360u, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 1u);
}

/* ---- AMW-05: light goes silent, soil goes on: insufficient ----
 * Light 0..199 s, soil 0..300 s. The soil readings show the log ran to
 * 300 s, so the window is 0..300 s and light covers 200 s of it: 66%,
 * insufficient_data value 66 at the day's end. The soil reading at 240 s
 * also finds light past its 3 s timeout: sensor_offline at 199 + 3 s. */
static void test_amw05_light_silent_soil_on(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, NOON_US, 200u, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = {
        [GT_ALERT_INSUFFICIENT_DATA] = 1, [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *offline = harness_find_alert(&rec, GT_ALERT_SENSOR_OFFLINE, 0);
    CHECK(offline != NULL);
    if (offline != NULL) {
        CHECK_EQ(offline->sensor_id, GT_SENSOR_LIGHT);
        CHECK_EQ(offline->timestamp_us, NOON_US + 202u * SECOND_US);
    }
    const gt_alert *insufficient = harness_find_alert(&rec, GT_ALERT_INSUFFICIENT_DATA, 0);
    CHECK(insufficient != NULL);
    if (insufficient != NULL) {
        CHECK_EQ(insufficient->sensor_id, GT_SENSOR_LIGHT);
        CHECK_EQ(insufficient->timestamp_us, HARNESS_T0_US + DAY_US);
        CHECK_EQ(insufficient->value, 66u);
    }
    CHECK_EQ(analysis.partial_days, 0u);
}

/* ---- AMW-06: a light GAP still stretches the window ----
 * Light 0..99 s, then a light GAP of 217 at 100 s (100..317 s), with soil
 * 0..300 s around it. The GAP reaches past the last soil reading, so the
 * window is 0..317 s; light covers 100 s: 31%, insufficient_data value 31.
 * The GAP is longer than light's 3 s timeout: sensor_offline at 100 s. */
static void test_amw06_light_gap_counts(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, NOON_US, 100u, 2u);   /* soil at 0 s and 60 s */
    feed(&analysis, gap_rec(GT_SENSOR_LIGHT, NOON_US + 100u * SECOND_US, 217u));
    feed_soil_run(&analysis, NOON_US + 2u * MINUTE_US, PI_SOIL_COUNT - 2u, SOIL_OK_RAW);
    gt_analysis_finish(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = {
        [GT_ALERT_INSUFFICIENT_DATA] = 1, [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *offline = harness_find_alert(&rec, GT_ALERT_SENSOR_OFFLINE, 0);
    CHECK(offline != NULL);
    if (offline != NULL) {
        CHECK_EQ(offline->timestamp_us, NOON_US + 100u * SECOND_US);
    }
    const gt_alert *insufficient = harness_find_alert(&rec, GT_ALERT_INSUFFICIENT_DATA, 0);
    CHECK(insufficient != NULL);
    if (insufficient != NULL) {
        CHECK_EQ(insufficient->timestamp_us, HARNESS_T0_US + DAY_US);
        CHECK_EQ(insufficient->value, 31u);
    }
    CHECK_EQ(analysis.partial_days, 0u);
}

/* ---- AMW-07: the Pi run across UTC midnight: no alert ----
 * The same 317 light + 6 soil readings, starting 23:58:00. Day 0 (120 s,
 * judged when the 00:00:00 light reading arrives) and day 1 (00:00:00 to
 * 00:03:17, judged at finish) are both partial and fully covered.
 * (Old: day 1's window ran to the last soil (00:03:00) + 60 s, so
 * 197/240 = 82% -> insufficient_data.) */
static void test_amw07_across_midnight_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, BEFORE_MIDNIGHT_US, PI_LIGHT_COUNT, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    CHECK_EQ(analysis.partial_days, 2u);
}

/* ---- AMW-08: across midnight, light dies after 00:00: day 1 only ----
 * Light 23:58:00..00:00:29, soil 23:58:00..00:03:00. Day 0 is fully
 * covered (partial, quiet). Day 1's window is 00:00:00..00:03:00 (the last
 * soil reading) and light covers 30 s of its 180: 16%, insufficient_data
 * value 16 stamped at day 1's end. The 00:01:00 soil reading finds light
 * past its timeout: sensor_offline at 00:00:29 + 3 s. */
static void test_amw08_midnight_light_dies(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_mixed(&analysis, BEFORE_MIDNIGHT_US, 150u, PI_SOIL_COUNT);
    gt_analysis_finish(&analysis);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = {
        [GT_ALERT_INSUFFICIENT_DATA] = 1, [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *offline = harness_find_alert(&rec, GT_ALERT_SENSOR_OFFLINE, 0);
    CHECK(offline != NULL);
    if (offline != NULL) {
        CHECK_EQ(offline->timestamp_us, HARNESS_T0_US + DAY_US + 32u * SECOND_US);
    }
    const gt_alert *insufficient = harness_find_alert(&rec, GT_ALERT_INSUFFICIENT_DATA, 0);
    CHECK(insufficient != NULL);
    if (insufficient != NULL) {
        CHECK_EQ(insufficient->sensor_id, GT_SENSOR_LIGHT);
        CHECK_EQ(insufficient->timestamp_us, HARNESS_T0_US + 2u * DAY_US);
        CHECK_EQ(insufficient->value, 16u);
    }
    CHECK_EQ(analysis.partial_days, 1u);
}

static const test_case_t tests[] = {
    { "AMW-01", "Pi run (317 light, 6 soil): no alert",     test_amw01_pi_run_no_alert },
    { "AMW-02", "stop at the last soil reading: no alert",  test_amw02_stop_at_last_soil },
    { "AMW-03", "stop 1 s after last soil: no alert",       test_amw03_stop_1s_after_soil },
    { "AMW-04", "stop 59 s after last soil: no alert",      test_amw04_stop_59s_after_soil },
    { "AMW-05", "light silent, soil on: insufficient",      test_amw05_light_silent_soil_on },
    { "AMW-06", "light GAP still stretches the window",     test_amw06_light_gap_counts },
    { "AMW-07", "Pi run across midnight: no alert",         test_amw07_across_midnight_no_alert },
    { "AMW-08", "midnight, light dies: day 1 insufficient", test_amw08_midnight_light_dies },
};

int main(void)
{
    return RUN_TESTS(tests);
}
