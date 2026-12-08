/* Unit tests for the watering detector's setup
 * (src/analysis/watering_detect.c): gt_watering_cfg_default,
 * gt_watering_init's argument checks, and the inputs it must ignore.
 *
 * Purpose: prove a detector can't start with settings that make no sense
 * (wet not above dry, an empty window, a 0% rise), that a refused init
 * leaves the detector untouched, and that NULL inputs and light records
 * never raise anything. Synthetic calibration dry 400 / wet 1200
 * (span 800, so the default 30% rise is 240). Run under make test / asan
 * / memcheck. Implements AWI-01 through AWI-04. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "watering_detect.h"
#include "watering_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- AWI-01: defaults follow the header and the calibration ----
 * cfg_default copies dry / wet in and sets 30%, 5 baseline readings, 3
 * confirm readings and a 2 h lockout. A NULL cfg is a no-op (no crash). */
static void test_awi01_defaults(void)
{
    gt_watering_cfg cfg;
    gt_watering_cfg_default(&cfg, 400u, 1200u);

    CHECK_EQ(cfg.dry_raw, 400u);
    CHECK_EQ(cfg.wet_raw, 1200u);
    CHECK_EQ(cfg.rise_pct, GT_WATERING_RISE_PCT);
    CHECK_EQ(cfg.baseline_readings, GT_WATERING_BASELINE_READINGS);
    CHECK_EQ(cfg.confirm_readings, GT_WATERING_CONFIRM_READINGS);
    CHECK_EQ(cfg.lockout_us, GT_WATERING_LOCKOUT_US);
    CHECK_EQ(GT_WATERING_RISE_PCT, 30u);
    CHECK_EQ(GT_WATERING_LOCKOUT_US, 2ull * 3600u * 1000000u);

    gt_watering_cfg_default(NULL, 400u, 1200u);
}

/* ---- AWI-02: init refuses bad arguments, detector untouched ----
 * Each bad setting gives GT_ERR_INVAL. The detector is pre-filled with
 * the byte 0xAB, so a refused init that wrote to it anyway would show up
 * in its events count. */
static void test_awi02_init_rejects_bad_args(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    memset(&detector, 0xAB, sizeof detector);
    memset(&rec, 0, sizeof rec);

    gt_watering_cfg good;
    gt_watering_cfg_default(&good, 400u, 1200u);
    gt_watering_cfg bad;

    CHECK_EQ(gt_watering_init(NULL, &good, record_watered, &rec), GT_ERR_INVAL);
    CHECK_EQ(gt_watering_init(&detector, NULL, record_watered, &rec), GT_ERR_INVAL);
    CHECK_EQ(gt_watering_init(&detector, &good, NULL, &rec), GT_ERR_INVAL);

    bad = good; bad.wet_raw = 400u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.wet_raw = 300u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.rise_pct = 0u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.rise_pct = 101u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.baseline_readings = 0u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.baseline_readings = GT_WATERING_WINDOW_MAX + 1u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.confirm_readings = 0u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);
    bad = good; bad.confirm_readings = GT_WATERING_WINDOW_MAX + 1u;
    CHECK_EQ(gt_watering_init(&detector, &bad, record_watered, &rec), GT_ERR_INVAL);

    CHECK_EQ(detector.events, 0xABABABABu);
}

/* ---- AWI-03: a good init starts empty ----
 * rise_raw is 30% of the 800 span (240); every total and window is 0. The
 * largest windows (GT_WATERING_WINDOW_MAX) are accepted. */
static void test_awi03_init_starts_empty(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    CHECK_EQ(detector.rise_raw, WATERING_HARNESS_RISE_RAW);
    CHECK_EQ(detector.baseline_count, 0u);
    CHECK_EQ(detector.candidate, 0);
    CHECK_EQ(detector.locked, 0);
    CHECK_EQ(detector.events, 0u);
    CHECK_EQ(detector.spikes_rejected, 0u);
    CHECK_EQ(detector.gap_resets, 0u);

    gt_watering_cfg widest;
    gt_watering_cfg_default(&widest, 400u, 1200u);
    widest.baseline_readings = GT_WATERING_WINDOW_MAX;
    widest.confirm_readings = GT_WATERING_WINDOW_MAX;
    widest.rise_pct = 100u;
    CHECK_EQ(gt_watering_init(&detector, &widest, record_watered, &rec), GT_OK);
}

/* ---- AWI-04: NULL inputs and light records raise nothing ----
 * Feeding a NULL record or a NULL detector is a no-op. Light DATA with
 * readings that would be a huge "rise" for soil (100, then 60000s) and a
 * light GAP never touch the soil baseline. */
static void test_awi04_null_and_light_ignored(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    gt_watering_feed(&detector, NULL);
    gt_record soil = soil_reading_rec(T0_US, 450u);
    gt_watering_feed(NULL, &soil);

    uint64_t reading_us = T0_US;
    /* Invariant: light_index light readings have been fed; reading_us is the next one's time. */
    for (uint32_t light_index = 0; light_index < 12u; light_index++) {
        uint32_t raw = light_index < 5u ? 100u : 60000u;
        gt_record light = { .type = GT_REC_DATA, .sensor_id = GT_SENSOR_LIGHT,
                            .timestamp_us = reading_us, .value = raw };
        gt_watering_feed(&detector, &light);
        reading_us += PERIOD_US;
    }
    watering_feed_record(&detector, soil_gap_rec(GT_SENSOR_LIGHT, reading_us, 5u));

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.baseline_count, 0u);
    CHECK_EQ(detector.gap_resets, 0u);
}

static const test_case_t tests[] = {
    { "AWI-01", "defaults follow header and calibration",  test_awi01_defaults },
    { "AWI-02", "init refuses bad args, detector untouched", test_awi02_init_rejects_bad_args },
    { "AWI-03", "good init starts empty",                  test_awi03_init_starts_empty },
    { "AWI-04", "NULL inputs and light records ignored",   test_awi04_null_and_light_ignored },
};

int main(void)
{
    return RUN_TESTS(tests);
}
