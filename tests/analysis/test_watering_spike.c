/* Unit tests for spike rejection in the watering detector
 * (src/analysis/watering_detect.c): a high reading that doesn't stay up
 * is not a watering.
 *
 * Purpose: a loose connector or a bumped probe can give one or two wild
 * readings; texting "watering detected" for those would be a false alarm.
 * The rules (watering_detect.h), with dry 400 / wet 1200 (rise 240): a
 * candidate needs the next 3 readings all at or above its threshold; one
 * below drops it (spikes_rejected++), and candidate readings never join the
 * baseline, so a spike can't move it. Readings are 60 s apart. Run under
 * make test / asan / memcheck. Implements AWS-01 through AWS-05. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "watering_detect.h"
#include "watering_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- AWS-01: a one-reading spike is rejected ----
 * 5 x 450, 1100, then 450 x 3: no event, one spike rejected. */
static void test_aws01_single_spike_rejected(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_readings(&detector, next_us, 1u, 1100u);
    watering_feed_readings(&detector, next_us, 3u, 450u);

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.spikes_rejected, 1u);
    CHECK_EQ(detector.candidate, 0);
}

/* ---- AWS-02: a spike shorter than the confirm window is rejected ----
 * 5 x 450, 1100, 1100 (candidate + 1 confirm), then 450: no event. */
static void test_aws02_two_reading_spike_rejected(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    const uint32_t spike[] = { 1100u, 1100u, 450u };
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_values(&detector, next_us, spike, SOIL_COUNT_OF(spike));

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.spikes_rejected, 1u);
}

/* ---- AWS-03: a spike doesn't move the baseline ----
 * 5 x 450, a 1100 spike, 450, then a real watering of 4 x 900: one event
 * from a baseline of 450 (the 1100 never joined it). */
static void test_aws03_spike_keeps_baseline(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    const uint32_t spike[] = { 1100u, 450u };
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    next_us = watering_feed_values(&detector, next_us, spike, SOIL_COUNT_OF(spike));
    watering_feed_readings(&detector, next_us, 4u, 900u);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].before_raw, 450u);
    CHECK_EQ(detector.spikes_rejected, 1u);
}

/* ---- AWS-04: a watering right after a spike is still found ----
 * 5 x 450, 1100, 450, then 900 x 4 straight away: one event starting at
 * the first 900 (T0 + 7 periods), not at the spike. */
static void test_aws04_watering_after_spike(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);

    const uint32_t script[] = { 1100u, 450u, 900u, 900u, 900u, 900u };
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_values(&detector, next_us, script, SOIL_COUNT_OF(script));

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].start_us, T0_US + 7u * PERIOD_US);
}

/* ---- AWS-05: confirm readings are judged against the threshold ----
 * Over a 450 baseline the threshold is 690. A 900 candidate confirmed by
 * 690, 690, 690 is a watering (at the threshold counts); a 900 followed by
 * 689 is a spike. */
static void test_aws05_confirm_threshold_boundary(void)
{
    gt_watering_detector detector;
    watering_recorder rec;
    CHECK_EQ(watering_start(&detector, &rec), GT_OK);
    const uint32_t holds[] = { 900u, 690u, 690u, 690u };
    uint64_t next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_values(&detector, next_us, holds, SOIL_COUNT_OF(holds));
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(detector.spikes_rejected, 0u);

    CHECK_EQ(watering_start(&detector, &rec), GT_OK);
    const uint32_t drops[] = { 900u, 689u };
    next_us = watering_feed_readings(&detector, T0_US, 5u, 450u);
    watering_feed_values(&detector, next_us, drops, SOIL_COUNT_OF(drops));
    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(detector.spikes_rejected, 1u);
}

static const test_case_t tests[] = {
    { "AWS-01", "one-reading spike rejected",                test_aws01_single_spike_rejected },
    { "AWS-02", "spike shorter than confirm window rejected", test_aws02_two_reading_spike_rejected },
    { "AWS-03", "spike doesn't move the baseline",           test_aws03_spike_keeps_baseline },
    { "AWS-04", "watering right after a spike still found",  test_aws04_watering_after_spike },
    { "AWS-05", "confirm judged at threshold: 690 ok, 689 no", test_aws05_confirm_threshold_boundary },
};

int main(void)
{
    return RUN_TESTS(tests);
}
