/* Unit tests for the soil summary on empty and incomplete datasets
 * (src/analysis/soil_summary.c): gt_soil_summary_init's argument checks,
 * NULL inputs, and gt_soil_summary_finish on logs with little or nothing
 * in them.
 *
 * Purpose: prove plant_analyze can't print a made-up hour, trend or
 * watering when the log holds no soil readings, only one, or ends in the
 * middle of a rise. The rules (soil_summary.h):
 *   - init refuses a NULL summary and wet_raw <= dry_raw with
 *     GT_ERR_INVAL, leaving the summary untouched;
 *   - either callback may be NULL; the totals are still kept;
 *   - finish reports the open hour and any rise still in progress (as far
 *     as it got: a rise cut off before halfway is a FAIL); a second
 *     finish reports nothing;
 *   - NULL summary or record is a no-op.
 * Synthetic calibration dry 400 / wet 1200, readings 60 s apart. Run
 * under make test / asan / memcheck. Implements SME-01 through SME-10. */
#include <stdint.h>
#include <string.h>

#include "check.h"
#include "ipc.h"
#include "soil_summary.h"
#include "soil_summary_harness.h"

#define T0_US     SOIL_HARNESS_T0_US
#define HOUR_US   SOIL_HARNESS_HOUR_US
#define PERIOD_US SOIL_HARNESS_PERIOD_US

/* ---- SME-01: init refuses bad arguments, summary untouched ----
 * A NULL summary, wet == dry and wet < dry each give GT_ERR_INVAL. The
 * summary is pre-filled with the byte 0xAB, so a refused init that wrote
 * to it anyway would show up in dry_raw. */
static void test_sme01_init_rejects_bad_args(void)
{
    gt_soil_summary summary;
    memset(&summary, 0xAB, sizeof summary);

    CHECK_EQ(gt_soil_summary_init(NULL, 400u, 1200u, NULL, NULL, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_soil_summary_init(&summary, 400u, 400u, NULL, NULL, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_soil_summary_init(&summary, 1200u, 400u, NULL, NULL, NULL), GT_ERR_INVAL);
    CHECK_EQ(summary.dry_raw, 0xABABABABu);
    CHECK_EQ(summary.wet_raw, 0xABABABABu);
}

/* ---- SME-02: NULL callbacks: totals still kept ----
 * No hour or watering callback. Hour 0 is 60 x 500; hour 1 is 500, 1000,
 * 900 (mean 800, with a rise 500 -> 1000 that ends at 900). Drift and
 * watering totals come out the same as with callbacks. */
static void test_sme02_null_callbacks_keep_totals(void)
{
    gt_soil_summary summary;
    CHECK_EQ(gt_soil_summary_init(&summary, SOIL_HARNESS_DRY_RAW, SOIL_HARNESS_WET_RAW,
                                  NULL, NULL, NULL), GT_OK);

    const uint32_t hour1[] = { 500u, 1000u, 900u };
    uint64_t next_us = feed_soil_readings(&summary, T0_US, 60u, 500u);
    feed_soil_values(&summary, next_us, hour1, SOIL_COUNT_OF(hour1));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(summary.hours, 2u);
    CHECK(summary.first_mean == 500.0);
    CHECK(summary.last_mean == 800.0);
    CHECK(summary.max_step == 300.0);
    CHECK_EQ(summary.watering_events, 1u);
    CHECK_EQ(summary.watering_ok, 1u);
}

/* ---- SME-03: an empty log: nothing reported ----
 * Finish straight after init: no hour, no rise, every total 0. */
static void test_sme03_empty_log(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 0u);
    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(summary.hours, 0u);
    CHECK_EQ(summary.watering_events, 0u);
}

/* ---- SME-04: a log with only light records: no soil hours ----
 * 5 light readings and a light GAP. No hour, no rise. */
static void test_sme04_light_only_log(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    /* Invariant: light readings 0..reading_index-1 have been fed. */
    for (uint32_t reading_index = 0; reading_index < 5u; reading_index++) {
        feed_soil_record(&summary, (gt_record){ .type = GT_REC_DATA,
                                                .sensor_id = GT_SENSOR_LIGHT,
                                                .timestamp_us = T0_US + reading_index * 1000000u,
                                                .value = 1200u });
    }
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_LIGHT, T0_US + 5000000u, 3u));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 0u);
    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(summary.hours, 0u);
}

/* ---- SME-05: a single reading ----
 * One reading of 500: one hour (count 1, mean = min = max = 500), drift
 * hours 1 with first = last and no step, and no rise (nothing to compare
 * the reading with). */
static void test_sme05_single_reading(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_soil_readings(&summary, T0_US, 1u, 500u);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.hours[0].count, 1u);
    CHECK(rec.hours[0].mean_raw == 500.0);
    CHECK_EQ(rec.hours[0].min_raw, 500u);
    CHECK_EQ(rec.hours[0].max_raw, 500u);
    CHECK_EQ(summary.hours, 1u);
    CHECK(summary.first_mean == 500.0);
    CHECK(summary.last_mean == 500.0);
    CHECK(summary.max_step == 0.0);
    CHECK_EQ(rec.event_total, 0u);
}

/* ---- SME-06: log ends mid-rise, already halfway: PASS ----
 * 450, 900, then the log ends. Finish reports the rise so far: 1 sample,
 * halfway at sample 1, PASS. */
static void test_sme06_ends_mid_rise_halfway(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 900u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));
    CHECK_EQ(rec.event_total, 0u);

    gt_soil_summary_finish(&summary);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].samples, 1u);
    CHECK_EQ(rec.events[0].halfway_samples, 1u);
    CHECK_EQ(rec.events[0].halfway_ok, 1);
    CHECK_EQ(summary.watering_ok, 1u);
}

/* ---- SME-07: log ends mid-rise, short of halfway: FAIL ----
 * 450, 600, then the log ends. The rise is reported as it stood: 1
 * sample, never halfway, FAIL. (A climb cut off by the end of the log is
 * not given the benefit of the doubt.) */
static void test_sme07_ends_mid_rise_short(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 600u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(rec.events[0].samples, 1u);
    CHECK_EQ(rec.events[0].halfway_samples, 0u);
    CHECK_EQ(rec.events[0].halfway_ok, 0);
    CHECK_EQ(summary.watering_events, 1u);
    CHECK_EQ(summary.watering_ok, 0u);
}

/* ---- SME-08: a second finish reports nothing more ----
 * 450, 900 then finish twice: still 1 hour and 1 rise, totals unchanged. */
static void test_sme08_second_finish_noop(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const uint32_t values[] = { 450u, 900u };
    feed_soil_values(&summary, T0_US, values, SOIL_COUNT_OF(values));
    gt_soil_summary_finish(&summary);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 1u);
    CHECK_EQ(rec.event_total, 1u);
    CHECK_EQ(summary.hours, 1u);
    CHECK_EQ(summary.watering_events, 1u);
}

/* ---- SME-09: NULL summary or record is a no-op ----
 * feed(NULL, record), feed(summary, NULL) and finish(NULL) do nothing and
 * don't crash; the summary still reports nothing at its own finish. */
static void test_sme09_null_inputs_noop(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    const gt_record reading = soil_reading_rec(T0_US, 500u);
    gt_soil_summary_feed(NULL, &reading);
    gt_soil_summary_feed(&summary, NULL);
    gt_soil_summary_finish(NULL);
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 0u);
    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(summary.hours, 0u);
}

/* ---- SME-10: a log of only GAPs: nothing reported ----
 * A soil GAP, a GAP for all sensors and a light GAP, no readings. No
 * hour, no rise. */
static void test_sme10_only_gaps(void)
{
    gt_soil_summary summary;
    soil_recorder rec;
    CHECK_EQ(soil_summary_start(&summary, &rec), GT_OK);

    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_SOIL, T0_US, 5u));
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_ALL, T0_US + 5u * PERIOD_US, 2u));
    feed_soil_record(&summary, soil_gap_rec(GT_SENSOR_LIGHT, T0_US + HOUR_US, 10u));
    gt_soil_summary_finish(&summary);

    CHECK_EQ(rec.hour_total, 0u);
    CHECK_EQ(rec.event_total, 0u);
    CHECK_EQ(summary.hours, 0u);
    CHECK_EQ(summary.watering_events, 0u);
}

static const test_case_t tests[] = {
    { "SME-01", "init refuses bad args, summary untouched", test_sme01_init_rejects_bad_args },
    { "SME-02", "NULL callbacks: totals still kept",        test_sme02_null_callbacks_keep_totals },
    { "SME-03", "empty log: nothing reported",              test_sme03_empty_log },
    { "SME-04", "light-only log: no soil hours",            test_sme04_light_only_log },
    { "SME-05", "single reading: one hour, no rise",        test_sme05_single_reading },
    { "SME-06", "ends mid-rise, already halfway: PASS",     test_sme06_ends_mid_rise_halfway },
    { "SME-07", "ends mid-rise, short of halfway: FAIL",    test_sme07_ends_mid_rise_short },
    { "SME-08", "second finish reports nothing more",       test_sme08_second_finish_noop },
    { "SME-09", "NULL summary or record is a no-op",        test_sme09_null_inputs_noop },
    { "SME-10", "only GAPs: nothing reported",              test_sme10_only_gaps },
};

int main(void)
{
    return RUN_TESTS(tests);
}
