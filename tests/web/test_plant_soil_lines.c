/* Unit tests for the plant's soil alert lines (src/web/plant_profile.c):
 * gt_plant_soil_lines, which turns the profile's "water every N days" into
 * the dry and wet raw counts the analysis engine alerts on.
 *
 * Purpose: prove the rule notes/Calibration.md documents. The dry line is
 * where the calibrated wet pot (1002) has dried to after N days at the
 * soak's rate (38 counts a day), kept between 520 (calibrated dry 450 +
 * hysteresis 70) and 932 (wet 1002 - hysteresis 70). The wet line is 966
 * (the bottom of the calibrated wet range), or 1086 (the top, 1016, +
 * hysteresis) for a plant watered every 1-3 days, which is meant to stay
 * that wet. Implements PSL-01 through PSL-06.
 *
 * What these tests cannot prove: that the calibration itself is right for
 * another pot or potting mix (see notes/Calibration.md). */
#include "analysis.h"
#include "check.h"
#include "plant_profile.h"

/* An alert callback that ignores alerts (PSL-05 only starts engines). */
static void ignore_alert(void *alert_ctx, const gt_alert *alert)
{
    (void)alert_ctx;
    (void)alert;
}

/* ---- PSL-01: a 7-day plant gets the analysis defaults ---- */
static void test_psl01_seven_days_is_default(void)
{
    uint32_t dry = 0, wet = 0;
    CHECK_EQ(gt_plant_soil_lines(7u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 736u);                         /* 1002 - 38 x 7 */
    CHECK_EQ(wet, 966u);
    CHECK_EQ(dry, GT_ANALYSIS_SOIL_DRY_RAW);
    CHECK_EQ(wet, GT_ANALYSIS_SOIL_WET_RAW);
}

/* ---- PSL-02: the dry line drops 38 counts per day of interval ---- */
static void test_psl02_dry_line_follows_interval(void)
{
    uint32_t dry = 0, wet = 0;
    CHECK_EQ(gt_plant_soil_lines(2u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 926u);
    CHECK_EQ(gt_plant_soil_lines(3u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 888u);
    CHECK_EQ(gt_plant_soil_lines(10u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 622u);
    CHECK_EQ(gt_plant_soil_lines(12u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 546u);
}

/* ---- PSL-03: the dry line is held between 520 and 932 ----
 * 1 day would be 964, inside the wet pot's noise: held at 932. From 13
 * days on it would fall under calibrated dry + hysteresis: held at 520. */
static void test_psl03_dry_line_clamped(void)
{
    uint32_t dry = 0, wet = 0;
    CHECK_EQ(gt_plant_soil_lines(1u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 932u);
    CHECK_EQ(gt_plant_soil_lines(13u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 520u);
    CHECK_EQ(gt_plant_soil_lines(60u, &dry, &wet), GT_OK);
    CHECK_EQ(dry, 520u);
}

/* ---- PSL-04: wet line 1086 up to 3 days, 966 from 4 days ---- */
static void test_psl04_wet_line_by_interval(void)
{
    uint32_t dry = 0, wet = 0;
    CHECK_EQ(gt_plant_soil_lines(1u, &dry, &wet), GT_OK);
    CHECK_EQ(wet, 1086u);
    CHECK_EQ(gt_plant_soil_lines(3u, &dry, &wet), GT_OK);
    CHECK_EQ(wet, 1086u);
    CHECK_EQ(gt_plant_soil_lines(4u, &dry, &wet), GT_OK);
    CHECK_EQ(wet, 966u);
    CHECK_EQ(gt_plant_soil_lines(60u, &dry, &wet), GT_OK);
    CHECK_EQ(wet, 966u);
}

/* ---- PSL-05: every interval gives lines the engine accepts ----
 * For 1..60 days: dry above open air, dry + hysteresis below wet (the
 * dry alert can clear before the wet one starts), and gt_analysis_init
 * takes them. */
static void test_psl05_every_interval_valid(void)
{
    /* Invariant: every interval below `days` passed. */
    for (uint32_t days = GT_PLANT_WATER_DAYS_MIN; days <= GT_PLANT_WATER_DAYS_MAX; days++) {
        uint32_t dry = 0, wet = 0;
        CHECK_EQ(gt_plant_soil_lines(days, &dry, &wet), GT_OK);
        CHECK(dry > GT_SOIL_CAL_AIR_MAX_RAW);
        CHECK(dry + GT_ANALYSIS_HYSTERESIS_RAW < wet);
        gt_analysis_cfg cfg;
        gt_analysis_cfg_default(&cfg);
        cfg.soil_dry_raw = dry;
        cfg.soil_wet_raw = wet;
        static gt_analysis analysis;
        CHECK_EQ(gt_analysis_init(&analysis, &cfg, ignore_alert, NULL), GT_OK);
    }
}

/* ---- PSL-06: bad intervals and NULLs are refused, outputs untouched ---- */
static void test_psl06_bad_arguments(void)
{
    uint32_t dry = 5u, wet = 6u;
    CHECK_EQ(gt_plant_soil_lines(0u, &dry, &wet), GT_ERR_INVAL);
    CHECK_EQ(gt_plant_soil_lines(61u, &dry, &wet), GT_ERR_INVAL);
    CHECK_EQ(gt_plant_soil_lines(7u, NULL, &wet), GT_ERR_INVAL);
    CHECK_EQ(gt_plant_soil_lines(7u, &dry, NULL), GT_ERR_INVAL);
    CHECK_EQ(dry, 5u);
    CHECK_EQ(wet, 6u);
}

static const test_case_t tests[] = {
    {"PSL-01", "7-day plant gets the defaults",      test_psl01_seven_days_is_default},
    {"PSL-02", "dry line drops 38 per day",          test_psl02_dry_line_follows_interval},
    {"PSL-03", "dry line held in 520..932",          test_psl03_dry_line_clamped},
    {"PSL-04", "wet line 1086 to 3 days, then 966",  test_psl04_wet_line_by_interval},
    {"PSL-05", "every interval valid for engine",    test_psl05_every_interval_valid},
    {"PSL-06", "bad interval or NULL refused",       test_psl06_bad_arguments},
};

int main(void)
{
    return RUN_TESTS(tests);
}
