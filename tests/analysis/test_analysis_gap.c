/* Unit tests for how the analysis engine handles GAP records and missing
 * readings (src/analysis/analysis.c): gt_analysis_feed with GAP records.
 *
 * Purpose: prove DESIGN.md's *Plant-care alert correctness* "Gaps are not
 * data" row: no dry or low-light alert is raised from missing data, and a
 * sensor_offline is raised instead. analysis.h's rules for a GAP (value =
 * how many readings never arrived):
 *   - a soil GAP, or a GAP for all sensors, restarts the soil_dry runs, so
 *     a confirmation never spans missing readings;
 *   - a GAP does not break a wet spell (no evidence the soil dried);
 *   - a light or soil GAP covering more than that sensor's timeout
 *     (missed x period > timeout) raises sensor_offline at the GAP's time,
 *     once: a later timeout doesn't raise it again;
 *   - missing light readings don't count toward a day's coverage, so a
 *     mostly missing day is insufficient_data, never low_light.
 * Every case checks every alert kind, so a duplicate or stray alert fails
 * it. Pure logic: scripted records, no log on disk. Run under make test /
 * asan / memcheck. Implements AGP-01 through AGP-07.
 *
 * Default config unless a case says otherwise (soil 60 s period, 180 s
 * timeout; light 1 s, 3 s). Offline by plain timeout is AOF. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

#define SECOND_US      1000000ull
#define HOUR_US        3600000000ull
#define DAY_US         GT_ANALYSIS_DAY_US
#define SOIL_PERIOD_US GT_ANALYSIS_SOIL_PERIOD_US
#define DRY_RAW        380u
#define SOIL_OK_RAW    500u
#define WET_RAW        1300u
#define LIGHT_RAW      1200u
#define DIM_RAW        120u      /* 100 lux: a judged day of it is low light */

/* ---- AGP-01: a soil GAP restarts the dry run ----
 * 2 dry readings, a soil GAP of 1, 1 dry reading: 3 dry readings but not
 * 3 in a row, so no soil_dry. 2 more dry readings then confirm it, once,
 * on the 3rd reading after the GAP. */
static void test_agp01_soil_gap_restarts_dry_run(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 2u, DRY_RAW);
    feed(&analysis, gap_rec(GT_SENSOR_SOIL, next_us, 1u));
    next_us += SOIL_PERIOD_US;
    next_us = feed_soil_run(&analysis, next_us, 1u, DRY_RAW);
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    feed_soil_run(&analysis, next_us, 2u, DRY_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, next_us + SOIL_PERIOD_US);
}

/* ---- AGP-02: a light GAP over 3 s: offline at the GAP, then online ----
 * Light at T0, a light GAP of 4 missed (4 s > 3 s) at T0 + 1 s: one
 * sensor_offline stamped at the GAP's time. Light DATA at T0 + 5 s: one
 * sensor_online. */
static void test_agp02_light_gap_offline_then_online(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US, LIGHT_RAW));
    feed(&analysis, gap_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + SECOND_US, 4u));
    const uint32_t offline[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, offline);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + SECOND_US);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + 5u * SECOND_US, LIGHT_RAW));
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1,
                                                     [GT_ALERT_SENSOR_ONLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[1].sensor_id, GT_SENSOR_LIGHT);
    CHECK_EQ(rec.alerts[1].timestamp_us, HARNESS_T0_US + 5u * SECOND_US);
}

/* ---- AGP-03: a soil GAP of 3 (= 180 s) isn't offline; 4 is ----
 * The GAP rule is missed x 60 s > 180 s. Two engines, each: soil at T0,
 * then a soil GAP at T0 + 60 s. A GAP of 3 raises nothing; a GAP of 4
 * raises one soil sensor_offline at the GAP's time. Each stops right
 * after the GAP, so the timeout rule (AOF) never gets a say. */
static void test_agp03_soil_gap_offline_boundary(void)
{
    gt_analysis analysis;
    alert_recorder rec;

    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);
    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US, SOIL_OK_RAW));
    feed(&analysis, gap_rec(GT_SENSOR_SOIL, HARNESS_T0_US + SOIL_PERIOD_US, 3u));
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);
    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US, SOIL_OK_RAW));
    feed(&analysis, gap_rec(GT_SENSOR_SOIL, HARNESS_T0_US + SOIL_PERIOD_US, 4u));
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].sensor_id, GT_SENSOR_SOIL);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + SOIL_PERIOD_US);
}

/* ---- AGP-04: a GAP for all sensors restarts the dry run, no offline ----
 * 2 dry, a GT_SENSOR_ALL GAP (storage refused records), 1 dry: no
 * soil_dry and no sensor_offline (an all-sensor GAP isn't one sensor
 * going quiet). 2 more dry readings then confirm soil_dry once. */
static void test_agp04_all_sensor_gap_restarts_run(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 2u, DRY_RAW);
    feed(&analysis, gap_rec(GT_SENSOR_ALL, next_us, 5u));
    next_us += SOIL_PERIOD_US;
    next_us = feed_soil_run(&analysis, next_us, 1u, DRY_RAW);
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);

    feed_soil_run(&analysis, next_us, 2u, DRY_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
}

/* ---- AGP-05: a short soil GAP doesn't break a wet spell ----
 * Wet from T0 to 23 h 59 min, a soil GAP of 2 at 24 h (the readings at
 * 24 h and 24 h 01 min never came; 120 s, not offline), wet again from
 * 24 h 02 min to 48 h. The spell still started at T0: soil_overwatered at
 * exactly T0 + 48 h. Midnights passed: 24 h (the GAP) and 48 h. */
static void test_agp05_soil_gap_keeps_wet_spell(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    const uint32_t readings_24h = (uint32_t)(DAY_US / SOIL_PERIOD_US);
    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, readings_24h, WET_RAW);
    feed(&analysis, gap_rec(GT_SENSOR_SOIL, next_us, 2u));
    next_us += 2u * SOIL_PERIOD_US;
    /* 24 h 02 min .. 48 h inclusive: 24 h of readings less the 2 missed. */
    feed_soil_run(&analysis, next_us, readings_24h - 1u, WET_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *overwatered = harness_find_alert(&rec, GT_ALERT_OVERWATERED, 0);
    CHECK(overwatered != NULL);
    if (overwatered != NULL) {
        CHECK_EQ(overwatered->timestamp_us, HARNESS_T0_US + GT_ANALYSIS_OVERWATERED_US);
    }
}

/* ---- AGP-06: GAP offline then its timeout passing: still one offline ----
 * Light at T0, a light GAP of 10 at T0 + 1 s (offline). A soil record at
 * T0 + 20 s is long past light's 3 s timeout, but light is already
 * offline: no second alert. Light DATA then brings it online once. */
static void test_agp06_gap_and_timeout_no_double(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US, LIGHT_RAW));
    feed(&analysis, gap_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + SECOND_US, 10u));
    feed(&analysis, data_rec(GT_SENSOR_SOIL, HARNESS_T0_US + 20u * SECOND_US, SOIL_OK_RAW));
    const uint32_t offline[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1 };
    EXPECT_ALERTS(&rec, offline);

    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + 21u * SECOND_US, LIGHT_RAW));
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SENSOR_OFFLINE] = 1,
                                                     [GT_ALERT_SENSOR_ONLINE] = 1 };
    EXPECT_ALERTS(&rec, expected);
}

/* ---- AGP-07: a day mostly GAP is insufficient_data, not low_light ----
 * Hourly light (period 1 h; timeout 7 days so the GAP isn't also an
 * offline, which AGP-02 covers). 10 dim readings, then a light GAP of the
 * other 14 hours. Missing hours aren't counted as darkness: 10 of 24 is
 * 41% covered, so the day gives insufficient_data (value 41), never the
 * low_light the dim readings alone would suggest. */
static void test_agp07_gap_day_not_low_light(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    gt_analysis_cfg cfg;
    gt_analysis_cfg_default(&cfg);
    cfg.light_period_us = HOUR_US;
    cfg.light_timeout_us = 7u * DAY_US;
    CHECK_EQ(harness_start(&analysis, &rec, &cfg), GT_OK);

    uint64_t next_us = feed_light_run(&analysis, HARNESS_T0_US, 10u, DIM_RAW);
    feed(&analysis, gap_rec(GT_SENSOR_LIGHT, next_us, 14u));
    feed(&analysis, data_rec(GT_SENSOR_LIGHT, HARNESS_T0_US + DAY_US, DIM_RAW));

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + DAY_US);
    CHECK_EQ(rec.alerts[0].value, 41u);
}

static const test_case_t tests[] = {
    { "AGP-01", "soil GAP restarts the dry run",            test_agp01_soil_gap_restarts_dry_run },
    { "AGP-02", "light GAP > 3 s: offline, then online",    test_agp02_light_gap_offline_then_online },
    { "AGP-03", "soil GAP of 3 not offline; 4 is",          test_agp03_soil_gap_offline_boundary },
    { "AGP-04", "all-sensor GAP restarts run, no offline",  test_agp04_all_sensor_gap_restarts_run },
    { "AGP-05", "short soil GAP keeps the wet spell",       test_agp05_soil_gap_keeps_wet_spell },
    { "AGP-06", "GAP offline + timeout: one offline",       test_agp06_gap_and_timeout_no_double },
    { "AGP-07", "mostly-GAP day: insufficient, not low",    test_agp07_gap_day_not_low_light },
};

int main(void)
{
    return RUN_TESTS(tests);
}
