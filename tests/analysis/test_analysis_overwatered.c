/* Unit tests for the analysis engine's soil_overwatered rule
 * (src/analysis/analysis.c): gt_analysis_feed with soil DATA records.
 *
 * Purpose: prove DESIGN.md's *Plant-care alert correctness* rows for
 * overwatering: soil_overwatered is raised once, on the first reading at
 * least overwatered_us (48 h) after the wet spell began (readings above
 * soil_wet_raw = 1200 without a break), and soil_overwatered_cleared once,
 * on the first reading below soil_wet_raw - hysteresis_raw (1160). A
 * cleared spell starts a fresh 48 h clock. Every case checks every alert
 * kind, so a duplicate or stray alert fails it. Pure logic: scripted
 * records, no log on disk. Run under make test / asan / memcheck.
 * Implements AOW-01 through AOW-05.
 *
 * Readings are 60 s apart (the soil period), so the soil timeout (180 s)
 * never fires. Scripts start at a UTC midnight and run past others; each
 * midnight judges the day just ended, and with no light readings that is
 * one analysis_insufficient_data (value 0). The cases count those
 * explicitly. The wet hysteresis band over a long hover is AHY; a GAP
 * inside a wet spell is AGP. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

/* Readings clear of the thresholds: WET_RAW is above 1200, DRIED_RAW is
 * below the 1160 clear line but above the 440 dry-clear line, so it never
 * touches the soil_dry rule. */
#define WET_RAW        1300u
#define DRIED_RAW      1150u
#define SOIL_PERIOD_US GT_ANALYSIS_SOIL_PERIOD_US

/* 2880 readings span 48 h: from the 1st reading to the 2881st is exactly
 * overwatered_us, so the 2881st is the one that raises the alert. */
#define READINGS_48H   ((uint32_t)(GT_ANALYSIS_OVERWATERED_US / SOIL_PERIOD_US))
#define READINGS_24H   ((uint32_t)(GT_ANALYSIS_DAY_US / SOIL_PERIOD_US))

/* ---- AOW-01: wet for exactly 48 h raises one soil_overwatered ----
 * The 2880 readings up to 47 h 59 min raise nothing (only day 0's
 * insufficient_data); the reading at T0 + 48 h raises it, with its time
 * and raw value. That reading also crosses midnight, judging day 1. */
static void test_aow01_wet_48h_raises_overwatered(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, READINGS_48H, WET_RAW);
    const uint32_t before[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 1 };
    EXPECT_ALERTS(&rec, before);

    feed_soil_run(&analysis, next_us, 1, WET_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *overwatered = harness_find_alert(&rec, GT_ALERT_OVERWATERED, 0);
    CHECK(overwatered != NULL);
    if (overwatered != NULL) {
        CHECK_EQ(overwatered->sensor_id, GT_SENSOR_SOIL);
        CHECK_EQ(overwatered->timestamp_us, HARNESS_T0_US + GT_ANALYSIS_OVERWATERED_US);
        CHECK_EQ(overwatered->value, WET_RAW);
    }
}

/* ---- AOW-02: dried 1 min short of 48 h: no alert, spell broken ----
 * Wet up to 47 h 59 min, then one reading of 1150 at 48 h. No alert. The
 * spell is over: 10 more wet readings start a new one, so they raise
 * nothing either (if the old spell had survived, the 1st would alert). */
static void test_aow02_dried_before_48h_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, READINGS_48H, WET_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, DRIED_RAW);
    feed_soil_run(&analysis, next_us, 10, WET_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
}

/* ---- AOW-03: wet on to 60 h: still one soil_overwatered ----
 * The alert is held while the soil stays wet, not raised again on every
 * reading after 48 h. */
static void test_aow03_wet_held_no_duplicate(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    /* 60 h of readings plus the one at 60 h itself. */
    feed_soil_run(&analysis, HARNESS_T0_US, READINGS_48H + READINGS_24H / 2u + 1u, WET_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *overwatered = harness_find_alert(&rec, GT_ALERT_OVERWATERED, 0);
    CHECK(overwatered != NULL);
    if (overwatered != NULL) {
        CHECK_EQ(overwatered->timestamp_us, HARNESS_T0_US + GT_ANALYSIS_OVERWATERED_US);
    }
}

/* ---- AOW-04: a reading below 1160 clears it once ----
 * After the alert at 48 h, one reading of 1150 raises one
 * soil_overwatered_cleared with its time and raw value. A 2nd dry-ish
 * reading raises nothing more. */
static void test_aow04_recovery_clears_once(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, READINGS_48H + 1u, WET_RAW);
    uint64_t dried_us = next_us;
    feed_soil_run(&analysis, next_us, 2, DRIED_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                     [GT_ALERT_OVERWATERED_CLEARED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *cleared = harness_find_alert(&rec, GT_ALERT_OVERWATERED_CLEARED, 0);
    CHECK(cleared != NULL);
    if (cleared != NULL) {
        CHECK_EQ(cleared->sensor_id, GT_SENSOR_SOIL);
        CHECK_EQ(cleared->timestamp_us, dried_us);
        CHECK_EQ(cleared->value, DRIED_RAW);
    }
}

/* ---- AOW-05: re-wet after recovery starts a fresh 48 h clock ----
 * Overwatered at 48 h, cleared at 48 h 01 min, wet again from 48 h 02 min
 * (call it S). At S + 24 h there is still only the first alert; the 2nd
 * comes at exactly S + 48 h. Midnights passed: 24, 48, 72, 96 h. */
static void test_aow05_rewet_restarts_48h_clock(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, READINGS_48H + 1u, WET_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, DRIED_RAW);
    uint64_t rewet_us = next_us;

    /* S .. S + 24 h inclusive. */
    next_us = feed_soil_run(&analysis, rewet_us, READINGS_24H + 1u, WET_RAW);
    const uint32_t halfway[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                    [GT_ALERT_OVERWATERED_CLEARED] = 1,
                                                    [GT_ALERT_INSUFFICIENT_DATA] = 3 };
    EXPECT_ALERTS(&rec, halfway);

    /* S + 24 h + 1 min .. S + 48 h inclusive. */
    feed_soil_run(&analysis, next_us, READINGS_48H - READINGS_24H, WET_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 2,
                                                     [GT_ALERT_OVERWATERED_CLEARED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 4 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *second = harness_find_alert(&rec, GT_ALERT_OVERWATERED, 1);
    CHECK(second != NULL);
    if (second != NULL) {
        CHECK_EQ(second->timestamp_us, rewet_us + GT_ANALYSIS_OVERWATERED_US);
    }
}

static const test_case_t tests[] = {
    { "AOW-01", "wet 48 h: one soil_overwatered",           test_aow01_wet_48h_raises_overwatered },
    { "AOW-02", "dried 1 min short of 48 h: no alert",      test_aow02_dried_before_48h_no_alert },
    { "AOW-03", "wet to 60 h: still one alert",             test_aow03_wet_held_no_duplicate },
    { "AOW-04", "reading below 1160 clears it once",        test_aow04_recovery_clears_once },
    { "AOW-05", "re-wet restarts the 48 h clock",           test_aow05_rewet_restarts_48h_clock },
};

int main(void)
{
    return RUN_TESTS(tests);
}
