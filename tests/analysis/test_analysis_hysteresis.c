/* Unit tests for the analysis engine's hysteresis (src/analysis/analysis.c):
 * gt_analysis_feed with soil readings hovering around a threshold.
 *
 * Purpose: prove DESIGN.md's *Plant-care alert correctness* "No flapping"
 * row: a reading that hovers around a threshold for 1 h gives at most one
 * alert per crossing. With the defaults (hysteresis_raw = 40):
 *   dry side   below 400 counts toward soil_dry; above 440 counts toward
 *              soil_dry_cleared; 400..440 is the band, where both runs
 *              restart and nothing changes.
 *   wet side   above 1200 is wet; below 1160 clears soil_overwatered and
 *              ends the spell; 1160..1200 is the band, which neither clears
 *              the alert nor breaks the spell.
 * Every case checks every alert kind, so a duplicate or stray alert fails
 * it. Pure logic: scripted records, no log on disk. Run under make test /
 * asan / memcheck. Implements AHY-01 through AHY-06.
 *
 * Readings are 60 s apart (the soil period), so 1 h is 60 readings and the
 * soil timeout (180 s) never fires. Scripts that pass a UTC midnight get
 * one analysis_insufficient_data per midnight (no light readings); the
 * cases count those. Single crossings are ASD (dry) and AOW (wet). */
#include <stdint.h>

#include "analysis.h"
#include "analysis_harness.h"
#include "check.h"
#include "ipc.h"

#define DRY_RAW        380u
#define WET_ENOUGH_RAW 500u      /* above the 440 dry-clear line, below 1200 */
#define WET_RAW        1300u
#define SOIL_PERIOD_US GT_ANALYSIS_SOIL_PERIOD_US

#define READINGS_1H    ((uint32_t)(3600000000ull / SOIL_PERIOD_US))
#define READINGS_24H   ((uint32_t)(GT_ANALYSIS_DAY_US / SOIL_PERIOD_US))
#define READINGS_48H   ((uint32_t)(GT_ANALYSIS_OVERWATERED_US / SOIL_PERIOD_US))

/* Feed `count` soil readings 60 s apart from start_us, cycling through the
 * `pattern_len` values in `pattern` (a hover). `const uint32_t *pattern`
 * is a read-only pointer to the first value of an array. Returns the next
 * reading's time. */
static uint64_t feed_soil_pattern(gt_analysis *analysis, uint64_t start_us, uint32_t count,
                                  const uint32_t *pattern, uint32_t pattern_len)
{
    uint64_t reading_us = start_us;
    /* Invariant: reading_index readings fed; the next uses pattern[reading_index % len]. */
    for (uint32_t reading_index = 0; reading_index < count; reading_index++) {
        feed(analysis, data_rec(GT_SENSOR_SOIL, reading_us, pattern[reading_index % pattern_len]));
        reading_us += SOIL_PERIOD_US;
    }
    return reading_us;
}

/* ---- AHY-01: 1 h alternating 399 / 401, no dry yet: no alert ----
 * 401 is in the band, so the dry run restarts every other reading and
 * never reaches 3 in a row. */
static void test_ahy01_hover_dry_line_no_alert(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    const uint32_t hover[] = { 399u, 401u };
    feed_soil_pattern(&analysis, HARNESS_T0_US, READINGS_1H, hover, 2u);

    const uint32_t none[GT_ALERT_KIND_COUNT] = { 0 };
    EXPECT_ALERTS(&rec, none);
}

/* ---- AHY-02: dry, then 1 h inside the band 400..440: held ----
 * The band is "no evidence either way": no clear, and no second soil_dry. */
static void test_ahy02_dry_then_band_hover_held(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 3, DRY_RAW);
    const uint32_t band[] = { 400u, 420u, 440u };
    feed_soil_pattern(&analysis, next_us, READINGS_1H, band, 3u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
}

/* ---- AHY-03: dry, then 1 h alternating 441 / 399: held ----
 * 441 counts toward the clear and 399 toward dry, so each restarts the
 * other's run: never 3 above 440 in a row (no clear), and soil_dry is
 * already held (no duplicate). */
static void test_ahy03_dry_then_flap_across_band(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 3, DRY_RAW);
    const uint32_t flap[] = { 441u, 399u };
    feed_soil_pattern(&analysis, next_us, READINGS_1H, flap, 2u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 1 };
    EXPECT_ALERTS(&rec, expected);
}

/* ---- AHY-04: dry -> cleared -> dry: one alert per crossing ----
 * Each crossing is followed by 20 min hovering in the band, which adds
 * nothing. Totals: 2 soil_dry, 1 soil_dry_cleared; the 2nd soil_dry is
 * stamped on its own confirming reading. */
static void test_ahy04_full_cycle_one_per_crossing(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);
    const uint32_t band[] = { 400u, 420u, 440u };

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, 3, DRY_RAW);
    next_us = feed_soil_pattern(&analysis, next_us, 20u, band, 3u);
    next_us = feed_soil_run(&analysis, next_us, 3, WET_ENOUGH_RAW);
    next_us = feed_soil_pattern(&analysis, next_us, 20u, band, 3u);
    uint64_t second_dry_start_us = next_us;
    next_us = feed_soil_run(&analysis, next_us, 3, DRY_RAW);
    feed_soil_pattern(&analysis, next_us, 20u, band, 3u);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_SOIL_DRY] = 2,
                                                     [GT_ALERT_SOIL_DRY_CLEARED] = 1 };
    EXPECT_ALERTS(&rec, expected);
    CHECK_EQ(rec.alerts[0].kind, GT_ALERT_SOIL_DRY);
    CHECK_EQ(rec.alerts[1].kind, GT_ALERT_SOIL_DRY_CLEARED);
    CHECK_EQ(rec.alerts[2].kind, GT_ALERT_SOIL_DRY);
    CHECK_EQ(rec.alerts[2].timestamp_us, second_dry_start_us + 2u * SOIL_PERIOD_US);
}

/* ---- AHY-05: overwatered, 1 h in the wet band: held; 1159 clears ----
 * After the alert at 48 h, 1 h cycling 1160 / 1180 / 1200 (the band)
 * clears nothing. One reading of 1159 then clears it, once. The script
 * passes the 24 h and 48 h midnights. */
static void test_ahy05_wet_band_hover_then_clear(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, READINGS_48H + 1u, WET_RAW);
    const uint32_t wet_band[] = { 1160u, 1180u, 1200u };
    next_us = feed_soil_pattern(&analysis, next_us, READINGS_1H, wet_band, 3u);
    const uint32_t held[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                 [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, held);

    feed_soil_run(&analysis, next_us, 1, 1159u);
    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                     [GT_ALERT_OVERWATERED_CLEARED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *cleared = harness_find_alert(&rec, GT_ALERT_OVERWATERED_CLEARED, 0);
    CHECK(cleared != NULL);
    if (cleared != NULL) {
        CHECK_EQ(cleared->timestamp_us, next_us);
        CHECK_EQ(cleared->value, 1159u);
    }
}

/* ---- AHY-06: a dip into the wet band doesn't break the spell ----
 * Wet from T0, one reading of 1180 at 24 h, wet again after: the spell
 * still started at T0, so the alert comes at exactly T0 + 48 h. */
static void test_ahy06_wet_band_dip_keeps_spell(void)
{
    gt_analysis analysis;
    alert_recorder rec;
    CHECK_EQ(harness_start(&analysis, &rec, NULL), GT_OK);

    uint64_t next_us = feed_soil_run(&analysis, HARNESS_T0_US, READINGS_24H, WET_RAW);
    next_us = feed_soil_run(&analysis, next_us, 1, 1180u);
    /* 24 h 01 min .. 48 h inclusive. */
    feed_soil_run(&analysis, next_us, READINGS_48H - READINGS_24H, WET_RAW);

    const uint32_t expected[GT_ALERT_KIND_COUNT] = { [GT_ALERT_OVERWATERED] = 1,
                                                     [GT_ALERT_INSUFFICIENT_DATA] = 2 };
    EXPECT_ALERTS(&rec, expected);
    const gt_alert *overwatered = harness_find_alert(&rec, GT_ALERT_OVERWATERED, 0);
    CHECK(overwatered != NULL);
    if (overwatered != NULL) {
        CHECK_EQ(overwatered->timestamp_us, HARNESS_T0_US + GT_ANALYSIS_OVERWATERED_US);
    }
}

static const test_case_t tests[] = {
    { "AHY-01", "1 h of 399/401, no dry yet: no alert",     test_ahy01_hover_dry_line_no_alert },
    { "AHY-02", "dry, then 1 h in 400..440: held",          test_ahy02_dry_then_band_hover_held },
    { "AHY-03", "dry, then 1 h of 441/399: held",           test_ahy03_dry_then_flap_across_band },
    { "AHY-04", "dry, clear, dry: one per crossing",        test_ahy04_full_cycle_one_per_crossing },
    { "AHY-05", "1 h in wet band held; 1159 clears",        test_ahy05_wet_band_hover_then_clear },
    { "AHY-06", "wet band dip doesn't break the spell",     test_ahy06_wet_band_dip_keeps_spell },
};

int main(void)
{
    return RUN_TESTS(tests);
}
