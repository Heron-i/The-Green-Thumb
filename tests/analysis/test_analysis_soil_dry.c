/* Unit tests for the analysis engine's soil_dry rule (src/analysis/analysis.c):
 * gt_analysis_feed with soil DATA records.
 *
 * Purpose: prove DESIGN.md's *Plant-care alert correctness* rows for dry
 * soil: soil_dry is raised once, on the reading that confirms it
 * (confirm_readings = 3 in a row below soil_dry_raw = 400), never before,
 * and soil_dry_cleared once, after 3 readings in a row above
 * soil_dry_raw + hysteresis_raw (440). Every case checks every alert kind,
 * so a duplicate or stray alert fails it. Pure logic: scripted records, no
 * log on disk. Run under make test / asan / memcheck. Implements ASD-01
 * through ASD-06.
 *
 * Readings are 60 s apart (the soil period), so the soil timeout (180 s)
 * never fires, and every script stays inside one UTC day, so no day is
 * judged. Hysteresis flapping over a long hover is AHY; GAPs breaking the
 * run are AGP. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

/* Readings well clear of the thresholds: DRY_RAW is below 400, WET_ENOUGH_RAW
 * is above the 440 clear line but below the 1200 wet line. */
#define DRY_RAW        380u
#define WET_ENOUGH_RAW 500u
#define SOIL_PERIOD_US GT_ANALYSIS_SOIL_PERIOD_US

/* ---- ASD-01: 3 dry readings raise one soil_dry on the 3rd ----
 * Latency 0: the alert carries the confirming reading's time and raw
 * value. After 2 readings there is nothing yet. */
static void test_asd01_dry_confirmed_on_third(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 2, DRY_RAW);
    /* `= { 0 }` sets every element of the array to 0: no alerts expected. */
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    feed_soil_run(&analysis, next_us, 1, DRY_RAW);
    /* `[GT_ALERT_SOIL_DRY] = 1` sets that one element; the rest are 0. */
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].kind, GT_ALERT_SOIL_DRY);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 2u * SOIL_PERIOD_US);
    CHECK_EQ(rec.alerts[0].value, DRY_RAW);
}

/* ---- ASD-02: 2 dry readings then a wet one: not confirmed ----
 * The wet reading restarts the run, so 2 more dry readings (4 dry of 5,
 * but never 3 in a row) still raise nothing. */
static void test_asd02_two_dry_then_wet_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 2, DRY_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, WET_ENOUGH_RAW);
    feed_soil_run(&analysis, next_us, 2, DRY_RAW);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
}

/* ---- ASD-03: dry held for 30 readings: still one soil_dry ----
 * The alert is held while the soil stays dry, not raised again. */
static void test_asd03_dry_held_no_duplicate(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_soil_run(&analysis, HARNESS_T0_US, 30, DRY_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 2u * SOIL_PERIOD_US);
}

/* ---- ASD-04: readings exactly at soil_dry_raw are not dry ----
 * The rule is raw < 400, so 10 readings of 400 raise nothing; 3 of 399
 * then raise one soil_dry on the 3rd. */
static void test_asd04_at_threshold_not_dry(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 10, GT_ANALYSIS_SOIL_DRY_RAW);
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    feed_soil_run(&analysis, next_us, 3, GT_ANALYSIS_SOIL_DRY_RAW - 1u);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, next_us + 2u * SOIL_PERIOD_US);
    CHECK_EQ(rec.alerts[0].value, GT_ANALYSIS_SOIL_DRY_RAW - 1u);
}

/* ---- ASD-05: 3 readings above 440 clear it, on the 3rd ----
 * After soil_dry, 2 wet readings are not enough; the 3rd raises one
 * soil_dry_cleared with its time and raw value. */
static void test_asd05_cleared_on_third_wet(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 3, DRY_RAW);
    next_us = feed_soil_run(&analysis, next_us, 2, WET_ENOUGH_RAW);
    const uint32_t dry_only[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, dry_only);

    feed_soil_run(&analysis, next_us, 1, WET_ENOUGH_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1,
                                                     [GT_ALERT_SOIL_DRY_CLEARED] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[1].kind, GT_ALERT_SOIL_DRY_CLEARED);
    CHECK_EQ(rec.alerts[1].sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(rec.alerts[1].timestamp_us, next_us);
    CHECK_EQ(rec.alerts[1].value, WET_ENOUGH_RAW);
}

/* ---- ASD-06: a dry reading restarts the clear run ----
 * After soil_dry: 2 wet, 1 dry, 2 wet. Never 3 wet in a row, so no clear,
 * and the dry reading doesn't raise soil_dry again (it is still held). */
static void test_asd06_dry_reading_restarts_clear(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 3, DRY_RAW);
    next_us = feed_soil_run(&analysis, next_us, 2, WET_ENOUGH_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, DRY_RAW);
    feed_soil_run(&analysis, next_us, 2, WET_ENOUGH_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
}

static const test_case_t tests[] = {
    { "ASD-01", "3 dry readings: soil_dry on the 3rd",      test_asd01_dry_confirmed_on_third },
    { "ASD-02", "2 dry then wet: not confirmed",            test_asd02_two_dry_then_wet_no_alert },
    { "ASD-03", "dry held 30 readings: one alert",          test_asd03_dry_held_no_duplicate },
    { "ASD-04", "raw == dry threshold is not dry",          test_asd04_at_threshold_not_dry },
    { "ASD-05", "3 readings above 440: cleared on 3rd",     test_asd05_cleared_on_third_wet },
    { "ASD-06", "dry reading restarts the clear run",       test_asd06_dry_reading_restarts_clear },
};

int main(void)
{
    return RUN_TESTS(tests);
}
