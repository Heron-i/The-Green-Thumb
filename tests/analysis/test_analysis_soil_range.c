/* Unit tests for the analysis engine's soil range check
 * (src/analysis/analysis.c): soil DATA above GT_SOIL_RAW_VALID_MAX (2000,
 * the top of the Adafruit sensor's range) is not a moisture reading.
 *
 * Purpose: the 48 h soak stored 3 soil readings near 33 700 (notes/
 * Calibration.md). Prove such a reading is skipped by the soil rules and
 * counted in soil_out_of_range: it neither counts toward nor breaks a
 * soil_dry run, and it never starts or keeps a wet spell. The sensor
 * still counts as online (it answered). Uses the harness's fixed test
 * thresholds (dry 400, wet 1200). Implements ASR-01 through ASR-04.
 *
 * What these tests cannot prove: why the sensor sent the bad value. */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

#define DRY_RAW   380u
#define SPIKE_RAW 33751u      /* the soak's largest stored value */
#define WET_RAW   1500u

/* ---- ASR-01: a spike inside a dry run neither counts nor breaks it ----
 * dry, dry, spike, dry: soil_dry on the 3rd dry reading. */
static void test_asr01_spike_skipped_in_dry_run(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 2, DRY_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, SPIKE_RAW);
    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
    feed_soil_run(&analysis, next_us, 1, DRY_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].value, DRY_RAW);
    CHECK_EQ(analysis.soil_out_of_range, 1u);
}

/* ---- ASR-02: spikes alone for 49 h never raise soil_overwatered ---- */
static void test_asr02_spikes_never_wet(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_soil_run(&analysis, HARNESS_T0_US, 49u * 60u, SPIKE_RAW);
    CHECK_EQ(analysis.wet_spell, 0);
    CHECK_EQ(analysis.soil_out_of_range, 49u * 60u);
    /* Light never reported, soil kept reporting: only the day ends judge
     * anything, and with no light at all they are insufficient data. */
    CHECK_EQ(rec.by_kind[GT_ALERT_OVERWATERED], 0u);
    CHECK_EQ(rec.by_kind[GT_ALERT_SOIL_DRY], 0u);
    CHECK_EQ(rec.by_kind[GT_ALERT_SENSOR_OFFLINE], 0u);
}

/* ---- ASR-03: a spike inside a wet spell doesn't end it ----
 * overwatered_us shortened to 10 soil periods. Wet readings with one
 * spike in the middle: soil_overwatered is still raised 10 periods after
 * the first wet reading. */
static void test_asr03_spike_keeps_wet_spell(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    gt_analysis_cfg cfg;
    harness_test_cfg(&cfg);
    cfg.overwatered_us = 10u * cfg.soil_period_us;
    CHECK_EQ(harness_start(&analysis, &rec, &cfg), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 5, WET_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, SPIKE_RAW);
    feed_soil_run(&analysis, next_us, 5, WET_RAW);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].timestamp_us, HARNESS_T0_US + 10u * cfg.soil_period_us);
}

/* ---- ASR-04: exactly 2000 is a real reading; 2001 is not ---- */
static void test_asr04_valid_max_is_inclusive(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    feed_soil_run(&analysis, HARNESS_T0_US, 1, GT_SOIL_RAW_VALID_MAX);
    CHECK_EQ(analysis.wet_spell, 1);
    CHECK_EQ(analysis.soil_out_of_range, 0u);
    feed_soil_run(&analysis, HARNESS_T0_US + 60000000ull, 1, GT_SOIL_RAW_VALID_MAX + 1u);
    CHECK_EQ(analysis.soil_out_of_range, 1u);
}

static const test_case_t tests[] = {
    { "ASR-01", "spike in a dry run: skipped",           test_asr01_spike_skipped_in_dry_run },
    { "ASR-02", "spikes alone for 49 h: never wet",      test_asr02_spikes_never_wet },
    { "ASR-03", "spike in a wet spell: spell kept",      test_asr03_spike_keeps_wet_spell },
    { "ASR-04", "2000 counts, 2001 does not",            test_asr04_valid_max_is_inclusive },
};

int main(void)
{
    return RUN_TESTS(tests);
}
