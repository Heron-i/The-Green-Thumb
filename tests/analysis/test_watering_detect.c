/* Unit tests for watering detection (src/analysis/watering_detect.c):
 * a large rise above the baseline that stays up is one watering event.
 *
 * Purpose: prove the "watering detected" notification fires on a real
 * watering, with the right before / after readings and time, and never on
 * ordinary drying or a slow drift. The rules (watering_detect.h), with
 * the synthetic calibration dry 400 / wet 1200 (span 800, rise 240):
 *   - the baseline is the median of the last 5 soil readings;
 *   - a reading at least baseline + 240 is a candidate (only once the
 *     baseline holds 5 readings) and doesn't join the baseline;
 *   - the next 3 readings at or above that threshold confirm it: the event
 *     is raised on the 3rd, with start_us the candidate's time, before_raw
 *     the baseline and after_raw the median of the 3 confirm readings.
 * Readings are 60 s apart. Run under make test / asan / memcheck.
 * Implements AWD-01 through AWD-07. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "watering_detect.h"
#include "watering_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- AWD-01: a clean watering: one event, raised on confirmation ----
 * 5 x 450, then 900, 950, 950: no event yet (only 2 of 3 confirm
 * readings). 940 confirms: start at the 900 (T0 + 5 periods), confirmed at
 * T0 + 8, before 450, after median(950, 950, 940) = 950, threshold 690. */
static void test_awd01_clean_watering(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    const uint32_t pour[] = { 900u, 950u, 950u };
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_values(&detector, next_us, pour, SOIL_COUNT_OF(pour));
    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.candidate, 1);

    watering_feed_readings(&detector, next_us, 1u, 940u);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].start_us, T0_US + 5u * PERIOD_US);
    CHECK_EQ(rec.events[0].confirmed_us, T0_US + 8u * PERIOD_US);
    CHECK_EQ(rec.events[0].before_raw, 450u);
    CHECK_EQ(rec.events[0].after_raw, 950u);
    CHECK_EQ(rec.events[0].threshold_raw, 450u + WATERING_HARNESS_RISE_RAW);
    CHECK_EQ(detector.events, 1u);
    CHECK_EQ(detector.candidate, 0);
}

/* ---- AWD-02: threshold boundary: +239 no, +240 yes ----
 * Over a 450 baseline, four readings of 689 (+239) are no watering; on a
 * fresh detector, four of 690 (+240, the threshold itself) are one. */
static void test_awd02_threshold_boundary(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_readings(&detector, next_us, 4u, 689u);
    CHECK_EQ(rec.event_total, 0u);

    CHECK_EQ(watering_start(&detector, &rec), GT_OK);
    next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_readings(&detector, next_us, 4u, 690u);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].after_raw, 690u);
}

/* ---- AWD-03: no candidate until the baseline holds 5 readings ----
 * 4 x 450, then 900: the 900 is only the 5th baseline reading (median
 * 450), not a candidate. The next 900 is the candidate, and three more
 * confirm it: one event, starting one reading late at T0 + 5 periods. */
static void test_awd03_baseline_must_fill(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 4u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 1u, 900u);
    CHECK_EQ(detector.baseline_count, 5u);
    CHECK_EQ(detector.candidate, 0);

    watering_feed_readings(&detector, next_us, 4u, 900u);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].start_us, T0_US + 5u * PERIOD_US);
    CHECK_EQ(rec.events[0].before_raw, 450u);
}

/* ---- AWD-04: the baseline median ignores one odd reading ----
 * Baseline 450, 450, 1100, 450, 450 (one wild reading while it filled):
 * the median is still 450, so 4 x 900 is a watering from 450. */
static void test_awd04_median_ignores_outlier(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    const uint32_t baseline[] = { 450u, 450u, 1100u, 450u, 450u };
    uint64_t next_us = watering_feed_values(&detector, T0_US, baseline, SOIL_COUNT_OF(baseline));
    watering_feed_readings(&detector, next_us, 4u, 900u);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].before_raw, 450u);
    CHECK_EQ(rec.events[0].threshold_raw, 690u);
}

/* ---- AWD-05: noisy slow drying: no watering ----
 * 120 readings drifting down 1 count each with +-20 noise (900 - n + 20
 * on odd n, - 20 on even n). No reading gets near 240 above the median. */
static void test_awd05_noisy_drying_no_event(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t reading_us = T0_US;
    /* Invariant: readings 0..reading_index-1 have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < 120u; reading_index++) {
        uint32_t raw = 900u - reading_index;
        raw = (reading_index % 2u == 1u) ? raw + 20u : raw - 20u;
        reading_us = watering_feed_readings(&detector, reading_us, 1u, raw);
    }

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.spikes_rejected, 0u);
}

/* ---- AWD-06: a slow climb is not a watering ----
 * From 450, +20 per reading for 40 readings (to 1230). The 5-reading
 * median trails the newest reading by only 2 steps (40), never 240. */
static void test_awd06_slow_climb_no_event(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t reading_us = T0_US;
    /* Invariant: readings 0..reading_index-1 have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < 40u; reading_index++) {
        reading_us = watering_feed_readings(&detector, reading_us, 1u, 450u + 20u * reading_index);
    }

    CHECK_EQ(rec.event_total, 0u);
}

/* ---- AWD-07: after_raw is the median of the confirm readings ----
 * 5 x 450, candidate 800, confirm 1000, 900, 950: after = 950 (the middle
 * once sorted), not the last (950 here too) or the peak (1000). A second
 * script, confirm 1000, 950, 900, also gives 950 while its last is 900. */
static void test_awd07_after_is_confirm_median(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);
    const uint32_t first[] = { 800u, 1000u, 900u, 950u };
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_values(&detector, next_us, first, SOIL_COUNT_OF(first));
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].after_raw, 950u);

    CHECK_EQ(watering_start(&detector, &rec), GT_OK);
    const uint32_t second[] = { 800u, 1000u, 950u, 900u };
    next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_values(&detector, next_us, second, SOIL_COUNT_OF(second));
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].after_raw, 950u);
}

static const test_case_t tests[] = {
    { "AWD-01", "clean watering: one event on confirmation", test_awd01_clean_watering },
    { "AWD-02", "threshold: +239 no, +240 yes",              test_awd02_threshold_boundary },
    { "AWD-03", "no candidate until baseline holds 5",       test_awd03_baseline_must_fill },
    { "AWD-04", "baseline median ignores one odd reading",   test_awd04_median_ignores_outlier },
    { "AWD-05", "noisy slow drying: no watering",            test_awd05_noisy_drying_no_event },
    { "AWD-06", "slow climb is not a watering",              test_awd06_slow_climb_no_event },
    { "AWD-07", "after_raw is the confirm readings' median", test_awd07_after_is_confirm_median },
};

int main(void)
{
    return RUN_TESTS(tests);
}
