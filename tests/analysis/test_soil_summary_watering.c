/* Unit tests for the soil summary's watering response
 * (src/analysis/soil_summary.c): rise detection between consecutive soil
 * readings, and the "halfway within 2 samples" check.
 *
 * Purpose: prove the WATERING lines plant_analyze prints for DESIGN.md's
 * *Sensor accuracy* Watering response row (the reading moves at least
 * halfway within 2 soil samples, <= 2 min). soil_summary.h's rules, with
 * the synthetic calibration dry 400 / wet 1200 (span 800):
 *   - a rise starts on a reading at least 80 (10% of the span) above the
 *     reading before it; start_us and from_raw are that earlier reading;
 *   - it runs while readings don't go down, at most 10 samples, and ends
 *     at the first lower reading, a soil GAP or a GAP for all sensors, or
 *     the cap; it is reported when it ends;
 *   - halfway_samples is the first sample at least 400 (half the span)
 *     above from_raw, 0 if none; halfway_ok is 1 for 1 or 2.
 * The summary also counts watering_events and watering_ok. Readings are
 * 60 s apart. Run under make test / asan / memcheck. Implements SMW-01
 * through SMW-10. */
#include <stdint.h>

#include "check.h"
#include "ipc.h"
#include "soil_summary.h"
#include "soil_summary_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define HOUR_US   SOIL_HARNESS_HOUR_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- SMW-01: a sharp watering: halfway in 1 sample ----
 * 450, 900, 950, 940. The rise starts at 900 (+450 over 450), climbs to
 * 950 and ends at the lower 940, which is when it is reported (before
 * finish): from 450 at T0, peak 950, 2 samples, halfway at sample 1, PASS. */
static void test_smw01_sharp_watering(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 900u, 950u, 940u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].start_us, T0_US);
    CHECK_EQ(rec.events[0].from_raw, 450u);
    CHECK_EQ(rec.events[0].peak_raw, 950u);
    CHECK_EQ(rec.events[0].samples, 2u);
    CHECK_EQ(rec.events[0].halfway_samples, 1u);
    CHECK_EQ(rec.events[0].halfway_ok, 1);
    CHECK_EQ(summary.watering_events, 1u);
    CHECK_EQ(summary.watering_ok, 1u);

    gt_soil_summary_finish(&summary);
    CHECK_EQ(rec.event_total, 1u);
}

/* ---- SMW-02: halfway at sample 2 still passes ----
 * 450, 600, 900, 880. 600 starts the rise (+150) but is short of 850
 * (450 + 400); 900 reaches it on sample 2: the boundary, PASS. */
static void test_smw02_halfway_at_two_passes(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 600u, 900u, 880u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].peak_raw, 900u);
    CHECK_EQ(rec.events[0].samples, 2u);
    CHECK_EQ(rec.events[0].halfway_samples, 2u);
    CHECK_EQ(rec.events[0].halfway_ok, 1);
    CHECK_EQ(summary.watering_ok, 1u);
}

/* ---- SMW-03: halfway at sample 3 fails ----
 * 450, 560, 700, 860, 850. The climb reaches 850 only on sample 3 (860):
 * too slow for DESIGN.md's 2 samples. One event, 0 passing. */
static void test_smw03_halfway_at_three_fails(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 560u, 700u, 860u, 850u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].samples, 3u);
    CHECK_EQ(rec.events[0].halfway_samples, 3u);
    CHECK_EQ(rec.events[0].halfway_ok, 0);
    CHECK_EQ(summary.watering_events, 1u);
    CHECK_EQ(summary.watering_ok, 0u);
}

/* ---- SMW-04: a rise that never gets halfway fails ----
 * 450, 540, 600, 590: a rise (+90) peaking at 600, never 400 above 450.
 * halfway_samples 0, FAIL. */
static void test_smw04_never_halfway_fails(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 540u, 600u, 590u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].peak_raw, 600u);
    CHECK_EQ(rec.events[0].halfway_samples, 0u);
    CHECK_EQ(rec.events[0].halfway_ok, 0);
    CHECK_EQ(summary.watering_ok, 0u);
}

/* ---- SMW-05: start threshold: +79 no, +80 yes ----
 * 450, 529 (+79: no rise), 609 (+80 over 529: a rise), 600 (ends it).
 * The one event starts from 529 at T0 + 60 s; if +79 had started a rise,
 * it would start from 450 at T0. */
static void test_smw05_start_threshold(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 529u, 609u, 600u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].start_us, T0_US + PERIOD_US);
    CHECK_EQ(rec.events[0].from_raw, 529u);
    CHECK_EQ(rec.events[0].peak_raw, 609u);
    CHECK_EQ(rec.events[0].samples, 1u);
}

/* ---- SMW-06: flat readings keep a rise going up to the cap ----
 * 450, 900, then 900 held. Equal readings don't end a rise; after 1 + 8
 * flat samples (9) nothing is reported yet, and the next one makes 10,
 * the cap, which reports it before finish. */
static void test_smw06_rise_capped_at_ten(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 900u };
    uint64_t next_us = feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));
    next_us = feed_soil_readings(&summary, next_us, 8u, 900u);
    CHECK_EQ(rec.event_total, 0u);

    feed_soil_readings(&summary, next_us, 1u, 900u);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].samples, GT_SOIL_RISE_MAX_SAMPLES);
    CHECK_EQ(rec.events[0].halfway_samples, 1u);
    CHECK_EQ(rec.events[0].halfway_ok, 1);

    gt_soil_summary_finish(&summary);
    CHECK_EQ(rec.event_total, 1u);
}

/* ---- SMW-07: a soil GAP ends a rise; no rise across the GAP ----
 * 450, 600 (a rise, short of halfway), a soil GAP of 1: the rise is
 * reported (1 sample, FAIL). Then 700 and 710: 700 is not compared with
 * the 600 before the GAP (that would be +100, a new rise), and +10 is no
 * rise. One event in total. */
static void test_smw07_soil_gap_ends_rise(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t before_gap[] = { 450u, 600u };
    const uint32_t after_gap[] = { 700u, 710u };
    uint64_t next_us = feed_soil_values(&summary, T0_US, before_gap, SOIL_COUNT_OF(before_gap));
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_SOIL, next_us, 1u));
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].samples, 1u);
    CHECK_EQ(rec.events[0].halfway_ok, 0);

    feed_soil_values(&summary, next_us + PERIOD_US, after_gap, SOIL_COUNT_OF(after_gap));
    gt_soil_summary_finish(&summary);
    CHECK_EQ(rec.event_total, 1u);
}

/* ---- SMW-08: a GAP for all sensors ends a rise; a light GAP doesn't ----
 * 450, 600, then a GAP for GT_SENSOR_ALL: the rise is reported. Then 450,
 * 600 again and a light GAP: still rising (nothing new reported); 590
 * then ends it as a 2nd event. */
static void test_smw08_all_gap_ends_light_gap_not(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t rise[] = { 450u, 600u };
    uint64_t next_us = feed_soil_values(&summary, T0_US, rise, SOIL_COUNT_OF(rise));
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_ALL, next_us, 1u));
    CHECK_EQ(rec.event_total, 1u);

    next_us = feed_soil_values(&summary, next_us + PERIOD_US, rise, SOIL_COUNT_OF(rise));
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_LIGHT, next_us, 1u));
    CHECK_EQ(rec.event_total, 1u);

    feed_soil_readings(&summary, next_us, 1u, 590u);
    CHECK_EQ(rec.event_total, 2u);
    CHECK_EQ(rec.events[1].from_raw, 450u);
    CHECK_EQ(rec.events[1].peak_raw, 600u);
    CHECK_EQ(summary.watering_events, 2u);
}

/* ---- SMW-09: two waterings, hours apart, both found ----
 * 450, 900, 950, 940 at T0; then from T0 + 3 h: 500, 950, 960, 955. The
 * drop from 940 to 500 starts nothing; 950 is a rise (+450, halfway at
 * once). 2 events, both passing. */
static void test_smw09_two_waterings(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t first[] = { 450u, 900u, 950u, 940u };
    const uint32_t second[] = { 500u, 950u, 960u, 955u };
    feed_soil_values(&summary, T0_US, first, SOIL_COUNT_OF(first));
    feed_soil_values(&summary, T0_US + 3u * HOUR_US, second, SOIL_COUNT_OF(second));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.event_total, 2u);
    CHECK_EQ(rec.events[1].start_us, T0_US + 3u * HOUR_US);
    CHECK_EQ(rec.events[1].from_raw, 500u);
    CHECK_EQ(rec.events[1].peak_raw, 960u);
    CHECK_EQ(summary.watering_events, 2u);
    CHECK_EQ(summary.watering_ok, 2u);
}

/* ---- SMW-10: slow drying with noise: no watering found ----
 * 120 readings drifting down 1 count each, with +-20 noise on top
 * (900 - n + 20 on odd n, - 20 on even n). The biggest step up is +39,
 * under the 80 threshold, so nothing is reported. */
static void test_smw10_noisy_drying_no_event(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    uint64_t reading_us = T0_US;
    /* Invariant: readings 0..reading_index-1 have been fed; reading_us is the next one's time. */
    for (uint32_t reading_index = 0; reading_index < 120u; reading_index++) {
        uint32_t raw = 900u - reading_index;
        raw = (reading_index % 2u == 1u) ? raw + 20u : raw - 20u;
        feed_soil_readings(&summary, reading_us, 1u, raw);
        reading_us += PERIOD_US;
    }
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(summary.watering_events, 0u);
}

static const test_case_t tests[] = {
    { "SMW-01", "sharp watering: halfway in 1 sample",      test_smw01_sharp_watering },
    { "SMW-02", "halfway at sample 2 still passes",         test_smw02_halfway_at_two_passes },
    { "SMW-03", "halfway at sample 3 fails",                test_smw03_halfway_at_three_fails },
    { "SMW-04", "rise that never gets halfway fails",       test_smw04_never_halfway_fails },
    { "SMW-05", "start threshold: +79 no, +80 yes",         test_smw05_start_threshold },
    { "SMW-06", "flat readings: rise capped at 10",         test_smw06_rise_capped_at_ten },
    { "SMW-07", "soil GAP ends rise, none across it",       test_smw07_soil_gap_ends_rise },
    { "SMW-08", "ALL GAP ends rise, light GAP doesn't",     test_smw08_all_gap_ends_light_gap_not },
    { "SMW-09", "two waterings hours apart: both found",    test_smw09_two_waterings },
    { "SMW-10", "noisy slow drying: no watering found",     test_smw10_noisy_drying_no_event },
};

int main(void)
{
    return RUN_TESTS(tests);
}
