/* Unit tests for GAP handling in the watering detector
 * (src/analysis/watering_detect.c): missing readings are never part of a
 * watering.
 *
 * Purpose: the "missing sensor data does not generate false watering"
 * acceptance criterion. The rules (watering_detect.h), with dry 400 / wet
 * 1200 (rise 240): a soil GAP or a GAP for all sensors empties the
 * baseline and drops any candidate (gap_resets++); a light GAP changes
 * nothing; a GAP doesn't end a session lockout. Readings are 60 s apart.
 * Run under make test / asan / memcheck. Implements AWG-01 through AWG-05. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "watering_detect.h"
#include "watering_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- AWG-01: a rise across a soil GAP is not a watering ----
 * 5 x 450, a soil GAP of 10 readings, then 30 x 900: the 900s rebuild
 * the baseline after the GAP, so nothing is ever 240 above it. */
static void test_awg01_soil_gap_no_rise_across(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_record(&detector, soil_gap_rec(GT_SENSOR_SOIL, next_us, 10u));
    CHECK_EQ(detector.baseline_count, 0u);
    watering_feed_readings(&detector, next_us + 10u * PERIOD_US, 30u, 900u);

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.gap_resets, 1u);
}

/* ---- AWG-02: a GAP for all sensors does the same ----
 * As AWG-01 with a GT_SENSOR_ALL GAP (storage or hub lost readings). */
static void test_awg02_all_gap_no_rise_across(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_record(&detector, soil_gap_rec(GT_SENSOR_ALL, next_us, 10u));
    watering_feed_readings(&detector, next_us + 10u * PERIOD_US, 30u, 900u);

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.gap_resets, 1u);
}

/* ---- AWG-03: a light GAP changes nothing ----
 * 5 x 450, a light GAP, 4 x 900: still one watering from 450. */
static void test_awg03_light_gap_ignored(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_record(&detector, soil_gap_rec(GT_SENSOR_LIGHT, next_us, 30u));
    watering_feed_readings(&detector, next_us, 4u, 900u);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].before_raw, 450u);
    CHECK_EQ(detector.gap_resets, 0u);
}

/* ---- AWG-04: a GAP during confirmation drops the candidate ----
 * 5 x 450, 900, 900 (candidate + 1 confirm), a soil GAP, then 900, 900:
 * no event. The GAP is not counted as a spike. */
static void test_awg04_gap_mid_confirm_drops(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 2u, 900u);
    CHECK_EQ(detector.candidate, 1);
    watering_feed_record(&detector, soil_gap_rec(GT_SENSOR_SOIL, next_us, 1u));
    CHECK_EQ(detector.candidate, 0);
    watering_feed_readings(&detector, next_us + PERIOD_US, 2u, 900u);

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.gap_resets, 1u);
    CHECK_EQ(detector.spikes_rejected, 0u);
}

/* ---- AWG-05: a GAP doesn't end the session lockout ----
 * A watering (5 x 450, 4 x 900), a soil GAP, then 5 x 450 and 4 x 900
 * again, all well inside the 2 h lockout: still one event. */
static void test_awg05_gap_keeps_lockout(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 4u, 900u);
    CHECK_EQ(rec.event_total, 1u);

    watering_feed_record(&detector, soil_gap_rec(GT_SENSOR_SOIL, next_us, 1u));
    next_us = watering_feed_readings(&detector, next_us + PERIOD_US, 5u, 450u);
    watering_feed_readings(&detector, next_us, 4u, 900u);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(detector.locked, 1);
}

static const test_case_t tests[] = {
    { "AWG-01", "rise across a soil GAP is not a watering", test_awg01_soil_gap_no_rise_across },
    { "AWG-02", "rise across an ALL GAP is not a watering", test_awg02_all_gap_no_rise_across },
    { "AWG-03", "light GAP changes nothing",               test_awg03_light_gap_ignored },
    { "AWG-04", "GAP during confirmation drops candidate", test_awg04_gap_mid_confirm_drops },
    { "AWG-05", "GAP doesn't end the session lockout",     test_awg05_gap_keeps_lockout },
};

int main(void)
{
    return RUN_TESTS(tests);
}
